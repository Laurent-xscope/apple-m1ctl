#include "m1ctl.h"

#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOCFUnserialize.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/IOPMLib.h>
#include <ctype.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <libgen.h>
#include <libproc.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <mach/mach.h>
#include <mach/mach_host.h>
#include <math.h>
#include <pthread/qos.h>
#include <pwd.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern int proc_rlimit_control(pid_t pid, int flavor, void *arg);
#ifndef RLIMIT_WAKEUPS_MONITOR
#define RLIMIT_WAKEUPS_MONITOR 0x1
#endif
#ifndef WAKEMON_DISABLE
#define WAKEMON_DISABLE 0x02
#endif

int g_use_color = 1;

/* ---- libIOReport declarations (verified against libIOReport.tbd & dyld_shared_cache) ---- */
typedef struct IOReportSubscriptionRef *IOReportSubscriptionRef;
typedef CFDictionaryRef IOReportSampleRef;
typedef int64_t IOReportUnit;
typedef uint32_t IOReportFormat;
typedef int (^IOReportIterateBlock)(IOReportSampleRef sample);

extern CFMutableDictionaryRef IOReportCopyChannelsInGroup(
    CFStringRef group, CFStringRef subgroup, uint64_t agg, CFErrorRef *err, uint64_t r2);
extern int IOReportMergeChannels(CFMutableDictionaryRef agg, CFDictionaryRef ch, CFTypeRef r);
extern IOReportSubscriptionRef IOReportCreateSubscription(
    void *r0, CFMutableDictionaryRef desired, CFMutableDictionaryRef *subbed, uint64_t cid, CFErrorRef *err);
extern CFDictionaryRef IOReportCreateSamples(
    IOReportSubscriptionRef sub, CFMutableDictionaryRef subbed, CFErrorRef *err);
extern CFDictionaryRef IOReportCreateSamplesDelta(
    CFDictionaryRef prev, CFDictionaryRef cur, CFErrorRef *err);
extern int IOReportIterate(CFDictionaryRef samples, IOReportIterateBlock block);
extern CFStringRef IOReportChannelGetGroup(IOReportSampleRef s);
extern CFStringRef IOReportChannelGetSubGroup(IOReportSampleRef s);
extern CFStringRef IOReportChannelGetChannelName(IOReportSampleRef s);
extern CFStringRef IOReportChannelGetUnitLabel(IOReportSampleRef s);
extern IOReportFormat IOReportChannelGetFormat(IOReportSampleRef s);
extern int64_t IOReportSimpleGetIntegerValue(IOReportSampleRef s, IOReportUnit *outUnit);

/* ---- Forward Declarations ---- */
static int apply_profile_impl(const char *name, int quiet);
static int clpc_policy_raw(const char *name, const char *action, uint64_t *out_state);
static int clpc_power_target_raw(const char *kind, double watts, int reset, uint32_t *out_q8_24);
static int pmgr_fixed_freq_raw(const char *domain, uint32_t mhz, uint32_t *out_actual_mhz);
static int pmp_dvfs_reset_internal(int ignore_not_active, int quiet);
static int pmp_apply_vmax_ex(int include_disp);
static int pmp_apply_high_vmax(void);
static int pmp_set_temp_target_raw(double celsius);
static int pmp_fast_die_raw(int enable);
static int smc_read_raw(const char *key4, uint8_t *buf, uint32_t *out_size, uint32_t *out_type);
static int smc_write_raw(const char *key4, const uint8_t *data, uint32_t size, int quiet);
static int smc_read_charge_status(int *out_bypass, char *out_key, size_t key_sz, uint32_t *out_raw);
static int smc_set_charge_raw(int bypass, int quiet, char *out_key, size_t key_sz);
static int agx_pstate_raw(uint32_t op, uint32_t level, uint32_t *out_val, io_connect_t *keep_conn);
static int agx_set_fast_die_temp_raw(int celsius);
static int set_fans_impl(const char *mode_or_rpm, int quiet, char *msg_buf, size_t msg_sz);
static int sysctl_i32_set_q(const char *name, int val, int quiet);
static int sysctl_i64_set_q(const char *name, int64_t val, int quiet);
static int detect_has_battery(void);
static int m1_is_ac_connected(int has_battery);

/* ---- Strict Numeric & Token Helpers ---- */
static int parse_u64_strict(const char *s, uint64_t *out) {
    if (!s || !s[0]) return -1;
    for (const char *p = s; *p; p++) {
        if (*p == '-') return -1;
    }
    errno = 0;
    char *end = NULL;
    unsigned long long v = strtoull(s, &end, 0);
    if (errno != 0 || !end || *end != '\0') return -1;
    *out = (uint64_t)v;
    return 0;
}

static int parse_u32_strict(const char *s, uint32_t *out) {
    uint64_t v = 0;
    if (parse_u64_strict(s, &v) != 0 || v > UINT32_MAX) return -1;
    *out = (uint32_t)v;
    return 0;
}

static int parse_int_strict(const char *s, int *out) {
    if (!s || !s[0]) return -1;
    errno = 0;
    char *end = NULL;
    long v = strtol(s, &end, 0);
    if (errno != 0 || !end || *end != '\0' || v < INT_MIN || v > INT_MAX) return -1;
    *out = (int)v;
    return 0;
}

static int parse_double_strict(const char *s, double *out) {
    if (!s || !s[0]) return -1;
    errno = 0;
    char *end = NULL;
    double v = strtod(s, &end);
    if (errno != 0 || !end || *end != '\0' || !isfinite(v)) return -1;
    *out = v;
    return 0;
}

static int bootarg_has_token(const char *args, const char *tok) {
    if (!args || !tok) return 0;
    size_t tlen = strlen(tok);
    const char *p = args;
    while ((p = strstr(p, tok)) != NULL) {
        int left_ok = (p == args || isspace((unsigned char)p[-1]));
        int right_ok = (p[tlen] == '\0' || isspace((unsigned char)p[tlen]));
        if (left_ok && right_ok) return 1;
        p += tlen;
    }
    return 0;
}

static int is_amfi_disabled(void) {
    char args[1024] = {0};
    size_t sz = sizeof(args) - 1;
    if (sysctlbyname("kern.bootargs", args, &sz, NULL, 0) != 0) return 0;
    return bootarg_has_token(args, "amfi_get_out_of_my_way=1");
}

static void close_inherited_fds(void) {
    struct rlimit rl;
    int maxfd = 256;
    if (getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur > 3) {
        maxfd = (rl.rlim_cur > 4096) ? 4096 : (int)rl.rlim_cur;
    }
    for (int fd = 3; fd < maxfd; fd++) {
        (void)close(fd);
    }
}

/* ---- Pretty CLI Helpers ---- */
static void print_section(const char *title) {
    printf("\n%s── %s%s%s ", C_DIM, C_BOLD, title, C_RESET);
    size_t len = strlen(title);
    int rem = 58 - (int)len;
    if (rem < 4) rem = 4;
    printf("%s", C_DIM);
    for (int i = 0; i < rem; i++) fputs("─", stdout);
    printf("%s\n", C_RESET);
}

static const char *temp_color(float c) {
    if (!isfinite(c)) return C_DIM;
    if (c >= 80.0f) return C_RED;
    if (c >= 65.0f) return C_YELLOW;
    if (c >= 45.0f) return C_CYAN;
    return C_GREEN;
}

static void print_bar(double val, double max_val, int width, const char *col) {
    if (!isfinite(val)) val = 0.0;
    if (!isfinite(max_val) || max_val <= 0.0) max_val = 1.0;
    double ratio = val / max_val;
    if (ratio < 0.0) ratio = 0.0;
    if (ratio > 1.0) ratio = 1.0;
    int filled = (int)(ratio * width + 0.5);
    if (filled < 0) filled = 0;
    if (filled > width) filled = width;
    printf("%s", col);
    for (int i = 0; i < filled; i++) fputs("█", stdout);
    printf("%s", C_DIM);
    for (int i = filled; i < width; i++) fputs("░", stdout);
    printf("%s", C_RESET);
}

void m1_format_rainbow_phase(const char *text, char *out, size_t out_sz, int bold, int phase) {
    if (!out || out_sz == 0) return;
    if (!text) text = "";
    if (!g_use_color) {
        snprintf(out, out_sz, "%s", text);
        return;
    }

    static const int palette[8] = {196, 208, 226, 46, 51, 39, 129, 201};
    const char *rst = "\033[0m";
    const size_t rst_len = 4;
    if (out_sz <= rst_len) {
        out[0] = '\0';
        return;
    }

    size_t limit = out_sz - 1 - rst_len;
    size_t pos = 0;
    if (bold) {
        const char *bld = "\033[1m";
        const size_t bld_len = 4;
        if (pos + bld_len <= limit) {
            memcpy(out + pos, bld, bld_len);
            pos += bld_len;
        }
    }

    unsigned int idx = 0;
    unsigned int ph = (unsigned int)phase;
    for (const unsigned char *p = (const unsigned char *)text; *p;) {
        unsigned char c = *p;
        if (c == ' ' || c == '\t') {
            if (pos + 1 > limit) break;
            out[pos++] = (char)c;
            p++;
            continue;
        }
        size_t clen = 1;
        if ((c & 0xE0) == 0xC0 && (p[1] & 0xC0) == 0x80) clen = 2;
        else if ((c & 0xF0) == 0xE0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80) clen = 3;
        else if ((c & 0xF8) == 0xF0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80 && (p[3] & 0xC0) == 0x80) clen = 4;

        char seg[32];
        int n = snprintf(seg, sizeof(seg), "\033[38;5;%dm%.*s",
                         palette[(idx + ph) & 7U], (int)clen, (const char *)p);
        if (n <= 0 || pos + (size_t)n > limit) break;
        memcpy(out + pos, seg, (size_t)n);
        pos += (size_t)n;
        idx++;
        p += clen;
    }

    memcpy(out + pos, rst, rst_len);
    pos += rst_len;
    out[pos] = '\0';
}

/* ---- IOKit Helpers ---- */
static io_service_t find_service(const char *class_name) {
    CFMutableDictionaryRef match = IOServiceMatching(class_name);
    if (!match) return MACH_PORT_NULL;
    return IOServiceGetMatchingService(kIOMainPortDefault, match);
}

static kern_return_t open_uc_quiet(const char *class_name, uint32_t type, io_connect_t *out_conn) {
    io_service_t svc = find_service(class_name);
    if (!svc) return kIOReturnNotFound;
    kern_return_t kr = IOServiceOpen(svc, mach_task_self(), type, out_conn);
    IOObjectRelease(svc);
    return kr;
}

static kern_return_t open_uc(const char *class_name, uint32_t type, io_connect_t *out_conn) {
    io_service_t svc = find_service(class_name);
    if (!svc) {
        fprintf(stderr, "%s✗%s IOService '%s' not found\n", C_RED, C_RESET, class_name);
        return kIOReturnNotFound;
    }
    kern_return_t kr = IOServiceOpen(svc, mach_task_self(), type, out_conn);
    IOObjectRelease(svc);
    if (kr != KERN_SUCCESS) {
        fprintf(stderr, "%s✗%s IOServiceOpen(%s, %u) failed: 0x%08x\n", C_RED, C_RESET, class_name, type, kr);
    }
    return kr;
}

static uint32_t pack_4cc(const char *s) {
    return ((uint32_t)(uint8_t)s[0] << 24) |
           ((uint32_t)(uint8_t)s[1] << 16) |
           ((uint32_t)(uint8_t)s[2] << 8)  |
           ((uint32_t)(uint8_t)s[3]);
}

static void unpack_4cc(uint32_t v, char out[5]) {
    out[0] = (char)((v >> 24) & 0xFF);
    out[1] = (char)((v >> 16) & 0xFF);
    out[2] = (char)((v >> 8)  & 0xFF);
    out[3] = (char)(v & 0xFF);
    out[4] = '\0';
}

/* ---- 0. Dynamic Multi-Mac Silicon Topology Discovery ---- */
static void parse_voltage_states_for_domain(io_registry_entry_t pmgr_dt, M1CpuDomain *dom) {
    char key_sram[48], key_raw[48];
    snprintf(key_sram, sizeof(key_sram), "voltage-states%u-sram", (unsigned)dom->domain_id);
    snprintf(key_raw, sizeof(key_raw), "voltage-states%u", (unsigned)dom->domain_id);

    CFStringRef ks = CFStringCreateWithCString(kCFAllocatorDefault, key_sram, kCFStringEncodingUTF8);
    CFTypeRef data = ks ? IORegistryEntryCreateCFProperty(pmgr_dt, ks, kCFAllocatorDefault, 0) : NULL;
    if (ks) CFRelease(ks);

    int from_sram = 1;
    if (!data || CFGetTypeID(data) != CFDataGetTypeID()) {
        if (data) CFRelease(data);
        from_sram = 0;
        CFStringRef kr = CFStringCreateWithCString(kCFAllocatorDefault, key_raw, kCFStringEncodingUTF8);
        data = kr ? IORegistryEntryCreateCFProperty(pmgr_dt, kr, kCFAllocatorDefault, 0) : NULL;
        if (kr) CFRelease(kr);
    }
    if (!data || CFGetTypeID(data) != CFDataGetTypeID()) {
        if (data) CFRelease(data);
        return;
    }

    CFIndex len = CFDataGetLength((CFDataRef)data);
    const uint8_t *bytes = CFDataGetBytePtr((CFDataRef)data);
    CFIndex n = len / 8;
    for (CFIndex i = 0; i < n && dom->freq_count < 32; i++) {
        uint32_t val = 0;
        memcpy(&val, bytes + i * 8, sizeof(uint32_t));
        uint32_t mhz = 0;
        if (from_sram && val >= 100000000U) {
            mhz = val / 1000000U;
        } else if (val >= 100000000U) {
            mhz = val / 1000000U;
        } else if (val > 0 && val < 10000000U) {
            /* Apple legacy divider encoding: 65536 MHz * 1000 / val */
            mhz = (uint32_t)(65536000000ULL / (uint64_t)val / 1000000ULL);
            if (mhz == 0) mhz = (uint32_t)(65536000ULL / (uint64_t)val);
        }
        if (mhz >= 200 && mhz <= 8000) {
            int dup = 0;
            for (uint32_t j = 0; j < dom->freq_count; j++) {
                if (dom->freqs_mhz[j] == mhz) { dup = 1; break; }
            }
            if (!dup) {
                dom->freqs_mhz[dom->freq_count++] = mhz;
                if (dom->min_mhz == 0 || mhz < dom->min_mhz) dom->min_mhz = mhz;
                if (mhz > dom->max_mhz) dom->max_mhz = mhz;
            }
        }
    }
    CFRelease(data);
}

static void read_pmgr_fixed_freq_from_reg(const char *domain, uint32_t *out_mhz) {
    *out_mhz = 0;
    io_service_t svc = find_service("ApplePMGR");
    if (!svc) return;
    char prop[64];
    snprintf(prop, sizeof(prop), "ApplePMGR%sFixedFreq", domain);
    CFStringRef k = CFStringCreateWithCString(kCFAllocatorDefault, prop, kCFStringEncodingUTF8);
    if (k) {
        CFTypeRef v = IORegistryEntryCreateCFProperty(svc, k, kCFAllocatorDefault, 0);
        if (v && CFGetTypeID(v) == CFNumberGetTypeID()) {
            int64_t tmp = 0;
            if (CFNumberGetValue((CFNumberRef)v, kCFNumberSInt64Type, &tmp) && tmp > 0 && tmp <= UINT32_MAX) {
                *out_mhz = (uint32_t)tmp;
            }
        }
        if (v) CFRelease(v);
        CFRelease(k);
    }
    IOObjectRelease(svc);
}

static int detect_has_battery(void) {
    int has_batt = 0;
    io_registry_entry_t prod = IORegistryEntryFromPath(kIOMainPortDefault, "IODeviceTree:/product");
    if (prod) {
        CFTypeRef bb = IORegistryEntryCreateCFProperty(prod, CFSTR("builtin-battery"), kCFAllocatorDefault, 0);
        if (bb) {
            if (CFGetTypeID(bb) == CFDataGetTypeID() && CFDataGetLength((CFDataRef)bb) >= 4) {
                uint32_t v = 0;
                memcpy(&v, CFDataGetBytePtr((CFDataRef)bb), 4);
                if (v != 0) has_batt = 1;
            } else if (CFGetTypeID(bb) == CFNumberGetTypeID()) {
                int v = 0;
                CFNumberGetValue((CFNumberRef)bb, kCFNumberIntType, &v);
                if (v != 0) has_batt = 1;
            }
            CFRelease(bb);
        }
        IOObjectRelease(prod);
    }
    if (!has_batt) {
        io_service_t batt = find_service("AppleSmartBattery");
        if (batt) {
            has_batt = 1;
            IOObjectRelease(batt);
        }
    }
    return has_batt;
}

static int m1_is_ac_connected(int has_battery) {
    if (!has_battery) return 1;
    io_service_t svc = find_service("AppleSmartBattery");
    if (!svc) return 1;

    int connected = 0;
    CFTypeRef prop = IORegistryEntryCreateCFProperty(svc, CFSTR("ExternalConnected"), kCFAllocatorDefault, 0);
    if (!prop) {
        prop = IORegistryEntryCreateCFProperty(svc, CFSTR("AppleRawExternalConnected"), kCFAllocatorDefault, 0);
    }
    if (prop) {
        if (CFGetTypeID(prop) == CFBooleanGetTypeID()) {
            connected = CFBooleanGetValue((CFBooleanRef)prop) ? 1 : 0;
        } else if (CFGetTypeID(prop) == CFNumberGetTypeID()) {
            int v = 0;
            if (CFNumberGetValue((CFNumberRef)prop, kCFNumberIntType, &v)) {
                connected = (v != 0) ? 1 : 0;
            }
        }
        CFRelease(prop);
    }
    IOObjectRelease(svc);
    return connected;
}

static void discover_topology(M1TelemetrySnapshot *s) {
    uint64_t mem_bytes = 0;
    size_t sz = sizeof(mem_bytes);
    if (sysctlbyname("hw.memsize", &mem_bytes, &sz, NULL, 0) == 0 && mem_bytes > 0) {
        s->total_ram_mb = mem_bytes >> 20;
    } else {
        s->total_ram_mb = 8192;
    }

    /* Detect built-in battery (laptops vs Mac mini / Mac Studio / iMac / Mac Pro) */
    s->has_battery = detect_has_battery();

    /* Walk IODeviceTree:/arm-io for pmgr* nodes to decode perf-domains + voltage-states */
    s->cpu_domain_count = 0;
    io_registry_entry_t arm_io = IORegistryEntryFromPath(kIOMainPortDefault, "IODeviceTree:/arm-io");
    if (arm_io) {
        io_iterator_t it = MACH_PORT_NULL;
        if (IORegistryEntryGetChildIterator(arm_io, kIODeviceTreePlane, &it) == KERN_SUCCESS) {
            io_registry_entry_t child;
            while ((child = IOIteratorNext(it)) != MACH_PORT_NULL) {
                char cname[128] = {0};
                if (IORegistryEntryGetName(child, cname) == KERN_SUCCESS &&
                    strncmp(cname, "pmgr", 4) == 0) {
                    CFTypeRef pd = IORegistryEntryCreateCFProperty(child, CFSTR("perf-domains"), kCFAllocatorDefault, 0);
                    if (pd && CFGetTypeID(pd) == CFDataGetTypeID()) {
                        CFIndex len = CFDataGetLength((CFDataRef)pd);
                        const uint8_t *ptr = CFDataGetBytePtr((CFDataRef)pd);
                        CFIndex count = len / 28;
                        for (CFIndex i = 0; i < count; i++) {
                            const uint8_t *rec = ptr + i * 28;
                            uint8_t dom_id = rec[0];
                            uint8_t is_cpu = rec[2];
                            char dname[17] = {0};
                            memcpy(dname, rec + 12, 16);
                            dname[16] = '\0';
                            if (!is_cpu || !dname[0]) continue;

                            /* Deduplicate across multi-die pmgr nodes */
                            int exists = 0;
                            for (int k = 0; k < s->cpu_domain_count; k++) {
                                if (strcmp(s->cpu_domains[k].name, dname) == 0) { exists = 1; break; }
                            }
                            if (exists || s->cpu_domain_count >= 8) continue;

                            M1CpuDomain *dom = &s->cpu_domains[s->cpu_domain_count++];
                            memset(dom, 0, sizeof(*dom));
                            snprintf(dom->name, sizeof(dom->name), "%s", dname);
                            dom->domain_id = dom_id;
                            dom->is_pcore = (strncmp(dname, "PCPU", 4) == 0);
                            parse_voltage_states_for_domain(child, dom);
                            read_pmgr_fixed_freq_from_reg(dom->name, &dom->cur_fixed_mhz);
                            if (dom->is_pcore) {
                                if (dom->max_mhz > s->pcpu_max_mhz) s->pcpu_max_mhz = dom->max_mhz;
                                if (s->pcpu_min_mhz == 0 || (dom->min_mhz > 0 && dom->min_mhz < s->pcpu_min_mhz))
                                    s->pcpu_min_mhz = dom->min_mhz;
                                if (dom->cur_fixed_mhz > s->pcpu_fixed_mhz) s->pcpu_fixed_mhz = dom->cur_fixed_mhz;
                            } else if (strncmp(dname, "ECPU", 4) == 0) {
                                if (dom->max_mhz > s->ecpu_max_mhz) s->ecpu_max_mhz = dom->max_mhz;
                                if (s->ecpu_min_mhz == 0 || (dom->min_mhz > 0 && dom->min_mhz < s->ecpu_min_mhz))
                                    s->ecpu_min_mhz = dom->min_mhz;
                                if (dom->cur_fixed_mhz > s->ecpu_fixed_mhz) s->ecpu_fixed_mhz = dom->cur_fixed_mhz;
                            }
                        }
                    }
                    if (pd) CFRelease(pd);
                }
                IOObjectRelease(child);
            }
            IOObjectRelease(it);
        }
        IOObjectRelease(arm_io);
    }

    /* Fallback defaults if DT lookup failed */
    if (s->cpu_domain_count == 0) {
        s->cpu_domain_count = 2;
        snprintf(s->cpu_domains[0].name, sizeof(s->cpu_domains[0].name), "ECPU");
        s->cpu_domains[0].domain_id = 1;
        s->cpu_domains[0].is_pcore = 0;
        s->cpu_domains[0].min_mhz = 600;
        s->cpu_domains[0].max_mhz = 2064;
        read_pmgr_fixed_freq_from_reg("ECPU", &s->cpu_domains[0].cur_fixed_mhz);

        snprintf(s->cpu_domains[1].name, sizeof(s->cpu_domains[1].name), "PCPU");
        s->cpu_domains[1].domain_id = 5;
        s->cpu_domains[1].is_pcore = 1;
        s->cpu_domains[1].min_mhz = 600;
        s->cpu_domains[1].max_mhz = 3204;
        read_pmgr_fixed_freq_from_reg("PCPU", &s->cpu_domains[1].cur_fixed_mhz);

        s->ecpu_min_mhz = 600; s->ecpu_max_mhz = 2064; s->ecpu_fixed_mhz = s->cpu_domains[0].cur_fixed_mhz;
        s->pcpu_min_mhz = 600; s->pcpu_max_mhz = 3204; s->pcpu_fixed_mhz = s->cpu_domains[1].cur_fixed_mhz;
    }
}

static uint32_t compute_safe_vram_limit_mb(uint64_t total_ram_mb) {
    if (total_ram_mb <= 8192) {
        /* 07b-iogpu-family.md: >5120 MB risks Jetsam under heavy combined RAM+GPU pressure */
        return 5120;
    }
    uint64_t reserve = total_ram_mb / 5; /* keep >= 20% for macOS */
    if (reserve < 3072) reserve = 3072;
    return (uint32_t)(total_ram_mb - reserve);
}

/* ---- 1. AppleCLPC Commands ---- */
static void xml_escape(const char *in, char *out, size_t out_sz) {
    size_t j = 0;
    for (size_t i = 0; in[i] && j + 7 < out_sz; i++) {
        switch (in[i]) {
            case '&': memcpy(out + j, "&amp;", 5); j += 5; break;
            case '<': memcpy(out + j, "&lt;", 4); j += 4; break;
            case '>': memcpy(out + j, "&gt;", 4); j += 4; break;
            case '"': memcpy(out + j, "&quot;", 6); j += 6; break;
            case '\'': memcpy(out + j, "&apos;", 6); j += 6; break;
            default: out[j++] = in[i]; break;
        }
    }
    out[j] = '\0';
}

static int cmd_clpc_ver(void) {
    io_connect_t conn = MACH_PORT_NULL;
    if (open_uc("AppleCLPC", 0, &conn) != KERN_SUCCESS) return 1;
    uint64_t ver = 0;
    uint32_t out_cnt = 1;
    kern_return_t kr = IOConnectCallScalarMethod(conn, 1, NULL, 0, &ver, &out_cnt);
    IOServiceClose(conn);
    if (kr != KERN_SUCCESS) {
        fprintf(stderr, "%s✗%s clpc sel 1 failed: 0x%08x\n", C_RED, C_RESET, kr);
        return 1;
    }
    printf("%s✓%s AppleCLPCUserClient API version: %s%llu%s\n", C_GREEN, C_RESET, C_CYAN, ver, C_RESET);
    return 0;
}

static int cmd_clpc_legend(void) {
    io_service_t svc = find_service("AppleCLPC");
    if (!svc) { fprintf(stderr, "%s✗%s AppleCLPC not found\n", C_RED, C_RESET); return 1; }
    CFTypeRef legend = IORegistryEntryCreateCFProperty(svc, CFSTR("IOReportLegend"), kCFAllocatorDefault, 0);
    IOObjectRelease(svc);
    if (!legend) {
        fprintf(stderr, "%s✗%s IOReportLegend returned NULL (entitlement com.apple.private.clpc.reporting missing or rejected)\n", C_RED, C_RESET);
        return 1;
    }
    if (CFGetTypeID(legend) == CFArrayGetTypeID()) {
        CFArrayRef arr = (CFArrayRef)legend;
        CFIndex n = CFArrayGetCount(arr);
        printf("%s✓%s AppleCLPC IOReportLegend unlocked (%s%ld%s channel groups)\n", C_GREEN, C_RESET, C_CYAN, (long)n, C_RESET);
        for (CFIndex i = 0; i < n; i++) {
            CFDictionaryRef d = CFArrayGetValueAtIndex(arr, i);
            if (!d || CFGetTypeID(d) != CFDictionaryGetTypeID()) continue;
            CFStringRef grp = CFDictionaryGetValue(d, CFSTR("IOReportGroupName"));
            CFStringRef sub = CFDictionaryGetValue(d, CFSTR("IOReportSubGroupName"));
            CFArrayRef chs = CFDictionaryGetValue(d, CFSTR("IOReportChannels"));
            char gbuf[128] = "?", sbuf[128] = "-";
            if (grp && CFGetTypeID(grp) == CFStringGetTypeID())
                CFStringGetCString(grp, gbuf, sizeof(gbuf), kCFStringEncodingUTF8);
            if (sub && CFGetTypeID(sub) == CFStringGetTypeID())
                CFStringGetCString(sub, sbuf, sizeof(sbuf), kCFStringEncodingUTF8);
            printf("  %s[%2ld]%s group=%s%-24s%s subgroup=%-24s channels=%s%ld%s\n",
                   C_DIM, (long)i, C_RESET, C_CYAN, gbuf, C_RESET, sbuf, C_BOLD,
                   (chs && CFGetTypeID(chs) == CFArrayGetTypeID()) ? (long)CFArrayGetCount(chs) : 0L, C_RESET);
        }
    } else {
        CFShow(legend);
    }
    CFRelease(legend);
    return 0;
}

static int clpc_xml_rpc(const char *xml_in, char **out_xml, size_t *out_len) {
    io_connect_t conn = MACH_PORT_NULL;
    if (open_uc_quiet("AppleCLPC", 0, &conn) != KERN_SUCCESS) return -1;

    const size_t buf_cap = 1048576; /* 1 MiB max per 05a-clpc-abi.md */
    char *xml_out = calloc(1, buf_cap);
    if (!xml_out) { IOServiceClose(conn); return -2; }

    size_t out_sz = 1048575;
    kern_return_t kr = IOConnectCallStructMethod(conn, 0, xml_in, strlen(xml_in) + 1, xml_out, &out_sz);
    IOServiceClose(conn);
    if (kr != KERN_SUCCESS) {
        free(xml_out);
        return (int)kr;
    }
    if (out_sz >= buf_cap) out_sz = buf_cap - 1;
    xml_out[out_sz] = '\0';
    while (out_sz > 0 && xml_out[out_sz - 1] == '\0') out_sz--;
    xml_out[out_sz] = '\0';
    *out_xml = xml_out;
    *out_len = out_sz;
    return 0;
}

static int cmd_clpc_call(const char *method, const char *domain_opt, const char *cluster_opt) {
    char m_esc[128], d_esc[64];
    xml_escape(method, m_esc, sizeof(m_esc));
    xml_escape(domain_opt ? domain_opt : "cpu", d_esc, sizeof(d_esc));

    int cluster = 1;
    if (cluster_opt) {
        if (parse_int_strict(cluster_opt, &cluster) != 0 || cluster < 0) {
            fprintf(stderr, "%s✗%s invalid cluster '%s'\n", C_RED, C_RESET, cluster_opt);
            return 1;
        }
    }

    char xml_in[768];
    if (strcmp(method, "getDVFMTable") == 0) {
        if (strcmp(d_esc, "fabric") == 0 || strcmp(d_esc, "FABRIC") == 0) {
            snprintf(xml_in, sizeof(xml_in),
                     "<dict><key>method</key><string>getDVFMTable</string>"
                     "<key>params</key><dict><key>domain</key><string>fabric</string></dict></dict>");
        } else {
            snprintf(xml_in, sizeof(xml_in),
                     "<dict><key>method</key><string>getDVFMTable</string>"
                     "<key>params</key><dict><key>domain</key><string>%s</string><key>cluster</key><integer>%d</integer></dict></dict>",
                     d_esc, cluster);
        }
    } else if (strcmp(method, "getTopology") == 0 || strcmp(method, "getPerfMap") == 0 || strcmp(method, "getPowerMap") == 0) {
        snprintf(xml_in, sizeof(xml_in),
                 "<dict><key>method</key><string>%s</string>"
                 "<key>params</key><dict><key>domain</key><string>%s</string></dict></dict>",
                 m_esc, d_esc);
    } else if (strcmp(method, "getPerfDomainInfo") == 0) {
        snprintf(xml_in, sizeof(xml_in),
                 "<dict><key>method</key><string>getPerfDomainInfo</string>"
                 "<key>params</key><dict><key>domain</key><string>%s</string><key>cluster</key><integer>%d</integer></dict></dict>",
                 d_esc, cluster);
    } else {
        snprintf(xml_in, sizeof(xml_in), "<dict><key>method</key><string>%s</string></dict>", m_esc);
    }

    char *xml_out = NULL;
    size_t out_sz = 0;
    int rc = clpc_xml_rpc(xml_in, &xml_out, &out_sz);
    if (rc != 0) {
        fprintf(stderr, "%s✗%s clpc sel 0 (%s) failed: 0x%08x (requires sudo + com.apple.private.clpc.analysis)\n",
                C_RED, C_RESET, method, (unsigned)rc);
        return 1;
    }
    printf("%.*s\n", (int)out_sz, xml_out);
    free(xml_out);
    return 0;
}

static int cmd_clpc_tg_list(void) {
    char *xml_out = NULL;
    size_t out_sz = 0;
    int rc = clpc_xml_rpc("<dict><key>method</key><string>listThreadGroups</string></dict>", &xml_out, &out_sz);
    if (rc != 0) {
        fprintf(stderr, "%s✗%s clpc listThreadGroups failed: 0x%08x (requires sudo + com.apple.private.clpc.analysis)\n",
                C_RED, C_RESET, (unsigned)rc);
        return 1;
    }
    (void)out_sz;
    CFTypeRef plist = IOCFUnserialize(xml_out, kCFAllocatorDefault, 0, NULL);
    free(xml_out);
    if (!plist || CFGetTypeID(plist) != CFArrayGetTypeID()) {
        if (plist) CFRelease(plist);
        fprintf(stderr, "%s✗%s unexpected threadGroup response\n", C_RED, C_RESET);
        return 1;
    }
    CFArrayRef arr = (CFArrayRef)plist;
    CFIndex n = CFArrayGetCount(arr);
    print_section("AppleCLPC Thread Groups");
    printf("  %s%-10s %-12s %s%s\n", C_DIM, "GroupID", "Type", "Name", C_RESET);
    for (CFIndex i = 0; i < n; i++) {
        CFDictionaryRef d = CFArrayGetValueAtIndex(arr, i);
        if (!d || CFGetTypeID(d) != CFDictionaryGetTypeID()) continue;
        CFNumberRef gid_n = CFDictionaryGetValue(d, CFSTR("group_id"));
        CFStringRef name_s = CFDictionaryGetValue(d, CFSTR("name"));
        CFStringRef type_s = CFDictionaryGetValue(d, CFSTR("type"));
        int64_t gid = 0;
        char nbuf[128] = "?", tbuf[32] = "?";
        if (gid_n && CFGetTypeID(gid_n) == CFNumberGetTypeID()) CFNumberGetValue(gid_n, kCFNumberSInt64Type, &gid);
        if (name_s && CFGetTypeID(name_s) == CFStringGetTypeID()) CFStringGetCString(name_s, nbuf, sizeof(nbuf), kCFStringEncodingUTF8);
        if (type_s && CFGetTypeID(type_s) == CFStringGetTypeID()) CFStringGetCString(type_s, tbuf, sizeof(tbuf), kCFStringEncodingUTF8);
        printf("  %-10llu %s%-12s%s %s\n", (unsigned long long)(uint64_t)gid,
               strcmp(tbuf, "Efficient") == 0 ? C_DIM : (strcmp(tbuf, "Critical") == 0 ? C_MAGENTA : C_CYAN),
               tbuf, C_RESET, nbuf);
    }
    CFRelease(plist);
    return 0;
}

