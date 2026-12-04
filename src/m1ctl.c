#include "m1ctl.h"

#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/IOPMLib.h>
#include <ctype.h>
#include <fcntl.h>
#include <libgen.h>
#include <libproc.h>
#include <limits.h>
#include <mach-o/dyld.h>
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

/* ---- Pretty CLI Helpers (apple-gpu-dvfs style) ---- */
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
    if (c >= 80.0f) return C_RED;
    if (c >= 65.0f) return C_YELLOW;
    if (c >= 45.0f) return C_CYAN;
    return C_GREEN;
}

static void print_bar(double val, double max_val, int width, const char *col) {
    if (max_val <= 0.0) max_val = 1.0;
    double ratio = val / max_val;
    if (ratio < 0.0) ratio = 0.0;
    if (ratio > 1.0) ratio = 1.0;
    int filled = (int)(ratio * width + 0.5);
    printf("%s", col);
    for (int i = 0; i < filled; i++) fputs("█", stdout);
    printf("%s", C_DIM);
    for (int i = filled; i < width; i++) fputs("░", stdout);
    printf("%s", C_RESET);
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

/* ---- 1. AppleCLPC Commands ---- */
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

static int cmd_clpc_call(const char *method) {
    io_connect_t conn = MACH_PORT_NULL;
    if (open_uc("AppleCLPC", 0, &conn) != KERN_SUCCESS) return 1;

    char xml_in[512];
    if (strcmp(method, "getDVFMTable") == 0) {
        snprintf(xml_in, sizeof(xml_in),
                 "<dict><key>method</key><string>getDVFMTable</string>"
                 "<key>params</key><dict><key>domain</key><string>cpu</string><key>cluster</key><integer>1</integer></dict></dict>");
    } else if (strcmp(method, "getTopology") == 0) {
        snprintf(xml_in, sizeof(xml_in),
                 "<dict><key>method</key><string>getTopology</string>"
                 "<key>params</key><dict><key>domain</key><string>cpu</string></dict></dict>");
    } else if (strcmp(method, "getPerfDomainInfo") == 0) {
        snprintf(xml_in, sizeof(xml_in),
                 "<dict><key>method</key><string>getPerfDomainInfo</string>"
                 "<key>params</key><dict><key>domain</key><string>cpu</string><key>cluster</key><integer>1</integer></dict></dict>");
    } else {
        snprintf(xml_in, sizeof(xml_in),
                 "<dict><key>method</key><string>%s</string></dict>", method);
    }

    size_t out_sz = 262144;
    char *xml_out = calloc(1, out_sz);
    if (!xml_out) { IOServiceClose(conn); return 1; }

    kern_return_t kr = IOConnectCallStructMethod(conn, 0, xml_in, strlen(xml_in) + 1, xml_out, &out_sz);
    IOServiceClose(conn);
    if (kr != KERN_SUCCESS) {
        fprintf(stderr, "%s✗%s clpc sel 0 (%s) failed: 0x%08x (requires sudo + com.apple.private.clpc.analysis)\n",
                C_RED, C_RESET, method, kr);
        free(xml_out);
        return 1;
    }
    printf("%.*s\n", (int)out_sz, xml_out);
    free(xml_out);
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
        if (watts < 4.0 || watts > 255.0) return -2;
        q8_24 = (uint32_t)(watts * (double)(1U << 24));
    }

    io_service_t svc = find_service("AppleCLPC");
    if (!svc) return -3;
    CFNumberRef num = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &q8_24);
    CFMutableDictionaryRef dict = CFDictionaryCreateMutable(
        kCFAllocatorDefault, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(dict, key, num);
    kern_return_t kr = IORegistryEntrySetCFProperties(svc, dict);
    CFRelease(dict);
    CFRelease(num);
    IOObjectRelease(svc);
    if (kr != KERN_SUCCESS) return (int)kr;
    if (out_q8_24) *out_q8_24 = q8_24;
    return 0;
}