static int clpc_unclamp_all_thread_groups(int quiet) {
    char *xml_out = NULL;
    size_t out_sz = 0;
    int rc = clpc_xml_rpc("<dict><key>method</key><string>listThreadGroups</string></dict>", &xml_out, &out_sz);
    if (rc != 0 || !xml_out) {
        free(xml_out);
        if (!quiet) {
            printf("  %s!%s CLPC threadGroupPowerLimit skipped (needs amfi_get_out_of_my_way=1)\n", C_YELLOW, C_RESET);
        }
        return 1;
    }
    (void)out_sz;
    CFTypeRef plist = IOCFUnserialize(xml_out, kCFAllocatorDefault, 0, NULL);
    free(xml_out);
    if (!plist || CFGetTypeID(plist) != CFArrayGetTypeID()) {
        if (plist) CFRelease(plist);
        return 1;
    }

    CFArrayRef arr = (CFArrayRef)plist;
    CFIndex n = CFArrayGetCount(arr);
    size_t cap = 64, cnt = 0;
    uint64_t *gids = malloc(cap * sizeof(uint64_t));
    if (!gids) {
        CFRelease(plist);
        return 1;
    }

    for (CFIndex i = 0; i < n; i++) {
        CFDictionaryRef d = CFArrayGetValueAtIndex(arr, i);
        if (!d || CFGetTypeID(d) != CFDictionaryGetTypeID()) continue;
        CFNumberRef gid_n = CFDictionaryGetValue(d, CFSTR("group_id"));
        CFStringRef type_s = CFDictionaryGetValue(d, CFSTR("type"));
        if (!gid_n || CFGetTypeID(gid_n) != CFNumberGetTypeID()) continue;
        if (!type_s || CFGetTypeID(type_s) != CFStringGetTypeID()) continue;
        char tbuf[32] = "";
        if (!CFStringGetCString(type_s, tbuf, sizeof(tbuf), kCFStringEncodingUTF8)) continue;
        if (strcmp(tbuf, "Normal") != 0 && strcmp(tbuf, "Efficient") != 0) continue;

        int64_t gid = 0;
        if (!CFNumberGetValue(gid_n, kCFNumberSInt64Type, &gid)) continue;
        if (cnt == cap) {
            cap *= 2;
            uint64_t *tmp = realloc(gids, cap * sizeof(uint64_t));
            if (!tmp) {
                free(gids);
                CFRelease(plist);
                return 1;
            }
            gids = tmp;
        }
        gids[cnt++] = (uint64_t)gid;
    }
    CFRelease(plist);

    if (cnt == 0) {
        free(gids);
        return 0;
    }

    const size_t batch = 256;
    int any_err = 0;
    for (size_t off = 0; off < cnt; off += batch) {
        size_t bcnt = cnt - off;
        if (bcnt > batch) bcnt = batch;
        size_t xml_cap = 128 + bcnt * 112;
        char *xml_in = malloc(xml_cap);
        if (!xml_in) {
            free(gids);
            return 1;
        }
        int hn = snprintf(xml_in, xml_cap,
                          "<dict><key>method</key><string>threadGroupPowerLimit</string>"
                          "<key>params</key><array>");
        if (hn < 0 || (size_t)hn >= xml_cap) {
            free(xml_in);
            free(gids);
            return 1;
        }
        size_t pos = (size_t)hn;
        for (size_t i = 0; i < bcnt; i++) {
            int en = snprintf(xml_in + pos, xml_cap - pos,
                              "<dict><key>group_id</key><integer>%llu</integer><key>enable</key><false/></dict>",
                              (unsigned long long)gids[off + i]);
            if (en < 0 || pos + (size_t)en >= xml_cap) {
                free(xml_in);
                free(gids);
                return 1;
            }
            pos += (size_t)en;
        }
        int fn = snprintf(xml_in + pos, xml_cap - pos, "</array></dict>");
        if (fn < 0 || pos + (size_t)fn >= xml_cap) {
            free(xml_in);
            free(gids);
            return 1;
        }

        char *resp = NULL;
        size_t resp_len = 0;
        int rpc_rc = clpc_xml_rpc(xml_in, &resp, &resp_len);
        free(xml_in);
        free(resp);
        if (rpc_rc != 0) any_err = 1;
    }

    if (!quiet) {
        if (!any_err) {
            printf("  %s✓%s CLPC thread groups unclamped (%zu Normal/Efficient groups)\n", C_GREEN, C_RESET, cnt);
        } else {
            printf("  %s!%s CLPC thread groups unclamp partial (%zu Normal/Efficient groups)\n", C_YELLOW, C_RESET, cnt);
        }
    }
    free(gids);
    return any_err ? 1 : 0;
}

static int cmd_clpc_tg_limit(const char *gid_str, const char *on_off) {
    uint64_t gid = 0;
    if (parse_u64_strict(gid_str, &gid) != 0) {
        fprintf(stderr, "%s✗%s invalid group_id '%s'\n", C_RED, C_RESET, gid_str);
        return 1;
    }
    int enable = -1;
    if (strcmp(on_off, "on") == 0) enable = 1;
    else if (strcmp(on_off, "off") == 0) enable = 0;
    else {
        fprintf(stderr, "usage: sudo m1ctl clpc tg-limit <group_id> <on|off>\n");
        return 1;
    }
    char xml_in[256];
    snprintf(xml_in, sizeof(xml_in),
             "<dict><key>method</key><string>threadGroupPowerLimit</string>"
             "<key>params</key><array><dict><key>group_id</key><integer>%llu</integer>"
             "<key>enable</key><%s/></dict></array></dict>",
             gid, enable ? "true" : "false");
    char *xml_out = NULL;
    size_t out_sz = 0;
    int rc = clpc_xml_rpc(xml_in, &xml_out, &out_sz);
    if (rc != 0) {
        fprintf(stderr, "%s✗%s threadGroupPowerLimit failed: 0x%08x\n", C_RED, C_RESET, (unsigned)rc);
        return 1;
    }
    free(xml_out);
    printf("  %s✓%s CLPC thread group %llu power limit -> %s%s%s\n",
           C_GREEN, C_RESET, gid, enable ? C_YELLOW : C_MAGENTA, enable ? "LIMITED" : "UNLIMITED", C_RESET);
    return 0;
}

static int clpc_policy_raw(const char *name, const char *action, uint64_t *out_state) {
    uint64_t pid = 0;
    if (strcmp(name, "game") == 0) pid = 2;
    else if (strcmp(name, "sustainable") == 0) pid = 3;
    else if (strcmp(name, "hip") == 0) pid = 4;
    else if (strcmp(name, "tasking") == 0) pid = 6;
    else return -1;

    uint64_t op = 0;
    if (strcmp(action, "get") == 0) op = 1;
    else if (strcmp(action, "on") == 0) op = 2;
    else if (strcmp(action, "off") == 0) op = 0;
    else return -2;

    io_connect_t conn = MACH_PORT_NULL;
    if (open_uc_quiet("AppleCLPC", 0, &conn) != KERN_SUCCESS) return -3;

    uint64_t in[6] = { pid, op, 0, 0, 0, 0 };
    uint64_t out = 0;
    uint32_t out_cnt = 1;
    kern_return_t kr = IOConnectCallScalarMethod(conn, 4, in, 6, &out, &out_cnt);
    IOServiceClose(conn);
    if (kr != KERN_SUCCESS) return (int)kr;
    if (out_state) *out_state = out;
    return 0;
}

static int cmd_clpc_policy(const char *name, const char *action) {
    uint64_t out = 0;
    int rc = clpc_policy_raw(name, action, &out);
    if (rc == -1) { fprintf(stderr, "%s✗%s unknown policy '%s'\n", C_RED, C_RESET, name); return 1; }
    if (rc == -2) { fprintf(stderr, "%s✗%s action must be get|on|off\n", C_RED, C_RESET); return 1; }
    if (rc != 0) {
        fprintf(stderr, "%s✗%s clpc policy failed: 0x%08x (requires sudo + com.apple.private.clpc.policy)\n",
                C_RED, C_RESET, (unsigned)rc);
        return 1;
    }
    printf("  %s✓%s CLPC policy %s%s%s (%s) -> state=%s%llu%s\n",
           C_GREEN, C_RESET, C_CYAN, name, C_RESET, action, out ? C_GREEN : C_DIM, out, C_RESET);
    return 0;
}

static int clpc_power_target_raw(const char *kind, double watts, int reset, uint32_t *out_q8_24) {
    CFStringRef key = NULL;
    if (strcmp(kind, "therm") == 0) key = CFSTR("`pkg-avg-therm-power-target");
    else if (strcmp(kind, "hip") == 0) key = CFSTR("`pkg-hip-power-target");
    else if (strcmp(kind, "lpm") == 0) key = CFSTR("`pkg-low-power-target");
    else return -1;

    uint32_t q8_24 = 0xff000000U;
    if (!reset) {
        if (!isfinite(watts) || watts < 4.0 || watts > 255.0) return -2;
        long long q = llround(watts * (double)(1U << 24));
        if (q < 0) q = 0;
        if (q > (long long)0xff000000U) q = (long long)0xff000000U;
        q8_24 = (uint32_t)q;
    }

    io_service_t svc = find_service("AppleCLPC");
    if (!svc) return -3;
    int64_t val64 = (int64_t)q8_24;
    CFNumberRef num = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt64Type, &val64);
    CFMutableDictionaryRef dict = CFDictionaryCreateMutable(
        kCFAllocatorDefault, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    if (!num || !dict) {
        if (num) CFRelease(num);
        if (dict) CFRelease(dict);
        IOObjectRelease(svc);
        return -4;
    }
    CFDictionarySetValue(dict, key, num);
    kern_return_t kr = IORegistryEntrySetCFProperties(svc, dict);
    CFRelease(dict);
    CFRelease(num);
    if (kr == KERN_SUCCESS && out_q8_24) {
        uint32_t rb = q8_24;
        CFTypeRef v = IORegistryEntryCreateCFProperty(svc, key, kCFAllocatorDefault, 0);
        if (v && CFGetTypeID(v) == CFNumberGetTypeID()) {
            int64_t tmp = 0;
            if (CFNumberGetValue((CFNumberRef)v, kCFNumberSInt64Type, &tmp)) {
                rb = (uint32_t)(uint64_t)tmp;
            }
        }
        if (v) CFRelease(v);
        *out_q8_24 = rb;
    }
    IOObjectRelease(svc);
    return (kr == KERN_SUCCESS) ? 0 : (int)kr;
}

static int cmd_clpc_power_target(const char *kind, const char *val_str) {
    int reset = (strcmp(val_str, "reset") == 0);
    double w = 255.0;
    if (!reset && parse_double_strict(val_str, &w) != 0) {
        fprintf(stderr, "%s✗%s invalid wattage '%s'\n", C_RED, C_RESET, val_str);
        return 1;
    }
    uint32_t q8_24 = 0;
    int rc = clpc_power_target_raw(kind, w, reset, &q8_24);
    if (rc == -1) { fprintf(stderr, "%s✗%s kind must be therm|hip|lpm\n", C_RED, C_RESET); return 1; }
    if (rc == -2) { fprintf(stderr, "%s✗%s watts must be in [4.0, 255.0] or 'reset'\n", C_RED, C_RESET); return 1; }
    if (rc != 0) {
        fprintf(stderr, "%s✗%s IORegistryEntrySetCFProperties(AppleCLPC) failed: 0x%08x (requires sudo)\n",
                C_RED, C_RESET, (unsigned)rc);
        return 1;
    }
    printf("  %s✓%s AppleCLPC %s%-5s%s = %s%.2f W%s %s(0x%08x)%s\n",
           C_GREEN, C_RESET, C_CYAN, kind, C_RESET, C_BOLD,
           (double)q8_24 / (double)(1U << 24), C_RESET, C_DIM, q8_24, C_RESET);
    return 0;
}

/* ---- 2. ApplePMP & ApplePMPv2 Commands ---- */
static kern_return_t open_pmp_uc(io_connect_t *out_conn, int *out_is_v2) {
    *out_is_v2 = 0;
    kern_return_t kr = open_uc_quiet("ApplePMP", 0, out_conn);
    if (kr == KERN_SUCCESS) return KERN_SUCCESS;
    kr = open_uc_quiet("ApplePMPv2", 0, out_conn);
    if (kr == KERN_SUCCESS) { *out_is_v2 = 1; return KERN_SUCCESS; }
    return kr;
}

static int cmd_pmp_dvfs(void) {
    io_connect_t conn = MACH_PORT_NULL;
    int is_v2 = 0;
    if (open_pmp_uc(&conn, &is_v2) != KERN_SUCCESS) {
        fprintf(stderr, "%s✗%s ApplePMP/ApplePMPv2 not found or open failed\n", C_RED, C_RESET);
        return 1;
    }

    uint64_t ping_out = 0;
    uint32_t cnt = 1;
    uint32_t sel_ping = is_v2 ? 1 : 2;
    uint32_t sel_ndom = is_v2 ? 2 : 13;
    uint32_t sel_nst  = is_v2 ? 3 : 14;
    uint32_t sel_dnam = is_v2 ? 4 : 15;
    uint32_t sel_snam = is_v2 ? 5 : 16;
    size_t name_sz = is_v2 ? 16 : 10;

    kern_return_t kr = IOConnectCallScalarMethod(conn, sel_ping, NULL, 0, &ping_out, &cnt);
    if (kr != KERN_SUCCESS) {
        fprintf(stderr, "%s✗%s ApplePMP _ping failed: 0x%08x\n", C_RED, C_RESET, kr);
        IOServiceClose(conn);
        return 1;
    }

    uint64_t num_domains = 0;
    cnt = 1;
    kr = IOConnectCallScalarMethod(conn, sel_ndom, NULL, 0, &num_domains, &cnt);
    if (kr != KERN_SUCCESS) {
        fprintf(stderr, "%s✗%s ApplePMP _getNumDVFSDomains failed: 0x%08x\n", C_RED, C_RESET, kr);
        IOServiceClose(conn);
        return 1;
    }

    print_section("ApplePMP Fabric DVFS");
    printf("  %sPing delta:%s %llu ticks   %sDomains:%s %llu%s\n\n",
           C_DIM, C_RESET, ping_out, C_DIM, C_RESET, num_domains, is_v2 ? " (v2)" : "");
    printf("  %s%-4s %-10s %-8s %-10s %-10s %s%s\n",
           C_DIM, "ID", "Domain", "States", "Min", "Max", "Available", C_RESET);
    printf("  %s──── ────────── ──────── ────────── ────────── ──────────────────%s\n",
           C_DIM, C_RESET);

    for (uint64_t d = 0; d < num_domains && d < 16; d++) {
        char dname[17] = {0};
        size_t dsz = name_sz;
        kr = IOConnectCallMethod(conn, sel_dnam, &d, 1, NULL, 0, NULL, NULL, dname, &dsz);
        if (kr != KERN_SUCCESS) snprintf(dname, sizeof(dname), "dom%llu", d);

        uint64_t st[3] = {0, 0, 0};
        cnt = 3;
        kr = IOConnectCallScalarMethod(conn, sel_nst, &d, 1, st, &cnt);
        if (kr != KERN_SUCCESS || st[0] == 0) {
            printf("  [%llu]  %-10s %s(query failed: 0x%08x)%s\n", d, dname, C_RED, kr, C_RESET);
            continue;
        }
        char snames[16][16] = {{0}};
        char avail[160] = {0};
        for (uint64_t s = 0; s < st[0] && s < 16; s++) {
            uint64_t in2[2] = { d, s };
            size_t ssz = name_sz;
            if (IOConnectCallMethod(conn, sel_snam, in2, 2, NULL, 0, NULL, NULL, snames[s], &ssz) != KERN_SUCCESS) {
                snprintf(snames[s], sizeof(snames[s]), "S%llu", s);
            }
            if (s > 0) strncat(avail, " · ", sizeof(avail) - strlen(avail) - 1);
            strncat(avail, snames[s], sizeof(avail) - strlen(avail) - 1);
        }
        const char *min_lbl = (st[1] < 16 && snames[st[1]][0]) ? snames[st[1]] : "?";
        const char *max_lbl = (st[2] < 16 && snames[st[2]][0]) ? snames[st[2]] : "?";
        int locked = (st[0] > 0 && st[1] == st[2] && st[1] == st[0] - 1);
        printf("  %s[%llu]%s  %s%-10s%s %-8llu %s%-10s%s %s%-10s%s %s%s%s\n",
               C_DIM, d, C_RESET, C_BOLD, dname, C_RESET, st[0],
               locked ? C_MAGENTA : C_CYAN, min_lbl, C_RESET,
               locked ? C_MAGENTA : C_GREEN, max_lbl, C_RESET,
               C_DIM, avail, C_RESET);
    }
    IOServiceClose(conn);
    return 0;
}

#define PMP_MAX_WATCHDOG_S      86400ULL
#define PMP_HIGH_WATCHDOG_S     14400ULL
#define PMP_KEEPALIVE_REFRESH_S 3600.0
#define PMP_KEEPALIVE_PIDFILE   "/var/run/m1ctl-pmp.pid"
#define M1CTL_ULTRA_STATEFILE   "/var/run/m1ctl-ultra.state"

static int pmp_dvfs_apply_all(const uint64_t *req_min, const uint64_t *req_max, size_t req_cnt, uint64_t timeout_s) {
    if (timeout_s == 0 || timeout_s > PMP_MAX_WATCHDOG_S) {
        fprintf(stderr, "%s✗%s watchdog timeout_s must be in [1..%llu] (use dvfs-reset to clear)\n",
                C_RED, C_RESET, PMP_MAX_WATCHDOG_S);
        return 1;
    }
    io_connect_t conn = MACH_PORT_NULL;
    int is_v2 = 0;
    if (open_pmp_uc(&conn, &is_v2) != KERN_SUCCESS) return 1;

    uint32_t sel_ndom = is_v2 ? 2 : 13;
    uint32_t sel_nst  = is_v2 ? 3 : 14;
    uint32_t sel_set  = is_v2 ? 6 : 17;

    uint64_t num_domains = 0;
    uint32_t cnt = 1;
    if (IOConnectCallScalarMethod(conn, sel_ndom, NULL, 0, &num_domains, &cnt) != KERN_SUCCESS || num_domains == 0 || num_domains > 16) {
        IOServiceClose(conn);
        return 1;
    }

    uint64_t min_mask = 0, max_mask = 0;
    for (uint64_t d = 0; d < num_domains; d++) {
        uint64_t st[3] = {0};
        cnt = 3;
        if (IOConnectCallScalarMethod(conn, sel_nst, &d, 1, st, &cnt) != KERN_SUCCESS || st[0] == 0) {
            IOServiceClose(conn);
            return 1;
        }
        uint64_t mn = (d < req_cnt && req_min[d] != UINT64_MAX) ? req_min[d] : st[1];
        uint64_t mx = (d < req_cnt && req_max[d] != UINT64_MAX) ? req_max[d] : st[2];
        if (mn > mx || mx >= st[0]) {
            fprintf(stderr, "%s✗%s invalid states [%llu..%llu] for domain %llu (numStates=%llu)\n",
                    C_RED, C_RESET, mn, mx, d, st[0]);
            IOServiceClose(conn);
            return 1;
        }
        min_mask |= (mn & 0xF) << (d * 4);
        max_mask |= (mx & 0xF) << (d * 4);
    }

    uint64_t in5[5] = { min_mask, 0, max_mask, 0, timeout_s };
    kern_return_t kr = IOConnectCallScalarMethod(conn, sel_set, in5, 5, NULL, 0);
    IOServiceClose(conn);
    if (kr != KERN_SUCCESS) {
        fprintf(stderr, "%s✗%s ApplePMP _setDVFSStates failed: 0x%08x\n", C_RED, C_RESET, kr);
        return 1;
    }
    return 0;
}

static int cmd_pmp_dvfs_set(uint64_t dom, uint64_t min_s, uint64_t max_s, uint64_t timeout_s) {
    io_connect_t conn = MACH_PORT_NULL;
    int is_v2 = 0;
    if (open_pmp_uc(&conn, &is_v2) != KERN_SUCCESS) return 1;
    uint64_t num_domains = 0;
    uint32_t cnt = 1;
    kern_return_t kr = IOConnectCallScalarMethod(conn, is_v2 ? 2 : 13, NULL, 0, &num_domains, &cnt);
    IOServiceClose(conn);
    if (kr != KERN_SUCCESS || dom >= num_domains || dom >= 16) {
        fprintf(stderr, "%s✗%s invalid domain %llu (available domains: 0..%llu)\n",
                C_RED, C_RESET, dom, num_domains > 0 ? num_domains - 1 : 0ULL);
        return 1;
    }

    uint64_t rmin[16], rmax[16];
    for (int i = 0; i < 16; i++) { rmin[i] = UINT64_MAX; rmax[i] = UINT64_MAX; }
    rmin[dom] = min_s;
    rmax[dom] = max_s;
    if (pmp_dvfs_apply_all(rmin, rmax, 16, timeout_s) != 0) return 1;
    printf("  %s✓%s ApplePMP DVFS domain %llu set to [%llu..%llu] (watchdog=%llus)\n",
           C_GREEN, C_RESET, dom, min_s, max_s, timeout_s);
    return 0;
}

static int pmp_dvfs_reset_internal(int ignore_not_active, int quiet) {
    io_connect_t conn = MACH_PORT_NULL;
    int is_v2 = 0;
    if (open_pmp_uc(&conn, &is_v2) != KERN_SUCCESS) return 1;
    uint64_t in5[5] = {0, 0, 0, 0, 0};
    kern_return_t kr = IOConnectCallScalarMethod(conn, is_v2 ? 6 : 17, in5, 5, NULL, 0);
    IOServiceClose(conn);
    if (kr == (kern_return_t)0xe00002bc && ignore_not_active) {
        return 0;
    }
    if (kr != KERN_SUCCESS) {
        if (!quiet) fprintf(stderr, "%s✗%s ApplePMP dvfs-reset failed: 0x%08x\n", C_RED, C_RESET, kr);
        return 1;
    }
    if (!quiet) printf("  %s✓%s ApplePMP DVFS states reset to cached defaults\n", C_GREEN, C_RESET);
    return 0;
}

static int cmd_pmp_dvfs_reset(void) {
    return pmp_dvfs_reset_internal(0, 0);
}

static int pmp_apply_vmax_ex(int include_disp) {
    io_connect_t conn = MACH_PORT_NULL;
    int is_v2 = 0;
    if (open_pmp_uc(&conn, &is_v2) != KERN_SUCCESS) return 1;
    uint32_t sel_ndom = is_v2 ? 2 : 13;
    uint32_t sel_nst  = is_v2 ? 3 : 14;
    uint32_t sel_dnam = is_v2 ? 4 : 15;
    size_t name_sz = is_v2 ? 16 : 10;

    uint64_t num_domains = 0;
    uint32_t cnt = 1;
    if (IOConnectCallScalarMethod(conn, sel_ndom, NULL, 0, &num_domains, &cnt) != KERN_SUCCESS || num_domains == 0) {
        IOServiceClose(conn);
        return 1;
    }
    if (num_domains > 16) num_domains = 16;

    uint64_t rmin[16], rmax[16];
    for (int i = 0; i < 16; i++) { rmin[i] = UINT64_MAX; rmax[i] = UINT64_MAX; }

    for (uint64_t d = 0; d < num_domains; d++) {
        char dname[17] = {0};
        size_t dsz = name_sz;
        if (IOConnectCallMethod(conn, sel_dnam, &d, 1, NULL, 0, NULL, NULL, dname, &dsz) != KERN_SUCCESS) continue;
        uint64_t st[3] = {0};
        cnt = 3;
        if (IOConnectCallScalarMethod(conn, sel_nst, &d, 1, st, &cnt) != KERN_SUCCESS || st[0] == 0) continue;
        uint64_t vmax = st[0] - 1;
        if (!include_disp && strncmp(dname, "DISP", 4) == 0) {
            rmin[d] = 0;
            rmax[d] = vmax;
        } else {
            rmin[d] = vmax;
            rmax[d] = vmax;
        }
    }
    IOServiceClose(conn);
    return pmp_dvfs_apply_all(rmin, rmax, (size_t)num_domains, PMP_HIGH_WATCHDOG_S);
}

static int pmp_apply_high_vmax(void) {
    return pmp_apply_vmax_ex(0);
}

/* ---- 2b. Sleep-Aware ApplePMP + AGX P-State Keepalive ---- */
static io_connect_t g_pm_root_port = MACH_PORT_NULL;
static io_connect_t g_keepalive_agx_conn = MACH_PORT_NULL;
static CFRunLoopRef g_keepalive_rl = NULL;
static CFRunLoopTimerRef g_keepalive_ac_timer = NULL;
static int g_keepalive_sigpipe[2] = { -1, -1 };
static int g_keepalive_hold_gpu = 1;
static int g_keepalive_is_ultra = 0;
static int g_keepalive_auto_bypass = 0;
static int g_keepalive_has_battery = 0;

static void write_pidfile_owned(const char *path) {
    FILE *pf = fopen(path, "w");
    if (pf) {
        fprintf(pf, "%d\n", (int)getpid());
        fclose(pf);
    }
}

static void unlink_pidfile_if_owned(const char *path) {
    FILE *pf = fopen(path, "r");
    if (!pf) return;
    long pid = 0;
    int ok = (fscanf(pf, "%ld", &pid) == 1 && pid == (long)getpid());
    fclose(pf);
    if (ok) unlink(path);
}

static pid_t read_live_m1ctl_pid(const char *pidfile) {
    FILE *f = fopen(pidfile, "r");
    if (!f) return 0;
    long pid = 0;
    if (fscanf(f, "%ld", &pid) != 1 || pid <= 1) {
        fclose(f);
        return 0;
    }
    fclose(f);
    if (kill((pid_t)pid, 0) != 0 && errno != EPERM) return 0;
    char pbuf[PROC_PIDPATHINFO_MAXSIZE] = {0};
    if (proc_pidpath((int)pid, pbuf, sizeof(pbuf)) <= 0) {
        char name[64] = {0};
        if (proc_name((int)pid, name, sizeof(name)) <= 0 || strncmp(name, "m1ctl", 5) != 0) return 0;
    } else {
        const char *slash = strrchr(pbuf, '/');
        const char *base = slash ? slash + 1 : pbuf;
        if (strncmp(base, "m1ctl", 5) != 0) return 0;
    }
    return (pid_t)pid;
}

static pid_t pmp_keepalive_get_pid(void) {
    return read_live_m1ctl_pid(PMP_KEEPALIVE_PIDFILE);
}

static void pmp_keepalive_stop(void) {
    pid_t pid = pmp_keepalive_get_pid();
    if (pid > 1) {
        kill(pid, SIGTERM);
        for (int i = 0; i < 20; i++) {
            if (kill(pid, 0) != 0 && errno == ESRCH) break;
            usleep(25000);
        }
        if (kill(pid, 0) == 0 || errno == EPERM) {
            kill(pid, SIGKILL);
            for (int i = 0; i < 10; i++) {
                if (kill(pid, 0) != 0 && errno == ESRCH) break;
                usleep(10000);
            }
        }
    }
    unlink(PMP_KEEPALIVE_PIDFILE);
    unlink(M1CTL_ULTRA_STATEFILE);
}

static void downgrade_ultra_to_high_inplace(void) {
    if (!g_keepalive_is_ultra) return;
    g_keepalive_is_ultra = 0;
    unlink(M1CTL_ULTRA_STATEFILE);

    if (g_keepalive_ac_timer) {
        CFRunLoopTimerInvalidate(g_keepalive_ac_timer);
        CFRelease(g_keepalive_ac_timer);
        g_keepalive_ac_timer = NULL;
    }

    if (g_keepalive_auto_bypass) {
        (void)smc_set_charge_raw(0, 1, NULL, 0);
        g_keepalive_auto_bypass = 0;
    }

    (void)set_fans_impl("auto", 1, NULL, 0);
    (void)pmp_apply_vmax_ex(0);
    (void)pmp_fast_die_raw(0);
    (void)agx_set_fast_die_temp_raw(95);

    (void)sysctl_i32_set_q("kern.suspend_cluster_powerdown", 0, 1);
    (void)sysctl_i32_set_q("kern.ulock_adaptive_spin_usecs", 80, 1);
    (void)sysctl_i32_set_q("kern.wq_stalled_window_usecs", 50, 1);
    (void)sysctl_i32_set_q("kern.wq_reduce_pool_window_usecs", 30000000, 1);
    (void)sysctl_i32_set_q("vfs.generic.apfs.oc_dirty_threshold", 16384, 1);
    (void)sysctl_i64_set_q("vfs.generic.apfs.unwritten_freeze_threshold", 4294967296LL, 1);
}

static void pmp_keepalive_sighandler(int sig) {
    if (g_keepalive_sigpipe[1] >= 0) {
        char b = (sig == SIGUSR1) ? 'U' : 'T';
        (void)write(g_keepalive_sigpipe[1], &b, 1);
    }
}

static void pmp_keepalive_pipe_cb(CFFileDescriptorRef f, CFOptionFlags callBackTypes, void *info) {
    (void)callBackTypes; (void)info;
    char buf[64];
    int do_stop = 0;
    int do_downgrade = 0;
    ssize_t n;
    while ((n = read(g_keepalive_sigpipe[0], buf, sizeof(buf))) > 0) {
        for (ssize_t i = 0; i < n; i++) {
            if (buf[i] == 'T') do_stop = 1;
            else if (buf[i] == 'U') do_downgrade = 1;
        }
    }
    if (do_downgrade && !do_stop && g_keepalive_is_ultra) {
        downgrade_ultra_to_high_inplace();
    }
    if (do_stop) {
        if (g_keepalive_rl) CFRunLoopStop(g_keepalive_rl);
    } else if (f) {
        CFFileDescriptorEnableCallBacks(f, kCFFileDescriptorReadCallBack);
    }
}

static void pmp_keepalive_timer_cb(CFRunLoopTimerRef timer, void *info) {
    (void)timer; (void)info;
    (void)pmp_apply_vmax_ex(g_keepalive_is_ultra);
    if (g_keepalive_is_ultra) {
        (void)pmp_set_temp_target_raw(105.0);
        (void)agx_set_fast_die_temp_raw(105);
    }
}

static void pmp_keepalive_ac_poll_cb(CFRunLoopTimerRef timer, void *info) {
    (void)timer; (void)info;
    if (g_keepalive_is_ultra && !m1_is_ac_connected(g_keepalive_has_battery)) {
        downgrade_ultra_to_high_inplace();
    }
}

static void pmp_keepalive_batt_cb(void *refcon, io_service_t service, uint32_t msg_type, void *msg_arg) {
    (void)refcon; (void)service; (void)msg_type; (void)msg_arg;
    if (g_keepalive_is_ultra && !m1_is_ac_connected(g_keepalive_has_battery)) {
        downgrade_ultra_to_high_inplace();
    }
}

static void pmp_keepalive_sleep_cb(void *refcon, io_service_t svc, natural_t msg_type, void *msg_arg) {
    (void)refcon; (void)svc;
    switch (msg_type) {
        case kIOMessageCanSystemSleep:
            IOAllowPowerChange(g_pm_root_port, (long)msg_arg);
            break;
        case kIOMessageSystemWillSleep:
            if (g_keepalive_agx_conn != MACH_PORT_NULL) {
                (void)agx_pstate_raw(1, 4, NULL, &g_keepalive_agx_conn);
                IOServiceClose(g_keepalive_agx_conn);
                g_keepalive_agx_conn = MACH_PORT_NULL;
            }
            (void)pmp_dvfs_reset_internal(1, 1);
            IOAllowPowerChange(g_pm_root_port, (long)msg_arg);
            break;
        case kIOMessageSystemHasPoweredOn:
            if (g_keepalive_is_ultra && !m1_is_ac_connected(g_keepalive_has_battery)) {
                downgrade_ultra_to_high_inplace();
            } else {
                (void)pmp_apply_vmax_ex(g_keepalive_is_ultra);
                if (g_keepalive_is_ultra) {
                    (void)pmp_set_temp_target_raw(105.0);
                    (void)agx_set_fast_die_temp_raw(105);
                }
            }
            if (g_keepalive_hold_gpu) {
                (void)agx_pstate_raw(1, 3, NULL, &g_keepalive_agx_conn);
            }
            break;
        default:
            break;
    }
}

static int cmd_pmp_keepalive_daemon(int hold_gpu, int is_ultra, int auto_bypass) {
    if (geteuid() != 0) return 1;
    setsid();
    int devnull = open("/dev/null", O_RDWR);
    if (devnull >= 0) {
        dup2(devnull, STDIN_FILENO);
        dup2(devnull, STDOUT_FILENO);
        dup2(devnull, STDERR_FILENO);
        if (devnull > 2) close(devnull);
    }
    close_inherited_fds();

    g_keepalive_hold_gpu = hold_gpu;
    g_keepalive_is_ultra = is_ultra;
    g_keepalive_auto_bypass = auto_bypass;
    g_keepalive_has_battery = detect_has_battery();

    if (is_ultra) {
        FILE *sf = fopen(M1CTL_ULTRA_STATEFILE, "w");
        if (sf) {
            fprintf(sf, "auto_bypass=%d\n", auto_bypass ? 1 : 0);
            fclose(sf);
        }
    } else {
        unlink(M1CTL_ULTRA_STATEFILE);
    }
    write_pidfile_owned(PMP_KEEPALIVE_PIDFILE);

    if (pipe(g_keepalive_sigpipe) == 0) {
        fcntl(g_keepalive_sigpipe[0], F_SETFL, O_NONBLOCK);
        fcntl(g_keepalive_sigpipe[1], F_SETFL, O_NONBLOCK);
    }

    g_keepalive_rl = CFRunLoopGetCurrent();
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = pmp_keepalive_sighandler;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGUSR1, &sa, NULL);
    signal(SIGHUP, SIG_IGN);

    CFFileDescriptorRef fdref = NULL;
    CFRunLoopSourceRef fdsrc = NULL;
    if (g_keepalive_sigpipe[0] >= 0) {
        fdref = CFFileDescriptorCreate(kCFAllocatorDefault, g_keepalive_sigpipe[0], false, pmp_keepalive_pipe_cb, NULL);
        if (fdref) {
            CFFileDescriptorEnableCallBacks(fdref, kCFFileDescriptorReadCallBack);
            fdsrc = CFFileDescriptorCreateRunLoopSource(kCFAllocatorDefault, fdref, 0);
            if (fdsrc) CFRunLoopAddSource(g_keepalive_rl, fdsrc, kCFRunLoopCommonModes);
        }
    }

    if (g_keepalive_hold_gpu) {
        (void)agx_pstate_raw(1, 3, NULL, &g_keepalive_agx_conn);
    }

    IONotificationPortRef notify_port = NULL;
    io_object_t notifier = MACH_PORT_NULL;
    g_pm_root_port = IORegisterForSystemPower(NULL, &notify_port, pmp_keepalive_sleep_cb, &notifier);
    if (g_pm_root_port != MACH_PORT_NULL && notify_port != NULL) {
        CFRunLoopAddSource(g_keepalive_rl, IONotificationPortGetRunLoopSource(notify_port), kCFRunLoopCommonModes);
    }

    IONotificationPortRef batt_port = NULL;
    io_object_t batt_notifier = MACH_PORT_NULL;
    if (g_keepalive_has_battery) {
        io_service_t batt_svc = find_service("AppleSmartBattery");
        if (batt_svc != MACH_PORT_NULL) {
            batt_port = IONotificationPortCreate(kIOMainPortDefault);
            if (batt_port) {
                CFRunLoopSourceRef bsrc = IONotificationPortGetRunLoopSource(batt_port);
                if (bsrc) CFRunLoopAddSource(g_keepalive_rl, bsrc, kCFRunLoopCommonModes);
                if (IOServiceAddInterestNotification(batt_port, batt_svc, kIOGeneralInterest,
                                                     pmp_keepalive_batt_cb, NULL, &batt_notifier) != KERN_SUCCESS) {
                    batt_notifier = MACH_PORT_NULL;
                }
            }
            IOObjectRelease(batt_svc);
        }
    }

    CFRunLoopTimerRef timer = CFRunLoopTimerCreate(
        kCFAllocatorDefault,
        CFAbsoluteTimeGetCurrent() + PMP_KEEPALIVE_REFRESH_S,
        PMP_KEEPALIVE_REFRESH_S,
        0, 0, pmp_keepalive_timer_cb, NULL);
    if (timer) {
        CFRunLoopAddTimer(g_keepalive_rl, timer, kCFRunLoopCommonModes);
    }

    if (is_ultra) {
        g_keepalive_ac_timer = CFRunLoopTimerCreate(
            kCFAllocatorDefault,
            CFAbsoluteTimeGetCurrent() + 1.0,
            1.0,
            0, 0, pmp_keepalive_ac_poll_cb, NULL);
        if (g_keepalive_ac_timer) {
            CFRunLoopAddTimer(g_keepalive_rl, g_keepalive_ac_timer, kCFRunLoopCommonModes);
        }
    }

    CFRunLoopRun();

    if (g_keepalive_agx_conn != MACH_PORT_NULL) {
        (void)agx_pstate_raw(1, 4, NULL, &g_keepalive_agx_conn);
        IOServiceClose(g_keepalive_agx_conn);
        g_keepalive_agx_conn = MACH_PORT_NULL;
    }
    if (g_keepalive_ac_timer) {
        CFRunLoopTimerInvalidate(g_keepalive_ac_timer);
        CFRelease(g_keepalive_ac_timer);
        g_keepalive_ac_timer = NULL;
    }
    if (timer) {
        CFRunLoopTimerInvalidate(timer);
        CFRelease(timer);
    }
    if (g_pm_root_port != MACH_PORT_NULL) {
        IODeregisterForSystemPower(&notifier);
        IOServiceClose(g_pm_root_port);
        if (notify_port) IONotificationPortDestroy(notify_port);
        g_pm_root_port = MACH_PORT_NULL;
    }
    if (batt_notifier != MACH_PORT_NULL) {
        IOObjectRelease(batt_notifier);
    }
    if (batt_port) {
        IONotificationPortDestroy(batt_port);
    }
    if (fdsrc) { CFRunLoopSourceInvalidate(fdsrc); CFRelease(fdsrc); }
    if (fdref) { CFFileDescriptorInvalidate(fdref); CFRelease(fdref); }
    if (g_keepalive_sigpipe[0] >= 0) close(g_keepalive_sigpipe[0]);
    if (g_keepalive_sigpipe[1] >= 0) close(g_keepalive_sigpipe[1]);
    if (g_keepalive_is_ultra) {
        unlink(M1CTL_ULTRA_STATEFILE);
    }
    unlink_pidfile_if_owned(PMP_KEEPALIVE_PIDFILE);
    return 0;
}

static int pmp_keepalive_start(int quiet, int hold_gpu, int is_ultra, int auto_bypass) {
    pmp_keepalive_stop();
    char exe[PROC_PIDPATHINFO_MAXSIZE] = {0};
    uint32_t sz = (uint32_t)sizeof(exe);
    if (_NSGetExecutablePath(exe, &sz) != 0) {
        if (!quiet) fprintf(stderr, "%s✗%s could not resolve m1ctl executable path for keepalive\n", C_RED, C_RESET);
        return 1;
    }

    /* Double-fork so grandchild is adopted by launchd (zero zombies in TUI) */
    pid_t pid = fork();
    if (pid < 0) {
        if (!quiet) perror("fork");
        return 1;
    }
    if (pid == 0) {
        pid_t gpid = fork();
        if (gpid == 0) {
            char *argv_child[6] = {
                exe,
                "_pmp-keepalive",
                hold_gpu ? "gpu" : "nogpu",
                is_ultra ? "ultra" : "high",
                auto_bypass ? "1" : "0",
                NULL
            };
            execv(exe, argv_child);
            _exit(127);
        }
        _exit(gpid < 0 ? 1 : 0);
    }
    int st = 0;
    (void)waitpid(pid, &st, 0);

    pid_t alive = 0;
    for (int i = 0; i < 30; i++) {
        alive = pmp_keepalive_get_pid();
        if (alive > 1) break;
        usleep(15000);
    }
    if (alive <= 1) {
        if (!quiet) fprintf(stderr, "%s✗%s ApplePMP Keepalive daemon failed to start\n", C_RED, C_RESET);
        return 1;
    }
    if (!quiet) {
        printf("  %s✓%s ApplePMP Keepalive active (pid=%d, mode=%s, sleep-safe auto-extend%s)\n",
               C_GREEN, C_RESET, (int)alive, is_ultra ? "ultra" : "high",
               hold_gpu ? " + AGX P-state" : "");
    }
    return 0;
}

static int pmp_set_temp_target_raw(double celsius) {
    if (!isfinite(celsius) || celsius < 60.0 || celsius > 105.0) return -1;
    io_connect_t conn = MACH_PORT_NULL;
    if (open_uc_quiet("ApplePMP", 0, &conn) != KERN_SUCCESS) return -2;
    uint64_t centi = (uint64_t)(uint32_t)(int32_t)llround(celsius * 100.0);
    kern_return_t kr = IOConnectCallScalarMethod(conn, 12, &centi, 1, NULL, 0);
    IOServiceClose(conn);
    return (kr == KERN_SUCCESS) ? 0 : (int)kr;
}

static int pmp_fast_die_raw(int enable) {
    io_connect_t conn = MACH_PORT_NULL;
    if (open_uc_quiet("ApplePMP", 0, &conn) != KERN_SUCCESS) return -1;
    kern_return_t kr = IOConnectCallScalarMethod(conn, enable ? 10 : 11, NULL, 0, NULL, 0);
    IOServiceClose(conn);
    return (kr == KERN_SUCCESS) ? 0 : (int)kr;
}

static int cmd_pmp_temp_target(double celsius) {
    if (!isfinite(celsius) || celsius < 60.0 || celsius > 105.0) {
        fprintf(stderr, "%s✗%s temp-target clamped to [60.0, 105.0] C for safety\n", C_RED, C_RESET);
        return 1;
    }
    int rc = pmp_set_temp_target_raw(celsius);
    if (rc == -2) {
        fprintf(stderr, "%s✗%s IOService 'ApplePMP' open failed\n", C_RED, C_RESET);
        return 1;
    }
    if (rc != 0) {
        fprintf(stderr, "%s✗%s ApplePMP sel 12 failed: 0x%08x\n", C_RED, C_RESET, (unsigned)rc);
        return 1;
    }
    long long centi = llround(celsius * 100.0);
    printf("  %s✓%s ApplePMP LifetimeServoDieTempTarget = %s%.2f °C%s (%lld centi-C)\n",
           C_GREEN, C_RESET, C_CYAN, celsius, C_RESET, centi);
    return 0;
}

static int cmd_pmp_fast_die(const char *mode) {
    int on = -1;
    if (strcmp(mode, "on") == 0) on = 1;
    else if (strcmp(mode, "off") == 0) on = 0;
    else {
        fprintf(stderr, "usage: m1ctl pmp fast-die <on|off>\n");
        return 1;
    }
    int rc = pmp_fast_die_raw(on);
    if (rc == -1) {
        fprintf(stderr, "%s✗%s IOService 'ApplePMP' open failed\n", C_RED, C_RESET);
        return 1;
    }
    if (rc != 0) {
        fprintf(stderr, "%s✗%s ApplePMP fast-die %s failed: 0x%08x\n", C_RED, C_RESET, mode, (unsigned)rc);
        return 1;
    }
    printf("  %s✓%s ApplePMP FastDieController -> %s%s%s\n",
           C_GREEN, C_RESET, on ? C_GREEN : C_YELLOW, on ? "ENABLED" : "DISABLED (default mitigations restored)", C_RESET);
    return 0;
}

/* ---- 3. ApplePassthroughPPM Status ---- */
typedef struct __attribute__((packed)) {
    uint8_t clientId;
    uint8_t numTimescales;
    struct __attribute__((packed)) {
        uint8_t timescale;
        uint32_t budget;
    } entries[3];
} CPMSPPMPowerBudget; /* 17B */

typedef struct {
    uint64_t timestampNs;
    float    inputPowers[7];
    uint32_t policyField392;
    uint64_t field27064;
    float    policyFloat528;
    float    policyFloat544;
    struct {
        CPMSPPMPowerBudget requested;
        CPMSPPMPowerBudget granted;
    } clientBudgets[20];
    int32_t  measuredSystemLoadMilli[2];
    uint32_t pmuPowerData[6];
    uint8_t  snapshotVersion;
    uint8_t  _pad0[3];
    uint32_t sysCap[3];
    uint32_t operationMode;
    uint32_t _pad1;
    uint32_t overrideFlags;
    uint8_t  policyFlag472;
    uint8_t  _pad2[3];
    float    fullOpModePowerFraction;
    uint8_t  rest[84];
} CPMSPPMControlStateMin; /* 888B */

_Static_assert(sizeof(CPMSPPMControlStateMin) == 888, "CPMSPPMControlStateMin must be 888 bytes");

static int pick_newest_cpms_slot(const CPMSPPMControlStateMin *st) {
    int best = -1;
    uint64_t best_ts = 0;
    for (int i = 0; i < 4; i++) {
        if (st[i].timestampNs > best_ts) {
            best_ts = st[i].timestampNs;
            best = i;
        }
    }
    if (best >= 0) return best;
    for (int i = 4; i < 8; i++) {
        if (st[i].timestampNs != 0) return i;
    }
    return -1;
}

static int cmd_ppm_status(void) {
    io_connect_t conn = MACH_PORT_NULL;
    if (open_uc("ApplePassthroughPPM", 0, &conn) != KERN_SUCCESS) return 1;

    uint8_t buf[7104] = {0};
    size_t sz = sizeof(buf);
    kern_return_t kr = IOConnectCallStructMethod(conn, 30, NULL, 0, buf, &sz);
    if (kr != KERN_SUCCESS || sz < sizeof(CPMSPPMControlStateMin)) {
        fprintf(stderr, "%s✗%s ApplePPM sGetCPMSControlState (sel 30) failed: 0x%08x (requires com.apple.private.ppm.superclient)\n",
                C_RED, C_RESET, kr);
        IOServiceClose(conn);
        return 1;
    }
    const CPMSPPMControlStateMin *st = (const CPMSPPMControlStateMin *)buf;
    int idx = pick_newest_cpms_slot(st);
    print_section("ApplePassthroughPPM CPMS");
    if (idx >= 0) {
        printf("  %sSnapshot:%s  #%d  (ts=%llu ns)\n", C_DIM, C_RESET, idx, st[idx].timestampNs);
        printf("  %sSysCap:%s    %s%u / %u / %u mW%s\n", C_DIM, C_RESET, C_CYAN,
               st[idx].sysCap[0], st[idx].sysCap[1], st[idx].sysCap[2], C_RESET);
        printf("  %sSysLoad:%s   %d / %d mW\n", C_DIM, C_RESET,
               st[idx].measuredSystemLoadMilli[0], st[idx].measuredSystemLoadMilli[1]);
        printf("  %sOpMode:%s    %u   %sFullFrac:%s %.2f\n", C_DIM, C_RESET,
               st[idx].operationMode, C_DIM, C_RESET, st[idx].fullOpModePowerFraction);
    } else {
        printf("  %s(no active CPMS snapshot yet)%s\n", C_DIM, C_RESET);
    }

    uint8_t pmax[264] = {0};
    size_t psz = sizeof(pmax);
    kr = IOConnectCallStructMethod(conn, 34, NULL, 0, pmax, &psz);
    IOServiceClose(conn);
    if (kr == KERN_SUCCESS && psz >= 176) {
        uint64_t ts = 0;
        float pmaxA[4] = {0};
        memcpy(&ts, pmax, sizeof(ts));
        memcpy(pmaxA, pmax + 160, sizeof(pmaxA)); /* +0xA0: pmaxMilliA[4] per 05d-ppm-abi.md */
        printf("  %sBattery Pmax:%s %.1f / %.1f / %.1f / %.1f mW %s(ts=%llu)%s\n",
               C_DIM, C_RESET, pmaxA[0], pmaxA[1], pmaxA[2], pmaxA[3], C_DIM, ts, C_RESET);
    }
    return 0;
}

/* ---- 4. AppleSMC & AppleSMCSensorDispatcher ---- */
typedef struct __attribute__((packed)) {
    uint8_t  major, minor, build, reserved;
    uint16_t release;
} SMCVersion;

typedef struct {
    uint16_t version, length;
    uint32_t cpuPLimit, gpuPLimit, memPLimit;
} SMCPLimitData;

typedef struct {
    uint32_t dataSize;
    uint32_t dataType;
    uint8_t  dataAttributes;
    uint8_t  _pad[3];
} SMCKeyInfoData;

typedef struct {
    uint32_t       key;
    SMCVersion     vers;
    uint8_t        _pad0[2];
    SMCPLimitData  pLimitData;
    SMCKeyInfoData keyInfo;
    uint8_t        result;
    uint8_t        status;
    uint8_t        data8;
    uint8_t        _pad1;
    uint32_t       data32;
    uint8_t        bytes[32];
} SMCParamStruct; /* 80B */

typedef struct {
    uint32_t       key;
    SMCVersion     vers;
    uint8_t        _pad0[2];
    SMCPLimitData  pLimitData;
    SMCKeyInfoData keyInfo;
    uint8_t        result;
    uint8_t        status;
    uint8_t        data8;
    uint8_t        _pad1;
    uint32_t       data32;
    uint8_t        bytes[120];
} SMCLargeParamStruct; /* 168B */

_Static_assert(sizeof(SMCParamStruct) == 80, "SMCParamStruct must be 80 bytes");
_Static_assert(sizeof(SMCLargeParamStruct) == 168, "SMCLargeParamStruct must be 168 bytes");

static int smc_read_raw_ex(const char *key4, uint8_t *buf, uint32_t buf_cap, uint32_t *out_size, uint32_t *out_type) {
    io_connect_t conn = MACH_PORT_NULL;
    if (open_uc_quiet("AppleSMCKeysEndpoint", 0, &conn) != KERN_SUCCESS) return 1;

    SMCParamStruct in = {0}, out = {0};
    size_t out_sz = sizeof(out);
    in.key = pack_4cc(key4);
    in.data8 = 9; /* kSMCGetKeyInfo */
    kern_return_t kr = IOConnectCallStructMethod(conn, 2, &in, sizeof(in), &out, &out_sz);
    if (kr != KERN_SUCCESS || out.result != 0) {
        IOServiceClose(conn);
        return 1;
    }
    uint32_t dsize = out.keyInfo.dataSize;
    uint32_t dtype = out.keyInfo.dataType;
    if (dsize == 0 || dsize > 120) {
        IOServiceClose(conn);
        return 1;
    }

    if (dsize <= 32) {
        memset(&in, 0, sizeof(in));
        memset(&out, 0, sizeof(out));
        in.key = pack_4cc(key4);
        in.keyInfo.dataSize = dsize;
        in.data8 = 5; /* kSMCReadKeyWithSMC */
        out_sz = sizeof(out);
        kr = IOConnectCallStructMethod(conn, 2, &in, sizeof(in), &out, &out_sz);
        IOServiceClose(conn);
        if (kr != KERN_SUCCESS || out.result != 0) return 1;
        uint32_t cpy = dsize < buf_cap ? dsize : buf_cap;
        memcpy(buf, out.bytes, cpy);
    } else {
        SMCLargeParamStruct lin = {0}, lout = {0};
        lin.key = pack_4cc(key4);
        lin.keyInfo.dataSize = dsize;
        lin.data8 = 5;
        out_sz = sizeof(lout);
        kr = IOConnectCallStructMethod(conn, 2, &lin, sizeof(lin), &lout, &out_sz);
        IOServiceClose(conn);
        if (kr != KERN_SUCCESS || lout.result != 0) return 1;
        uint32_t cpy = dsize < buf_cap ? dsize : buf_cap;
        memcpy(buf, lout.bytes, cpy);
    }

    if (out_size) *out_size = dsize;
    if (out_type) *out_type = dtype;
    return 0;
}

static int smc_read_raw(const char *key4, uint8_t *buf, uint32_t *out_size, uint32_t *out_type) {
    return smc_read_raw_ex(key4, buf, 32, out_size, out_type);
}

static int smc_write_raw(const char *key4, const uint8_t *data, uint32_t size, int quiet) {
    if (size == 0 || size > 32) return 1;
    io_connect_t conn = MACH_PORT_NULL;
    if (open_uc_quiet("AppleSMCKeysEndpoint", 0, &conn) != KERN_SUCCESS) return 1;

    SMCParamStruct in = {0}, out = {0};
    size_t out_sz = sizeof(out);
    in.key = pack_4cc(key4);
    in.keyInfo.dataSize = size;
    in.data8 = 6; /* kSMCWriteKeyWithSMC */
    memcpy(in.bytes, data, size);
    kern_return_t kr = IOConnectCallStructMethod(conn, 2, &in, sizeof(in), &out, &out_sz);
    IOServiceClose(conn);
    if (kr != KERN_SUCCESS || out.result != 0) {
        if (!quiet) {
            fprintf(stderr, "%s✗%s SMC write '%s' failed: kr=0x%08x res=0x%02x (requires sudo or applesmc.user-access)\n",
                    C_RED, C_RESET, key4, kr, out.result);
        }
        return 1;
    }
    return 0;
}

static int cmd_smc_read(const char *key4) {
    if (strlen(key4) != 4) { fprintf(stderr, "%s✗%s SMC key must be 4 chars\n", C_RED, C_RESET); return 1; }
    uint8_t bytes[120] = {0};
    uint32_t dsize = 0, dtype_u = 0;
    if (smc_read_raw_ex(key4, bytes, sizeof(bytes), &dsize, &dtype_u) != 0) {
        fprintf(stderr, "%s✗%s SMC read '%s' failed\n", C_RED, C_RESET, key4);
        return 1;
    }
    char dtype[5];
    unpack_4cc(dtype_u, dtype);
    printf("SMC %s'%s'%s type=%s'%s'%s size=%u bytes=", C_CYAN, key4, C_RESET, C_DIM, dtype, C_RESET, dsize);
    for (uint32_t i = 0; i < dsize && i < sizeof(bytes); i++) printf("%02x", bytes[i]);
    if (strcmp(dtype, "flt ") == 0 && dsize == 4) {
        float f = 0; memcpy(&f, bytes, 4);
        printf(" %s(float=%.4f)%s", C_GREEN, f, C_RESET);
    } else if ((strcmp(dtype, "ui8 ") == 0 || strcmp(dtype, "flag") == 0) && dsize == 1) {
        printf(" %s(u8=%u)%s", C_GREEN, bytes[0], C_RESET);
    } else if (strcmp(dtype, "si8 ") == 0 && dsize == 1) {
        printf(" %s(i8=%d)%s", C_GREEN, (int8_t)bytes[0], C_RESET);
    } else if (strcmp(dtype, "ui16") == 0 && dsize == 2) {
        uint16_t u = (uint16_t)((bytes[0] << 8) | bytes[1]);
        printf(" %s(u16_be=%u / le=%u)%s", C_GREEN, u, (uint16_t)(bytes[0] | (bytes[1] << 8)), C_RESET);
    } else if (strcmp(dtype, "si16") == 0 && dsize == 2) {
        int16_t s = (int16_t)((bytes[0] << 8) | bytes[1]);
        printf(" %s(i16_be=%d)%s", C_GREEN, s, C_RESET);
    } else if (strcmp(dtype, "ui32") == 0 && dsize == 4) {
        uint32_t u = 0; memcpy(&u, bytes, 4);
        printf(" %s(u32=%u)%s", C_GREEN, u, C_RESET);
    } else if (strcmp(dtype, "si32") == 0 && dsize == 4) {
        int32_t s = 0; memcpy(&s, bytes, 4);
        printf(" %s(i32=%d)%s", C_GREEN, s, C_RESET);
    } else if (strcmp(dtype, "sp78") == 0 && dsize == 2) {
        int16_t raw = (int16_t)((bytes[0] << 8) | bytes[1]);
        printf(" %s(sp78=%.2f)%s", C_GREEN, (double)raw / 256.0, C_RESET);
    } else if (strcmp(dtype, "fpe2") == 0 && dsize == 2) {
        uint16_t raw = (uint16_t)((bytes[0] << 8) | bytes[1]);
        printf(" %s(fpe2=%.2f)%s", C_GREEN, (double)raw / 4.0, C_RESET);
    } else if (strcmp(dtype, "ch8*") == 0) {
        printf(" %s(\"%.*s\")%s", C_GREEN, (int)dsize, (const char *)bytes, C_RESET);
    }
    printf("\n");
    return 0;
}

static int smc_decode_temp_float(const uint8_t *bytes, uint32_t dsize, uint32_t dtype_u, float *out_c) {
    char dtype[5];
    unpack_4cc(dtype_u, dtype);
    float c = 0.0f;
    if (strcmp(dtype, "flt ") == 0 && dsize == 4) {
        memcpy(&c, bytes, 4);
    } else if (strcmp(dtype, "sp78") == 0 && dsize == 2) {
        int16_t raw = (int16_t)((bytes[0] << 8) | bytes[1]);
        c = (float)raw / 256.0f;
    } else {
        return -1;
    }
    if (!isfinite(c) || c <= 0.0f || c >= 130.0f) return -1;
    *out_c = c;
    return 0;
}

static void collect_smc_sensors_fallback(M1TelemetrySnapshot *s) {
    io_connect_t conn = MACH_PORT_NULL;
    if (open_uc_quiet("AppleSMCKeysEndpoint", 0, &conn) != KERN_SUCCESS) return;

    SMCParamStruct in = {0}, out = {0};
    size_t out_sz = sizeof(out);
    in.data8 = 7; /* kSMCGetKeyCount */
    if (IOConnectCallStructMethod(conn, 2, &in, sizeof(in), &out, &out_sz) != KERN_SUCCESS || out.result != 0) {
        IOServiceClose(conn);
        return;
    }
    uint32_t key_count = out.data32;
    if (key_count > 4096) key_count = 4096;

    s->smc_from_keys_fallback = 1;
    s->smc_ok = 1;
    s->smc_sensor_count = 0;

    for (uint32_t idx = 0; idx < key_count && s->smc_sensor_count < 32; idx++) {
        memset(&in, 0, sizeof(in));
        memset(&out, 0, sizeof(out));
        in.data8 = 8; /* kSMCGetKeyFromIndex */
        in.data32 = idx;
        out_sz = sizeof(out);
        if (IOConnectCallStructMethod(conn, 2, &in, sizeof(in), &out, &out_sz) != KERN_SUCCESS || out.result != 0) {
            continue;
        }
        char k[5];
        unpack_4cc(out.key, k);
        if (k[0] != 'T' && k[0] != 't' && strcmp(k, "mTPL") != 0) continue;

        uint8_t bytes[32] = {0};
        uint32_t dsize = 0, dtype = 0;
        if (smc_read_raw(k, bytes, &dsize, &dtype) != 0) continue;

        if (strcmp(k, "mTPL") == 0 && dsize == 4) {
            int32_t v = 0;
            memcpy(&v, bytes, 4);
            if (v >= 0 && v < 10) {
                M1SmcSensor *sn = &s->smc_sensors[s->smc_sensor_count++];
                snprintf(sn->key, sizeof(sn->key), "%s", k);
                sn->is_mpl = 1;
                sn->int_val = v;
                s->thermal_pressure = v;
            }
            continue;
        }

        float deg_c = 0.0f;
        if (smc_decode_temp_float(bytes, dsize, dtype, &deg_c) == 0) {
            M1SmcSensor *sn = &s->smc_sensors[s->smc_sensor_count++];
            snprintf(sn->key, sizeof(sn->key), "%s", k);
            sn->is_mpl = 0;
            sn->temp_c = deg_c;
            if (deg_c > s->max_die_temp_c) s->max_die_temp_c = deg_c;
        }
    }
    IOServiceClose(conn);
}

static void collect_smc_sensors(M1TelemetrySnapshot *s) {
    io_connect_t conn = MACH_PORT_NULL;
    if (open_uc_quiet("AppleSMCSensorDispatcher", 0, &conn) == KERN_SUCCESS) {
        uint64_t count = 0;
        uint32_t cnt = 1;
        if (IOConnectCallScalarMethod(conn, 0, NULL, 0, &count, &cnt) == KERN_SUCCESS && count > 0) {
            uint32_t keys[15] = {0};
            int32_t temps[15] = {0};
            size_t ksz = sizeof(keys), tsz = sizeof(temps);
            kern_return_t kr1 = IOConnectCallStructMethod(conn, 1, NULL, 0, keys, &ksz);
            kern_return_t kr2 = IOConnectCallStructMethod(conn, 2, NULL, 0, temps, &tsz);
            if (kr1 == KERN_SUCCESS && kr2 == KERN_SUCCESS && ksz >= 4 && tsz >= 4) {
                if (count > 15) count = 15;
                uint64_t max_k = ksz / 4;
                uint64_t max_t = tsz / 4;
                if (count > max_k) count = max_k;
                if (count > max_t) count = max_t;
                s->smc_ok = 1;
                s->smc_sensor_count = 0;
                for (uint64_t i = 0; i < count; i++) {
                    if (temps[i] == -12700 || temps[i] == -1) continue; /* 05e-smc-ioreport-abi.md error sentinel */
                    char k[5];
                    unpack_4cc(keys[i], k);
                    if (strcmp(k, "mTPL") == 0) {
                        M1SmcSensor *sn = &s->smc_sensors[s->smc_sensor_count++];
                        snprintf(sn->key, sizeof(sn->key), "%s", k);
                        sn->is_mpl = 1;
                        sn->int_val = temps[i];
                        s->thermal_pressure = temps[i];
                    } else {
                        float deg_c = 0.0f;
                        memcpy(&deg_c, &temps[i], sizeof(deg_c));
                        if (!isfinite(deg_c) || deg_c < -40.0f || deg_c > 130.0f) continue;
                        M1SmcSensor *sn = &s->smc_sensors[s->smc_sensor_count++];
                        snprintf(sn->key, sizeof(sn->key), "%s", k);
                        sn->is_mpl = 0;
                        sn->temp_c = deg_c;
                        if (deg_c > s->max_die_temp_c) s->max_die_temp_c = deg_c;
                    }
                }
            }
        }
        IOServiceClose(conn);
    }

    if (!s->smc_ok || s->smc_sensor_count == 0) {
        collect_smc_sensors_fallback(s);
    }
}

static int smc_read_charge_status(int *out_bypass, char *out_key, size_t key_sz, uint32_t *out_raw) {
    uint8_t buf[32] = {0};
    uint32_t sz = 0;
    if (smc_read_raw("CHTE", buf, &sz, NULL) == 0 && sz == 4) {
        uint32_t v = 0;
        memcpy(&v, buf, 4);
        if (out_bypass) *out_bypass = (v != 0);
        if (out_key && key_sz > 0) snprintf(out_key, key_sz, "CHTE");
        if (out_raw) *out_raw = v;
        return 0;
    }
    if (smc_read_raw("CH0B", buf, &sz, NULL) == 0 && sz == 1) {
        if (out_bypass) *out_bypass = (buf[0] != 0);
        if (out_key && key_sz > 0) snprintf(out_key, key_sz, "CH0B");
        if (out_raw) *out_raw = (uint32_t)buf[0];
        return 0;
    }
    return -1;
}

static int smc_set_charge_raw(int bypass, int quiet, char *out_key, size_t key_sz) {
    uint8_t buf[32] = {0};
    uint32_t sz = 0;
    int want = (bypass != 0);

    if (smc_read_raw("CHTE", buf, &sz, NULL) == 0 && sz == 4) {
        if (out_key && key_sz > 0) snprintf(out_key, key_sz, "CHTE");
        uint32_t val = want ? 1U : 0U;
        uint8_t w[4];
        memcpy(w, &val, 4);
        if (smc_write_raw("CHTE", w, 4, quiet) != 0) return 1;
        uint8_t rb[32] = {0};
        uint32_t rsz = 0;
        if (smc_read_raw("CHTE", rb, &rsz, NULL) != 0 || rsz != 4) {
            if (!quiet) fprintf(stderr, "%s✗%s CHTE readback failed\n", C_RED, C_RESET);
            return 1;
        }
        uint32_t rv = 0;
        memcpy(&rv, rb, 4);
        if ((rv != 0) != want) {
            if (!quiet) fprintf(stderr, "%s✗%s CHTE write rejected by SMC (readback=%u)\n", C_RED, C_RESET, rv);
            return 1;
        }
        return 0;
    }

    if (smc_read_raw("CH0B", buf, &sz, NULL) == 0 && sz == 1) {
        if (out_key && key_sz > 0) snprintf(out_key, key_sz, "CH0B");
        uint8_t v = want ? 0x02 : 0x00;
        if (smc_write_raw("CH0B", &v, 1, quiet) != 0) return 1;
        (void)smc_write_raw("CH0C", &v, 1, 1);
        uint8_t rb[32] = {0};
        uint32_t rsz = 0;
        if (smc_read_raw("CH0B", rb, &rsz, NULL) == 0 && rsz == 1 && (rb[0] != 0) != want) {
            if (!quiet) fprintf(stderr, "%s✗%s CH0B write rejected by SMC (readback=0x%02x)\n", C_RED, C_RESET, rb[0]);
            return 1;
        }
        return 0;
    }

    return -2;
}