static int cmd_clpc_power_target(const char *kind, const char *val_str) {
    int reset = (strcmp(val_str, "reset") == 0);
    double w = reset ? 255.0 : atof(val_str);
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

/* ---- 2. ApplePMP Commands ---- */
static int cmd_pmp_dvfs(void) {
    io_connect_t conn = MACH_PORT_NULL;
    if (open_uc("ApplePMP", 0, &conn) != KERN_SUCCESS) return 1;

    uint64_t ping_out = 0;
    uint32_t cnt = 1;
    kern_return_t kr = IOConnectCallScalarMethod(conn, 2, NULL, 0, &ping_out, &cnt);
    if (kr != KERN_SUCCESS) {
        fprintf(stderr, "%s✗%s ApplePMP _ping failed: 0x%08x\n", C_RED, C_RESET, kr);
        IOServiceClose(conn);
        return 1;
    }

    uint64_t num_domains = 0;
    cnt = 1;
    kr = IOConnectCallScalarMethod(conn, 13, NULL, 0, &num_domains, &cnt);
    if (kr != KERN_SUCCESS) {
        fprintf(stderr, "%s✗%s ApplePMP _getNumDVFSDomains failed: 0x%08x\n", C_RED, C_RESET, kr);
        IOServiceClose(conn);
        return 1;
    }

    print_section("ApplePMP Fabric DVFS");
    printf("  %sPing delta:%s %llu ticks   %sDomains:%s %llu\n\n",
           C_DIM, C_RESET, ping_out, C_DIM, C_RESET, num_domains);
    printf("  %s%-4s %-10s %-8s %-10s %-10s %s%s\n",
           C_DIM, "ID", "Domain", "States", "Min", "Max", "Available", C_RESET);
    printf("  %s──── ────────── ──────── ────────── ────────── ──────────────────%s\n",
           C_DIM, C_RESET);

    for (uint64_t d = 0; d < num_domains && d < 4; d++) {
        char dname[11] = {0};
        size_t dsz = 10;
        kr = IOConnectCallMethod(conn, 15, &d, 1, NULL, 0, NULL, NULL, dname, &dsz);
        if (kr != KERN_SUCCESS) snprintf(dname, sizeof(dname), "dom%llu", d);

        uint64_t st[3] = {0, 0, 0};
        cnt = 3;
        kr = IOConnectCallScalarMethod(conn, 14, &d, 1, st, &cnt);
        if (kr != KERN_SUCCESS) {
            printf("  [%llu]  %-10s %s(query failed: 0x%08x)%s\n", d, dname, C_RED, kr, C_RESET);
            continue;
        }
        char snames[3][12] = {{0}};
        char avail[64] = {0};
        for (uint64_t s = 0; s < st[0] && s < 3; s++) {
            uint64_t in2[2] = { d, s };
            size_t ssz = 10;
            if (IOConnectCallMethod(conn, 16, in2, 2, NULL, 0, NULL, NULL, snames[s], &ssz) != KERN_SUCCESS) {
                snprintf(snames[s], sizeof(snames[s]), "S%llu", s);
            }
            if (s > 0) strncat(avail, " · ", sizeof(avail) - strlen(avail) - 1);
            strncat(avail, snames[s], sizeof(avail) - strlen(avail) - 1);
        }
        const char *min_lbl = (st[1] < 3 && snames[st[1]][0]) ? snames[st[1]] : "?";
        const char *max_lbl = (st[2] < 3 && snames[st[2]][0]) ? snames[st[2]] : "?";
        int locked = (st[1] == st[2] && st[1] == st[0] - 1);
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

static int pmp_dvfs_apply_all(const uint64_t *req_min, const uint64_t *req_max, size_t req_cnt, uint64_t timeout_s) {
    if (timeout_s == 0 || timeout_s > PMP_MAX_WATCHDOG_S) {
        fprintf(stderr, "%s✗%s watchdog timeout_s must be in [1..%llu] (use dvfs-reset to clear)\n",
                C_RED, C_RESET, PMP_MAX_WATCHDOG_S);
        return 1;
    }
    io_connect_t conn = MACH_PORT_NULL;
    if (open_uc("ApplePMP", 0, &conn) != KERN_SUCCESS) return 1;

    uint64_t num_domains = 0;
    uint32_t cnt = 1;
    if (IOConnectCallScalarMethod(conn, 13, NULL, 0, &num_domains, &cnt) != KERN_SUCCESS || num_domains == 0 || num_domains > 4) {
        IOServiceClose(conn);
        return 1;
    }

    uint64_t min_mask = 0, max_mask = 0;
    for (uint64_t d = 0; d < num_domains; d++) {
        uint64_t st[3] = {0};
        cnt = 3;
        if (IOConnectCallScalarMethod(conn, 14, &d, 1, st, &cnt) != KERN_SUCCESS || st[0] == 0) {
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
    kern_return_t kr = IOConnectCallScalarMethod(conn, 17, in5, 5, NULL, 0);
    IOServiceClose(conn);
    if (kr != KERN_SUCCESS) {
        fprintf(stderr, "%s✗%s ApplePMP _setDVFSStates failed: 0x%08x\n", C_RED, C_RESET, kr);
        return 1;
    }
    return 0;
}

static int cmd_pmp_dvfs_set(uint64_t dom, uint64_t min_s, uint64_t max_s, uint64_t timeout_s) {
    if (dom >= 4) { fprintf(stderr, "%s✗%s invalid domain %llu\n", C_RED, C_RESET, dom); return 1; }
    uint64_t rmin[4] = { UINT64_MAX, UINT64_MAX, UINT64_MAX, UINT64_MAX };
    uint64_t rmax[4] = { UINT64_MAX, UINT64_MAX, UINT64_MAX, UINT64_MAX };
    rmin[dom] = min_s;
    rmax[dom] = max_s;
    if (pmp_dvfs_apply_all(rmin, rmax, 4, timeout_s) != 0) return 1;
    printf("  %s✓%s ApplePMP DVFS domain %llu set to [%llu..%llu] (watchdog=%llus)\n",
           C_GREEN, C_RESET, dom, min_s, max_s, timeout_s);
    return 0;
}

static int pmp_dvfs_reset_internal(int ignore_not_active, int quiet) {
    io_connect_t conn = MACH_PORT_NULL;
    if (open_uc_quiet("ApplePMP", 0, &conn) != KERN_SUCCESS) return 1;
    uint64_t in5[5] = {0, 0, 0, 0, 0};
    kern_return_t kr = IOConnectCallScalarMethod(conn, 17, in5, 5, NULL, 0);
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

/* ---- 2b. Sleep-Aware ApplePMP Keepalive ---- */
static io_connect_t g_pm_root_port = MACH_PORT_NULL;
static CFRunLoopRef g_keepalive_rl = NULL;

static int pmp_apply_high_vmax(void) {
    uint64_t mn[4] = { 2, 2, 0, UINT64_MAX };
    uint64_t mx[4] = { 2, 2, 2, UINT64_MAX };
    return pmp_dvfs_apply_all(mn, mx, 3, PMP_HIGH_WATCHDOG_S);
}

static pid_t pmp_keepalive_get_pid(void) {
    FILE *f = fopen(PMP_KEEPALIVE_PIDFILE, "r");
    if (!f) return 0;
    long pid = 0;
    if (fscanf(f, "%ld", &pid) != 1 || pid <= 1) {
        fclose(f);
        return 0;
    }
    fclose(f);
    if (kill((pid_t)pid, 0) != 0) return 0;
    char name[PROC_PIDPATHINFO_MAXSIZE] = {0};
    if (proc_name((int)pid, name, sizeof(name)) <= 0 || strncmp(name, "m1ctl", 5) != 0) {
        return 0;
    }
    return (pid_t)pid;
}

static void pmp_keepalive_stop(void) {
    pid_t pid = pmp_keepalive_get_pid();
    if (pid > 1) {
        kill(pid, SIGTERM);
        for (int i = 0; i < 20; i++) {
            if (kill(pid, 0) != 0) break;
            usleep(25000);
        }
    }
    unlink(PMP_KEEPALIVE_PIDFILE);
}

static void pmp_keepalive_sigterm(int sig) {
    (void)sig;
    if (g_keepalive_rl) CFRunLoopStop(g_keepalive_rl);
}

static void pmp_keepalive_timer_cb(CFRunLoopTimerRef timer, void *info) {
    (void)timer; (void)info;
    (void)pmp_apply_high_vmax();
}

static void pmp_keepalive_sleep_cb(void *refcon, io_service_t svc, natural_t msg_type, void *msg_arg) {
    (void)refcon; (void)svc;
    switch (msg_type) {
        case kIOMessageCanSystemSleep:
            IOAllowPowerChange(g_pm_root_port, (long)msg_arg);
            break;
        case kIOMessageSystemWillSleep:
            (void)pmp_dvfs_reset_internal(1, 1);
            IOAllowPowerChange(g_pm_root_port, (long)msg_arg);
            break;
        case kIOMessageSystemHasPoweredOn:
            (void)pmp_apply_high_vmax();
            break;
        default:
            break;
    }
}

static int cmd_pmp_keepalive_daemon(void) {
    if (geteuid() != 0) return 1;
    setsid();
    int devnull = open("/dev/null", O_RDWR);
    if (devnull >= 0) {
        dup2(devnull, STDIN_FILENO);
        dup2(devnull, STDOUT_FILENO);
        dup2(devnull, STDERR_FILENO);
        if (devnull > 2) close(devnull);
    }

    FILE *pf = fopen(PMP_KEEPALIVE_PIDFILE, "w");
    if (pf) {
        fprintf(pf, "%d\n", (int)getpid());
        fclose(pf);
    }

    g_keepalive_rl = CFRunLoopGetCurrent();
    signal(SIGTERM, pmp_keepalive_sigterm);
    signal(SIGINT, pmp_keepalive_sigterm);
    signal(SIGHUP, SIG_IGN);

    IONotificationPortRef notify_port = NULL;
    io_object_t notifier = MACH_PORT_NULL;
    g_pm_root_port = IORegisterForSystemPower(NULL, &notify_port, pmp_keepalive_sleep_cb, &notifier);
    if (g_pm_root_port != MACH_PORT_NULL && notify_port != NULL) {
        CFRunLoopAddSource(g_keepalive_rl, IONotificationPortGetRunLoopSource(notify_port), kCFRunLoopCommonModes);
    }

    CFRunLoopTimerRef timer = CFRunLoopTimerCreate(
        kCFAllocatorDefault,
        CFAbsoluteTimeGetCurrent() + PMP_KEEPALIVE_REFRESH_S,
        PMP_KEEPALIVE_REFRESH_S,
        0, 0, pmp_keepalive_timer_cb, NULL);
    if (timer) {
        CFRunLoopAddTimer(g_keepalive_rl, timer, kCFRunLoopCommonModes);
    }

    CFRunLoopRun();

    if (timer) {
        CFRunLoopTimerInvalidate(timer);
        CFRelease(timer);
    }
    if (g_pm_root_port != MACH_PORT_NULL) {
        IODeregisterForSystemPower(&notifier);
        IOServiceClose(g_pm_root_port);
        if (notify_port) IONotificationPortDestroy(notify_port);
    }
    unlink(PMP_KEEPALIVE_PIDFILE);
    return 0;
}

static int pmp_keepalive_start(int quiet) {
    pmp_keepalive_stop();
    char exe[PROC_PIDPATHINFO_MAXSIZE] = {0};
    uint32_t sz = (uint32_t)sizeof(exe);
    if (_NSGetExecutablePath(exe, &sz) != 0) {
        if (!quiet) fprintf(stderr, "%s✗%s could not resolve m1ctl executable path for keepalive\n", C_RED, C_RESET);
        return 1;
    }
    pid_t pid = fork();
    if (pid < 0) {
        if (!quiet) perror("fork");
        return 1;
    }
    if (pid == 0) {
        char *argv_child[3] = { exe, "_pmp-keepalive", NULL };
        execv(exe, argv_child);
        _exit(127);
    }
    for (int i = 0; i < 20; i++) {
        if (pmp_keepalive_get_pid() == pid) break;
        usleep(10000);
    }
    if (!quiet) {
        printf("  %s✓%s ApplePMP Keepalive active (pid=%d, sleep-safe auto-extend)\n",
               C_GREEN, C_RESET, (int)pid);
    }
    return 0;
}

static int cmd_pmp_temp_target(double celsius) {
    if (celsius < 60.0 || celsius > 105.0) {
        fprintf(stderr, "%s✗%s temp-target clamped to [60.0, 105.0] C for safety\n", C_RED, C_RESET);
        return 1;
    }
    io_connect_t conn = MACH_PORT_NULL;
    if (open_uc("ApplePMP", 0, &conn) != KERN_SUCCESS) return 1;
    uint64_t centi = (uint64_t)(int32_t)(celsius * 100.0);
    kern_return_t kr = IOConnectCallScalarMethod(conn, 12, &centi, 1, NULL, 0);
    IOServiceClose(conn);
    if (kr != KERN_SUCCESS) {
        fprintf(stderr, "%s✗%s ApplePMP sel 12 failed: 0x%08x\n", C_RED, C_RESET, kr);
        return 1;
    }
    printf("  %s✓%s ApplePMP LifetimeServoDieTempTarget = %s%.2f °C%s (%lld centi-C)\n",
           C_GREEN, C_RESET, C_CYAN, celsius, C_RESET, (long long)(int32_t)centi);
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

static int cmd_ppm_status(void) {
    io_connect_t conn = MACH_PORT_NULL;
    if (open_uc("ApplePassthroughPPM", 0, &conn) != KERN_SUCCESS) return 1;

    uint8_t buf[7104];
    size_t sz = sizeof(buf);
    kern_return_t kr = IOConnectCallStructMethod(conn, 30, NULL, 0, buf, &sz);
    if (kr != KERN_SUCCESS) {
        fprintf(stderr, "%s✗%s ApplePPM sGetCPMSControlState (sel 30) failed: 0x%08x\n", C_RED, C_RESET, kr);
        IOServiceClose(conn);
        return 1;
    }
    const CPMSPPMControlStateMin *st = (const CPMSPPMControlStateMin *)buf;
    int shown = 0;
    print_section("ApplePassthroughPPM CPMS");
    for (int i = 0; i < 8; i++) {
        if (st[i].timestampNs == 0) continue;
        shown++;
        printf("  %sSnapshot:%s  #%d  (ts=%llu ns)\n", C_DIM, C_RESET, i, st[i].timestampNs);
        printf("  %sSysCap:%s    %s%u / %u / %u mW%s\n", C_DIM, C_RESET, C_CYAN,
               st[i].sysCap[0], st[i].sysCap[1], st[i].sysCap[2], C_RESET);
        printf("  %sSysLoad:%s   %d / %d mW\n", C_DIM, C_RESET,
               st[i].measuredSystemLoadMilli[0], st[i].measuredSystemLoadMilli[1]);
        printf("  %sOpMode:%s    %u   %sFullFrac:%s %.2f\n", C_DIM, C_RESET,
               st[i].operationMode, C_DIM, C_RESET, st[i].fullOpModePowerFraction);
        break;
    }
    if (!shown) printf("  %s(no active CPMS snapshot yet)%s\n", C_DIM, C_RESET);

    uint8_t pmax[264];
    size_t psz = sizeof(pmax);
    kr = IOConnectCallStructMethod(conn, 34, NULL, 0, pmax, &psz);
    IOServiceClose(conn);
    if (kr == KERN_SUCCESS) {
        uint64_t ts = *(const uint64_t *)pmax;
        const float *pA = (const float *)(pmax + 16);
        printf("  %sBattery Pmax:%s %.1f / %.1f / %.1f / %.1f mW %s(ts=%llu)%s\n",
               C_DIM, C_RESET, pA[0], pA[1], pA[2], pA[3], C_DIM, ts, C_RESET);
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

_Static_assert(sizeof(SMCParamStruct) == 80, "SMCParamStruct must be 80 bytes");

static int smc_read_raw(const char *key4, uint8_t *buf, uint32_t *out_size, uint32_t *out_type) {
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

    memset(&in, 0, sizeof(in));
    in.key = pack_4cc(key4);
    in.keyInfo.dataSize = dsize;
    in.data8 = 5; /* kSMCReadKeyWithSMC */
    out_sz = sizeof(out);
    kr = IOConnectCallStructMethod(conn, 2, &in, sizeof(in), &out, &out_sz);
    IOServiceClose(conn);
    if (kr != KERN_SUCCESS || out.result != 0) return 1;

    if (dsize > 32) dsize = 32;
    memcpy(buf, out.bytes, dsize);
    if (out_size) *out_size = dsize;
    if (out_type) *out_type = dtype;
    return 0;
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
            fprintf(stderr, "%s✗%s SMC write '%s' failed: kr=0x%08x res=0x%02x (requires sudo + amfi_get_out_of_my_way=1)\n",
                    C_RED, C_RESET, key4, kr, out.result);
        }
        return 1;
    }
    return 0;
}

static int cmd_smc_read(const char *key4) {
    if (strlen(key4) != 4) { fprintf(stderr, "%s✗%s SMC key must be 4 chars\n", C_RED, C_RESET); return 1; }
    uint8_t bytes[32] = {0};
    uint32_t dsize = 0, dtype_u = 0;
    if (smc_read_raw(key4, bytes, &dsize, &dtype_u) != 0) {
        fprintf(stderr, "%s✗%s SMC read '%s' failed\n", C_RED, C_RESET, key4);
        return 1;
    }
    char dtype[5];
    unpack_4cc(dtype_u, dtype);
    printf("SMC %s'%s'%s type=%s'%s'%s size=%u bytes=", C_CYAN, key4, C_RESET, C_DIM, dtype, C_RESET, dsize);
    for (uint32_t i = 0; i < dsize && i < 32; i++) printf("%02x", bytes[i]);
    if (strcmp(dtype, "flt ") == 0 && dsize == 4) {
        float f = 0; memcpy(&f, bytes, 4);
        printf(" %s(float=%.4f)%s", C_GREEN, f, C_RESET);
    } else if (strcmp(dtype, "ui8 ") == 0 && dsize == 1) {
        printf(" %s(u8=%u)%s", C_GREEN, bytes[0], C_RESET);
    } else if (strcmp(dtype, "ui32") == 0 && dsize == 4) {
        uint32_t u = 0; memcpy(&u, bytes, 4);
        printf(" %s(u32=%u)%s", C_GREEN, u, C_RESET);
    }
    printf("\n");
    return 0;
}

static int cmd_charge(const char *mode) {
    uint8_t buf[32] = {0};
    uint32_t sz = 0;
    int use_chte = (smc_read_raw("CHTE", buf, &sz, NULL) == 0 && sz == 4);
    int use_ch0b = (!use_chte && smc_read_raw("CH0B", buf, &sz, NULL) == 0 && sz == 1);

    if (!use_chte && !use_ch0b) {
        fprintf(stderr, "%s✗%s neither SMC 'CHTE' (macOS 15+) nor 'CH0B' (macOS 13/14) found (requires amfi_get_out_of_my_way=1)\n",
                C_RED, C_RESET);
        return 1;
    }

    if (strcmp(mode, "status") == 0) {
        if (use_chte) {
            uint32_t v = 0; memcpy(&v, buf, 4);
            printf("  %s•%s AppleSMC Charging Control (CHTE): %s%s%s (u32=%u)\n",
                   C_CYAN, C_RESET, v != 0 ? C_YELLOW : C_GREEN,
                   v != 0 ? "BYPASS / charging inhibited (running on AC)" : "NORMAL / charging enabled",
                   C_RESET, v);
        } else {
            printf("  %s•%s AppleSMC Charging Control (CH0B): %s%s%s (u8=0x%02x)\n",
                   C_CYAN, C_RESET, buf[0] != 0 ? C_YELLOW : C_GREEN,
                   buf[0] != 0 ? "BYPASS / charging inhibited (running on AC)" : "NORMAL / charging enabled",
                   C_RESET, buf[0]);
        }
        return 0;
    }

    if (geteuid() != 0) {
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

    if (use_chte) {
        uint32_t val = want_bypass ? 1U : 0U;
        uint8_t w[4]; memcpy(w, &val, 4);
        if (smc_write_raw("CHTE", w, 4, 0) != 0) return 1;
        uint8_t rb[32] = {0}; uint32_t rsz = 0;
        if (smc_read_raw("CHTE", rb, &rsz, NULL) == 0 && rsz == 4) {
            uint32_t rv = 0; memcpy(&rv, rb, 4);
            printf("  %s✓%s AppleSMC CHTE = %u → %s%s%s\n",
                   C_GREEN, C_RESET, rv, rv ? C_YELLOW : C_GREEN,
                   rv != 0 ? "BYPASS charging ON (direct AC power)" : "NORMAL charging ON", C_RESET);
        }
        return 0;
    } else {
        uint8_t v = want_bypass ? 0x02 : 0x00;
        if (smc_write_raw("CH0B", &v, 1, 0) != 0) return 1;
        (void)smc_write_raw("CH0C", &v, 1, 1);
        printf("  %s✓%s AppleSMC CH0B/CH0C = 0x%02x → %s%s%s\n",
               C_GREEN, C_RESET, v, want_bypass ? C_YELLOW : C_GREEN,
               want_bypass ? "BYPASS charging ON (direct AC power)" : "NORMAL charging ON", C_RESET);
        return 0;
    }
}

static int cmd_smc_sensors(void) {
    io_connect_t conn = MACH_PORT_NULL;
    if (open_uc("AppleSMCSensorDispatcher", 0, &conn) != KERN_SUCCESS) return 1;

    uint64_t count = 0;
    uint32_t cnt = 1;
    if (IOConnectCallScalarMethod(conn, 0, NULL, 0, &count, &cnt) != KERN_SUCCESS) {
        IOServiceClose(conn);
        return 1;
    }
    uint32_t keys[15] = {0};
    int32_t temps[15] = {0};
    size_t ksz = sizeof(keys), tsz = sizeof(temps);
    IOConnectCallStructMethod(conn, 1, NULL, 0, keys, &ksz);
    IOConnectCallStructMethod(conn, 2, NULL, 0, temps, &tsz);
    IOServiceClose(conn);

    print_section("AppleSMC Thermal Sensors");
    for (uint64_t i = 0; i < count && i < 15; i++) {
        char k[5];
        unpack_4cc(keys[i], k);
        if (strcmp(k, "mTPL") == 0) {
            printf("  %s[%2llu]%s  %s%-6s%s  %s%d%s  %s(thermal pressure level)%s\n",
                   C_DIM, i, C_RESET, C_BOLD, k, C_RESET,
                   temps[i] > 0 ? C_RED : C_GREEN, temps[i], C_RESET, C_DIM, C_RESET);
        } else {
            float deg_c = 0.0f;
            memcpy(&deg_c, &temps[i], sizeof(deg_c));
            printf("  %s[%2llu]%s  %s%-6s%s  %s%6.2f °C%s  ",
                   C_DIM, i, C_RESET, C_CYAN, k, C_RESET, temp_color(deg_c), deg_c, C_RESET);
            print_bar(deg_c, 105.0, 20, temp_color(deg_c));
            printf("\n");
        }
    }
    return 0;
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
    if (!sub || !subbed) return 1;

    CFDictionaryRef s1 = IOReportCreateSamples(sub, subbed, NULL);
    usleep((useconds_t)ms * 1000);
    CFDictionaryRef s2 = IOReportCreateSamples(sub, subbed, NULL);
    CFDictionaryRef delta = (s1 && s2) ? IOReportCreateSamplesDelta(s1, s2, NULL) : NULL;
    if (s1) CFRelease(s1);
    if (s2) CFRelease(s2);
    if (!delta) { CFRelease(subbed); CFRelease(sub); return 1; }

    double sec = (double)ms / 1000.0;
    __block int rcnt = 0;
    __block double b_pcpu = 0, b_ecpu = 0, b_cpu = 0, b_gpu = 0, b_pkg = 0;

    IOReportIterate(delta, ^int(IOReportSampleRef sample) {
        if (IOReportChannelGetFormat(sample) != 1) return 0;
        CFStringRef cname = IOReportChannelGetChannelName(sample);
        CFStringRef ulabel = IOReportChannelGetUnitLabel(sample);
        char nbuf[64] = "?", ubuf[32] = "";
        if (cname) CFStringGetCString(cname, nbuf, sizeof(nbuf), kCFStringEncodingUTF8);
        if (ulabel) CFStringGetCString(ulabel, ubuf, sizeof(ubuf), kCFStringEncodingUTF8);
        int64_t val = IOReportSimpleGetIntegerValue(sample, NULL);
        if (val > 0 && (strstr(nbuf, "CPU") || strstr(nbuf, "GPU") || strstr(nbuf, "ANE") ||
                        strstr(nbuf, "DRAM") || strstr(nbuf, "Package"))) {
            double mw = 0.0;
            if (strcmp(ubuf, "nJ") == 0) mw = (double)val / 1e6 / sec;
            else if (strcmp(ubuf, "uJ") == 0) mw = (double)val / 1e3 / sec;
            else if (strcmp(ubuf, "mJ") == 0) mw = (double)val / sec;
            if (mw > 0.0) {
                if (rails && rcnt < max_rails) {
                    strncpy(rails[rcnt].name, nbuf, sizeof(rails[rcnt].name) - 1);
                    rails[rcnt].name[sizeof(rails[rcnt].name) - 1] = '\0';
                    rails[rcnt].mw = mw;
                    rcnt++;
                }
                if (strcmp(nbuf, "PCPU") == 0) b_pcpu = mw / 1000.0;
                else if (strcmp(nbuf, "ECPU") == 0) b_ecpu = mw / 1000.0;
                else if (strcmp(nbuf, "CPU Energy") == 0) b_cpu = mw / 1000.0;
                else if (strcmp(nbuf, "GPU Energy") == 0) b_gpu = mw / 1000.0;
                else if (strstr(nbuf, "Package") != NULL) b_pkg = mw / 1000.0;
            }
        }
        return 0;
    });

    if (b_cpu <= 0.0) b_cpu = b_pcpu + b_ecpu;
    if (b_pkg <= 0.0) b_pkg = b_cpu + b_gpu;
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
    M1PowerRail rails[24];
    int rcnt = 0;
    double pcpu_w = 0, ecpu_w = 0, cpu_w = 0, gpu_w = 0, pkg_w = 0;
    if (sample_ioreport_power(ms, rails, 24, &rcnt, &pcpu_w, &ecpu_w, &cpu_w, &gpu_w, &pkg_w) != 0) {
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

/* ---- 6. ApplePMGR FixedFreq ---- */
static int pmgr_fixed_freq_raw(const char *domain, uint32_t mhz) {
    char prop[64];
    snprintf(prop, sizeof(prop), "ApplePMGR%sFixedFreq", domain);
    io_service_t svc = find_service("AppleT8103PMGR");
    if (!svc) svc = find_service("ApplePMGR");
    if (!svc) return -1;

    CFStringRef k = CFStringCreateWithCString(kCFAllocatorDefault, prop, kCFStringEncodingUTF8);
    CFNumberRef v = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &mhz);
    CFMutableDictionaryRef dict = CFDictionaryCreateMutable(
        kCFAllocatorDefault, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(dict, k, v);
    kern_return_t kr = IORegistryEntrySetCFProperties(svc, dict);
    CFRelease(dict); CFRelease(v); CFRelease(k); IOObjectRelease(svc);
    return (kr == KERN_SUCCESS) ? 0 : (int)kr;
}

static int cmd_pmgr_fixed_freq(const char *domain, uint32_t mhz) {
    int rc = pmgr_fixed_freq_raw(domain, mhz);
    if (rc != 0) {
        fprintf(stderr, "%s✗%s ApplePMGR%sFixedFreq failed: 0x%08x\n", C_RED, C_RESET, domain, (unsigned)rc);
        return 1;
    }
    printf("  %s✓%s ApplePMGR%sFixedFreq = %s%u MHz%s (%s)\n",
           C_GREEN, C_RESET, domain, C_CYAN, mhz, C_RESET, mhz == 0 ? "unlocked" : "fixed");
    return 0;
}

/* ---- 7. Background Daemon E-Core Isolation & Profiles ---- */
#define M1CTL_PROC_FLAG_DARWINBG 0x10000U

static char g_extra_daemons[128][96];
static size_t g_extra_daemons_cnt = 0;
static int g_extra_daemons_loaded = 0;

static void load_extra_daemons_once(void) {
    if (g_extra_daemons_loaded) return;
    g_extra_daemons_loaded = 1;
    FILE *f = fopen("/etc/m1ctl-isolate.conf", "r");
    if (!f) return;
    char line[128];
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
            /* Suffix match e.g. *Subscriber */
            const char *suf = g_extra_daemons[i] + 1;
            size_t sl = strlen(suf), cl = strlen(comm);
            if (sl > 0 && cl >= sl && strcmp(comm + cl - sl, suf) == 0) return 1;
        } else if (strcmp(comm, g_extra_daemons[i]) == 0) {
            return 1;
        }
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
    int cap = n_est + 64;
    pid_t *pids = malloc((size_t)cap * sizeof(pid_t));
    if (!pids) return 1;
    int count = proc_listallpids(pids, cap * (int)sizeof(pid_t));
    if (count < 0) count = 0;
    if (count > cap) count = cap;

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
        int is_bg = (bi.pbi_flags & M1CTL_PROC_FLAG_DARWINBG) != 0;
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
            } else if (is_bg) {
                bg_now++;
            }
        } else {
            if (is_bg && setpriority(PRIO_DARWIN_PROCESS, pids[i], 0) == 0) {
                changed++;
            } else if (is_bg) {
                bg_now++;
            }
        }
    }
    free(pids);
    if (out_bg) *out_bg = bg_now;
    if (out_total) *out_total = matched;
    if (out_changed) *out_changed = changed;
    if (!quiet) {
        if (mode < 0) {
            printf("\n  %s•%s Isolate status: %s%d/%d%s noisy background daemons pinned to E-cores\n",
                   C_CYAN, C_RESET, C_BOLD, bg_now, matched, C_RESET);
        } else if (mode == 1) {
            printf("  %s✓%s XNU QoS isolate: %d/%d background daemons pinned to E-cores (PRIO_DARWIN_BG)\n",
                   C_GREEN, C_RESET, changed, matched);
        } else {
            printf("  %s✓%s XNU QoS isolate: %d/%d background daemons restored to normal\n",
                   C_GREEN, C_RESET, changed, matched);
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
    if (sysctlbyname(name, &old, &sz, &val, sizeof(val)) != 0) {
        if (!quiet) perror(name);
        return 1;
    }
    if (!quiet) {
        printf("  %s✓%s %-30s %s%d → %d%s\n", C_GREEN, C_RESET, name, C_CYAN, old, val, C_RESET);
    }
    return 0;
}

static int cmd_profile_list(void) {
    print_section("Built-in Performance Profiles");
    printf("  %sdefault%s   Apple stock dynamic DVFS (PCPU/ECPU auto, PMP reset, coalesce=1, IOGPU stock)\n", C_BOLD, C_RESET);
    printf("  %sbattery%s   Max battery saver, sleep-safe (sustainable=on, LPM=6W, Therm=8W, daemons→E-core)\n", C_GREEN, C_RESET);
    printf("  %smedium%s    Cool idle + snappy burst, sleep-safe (auto DVFS, coalesce=0, daemons→E-core)\n", C_CYAN, C_RESET);
    printf("  %shigh%s      Max perf, sleep-safe (PCPU=3204, ECPU=2064, GameMode, SOC/DCS=VMAX, VRAM=6144MB)\n", C_MAGENTA, C_RESET);
    printf("\n  %sUsage:%s sudo m1ctl profile <default|battery|medium|high>\n", C_DIM, C_RESET);
    return 0;
}

static int apply_profile_impl(const char *name, int quiet) {
    if (geteuid() != 0) {
        if (!quiet) fprintf(stderr, "%s✗%s 'm1ctl profile %s' requires sudo (run: sudo m1ctl profile %s)\n",
                            C_RED, C_RESET, name, name);
        return 1;
    }

    int rc = 0;
    if (strcmp(name, "default") == 0) {
        if (!quiet) printf("\n%s•%s Applying profile: %sdefault%s\n", C_CYAN, C_RESET, C_BOLD, C_RESET);
        pmp_keepalive_stop();
        rc |= quiet ? (pmgr_fixed_freq_raw("PCPU", 0) != 0) : cmd_pmgr_fixed_freq("PCPU", 0);
        rc |= quiet ? (pmgr_fixed_freq_raw("ECPU", 0) != 0) : cmd_pmgr_fixed_freq("ECPU", 0);
        (void)clpc_policy_raw("game", "off", NULL);
        (void)clpc_policy_raw("sustainable", "off", NULL);
        rc |= quiet ? (clpc_power_target_raw("therm", 255.0, 1, NULL) != 0) : cmd_clpc_power_target("therm", "reset");
        rc |= quiet ? (clpc_power_target_raw("lpm", 255.0, 1, NULL) != 0) : cmd_clpc_power_target("lpm", "reset");
        rc |= pmp_dvfs_reset_internal(1, quiet);
        rc |= isolate_run(0, quiet, NULL, NULL, NULL);
        rc |= sysctl_i32_set_q("kern.timer.coalescing_enabled", 1, quiet);
        rc |= sysctl_i32_set_q("debug.lowpri_throttle_enabled", 0, quiet);
        rc |= sysctl_i32_set_q("debug.noidle", 0, quiet);
        rc |= sysctl_i32_set_q("iogpu.disable_wired_collector", 0, quiet);
        rc |= sysctl_i32_set_q("iogpu.wired_limit_mb", 0, quiet);
    } else if (strcmp(name, "battery") == 0) {
        if (!quiet) printf("\n%s•%s Applying profile: %sbattery%s\n", C_CYAN, C_RESET, C_GREEN, C_RESET);
        pmp_keepalive_stop();
        rc |= quiet ? (pmgr_fixed_freq_raw("PCPU", 0) != 0) : cmd_pmgr_fixed_freq("PCPU", 0);
        rc |= quiet ? (pmgr_fixed_freq_raw("ECPU", 0) != 0) : cmd_pmgr_fixed_freq("ECPU", 0);
        (void)clpc_policy_raw("game", "off", NULL);
        (void)clpc_policy_raw("sustainable", "on", NULL);
        rc |= quiet ? (clpc_power_target_raw("lpm", 6.0, 0, NULL) != 0) : cmd_clpc_power_target("lpm", "6.0");
        rc |= quiet ? (clpc_power_target_raw("therm", 8.0, 0, NULL) != 0) : cmd_clpc_power_target("therm", "8.0");
        rc |= pmp_dvfs_reset_internal(1, quiet);
        rc |= isolate_run(1, quiet, NULL, NULL, NULL);
        rc |= sysctl_i32_set_q("kern.timer.coalescing_enabled", 1, quiet);
        rc |= sysctl_i32_set_q("debug.lowpri_throttle_enabled", 1, quiet);
        rc |= sysctl_i32_set_q("debug.noidle", 0, quiet);
        rc |= sysctl_i32_set_q("iogpu.disable_wired_collector", 0, quiet);
        rc |= sysctl_i32_set_q("iogpu.wired_limit_mb", 0, quiet);
    } else if (strcmp(name, "medium") == 0) {
        if (!quiet) printf("\n%s•%s Applying profile: %smedium%s\n", C_CYAN, C_RESET, C_CYAN, C_RESET);
        pmp_keepalive_stop();
        rc |= quiet ? (pmgr_fixed_freq_raw("PCPU", 0) != 0) : cmd_pmgr_fixed_freq("PCPU", 0);
        rc |= quiet ? (pmgr_fixed_freq_raw("ECPU", 0) != 0) : cmd_pmgr_fixed_freq("ECPU", 0);
        (void)clpc_policy_raw("game", "off", NULL);
        (void)clpc_policy_raw("sustainable", "off", NULL);
        rc |= quiet ? (clpc_power_target_raw("therm", 255.0, 1, NULL) != 0) : cmd_clpc_power_target("therm", "reset");
        rc |= quiet ? (clpc_power_target_raw("lpm", 255.0, 1, NULL) != 0) : cmd_clpc_power_target("lpm", "reset");
        rc |= pmp_dvfs_reset_internal(1, quiet);
        rc |= isolate_run(1, quiet, NULL, NULL, NULL);
        rc |= sysctl_i32_set_q("kern.timer.coalescing_enabled", 0, quiet);
        rc |= sysctl_i32_set_q("debug.lowpri_throttle_enabled", 0, quiet);
        rc |= sysctl_i32_set_q("debug.noidle", 0, quiet);
        rc |= sysctl_i32_set_q("iogpu.disable_wired_collector", 0, quiet);
        rc |= sysctl_i32_set_q("iogpu.wired_limit_mb", 0, quiet);
    } else if (strcmp(name, "high") == 0) {
        if (!quiet) printf("\n%s•%s Applying profile: %shigh%s\n", C_CYAN, C_RESET, C_MAGENTA, C_RESET);
        rc |= quiet ? (pmgr_fixed_freq_raw("PCPU", 3204) != 0) : cmd_pmgr_fixed_freq("PCPU", 3204);
        rc |= quiet ? (pmgr_fixed_freq_raw("ECPU", 2064) != 0) : cmd_pmgr_fixed_freq("ECPU", 2064);
        (void)clpc_policy_raw("sustainable", "off", NULL);
        if (clpc_policy_raw("game", "on", NULL) != 0 && !quiet) {
            printf("  %s!%s CLPC GameMode skipped (needs amfi_get_out_of_my_way=1)\n", C_YELLOW, C_RESET);
        }
        rc |= quiet ? (clpc_power_target_raw("therm", 255.0, 1, NULL) != 0) : cmd_clpc_power_target("therm", "reset");
        rc |= quiet ? (clpc_power_target_raw("lpm", 255.0, 1, NULL) != 0) : cmd_clpc_power_target("lpm", "reset");
        if (pmp_apply_high_vmax() == 0) {
            if (!quiet) printf("  %s✓%s ApplePMP DVFS: SOC=[2..2] DCS=[2..2] DISP=[0..2] (watchdog=%llus)\n",
                               C_GREEN, C_RESET, PMP_HIGH_WATCHDOG_S);
            rc |= pmp_keepalive_start(quiet);
        } else {
            rc = 1;
        }
        rc |= isolate_run(1, quiet, NULL, NULL, NULL);
        rc |= sysctl_i32_set_q("kern.timer.coalescing_enabled", 0, quiet);
        rc |= sysctl_i32_set_q("debug.lowpri_throttle_enabled", 0, quiet);
        rc |= sysctl_i32_set_q("debug.noidle", 1, quiet);
        rc |= sysctl_i32_set_q("iogpu.disable_wired_collector", 1, quiet);
        rc |= sysctl_i32_set_q("iogpu.wired_limit_mb", 6144, quiet);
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

/* ---- 8. Update Checker & Self-Updater ---- */
static void get_cache_path(char *buf, size_t sz) {
    const char *home = getenv("HOME");
    if (!home || !home[0]) home = "/tmp";
    snprintf(buf, sz, "%s/.cache/m1ctl/latest_version", home);
}

static void ensure_cache_dir(void) {
    const char *home = getenv("HOME");
    if (!home || !home[0]) return;
    char dir[PATH_MAX];
    snprintf(dir, sizeof(dir), "%s/.cache", home);
    mkdir(dir, 0755);
    snprintf(dir, sizeof(dir), "%s/.cache/m1ctl", home);
    mkdir(dir, 0755);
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

static int fetch_latest_tag(char *out_tag, size_t out_sz) {
    const char *cmd =
        "/usr/bin/curl -fsSL --max-time 4 -H 'Accept: application/vnd.github+json' "
        "https://api.github.com/repos/" M1CTL_REPO "/releases/latest 2>/dev/null "
        "| /usr/bin/sed -n 's/.*\"tag_name\"[[:space:]]*:[[:space:]]*\"\\([^\"]*\\)\".*/\\1/p' "
        "| /usr/bin/head -n 1";
    FILE *fp = popen(cmd, "r");
    if (!fp) return 1;
    char line[64] = {0};
    int ok = 0;
    if (fgets(line, sizeof(line), fp) != NULL) {
        size_t n = strlen(line);
        while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r' || line[n - 1] == ' ')) {
            line[--n] = '\0';
        }
        if (n > 0 && n < out_sz) {
            strncpy(out_tag, line, out_sz - 1);
            out_tag[out_sz - 1] = '\0';
            ok = 1;
        }
    }
    pclose(fp);
    return ok ? 0 : 1;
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
        if (ver[0] && out_ver) {
            strncpy(out_ver, ver, out_sz - 1);
            out_ver[out_sz - 1] = '\0';
        }
        if (out_avail) *out_avail = m1_semver_gt(ver, M1CTL_VERSION);
    }
    fclose(f);
}

void m1_spawn_bg_update_check(void) {
    char path[PATH_MAX];
    get_cache_path(path, sizeof(path));
    struct stat st;
    if (stat(path, &st) == 0) {
        time_t now = time(NULL);
        if (now - st.st_mtime < 6 * 3600) return; /* Fresh within 6h */
    }
    pid_t pid = fork();
    if (pid == 0) {
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) {
            dup2(dn, STDIN_FILENO);
            dup2(dn, STDOUT_FILENO);
            dup2(dn, STDERR_FILENO);
            if (dn > 2) close(dn);
        }
        char tag[64] = {0};
        if (fetch_latest_tag(tag, sizeof(tag)) == 0) {
            ensure_cache_dir();
            FILE *f = fopen(path, "w");
            if (f) {
                fprintf(f, "%s\n", tag);
                fclose(f);
            }
        }
        _exit(0);
    }
}

static int is_homebrew_cask_install(void) {
    const char *lp = getenv("M1CTL_LAUNCHER_PATH");
    if (lp && (strstr(lp, "/Caskroom/m1ctl/") || strstr(lp, "/homebrew/"))) return 1;
    if (access("/opt/homebrew/Caskroom/m1ctl", F_OK) == 0) return 1;
    if (access("/usr/local/Caskroom/m1ctl", F_OK) == 0) return 1;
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
    FILE *cf = fopen(cache_path, "w");
    if (cf) { fprintf(cf, "%s\n", latest); fclose(cf); }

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
        printf("%s•%s Homebrew Cask installation detected — running %sbrew upgrade --cask m1ctl%s...\n",
               C_CYAN, C_RESET, C_BOLD, C_RESET);
        int rc = system("brew update && brew upgrade --cask m1ctl");
        return (rc == 0) ? 0 : 1;
    }

    /* Direct binary self-update from GitHub Release tarball */
    const char *lp = getenv("M1CTL_LAUNCHER_PATH");
    char exe_buf[PATH_MAX] = {0};
    if (lp && lp[0]) {
        strncpy(exe_buf, lp, sizeof(exe_buf) - 1);
    } else {
        uint32_t sz = (uint32_t)sizeof(exe_buf);
        if (_NSGetExecutablePath(exe_buf, &sz) != 0) return 1;
    }
    char dir_buf[PATH_MAX];
    strncpy(dir_buf, exe_buf, sizeof(dir_buf) - 1);
    dir_buf[sizeof(dir_buf) - 1] = '\0';
    char *install_dir = dirname(dir_buf);

    char cmd[2048];
    snprintf(cmd, sizeof(cmd),
             "set -e; TMP=$(mktemp -d); trap 'rm -rf \"$TMP\"' EXIT; "
             "/usr/bin/curl -fsSL \"https://github.com/%s/releases/download/%s/m1ctl-darwin-arm64.tar.gz\" -o \"$TMP/m1ctl.tar.gz\"; "
             "/usr/bin/tar -xzf \"$TMP/m1ctl.tar.gz\" -C \"$TMP\"; "
             "cp -f \"$TMP/m1ctl\" \"$TMP/m1ctl-ent\" \"$TMP/m1ctl-root\" \"%s/\"; "
             "chmod +x \"%s/m1ctl\" \"%s/m1ctl-ent\" \"%s/m1ctl-root\"; "
             "codesign --force --sign - \"%s/m1ctl\" \"%s/m1ctl-root\" >/dev/null 2>&1 || true; "
             "if [ -f \"$TMP/entitlements.plist\" ]; then codesign --force --sign - --entitlements \"$TMP/entitlements.plist\" \"%s/m1ctl-ent\" >/dev/null 2>&1 || true; fi",
             M1CTL_REPO, latest, install_dir,
             install_dir, install_dir, install_dir,
             install_dir, install_dir, install_dir);

    printf("%s•%s Downloading %s and updating %s...\n", C_CYAN, C_RESET, latest, install_dir);
    int rc = system(cmd);
    if (rc != 0) {
        fprintf(stderr, "%s✗%s Self-update failed (try with sudo or reinstall via Homebrew Cask)\n", C_RED, C_RESET);
        return 1;
    }
    printf("%s✓%s Updated m1ctl to %s%s%s\n", C_GREEN, C_RESET, C_BOLD, latest, C_RESET);
    return 0;
}

/* ---- 9. Structured Snapshot Collector (used by both status & TUI) ---- */
void m1_collect_snapshot(M1TelemetrySnapshot *s, int power_sample_ms) {
    memset(s, 0, sizeof(*s));
    s->is_root = (geteuid() == 0);
    s->clpc_game_mode = -1;
    s->clpc_sustainable_mode = -1;

    /* Chip brand & macOS version */
    size_t sz = sizeof(s->chip_brand) - 1;
    if (sysctlbyname("machdep.cpu.brand_string", s->chip_brand, &sz, NULL, 0) != 0) {
        snprintf(s->chip_brand, sizeof(s->chip_brand), "Apple Silicon");
    }
    sz = sizeof(s->macos_ver) - 1;
    if (sysctlbyname("kern.osproductversion", s->macos_ver, &sz, NULL, 0) != 0) {
        snprintf(s->macos_ver, sizeof(s->macos_ver), "macOS");
    }

    char bootargs[1024] = {0};
    sz = sizeof(bootargs) - 1;
    if (sysctlbyname("kern.bootargs", bootargs, &sz, NULL, 0) == 0 &&
        strstr(bootargs, "amfi_get_out_of_my_way=1") != NULL) {
        s->amfi_off = 1;
    }

    /* Sysctls */
    s->timer_coalesce = -1;
    s->lowpri_throttle = -1;
    s->noidle = -1;
    s->gpu_disable_collector = -1;
    s->gpu_wired_limit_mb = -1;
    sysctl_i32_get("kern.timer.coalescing_enabled", &s->timer_coalesce);
    sysctl_i32_get("debug.lowpri_throttle_enabled", &s->lowpri_throttle);
    sysctl_i32_get("debug.noidle", &s->noidle);
    sysctl_i32_get("iogpu.disable_wired_collector", &s->gpu_disable_collector);
    sysctl_i32_get("iogpu.wired_limit_mb", &s->gpu_wired_limit_mb);
    s->keepalive_pid = pmp_keepalive_get_pid();

    /* AppleCLPC targets & policies */
    io_service_t clpc = find_service("AppleCLPC");
    if (clpc) {
        const char *keys[3] = { "`pkg-avg-therm-power-target", "`pkg-hip-power-target", "`pkg-low-power-target" };
        double *dest[3] = { &s->clpc_therm_w, &s->clpc_hip_w, &s->clpc_lpm_w };
        for (int i = 0; i < 3; i++) {
            CFStringRef k = CFStringCreateWithCString(kCFAllocatorDefault, keys[i], kCFStringEncodingUTF8);
            CFTypeRef v = IORegistryEntryCreateCFProperty(clpc, k, kCFAllocatorDefault, 0);
            CFRelease(k);
            uint32_t raw = 0;
            if (v && CFGetTypeID(v) == CFNumberGetTypeID()) {
                CFNumberGetValue((CFNumberRef)v, kCFNumberSInt32Type, &raw);
                *dest[i] = (double)raw / (double)(1U << 24);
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
    if (open_uc_quiet("ApplePMP", 0, &conn) == KERN_SUCCESS) {
        uint32_t cnt = 1;
        if (IOConnectCallScalarMethod(conn, 2, NULL, 0, &s->pmp_ping_ticks, &cnt) == KERN_SUCCESS) {
            cnt = 1;
            if (IOConnectCallScalarMethod(conn, 13, NULL, 0, &s->pmp_num_domains, &cnt) == KERN_SUCCESS) {
                s->pmp_ok = 1;
                if (s->pmp_num_domains > 4) s->pmp_num_domains = 4;
                for (uint64_t d = 0; d < s->pmp_num_domains; d++) {
                    M1PmpDomain *dom = &s->pmp_domains[d];
                    size_t dsz = 10;
                    if (IOConnectCallMethod(conn, 15, &d, 1, NULL, 0, NULL, NULL, dom->name, &dsz) != KERN_SUCCESS) {
                        snprintf(dom->name, sizeof(dom->name), "dom%llu", d);
                    }
                    uint64_t st[3] = {0};
                    cnt = 3;
                    if (IOConnectCallScalarMethod(conn, 14, &d, 1, st, &cnt) == KERN_SUCCESS) {
                        dom->num_states = st[0];
                        dom->def_min = st[1];
                        dom->def_max = st[2];
                        for (uint64_t st_i = 0; st_i < st[0] && st_i < 3; st_i++) {
                            uint64_t in2[2] = { d, st_i };
                            size_t ssz = 10;
                            if (IOConnectCallMethod(conn, 16, in2, 2, NULL, 0, NULL, NULL, dom->state_names[st_i], &ssz) != KERN_SUCCESS) {
                                snprintf(dom->state_names[st_i], sizeof(dom->state_names[st_i]), "S%llu", st_i);
                            }
                        }
                    }
                }
            }
        }
        IOServiceClose(conn);
    }

    /* AppleSMC sensors */
    conn = MACH_PORT_NULL;
    if (open_uc_quiet("AppleSMCSensorDispatcher", 0, &conn) == KERN_SUCCESS) {
        uint64_t count = 0;
        uint32_t cnt = 1;
        if (IOConnectCallScalarMethod(conn, 0, NULL, 0, &count, &cnt) == KERN_SUCCESS) {
            uint32_t keys[15] = {0};
            int32_t temps[15] = {0};
            size_t ksz = sizeof(keys), tsz = sizeof(temps);
            IOConnectCallStructMethod(conn, 1, NULL, 0, keys, &ksz);
            IOConnectCallStructMethod(conn, 2, NULL, 0, temps, &tsz);
            s->smc_ok = 1;
            if (count > 15) count = 15;
            s->smc_sensor_count = (int)count;
            for (uint64_t i = 0; i < count; i++) {
                unpack_4cc(keys[i], s->smc_sensors[i].key);
                if (strcmp(s->smc_sensors[i].key, "mTPL") == 0) {
                    s->smc_sensors[i].is_mpl = 1;
                    s->smc_sensors[i].int_val = temps[i];
                    s->thermal_pressure = temps[i];
                } else {
                    float deg_c = 0.0f;
                    memcpy(&deg_c, &temps[i], sizeof(deg_c));
                    s->smc_sensors[i].temp_c = deg_c;
                    if (deg_c > s->max_die_temp_c && deg_c < 130.0f) {
                        s->max_die_temp_c = deg_c;
                    }
                }
            }
        }
        IOServiceClose(conn);
    }

    /* AC Charge Bypass */
    uint8_t cbuf[32] = {0};
    uint32_t csz = 0;
    if (smc_read_raw("CHTE", cbuf, &csz, NULL) == 0 && csz == 4) {
        uint32_t v = 0; memcpy(&v, cbuf, 4);
        s->charge_ok = 1;
        s->charge_bypass = (v != 0);
        snprintf(s->charge_key, sizeof(s->charge_key), "CHTE");
    } else if (smc_read_raw("CH0B", cbuf, &csz, NULL) == 0 && csz == 1) {
        s->charge_ok = 1;
        s->charge_bypass = (cbuf[0] != 0);
        snprintf(s->charge_key, sizeof(s->charge_key), "CH0B");
    }

    /* Daemon isolation count */
    isolate_run(-1, 1, &s->isolate_bg, &s->isolate_total, NULL);

    /* ApplePPM snapshot */
    conn = MACH_PORT_NULL;
    if (open_uc_quiet("ApplePassthroughPPM", 0, &conn) == KERN_SUCCESS) {
        uint8_t buf[7104];
        size_t bsz = sizeof(buf);
        if (IOConnectCallStructMethod(conn, 30, NULL, 0, buf, &bsz) == KERN_SUCCESS) {
            const CPMSPPMControlStateMin *st = (const CPMSPPMControlStateMin *)buf;
            for (int i = 0; i < 8; i++) {
                if (st[i].timestampNs != 0) {
                    s->ppm_ok = 1;
                    memcpy(s->ppm_sys_cap, st[i].sysCap, sizeof(s->ppm_sys_cap));
                    memcpy(s->ppm_load_mw, st[i].measuredSystemLoadMilli, sizeof(s->ppm_load_mw));
                    s->ppm_op_mode = st[i].operationMode;
                    s->ppm_full_frac = st[i].fullOpModePowerFraction;
                    break;
                }
            }
        }
        IOServiceClose(conn);
    }

    /* AppleSMC System Total Power (PSTR) & DC-In Power (PDTR) */
    uint8_t pbuf[32] = {0};
    uint32_t psz = 0;
    if (smc_read_raw("PSTR", pbuf, &psz, NULL) == 0 && psz == 4) {
        float fw = 0.0f; memcpy(&fw, pbuf, 4);
        if (fw >= 0.0f && fw < 250.0f) {
            s->sys_w = (double)fw;
            s->smc_power_ok = 1;
        }
    }
    if (smc_read_raw("PDTR", pbuf, &psz, NULL) == 0 && psz == 4) {
        float fw = 0.0f; memcpy(&fw, pbuf, 4);
        if (fw >= 0.0f && fw < 250.0f) {
            s->dcin_w = (double)fw;
        }
    }

    /* Optional IOReport power sampling */
    if (power_sample_ms > 0) {
        if (sample_ioreport_power(power_sample_ms, s->rails, 24, &s->rail_count,
                                  &s->pcpu_w, &s->ecpu_w, &s->cpu_w, &s->gpu_w, &s->pkg_w) == 0) {
            s->power_ok = 1;
        }
    }

    /* Infer active profile */
    if (s->noidle == 1 && s->gpu_wired_limit_mb >= 6000) {
        snprintf(s->active_profile, sizeof(s->active_profile), "high");
    } else if (s->lowpri_throttle == 1 && s->clpc_lpm_w > 0.1 && s->clpc_lpm_w <= 7.0) {
        snprintf(s->active_profile, sizeof(s->active_profile), "battery");
    } else if (s->timer_coalesce == 0 && s->noidle == 0) {
        snprintf(s->active_profile, sizeof(s->active_profile), "medium");
    } else if (s->timer_coalesce == 1 && s->lowpri_throttle == 0 && s->noidle == 0) {
        snprintf(s->active_profile, sizeof(s->active_profile), "default");
    } else {
        snprintf(s->active_profile, sizeof(s->active_profile), "custom");
    }

    /* Cached update status */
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
    else snprintf(msg_buf, msg_sz, "Profile '%s' applied with warnings (check AMFI/sudo)", name);
    return rc;
}

int m1_set_charge_quiet(int bypass, char *msg_buf, size_t msg_sz) {
    if (geteuid() != 0) {
        snprintf(msg_buf, msg_sz, "Requires root — press 's' to relaunch with sudo m1ctl");
        return 1;
    }
    uint8_t buf[32] = {0}; uint32_t sz = 0;
    if (smc_read_raw("CHTE", buf, &sz, NULL) == 0 && sz == 4) {
        uint32_t val = bypass ? 1U : 0U;
        uint8_t w[4]; memcpy(w, &val, 4);
        if (smc_write_raw("CHTE", w, 4, 1) == 0) {
            snprintf(msg_buf, msg_sz, "AC Charge (CHTE) -> %s", bypass ? "BYPASS (Direct AC)" : "NORMAL");
            return 0;
        }
    } else if (smc_read_raw("CH0B", buf, &sz, NULL) == 0 && sz == 1) {
        uint8_t v = bypass ? 0x02 : 0x00;
        if (smc_write_raw("CH0B", &v, 1, 1) == 0) {
            (void)smc_write_raw("CH0C", &v, 1, 1);
            snprintf(msg_buf, msg_sz, "AC Charge (CH0B) -> %s", bypass ? "BYPASS (Direct AC)" : "NORMAL");
            return 0;
        }
    }
    snprintf(msg_buf, msg_sz, "SMC charge write failed (needs amfi_get_out_of_my_way=1)");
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
    if (geteuid() != 0) {
        snprintf(msg_buf, msg_sz, "Requires root — press 's' to relaunch with sudo m1ctl");
        return 1;
    }
    if (pmgr_fixed_freq_raw(domain, mhz) == 0) {
        if (mhz == 0) snprintf(msg_buf, msg_sz, "PMGR %s -> dynamic DVFS (unlocked)", domain);
        else snprintf(msg_buf, msg_sz, "PMGR %s -> fixed %u MHz", domain, mhz);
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
    if (clpc_power_target_raw(kind, watts, reset, NULL) == 0) {
        if (reset) snprintf(msg_buf, msg_sz, "CLPC %s target -> reset (255 W)", kind);
        else snprintf(msg_buf, msg_sz, "CLPC %s target -> %.1f W", kind, watts);
        return 0;
    }
    snprintf(msg_buf, msg_sz, "CLPC %s target set failed", kind);
    return 1;
}

int m1_set_pmp_temp_quiet(double celsius, char *msg_buf, size_t msg_sz) {
    if (celsius < 60.0 || celsius > 105.0) {
        snprintf(msg_buf, msg_sz, "Temp target clamped to [60..105] C");
        return 1;
    }
    io_connect_t conn = MACH_PORT_NULL;
    if (open_uc_quiet("ApplePMP", 0, &conn) != KERN_SUCCESS) {
        snprintf(msg_buf, msg_sz, "ApplePMP open failed");
        return 1;
    }
    uint64_t centi = (uint64_t)(int32_t)(celsius * 100.0);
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
    pmp_keepalive_stop();
    if (pmp_dvfs_reset_internal(1, 1) == 0) {
        snprintf(msg_buf, msg_sz, "ApplePMP DVFS reset to defaults (keepalive stopped)");
        return 0;
    }
    snprintf(msg_buf, msg_sz, "ApplePMP DVFS reset failed");
    return 1;
}

/* ---- 10b. Deep Sleep (Hibernate 25 + Reset Before Sleep + Auto-Restore on Wake) ---- */
static io_connect_t g_ds_root_port = MACH_PORT_NULL;
static CFRunLoopRef g_ds_rl = NULL;
static char g_ds_restore_profile[32] = {0};

static void deepsleep_cb(void *refcon, io_service_t svc, natural_t msg_type, void *msg_arg) {
    (void)refcon; (void)svc;
    switch (msg_type) {
        case kIOMessageCanSystemSleep:
            IOAllowPowerChange(g_ds_root_port, (long)msg_arg);
            break;
        case kIOMessageSystemWillSleep:
            IOAllowPowerChange(g_ds_root_port, (long)msg_arg);
            break;
        case kIOMessageSystemHasPoweredOn:
            /* Restore normal fast-wake hibernatemode=3 and re-apply previous profile */
            (void)system("/usr/bin/pmset -a hibernatemode 3 >/dev/null 2>&1");
            if (g_ds_restore_profile[0] &&
                strcmp(g_ds_restore_profile, "default") != 0 &&
                strcmp(g_ds_restore_profile, "custom") != 0 &&
                strcmp(g_ds_restore_profile, "none") != 0) {
                usleep(500000); /* brief settle after wake */
                (void)cmd_profile(g_ds_restore_profile);
            }
            if (g_ds_rl) CFRunLoopStop(g_ds_rl);
            break;
        default:
            break;
    }
}

static void deepsleep_trigger_timer_cb(CFRunLoopTimerRef timer, void *info) {
    (void)timer; (void)info;
    /* Engage true deep sleep (RAM -> SSD, 0 W) and force immediate sleep */
    (void)system("/usr/bin/pmset -a hibernatemode 25 standby 1 ttyskeepawake 0 >/dev/null 2>&1");
    (void)system("/usr/bin/pmset sleepnow >/dev/null 2>&1");
}

static int cmd_deepsleep_watcher(const char *restore_profile) {
    if (geteuid() != 0) return 1;
    setsid();
    int devnull = open("/dev/null", O_RDWR);
    if (devnull >= 0) {
        dup2(devnull, STDIN_FILENO);
        dup2(devnull, STDOUT_FILENO);
        dup2(devnull, STDERR_FILENO);
        if (devnull > 2) close(devnull);
    }

    snprintf(g_ds_restore_profile, sizeof(g_ds_restore_profile), "%s", restore_profile ? restore_profile : "none");
    g_ds_rl = CFRunLoopGetCurrent();
    signal(SIGHUP, SIG_IGN);

    IONotificationPortRef notify_port = NULL;
    io_object_t notifier = MACH_PORT_NULL;
    g_ds_root_port = IORegisterForSystemPower(NULL, &notify_port, deepsleep_cb, &notifier);
    if (g_ds_root_port == MACH_PORT_NULL || notify_port == NULL) {
        (void)system("/usr/bin/pmset sleepnow >/dev/null 2>&1");
        return 1;
    }
    CFRunLoopAddSource(g_ds_rl, IONotificationPortGetRunLoopSource(notify_port), kCFRunLoopCommonModes);

    /* Fire sleep 200ms after runloop starts so wake notification is guaranteed registered */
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
    return 0;
}

static int cmd_deepsleep(int restore_on_wake) {
    if (geteuid() != 0) {
        fprintf(stderr, "%s✗%s 'm1ctl deepsleep' requires sudo (run: sudo m1ctl deepsleep)\n", C_RED, C_RESET);
        return 1;
    }
    M1TelemetrySnapshot s;
    m1_collect_snapshot(&s, 50);
    const char *prev = (restore_on_wake && s.active_profile[0]) ? s.active_profile : "none";

    printf("%s⚡%s Preparing true deep sleep (hibernatemode=25)...\n", C_CYAN, C_RESET);
    if (restore_on_wake && strcmp(prev, "default") != 0 && strcmp(prev, "custom") != 0) {
        printf("  %s•%s Saved active profile: %s%s%s (will auto-restore on wake)\n",
               C_CYAN, C_RESET, C_MAGENTA, prev, C_RESET);
    } else {
        printf("  %s•%s Wake mode: stay on %sdefault%s\n", C_CYAN, C_RESET, C_GREEN, C_RESET);
    }

    /* Reset all hardware/kernel tweaks to cool sleep-safe defaults BEFORE sleeping */
    (void)cmd_profile("default");

    char exe[PROC_PIDPATHINFO_MAXSIZE] = {0};
    uint32_t sz = (uint32_t)sizeof(exe);
    if (_NSGetExecutablePath(exe, &sz) != 0) {
        fprintf(stderr, "%s✗%s could not resolve executable path\n", C_RED, C_RESET);
        return 1;
    }

    pid_t pid = fork();
    if (pid < 0) { perror("fork"); return 1; }
    if (pid == 0) {
        char *argv_child[4] = { exe, "_deepsleep-watch", (char *)prev, NULL };
        execv(exe, argv_child);
        _exit(127);
    }
    printf("  %s✓%s Entering deep sleep now...\n", C_GREEN, C_RESET);
    return 0;
}

int m1_deepsleep_quiet(int restore_on_wake, char *msg_buf, size_t msg_sz) {
    if (geteuid() != 0) {
        snprintf(msg_buf, msg_sz, "Deep Sleep requires sudo (run: sudo m1ctl)");
        return 1;
    }
    M1TelemetrySnapshot s;
    m1_collect_snapshot(&s, 50);
    const char *prev = (restore_on_wake && s.active_profile[0]) ? s.active_profile : "none";

    char tmp[128];
    (void)m1_apply_profile_quiet("default", tmp, sizeof(tmp));

    char exe[PROC_PIDPATHINFO_MAXSIZE] = {0};
    uint32_t sz = (uint32_t)sizeof(exe);
    if (_NSGetExecutablePath(exe, &sz) != 0) {
        snprintf(msg_buf, msg_sz, "Deep Sleep failed: could not resolve executable path");
        return 1;
    }
    pid_t pid = fork();
    if (pid < 0) {
        snprintf(msg_buf, msg_sz, "Deep Sleep failed: fork error");
        return 1;
    }
    if (pid == 0) {
        char *argv_child[4] = { exe, "_deepsleep-watch", (char *)prev, NULL };
        execv(exe, argv_child);
        _exit(127);
    }
    if (restore_on_wake && strcmp(prev, "default") != 0 && strcmp(prev, "custom") != 0) {
        snprintf(msg_buf, msg_sz, "Entering 0W Deep Sleep (will restore '%s' on wake)...", prev);
    } else {
        snprintf(msg_buf, msg_sz, "Entering 0W Deep Sleep (hibernatemode=25)...");
    }
    return 0;
}

/* ---- 11. Styled Status Command ---- */
static int cmd_status(void) {
    M1TelemetrySnapshot s;
    m1_collect_snapshot(&s, 200);

    printf("\n%s%s⚡ apple-m1ctl%s %sv%s%s  %s·%s  %s%s%s  %s(macOS %s)%s\n",
           C_BOLD, C_CYAN, C_RESET, C_DIM, M1CTL_VERSION, C_RESET,
           C_DIM, C_RESET, C_BOLD, s.chip_brand, C_RESET, C_DIM, s.macos_ver, C_RESET);
    printf("  %sMode:%s %s%s%s   %sPrivilege:%s %s%s%s   %sProfile:%s %s%s%s\n",
           C_DIM, C_RESET, s.amfi_off ? C_GREEN : C_YELLOW,
           s.amfi_off ? "ENTITLED (AMFI off)" : "ROOT FALLBACK (AMFI on)", C_RESET,
           C_DIM, C_RESET, s.is_root ? C_GREEN : C_YELLOW, s.is_root ? "root" : "user (read-only)", C_RESET,
           C_DIM, C_RESET, C_MAGENTA, s.active_profile, C_RESET);
    if (s.update_available) {
        printf("  %s↑ Update available:%s %s%s%s (run %sm1ctl update%s)\n",
               C_YELLOW, C_RESET, C_GREEN, s.latest_version, C_RESET, C_CYAN, C_RESET);
    }

    print_section("XNU / IOGPU & System");
    printf("  %-30s %s%d%s\n", "kern.timer.coalescing_enabled", s.timer_coalesce == 0 ? C_MAGENTA : C_CYAN, s.timer_coalesce, C_RESET);
    printf("  %-30s %s%d%s\n", "debug.lowpri_throttle_enabled", s.lowpri_throttle ? C_GREEN : C_DIM, s.lowpri_throttle, C_RESET);
    printf("  %-30s %s%d%s\n", "debug.noidle", s.noidle ? C_MAGENTA : C_DIM, s.noidle, C_RESET);
    printf("  %-30s %s%d%s\n", "iogpu.disable_wired_collector", s.gpu_disable_collector ? C_MAGENTA : C_DIM, s.gpu_disable_collector, C_RESET);
    printf("  %-30s %s%d MB%s\n", "iogpu.wired_limit_mb", s.gpu_wired_limit_mb > 0 ? C_CYAN : C_DIM, s.gpu_wired_limit_mb, C_RESET);
    printf("  %-30s %s%s%s", "pmp_sleep_safe_keepalive", s.keepalive_pid > 0 ? C_GREEN : C_DIM,
           s.keepalive_pid > 0 ? "active" : "inactive", C_RESET);
    if (s.keepalive_pid > 0) printf(" %s(pid=%d)%s", C_DIM, (int)s.keepalive_pid, C_RESET);
    printf("\n");
    printf("  %-30s %s%d/%d pinned to E-cores%s\n", "daemon_ecore_isolation",
           s.isolate_bg > 0 ? C_GREEN : C_DIM, s.isolate_bg, s.isolate_total, C_RESET);
    if (s.charge_ok) {
        printf("  %-30s %s%s%s %s(%s)%s\n", "ac_charge_control",
               s.charge_bypass ? C_YELLOW : C_GREEN,
               s.charge_bypass ? "BYPASS (direct AC)" : "NORMAL", C_RESET, C_DIM, s.charge_key, C_RESET);
    }

    print_section("AppleCLPC & Power");
    printf("  %-30s %s%.2f W%s   %sHIP:%s %.2f W   %sLPM:%s %.2f W\n",
           "pkg-avg-therm-power-target", C_CYAN, s.clpc_therm_w, C_RESET,
           C_DIM, C_RESET, s.clpc_hip_w, C_DIM, C_RESET, s.clpc_lpm_w);
    if (s.clpc_game_mode >= 0) {
        printf("  %-30s %s%s%s   %sSustainable:%s %s%s%s\n",
               "clpc_game_mode", s.clpc_game_mode ? C_MAGENTA : C_DIM, s.clpc_game_mode ? "ON" : "OFF", C_RESET,
               C_DIM, C_RESET, s.clpc_sustainable_mode > 0 ? C_GREEN : C_DIM,
               s.clpc_sustainable_mode > 0 ? "ON" : "OFF", C_RESET);
    }
    if (s.power_ok) {
        printf("  %-30s %s%.2f W%s  (P-Core %.2fW · E-Core %.2fW · GPU %.2fW)\n",
               "live_soc_power", C_BOLD, s.pkg_w, C_RESET, s.pcpu_w, s.ecpu_w, s.gpu_w);
    }
    if (s.smc_power_ok) {
        printf("  %-30s %s%.2f W%s  (DC-In %.2fW via AppleSMC PSTR/PDTR)\n",
               "live_system_power", C_CYAN, s.sys_w, C_RESET, s.dcin_w);
    }

    cmd_pmp_dvfs();
    cmd_smc_sensors();
    return 0;
}

static void usage(void) {
    printf("\n%s%s⚡ apple-m1ctl%s %sv%s%s — Apple Silicon M1 (T8103) Power & Performance Controller\n\n",
           C_BOLD, C_CYAN, C_RESET, C_DIM, M1CTL_VERSION, C_RESET);
    printf("%sInteractive TUI (default when run with no args):%s\n", C_BOLD, C_RESET);
    printf("  %sm1ctl%s                           Launch interactive live dashboard & control TUI\n", C_CYAN, C_RESET);
    printf("  %ssudo m1ctl tui%s                  Launch TUI with full write privileges\n\n", C_CYAN, C_RESET);

    printf("%sProfiles & Controls (requires sudo for writes):%s\n", C_BOLD, C_RESET);
    printf("  sudo m1ctl profile <default|battery|medium|high>\n");
    printf("  m1ctl profile                   List profile details\n");
    printf("  m1ctl isolate status            Check background daemons on E-cores\n");
    printf("  sudo m1ctl isolate <on|off>     Pin noisy Apple daemons to E-cores\n");
    printf("  sudo m1ctl charge <status|bypass|normal>\n");
    printf("  m1ctl status                    Live sysctls, CLPC, PMP DVFS, power & temps\n\n");

    printf("%sTelemetry & Fine-Grained Controls:%s\n", C_BOLD, C_RESET);
    printf("  m1ctl power [ms]                Live libIOReport wattage bars\n");
    printf("  m1ctl pmp dvfs | dvfs-set | dvfs-reset | temp-target <C>\n");
    printf("  m1ctl ppm status                ApplePassthroughPPM CPMS & Battery Pmax\n");
    printf("  m1ctl smc sensors | read <4CC>  Die temperatures & raw 80-byte SMC read\n");
    printf("  m1ctl clpc ver | legend | call <method> | policy | power-target\n");
    printf("  sudo m1ctl pmgr fixed-freq <SOC|ECPU|DCS|PCPU|ANE|DISP> <mhz|0>\n\n");

    printf("%sUpdates & Options:%s\n", C_BOLD, C_RESET);
    printf("  m1ctl update [--check]          Check or install latest GitHub / Homebrew release\n");
    printf("  sudo m1ctl deepsleep [--default] Reset to cool stock, force true deep sleep (hibernatemode=25), auto-restore profile on wake\n");
    printf("  m1ctl --version | -V            Print version\n");
    printf("  --no-color                      Disable ANSI colors (also respects NO_COLOR)\n\n");
}

int main(int argc, char **argv) {
    /* Respect NO_COLOR and non-TTY stdout */
    if (getenv("NO_COLOR") != NULL || !isatty(STDOUT_FILENO)) {
        g_use_color = 0;
    }

    /* Strip global --no-color flag */
    int n_argc = 0;
    char **n_argv = calloc((size_t)argc + 1, sizeof(char *));
    if (!n_argv) return 1;
    for (int i = 0; i < argc; i++) {
        if (strcmp(argv[i], "--no-color") == 0) {
            g_use_color = 0;
        } else {
            n_argv[n_argc++] = argv[i];
        }
    }
    argc = n_argc;
    argv = n_argv;

    /* Non-blocking background update check (6h TTL cache) */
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
        rc = cmd_pmp_keepalive_daemon();
    } else if (strcmp(argv[1], "_deepsleep-watch") == 0) {
        rc = cmd_deepsleep_watcher(argc >= 3 ? argv[2] : "none");
    } else if (strcmp(argv[1], "deepsleep") == 0) {
        int restore = !(argc >= 3 && (strcmp(argv[2], "--default") == 0 || strcmp(argv[2], "--no-restore") == 0));
        rc = cmd_deepsleep(restore);
    } else if (strcmp(argv[1], "profile") == 0) {
        rc = argc >= 3 ? cmd_profile(argv[2]) : cmd_profile_list();
    } else if (strcmp(argv[1], "isolate") == 0) {
        if (argc < 3 || strcmp(argv[2], "status") == 0) rc = cmd_isolate(-1);
        else if (strcmp(argv[2], "on") == 0) rc = cmd_isolate(1);
        else if (strcmp(argv[2], "off") == 0) rc = cmd_isolate(0);
        else usage();
    } else if (strcmp(argv[1], "charge") == 0) {
        rc = cmd_charge(argc >= 3 ? argv[2] : "status");
    } else if (strcmp(argv[1], "status") == 0) {
        rc = cmd_status();
    } else if (strcmp(argv[1], "clpc") == 0 && argc >= 3) {
        if (strcmp(argv[2], "ver") == 0) rc = cmd_clpc_ver();
        else if (strcmp(argv[2], "legend") == 0) rc = cmd_clpc_legend();
        else if (strcmp(argv[2], "call") == 0 && argc >= 4) rc = cmd_clpc_call(argv[3]);
        else if (strcmp(argv[2], "policy") == 0 && argc >= 5) rc = cmd_clpc_policy(argv[3], argv[4]);
        else if (strcmp(argv[2], "power-target") == 0 && argc >= 5) rc = cmd_clpc_power_target(argv[3], argv[4]);
        else usage();
    } else if (strcmp(argv[1], "pmp") == 0 && argc >= 3) {
        if (strcmp(argv[2], "dvfs") == 0) rc = cmd_pmp_dvfs();
        else if (strcmp(argv[2], "dvfs-set") == 0 && argc >= 6)
            rc = cmd_pmp_dvfs_set(strtoull(argv[3], NULL, 0), strtoull(argv[4], NULL, 0),
                                  strtoull(argv[5], NULL, 0), argc >= 7 ? strtoull(argv[6], NULL, 0) : PMP_HIGH_WATCHDOG_S);
        else if (strcmp(argv[2], "dvfs-reset") == 0) rc = cmd_pmp_dvfs_reset();
        else if (strcmp(argv[2], "temp-target") == 0 && argc >= 4) rc = cmd_pmp_temp_target(atof(argv[3]));
        else usage();
    } else if (strcmp(argv[1], "ppm") == 0 && argc >= 3 && strcmp(argv[2], "status") == 0) {
        rc = cmd_ppm_status();
    } else if (strcmp(argv[1], "smc") == 0 && argc >= 3) {
        if (strcmp(argv[2], "read") == 0 && argc >= 4) rc = cmd_smc_read(argv[3]);
        else if (strcmp(argv[2], "sensors") == 0) rc = cmd_smc_sensors();
        else usage();
    } else if (strcmp(argv[1], "power") == 0) {
        rc = cmd_power(argc >= 3 ? atoi(argv[2]) : 500);
    } else if (strcmp(argv[1], "pmgr") == 0 && argc >= 5 && strcmp(argv[2], "fixed-freq") == 0) {
        rc = cmd_pmgr_fixed_freq(argv[3], (uint32_t)strtoul(argv[4], NULL, 0));
    } else {
        usage();
    }

    free(n_argv);
    return rc;
}