static int cmd_charge(const char *mode) {
    int cur_bypass = 0;
    char key[8] = {0};
    uint32_t raw_val = 0;
    if (smc_read_charge_status(&cur_bypass, key, sizeof(key), &raw_val) != 0) {
        fprintf(stderr, "%s✗%s no battery charge control SMC key ('CHTE'/'CH0B') found on this Mac\n", C_YELLOW, C_RESET);
        return 1;
    }

    if (strcmp(mode, "status") == 0) {
        if (strcmp(key, "CHTE") == 0) {
            printf("  %s•%s AppleSMC Charging Control (CHTE): %s%s%s (u32=%u)\n",
                   C_CYAN, C_RESET, cur_bypass ? C_YELLOW : C_GREEN,
                   cur_bypass ? "BYPASS / charging inhibited (running on AC)" : "NORMAL / charging enabled",
                   C_RESET, raw_val);
        } else {
            printf("  %s•%s AppleSMC Charging Control (CH0B): %s%s%s (u8=0x%02x)\n",
                   C_CYAN, C_RESET, cur_bypass ? C_YELLOW : C_GREEN,
                   cur_bypass ? "BYPASS / charging inhibited (running on AC)" : "NORMAL / charging enabled",
                   C_RESET, (unsigned)(raw_val & 0xffU));
        }
        return 0;
    }

    if (geteuid() != 0 && !is_amfi_disabled()) {
        fprintf(stderr, "%s✗%s 'm1ctl charge %s' requires sudo (run: sudo m1ctl charge %s)\n",
                C_RED, C_RESET, mode, mode);
        return 1;
    }

    int want_bypass = 0;
    if (strcmp(mode, "bypass") == 0) want_bypass = 1;
    else if (strcmp(mode, "normal") == 0) want_bypass = 0;
    else {
        fprintf(stderr, "usage: sudo m1ctl charge <status|bypass|normal>\n");
        return 1;
    }

    if (smc_set_charge_raw(want_bypass, 0, key, sizeof(key)) != 0) return 1;
    if (strcmp(key, "CHTE") == 0) {
        printf("  %s✓%s AppleSMC CHTE = %u → %s%s%s\n",
               C_GREEN, C_RESET, want_bypass ? 1U : 0U, want_bypass ? C_YELLOW : C_GREEN,
               want_bypass ? "BYPASS charging ON (direct AC power)" : "NORMAL charging ON", C_RESET);
    } else {
        uint8_t v = want_bypass ? 0x02 : 0x00;
        printf("  %s✓%s AppleSMC CH0B/CH0C = 0x%02x → %s%s%s\n",
               C_GREEN, C_RESET, v, want_bypass ? C_YELLOW : C_GREEN,
               want_bypass ? "BYPASS charging ON (direct AC power)" : "NORMAL charging ON", C_RESET);
    }
    return 0;
}

static int cmd_smc_sensors(void) {
    M1TelemetrySnapshot s;
    memset(&s, 0, sizeof(s));
    collect_smc_sensors(&s);
    if (!s.smc_ok || s.smc_sensor_count == 0) {
        fprintf(stderr, "%s✗%s SMC thermal sensors unavailable\n", C_RED, C_RESET);
        return 1;
    }

    print_section(s.smc_from_keys_fallback ? "AppleSMC Thermal Sensors (Keys)" : "AppleSMC Thermal Sensors");
    for (int i = 0; i < s.smc_sensor_count; i++) {
        const M1SmcSensor *sn = &s.smc_sensors[i];
        if (sn->is_mpl) {
            printf("  %s[%2d]%s  %s%-6s%s  %s%d%s  %s(thermal pressure level)%s\n",
                   C_DIM, i, C_RESET, C_BOLD, sn->key, C_RESET,
                   sn->int_val > 0 ? C_RED : C_GREEN, sn->int_val, C_RESET, C_DIM, C_RESET);
        } else {
            printf("  %s[%2d]%s  %s%-6s%s  %s%6.2f °C%s  ",
                   C_DIM, i, C_RESET, C_CYAN, sn->key, C_RESET, temp_color(sn->temp_c), sn->temp_c, C_RESET);
            print_bar(sn->temp_c, 105.0, 20, temp_color(sn->temp_c));
            printf("\n");
        }
    }
    return 0;
}

/* ---- 4b. Active Cooling Fan Control (Pro / mini / Studio / iMac / Mac Pro) ---- */
static float decode_fpe2_or_flt(const uint8_t *bytes, uint32_t dsize, uint32_t dtype_u) {
    char dtype[5];
    unpack_4cc(dtype_u, dtype);
    if (strcmp(dtype, "flt ") == 0 && dsize == 4) {
        float f = 0.0f; memcpy(&f, bytes, 4);
        return isfinite(f) ? f : 0.0f;
    }
    if (strcmp(dtype, "fpe2") == 0 && dsize == 2) {
        uint16_t raw = (uint16_t)((bytes[0] << 8) | bytes[1]);
        return (float)raw / 4.0f;
    }
    return 0.0f;
}

static void collect_fans(M1TelemetrySnapshot *s) {
    s->fan_count = 0;
    uint8_t buf[32] = {0};
    uint32_t sz = 0, dtype = 0;
    if (smc_read_raw("FNum", buf, &sz, &dtype) == 0 && sz >= 1) {
        int n = (int)buf[0];
        if (n > 4) n = 4;
        for (int i = 0; i < n; i++) {
            M1FanInfo *f = &s->fans[s->fan_count];
            f->index = i;
            char k[5];
            snprintf(k, sizeof(k), "F%dAc", i);
            if (smc_read_raw(k, buf, &sz, &dtype) == 0) f->actual_rpm = decode_fpe2_or_flt(buf, sz, dtype);
            snprintf(k, sizeof(k), "F%dMn", i);
            if (smc_read_raw(k, buf, &sz, &dtype) == 0) f->min_rpm = decode_fpe2_or_flt(buf, sz, dtype);
            snprintf(k, sizeof(k), "F%dMx", i);
            if (smc_read_raw(k, buf, &sz, &dtype) == 0) f->max_rpm = decode_fpe2_or_flt(buf, sz, dtype);
            snprintf(k, sizeof(k), "F%dTg", i);
            if (smc_read_raw(k, buf, &sz, &dtype) == 0) f->target_rpm = decode_fpe2_or_flt(buf, sz, dtype);
            snprintf(k, sizeof(k), "F%dMd", i);
            if (smc_read_raw(k, buf, &sz, &dtype) == 0 && sz >= 1) f->manual_mode = (buf[0] != 0);
            s->fan_count++;
        }
    } else {
        /* Fallback: ApplePMPThermalUserClient Sel 1 (_getRPM) */
        io_connect_t conn = MACH_PORT_NULL;
        if (open_uc_quiet("ApplePMPThermal", 0, &conn) == KERN_SUCCESS) {
            uint64_t rpm = 0;
            uint32_t cnt = 1;
            if (IOConnectCallScalarMethod(conn, 1, NULL, 0, &rpm, &cnt) == KERN_SUCCESS) {
                s->fans[0].index = 0;
                s->fans[0].actual_rpm = (float)rpm;
                s->fan_count = 1;
            }
            IOServiceClose(conn);
        }
    }
}

static int set_fans_impl(const char *mode_or_rpm, int quiet, char *msg_buf, size_t msg_sz) {
    M1TelemetrySnapshot tmp;
    memset(&tmp, 0, sizeof(tmp));
    collect_fans(&tmp);
    if (tmp.fan_count == 0) {
        if (msg_buf) snprintf(msg_buf, msg_sz, "No active cooling fans on this Mac (fanless)");
        if (!quiet) printf("  %s•%s No active cooling fans detected (fanless Mac)\n", C_DIM, C_RESET);
        return 0;
    }

    int is_auto = (strcmp(mode_or_rpm, "auto") == 0);
    int is_max = (strcmp(mode_or_rpm, "max") == 0);
    double req_rpm = 0.0;
    if (!is_auto && !is_max) {
        if (parse_double_strict(mode_or_rpm, &req_rpm) != 0 || req_rpm < 0.0 || req_rpm > 15000.0) {
            if (msg_buf) snprintf(msg_buf, msg_sz, "Invalid fan target '%s'", mode_or_rpm);
            if (!quiet) fprintf(stderr, "%s✗%s fan target must be auto|max|<rpm>\n", C_RED, C_RESET);
            return 1;
        }
    }

    int any_ok = 0;
    for (int i = 0; i < tmp.fan_count; i++) {
        char kmd[5], ktg[5];
        snprintf(kmd, sizeof(kmd), "F%dMd", i);
        snprintf(ktg, sizeof(ktg), "F%dTg", i);
        if (is_auto) {
            uint8_t m = 0;
            if (smc_write_raw(kmd, &m, 1, quiet) == 0) any_ok = 1;
        } else {
            float target = is_max ? (tmp.fans[i].max_rpm > 0 ? tmp.fans[i].max_rpm : 6000.0f) : (float)req_rpm;
            if (tmp.fans[i].min_rpm > 0 && target < tmp.fans[i].min_rpm) target = tmp.fans[i].min_rpm;
            if (tmp.fans[i].max_rpm > 0 && target > tmp.fans[i].max_rpm) target = tmp.fans[i].max_rpm;
            uint8_t m = 1;
            if (smc_write_raw(kmd, &m, 1, quiet) == 0) {
                uint8_t rb[32] = {0}; uint32_t rsz = 0, rtype = 0;
                if (smc_read_raw(ktg, rb, &rsz, &rtype) == 0 && rsz == 4) {
                    if (smc_write_raw(ktg, (const uint8_t *)&target, 4, quiet) == 0) any_ok = 1;
                } else if (rsz == 2) {
                    uint16_t fpe2 = (uint16_t)llround(target * 4.0);
                    uint8_t w[2] = { (uint8_t)(fpe2 >> 8), (uint8_t)(fpe2 & 0xff) };
                    if (smc_write_raw(ktg, w, 2, quiet) == 0) any_ok = 1;
                }
            }
        }
    }

    if (!any_ok && !is_auto) {
        io_connect_t conn = MACH_PORT_NULL;
        if (open_uc_quiet("ApplePMPThermal", 0, &conn) == KERN_SUCCESS) {
            uint64_t rpm = is_max ? 6500ULL : (uint64_t)llround(req_rpm);
            if (IOConnectCallScalarMethod(conn, 0, &rpm, 1, NULL, 0) == KERN_SUCCESS) any_ok = 1;
            IOServiceClose(conn);
        }
    }

    if (!any_ok) {
        if (msg_buf) snprintf(msg_buf, msg_sz, "Fan control write failed (check sudo/AMFI)");
        return 1;
    }
    if (msg_buf) snprintf(msg_buf, msg_sz, "Fans -> %s", mode_or_rpm);
    if (!quiet) printf("  %s✓%s Fan mode -> %s%s%s\n", C_GREEN, C_RESET, C_CYAN, mode_or_rpm, C_RESET);
    return 0;
}

int m1_set_fan_quiet(const char *mode_or_rpm, char *msg_buf, size_t msg_sz) {
    if (geteuid() != 0 && !is_amfi_disabled()) {
        snprintf(msg_buf, msg_sz, "Requires root — press 's' for sudo");
        return 1;
    }
    return set_fans_impl(mode_or_rpm, 1, msg_buf, msg_sz);
}

static int cmd_fan(const char *arg) {
    if (!arg || strcmp(arg, "status") == 0) {
        M1TelemetrySnapshot s;
        memset(&s, 0, sizeof(s));
        collect_fans(&s);
        print_section("Active Cooling Fans");
        if (s.fan_count == 0) {
            printf("  %s(no fans detected — passive / fanless chassis)%s\n", C_DIM, C_RESET);
            return 0;
        }
        for (int i = 0; i < s.fan_count; i++) {
            const M1FanInfo *f = &s.fans[i];
            printf("  Fan #%d: %s%.0f RPM%s  (range %.0f..%.0f, target %.0f, mode=%s)\n",
                   f->index, C_CYAN, f->actual_rpm, C_RESET,
                   f->min_rpm, f->max_rpm, f->target_rpm, f->manual_mode ? "manual" : "auto");
        }
        return 0;
    }
    if (geteuid() != 0 && !is_amfi_disabled()) {
        fprintf(stderr, "%s✗%s 'm1ctl fan %s' requires sudo\n", C_RED, C_RESET, arg);
        return 1;
    }
    return set_fans_impl(arg, 0, NULL, 0);
}

/* ---- 5. libIOReport Power Sampler ---- */
static int sample_ioreport_power(int ms, M1PowerRail *rails, int max_rails, int *out_count,
                                 double *pcpu_w, double *ecpu_w, double *cpu_w, double *gpu_w, double *pkg_w) {
    if (ms < 50 || ms > 10000) ms = 250;
    CFMutableDictionaryRef ch = IOReportCopyChannelsInGroup(CFSTR("Energy Model"), NULL, 0, NULL, 0);
    if (!ch) return 1;
    CFMutableDictionaryRef subbed = NULL;
    IOReportSubscriptionRef sub = IOReportCreateSubscription(NULL, ch, &subbed, 0, NULL);
    CFRelease(ch);
    if (!sub || !subbed) {
        if (subbed) CFRelease(subbed);
        if (sub) CFRelease(sub);
        return 1;
    }

    uint64_t t1 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    CFDictionaryRef s1 = IOReportCreateSamples(sub, subbed, NULL);
    usleep((useconds_t)ms * 1000);
    CFDictionaryRef s2 = IOReportCreateSamples(sub, subbed, NULL);
    uint64_t t2 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    CFDictionaryRef delta = (s1 && s2) ? IOReportCreateSamplesDelta(s1, s2, NULL) : NULL;
    if (s1) CFRelease(s1);
    if (s2) CFRelease(s2);
    if (!delta) { CFRelease(subbed); CFRelease(sub); return 1; }

    double sec = (t2 > t1) ? (double)(t2 - t1) / 1e9 : ((double)ms / 1000.0);
    if (sec <= 0.001) sec = (double)ms / 1000.0;
    __block int rcnt = 0;
    __block double b_pcpu = 0, b_ecpu = 0, b_cpu = 0, b_gpu = 0, b_pkg = 0, b_other = 0;

    IOReportIterate(delta, ^int(IOReportSampleRef sample) {
        if (IOReportChannelGetFormat(sample) != 1) return 0;
        CFStringRef cname = IOReportChannelGetChannelName(sample);
        CFStringRef ulabel = IOReportChannelGetUnitLabel(sample);
        char nbuf[64] = "?", ubuf[32] = "";
        if (cname) CFStringGetCString(cname, nbuf, sizeof(nbuf), kCFStringEncodingUTF8);
        if (ulabel) CFStringGetCString(ulabel, ubuf, sizeof(ubuf), kCFStringEncodingUTF8);
        /* Skip 80+ per-P-state residency DTL channels so GPU/ANE/DRAM aren't crowded out */
        if (strstr(nbuf, "DTL") != NULL) return 0;

        int64_t val = IOReportSimpleGetIntegerValue(sample, NULL);
        if (val > 0 && (strstr(nbuf, "CPU") || strstr(nbuf, "GPU") || strstr(nbuf, "ANE") ||
                        strstr(nbuf, "DRAM") || strstr(nbuf, "Package"))) {
            double mw = 0.0;
            if (strcmp(ubuf, "nJ") == 0) mw = (double)val / 1e6 / sec;
            else if (strcmp(ubuf, "uJ") == 0) mw = (double)val / 1e3 / sec;
            else if (strcmp(ubuf, "mJ") == 0) mw = (double)val / sec;
            else if (strcmp(ubuf, "J") == 0) mw = (double)val * 1e3 / sec;
            else if (strcmp(ubuf, "pJ") == 0) mw = (double)val / 1e9 / sec;
            if (mw > 0.0) {
                if (rails && rcnt < max_rails) {
                    strncpy(rails[rcnt].name, nbuf, sizeof(rails[rcnt].name) - 1);
                    rails[rcnt].name[sizeof(rails[rcnt].name) - 1] = '\0';
                    rails[rcnt].mw = mw;
                    rcnt++;
                }
                if (strcmp(nbuf, "PCPU") == 0 || (strncmp(nbuf, "DIE", 3) == 0 && strstr(nbuf, "PCPU") && strlen(nbuf) <= 12)) {
                    b_pcpu += mw / 1000.0;
                } else if (strcmp(nbuf, "ECPU") == 0 || (strncmp(nbuf, "DIE", 3) == 0 && strstr(nbuf, "ECPU") && strlen(nbuf) <= 12)) {
                    b_ecpu += mw / 1000.0;
                } else if (strstr(nbuf, "CPU Energy") != NULL) {
                    b_cpu += mw / 1000.0;
                } else if (strstr(nbuf, "GPU Energy") != NULL) {
                    b_gpu += mw / 1000.0;
                } else if (strstr(nbuf, "Package") != NULL) {
                    b_pkg += mw / 1000.0;
                } else if (strstr(nbuf, "ANE") != NULL || strstr(nbuf, "DRAM") != NULL) {
                    b_other += mw / 1000.0;
                }
            }
        }
        return 0;
    });

    if (b_cpu <= 0.0) b_cpu = b_pcpu + b_ecpu;
    if (b_pkg <= 0.0) b_pkg = b_cpu + b_gpu + b_other;
    if (out_count) *out_count = rcnt;
    if (pcpu_w) *pcpu_w = b_pcpu;
    if (ecpu_w) *ecpu_w = b_ecpu;
    if (cpu_w) *cpu_w = b_cpu;
    if (gpu_w) *gpu_w = b_gpu;
    if (pkg_w) *pkg_w = b_pkg;

    CFRelease(delta);
    CFRelease(subbed);
    CFRelease(sub);
    return 0;
}

static int cmd_power(int ms) {
    if (ms < 100 || ms > 10000) ms = 500;
    M1PowerRail rails[48];
    int rcnt = 0;
    double pcpu_w = 0, ecpu_w = 0, cpu_w = 0, gpu_w = 0, pkg_w = 0;
    if (sample_ioreport_power(ms, rails, 48, &rcnt, &pcpu_w, &ecpu_w, &cpu_w, &gpu_w, &pkg_w) != 0) {
        fprintf(stderr, "%s✗%s IOReport power sampling failed\n", C_RED, C_RESET);
        return 1;
    }

    char title[64];
    snprintf(title, sizeof(title), "IOReport Energy Model (%d ms window)", ms);
    print_section(title);
    for (int i = 0; i < rcnt; i++) {
        const char *col = (rails[i].mw > 8000.0) ? C_RED : (rails[i].mw > 3000.0 ? C_YELLOW : C_CYAN);
        printf("  %-24s %s%8.2f mW%s  ", rails[i].name, col, rails[i].mw, C_RESET);
        print_bar(rails[i].mw, 15000.0, 22, col);
        printf("\n");
    }
    printf("\n  %sSummary:%s P-Core %s%.2fW%s · E-Core %s%.2fW%s · GPU %s%.2fW%s · %sSoC %.2fW%s\n",
           C_DIM, C_RESET, C_CYAN, pcpu_w, C_RESET, C_GREEN, ecpu_w, C_RESET,
           C_MAGENTA, gpu_w, C_RESET, C_BOLD, pkg_w, C_RESET);
    return 0;
}

/* ---- 6. ApplePMGR FixedFreq (Multi-Die + Domain Validation + Actual Readback) ---- */
static int pmgr_fixed_freq_raw(const char *domain, uint32_t mhz, uint32_t *out_actual_mhz) {
    if (!domain || !domain[0]) return -1;

    /* Validate against CPU domains discovered in IODeviceTree perf-domains */
    M1TelemetrySnapshot topo;
    memset(&topo, 0, sizeof(topo));
    discover_topology(&topo);
    int is_valid_cpu = 0;
    for (int i = 0; i < topo.cpu_domain_count; i++) {
        if (strcmp(topo.cpu_domains[i].name, domain) == 0) { is_valid_cpu = 1; break; }
    }
    if (!is_valid_cpu) {
        return -2; /* Non-CPU domains (SOC/DCS/ANE/DISP) are hardware no-ops in ApplePMGR */
    }

    CFMutableDictionaryRef match = IOServiceMatching("ApplePMGR");
    if (!match) return -1;
    io_iterator_t iter = MACH_PORT_NULL;
    if (IOServiceGetMatchingServices(kIOMainPortDefault, match, &iter) != KERN_SUCCESS) return -1;

    char prop[64];
    snprintf(prop, sizeof(prop), "ApplePMGR%sFixedFreq", domain);
    CFStringRef k = CFStringCreateWithCString(kCFAllocatorDefault, prop, kCFStringEncodingUTF8);
    int64_t mhz64 = (int64_t)mhz;
    CFNumberRef v = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt64Type, &mhz64);
    CFMutableDictionaryRef dict = CFDictionaryCreateMutable(
        kCFAllocatorDefault, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    if (!k || !v || !dict) {
        if (k) CFRelease(k);
        if (v) CFRelease(v);
        if (dict) CFRelease(dict);
        IOObjectRelease(iter);
        return -1;
    }
    CFDictionarySetValue(dict, k, v);

    int count = 0;
    kern_return_t last_kr = kIOReturnNotFound;
    uint32_t actual = mhz;
    io_service_t svc;
    while ((svc = IOIteratorNext(iter)) != MACH_PORT_NULL) {
        kern_return_t kr = IORegistryEntrySetCFProperties(svc, dict);
        if (kr == KERN_SUCCESS) {
            count++;
            CFTypeRef rb = IORegistryEntryCreateCFProperty(svc, k, kCFAllocatorDefault, 0);
            if (rb && CFGetTypeID(rb) == CFNumberGetTypeID()) {
                int64_t tmp = 0;
                if (CFNumberGetValue((CFNumberRef)rb, kCFNumberSInt64Type, &tmp) && tmp >= 0 && tmp <= UINT32_MAX) {
                    actual = (uint32_t)tmp;
                }
            }
            if (rb) CFRelease(rb);
        } else {
            last_kr = kr;
        }
        IOObjectRelease(svc);
    }
    CFRelease(dict); CFRelease(v); CFRelease(k); IOObjectRelease(iter);
    if (count == 0) return (int)last_kr;
    if (out_actual_mhz) *out_actual_mhz = actual;
    return 0;
}

static int cmd_pmgr_fixed_freq(const char *domain, uint32_t mhz) {
    uint32_t actual = mhz;
    int rc = pmgr_fixed_freq_raw(domain, mhz, &actual);
    if (rc == -2) {
        fprintf(stderr, "%s✗%s '%s' is not a hardware-enforced CPU PMGR domain (use 'm1ctl pmp dvfs-set' for SOC/DCS/DISP)\n",
                C_RED, C_RESET, domain);
        return 1;
    }
    if (rc != 0) {
        fprintf(stderr, "%s✗%s ApplePMGR%sFixedFreq failed: 0x%08x\n", C_RED, C_RESET, domain, (unsigned)rc);
        return 1;
    }
    printf("  %s✓%s ApplePMGR%sFixedFreq = %s%u MHz%s (%s)\n",
           C_GREEN, C_RESET, domain, C_CYAN, actual, C_RESET, actual == 0 ? "unlocked" : "fixed");
    return 0;
}

/* ---- 6b. AGX / IOGPU Hardware Performance Controls ---- */
static int agx_pstate_raw(uint32_t op, uint32_t level, uint32_t *out_val, io_connect_t *keep_conn) {
    io_connect_t conn = (keep_conn && *keep_conn != MACH_PORT_NULL) ? *keep_conn : MACH_PORT_NULL;
    int close_after = (keep_conn == NULL);
    if (conn == MACH_PORT_NULL) {
        io_service_t svc = find_service("AGXAccelerator");
        if (!svc) return -1;
        kern_return_t kr = IOServiceOpen(svc, mach_task_self(), 5, &conn); /* type 5 = AGXDeviceUserClient */
        IOObjectRelease(svc);
        if (kr != KERN_SUCCESS) return (int)kr;
    }

    uint32_t in[2] = { op, level };
    uint32_t out[2] = { 0, 0 };
    size_t out_sz = sizeof(out);
    kern_return_t kr = IOConnectCallStructMethod(conn, 269, in, sizeof(in), out, &out_sz);
    if (keep_conn) {
        if (kr == KERN_SUCCESS && op == 1 && level != 4) {
            *keep_conn = conn;
            close_after = 0;
        } else if (close_after) {
            IOServiceClose(conn);
        }
    }
    if (close_after) IOServiceClose(conn);
    if (kr != KERN_SUCCESS) return (int)kr;
    if (out_val) *out_val = out[0];
    return 0;
}

static int agx_set_gpu_utilization_raw(uint32_t pct, uint32_t perfmax_q16) {
    io_service_t svc = find_service("AGXAccelerator");
    if (!svc) return -1;
    CFMutableDictionaryRef dict = CFDictionaryCreateMutable(
        kCFAllocatorDefault, 4, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    if (!dict) { IOObjectRelease(svc); return -2; }

    int64_t tgt64 = (int64_t)pct;
    int64_t pm64  = (int64_t)perfmax_q16;
    CFNumberRef num_tgt = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt64Type, &tgt64);
    CFNumberRef num_pm  = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt64Type, &pm64);
    if (num_tgt) {
        CFDictionarySetValue(dict, CFSTR("SetMaxGPUUtilization"), kCFBooleanTrue);
        CFDictionarySetValue(dict, CFSTR("Target"), num_tgt);
        CFRelease(num_tgt);
    }
    if (num_pm) {
        CFDictionarySetValue(dict, CFSTR("SetCLTMPerfMax"), kCFBooleanTrue);
        CFDictionarySetValue(dict, CFSTR("PerfMaxTarget"), num_pm);
        CFRelease(num_pm);
    }
    kern_return_t kr = IORegistryEntrySetCFProperties(svc, dict);
    CFRelease(dict);
    IOObjectRelease(svc);
    return (kr == KERN_SUCCESS) ? 0 : (int)kr;
}

static int agx_set_clpc_deadline_effort(uint32_t q16) {
    io_service_t svc = find_service("AGXAccelerator");
    if (!svc) return -1;
    int64_t v64 = (int64_t)q16;
    CFNumberRef num = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt64Type, &v64);
    CFMutableDictionaryRef dict = CFDictionaryCreateMutable(
        kCFAllocatorDefault, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    if (!num || !dict) {
        if (num) CFRelease(num);
        if (dict) CFRelease(dict);
        IOObjectRelease(svc);
        return -2;
    }
    CFDictionarySetValue(dict, CFSTR("SetCLPCDeadlineControlEffort"), num);
    kern_return_t kr = IORegistryEntrySetCFProperties(svc, dict);
    CFRelease(dict);
    CFRelease(num);
    IOObjectRelease(svc);
    return (kr == KERN_SUCCESS) ? 0 : (int)kr;
}

static int agx_set_fast_die_temp_raw(int celsius) {
    io_service_t svc = find_service("AGXAccelerator");
    if (!svc) return -1;
    int64_t v64 = (int64_t)celsius;
    CFNumberRef num = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt64Type, &v64);
    CFMutableDictionaryRef dict = CFDictionaryCreateMutable(
        kCFAllocatorDefault, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    if (!num || !dict) {
        if (num) CFRelease(num);
        if (dict) CFRelease(dict);
        IOObjectRelease(svc);
        return -2;
    }
    CFDictionarySetValue(dict, CFSTR("SetLifetimeServoFastDieTemperatureTarget"), num);
    kern_return_t kr = IORegistryEntrySetCFProperties(svc, dict);
    CFRelease(dict);
    CFRelease(num);
    IOObjectRelease(svc);
    if (kr == KERN_SUCCESS || kr == kIOReturnUnsupported) return 0;
    return (int)kr;
}

int m1_gpu_purge_quiet(char *msg_buf, size_t msg_sz) {
    io_service_t svc = find_service("AGXAccelerator");
    if (!svc) svc = find_service("IOGPU");
    if (!svc) {
        if (msg_buf) snprintf(msg_buf, msg_sz, "AGXAccelerator not found");
        return 1;
    }
    io_connect_t conn = MACH_PORT_NULL;
    kern_return_t kr = IOServiceOpen(svc, mach_task_self(), 0x21, &conn); /* IOGPUMemoryInfoUserClient */
    IOObjectRelease(svc);
    if (kr != KERN_SUCCESS) {
        if (msg_buf) snprintf(msg_buf, msg_sz, "IOGPUMemoryInfoUserClient failed: 0x%08x (needs AMFI off)", kr);
        return 1;
    }
    kr = IOConnectCallScalarMethod(conn, 2, NULL, 0, NULL, 0); /* s_purge_all_vid_memory */
    IOServiceClose(conn);
    if (kr != KERN_SUCCESS) {
        if (msg_buf) snprintf(msg_buf, msg_sz, "GPU VRAM purge failed: 0x%08x", kr);
        return 1;
    }
    if (msg_buf) snprintf(msg_buf, msg_sz, "Purged idle wired GPU VRAM allocations");
    return 0;
}

int m1_set_gpu_pstate_quiet(const char *mode, char *msg_buf, size_t msg_sz) {
    uint32_t lvl = 4;
    if (strcmp(mode, "off") == 0) lvl = 4;
    else if (strcmp(mode, "min") == 0) lvl = 1;
    else if (strcmp(mode, "mid") == 0) lvl = 2;
    else if (strcmp(mode, "max") == 0) lvl = 3;
    else {
        if (msg_buf) snprintf(msg_buf, msg_sz, "GPU pstate must be off|min|mid|max");
        return 1;
    }
    io_connect_t c = MACH_PORT_NULL;
    int rc = agx_pstate_raw(1, lvl, NULL, (lvl == 4) ? NULL : &c);
    if (rc != 0) {
        if (msg_buf) snprintf(msg_buf, msg_sz, "AGX Sel 269 failed: 0x%08x (needs AMFI off)", (unsigned)rc);
        return 1;
    }
    if (c != MACH_PORT_NULL) {
        /* Note: kernel releases assertion when UserClient closes; keepalive holds it for 'profile high'. */
        IOServiceClose(c);
    }
    if (msg_buf) snprintf(msg_buf, msg_sz, "AGX performanceStateControl -> %s", mode);
    return 0;
}

static void collect_gpu_stats(M1TelemetrySnapshot *s) {
    io_service_t svc = find_service("AGXAccelerator");
    if (!svc) return;
    CFTypeRef ps = IORegistryEntryCreateCFProperty(svc, CFSTR("PerformanceStatistics"), kCFAllocatorDefault, 0);
    if (ps && CFGetTypeID(ps) == CFDictionaryGetTypeID()) {
        CFDictionaryRef d = (CFDictionaryRef)ps;
        CFNumberRef util = CFDictionaryGetValue(d, CFSTR("Device Utilization %"));
        CFNumberRef inuse = CFDictionaryGetValue(d, CFSTR("In use system memory"));
        CFNumberRef alloc = CFDictionaryGetValue(d, CFSTR("Alloc system memory"));
        int64_t v = 0;
        if (util && CFGetTypeID(util) == CFNumberGetTypeID() && CFNumberGetValue(util, kCFNumberSInt64Type, &v)) {
            s->gpu_util_pct = (int)v;
        }
        if (inuse && CFGetTypeID(inuse) == CFNumberGetTypeID() && CFNumberGetValue(inuse, kCFNumberSInt64Type, &v)) {
            s->gpu_inuse_mb = (double)v / (1024.0 * 1024.0);
        }
        if (alloc && CFGetTypeID(alloc) == CFNumberGetTypeID() && CFNumberGetValue(alloc, kCFNumberSInt64Type, &v)) {
            s->gpu_alloc_mb = (double)v / (1024.0 * 1024.0);
        }
        s->gpu_stats_ok = 1;
    }
    if (ps) CFRelease(ps);
    IOObjectRelease(svc);

    uint32_t qval = 0;
    if (agx_pstate_raw(2, 0, &qval, NULL) == 0) {
        s->gpu_pstate_active = (int)qval;
    } else {
        s->gpu_pstate_active = -1;
    }
}

static int cmd_gpu(int argc, char **argv) {
    const char *sub = (argc >= 3) ? argv[2] : "status";
    if (strcmp(sub, "status") == 0) {
        M1TelemetrySnapshot s;
        memset(&s, 0, sizeof(s));
        collect_gpu_stats(&s);
        print_section("AGX / IOGPU Status");
        if (s.gpu_stats_ok) {
            printf("  Device Utilization : %s%d%%%s\n", C_CYAN, s.gpu_util_pct, C_RESET);
            printf("  In-Use System Mem  : %s%.1f MB%s (Allocated %.1f MB)\n",
                   C_CYAN, s.gpu_inuse_mb, C_RESET, s.gpu_alloc_mb);
        } else {
            printf("  %s(AGXAccelerator PerformanceStatistics unavailable)%s\n", C_DIM, C_RESET);
        }
        if (s.gpu_pstate_active >= 0) {
            printf("  Sustained P-State  : %s%d%s\n",
                   s.gpu_pstate_active ? C_MAGENTA : C_DIM, s.gpu_pstate_active, C_RESET);
        }
        return 0;
    } else if (strcmp(sub, "purge") == 0) {
        char msg[160] = {0};
        if (m1_gpu_purge_quiet(msg, sizeof(msg)) != 0) {
            fprintf(stderr, "%s✗%s %s\n", C_RED, C_RESET, msg);
            return 1;
        }
        printf("  %s✓%s %s\n", C_GREEN, C_RESET, msg);
        return 0;
    } else if (strcmp(sub, "pstate") == 0 && argc >= 4) {
        char msg[160] = {0};
        if (m1_set_gpu_pstate_quiet(argv[3], msg, sizeof(msg)) != 0) {
            fprintf(stderr, "%s✗%s %s\n", C_RED, C_RESET, msg);
            return 1;
        }
        printf("  %s✓%s %s (note: released when process exits; 'profile high' holds via keepalive)\n",
               C_GREEN, C_RESET, msg);
        return 0;
    } else if (strcmp(sub, "power") == 0 && argc >= 4) {
        if (geteuid() != 0) { fprintf(stderr, "%s✗%s 'm1ctl gpu power' requires sudo\n", C_RED, C_RESET); return 1; }
        uint32_t pct = 100;
        if (strcmp(argv[3], "reset") != 0) {
            if (parse_u32_strict(argv[3], &pct) != 0 || pct > 100) {
                fprintf(stderr, "%s✗%s gpu power pct must be [0..100] or 'reset'\n", C_RED, C_RESET);
                return 1;
            }
        }
        uint32_t pm_q16 = (pct >= 100) ? 0x10000U : (uint32_t)((pct * 65536ULL) / 100ULL);
        if (agx_set_gpu_utilization_raw(pct, pm_q16) != 0) {
            fprintf(stderr, "%s✗%s AGXAccelerator::setProperties failed\n", C_RED, C_RESET);
            return 1;
        }
        printf("  %s✓%s AGX GPU MaxUtilization=%u%%  PerfMax=0x%x\n", C_GREEN, C_RESET, pct, pm_q16);
        return 0;
    }
    fprintf(stderr, "usage: m1ctl gpu <status|purge|pstate <off|min|mid|max>|power <0..100|reset>>\n");
    return 1;
}

/* ---- 7. Background Daemon E-Core Isolation & Profiles ---- */
#define M1CTL_PROC_FLAG_ANY_BG 0x18000U /* PROC_FLAG_DARWINBG (0x8000) | PROC_FLAG_EXT_DARWINBG (0x10000) */
#define M1CTL_ISOLATE_PIDFILE  "/var/run/m1ctl-isolated.pids"

static char g_extra_daemons[128][96];
static size_t g_extra_daemons_cnt = 0;
static int g_extra_daemons_loaded = 0;

static void load_extra_daemons_once(void) {
    if (g_extra_daemons_loaded) return;
    g_extra_daemons_loaded = 1;
    FILE *f = fopen("/etc/m1ctl-isolate.conf", "r");
    if (!f) return;
    char line[512];
    while (g_extra_daemons_cnt < 128 && fgets(line, sizeof(line), f)) {
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '#' || *p == '\0' || *p == '\n' || *p == '\r') continue;
        size_t l = strcspn(p, "\r\n \t");
        if (l == 0) continue;
        if (l >= sizeof(g_extra_daemons[0])) l = sizeof(g_extra_daemons[0]) - 1;
        memcpy(g_extra_daemons[g_extra_daemons_cnt], p, l);
        g_extra_daemons[g_extra_daemons_cnt][l] = '\0';
        g_extra_daemons_cnt++;
    }
    fclose(f);
}

static int is_noisy_daemon(const char *comm) {
    if (!comm || !comm[0]) return 0;
    static const char *const exact[] = {
        "mds", "mds_stores", "mdworker", "mdworker_shared", "corespotlightd", "spotlightknowledged", "mdsync",
        "photoanalysisd", "mediaanalysisd", "photolibraryd", "siriknowledged", "knowledge-agent",
        "biomesyncd", "duetexpertd", "suggestd", "triald", "proactiveeventtrackerd",
        "backupd", "backupd-helper", "bird", "cloudd", "cloudphotod",
        "softwareupdated", "suhelperd", "mobileassetd", "nsurlsessiond",
        "MobileDeviceUpdater", "AMPDeviceDiscoveryAgent",
        "analyticsd", "diagnosticd", "osanalyticshelper", "ReportCrash",
        "symptomsd", "spindump", "tailspind", "deleted", "CacheDelete", "apfsd"
    };
    for (size_t i = 0; i < sizeof(exact) / sizeof(exact[0]); i++) {
        if (strcmp(comm, exact[i]) == 0) return 1;
    }
    if (strncmp(comm, "mdworker", 8) == 0) return 1;

    load_extra_daemons_once();
    for (size_t i = 0; i < g_extra_daemons_cnt; i++) {
        if (g_extra_daemons[i][0] == '*') {
            const char *suf = g_extra_daemons[i] + 1;
            size_t sl = strlen(suf), cl = strlen(comm);
            if (sl > 0 && cl >= sl && strcmp(comm + cl - sl, suf) == 0) return 1;
        } else if (strcmp(comm, g_extra_daemons[i]) == 0) {
            return 1;
        }
    }
    return 0;
}

static int pid_in_array(pid_t pid, const pid_t *arr, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (arr[i] == pid) return 1;
    }
    return 0;
}

static int isolate_run(int mode, int quiet, int *out_bg, int *out_total, int *out_changed) {
    if (mode >= 0 && geteuid() != 0) {
        if (!quiet) fprintf(stderr, "%s✗%s 'm1ctl isolate %s' requires sudo\n", C_RED, C_RESET, mode ? "on" : "off");
        return 1;
    }
    int n_est = proc_listallpids(NULL, 0);
    if (n_est <= 0) return 1;
    int cap = n_est + 256;
    pid_t *pids = malloc((size_t)cap * sizeof(pid_t));
    if (!pids) return 1;
    int count = proc_listallpids(pids, cap * (int)sizeof(pid_t));
    if (count < 0) count = 0;
    if (count > cap) count = cap;

    /* Load previously m1ctl-isolated PIDs so 'off' never strips stock launchd BG daemons */
    pid_t tracked[512];
    size_t tracked_cnt = 0;
    FILE *tf = fopen(M1CTL_ISOLATE_PIDFILE, "r");
    if (tf) {
        long lp = 0;
        while (tracked_cnt < 512 && fscanf(tf, "%ld", &lp) == 1) {
            if (lp > 1) tracked[tracked_cnt++] = (pid_t)lp;
        }
        fclose(tf);
    }

    int matched = 0, changed = 0, bg_now = 0;
    for (int i = 0; i < count; i++) {
        if (pids[i] <= 1) continue;
        struct proc_bsdinfo bi = {0};
        if (proc_pidinfo(pids[i], PROC_PIDTBSDINFO, 0, &bi, sizeof(bi)) <= 0) continue;
        char pathbuf[PROC_PIDPATHINFO_MAXSIZE] = {0};
        const char *base = NULL;
        if (proc_pidpath(pids[i], pathbuf, sizeof(pathbuf)) > 0) {
            const char *slash = strrchr(pathbuf, '/');
            base = slash ? slash + 1 : pathbuf;
        }
        const char *cname = base && base[0] ? base : (bi.pbi_name[0] ? bi.pbi_name : bi.pbi_comm);
        if (!is_noisy_daemon(cname) && !is_noisy_daemon(bi.pbi_name) && !is_noisy_daemon(bi.pbi_comm)) continue;
        matched++;
        int is_bg = (bi.pbi_flags & M1CTL_PROC_FLAG_ANY_BG) != 0;
        if (mode < 0) {
            if (!quiet) {
                printf("  pid=%-6d %-26s %s[%s]%s\n", pids[i], cname,
                       is_bg ? C_GREEN : C_DIM, is_bg ? "BG/E-core" : "normal", C_RESET);
            }
            if (is_bg) bg_now++;
        } else if (mode == 1) {
            if (!is_bg && setpriority(PRIO_DARWIN_PROCESS, pids[i], PRIO_DARWIN_BG) == 0) {
                changed++;
                bg_now++;
                if (tracked_cnt < 512 && !pid_in_array(pids[i], tracked, tracked_cnt)) {
                    tracked[tracked_cnt++] = pids[i];
                }
            } else if (is_bg) {
                bg_now++;
            }
        } else {
            if (is_bg && (tracked_cnt == 0 || pid_in_array(pids[i], tracked, tracked_cnt))) {
                if (setpriority(PRIO_DARWIN_PROCESS, pids[i], 0) == 0) {
                    changed++;
                } else {
                    bg_now++;
                }
            } else if (is_bg) {
                bg_now++;
            }
        }
    }
    free(pids);

    if (mode == 1) {
        FILE *wf = fopen(M1CTL_ISOLATE_PIDFILE, "w");
        if (wf) {
            for (size_t i = 0; i < tracked_cnt; i++) fprintf(wf, "%d\n", (int)tracked[i]);
            fclose(wf);
        }
    } else if (mode == 0) {
        unlink(M1CTL_ISOLATE_PIDFILE);
    }

    if (out_bg) *out_bg = bg_now;
    if (out_total) *out_total = matched;
    if (out_changed) *out_changed = changed;
    if (!quiet) {
        if (mode < 0) {
            printf("\n  %s•%s Isolate status: %s%d/%d%s noisy background daemons pinned to E-cores\n",
                   C_CYAN, C_RESET, C_BOLD, bg_now, matched, C_RESET);
        } else if (mode == 1) {
            printf("  %s✓%s XNU QoS isolate: %d/%d background daemons pinned to E-cores (%d newly pinned)\n",
                   C_GREEN, C_RESET, bg_now, matched, changed);
        } else {
            printf("  %s✓%s XNU QoS isolate: %d m1ctl-pinned background daemons restored to normal\n",
                   C_GREEN, C_RESET, changed);
        }
    }
    return 0;
}

static int cmd_isolate(int mode) {
    return isolate_run(mode, 0, NULL, NULL, NULL);
}

static int sysctl_i32_get(const char *name, int *out) {
    size_t sz = sizeof(*out);
    return sysctlbyname(name, out, &sz, NULL, 0);
}

static int sysctl_i32_set_q(const char *name, int val, int quiet) {
    int old = 0;
    size_t sz = sizeof(old);
    if (sysctl_i32_get(name, &old) == 0 && old == val) {
        if (!quiet) {
            printf("  %s✓%s %-34s %s%d → %d%s\n", C_GREEN, C_RESET, name, C_CYAN, old, val, C_RESET);
        }
        return 0;
    }
    if (sysctlbyname(name, &old, &sz, &val, sizeof(val)) != 0) {
        if (!quiet) perror(name);
        return 1;
    }
    if (!quiet) {
        printf("  %s✓%s %-34s %s%d → %d%s\n", C_GREEN, C_RESET, name, C_CYAN, old, val, C_RESET);
    }
    return 0;
}

static int sysctl_i64_set_q(const char *name, int64_t val, int quiet) {
    int64_t old = 0;
    size_t sz = sizeof(old);
    if (sysctlbyname(name, &old, &sz, &val, sizeof(val)) != 0) {
        if (!quiet) perror(name);
        return 1;
    }
    if (!quiet) {
        printf("  %s✓%s %-34s %s%lld → %lld%s\n", C_GREEN, C_RESET, name, C_CYAN,
               (long long)old, (long long)val, C_RESET);
    }
    return 0;
}

static int cmd_profile_list(void) {
    M1TelemetrySnapshot topo;
    memset(&topo, 0, sizeof(topo));
    discover_topology(&topo);
    uint32_t vram_mb = compute_safe_vram_limit_mb(topo.total_ram_mb);
    uint32_t ultra_vram_mb = (uint32_t)((topo.total_ram_mb * 85ULL) / 100ULL);
    char ultra_lbl[256];
    m1_format_rainbow_phase("ultra", ultra_lbl, sizeof(ultra_lbl), 1, 0);

    print_section("Built-in Performance Profiles");
    printf("  %sdefault%s   Apple stock dynamic DVFS (auto clocks, PMP/AGX/XNU/APFS/fan defaults)\n", C_BOLD, C_RESET);
    printf("  %sbattery%s   Max battery saver (sustainable=on, scaled LPM/Therm, AGX 50%%, IPC/IO throttle, isolate)\n", C_GREEN, C_RESET);
    printf("  %smedium%s    Cool idle + snappy burst (auto DVFS, coalesce=0, ulock=40us, smart GART LWM, isolate)\n", C_CYAN, C_RESET);
    printf("  %shigh%s      Max perf, sleep-safe (PCPU=%u/ECPU=%u MHz, PMP VMAX + AGX P-state, GameMode, VRAM=%uMB, XNU/APFS boost)\n",
           C_MAGENTA, C_RESET, topo.pcpu_max_mhz, topo.ecpu_max_mhz, vram_mb);
    printf("  %s     AC-only extreme (SOC+DCS+DISP VMAX, 105C die target, unclamp TGs, bypass charge, max fan, VRAM=%uMB)\n",
           ultra_lbl, ultra_vram_mb);
    printf("\n  %sUsage:%s sudo m1ctl profile <default|battery|medium|high|ultra>\n", C_DIM, C_RESET);
    return 0;
}

static void cleanup_ultra_state_if_needed(int quiet) {
    int auto_bypass = 0;
    FILE *f = fopen(M1CTL_ULTRA_STATEFILE, "r");
    if (f) {
        (void)fscanf(f, "auto_bypass=%d", &auto_bypass);
        fclose(f);
        unlink(M1CTL_ULTRA_STATEFILE);
        if (auto_bypass == 1) {
            (void)smc_set_charge_raw(0, quiet, NULL, 0);
        }
    }
}

static int apply_profile_impl(const char *name, int quiet) {
    if (geteuid() != 0) {
        if (!quiet) fprintf(stderr, "%s✗%s 'm1ctl profile %s' requires sudo (run: sudo m1ctl profile %s)\n",
                            C_RED, C_RESET, name, name);
        return 1;
    }

    M1TelemetrySnapshot topo;
    memset(&topo, 0, sizeof(topo));
    discover_topology(&topo);
    uint32_t vram_mb = compute_safe_vram_limit_mb(topo.total_ram_mb);

    /* Read AppleCLPC ~pkg-avg-max-power for proportional TDP scaling on battery */
    double max_pkg_w = 50.0;
    io_service_t clpc = find_service("AppleCLPC");
    if (clpc) {
        CFTypeRef pv = IORegistryEntryCreateCFProperty(clpc, CFSTR("~pkg-avg-max-power"), kCFAllocatorDefault, 0);
        if (pv && CFGetTypeID(pv) == CFNumberGetTypeID()) {
            int64_t raw = 0;
            if (CFNumberGetValue((CFNumberRef)pv, kCFNumberSInt64Type, &raw) && raw > 0) {
                max_pkg_w = (double)raw / 65536.0;
            }
        }
        if (pv) CFRelease(pv);
        IOObjectRelease(clpc);
    }

    int rc = 0;
    if (strcmp(name, "default") == 0) {
        if (!quiet) printf("\n%s•%s Applying profile: %sdefault%s\n", C_CYAN, C_RESET, C_BOLD, C_RESET);
        cleanup_ultra_state_if_needed(quiet);
        pmp_keepalive_stop();
        for (int i = 0; i < topo.cpu_domain_count; i++) {
            rc |= quiet ? (pmgr_fixed_freq_raw(topo.cpu_domains[i].name, 0, NULL) != 0)
                        : cmd_pmgr_fixed_freq(topo.cpu_domains[i].name, 0);
        }
        (void)clpc_policy_raw("game", "off", NULL);
        (void)clpc_policy_raw("sustainable", "off", NULL);
        rc |= quiet ? (clpc_power_target_raw("therm", 255.0, 1, NULL) != 0) : cmd_clpc_power_target("therm", "reset");
        rc |= quiet ? (clpc_power_target_raw("hip", 255.0, 1, NULL) != 0) : cmd_clpc_power_target("hip", "reset");
        rc |= quiet ? (clpc_power_target_raw("lpm", 255.0, 1, NULL) != 0) : cmd_clpc_power_target("lpm", "reset");
        (void)agx_set_gpu_utilization_raw(100, 0x10000U);
        (void)agx_set_clpc_deadline_effort(0x10000U);
        (void)pmp_fast_die_raw(0);
        rc |= pmp_dvfs_reset_internal(1, quiet);
        rc |= isolate_run(0, quiet, NULL, NULL, NULL);
        rc |= sysctl_i32_set_q("kern.timer.coalescing_enabled", 1, quiet);
        rc |= sysctl_i32_set_q("kern.sched_rt_avoid_cpu0", 0, quiet);
        (void)sysctl_i32_set_q("kern.suspend_cluster_powerdown", 0, quiet);
        rc |= sysctl_i32_set_q("kern.ulock_adaptive_spin_usecs", 20, quiet);
        rc |= sysctl_i32_set_q("kern.wq_stalled_window_usecs", 200, quiet);
        rc |= sysctl_i32_set_q("kern.wq_reduce_pool_window_usecs", 5000000, quiet);
        rc |= sysctl_i32_set_q("kern.ipc.throttle_best_effort", 0, quiet);
        rc |= sysctl_i32_set_q("debug.lowpri_throttle_enabled", 0, quiet);
        rc |= sysctl_i32_set_q("debug.noidle", 0, quiet);
        rc |= sysctl_i32_set_q("iogpu.disable_wired_collector", 0, quiet);
        rc |= sysctl_i32_set_q("iogpu.wired_lwm_mb", 0, quiet);
        rc |= sysctl_i32_set_q("iogpu.wired_limit_mb", 0, quiet);
        (void)sysctl_i32_set_q("vfs.generic.apfs.oc_dirty_threshold", 0, quiet);
        (void)sysctl_i64_set_q("vfs.generic.apfs.unwritten_freeze_threshold", 4294967296LL, quiet);
        (void)set_fans_impl("auto", 1, NULL, 0);
    } else if (strcmp(name, "battery") == 0) {
        double lpm_w = max_pkg_w * 0.12;
        if (lpm_w < 5.0) lpm_w = 5.0;
        if (lpm_w > 20.0) lpm_w = 20.0;
        double therm_w = max_pkg_w * 0.16;
        if (therm_w < 7.0) therm_w = 7.0;
        if (therm_w > 35.0) therm_w = 35.0;

        if (!quiet) printf("\n%s•%s Applying profile: %sbattery%s\n", C_CYAN, C_RESET, C_GREEN, C_RESET);
        cleanup_ultra_state_if_needed(quiet);
        pmp_keepalive_stop();
        for (int i = 0; i < topo.cpu_domain_count; i++) {
            rc |= quiet ? (pmgr_fixed_freq_raw(topo.cpu_domains[i].name, 0, NULL) != 0)
                        : cmd_pmgr_fixed_freq(topo.cpu_domains[i].name, 0);
        }
        (void)clpc_policy_raw("game", "off", NULL);
        (void)clpc_policy_raw("sustainable", "on", NULL);
        char lstr[16], tstr[16];
        snprintf(lstr, sizeof(lstr), "%.1f", lpm_w);
        snprintf(tstr, sizeof(tstr), "%.1f", therm_w);
        rc |= quiet ? (clpc_power_target_raw("lpm", lpm_w, 0, NULL) != 0) : cmd_clpc_power_target("lpm", lstr);
        rc |= quiet ? (clpc_power_target_raw("therm", therm_w, 0, NULL) != 0) : cmd_clpc_power_target("therm", tstr);
        (void)agx_set_gpu_utilization_raw(50, 0x9999U);
        (void)pmp_fast_die_raw(0);
        rc |= pmp_dvfs_reset_internal(1, quiet);
        rc |= isolate_run(1, quiet, NULL, NULL, NULL);
        rc |= sysctl_i32_set_q("kern.timer.coalescing_enabled", 1, quiet);
        rc |= sysctl_i32_set_q("kern.sched_rt_avoid_cpu0", 0, quiet);
        (void)sysctl_i32_set_q("kern.suspend_cluster_powerdown", 0, quiet);
        rc |= sysctl_i32_set_q("kern.ulock_adaptive_spin_usecs", 20, quiet);
        rc |= sysctl_i32_set_q("kern.wq_stalled_window_usecs", 200, quiet);
        rc |= sysctl_i32_set_q("kern.wq_reduce_pool_window_usecs", 5000000, quiet);
        rc |= sysctl_i32_set_q("kern.ipc.throttle_best_effort", 1, quiet);
        rc |= sysctl_i32_set_q("debug.lowpri_throttle_enabled", 1, quiet);
        rc |= sysctl_i32_set_q("debug.noidle", 0, quiet);
        rc |= sysctl_i32_set_q("iogpu.disable_wired_collector", 0, quiet);
        rc |= sysctl_i32_set_q("iogpu.wired_lwm_mb", 0, quiet);
        rc |= sysctl_i32_set_q("iogpu.wired_limit_mb", 0, quiet);
        (void)sysctl_i32_set_q("vfs.generic.apfs.oc_dirty_threshold", 0, quiet);
        (void)sysctl_i64_set_q("vfs.generic.apfs.unwritten_freeze_threshold", 4294967296LL, quiet);
        (void)set_fans_impl("auto", 1, NULL, 0);
    } else if (strcmp(name, "medium") == 0) {
        if (!quiet) printf("\n%s•%s Applying profile: %smedium%s\n", C_CYAN, C_RESET, C_CYAN, C_RESET);
        cleanup_ultra_state_if_needed(quiet);
        pmp_keepalive_stop();
        for (int i = 0; i < topo.cpu_domain_count; i++) {
            rc |= quiet ? (pmgr_fixed_freq_raw(topo.cpu_domains[i].name, 0, NULL) != 0)
                        : cmd_pmgr_fixed_freq(topo.cpu_domains[i].name, 0);
        }
        (void)clpc_policy_raw("game", "off", NULL);
        (void)clpc_policy_raw("sustainable", "off", NULL);
        rc |= quiet ? (clpc_power_target_raw("therm", 255.0, 1, NULL) != 0) : cmd_clpc_power_target("therm", "reset");
        rc |= quiet ? (clpc_power_target_raw("lpm", 255.0, 1, NULL) != 0) : cmd_clpc_power_target("lpm", "reset");
        (void)agx_set_gpu_utilization_raw(100, 0x10000U);
        (void)pmp_fast_die_raw(0);
        rc |= pmp_dvfs_reset_internal(1, quiet);
        rc |= isolate_run(1, quiet, NULL, NULL, NULL);
        rc |= sysctl_i32_set_q("kern.timer.coalescing_enabled", 0, quiet);
        rc |= sysctl_i32_set_q("kern.sched_rt_avoid_cpu0", 2, quiet);
        (void)sysctl_i32_set_q("kern.suspend_cluster_powerdown", 0, quiet);
        rc |= sysctl_i32_set_q("kern.ulock_adaptive_spin_usecs", 40, quiet);
        rc |= sysctl_i32_set_q("kern.wq_stalled_window_usecs", 100, quiet);
        rc |= sysctl_i32_set_q("kern.wq_reduce_pool_window_usecs", 10000000, quiet);
        rc |= sysctl_i32_set_q("kern.ipc.throttle_best_effort", 0, quiet);
        rc |= sysctl_i32_set_q("debug.lowpri_throttle_enabled", 0, quiet);
        rc |= sysctl_i32_set_q("debug.noidle", 0, quiet);
        rc |= sysctl_i32_set_q("iogpu.disable_wired_collector", 0, quiet);
        int lwm = (int)(topo.total_ram_mb / 8);
        if (lwm > 2048) lwm = 2048;
        rc |= sysctl_i32_set_q("iogpu.wired_lwm_mb", lwm, quiet);
        rc |= sysctl_i32_set_q("iogpu.wired_limit_mb", 0, quiet);
        (void)sysctl_i32_set_q("vfs.generic.apfs.oc_dirty_threshold", 0, quiet);
        (void)sysctl_i64_set_q("vfs.generic.apfs.unwritten_freeze_threshold", 4294967296LL, quiet);
        (void)set_fans_impl("auto", 1, NULL, 0);
    } else if (strcmp(name, "high") == 0) {
        if (!quiet) printf("\n%s•%s Applying profile: %shigh%s\n", C_CYAN, C_RESET, C_MAGENTA, C_RESET);
        cleanup_ultra_state_if_needed(quiet);
        for (int i = 0; i < topo.cpu_domain_count; i++) {
            uint32_t target_mhz = topo.cpu_domains[i].max_mhz ? topo.cpu_domains[i].max_mhz : UINT32_MAX;
            rc |= quiet ? (pmgr_fixed_freq_raw(topo.cpu_domains[i].name, target_mhz, NULL) != 0)
                        : cmd_pmgr_fixed_freq(topo.cpu_domains[i].name, target_mhz);
        }
        (void)clpc_policy_raw("sustainable", "off", NULL);
        if (clpc_policy_raw("game", "on", NULL) != 0 && !quiet) {
            printf("  %s!%s CLPC GameMode skipped (needs amfi_get_out_of_my_way=1)\n", C_YELLOW, C_RESET);
        }
        rc |= quiet ? (clpc_power_target_raw("therm", 255.0, 1, NULL) != 0) : cmd_clpc_power_target("therm", "reset");
        rc |= quiet ? (clpc_power_target_raw("hip", 255.0, 1, NULL) != 0) : cmd_clpc_power_target("hip", "reset");
        rc |= quiet ? (clpc_power_target_raw("lpm", 255.0, 1, NULL) != 0) : cmd_clpc_power_target("lpm", "reset");
        (void)agx_set_gpu_utilization_raw(100, 0x10000U);
        (void)agx_set_clpc_deadline_effort(0x10000U);
        (void)pmp_fast_die_raw(0);
        (void)agx_set_fast_die_temp_raw(95);
        (void)set_fans_impl("auto", 1, NULL, 0);
        if (pmp_apply_high_vmax() == 0) {
            if (!quiet) printf("  %s✓%s ApplePMP DVFS: fabric pinned to VMAX (watchdog=%llus)\n",
                               C_GREEN, C_RESET, PMP_HIGH_WATCHDOG_S);
            rc |= pmp_keepalive_start(quiet, is_amfi_disabled(), 0, 0);
        } else {
            rc = 1;
        }
        rc |= isolate_run(1, quiet, NULL, NULL, NULL);
        rc |= sysctl_i32_set_q("kern.timer.coalescing_enabled", 0, quiet);
        rc |= sysctl_i32_set_q("kern.sched_rt_avoid_cpu0", 2, quiet);
        (void)sysctl_i32_set_q("kern.suspend_cluster_powerdown", 0, quiet);
        rc |= sysctl_i32_set_q("kern.ulock_adaptive_spin_usecs", 80, quiet);
        rc |= sysctl_i32_set_q("kern.wq_stalled_window_usecs", 50, quiet);
        rc |= sysctl_i32_set_q("kern.wq_reduce_pool_window_usecs", 30000000, quiet);
        rc |= sysctl_i32_set_q("kern.ipc.throttle_best_effort", 0, quiet);
        rc |= sysctl_i32_set_q("debug.lowpri_throttle_enabled", 0, quiet);
        rc |= sysctl_i32_set_q("debug.noidle", 1, quiet);
        rc |= sysctl_i32_set_q("iogpu.disable_wired_collector", 1, quiet);
        rc |= sysctl_i32_set_q("iogpu.wired_lwm_mb", 0, quiet);

        /* Never downgrade a higher stock or user VRAM cap */
        int cur_vram = 0;
        if (sysctl_i32_get("iogpu.wired_limit_mb", &cur_vram) != 0 || cur_vram < (int)vram_mb) {
            rc |= sysctl_i32_set_q("iogpu.wired_limit_mb", (int)vram_mb, quiet);
        }
        (void)sysctl_i32_set_q("vfs.generic.apfs.oc_dirty_threshold", 16384, quiet);
        (void)sysctl_i64_set_q("vfs.generic.apfs.unwritten_freeze_threshold", 4294967296LL, quiet);
    } else if (strcmp(name, "ultra") == 0) {
        if (!m1_is_ac_connected(topo.has_battery)) {
            if (!quiet) {
                fprintf(stderr, "%s✗%s ULTRA blocked on battery! Plug in AC (charging or bypass) first\n",
                        C_RED, C_RESET);
            }
            return 2;
        }
        if (!quiet) {
            char rbuf[256];
            m1_format_rainbow_phase("ULTRA", rbuf, sizeof(rbuf), 1, 0);
            printf("\n%s•%s Applying profile: %s\n", C_CYAN, C_RESET, rbuf);
        }

        sync();
        (void)m1_gpu_purge_quiet(NULL, 0);

        for (int i = 0; i < topo.cpu_domain_count; i++) {
            uint32_t target_mhz = topo.cpu_domains[i].max_mhz ? topo.cpu_domains[i].max_mhz : UINT32_MAX;
            rc |= quiet ? (pmgr_fixed_freq_raw(topo.cpu_domains[i].name, target_mhz, NULL) != 0)
                        : cmd_pmgr_fixed_freq(topo.cpu_domains[i].name, target_mhz);
        }

        (void)clpc_policy_raw("sustainable", "off", NULL);
        if (clpc_policy_raw("game", "on", NULL) != 0 && !quiet) {
            printf("  %s!%s CLPC GameMode skipped (needs amfi_get_out_of_my_way=1)\n", C_YELLOW, C_RESET);
        }
        rc |= quiet ? (clpc_power_target_raw("therm", 255.0, 1, NULL) != 0) : cmd_clpc_power_target("therm", "reset");
        rc |= quiet ? (clpc_power_target_raw("hip", 255.0, 1, NULL) != 0) : cmd_clpc_power_target("hip", "reset");
        rc |= quiet ? (clpc_power_target_raw("lpm", 255.0, 1, NULL) != 0) : cmd_clpc_power_target("lpm", "reset");
        (void)clpc_unclamp_all_thread_groups(quiet);

        (void)agx_set_gpu_utilization_raw(100, 0x10000U);
        (void)agx_set_clpc_deadline_effort(0x10000U);
        (void)agx_set_fast_die_temp_raw(105);

        if (pmp_apply_vmax_ex(1) == 0) {
            if (!quiet) printf("  %s✓%s ApplePMP DVFS: SOC+DCS+DISP pinned to VMAX (watchdog=%llus)\n",
                               C_GREEN, C_RESET, PMP_HIGH_WATCHDOG_S);
        } else {
            rc = 1;
        }
        if (pmp_set_temp_target_raw(105.0) == 0 && !quiet) {
            printf("  %s✓%s ApplePMP LifetimeServoDieTempTarget = %s105.00 °C%s\n",
                   C_GREEN, C_RESET, C_CYAN, C_RESET);
        }

        int auto_bypass = 0;
        if (topo.has_battery) {
            int already_bypass = 0;
            char ckey[8] = {0};
            if (smc_read_charge_status(&already_bypass, ckey, sizeof(ckey), NULL) == 0) {
                if (!already_bypass) {
                    if (smc_set_charge_raw(1, quiet, ckey, sizeof(ckey)) == 0) {
                        auto_bypass = 1;
                        if (!quiet) {
                            printf("  %s✓%s AppleSMC %s -> BYPASS charging ON (auto-restores on AC unplug)\n",
                                   C_GREEN, C_RESET, ckey);
                        }
                    }
                } else {
                    FILE *sf = fopen(M1CTL_ULTRA_STATEFILE, "r");
                    if (sf) {
                        int prev_ab = 0;
                        if (fscanf(sf, "auto_bypass=%d", &prev_ab) == 1 && prev_ab) {
                            auto_bypass = 1;
                        }
                        fclose(sf);
                    }
                }
            }
        }

        M1TelemetrySnapshot ftmp;
        memset(&ftmp, 0, sizeof(ftmp));
        collect_fans(&ftmp);
        if (ftmp.fan_count > 0) {
            (void)set_fans_impl("max", quiet, NULL, 0);
        }

        rc |= pmp_keepalive_start(quiet, is_amfi_disabled(), 1, auto_bypass);
        rc |= isolate_run(1, quiet, NULL, NULL, NULL);

        rc |= sysctl_i32_set_q("kern.timer.coalescing_enabled", 0, quiet);
        rc |= sysctl_i32_set_q("kern.sched_rt_avoid_cpu0", 2, quiet);
        (void)sysctl_i32_set_q("kern.suspend_cluster_powerdown", 1, quiet);
        rc |= sysctl_i32_set_q("kern.ulock_adaptive_spin_usecs", 200, quiet);
        rc |= sysctl_i32_set_q("kern.wq_stalled_window_usecs", 10, quiet);
        rc |= sysctl_i32_set_q("kern.wq_reduce_pool_window_usecs", 60000000, quiet);
        rc |= sysctl_i32_set_q("kern.ipc.throttle_best_effort", 0, quiet);
        rc |= sysctl_i32_set_q("debug.lowpri_throttle_enabled", 0, quiet);
        rc |= sysctl_i32_set_q("debug.noidle", 1, quiet);
        rc |= sysctl_i32_set_q("iogpu.disable_wired_collector", 1, quiet);
        rc |= sysctl_i32_set_q("iogpu.wired_lwm_mb", 0, quiet);

        uint32_t ultra_vram_mb = (uint32_t)((topo.total_ram_mb * 85ULL) / 100ULL);
        int cur_vram = 0;
        if (sysctl_i32_get("iogpu.wired_limit_mb", &cur_vram) != 0 || cur_vram < (int)ultra_vram_mb) {
            rc |= sysctl_i32_set_q("iogpu.wired_limit_mb", (int)ultra_vram_mb, quiet);
        }
        (void)sysctl_i32_set_q("vfs.generic.apfs.oc_dirty_threshold", 65536, quiet);
        (void)sysctl_i64_set_q("vfs.generic.apfs.unwritten_freeze_threshold", 17179869184LL, quiet);
    } else {
        if (!quiet) {
            fprintf(stderr, "%s✗%s unknown profile '%s'\n", C_RED, C_RESET, name);
            cmd_profile_list();
        }
        return 1;
    }
    return rc ? 1 : 0;
}

static int cmd_profile(const char *name) {
    return apply_profile_impl(name, 0);
}

/* ---- 8. Update Checker & Self-Updater (Zero Shell Injection + SHA-256 Verified) ---- */
static void get_cache_path(char *buf, size_t sz) {
    const char *home = getenv("HOME");
    if (!home || !home[0]) {
        struct passwd *pw = getpwuid(getuid());
        home = (pw && pw->pw_dir) ? pw->pw_dir : NULL;
    }
    if (!home || !home[0]) {
        snprintf(buf, sz, "/tmp/m1ctl-latest-%u", (unsigned)getuid());
        return;
    }
    snprintf(buf, sz, "%s/.cache/m1ctl/latest_version", home);
}

static void ensure_cache_dir(void) {
    const char *home = getenv("HOME");
    if (!home || !home[0]) {
        struct passwd *pw = getpwuid(getuid());
        home = (pw && pw->pw_dir) ? pw->pw_dir : NULL;
    }
    if (!home || !home[0]) return;
    char dir[PATH_MAX];
    snprintf(dir, sizeof(dir), "%s/.cache", home);
    mkdir(dir, 0755);
    snprintf(dir, sizeof(dir), "%s/.cache/m1ctl", home);
    mkdir(dir, 0755);
}

static int is_valid_semver_tag(const char *s) {
    if (!s || !s[0] || strlen(s) > 31) return 0;
    if (*s == 'v' || *s == 'V') s++;
    int parts = 0;
    while (*s && parts < 3) {
        if (!isdigit((unsigned char)*s)) return 0;
        while (isdigit((unsigned char)*s)) s++;
        parts++;
        if (*s == '.') {
            s++;
            if (!isdigit((unsigned char)*s)) return 0;
        } else if (*s != '\0') {
            return 0;
        }
    }
    return (*s == '\0' && parts >= 2);
}

int m1_semver_gt(const char *remote, const char *local) {
    if (!remote || !local) return 0;
    if (*remote == 'v' || *remote == 'V') remote++;
    if (*local == 'v' || *local == 'V') local++;
    int r1 = 0, r2 = 0, r3 = 0;
    int l1 = 0, l2 = 0, l3 = 0;
    if (sscanf(remote, "%d.%d.%d", &r1, &r2, &r3) < 1) return 0;
    if (sscanf(local, "%d.%d.%d", &l1, &l2, &l3) < 1) return 0;
    if (r1 != l1) return r1 > l1;
    if (r2 != l2) return r2 > l2;
    return r3 > l3;
}

static int run_argv(const char *exe, char *const argv[], char *out_buf, size_t out_sz) {
    int pfd[2] = { -1, -1 };
    if (out_buf && out_sz > 0) {
        out_buf[0] = '\0';
        if (pipe(pfd) != 0) return -1;
    }
    pid_t pid = fork();
    if (pid < 0) {
        if (pfd[0] >= 0) { close(pfd[0]); close(pfd[1]); }
        return -1;
    }
    if (pid == 0) {
        if (pfd[1] >= 0) {
            dup2(pfd[1], STDOUT_FILENO);
            close(pfd[0]);
            close(pfd[1]);
        }
        execv(exe, argv);
        _exit(127);
    }
    if (pfd[1] >= 0) close(pfd[1]);
    if (pfd[0] >= 0) {
        size_t total = 0;
        while (total + 1 < out_sz) {
            ssize_t r = read(pfd[0], out_buf + total, out_sz - 1 - total);
            if (r <= 0) break;
            total += (size_t)r;
        }
        out_buf[total] = '\0';
        close(pfd[0]);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    return (WIFEXITED(status) && WEXITSTATUS(status) == 0) ? 0 : -1;
}

static int fetch_latest_tag(char *out_tag, size_t out_sz) {
    char *argv_curl[] = {
        "/usr/bin/curl", "-fsSL", "--max-time", "4",
        "-H", "Accept: application/vnd.github+json",
        "https://api.github.com/repos/" M1CTL_REPO "/releases/latest",
        NULL
    };
    char json_buf[32768] = {0};
    if (run_argv("/usr/bin/curl", argv_curl, json_buf, sizeof(json_buf)) != 0) return 1;
    const char *p = strstr(json_buf, "\"tag_name\"");
    if (!p) return 1;
    p = strchr(p + 10, '"');
    if (!p) return 1;
    p++;
    const char *q = strchr(p, '"');
    if (!q || (size_t)(q - p) >= out_sz || (size_t)(q - p) >= 64) return 1;
    char tag[64] = {0};
    memcpy(tag, p, (size_t)(q - p));
    if (!is_valid_semver_tag(tag)) return 1;
    snprintf(out_tag, out_sz, "%s", tag);
    return 0;
}

static void write_cache_atomic(const char *path, const char *tag) {
    char tmp[PATH_MAX];
    snprintf(tmp, sizeof(tmp), "%s.tmp.%d", path, (int)getpid());
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (fd < 0) return;
    FILE *f = fdopen(fd, "w");
    if (!f) { close(fd); unlink(tmp); return; }
    fprintf(f, "%s\n", tag);
    fclose(f);
    if (rename(tmp, path) != 0) unlink(tmp);
}

void m1_read_cached_update(char *out_ver, size_t out_sz, int *out_avail) {
    if (out_ver && out_sz > 0) out_ver[0] = '\0';
    if (out_avail) *out_avail = 0;
    char path[PATH_MAX];
    get_cache_path(path, sizeof(path));
    FILE *f = fopen(path, "r");
    if (!f) return;
    char ver[64] = {0};
    if (fgets(ver, sizeof(ver), f) != NULL) {
        size_t n = strlen(ver);
        while (n > 0 && (ver[n - 1] == '\n' || ver[n - 1] == '\r')) ver[--n] = '\0';
        if (is_valid_semver_tag(ver) && out_ver) {
            strncpy(out_ver, ver, out_sz - 1);
            out_ver[out_sz - 1] = '\0';
            if (out_avail) *out_avail = m1_semver_gt(ver, M1CTL_VERSION);
        }
    }
    fclose(f);
}

void m1_spawn_bg_update_check(void) {
    char path[PATH_MAX];
    get_cache_path(path, sizeof(path));
    struct stat st;
    if (stat(path, &st) == 0) {
        time_t now = time(NULL);
        if (now - st.st_mtime < 6 * 3600) return;
    }
    pid_t pid = fork();
    if (pid == 0) {
        pid_t gpid = fork();
        if (gpid == 0) {
            int dn = open("/dev/null", O_RDWR);
            if (dn >= 0) {
                dup2(dn, STDIN_FILENO);
                dup2(dn, STDOUT_FILENO);
                dup2(dn, STDERR_FILENO);
                if (dn > 2) close(dn);
            }
            close_inherited_fds();
            char tag[64] = {0};
            if (fetch_latest_tag(tag, sizeof(tag)) == 0) {
                ensure_cache_dir();
                write_cache_atomic(path, tag);
            }
            _exit(0);
        }
        _exit(0);
    }
    if (pid > 0) {
        int status = 0;
        (void)waitpid(pid, &status, 0);
    }
}

static int is_homebrew_cask_install(void) {
    char exe[PATH_MAX] = {0};
    uint32_t sz = (uint32_t)sizeof(exe);
    if (_NSGetExecutablePath(exe, &sz) == 0 && strstr(exe, "/Caskroom/m1ctl/") != NULL) return 1;
    const char *lp = getenv("M1CTL_LAUNCHER_PATH");
    if (lp && strstr(lp, "/Caskroom/m1ctl/") != NULL) return 1;
    if (access("/opt/homebrew/Caskroom/m1ctl", F_OK) == 0) return 1;
    if (access("/usr/local/Caskroom/m1ctl", F_OK) == 0) return 1;
    return 0;
}

static int copy_file_atomic(const char *src, const char *dst, mode_t mode) {
    char tmp[PATH_MAX];
    snprintf(tmp, sizeof(tmp), "%s.new.%d", dst, (int)getpid());
    int sfd = open(src, O_RDONLY);
    if (sfd < 0) return -1;
    int dfd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, mode);
    if (dfd < 0) { close(sfd); return -1; }
    char buf[16384];
    ssize_t r;
    int err = 0;
    while ((r = read(sfd, buf, sizeof(buf))) > 0) {
        ssize_t off = 0;
        while (off < r) {
            ssize_t w = write(dfd, buf + off, (size_t)(r - off));
            if (w <= 0) { err = 1; break; }
            off += w;
        }
        if (err) break;
    }
    if (r < 0) err = 1;
    close(sfd);
    close(dfd);
    if (err || rename(tmp, dst) != 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

int cmd_update(int check_only) {
    printf("%s•%s Checking latest release for %s%s%s (current: %sv%s%s)...\n",
           C_CYAN, C_RESET, C_BOLD, M1CTL_REPO, C_RESET, C_CYAN, M1CTL_VERSION, C_RESET);

    char latest[64] = {0};
    if (fetch_latest_tag(latest, sizeof(latest)) != 0) {
        fprintf(stderr, "%s✗%s Could not reach GitHub Releases (no releases published yet or offline)\n",
                C_RED, C_RESET);
        return 1;
    }

    ensure_cache_dir();
    char cache_path[PATH_MAX];
    get_cache_path(cache_path, sizeof(cache_path));
    write_cache_atomic(cache_path, latest);

    if (!m1_semver_gt(latest, M1CTL_VERSION)) {
        printf("%s✓%s Already up to date (%sv%s%s, latest: %s)\n",
               C_GREEN, C_RESET, C_BOLD, M1CTL_VERSION, C_RESET, latest);
        return 0;
    }

    printf("%s↑%s Update available: %sv%s%s → %s%s%s\n",
           C_YELLOW, C_RESET, C_DIM, M1CTL_VERSION, C_RESET, C_GREEN, latest, C_RESET);

    if (check_only) {
        if (is_homebrew_cask_install()) {
            printf("  Run: %sbrew upgrade --cask m1ctl%s  (or %sm1ctl update%s)\n",
                   C_CYAN, C_RESET, C_CYAN, C_RESET);
        } else {
            printf("  Run: %sm1ctl update%s\n", C_CYAN, C_RESET);
        }
        return 0;
    }

    if (is_homebrew_cask_install()) {
        if (geteuid() == 0) {
            fprintf(stderr, "%s✗%s Homebrew refuses to run as root. Exit sudo and run: brew upgrade --cask m1ctl\n",
                    C_RED, C_RESET);
            return 1;
        }
        printf("%s•%s Homebrew Cask installation detected — running %sbrew upgrade --cask m1ctl%s...\n",
               C_CYAN, C_RESET, C_BOLD, C_RESET);
        const char *brew = (access("/opt/homebrew/bin/brew", X_OK) == 0) ? "/opt/homebrew/bin/brew" : "/usr/local/bin/brew";
        char *av_upd[] = { (char *)brew, "update", NULL };
        char *av_upg[] = { (char *)brew, "upgrade", "--cask", "m1ctl", NULL };
        if (run_argv(brew, av_upd, NULL, 0) != 0 || run_argv(brew, av_upg, NULL, 0) != 0) return 1;
        return 0;
    }

    char raw_exe[PATH_MAX] = {0};
    uint32_t sz = (uint32_t)sizeof(raw_exe);
    if (_NSGetExecutablePath(raw_exe, &sz) != 0) return 1;
    char resolved[PATH_MAX] = {0};
    const char *exe_path = realpath(raw_exe, resolved) ? resolved : raw_exe;
    char dir_buf[PATH_MAX];
    strncpy(dir_buf, exe_path, sizeof(dir_buf) - 1);
    dir_buf[sizeof(dir_buf) - 1] = '\0';
    char *install_dir = dirname(dir_buf);

    char tmp_dir[] = "/tmp/m1ctl-upd-XXXXXX";
    if (!mkdtemp(tmp_dir)) { perror("mkdtemp"); return 1; }

    char url_tgz[256], url_sha[256], tgz_path[PATH_MAX], sha_path[PATH_MAX];
    snprintf(url_tgz, sizeof(url_tgz), "https://github.com/%s/releases/download/%s/m1ctl-darwin-arm64.tar.gz", M1CTL_REPO, latest);
    snprintf(url_sha, sizeof(url_sha), "https://github.com/%s/releases/download/%s/m1ctl-darwin-arm64.tar.gz.sha256", M1CTL_REPO, latest);
    snprintf(tgz_path, sizeof(tgz_path), "%s/m1ctl.tar.gz", tmp_dir);
    snprintf(sha_path, sizeof(sha_path), "%s/m1ctl.tar.gz.sha256", tmp_dir);

    printf("%s•%s Downloading %s and verifying SHA-256...\n", C_CYAN, C_RESET, latest);
    char *av_dl1[] = { "/usr/bin/curl", "-fsSL", url_tgz, "-o", tgz_path, NULL };
    char *av_dl2[] = { "/usr/bin/curl", "-fsSL", url_sha, "-o", sha_path, NULL };
    int rc = run_argv("/usr/bin/curl", av_dl1, NULL, 0);
    if (rc == 0) rc = run_argv("/usr/bin/curl", av_dl2, NULL, 0);

    if (rc == 0) {
        char expected[128] = {0}, actual[128] = {0};
        FILE *sf = fopen(sha_path, "r");
        if (sf) { (void)fscanf(sf, "%64s", expected); fclose(sf); }
        char *av_shasum[] = { "/usr/bin/shasum", "-a", "256", tgz_path, NULL };
        char sha_out[256] = {0};
        if (run_argv("/usr/bin/shasum", av_shasum, sha_out, sizeof(sha_out)) == 0) {
            (void)sscanf(sha_out, "%64s", actual);
        }
        if (strlen(expected) != 64 || strcmp(expected, actual) != 0) {
            fprintf(stderr, "%s✗%s SHA-256 verification failed!\n", C_RED, C_RESET);
            rc = 1;
        }
    }

    if (rc == 0) {
        char *av_tar[] = { "/usr/bin/tar", "-xzf", tgz_path, "-C", tmp_dir, NULL };
        rc = run_argv("/usr/bin/tar", av_tar, NULL, 0);
    }

    if (rc == 0) {
        const char *files[3] = { "m1ctl", "m1ctl-ent", "m1ctl-root" };
        for (int i = 0; i < 3; i++) {
            char src[PATH_MAX], dst[PATH_MAX];
            snprintf(src, sizeof(src), "%s/%s", tmp_dir, files[i]);
            snprintf(dst, sizeof(dst), "%s/%s", install_dir, files[i]);
            if (copy_file_atomic(src, dst, 0755) != 0) { rc = 1; break; }
        }
    }

    if (rc == 0) {
        char d_ctl[PATH_MAX], d_root[PATH_MAX], d_ent[PATH_MAX], ent_src[PATH_MAX];
        snprintf(d_ctl, sizeof(d_ctl), "%s/m1ctl", install_dir);
        snprintf(d_root, sizeof(d_root), "%s/m1ctl-root", install_dir);
        snprintf(d_ent, sizeof(d_ent), "%s/m1ctl-ent", install_dir);
        snprintf(ent_src, sizeof(ent_src), "%s/entitlements.plist", tmp_dir);

        char *av_cs1[] = { "/usr/bin/codesign", "--force", "--sign", "-", d_ctl, d_root, NULL };
        (void)run_argv("/usr/bin/codesign", av_cs1, NULL, 0);
        if (access(ent_src, R_OK) == 0) {
            char *av_cs2[] = { "/usr/bin/codesign", "--force", "--sign", "-", "--entitlements", ent_src, d_ent, NULL };
            (void)run_argv("/usr/bin/codesign", av_cs2, NULL, 0);
        }
    }

    char *av_rm[] = { "/bin/rm", "-rf", tmp_dir, NULL };
    (void)run_argv("/bin/rm", av_rm, NULL, 0);

    if (rc != 0) {
        fprintf(stderr, "%s✗%s Self-update failed (try with sudo or reinstall via Homebrew Cask)\n", C_RED, C_RESET);
        return 1;
    }
    printf("%s✓%s Updated m1ctl to %s%s%s\n", C_GREEN, C_RESET, C_BOLD, latest, C_RESET);
    return 0;
}

/* ---- 8b. Extra Tweaks Low-Level Helpers (Compositor Turbo, SkyLight, Free RAM) ---- */
typedef int32_t (*sls_get_debug_opts_fn)(uint32_t *out_opts);
typedef int32_t (*sls_set_debug_opts_fn)(uint32_t opts);

static void *g_skylight_handle = NULL;
static int g_skylight_probed = 0;
static sls_get_debug_opts_fn g_sls_get_debug_opts = NULL;
static sls_set_debug_opts_fn g_sls_set_debug_opts = NULL;

static int starts_with_ci(const char *s, const char *pfx) {
    if (!s || !pfx) return 0;
    while (*pfx) {
        if (tolower((unsigned char)*s) != tolower((unsigned char)*pfx)) return 0;
        s++;
        pfx++;
    }
    return 1;
}

static int resolve_console_uid_gid(uid_t *out_uid, gid_t *out_gid) {
    if (!out_uid || !out_gid) return 0;
    if (geteuid() != 0) {
        *out_uid = getuid();
        *out_gid = getgid();
        return 1;
    }
    const char *suid = getenv("SUDO_UID");
    const char *sgid = getenv("SUDO_GID");
    uint32_t u = 0, g = 0;
    if (suid && suid[0] && parse_u32_strict(suid, &u) == 0 && u > 0) {
        if (sgid && sgid[0] && parse_u32_strict(sgid, &g) == 0 && g > 0) {
            *out_uid = (uid_t)u;
            *out_gid = (gid_t)g;
            return 1;
        }
        struct passwd *pw = getpwuid((uid_t)u);
        if (pw && pw->pw_gid > 0) {
            *out_uid = (uid_t)u;
            *out_gid = pw->pw_gid;
            return 1;
        }
    }
    struct stat st;
    if (stat("/dev/console", &st) == 0 && st.st_uid > 0) {
        gid_t cg = st.st_gid;
        if (cg == 0) {
            struct passwd *pw = getpwuid(st.st_uid);
            if (pw && pw->pw_gid > 0) cg = pw->pw_gid;
        }
        *out_uid = st.st_uid;
        *out_gid = cg;
        return 1;
    }
    return 0;
}

static int run_as_user_argv(uid_t uid, gid_t gid, const char *path, char *const argv[],
                            char *out_buf, size_t out_sz) {
    int pfd[2] = { -1, -1 };
    if (out_buf && out_sz > 0) {
        out_buf[0] = '\0';
        if (pipe(pfd) != 0) return -1;
    }

    char home_dir[PATH_MAX] = {0};
    if (geteuid() == 0 && uid > 0) {
        struct passwd *pw = getpwuid(uid);
        if (pw && pw->pw_dir && pw->pw_dir[0]) {
            snprintf(home_dir, sizeof(home_dir), "%s", pw->pw_dir);
        }
    }

    pid_t pid = fork();
    if (pid < 0) {
        if (pfd[0] >= 0) { close(pfd[0]); close(pfd[1]); }
        return -1;
    }
    if (pid == 0) {
        int devnull = open("/dev/null", O_RDWR);
        if (pfd[1] >= 0) {
            dup2(pfd[1], STDOUT_FILENO);
            close(pfd[0]);
            close(pfd[1]);
        } else if (devnull >= 0) {
            dup2(devnull, STDOUT_FILENO);
        }
        if (devnull >= 0) {
            dup2(devnull, STDERR_FILENO);
            if (devnull > STDERR_FILENO) close(devnull);
        }
        close_inherited_fds();
        if (geteuid() == 0 && uid > 0) {
            if (setgid(gid) != 0 || setuid(uid) != 0) _exit(126);
            if (home_dir[0]) setenv("HOME", home_dir, 1);
        }
        execv(path, argv);
        _exit(127);
    }
    if (pfd[1] >= 0) close(pfd[1]);
    if (pfd[0] >= 0) {
        size_t total = 0;
        while (total + 1 < out_sz) {
            ssize_t r = read(pfd[0], out_buf + total, out_sz - 1 - total);
            if (r < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (r == 0) break;
            total += (size_t)r;
        }
        out_buf[total] = '\0';
        close(pfd[0]);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    return (WIFEXITED(status) && WEXITSTATUS(status) == 0) ? 0 : -1;
}

static int read_reduce_transparency(void) {
    uid_t uid = 0;
    gid_t gid = 0;
    if (!resolve_console_uid_gid(&uid, &gid)) return 0;
    char *av[] = {
        "/usr/bin/defaults", "read", "com.apple.universalaccess", "reduceTransparency", NULL
    };
    char buf[64] = {0};
    if (run_as_user_argv(uid, gid, "/usr/bin/defaults", av, buf, sizeof(buf)) != 0) {
        return 0;
    }
    const char *p = buf;
    while (*p && isspace((unsigned char)*p)) p++;
    if (*p == '1' || starts_with_ci(p, "true") || starts_with_ci(p, "YES")) {
        return 1;
    }
    return 0;
}

static int write_reduce_transparency(int on) {
    uid_t uid = 0;
    gid_t gid = 0;
    if (!resolve_console_uid_gid(&uid, &gid)) return -1;
    char *av[] = {
        "/usr/bin/defaults", "write", "com.apple.universalaccess",
        "reduceTransparency", "-bool", on ? "true" : "false", NULL
    };
    return run_as_user_argv(uid, gid, "/usr/bin/defaults", av, NULL, 0);
}

static void ensure_skylight_loaded(void) {
    if (g_skylight_probed) return;
    g_skylight_probed = 1;
    g_skylight_handle = dlopen("/System/Library/PrivateFrameworks/SkyLight.framework/SkyLight", RTLD_LAZY);
    if (!g_skylight_handle) return;
    void *s_get = dlsym(g_skylight_handle, "SLSGetDebugOptions");
    void *s_set = dlsym(g_skylight_handle, "SLSSetDebugOptions");
    if (s_get) memcpy(&g_sls_get_debug_opts, &s_get, sizeof(g_sls_get_debug_opts));
    if (s_set) memcpy(&g_sls_set_debug_opts, &s_set, sizeof(g_sls_set_debug_opts));
}

static int sls_get_debug_options(uint32_t *out_opts) {
    if (!out_opts) return -1;
    ensure_skylight_loaded();
    if (!g_sls_get_debug_opts) return -1;
    uint32_t v = 0;
    if (g_sls_get_debug_opts(&v) != 0) return -1;
    *out_opts = v;
    return 0;
}

static int sls_set_debug_options(uint32_t opts) {
    ensure_skylight_loaded();
    if (!g_sls_set_debug_opts) return -1;
    return (g_sls_set_debug_opts(opts) == 0) ? 0 : -1;
}

static double get_free_ram_mb(void) {
    mach_port_t host = mach_host_self();
    vm_statistics64_data_t vm;
    memset(&vm, 0, sizeof(vm));
    mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
    kern_return_t kr = host_statistics64(host, HOST_VM_INFO64, (host_info64_t)&vm, &count);
    vm_size_t page_sz = vm_page_size;
    if (page_sz == 0) {
        (void)host_page_size(host, &page_sz);
    }
    (void)mach_port_deallocate(mach_task_self(), host);
    if (kr != KERN_SUCCESS) return 0.0;
    double free_pages = (double)vm.free_count + (double)vm.speculative_count;
    return (free_pages * (double)page_sz) / (1024.0 * 1024.0);
}

/* ---- 9. Structured Snapshot Collector (used by both status & TUI) ---- */
void m1_collect_snapshot(M1TelemetrySnapshot *s, int power_sample_ms) {
    memset(s, 0, sizeof(*s));
    s->is_root = (geteuid() == 0);
    s->clpc_game_mode = -1;
    s->clpc_sustainable_mode = -1;
    s->gpu_pstate_active = -1;

    discover_topology(s);
    s->ac_connected = m1_is_ac_connected(s->has_battery);

    size_t sz = sizeof(s->chip_brand) - 1;
    if (sysctlbyname("machdep.cpu.brand_string", s->chip_brand, &sz, NULL, 0) != 0) {
        snprintf(s->chip_brand, sizeof(s->chip_brand), "Apple Silicon");
    }
    sz = sizeof(s->macos_ver) - 1;
    if (sysctlbyname("kern.osproductversion", s->macos_ver, &sz, NULL, 0) != 0) {
        snprintf(s->macos_ver, sizeof(s->macos_ver), "macOS");
    }
    s->amfi_off = is_amfi_disabled();

    /* Sysctls */
    s->timer_coalesce = -1;
    s->sched_rt_avoid_cpu0 = -1;
    s->lowpri_throttle = -1;
    s->noidle = -1;
    s->suspend_cluster_powerdown = -1;
    s->ulock_spin_us = -1;
    s->wq_stalled_us = -1;
    s->wq_reduce_us = -1;
    s->ipc_throttle_be = -1;
    s->apfs_oc_dirty = -1;
    s->gpu_disable_collector = -1;
    s->gpu_wired_limit_mb = -1;
    s->gpu_wired_lwm_mb = -1;
    sysctl_i32_get("kern.timer.coalescing_enabled", &s->timer_coalesce);
    sysctl_i32_get("kern.sched_rt_avoid_cpu0", &s->sched_rt_avoid_cpu0);
    sysctl_i32_get("debug.lowpri_throttle_enabled", &s->lowpri_throttle);
    sysctl_i32_get("debug.noidle", &s->noidle);
    sysctl_i32_get("kern.suspend_cluster_powerdown", &s->suspend_cluster_powerdown);
    sysctl_i32_get("kern.ulock_adaptive_spin_usecs", &s->ulock_spin_us);
    sysctl_i32_get("kern.wq_stalled_window_usecs", &s->wq_stalled_us);
    sysctl_i32_get("kern.wq_reduce_pool_window_usecs", &s->wq_reduce_us);
    sysctl_i32_get("kern.ipc.throttle_best_effort", &s->ipc_throttle_be);
    sysctl_i32_get("vfs.generic.apfs.oc_dirty_threshold", &s->apfs_oc_dirty);
    sysctl_i32_get("iogpu.disable_wired_collector", &s->gpu_disable_collector);
    sysctl_i32_get("iogpu.wired_limit_mb", &s->gpu_wired_limit_mb);
    sysctl_i32_get("iogpu.wired_lwm_mb", &s->gpu_wired_lwm_mb);
    s->keepalive_pid = pmp_keepalive_get_pid();
    s->ultra_active = (access(M1CTL_ULTRA_STATEFILE, F_OK) == 0 && s->keepalive_pid > 0) ? 1 : 0;

    collect_gpu_stats(s);

    /* AppleCLPC targets & policies */
    s->clpc_max_pkg_w = 50.0;
    io_service_t clpc = find_service("AppleCLPC");
    if (clpc) {
        CFTypeRef mpv = IORegistryEntryCreateCFProperty(clpc, CFSTR("~pkg-avg-max-power"), kCFAllocatorDefault, 0);
        if (mpv && CFGetTypeID(mpv) == CFNumberGetTypeID()) {
            int64_t raw = 0;
            if (CFNumberGetValue((CFNumberRef)mpv, kCFNumberSInt64Type, &raw) && raw > 0) {
                s->clpc_max_pkg_w = (double)raw / 65536.0;
            }
        }
        if (mpv) CFRelease(mpv);

        const char *keys[3] = { "`pkg-avg-therm-power-target", "`pkg-hip-power-target", "`pkg-low-power-target" };
        double *dest[3] = { &s->clpc_therm_w, &s->clpc_hip_w, &s->clpc_lpm_w };
        for (int i = 0; i < 3; i++) {
            CFStringRef k = CFStringCreateWithCString(kCFAllocatorDefault, keys[i], kCFStringEncodingUTF8);
            CFTypeRef v = k ? IORegistryEntryCreateCFProperty(clpc, k, kCFAllocatorDefault, 0) : NULL;
            if (k) CFRelease(k);
            if (v && CFGetTypeID(v) == CFNumberGetTypeID()) {
                int64_t raw64 = 0;
                if (CFNumberGetValue((CFNumberRef)v, kCFNumberSInt64Type, &raw64)) {
                    uint32_t raw = (uint32_t)(uint64_t)raw64;
                    *dest[i] = (double)raw / (double)(1U << 24);
                }
            }
            if (v) CFRelease(v);
        }
        IOObjectRelease(clpc);
    }
    if (s->is_root) {
        uint64_t st = 0;
        if (clpc_policy_raw("game", "get", &st) == 0) s->clpc_game_mode = (int)(st != 0);
        if (clpc_policy_raw("sustainable", "get", &st) == 0) s->clpc_sustainable_mode = (int)(st != 0);
    }

    /* ApplePMP DVFS */
    io_connect_t conn = MACH_PORT_NULL;
    int is_v2 = 0;
    if (open_pmp_uc(&conn, &is_v2) == KERN_SUCCESS) {
        uint32_t cnt = 1;
        uint32_t sel_ping = is_v2 ? 1 : 2;
        uint32_t sel_ndom = is_v2 ? 2 : 13;
        uint32_t sel_nst  = is_v2 ? 3 : 14;
        uint32_t sel_dnam = is_v2 ? 4 : 15;
        uint32_t sel_snam = is_v2 ? 5 : 16;
        size_t name_sz = is_v2 ? 16 : 10;

        if (IOConnectCallScalarMethod(conn, sel_ping, NULL, 0, &s->pmp_ping_ticks, &cnt) == KERN_SUCCESS) {
            cnt = 1;
            if (IOConnectCallScalarMethod(conn, sel_ndom, NULL, 0, &s->pmp_num_domains, &cnt) == KERN_SUCCESS) {
                s->pmp_ok = 1;
                if (s->pmp_num_domains > 16) s->pmp_num_domains = 16;
                for (uint64_t d = 0; d < s->pmp_num_domains; d++) {
                    M1PmpDomain *dom = &s->pmp_domains[d];
                    size_t dsz = name_sz;
                    if (IOConnectCallMethod(conn, sel_dnam, &d, 1, NULL, 0, NULL, NULL, dom->name, &dsz) != KERN_SUCCESS) {
                        snprintf(dom->name, sizeof(dom->name), "dom%llu", d);
                    }
                    uint64_t st[3] = {0};
                    cnt = 3;
                    if (IOConnectCallScalarMethod(conn, sel_nst, &d, 1, st, &cnt) == KERN_SUCCESS && st[0] > 0) {
                        dom->num_states = st[0];
                        dom->def_min = st[1];
                        dom->def_max = st[2];
                        for (uint64_t st_i = 0; st_i < st[0] && st_i < 16; st_i++) {
                            uint64_t in2[2] = { d, st_i };
                            size_t ssz = name_sz;
                            if (IOConnectCallMethod(conn, sel_snam, in2, 2, NULL, 0, NULL, NULL, dom->state_names[st_i], &ssz) != KERN_SUCCESS) {
                                snprintf(dom->state_names[st_i], sizeof(dom->state_names[st_i]), "S%llu", st_i);
                            }
                        }
                    }
                }
            }
        }
        IOServiceClose(conn);
    }

    collect_smc_sensors(s);
    collect_fans(s);

    /* AC Charge Bypass (only meaningful on battery Macs) */
    if (s->has_battery) {
        if (smc_read_charge_status(&s->charge_bypass, s->charge_key, sizeof(s->charge_key), NULL) == 0) {
            s->charge_ok = 1;
        }
    }

    isolate_run(-1, 1, &s->isolate_bg, &s->isolate_total, NULL);

    /* ApplePPM snapshot */
    conn = MACH_PORT_NULL;
    if (open_uc_quiet("ApplePassthroughPPM", 0, &conn) == KERN_SUCCESS) {
        uint8_t buf[7104] = {0};
        size_t bsz = sizeof(buf);
        if (IOConnectCallStructMethod(conn, 30, NULL, 0, buf, &bsz) == KERN_SUCCESS &&
            bsz >= sizeof(CPMSPPMControlStateMin)) {
            const CPMSPPMControlStateMin *st = (const CPMSPPMControlStateMin *)buf;
            int idx = pick_newest_cpms_slot(st);
            if (idx >= 0) {
                s->ppm_ok = 1;
                memcpy(s->ppm_sys_cap, st[idx].sysCap, sizeof(s->ppm_sys_cap));
                memcpy(s->ppm_load_mw, st[idx].measuredSystemLoadMilli, sizeof(s->ppm_load_mw));
                s->ppm_op_mode = st[idx].operationMode;
                s->ppm_full_frac = st[idx].fullOpModePowerFraction;
            }
        }
        IOServiceClose(conn);
    }

    /* AppleSMC System Total Power (PSTR) & DC-In Power (PDTR) */
    uint8_t pbuf[32] = {0};
    uint32_t psz = 0, ptype = 0;
    char dts[5] = {0};
    if (smc_read_raw("PSTR", pbuf, &psz, &ptype) == 0 && psz == 4) {
        unpack_4cc(ptype, dts);
        if (strcmp(dts, "flt ") == 0) {
            float fw = 0.0f; memcpy(&fw, pbuf, 4);
            if (isfinite(fw) && fw >= 0.0f && fw < 2000.0f) {
                s->sys_w = (double)fw;
                s->smc_power_ok = 1;
            }
        }
    }
    if (smc_read_raw("PDTR", pbuf, &psz, &ptype) == 0 && psz == 4) {
        unpack_4cc(ptype, dts);
        if (strcmp(dts, "flt ") == 0) {
            float fw = 0.0f; memcpy(&fw, pbuf, 4);
            if (isfinite(fw) && fw >= 0.0f && fw < 2000.0f) {
                s->dcin_w = (double)fw;
            }
        }
    }

    if (power_sample_ms > 0) {
        if (sample_ioreport_power(power_sample_ms, s->rails, 48, &s->rail_count,
                                  &s->pcpu_w, &s->ecpu_w, &s->cpu_w, &s->gpu_w, &s->pkg_w) == 0) {
            s->power_ok = 1;
        }
    }

    /* Extra Tweaks (stackable alongside any profile) */
    s->free_ram_mb = get_free_ram_mb();
    s->skywalk_rx_agg_host = 2;
    s->tcp_delayed_ack = 3;
    (void)sysctl_i32_get("kern.skywalk.flowswitch.rx_agg_tcp_host", &s->skywalk_rx_agg_host);
    (void)sysctl_i32_get("net.inet.tcp.delayed_ack", &s->tcp_delayed_ack);
    s->extra_net_on = (s->skywalk_rx_agg_host == 0 && s->tcp_delayed_ack == 0) ? 1 : 0;
    uint32_t sls_opts = 0;
    s->extra_ui_sls_on = (sls_get_debug_options(&sls_opts) == 0 && (sls_opts & 0x4000U) != 0) ? 1 : 0;
    s->extra_ui_on = (read_reduce_transparency() || s->extra_ui_sls_on) ? 1 : 0;

    /* Accurate profile inference (checks ULTRA statefile + CPU fixed clocks + sysctls + CLPC) */
    int cpu_fixed = (s->pcpu_fixed_mhz > 0 || s->ecpu_fixed_mhz > 0);
    if (s->ultra_active) {
        snprintf(s->active_profile, sizeof(s->active_profile), "ultra");
    } else if (s->noidle == 1 && cpu_fixed && s->gpu_disable_collector == 1) {
        snprintf(s->active_profile, sizeof(s->active_profile), "high");
    } else if (s->lowpri_throttle == 1 && !cpu_fixed && s->clpc_lpm_w > 0.1 && s->clpc_lpm_w < 25.0) {
        snprintf(s->active_profile, sizeof(s->active_profile), "battery");
    } else if (s->timer_coalesce == 0 && s->noidle == 0 && !cpu_fixed) {
        snprintf(s->active_profile, sizeof(s->active_profile), "medium");
    } else if (s->timer_coalesce == 1 && s->lowpri_throttle == 0 && s->noidle == 0 && !cpu_fixed) {
        snprintf(s->active_profile, sizeof(s->active_profile), "default");
    } else {
        snprintf(s->active_profile, sizeof(s->active_profile), "custom");
    }

    m1_read_cached_update(s->latest_version, sizeof(s->latest_version), &s->update_available);
}

/* ---- 10. Quiet Control Wrappers for TUI ---- */
int m1_apply_profile_quiet(const char *name, char *msg_buf, size_t msg_sz) {
    if (geteuid() != 0) {
        snprintf(msg_buf, msg_sz, "Requires root — press 's' to relaunch with sudo m1ctl");
        return 1;
    }
    int rc = apply_profile_impl(name, 1);
    if (rc == 0) snprintf(msg_buf, msg_sz, "Applied profile: %s", name);
    else if (rc == 2) snprintf(msg_buf, msg_sz, "ULTRA blocked on battery! Plug in AC (charging or bypass) first");
    else snprintf(msg_buf, msg_sz, "Profile '%s' applied with warnings (check AMFI/sudo)", name);
    return rc;
}

int m1_set_charge_quiet(int bypass, char *msg_buf, size_t msg_sz) {
    if (geteuid() != 0 && !is_amfi_disabled()) {
        snprintf(msg_buf, msg_sz, "Requires root — press 's' to relaunch with sudo m1ctl");
        return 1;
    }
    char key[8] = {0};
    if (smc_set_charge_raw(bypass, 1, key, sizeof(key)) == 0) {
        snprintf(msg_buf, msg_sz, "AC Charge (%s) -> %s", key, bypass ? "BYPASS (Direct AC)" : "NORMAL");
        return 0;
    }
    snprintf(msg_buf, msg_sz, "SMC charge write failed or unsupported on this Mac");
    return 1;
}

int m1_set_isolate_quiet(int on, char *msg_buf, size_t msg_sz) {
    if (geteuid() != 0) {
        snprintf(msg_buf, msg_sz, "Requires root — press 's' to relaunch with sudo m1ctl");
        return 1;
    }
    int bg = 0, total = 0, changed = 0;
    if (isolate_run(on ? 1 : 0, 1, &bg, &total, &changed) == 0) {
        snprintf(msg_buf, msg_sz, "Daemon isolation %s (%d/%d on E-cores)", on ? "ON" : "OFF", bg, total);
        return 0;
    }
    snprintf(msg_buf, msg_sz, "Daemon isolation failed");
    return 1;
}

int m1_set_pmgr_freq_quiet(const char *domain, uint32_t mhz, char *msg_buf, size_t msg_sz) {
    if (geteuid() != 0 && !is_amfi_disabled()) {
        snprintf(msg_buf, msg_sz, "Requires root — press 's' to relaunch with sudo m1ctl");
        return 1;
    }
    uint32_t actual = mhz;
    int rc = pmgr_fixed_freq_raw(domain, mhz, &actual);
    if (rc == 0) {
        if (actual == 0) snprintf(msg_buf, msg_sz, "PMGR %s -> dynamic DVFS (unlocked)", domain);
        else snprintf(msg_buf, msg_sz, "PMGR %s -> fixed %u MHz", domain, actual);
        return 0;
    }
    snprintf(msg_buf, msg_sz, "PMGR %s set failed", domain);
    return 1;
}

int m1_set_clpc_policy_quiet(const char *name, int on, char *msg_buf, size_t msg_sz) {
    if (geteuid() != 0) {
        snprintf(msg_buf, msg_sz, "Requires root — press 's' to relaunch with sudo m1ctl");
        return 1;
    }
    if (clpc_policy_raw(name, on ? "on" : "off", NULL) == 0) {
        snprintf(msg_buf, msg_sz, "CLPC policy '%s' -> %s", name, on ? "ON" : "OFF");
        return 0;
    }
    snprintf(msg_buf, msg_sz, "CLPC policy '%s' failed (requires AMFI off)", name);
    return 1;
}

int m1_set_clpc_target_quiet(const char *kind, double watts, int reset, char *msg_buf, size_t msg_sz) {
    if (geteuid() != 0) {
        snprintf(msg_buf, msg_sz, "Requires root — press 's' to relaunch with sudo m1ctl");
        return 1;
    }
    uint32_t rb = 0;
    if (clpc_power_target_raw(kind, watts, reset, &rb) == 0) {
        double actual_w = (double)rb / (double)(1U << 24);
        if (reset || rb >= 0xff000000U) snprintf(msg_buf, msg_sz, "CLPC %s target -> reset (255 W)", kind);
        else snprintf(msg_buf, msg_sz, "CLPC %s target -> %.1f W", kind, actual_w);
        return 0;
    }
    snprintf(msg_buf, msg_sz, "CLPC %s target set failed", kind);
    return 1;
}

int m1_set_pmp_temp_quiet(double celsius, char *msg_buf, size_t msg_sz) {
    if (!isfinite(celsius) || celsius < 60.0 || celsius > 105.0) {
        snprintf(msg_buf, msg_sz, "Temp target clamped to [60..105] C");
        return 1;
    }
    io_connect_t conn = MACH_PORT_NULL;
    if (open_uc_quiet("ApplePMP", 0, &conn) != KERN_SUCCESS) {
        snprintf(msg_buf, msg_sz, "ApplePMP open failed");
        return 1;
    }
    uint64_t centi = (uint64_t)(int32_t)llround(celsius * 100.0);
    kern_return_t kr = IOConnectCallScalarMethod(conn, 12, &centi, 1, NULL, 0);
    IOServiceClose(conn);
    if (kr == KERN_SUCCESS) {
        snprintf(msg_buf, msg_sz, "PMP DieTempTarget -> %.1f °C", celsius);
        return 0;
    }
    snprintf(msg_buf, msg_sz, "PMP DieTempTarget failed: 0x%08x", kr);
    return 1;
}

int m1_reset_pmp_dvfs_quiet(char *msg_buf, size_t msg_sz) {
    if (geteuid() != 0 && pmp_keepalive_get_pid() > 1) {
        snprintf(msg_buf, msg_sz, "Keepalive is running as root — press 's' for sudo");
        return 1;
    }
    if (geteuid() == 0) pmp_keepalive_stop();
    if (pmp_dvfs_reset_internal(1, 1) == 0) {
        snprintf(msg_buf, msg_sz, "ApplePMP DVFS reset to defaults (keepalive stopped)");
        return 0;
    }
    snprintf(msg_buf, msg_sz, "ApplePMP DVFS reset failed");
    return 1;
}

/* ---- 10b. Deep Sleep (Save/Restore pmset + DarkWake Guard + Auto-Restore on Full Wake) ---- */
#define DEEPSLEEP_PIDFILE "/var/run/m1ctl-deepsleep.pid"
static io_connect_t g_ds_root_port = MACH_PORT_NULL;
static CFRunLoopRef g_ds_rl = NULL;
static char g_ds_restore_profile[32] = {0};
static int g_ds_sigpipe[2] = { -1, -1 };
static int g_ds_orig_hibernate = 0;
static int g_ds_orig_standby = 0;
static int g_ds_orig_ttys = 1;
static int g_ds_orig_disablesleep = 0;

static void read_pmset_int_val(const char *key, int *out_val) {
    char out[4096] = {0};
    char *av[] = { "/usr/bin/pmset", "-g", "live", NULL };
    if (run_argv("/usr/bin/pmset", av, out, sizeof(out)) != 0) return;
    char *p = strstr(out, key);
    if (!p) return;
    p += strlen(key);
    while (*p == ' ' || *p == '\t') p++;
    if (isdigit((unsigned char)*p) || *p == '-') {
        *out_val = atoi(p);
    }
}

static void deepsleep_stop_existing(void) {
    pid_t pid = read_live_m1ctl_pid(DEEPSLEEP_PIDFILE);
    if (pid > 1) {
        kill(pid, SIGTERM);
        for (int i = 0; i < 20; i++) {
            if (kill(pid, 0) != 0 && errno == ESRCH) break;
            usleep(25000);
        }
        if (kill(pid, 0) == 0 || errno == EPERM) kill(pid, SIGKILL);
    }
    unlink(DEEPSLEEP_PIDFILE);
}

static void deepsleep_sigterm(int sig) {
    (void)sig;
    if (g_ds_sigpipe[1] >= 0) {
        char b = 1;
        (void)write(g_ds_sigpipe[1], &b, 1);
    }
}

static void deepsleep_pipe_cb(CFFileDescriptorRef f, CFOptionFlags callBackTypes, void *info) {
    (void)f; (void)callBackTypes; (void)info;
    char buf[16];
    while (read(g_ds_sigpipe[0], buf, sizeof(buf)) > 0) {}
    if (g_ds_rl) CFRunLoopStop(g_ds_rl);
}

static int is_full_user_wake(void) {
    io_service_t rd = find_service("IOPMrootDomain");
    if (!rd) return 1;
    int full = 1;
    CFTypeRef sc = IORegistryEntryCreateCFProperty(rd, CFSTR("System Capabilities"), kCFAllocatorDefault, 0);
    if (sc && CFGetTypeID(sc) == CFNumberGetTypeID()) {
        int64_t caps = 0;
        if (CFNumberGetValue((CFNumberRef)sc, kCFNumberSInt64Type, &caps)) {
            /* Bit 1 (0x2) = kIOPMSystemCapabilityGraphics; DarkWake lacks Graphics */
            full = ((caps & 0x2) != 0);
        }
    }
    if (sc) CFRelease(sc);
    IOObjectRelease(rd);
    return full;
}

static void deepsleep_cb(void *refcon, io_service_t svc, natural_t msg_type, void *msg_arg) {
    (void)refcon; (void)svc;
    switch (msg_type) {
        case kIOMessageCanSystemSleep:
            IOAllowPowerChange(g_ds_root_port, (long)msg_arg);
            break;
        case kIOMessageSystemWillSleep:
            IOAllowPowerChange(g_ds_root_port, (long)msg_arg);
            break;
        case kIOMessageSystemHasPoweredOn: {
            if (!is_full_user_wake()) break; /* Ignore DarkWake / Power Nap maintenance wakes */
            char hbuf[16], sbuf[16], tbuf[16], dbuf[16];
            snprintf(hbuf, sizeof(hbuf), "%d", g_ds_orig_hibernate);
            snprintf(sbuf, sizeof(sbuf), "%d", g_ds_orig_standby);
            snprintf(tbuf, sizeof(tbuf), "%d", g_ds_orig_ttys);
            snprintf(dbuf, sizeof(dbuf), "%d", g_ds_orig_disablesleep);
            char *av_rest[] = {
                "/usr/bin/pmset", "-a",
                "hibernatemode", hbuf,
                "standby", sbuf,
                "ttyskeepawake", tbuf,
                "disablesleep", dbuf,
                NULL
            };
            (void)run_argv("/usr/bin/pmset", av_rest, NULL, 0);
            if (g_ds_restore_profile[0] &&
                strcmp(g_ds_restore_profile, "default") != 0 &&
                strcmp(g_ds_restore_profile, "custom") != 0 &&
                strcmp(g_ds_restore_profile, "none") != 0) {
                usleep(1500000);
                (void)apply_profile_impl(g_ds_restore_profile, 1);
            }
            if (g_ds_rl) CFRunLoopStop(g_ds_rl);
            break;
        }
        default:
            break;
    }
}

static void deepsleep_trigger_timer_cb(CFRunLoopTimerRef timer, void *info) {
    (void)timer; (void)info;
    char *av_set[] = {
        "/usr/bin/pmset", "-a",
        "disablesleep", "0",
        "hibernatemode", "25",
        "standby", "1",
        "ttyskeepawake", "0",
        NULL
    };
    (void)run_argv("/usr/bin/pmset", av_set, NULL, 0);
    char *av_slp[] = { "/usr/bin/pmset", "sleepnow", NULL };
    (void)run_argv("/usr/bin/pmset", av_slp, NULL, 0);
}

static int cmd_deepsleep_watcher(const char *restore_profile, int orig_hib, int orig_stby, int orig_ttys, int orig_dis) {
    if (geteuid() != 0) return 1;
    setsid();
    int devnull = open("/dev/null", O_RDWR);
    if (devnull >= 0) {
        dup2(devnull, STDIN_FILENO);
        dup2(devnull, STDOUT_FILENO);
        dup2(devnull, STDERR_FILENO);
        if (devnull > 2) close(devnull);
    }
    close_inherited_fds();

    write_pidfile_owned(DEEPSLEEP_PIDFILE);
    g_ds_orig_hibernate = orig_hib;
    g_ds_orig_standby = orig_stby;
    g_ds_orig_ttys = orig_ttys;
    g_ds_orig_disablesleep = orig_dis;

    snprintf(g_ds_restore_profile, sizeof(g_ds_restore_profile), "%s", restore_profile ? restore_profile : "none");
    if (pipe(g_ds_sigpipe) == 0) {
        fcntl(g_ds_sigpipe[0], F_SETFL, O_NONBLOCK);
        fcntl(g_ds_sigpipe[1], F_SETFL, O_NONBLOCK);
    }

    g_ds_rl = CFRunLoopGetCurrent();
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = deepsleep_sigterm;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    signal(SIGHUP, SIG_IGN);

    CFFileDescriptorRef fdref = NULL;
    CFRunLoopSourceRef fdsrc = NULL;
    if (g_ds_sigpipe[0] >= 0) {
        fdref = CFFileDescriptorCreate(kCFAllocatorDefault, g_ds_sigpipe[0], false, deepsleep_pipe_cb, NULL);
        if (fdref) {
            CFFileDescriptorEnableCallBacks(fdref, kCFFileDescriptorReadCallBack);
            fdsrc = CFFileDescriptorCreateRunLoopSource(kCFAllocatorDefault, fdref, 0);
            if (fdsrc) CFRunLoopAddSource(g_ds_rl, fdsrc, kCFRunLoopCommonModes);
        }
    }

    IONotificationPortRef notify_port = NULL;
    io_object_t notifier = MACH_PORT_NULL;
    g_ds_root_port = IORegisterForSystemPower(NULL, &notify_port, deepsleep_cb, &notifier);
    if (g_ds_root_port == MACH_PORT_NULL || notify_port == NULL) {
        char *av_slp[] = { "/usr/bin/pmset", "sleepnow", NULL };
        (void)run_argv("/usr/bin/pmset", av_slp, NULL, 0);
        unlink_pidfile_if_owned(DEEPSLEEP_PIDFILE);
        return 1;
    }
    CFRunLoopAddSource(g_ds_rl, IONotificationPortGetRunLoopSource(notify_port), kCFRunLoopCommonModes);

    CFRunLoopTimerRef t = CFRunLoopTimerCreate(
        kCFAllocatorDefault,
        CFAbsoluteTimeGetCurrent() + 0.2,
        0, 0, 0, deepsleep_trigger_timer_cb, NULL);
    if (t) CFRunLoopAddTimer(g_ds_rl, t, kCFRunLoopCommonModes);

    CFRunLoopRun();

    if (t) {
        CFRunLoopTimerInvalidate(t);
        CFRelease(t);
    }
    IODeregisterForSystemPower(&notifier);
    IOServiceClose(g_ds_root_port);
    IONotificationPortDestroy(notify_port);
    if (fdsrc) { CFRunLoopSourceInvalidate(fdsrc); CFRelease(fdsrc); }
    if (fdref) { CFFileDescriptorInvalidate(fdref); CFRelease(fdref); }
    if (g_ds_sigpipe[0] >= 0) close(g_ds_sigpipe[0]);
    if (g_ds_sigpipe[1] >= 0) close(g_ds_sigpipe[1]);
    unlink_pidfile_if_owned(DEEPSLEEP_PIDFILE);
    return 0;
}

static int spawn_deepsleep_watcher(const char *prev, int orig_hib, int orig_stby, int orig_ttys, int orig_dis) {
    char exe[PROC_PIDPATHINFO_MAXSIZE] = {0};
    uint32_t sz = (uint32_t)sizeof(exe);
    if (_NSGetExecutablePath(exe, &sz) != 0) return 1;

    char hbuf[16], sbuf[16], tbuf[16], dbuf[16];
    snprintf(hbuf, sizeof(hbuf), "%d", orig_hib);
    snprintf(sbuf, sizeof(sbuf), "%d", orig_stby);
    snprintf(tbuf, sizeof(tbuf), "%d", orig_ttys);
    snprintf(dbuf, sizeof(dbuf), "%d", orig_dis);

    pid_t pid = fork();
    if (pid < 0) return 1;
    if (pid == 0) {
        pid_t gpid = fork();
        if (gpid == 0) {
            char *argv_child[8] = { exe, "_deepsleep-watch", (char *)prev, hbuf, sbuf, tbuf, dbuf, NULL };
            execv(exe, argv_child);
            _exit(127);
        }
        _exit(gpid < 0 ? 1 : 0);
    }
    int st = 0;
    (void)waitpid(pid, &st, 0);
    return 0;
}

static int cmd_deepsleep(int restore_on_wake) {
    if (geteuid() != 0) {
        fprintf(stderr, "%s✗%s 'm1ctl deepsleep' requires sudo (run: sudo m1ctl deepsleep)\n", C_RED, C_RESET);
        return 1;
    }
    deepsleep_stop_existing();
    M1TelemetrySnapshot s;
    m1_collect_snapshot(&s, 50);
    const char *prev = (restore_on_wake && s.active_profile[0]) ? s.active_profile : "none";

    int orig_hib = s.has_battery ? 3 : 0;
    int orig_stby = s.has_battery ? 1 : 0;
    int orig_ttys = 1;
    int orig_dis = 0;
    read_pmset_int_val("hibernatemode", &orig_hib);
    read_pmset_int_val("standby", &orig_stby);
    read_pmset_int_val("ttyskeepawake", &orig_ttys);
    read_pmset_int_val("SleepDisabled", &orig_dis);

    printf("%s⚡%s Preparing true deep sleep (hibernatemode=25; saved hib=%d)...\n", C_CYAN, C_RESET, orig_hib);
    if (restore_on_wake && strcmp(prev, "default") != 0 && strcmp(prev, "custom") != 0) {
        printf("  %s•%s Saved active profile: %s%s%s (will auto-restore on full wake)\n",
               C_CYAN, C_RESET, C_MAGENTA, prev, C_RESET);
    } else {
        printf("  %s•%s Wake mode: stay on %sdefault%s\n", C_CYAN, C_RESET, C_GREEN, C_RESET);
    }

    (void)cmd_profile("default");
    if (spawn_deepsleep_watcher(prev, orig_hib, orig_stby, orig_ttys, orig_dis) != 0) {
        fprintf(stderr, "%s✗%s failed to launch deepsleep watcher\n", C_RED, C_RESET);
        return 1;
    }
    printf("  %s✓%s Entering deep sleep now...\n", C_GREEN, C_RESET);
    return 0;
}

int m1_deepsleep_quiet(int restore_on_wake, char *msg_buf, size_t msg_sz) {
    if (geteuid() != 0) {
        snprintf(msg_buf, msg_sz, "Deep Sleep requires sudo (run: sudo m1ctl)");
        return 1;
    }
    deepsleep_stop_existing();
    M1TelemetrySnapshot s;
    m1_collect_snapshot(&s, 50);
    const char *prev = (restore_on_wake && s.active_profile[0]) ? s.active_profile : "none";

    int orig_hib = s.has_battery ? 3 : 0;
    int orig_stby = s.has_battery ? 1 : 0;
    int orig_ttys = 1;
    int orig_dis = 0;
    read_pmset_int_val("hibernatemode", &orig_hib);
    read_pmset_int_val("standby", &orig_stby);
    read_pmset_int_val("ttyskeepawake", &orig_ttys);
    read_pmset_int_val("SleepDisabled", &orig_dis);

    char tmp[128];
    (void)m1_apply_profile_quiet("default", tmp, sizeof(tmp));

    if (spawn_deepsleep_watcher(prev, orig_hib, orig_stby, orig_ttys, orig_dis) != 0) {
        snprintf(msg_buf, msg_sz, "Deep Sleep failed: could not launch watcher");
        return 1;
    }
    if (restore_on_wake && strcmp(prev, "default") != 0 && strcmp(prev, "custom") != 0) {
        snprintf(msg_buf, msg_sz, "Entering 0W Deep Sleep (will restore '%s' on wake)...", prev);
    } else {
        snprintf(msg_buf, msg_sz, "Entering 0W Deep Sleep (hibernatemode=25)...");
    }
    return 0;
}

/* ---- 10c. Extra Tweaks (Compositor Turbo, Low-Latency Net, One-Shot RAM+VRAM Purge) ---- */
int m1_set_extra_ui_quiet(int on, char *msg_buf, size_t msg_sz) {
    int rt_rc = write_reduce_transparency(on ? 1 : 0);
    int sls_rc = 0;
    if (on) {
        sls_rc |= sls_set_debug_options(0x00004100U); /* global window shadows OFF */
        sls_rc |= sls_set_debug_options(0x8000004CU); /* server_blur_method = 0 */
        sls_rc |= sls_set_debug_options(0x80000118U); /* gWSSurfaceCAPurgeableOption = 0 */
        if (rt_rc != 0 && sls_rc != 0) {
            if (msg_buf && msg_sz > 0) {
                snprintf(msg_buf, msg_sz, "Compositor Turbo ON failed (cannot resolve console user / write defaults)");
            }
            return 1;
        }
        if (msg_buf && msg_sz > 0) {
            if (sls_rc == 0) {
                snprintf(msg_buf, msg_sz, "Compositor Turbo ON (reduceTransparency + no shadows/blur + CA purgeable)");
            } else {
                snprintf(msg_buf, msg_sz, "Compositor Turbo ON (reduceTransparency; shadows/blur need AMFI off)");
            }
        }
        return 0;
    }

    sls_rc |= sls_set_debug_options(0x00000100U); /* restore stock global flags */
    sls_rc |= sls_set_debug_options(0x80000145U); /* server_blur_method = 2 */
    sls_rc |= sls_set_debug_options(0x80000119U); /* gWSSurfaceCAPurgeableOption = 1 */
    if (rt_rc != 0 && sls_rc != 0) {
        if (msg_buf && msg_sz > 0) {
            snprintf(msg_buf, msg_sz, "Compositor Turbo OFF failed (cannot resolve console user / write defaults)");
        }
        return 1;
    }
    if (msg_buf && msg_sz > 0) {
        snprintf(msg_buf, msg_sz, "Compositor Turbo OFF (stock macOS transparency, shadows & blur restored)");
    }
    return 0;
}

static int extra_net_impl(int on, int quiet, char *msg_buf, size_t msg_sz) {
    if (geteuid() != 0) {
        if (msg_buf && msg_sz > 0) {
            snprintf(msg_buf, msg_sz, "Requires root — press 's' to relaunch with sudo m1ctl");
        }
        return 1;
    }
    int rc = 0;
    if (on) {
        rc |= sysctl_i32_set_q("kern.skywalk.flowswitch.rx_agg_tcp_host", 0, quiet);
        rc |= sysctl_i32_set_q("net.inet.tcp.delayed_ack", 0, quiet);
        if (msg_buf && msg_sz > 0) {
            if (rc == 0) {
                snprintf(msg_buf, msg_sz, "Low-Latency Net ON (rx_agg_tcp_host=0, delayed_ack=0)");
            } else {
                snprintf(msg_buf, msg_sz, "Low-Latency Net ON failed (sysctl write error)");
            }
        }
    } else {
        rc |= sysctl_i32_set_q("kern.skywalk.flowswitch.rx_agg_tcp_host", 2, quiet);
        rc |= sysctl_i32_set_q("net.inet.tcp.delayed_ack", 3, quiet);
        if (msg_buf && msg_sz > 0) {
            if (rc == 0) {
                snprintf(msg_buf, msg_sz, "Low-Latency Net OFF (rx_agg_tcp_host=2, delayed_ack=3)");
            } else {
                snprintf(msg_buf, msg_sz, "Low-Latency Net OFF failed (sysctl write error)");
            }
        }
    }
    return rc ? 1 : 0;
}

int m1_set_extra_net_quiet(int on, char *msg_buf, size_t msg_sz) {
    return extra_net_impl(on, 1, msg_buf, msg_sz);
}

int m1_extra_purge_quiet(char *msg_buf, size_t msg_sz) {
    if (geteuid() != 0) {
        if (msg_buf && msg_sz > 0) {
            snprintf(msg_buf, msg_sz, "Requires root — press 's' to relaunch with sudo m1ctl");
        }
        return 1;
    }
    const char *purge_exe = (access("/usr/sbin/purge", X_OK) == 0) ? "/usr/sbin/purge" : "/usr/bin/purge";
    if (access(purge_exe, X_OK) != 0) {
        if (msg_buf && msg_sz > 0) {
            snprintf(msg_buf, msg_sz, "RAM purge binary not found (/usr/sbin/purge)");
        }
        return 1;
    }

    double before_mb = get_free_ram_mb();
    sync();
    char *av_purge[] = { (char *)purge_exe, NULL };
    char purge_out[128] = {0};
    if (run_argv(purge_exe, av_purge, purge_out, sizeof(purge_out)) != 0) {
        if (msg_buf && msg_sz > 0) {
            snprintf(msg_buf, msg_sz, "RAM purge failed executing %s", purge_exe);
        }
        return 1;
    }
    (void)m1_gpu_purge_quiet(NULL, 0);
    double after_mb = get_free_ram_mb();
    double delta_mb = after_mb - before_mb;
    if (fabs(delta_mb) < 0.5) delta_mb = 0.0;

    if (msg_buf && msg_sz > 0) {
        snprintf(msg_buf, msg_sz, "Purged RAM & VRAM: free %.0f MB → %.0f MB (%+.0f MB)",
                 before_mb, after_mb, delta_mb);
    }
    return 0;
}

static void read_extra_state(int *out_rt, int *out_sls_on, int *out_rx_agg,
                             int *out_delayed_ack, double *out_free_ram_mb) {
    int rt = read_reduce_transparency();
    uint32_t sls_opts = 0;
    int sls_on = (sls_get_debug_options(&sls_opts) == 0 && (sls_opts & 0x4000U) != 0) ? 1 : 0;
    int rx_agg = 2;
    int dack = 3;
    (void)sysctl_i32_get("kern.skywalk.flowswitch.rx_agg_tcp_host", &rx_agg);
    (void)sysctl_i32_get("net.inet.tcp.delayed_ack", &dack);
    double free_mb = get_free_ram_mb();
    if (out_rt) *out_rt = rt;
    if (out_sls_on) *out_sls_on = sls_on;
    if (out_rx_agg) *out_rx_agg = rx_agg;
    if (out_delayed_ack) *out_delayed_ack = dack;
    if (out_free_ram_mb) *out_free_ram_mb = free_mb;
}

static void print_extra_ui_line(int rt, int sls_on) {
    if (rt && sls_on) {
        printf("  %-26s %sON (reduceTransparency + SLS no-shadows/blur)%s\n",
               "compositor_turbo (ui)", C_GREEN, C_RESET);
    } else if (rt) {
        printf("  %-26s %sON (reduceTransparency only)%s\n",
               "compositor_turbo (ui)", C_GREEN, C_RESET);
    } else if (sls_on) {
        printf("  %-26s %sON (SLS no-shadows/blur only)%s\n",
               "compositor_turbo (ui)", C_CYAN, C_RESET);
    } else {
        printf("  %-26s %sOFF%s\n",
               "compositor_turbo (ui)", C_DIM, C_RESET);
    }
}

static void print_extra_net_line(int rx_agg, int dack) {
    if (rx_agg == 0 && dack == 0) {
        printf("  %-26s %sON (rx_agg_tcp_host=0 · delayed_ack=0)%s\n",
               "low_latency_net  (net)", C_GREEN, C_RESET);
    } else {
        printf("  %-26s %sOFF (rx_agg_tcp_host=%d · delayed_ack=%d)%s\n",
               "low_latency_net  (net)", C_DIM, rx_agg, dack, C_RESET);
    }
}

static void print_extra_ram_line(double free_mb) {
    printf("  %-26s %s%.0f MB free%s %s(run 'sudo m1ctl extra purge')%s\n",
           "free_ram         (purge)", C_CYAN, free_mb, C_RESET, C_DIM, C_RESET);
}

static int cmd_extra_status(void) {
    int rt = 0, sls_on = 0, rx_agg = 2, dack = 3;
    double free_mb = 0.0;
    read_extra_state(&rt, &sls_on, &rx_agg, &dack, &free_mb);
    print_section("Extra Tweaks (Stackable)");
    print_extra_ui_line(rt, sls_on);
    print_extra_net_line(rx_agg, dack);
    print_extra_ram_line(free_mb);
    return 0;
}

static int cmd_extra(int argc, char **argv) {
    const char *sub = (argc >= 3) ? argv[2] : "status";
    if (strcmp(sub, "status") == 0) {
        return cmd_extra_status();
    } else if (strcmp(sub, "--help") == 0 || strcmp(sub, "-h") == 0 || strcmp(sub, "help") == 0) {
        printf("usage: m1ctl extra <status|on|off|ui <on|off|status>|net <on|off|status>|purge>\n");
        return 0;
    } else if (strcmp(sub, "on") == 0) {
        if (geteuid() != 0) {
            fprintf(stderr, "%s✗%s 'm1ctl extra on' requires sudo (run: sudo m1ctl extra on)\n", C_RED, C_RESET);
            return 1;
        }
        printf("\n%s•%s Enabling Extra Tweaks (Compositor Turbo + Low-Latency Net + Purge)...\n", C_CYAN, C_RESET);
        char msg[256] = {0};
        int rc = 0;
        if (m1_set_extra_ui_quiet(1, msg, sizeof(msg)) == 0) {
            printf("  %s✓%s %s\n", C_GREEN, C_RESET, msg);
        } else {
            fprintf(stderr, "  %s✗%s %s\n", C_RED, C_RESET, msg);
            rc = 1;
        }
        rc |= extra_net_impl(1, 0, NULL, 0);
        if (m1_extra_purge_quiet(msg, sizeof(msg)) == 0) {
            printf("  %s✓%s %s\n", C_GREEN, C_RESET, msg);
        } else {
            fprintf(stderr, "  %s✗%s %s\n", C_RED, C_RESET, msg);
            rc = 1;
        }
        return rc ? 1 : 0;
    } else if (strcmp(sub, "off") == 0) {
        if (geteuid() != 0) {
            fprintf(stderr, "%s✗%s 'm1ctl extra off' requires sudo (run: sudo m1ctl extra off)\n", C_RED, C_RESET);
            return 1;
        }
        printf("\n%s•%s Disabling Extra Tweaks (stock UI & network)...\n", C_CYAN, C_RESET);
        char msg[256] = {0};
        int rc = 0;
        if (m1_set_extra_ui_quiet(0, msg, sizeof(msg)) == 0) {
            printf("  %s✓%s %s\n", C_GREEN, C_RESET, msg);
        } else {
            fprintf(stderr, "  %s✗%s %s\n", C_RED, C_RESET, msg);
            rc = 1;
        }
        rc |= extra_net_impl(0, 0, NULL, 0);
        return rc ? 1 : 0;
    } else if (strcmp(sub, "ui") == 0) {
        const char *act = (argc >= 4) ? argv[3] : "status";
        if (strcmp(act, "status") == 0) {
            int rt = 0, sls_on = 0;
            read_extra_state(&rt, &sls_on, NULL, NULL, NULL);
            print_extra_ui_line(rt, sls_on);
            return 0;
        } else if (strcmp(act, "on") == 0 || strcmp(act, "off") == 0) {
            char msg[256] = {0};
            int on = (strcmp(act, "on") == 0) ? 1 : 0;
            if (m1_set_extra_ui_quiet(on, msg, sizeof(msg)) != 0) {
                fprintf(stderr, "%s✗%s %s\n", C_RED, C_RESET, msg);
                return 1;
            }
            printf("  %s✓%s %s\n", C_GREEN, C_RESET, msg);
            return 0;
        }
        fprintf(stderr, "usage: m1ctl extra ui <on|off|status>\n");
        return 1;
    } else if (strcmp(sub, "net") == 0) {
        const char *act = (argc >= 4) ? argv[3] : "status";
        if (strcmp(act, "status") == 0) {
            int rx_agg = 2, dack = 3;
            read_extra_state(NULL, NULL, &rx_agg, &dack, NULL);
            print_extra_net_line(rx_agg, dack);
            return 0;
        } else if (strcmp(act, "on") == 0 || strcmp(act, "off") == 0) {
            if (geteuid() != 0) {
                fprintf(stderr, "%s✗%s 'm1ctl extra net %s' requires sudo (run: sudo m1ctl extra net %s)\n",
                        C_RED, C_RESET, act, act);
                return 1;
            }
            return extra_net_impl(strcmp(act, "on") == 0, 0, NULL, 0);
        }
        fprintf(stderr, "usage: sudo m1ctl extra net <on|off|status>\n");
        return 1;
    } else if (strcmp(sub, "purge") == 0) {
        if (geteuid() != 0) {
            fprintf(stderr, "%s✗%s 'm1ctl extra purge' requires sudo (run: sudo m1ctl extra purge)\n", C_RED, C_RESET);
            return 1;
        }
        char msg[256] = {0};
        if (m1_extra_purge_quiet(msg, sizeof(msg)) != 0) {
            fprintf(stderr, "%s✗%s %s\n", C_RED, C_RESET, msg);
            return 1;
        }
        printf("  %s✓%s %s\n", C_GREEN, C_RESET, msg);
        return 0;
    }
    fprintf(stderr, "usage: m1ctl extra <status|on|off|ui <on|off|status>|net <on|off|status>|purge>\n");
    return 1;
}

static int cmd_mem(int argc, char **argv) {
    const char *sub = (argc >= 3) ? argv[2] : "status";
    if (strcmp(sub, "purge") == 0) {
        if (geteuid() != 0) {
            fprintf(stderr, "%s✗%s 'm1ctl mem purge' requires sudo (run: sudo m1ctl mem purge)\n", C_RED, C_RESET);
            return 1;
        }
        char msg[256] = {0};
        if (m1_extra_purge_quiet(msg, sizeof(msg)) != 0) {
            fprintf(stderr, "%s✗%s %s\n", C_RED, C_RESET, msg);
            return 1;
        }
        printf("  %s✓%s %s\n", C_GREEN, C_RESET, msg);
        return 0;
    } else if (strcmp(sub, "status") == 0) {
        print_extra_ram_line(get_free_ram_mb());
        return 0;
    } else if (strcmp(sub, "--help") == 0 || strcmp(sub, "-h") == 0 || strcmp(sub, "help") == 0) {
        printf("usage: sudo m1ctl mem purge\n       m1ctl mem status\n");
        return 0;
    }
    fprintf(stderr, "usage: sudo m1ctl mem purge\n");
    return 1;
}

/* ---- 11. Styled Status Command (No Duplicate IOKit Calls) ---- */
static int cmd_status(void) {
    M1TelemetrySnapshot s;
    m1_collect_snapshot(&s, 200);

    printf("\n%s%s⚡ apple-m1ctl%s %sv%s%s  %s·%s  %s%s%s  %s(macOS %s · %llu GB)%s\n",
           C_BOLD, C_CYAN, C_RESET, C_DIM, M1CTL_VERSION, C_RESET,
           C_DIM, C_RESET, C_BOLD, s.chip_brand, C_RESET, C_DIM, s.macos_ver,
           (unsigned long long)(s.total_ram_mb / 1024), C_RESET);
    char prof_disp[256];
    if (s.ultra_active) {
        m1_format_rainbow_phase("ULTRA", prof_disp, sizeof(prof_disp), 1, 0);
    } else {
        snprintf(prof_disp, sizeof(prof_disp), "%s%s%s", C_MAGENTA, s.active_profile, C_RESET);
    }
    printf("  %sMode:%s %s%s%s   %sPrivilege:%s %s%s%s   %sProfile:%s %s   %sPower:%s %s%s%s\n",
           C_DIM, C_RESET, s.amfi_off ? C_GREEN : C_YELLOW,
           s.amfi_off ? "ENTITLED (AMFI off)" : "ROOT FALLBACK (AMFI on)", C_RESET,
           C_DIM, C_RESET, s.is_root ? C_GREEN : C_YELLOW, s.is_root ? "root" : "user (read-only)", C_RESET,
           C_DIM, C_RESET, prof_disp,
           C_DIM, C_RESET, s.ac_connected ? C_GREEN : C_YELLOW,
           s.has_battery ? (s.ac_connected ? "AC connected" : "Battery") : "AC (desktop)", C_RESET);
    if (s.update_available) {
        printf("  %s↑ Update available:%s %s%s%s (run %sm1ctl update%s)\n",
               C_YELLOW, C_RESET, C_GREEN, s.latest_version, C_RESET, C_CYAN, C_RESET);
    }

    print_section("Silicon CPU Clocks & Topology");
    for (int i = 0; i < s.cpu_domain_count; i++) {
        const M1CpuDomain *d = &s.cpu_domains[i];
        printf("  %-8s range=%u..%u MHz   fixed=%s%u MHz%s%s\n",
               d->name, d->min_mhz, d->max_mhz,
               d->cur_fixed_mhz > 0 ? C_MAGENTA : C_DIM,
               d->cur_fixed_mhz, C_RESET,
               d->cur_fixed_mhz > 0 ? " (locked)" : " (dynamic DVFS)");
    }

    print_section("XNU / IOGPU / APFS & System");
    printf("  %-34s %s%d%s\n", "kern.timer.coalescing_enabled", s.timer_coalesce == 0 ? C_MAGENTA : C_CYAN, s.timer_coalesce, C_RESET);
    printf("  %-34s %s%d%s\n", "kern.sched_rt_avoid_cpu0", s.sched_rt_avoid_cpu0 > 0 ? C_MAGENTA : C_DIM, s.sched_rt_avoid_cpu0, C_RESET);
    printf("  %-34s %s%d%s\n", "kern.suspend_cluster_powerdown",
           s.suspend_cluster_powerdown > 0 ? C_MAGENTA : C_DIM, s.suspend_cluster_powerdown, C_RESET);
    printf("  %-34s %s%d us%s  %s(wq_stall=%d us · wq_pool=%ds)%s\n",
           "kern.ulock_adaptive_spin_usecs", s.ulock_spin_us > 20 ? C_MAGENTA : C_CYAN, s.ulock_spin_us, C_RESET,
           C_DIM, s.wq_stalled_us, s.wq_reduce_us / 1000000, C_RESET);
    printf("  %-34s %s%d%s  %s(ipc_be=%d · apfs_oc_dirty=%d)%s\n",
           "debug.lowpri_throttle_enabled", s.lowpri_throttle ? C_GREEN : C_DIM, s.lowpri_throttle, C_RESET,
           C_DIM, s.ipc_throttle_be, s.apfs_oc_dirty, C_RESET);
    printf("  %-34s %s%d%s\n", "debug.noidle", s.noidle ? C_MAGENTA : C_DIM, s.noidle, C_RESET);
    printf("  %-34s %s%d%s  %s(lwm=%d MB · limit=%d MB)%s\n",
           "iogpu.disable_wired_collector", s.gpu_disable_collector ? C_MAGENTA : C_DIM, s.gpu_disable_collector, C_RESET,
           C_DIM, s.gpu_wired_lwm_mb, s.gpu_wired_limit_mb, C_RESET);
    if (s.gpu_stats_ok) {
        printf("  %-34s %s%d%%%s  %s(in-use %.0f MB / alloc %.0f MB%s%s)%s\n",
               "agx_gpu_live", C_CYAN, s.gpu_util_pct, C_RESET,
               C_DIM, s.gpu_inuse_mb, s.gpu_alloc_mb,
               s.gpu_pstate_active > 0 ? ", P-state LOCKED" : "", C_DIM, C_RESET);
    }
    printf("  %-34s %s%s%s", "pmp_sleep_safe_keepalive", s.keepalive_pid > 0 ? C_GREEN : C_DIM,
           s.keepalive_pid > 0 ? (s.ultra_active ? "active (ULTRA)" : "active") : "inactive", C_RESET);
    if (s.keepalive_pid > 0) printf(" %s(pid=%d)%s", C_DIM, (int)s.keepalive_pid, C_RESET);
    printf("\n");
    printf("  %-34s %s%d/%d pinned to E-cores%s\n", "daemon_ecore_isolation",
           s.isolate_bg > 0 ? C_GREEN : C_DIM, s.isolate_bg, s.isolate_total, C_RESET);
    if (s.has_battery && s.charge_ok) {
        printf("  %-34s %s%s%s %s(%s · %s)%s\n", "ac_charge_control",
               s.charge_bypass ? C_YELLOW : C_GREEN,
               s.charge_bypass ? "BYPASS (direct AC)" : "NORMAL", C_RESET,
               C_DIM, s.charge_key, s.ac_connected ? "AC connected" : "on battery", C_RESET);
    } else if (!s.has_battery) {
        printf("  %-34s %sn/a (desktop / AC-only)%s\n", "ac_charge_control", C_DIM, C_RESET);
    }
    printf("  %-34s %sUI:%s%s  %s·%s  %sNET:%s%s  %s·%s  %sFreeRAM:%.0f MB%s\n",
           "extra_tweaks",
           s.extra_ui_on ? C_GREEN : C_DIM, s.extra_ui_on ? "ON" : "OFF", C_RESET,
           C_DIM, C_RESET,
           s.extra_net_on ? C_GREEN : C_DIM, s.extra_net_on ? "ON" : "OFF", C_RESET,
           C_DIM, C_RESET,
           C_CYAN, s.free_ram_mb, C_RESET);

    print_section("AppleCLPC & Power");
    printf("  %-34s %s%.2f W%s   %sHIP:%s %.2f W   %sLPM:%s %.2f W   %sMaxPkg:%s %.0f W\n",
           "pkg-avg-therm-power-target", C_CYAN, s.clpc_therm_w, C_RESET,
           C_DIM, C_RESET, s.clpc_hip_w, C_DIM, C_RESET, s.clpc_lpm_w, C_DIM, C_RESET, s.clpc_max_pkg_w);
    if (s.clpc_game_mode >= 0) {
        printf("  %-34s %s%s%s   %sSustainable:%s %s%s%s\n",
               "clpc_game_mode", s.clpc_game_mode ? C_MAGENTA : C_DIM, s.clpc_game_mode ? "ON" : "OFF", C_RESET,
               C_DIM, C_RESET, s.clpc_sustainable_mode > 0 ? C_GREEN : C_DIM,
               s.clpc_sustainable_mode > 0 ? "ON" : "OFF", C_RESET);
    }
    if (s.power_ok) {
        printf("  %-34s %s%.2f W%s  (P-Core %.2fW · E-Core %.2fW · GPU %.2fW)\n",
               "live_soc_power", C_BOLD, s.pkg_w, C_RESET, s.pcpu_w, s.ecpu_w, s.gpu_w);
    }
    if (s.smc_power_ok) {
        printf("  %-34s %s%.2f W%s  (DC-In %.2fW via AppleSMC PSTR/PDTR)\n",
               "live_system_power", C_CYAN, s.sys_w, C_RESET, s.dcin_w);
    }

    if (s.pmp_ok) {
        print_section("ApplePMP Fabric DVFS");
        printf("  %sPing delta:%s %llu ticks   %sDomains:%s %llu\n\n",
               C_DIM, C_RESET, s.pmp_ping_ticks, C_DIM, C_RESET, s.pmp_num_domains);
        for (uint64_t d = 0; d < s.pmp_num_domains; d++) {
            const M1PmpDomain *dm = &s.pmp_domains[d];
            const char *mn = (dm->def_min < 16 && dm->state_names[dm->def_min][0]) ? dm->state_names[dm->def_min] : "?";
            const char *mx = (dm->def_max < 16 && dm->state_names[dm->def_max][0]) ? dm->state_names[dm->def_max] : "?";
            int locked = (dm->num_states > 0 && dm->def_min == dm->def_max && dm->def_min == dm->num_states - 1);
            printf("  %s[%llu]%s  %s%-10s%s %s%-8s%s .. %s%-8s%s (%llu states)\n",
                   C_DIM, d, C_RESET, C_BOLD, dm->name, C_RESET,
                   locked ? C_MAGENTA : C_CYAN, mn, C_RESET,
                   locked ? C_MAGENTA : C_GREEN, mx, C_RESET, dm->num_states);
        }
    }

    if (s.smc_ok && s.smc_sensor_count > 0) {
        print_section(s.smc_from_keys_fallback ? "AppleSMC Thermal Sensors (Keys)" : "AppleSMC Thermal Sensors");
        for (int i = 0; i < s.smc_sensor_count; i++) {
            const M1SmcSensor *sn = &s.smc_sensors[i];
            if (sn->is_mpl) {
                printf("  %s[%2d]%s  %s%-6s%s  %s%d%s  %s(thermal pressure level)%s\n",
                       C_DIM, i, C_RESET, C_BOLD, sn->key, C_RESET,
                       sn->int_val > 0 ? C_RED : C_GREEN, sn->int_val, C_RESET, C_DIM, C_RESET);
            } else {
                printf("  %s[%2d]%s  %s%-6s%s  %s%6.2f °C%s  ",
                       C_DIM, i, C_RESET, C_CYAN, sn->key, C_RESET, temp_color(sn->temp_c), sn->temp_c, C_RESET);
                print_bar(sn->temp_c, 105.0, 20, temp_color(sn->temp_c));
                printf("\n");
            }
        }
    }

    if (s.fan_count > 0) {
        print_section("Active Cooling Fans");
        for (int i = 0; i < s.fan_count; i++) {
            printf("  Fan #%d: %s%.0f RPM%s (%.0f..%.0f, %s)\n",
                   s.fans[i].index, C_CYAN, s.fans[i].actual_rpm, C_RESET,
                   s.fans[i].min_rpm, s.fans[i].max_rpm, s.fans[i].manual_mode ? "manual" : "auto");
        }
    }
    return 0;
}

/* ---- 12. Process & Command Boost (QoS, Nice, WakeMon, IOPOL, Anti-Sleep, --ultra) ---- */
static volatile sig_atomic_t g_boost_child_pid = 0;

static void boost_sig_forward(int sig) {
    pid_t c = (pid_t)g_boost_child_pid;
    if (c > 0) (void)kill(c, sig);
}

static int cmd_boost(int argc, char **argv) {
    int idx = 2;
    int use_ultra = 0;
    int has_pid = 0;
    int target_pid = 0;

    while (idx < argc) {
        if (strcmp(argv[idx], "--help") == 0 || strcmp(argv[idx], "-h") == 0) {
            printf("usage:\n"
                   "  sudo m1ctl boost --pid <pid>\n"
                   "  sudo m1ctl boost [--ultra] [--] <cmd> [args...]\n");
            return 0;
        } else if (strcmp(argv[idx], "--") == 0) {
            idx++;
            break;
        } else if (strcmp(argv[idx], "--ultra") == 0) {
            use_ultra = 1;
            idx++;
        } else if (strcmp(argv[idx], "--pid") == 0) {
            if (idx + 1 >= argc || parse_int_strict(argv[idx + 1], &target_pid) != 0 || target_pid <= 0) {
                fprintf(stderr, "%s✗%s invalid or missing pid for --pid\n", C_RED, C_RESET);
                return 1;
            }
            has_pid = 1;
            idx += 2;
        } else if (argv[idx][0] == '-') {
            fprintf(stderr, "%s✗%s unknown boost option '%s'\n", C_RED, C_RESET, argv[idx]);
            return 1;
        } else {
            break;
        }
    }

    if (has_pid) {
        if (use_ultra || idx < argc) {
            fprintf(stderr, "%s✗%s --pid cannot be combined with --ultra or a command\n", C_RED, C_RESET);
            return 1;
        }
        if (geteuid() != 0) {
            fprintf(stderr, "%s✗%s 'm1ctl boost --pid' requires sudo\n", C_RED, C_RESET);
            return 1;
        }
        if (kill((pid_t)target_pid, 0) != 0 && errno == ESRCH) {
            fprintf(stderr, "%s✗%s process pid=%d not found\n", C_RED, C_RESET, target_pid);
            return 1;
        }
        struct proc_rlimit_control_wakeupmon wm;
        memset(&wm, 0, sizeof(wm));
        wm.wm_flags = WAKEMON_DISABLE;
        wm.wm_rate = 0;
        if (proc_rlimit_control((pid_t)target_pid, RLIMIT_WAKEUPS_MONITOR, &wm) != 0) {
            fprintf(stderr, "%s!%s proc_rlimit_control(WAKEMON_DISABLE) pid=%d: %s\n",
                    C_YELLOW, C_RESET, target_pid, strerror(errno));
        }
        if (setpriority(PRIO_DARWIN_PROCESS, (id_t)target_pid, 0) != 0) {
            fprintf(stderr, "%s✗%s setpriority(PRIO_DARWIN_PROCESS, %d, 0) failed: %s\n",
                    C_RED, C_RESET, target_pid, strerror(errno));
            return 1;
        }
        if (setpriority(PRIO_PROCESS, (id_t)target_pid, -20) != 0) {
            fprintf(stderr, "%s✗%s setpriority(PRIO_PROCESS, %d, -20) failed: %s\n",
                    C_RED, C_RESET, target_pid, strerror(errno));
            return 1;
        }
        printf("  %s✓%s Boosted pid=%d (WAKEMON_DISABLE, PRIO_DARWIN_BG cleared, nice=-20)\n",
               C_GREEN, C_RESET, target_pid);
        return 0;
    }

    if (idx >= argc) {
        fprintf(stderr, "usage: sudo m1ctl boost --pid <pid>\n"
                        "       sudo m1ctl boost [--ultra] [--] <cmd> [args...]\n");
        return 1;
    }

    int need_restore = 0;
    const char *restore_prof = "default";
    if (use_ultra) {
        if (geteuid() != 0) {
            fprintf(stderr, "%s✗%s 'm1ctl boost --ultra' requires sudo\n", C_RED, C_RESET);
            return 1;
        }
        M1TelemetrySnapshot snap;
        m1_collect_snapshot(&snap, 0);
        if (strcmp(snap.active_profile, "ultra") != 0) {
            if (strcmp(snap.active_profile, "high") == 0) restore_prof = "high";
            else if (strcmp(snap.active_profile, "medium") == 0) restore_prof = "medium";
            else if (strcmp(snap.active_profile, "battery") == 0) restore_prof = "battery";
            else restore_prof = "default";

            int urc = apply_profile_impl("ultra", 1);
            if (urc == 2) {
                fprintf(stderr, "%s✗%s ULTRA blocked on battery! Plug in AC (charging or bypass) first\n",
                        C_RED, C_RESET);
                return 2;
            }
            if (urc != 0) {
                fprintf(stderr, "%s!%s ULTRA applied with warnings (check AMFI/sudo)\n", C_YELLOW, C_RESET);
            }
            need_restore = 1;
        }
    }

    IOPMAssertionID assert_sys = kIOPMNullAssertionID;
    IOPMAssertionID assert_disp = kIOPMNullAssertionID;
    int have_sys = (IOPMAssertionCreateWithName(
        kIOPMAssertionTypePreventUserIdleSystemSleep,
        kIOPMAssertionLevelOn,
        CFSTR("m1ctl boost"),
        &assert_sys) == kIOReturnSuccess);
    int have_disp = (IOPMAssertionCreateWithName(
        kIOPMAssertionTypePreventUserIdleDisplaySleep,
        kIOPMAssertionLevelOn,
        CFSTR("m1ctl boost"),
        &assert_disp) == kIOReturnSuccess);

    struct sigaction sa_ign, sa_fwd, old_int, old_term;
    memset(&sa_ign, 0, sizeof(sa_ign));
    sa_ign.sa_handler = SIG_IGN;
    sigemptyset(&sa_ign.sa_mask);
    memset(&sa_fwd, 0, sizeof(sa_fwd));
    sa_fwd.sa_handler = boost_sig_forward;
    sigemptyset(&sa_fwd.sa_mask);

    sigset_t blk_mask, old_mask;
    sigemptyset(&blk_mask);
    sigaddset(&blk_mask, SIGTERM);
    sigprocmask(SIG_BLOCK, &blk_mask, &old_mask);
    sigaction(SIGINT, &sa_ign, &old_int);
    sigaction(SIGTERM, &sa_fwd, &old_term);

    pid_t pid = fork();
    if (pid < 0) {
        int saved_err = errno;
        sigaction(SIGINT, &old_int, NULL);
        sigaction(SIGTERM, &old_term, NULL);
        sigprocmask(SIG_SETMASK, &old_mask, NULL);
        if (have_sys) IOPMAssertionRelease(assert_sys);
        if (have_disp) IOPMAssertionRelease(assert_disp);
        if (need_restore) (void)apply_profile_impl(restore_prof, 1);
        fprintf(stderr, "%s✗%s boost fork failed: %s\n", C_RED, C_RESET, strerror(saved_err));
        return 1;
    }

    if (pid == 0) {
        sigaction(SIGINT, &old_int, NULL);
        sigaction(SIGTERM, &old_term, NULL);
        sigprocmask(SIG_SETMASK, &old_mask, NULL);

        struct proc_rlimit_control_wakeupmon wm;
        memset(&wm, 0, sizeof(wm));
        wm.wm_flags = WAKEMON_DISABLE;
        wm.wm_rate = 0;
        (void)proc_rlimit_control(getpid(), RLIMIT_WAKEUPS_MONITOR, &wm);
        (void)setpriority(PRIO_DARWIN_PROCESS, 0, 0);
        (void)setpriority(PRIO_PROCESS, 0, -20);
        (void)setiopolicy_np(IOPOL_TYPE_DISK, IOPOL_SCOPE_PROCESS, IOPOL_IMPORTANT);
        (void)pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);

        execvp(argv[idx], &argv[idx]);
        fprintf(stderr, "%s✗%s boost execvp('%s') failed: %s\n", C_RED, C_RESET, argv[idx], strerror(errno));
        _exit(errno == ENOENT ? 127 : 126);
    }

    g_boost_child_pid = pid;
    sigprocmask(SIG_SETMASK, &old_mask, NULL);

    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    g_boost_child_pid = 0;
    sigaction(SIGINT, &old_int, NULL);
    sigaction(SIGTERM, &old_term, NULL);

    if (have_sys) IOPMAssertionRelease(assert_sys);
    if (have_disp) IOPMAssertionRelease(assert_disp);
    if (need_restore) (void)apply_profile_impl(restore_prof, 1);

    if (WIFEXITED(status)) return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return 1;
}

static void usage(void) {
    printf("\n%s%s⚡ apple-m1ctl%s %sv%s%s — Apple Silicon Power & Performance Controller\n\n",
           C_BOLD, C_CYAN, C_RESET, C_DIM, M1CTL_VERSION, C_RESET);
    printf("%sInteractive TUI (default when run with no args):%s\n", C_BOLD, C_RESET);
    printf("  %sm1ctl%s                           Launch interactive live dashboard & control TUI\n", C_CYAN, C_RESET);
    printf("  %ssudo m1ctl tui%s                  Launch TUI with full write privileges\n\n", C_CYAN, C_RESET);

    printf("%sProfiles & Controls (requires sudo for writes):%s\n", C_BOLD, C_RESET);
    printf("  sudo m1ctl profile <default|battery|medium|high|ultra>\n");
    printf("  m1ctl profile                   List profile details\n");
    printf("  sudo m1ctl boost --pid <pid>    Remove wakeups monitor & BG throttling, set nice=-20\n");
    printf("  sudo m1ctl boost [--ultra] [--] <cmd> [args...]\n");
    printf("                                  Launch command at USER_INTERACTIVE QoS, nice=-20, anti-sleep\n");
    printf("  m1ctl isolate status            Check background daemons on E-cores\n");
    printf("  sudo m1ctl isolate <on|off>     Pin noisy Apple daemons to E-cores\n");
    printf("  sudo m1ctl charge <status|bypass|normal>\n");
    printf("  m1ctl status                    Live sysctls, CLPC, PMP DVFS, GPU, power & temps\n\n");

    printf("%sGPU, Fan & Fine-Grained Controls:%s\n", C_BOLD, C_RESET);
    printf("  m1ctl gpu status | purge | pstate <off|min|mid|max> | power <0..100|reset>\n");
    printf("  m1ctl fan status | <auto|max|rpm>\n");
    printf("  m1ctl power [ms]                Live libIOReport wattage bars\n");
    printf("  m1ctl pmp dvfs | dvfs-set | dvfs-reset | temp-target <C> | fast-die <on|off>\n");
    printf("  m1ctl ppm status                ApplePassthroughPPM CPMS & Battery Pmax\n");
    printf("  m1ctl smc sensors | read <4CC>  Die temperatures & raw SMC read\n");
    printf("  m1ctl clpc ver | legend | tg-list | tg-limit <id> <on|off>\n");
    printf("  m1ctl clpc call <method> [domain] [cluster] | policy | power-target\n");
    printf("  sudo m1ctl pmgr fixed-freq <ECPU|PCPU|...> <mhz|0>\n\n");

    printf("%sExtra Tweaks (Stackable alongside any profile):%s\n", C_BOLD, C_RESET);
    printf("  m1ctl extra <status|on|off|ui|net|purge>\n");
    printf("  sudo m1ctl extra on | off       Enable/disable Compositor Turbo + Low-Latency Net (+ purge)\n");
    printf("  m1ctl extra ui <on|off|status>  Compositor Turbo (reduceTransparency + SLS shadows/blur)\n");
    printf("  sudo m1ctl extra net <on|off|status>\n");
    printf("                                  Low-latency net (rx_agg_tcp_host=0, delayed_ack=0)\n");
    printf("  sudo m1ctl extra purge          One-shot RAM + VRAM purge (alias: sudo m1ctl mem purge)\n\n");

    printf("%sUpdates & Options:%s\n", C_BOLD, C_RESET);
    printf("  m1ctl update [--check]          Check or install latest GitHub / Homebrew release\n");
    printf("  sudo m1ctl deepsleep [--default] Save pmset, force hibernate=25, restore on full wake\n");
    printf("  m1ctl --version | -V            Print version\n");
    printf("  --no-color                      Disable ANSI colors (also respects NO_COLOR)\n\n");
}

int main(int argc, char **argv) {
    if (getenv("NO_COLOR") != NULL || !isatty(STDOUT_FILENO)) {
        g_use_color = 0;
    }

    int n_argc = 0;
    char **n_argv = calloc((size_t)argc + 1, sizeof(char *));
    if (!n_argv) return 1;
    int stop_global_flags = 0;
    for (int i = 0; i < argc; i++) {
        if (!stop_global_flags && strcmp(argv[i], "--no-color") == 0) {
            g_use_color = 0;
        } else {
            n_argv[n_argc++] = argv[i];
            if (n_argc > 2 && strcmp(n_argv[1], "boost") == 0) {
                if (strcmp(argv[i], "--") == 0 ||
                    (argv[i][0] != '-' && strcmp(n_argv[n_argc - 2], "--pid") != 0)) {
                    stop_global_flags = 1;
                }
            }
        }
    }
    argc = n_argc;
    argv = n_argv;

    if (argc < 2 || (strcmp(argv[1], "_pmp-keepalive") != 0 && strcmp(argv[1], "_deepsleep-watch") != 0)) {
        m1_spawn_bg_update_check();
    }

    int rc = 1;
    if (argc < 2) {
        if (isatty(STDIN_FILENO) && isatty(STDOUT_FILENO)) {
            rc = cmd_tui();
        } else {
            usage();
            rc = 0;
        }
    } else if (strcmp(argv[1], "tui") == 0) {
        rc = cmd_tui();
    } else if (strcmp(argv[1], "--version") == 0 || strcmp(argv[1], "-V") == 0 || strcmp(argv[1], "version") == 0) {
        printf("m1ctl v%s (%s)\n", M1CTL_VERSION, M1CTL_REPO);
        rc = 0;
    } else if (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "help") == 0) {
        usage();
        rc = 0;
    } else if (strcmp(argv[1], "update") == 0) {
        int check_only = (argc >= 3 && (strcmp(argv[2], "--check") == 0 || strcmp(argv[2], "-c") == 0));
        rc = cmd_update(check_only);
    } else if (strcmp(argv[1], "_pmp-keepalive") == 0) {
        int hold_gpu = (argc >= 3 && strcmp(argv[2], "gpu") == 0);
        int is_ultra = (argc >= 4 && strcmp(argv[3], "ultra") == 0);
        int auto_bypass = (argc >= 5 && strcmp(argv[4], "1") == 0);
        rc = cmd_pmp_keepalive_daemon(hold_gpu, is_ultra, auto_bypass);
    } else if (strcmp(argv[1], "_deepsleep-watch") == 0) {
        int oh = (argc >= 4) ? atoi(argv[3]) : 3;
        int os = (argc >= 5) ? atoi(argv[4]) : 1;
        int ot = (argc >= 6) ? atoi(argv[5]) : 1;
        int od = (argc >= 7) ? atoi(argv[6]) : 0;
        rc = cmd_deepsleep_watcher(argc >= 3 ? argv[2] : "none", oh, os, ot, od);
    } else if (strcmp(argv[1], "deepsleep") == 0) {
        int restore = !(argc >= 3 && (strcmp(argv[2], "--default") == 0 || strcmp(argv[2], "--no-restore") == 0));
        rc = cmd_deepsleep(restore);
    } else if (strcmp(argv[1], "profile") == 0) {
        rc = argc >= 3 ? cmd_profile(argv[2]) : cmd_profile_list();
    } else if (strcmp(argv[1], "boost") == 0) {
        rc = cmd_boost(argc, argv);
    } else if (strcmp(argv[1], "isolate") == 0) {
        if (argc < 3 || strcmp(argv[2], "status") == 0) rc = cmd_isolate(-1);
        else if (strcmp(argv[2], "on") == 0) rc = cmd_isolate(1);
        else if (strcmp(argv[2], "off") == 0) rc = cmd_isolate(0);
        else usage();
    } else if (strcmp(argv[1], "charge") == 0) {
        rc = cmd_charge(argc >= 3 ? argv[2] : "status");
    } else if (strcmp(argv[1], "extra") == 0) {
        rc = cmd_extra(argc, argv);
    } else if (strcmp(argv[1], "mem") == 0) {
        rc = cmd_mem(argc, argv);
    } else if (strcmp(argv[1], "gpu") == 0) {
        rc = cmd_gpu(argc, argv);
    } else if (strcmp(argv[1], "fan") == 0) {
        rc = cmd_fan(argc >= 3 ? argv[2] : "status");
    } else if (strcmp(argv[1], "status") == 0) {
        rc = cmd_status();
    } else if (strcmp(argv[1], "clpc") == 0 && argc >= 3) {
        if (strcmp(argv[2], "ver") == 0) rc = cmd_clpc_ver();
        else if (strcmp(argv[2], "legend") == 0) rc = cmd_clpc_legend();
        else if (strcmp(argv[2], "tg-list") == 0) rc = cmd_clpc_tg_list();
        else if (strcmp(argv[2], "tg-limit") == 0 && argc >= 5) rc = cmd_clpc_tg_limit(argv[3], argv[4]);
        else if (strcmp(argv[2], "call") == 0 && argc >= 4)
            rc = cmd_clpc_call(argv[3], argc >= 5 ? argv[4] : NULL, argc >= 6 ? argv[5] : NULL);
        else if (strcmp(argv[2], "policy") == 0 && argc >= 5) rc = cmd_clpc_policy(argv[3], argv[4]);
        else if (strcmp(argv[2], "power-target") == 0 && argc >= 5) rc = cmd_clpc_power_target(argv[3], argv[4]);
        else usage();
    } else if (strcmp(argv[1], "pmp") == 0 && argc >= 3) {
        if (strcmp(argv[2], "dvfs") == 0) rc = cmd_pmp_dvfs();
        else if (strcmp(argv[2], "dvfs-set") == 0 && argc >= 6) {
            uint64_t dom = 0, mn = 0, mx = 0, to = PMP_HIGH_WATCHDOG_S;
            if (parse_u64_strict(argv[3], &dom) != 0 || parse_u64_strict(argv[4], &mn) != 0 ||
                parse_u64_strict(argv[5], &mx) != 0 || (argc >= 7 && parse_u64_strict(argv[6], &to) != 0)) {
                fprintf(stderr, "%s✗%s invalid numeric argument for pmp dvfs-set\n", C_RED, C_RESET);
                rc = 1;
            } else {
                rc = cmd_pmp_dvfs_set(dom, mn, mx, to);
            }
        } else if (strcmp(argv[2], "dvfs-reset") == 0) rc = cmd_pmp_dvfs_reset();
        else if (strcmp(argv[2], "temp-target") == 0 && argc >= 4) {
            double c = 0.0;
            if (parse_double_strict(argv[3], &c) != 0) {
                fprintf(stderr, "%s✗%s invalid temperature '%s'\n", C_RED, C_RESET, argv[3]);
                rc = 1;
            } else {
                rc = cmd_pmp_temp_target(c);
            }
        } else if (strcmp(argv[2], "fast-die") == 0 && argc >= 4) {
            rc = cmd_pmp_fast_die(argv[3]);
        } else usage();
    } else if (strcmp(argv[1], "ppm") == 0 && argc >= 3 && strcmp(argv[2], "status") == 0) {
        rc = cmd_ppm_status();
    } else if (strcmp(argv[1], "smc") == 0 && argc >= 3) {
        if (strcmp(argv[2], "read") == 0 && argc >= 4) rc = cmd_smc_read(argv[3]);
        else if (strcmp(argv[2], "sensors") == 0) rc = cmd_smc_sensors();
        else usage();
    } else if (strcmp(argv[1], "power") == 0) {
        int ms = 500;
        if (argc >= 3 && parse_int_strict(argv[2], &ms) != 0) {
            fprintf(stderr, "%s✗%s invalid sample window '%s'\n", C_RED, C_RESET, argv[2]);
            rc = 1;
        } else {
            rc = cmd_power(ms);
        }
    } else if (strcmp(argv[1], "pmgr") == 0 && argc >= 5 && strcmp(argv[2], "fixed-freq") == 0) {
        uint32_t mhz = 0;
        if (parse_u32_strict(argv[4], &mhz) != 0) {
            fprintf(stderr, "%s✗%s invalid MHz '%s'\n", C_RED, C_RESET, argv[4]);
            rc = 1;
        } else {
            rc = cmd_pmgr_fixed_freq(argv[3], mhz);
        }
    } else {
        usage();
    }

    free(n_argv);
    return rc;
}
