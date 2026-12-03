#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/IOPMLib.h>
#include <fcntl.h>
#include <libproc.h>
#include <mach-o/dyld.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/sysctl.h>
#include <unistd.h>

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

/* ---- IOKit Helpers ---- */
static io_service_t find_service(const char *class_name) {
    CFMutableDictionaryRef match = IOServiceMatching(class_name);
    if (!match) return MACH_PORT_NULL;
    return IOServiceGetMatchingService(kIOMainPortDefault, match);
}

static kern_return_t open_uc(const char *class_name, uint32_t type, io_connect_t *out_conn) {
    io_service_t svc = find_service(class_name);
    if (!svc) {
        fprintf(stderr, "error: IOService '%s' not found\n", class_name);
        return kIOReturnNotFound;
    }
    kern_return_t kr = IOServiceOpen(svc, mach_task_self(), type, out_conn);
    IOObjectRelease(svc);
    if (kr != KERN_SUCCESS) {
        fprintf(stderr, "error: IOServiceOpen(%s, %u) failed: 0x%08x\n", class_name, type, kr);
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
        fprintf(stderr, "clpc sel 1 failed: 0x%08x\n", kr);
        return 1;
    }
    printf("AppleCLPCUserClient API version: %llu\n", ver);
    return 0;
}

static int cmd_clpc_legend(void) {
    io_service_t svc = find_service("AppleCLPC");
    if (!svc) { fprintf(stderr, "AppleCLPC not found\n"); return 1; }
    CFTypeRef legend = IORegistryEntryCreateCFProperty(svc, CFSTR("IOReportLegend"), kCFAllocatorDefault, 0);
    IOObjectRelease(svc);
    if (!legend) {
        fprintf(stderr, "IOReportLegend returned NULL (entitlement com.apple.private.clpc.reporting missing or rejected)\n");
        return 1;
    }
    if (CFGetTypeID(legend) == CFArrayGetTypeID()) {
        CFArrayRef arr = (CFArrayRef)legend;
        CFIndex n = CFArrayGetCount(arr);
        printf("AppleCLPC IOReportLegend unlocked! (%ld channel groups)\n", (long)n);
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
            printf("  [%2ld] group=%-24s subgroup=%-24s channels=%ld\n",
                   (long)i, gbuf, sbuf,
                   (chs && CFGetTypeID(chs) == CFArrayGetTypeID()) ? (long)CFArrayGetCount(chs) : 0L);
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
        fprintf(stderr, "clpc sel 0 (%s) failed: 0x%08x (requires sudo + com.apple.private.clpc.analysis)\n", method, kr);
        free(xml_out);
        return 1;
    }
    printf("%.*s\n", (int)out_sz, xml_out);
    free(xml_out);
    return 0;
}

static int cmd_clpc_policy(const char *name, const char *action) {
    uint64_t pid = 0;
    if (strcmp(name, "game") == 0) pid = 2;
    else if (strcmp(name, "sustainable") == 0) pid = 3;
    else if (strcmp(name, "hip") == 0) pid = 4;
    else if (strcmp(name, "tasking") == 0) pid = 6;
    else { fprintf(stderr, "unknown policy '%s'\n", name); return 1; }

    uint64_t op = 0;
    if (strcmp(action, "get") == 0) op = 1;
    else if (strcmp(action, "on") == 0) op = 2;   /* bit0=0 (SET), bit1=1 */
    else if (strcmp(action, "off") == 0) op = 0;  /* bit0=0 (SET), bit1=0 */
    else { fprintf(stderr, "action must be get|on|off\n"); return 1; }

    io_connect_t conn = MACH_PORT_NULL;
    if (open_uc("AppleCLPC", 0, &conn) != KERN_SUCCESS) return 1;

    uint64_t in[6] = { pid, op, 0, 0, 0, 0 };
    uint64_t out = 0;
    uint32_t out_cnt = 1;
    kern_return_t kr = IOConnectCallScalarMethod(conn, 4, in, 6, &out, &out_cnt);
    IOServiceClose(conn);
    if (kr != KERN_SUCCESS) {
        fprintf(stderr, "clpc policy failed: 0x%08x (requires sudo + com.apple.private.clpc.policy)\n", kr);
        return 1;
    }
    printf("CLPC policy %s (%s) -> state=%llu\n", name, action, out);
    return 0;
}

static int cmd_clpc_power_target(const char *kind, const char *val_str) {
    CFStringRef key = NULL;
    if (strcmp(kind, "therm") == 0) key = CFSTR("`pkg-avg-therm-power-target");
    else if (strcmp(kind, "hip") == 0) key = CFSTR("`pkg-hip-power-target");
    else if (strcmp(kind, "lpm") == 0) key = CFSTR("`pkg-low-power-target");
    else { fprintf(stderr, "kind must be therm|hip|lpm\n"); return 1; }

    uint32_t q8_24 = 0xff000000U;
    if (strcmp(val_str, "reset") != 0) {
        double w = atof(val_str);
        if (w < 4.0 || w > 255.0) {
            fprintf(stderr, "watts must be in [4.0, 255.0] or 'reset'\n");
            return 1;
        }
        q8_24 = (uint32_t)(w * (double)(1U << 24));
    }

    io_service_t svc = find_service("AppleCLPC");
    if (!svc) { fprintf(stderr, "AppleCLPC not found\n"); return 1; }
    CFNumberRef num = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &q8_24);
    CFMutableDictionaryRef dict = CFDictionaryCreateMutable(
        kCFAllocatorDefault, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(dict, key, num);
    kern_return_t kr = IORegistryEntrySetCFProperties(svc, dict);
    CFRelease(dict);
    CFRelease(num);
    IOObjectRelease(svc);
    if (kr != KERN_SUCCESS) {
        fprintf(stderr, "IORegistryEntrySetCFProperties(AppleCLPC) failed: 0x%08x (requires sudo)\n", kr);
        return 1;
    }
    printf("AppleCLPC %s set to 0x%08x (%.2f W)\n", kind, q8_24, (double)q8_24 / (double)(1U << 24));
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
        fprintf(stderr, "ApplePMP _ping failed: 0x%08x\n", kr);
        IOServiceClose(conn);
        return 1;
    }
    printf("ApplePMP ping delta: %llu ticks\n", ping_out);

    uint64_t num_domains = 0;
    cnt = 1;
    kr = IOConnectCallScalarMethod(conn, 13, NULL, 0, &num_domains, &cnt);
    if (kr != KERN_SUCCESS) {
        fprintf(stderr, "ApplePMP _getNumDVFSDomains failed: 0x%08x\n", kr);
        IOServiceClose(conn);
        return 1;
    }
    printf("ApplePMP DVFS Domains: %llu\n", num_domains);

    /* Strict < num_domains check prevents off-by-one REQUIRE panic in ApplePMP */
    for (uint64_t d = 0; d < num_domains && d < 4; d++) {
        char dname[11] = {0};
        size_t dsz = 10;
        kr = IOConnectCallMethod(conn, 15, &d, 1, NULL, 0, NULL, NULL, dname, &dsz);
        if (kr != KERN_SUCCESS) snprintf(dname, sizeof(dname), "dom%llu", d);

        uint64_t st[3] = {0, 0, 0};
        cnt = 3;
        kr = IOConnectCallScalarMethod(conn, 14, &d, 1, st, &cnt);
        if (kr != KERN_SUCCESS) {
            printf("  [%llu] %-10s (query failed: 0x%08x)\n", d, dname, kr);
            continue;
        }
        printf("  [%llu] %-10s states=%llu  defaultMin=%llu  defaultMax=%llu\n",
               d, dname, st[0], st[1], st[2]);
        for (uint64_t s = 0; s < st[0] && s < 3; s++) {
            uint64_t in2[2] = { d, s };
            char sname[11] = {0};
            size_t ssz = 10;
            if (IOConnectCallMethod(conn, 16, in2, 2, NULL, 0, NULL, NULL, sname, &ssz) == KERN_SUCCESS) {
                printf("       state[%llu] = %s\n", s, sname);
            }
        }
    }
    IOServiceClose(conn);
    return 0;
}

#define PMP_MAX_WATCHDOG_S      86400ULL /* 24h cap: never hold infinite PMP DVFS locks across deep sleep */
#define PMP_HIGH_WATCHDOG_S     14400ULL /* 4h bounded watchdog, auto-extended hourly while awake */
#define PMP_KEEPALIVE_REFRESH_S 3600.0   /* refresh every 1h while awake */
#define PMP_KEEPALIVE_PIDFILE   "/var/run/m1ctl-pmp.pid"

static int pmp_dvfs_apply_all(const uint64_t *req_min, const uint64_t *req_max, size_t req_cnt, uint64_t timeout_s) {
    if (timeout_s == 0 || timeout_s > PMP_MAX_WATCHDOG_S) {
        fprintf(stderr, "watchdog timeout_s must be in [1..%llu] (use dvfs-reset to clear)\n", PMP_MAX_WATCHDOG_S);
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

    /* Pack all domains atomically so untouched domains keep their defaults instead of dropping to 0 (VMIN) */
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
            fprintf(stderr, "invalid states [%llu..%llu] for domain %llu (numStates=%llu)\n", mn, mx, d, st[0]);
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
        fprintf(stderr, "ApplePMP _setDVFSStates failed: 0x%08x\n", kr);
        return 1;
    }
    return 0;
}

static int cmd_pmp_dvfs_set(uint64_t dom, uint64_t min_s, uint64_t max_s, uint64_t timeout_s) {
    if (dom >= 4) { fprintf(stderr, "invalid domain %llu\n", dom); return 1; }
    uint64_t rmin[4] = { UINT64_MAX, UINT64_MAX, UINT64_MAX, UINT64_MAX };
    uint64_t rmax[4] = { UINT64_MAX, UINT64_MAX, UINT64_MAX, UINT64_MAX };
    rmin[dom] = min_s;
    rmax[dom] = max_s;
    if (pmp_dvfs_apply_all(rmin, rmax, 4, timeout_s) != 0) return 1;
    printf("ApplePMP DVFS domain %llu set to [%llu..%llu] (other domains preserved, watchdog=%llus)\n",
           dom, min_s, max_s, timeout_s);
    return 0;
}

static int pmp_dvfs_reset_internal(int ignore_not_active) {
    io_connect_t conn = MACH_PORT_NULL;
    if (open_uc("ApplePMP", 0, &conn) != KERN_SUCCESS) return 1;
    uint64_t in5[5] = {0, 0, 0, 0, 0};
    kern_return_t kr = IOConnectCallScalarMethod(conn, 17, in5, 5, NULL, 0);
    IOServiceClose(conn);
    if (kr == (kern_return_t)0xe00002bc && ignore_not_active) {
        return 0; /* already at default */
    }
    if (kr != KERN_SUCCESS) {
        fprintf(stderr, "ApplePMP dvfs-reset failed: 0x%08x\n", kr);
        return 1;
    }
    printf("ApplePMP DVFS states reset to cached defaults\n");
    return 0;
}

static int cmd_pmp_dvfs_reset(void) {
    return pmp_dvfs_reset_internal(0);
}

/* ---- 2b. Sleep-Aware ApplePMP Keepalive (auto-extends while awake, releases before sleep) ---- */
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
    /* Verify process name matches m1ctl so we never signal a recycled unrelated PID */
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
            /* Release ApplePMP DVFS lock BEFORE macOS enters sleep to prevent ApplePMP commandSleep deadlock */
            (void)pmp_dvfs_reset_internal(1);
            IOAllowPowerChange(g_pm_root_port, (long)msg_arg);
            break;
        case kIOMessageSystemHasPoweredOn:
            /* Automatically re-engage SOC/DCS=VMAX on wake */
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

static int pmp_keepalive_start(void) {
    pmp_keepalive_stop();
    char exe[PROC_PIDPATHINFO_MAXSIZE] = {0};
    uint32_t sz = (uint32_t)sizeof(exe);
    if (_NSGetExecutablePath(exe, &sz) != 0) {
        fprintf(stderr, "error: could not resolve m1ctl executable path for keepalive\n");
        return 1;
    }
    pid_t pid = fork();
    if (pid < 0) {
        perror("fork");
        return 1;
    }
    if (pid == 0) {
        char *argv_child[3] = { exe, "_pmp-keepalive", NULL };
        execv(exe, argv_child);
        _exit(127);
    }
    /* Wait briefly for child to write pidfile so status sees it immediately */
    for (int i = 0; i < 20; i++) {
        if (pmp_keepalive_get_pid() == pid) break;
        usleep(10000);
    }
    printf("ApplePMP Keepalive: active (pid=%d, auto-extends hourly while awake, releases before sleep & restores on wake)\n", (int)pid);
    return 0;
}

static int cmd_pmp_temp_target(double celsius) {
    if (celsius < 60.0 || celsius > 105.0) {
        fprintf(stderr, "temp-target clamped to [60.0, 105.0] C for safety\n");
        return 1;
    }
    io_connect_t conn = MACH_PORT_NULL;
    if (open_uc("ApplePMP", 0, &conn) != KERN_SUCCESS) return 1;
    uint64_t centi = (uint64_t)(int32_t)(celsius * 100.0);
    kern_return_t kr = IOConnectCallScalarMethod(conn, 12, &centi, 1, NULL, 0);
    IOServiceClose(conn);
    if (kr != KERN_SUCCESS) {
        fprintf(stderr, "ApplePMP sel 12 failed: 0x%08x\n", kr);
        return 1;
    }
    printf("ApplePMP LifetimeServoDieTempTarget set to %.2f C (%lld centi-C)\n", celsius, (long long)(int32_t)centi);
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
        fprintf(stderr, "ApplePPM sGetCPMSControlState (sel 30) failed: 0x%08x\n", kr);
        IOServiceClose(conn);
        return 1;
    }
    const CPMSPPMControlStateMin *st = (const CPMSPPMControlStateMin *)buf;
    int shown = 0;
    printf("ApplePassthroughPPM CPMS Control Snapshots:\n");
    for (int i = 0; i < 8; i++) {
        if (st[i].timestampNs == 0) continue;
        shown++;
        printf("  [snap %d] ts=%llu ns  sysCap=(%u, %u, %u) mW  load=(%d, %d) mW  opMode=%u  fullFrac=%.2f\n",
               i, st[i].timestampNs,
               st[i].sysCap[0], st[i].sysCap[1], st[i].sysCap[2],
               st[i].measuredSystemLoadMilli[0], st[i].measuredSystemLoadMilli[1],
               st[i].operationMode, st[i].fullOpModePowerFraction);
        break; /* print latest active snapshot */
    }
    if (!shown) printf("  (no active CPMS snapshot yet)\n");

    uint8_t pmax[264];
    size_t psz = sizeof(pmax);
    kr = IOConnectCallStructMethod(conn, 34, NULL, 0, pmax, &psz);
    IOServiceClose(conn);
    if (kr == KERN_SUCCESS) {
        uint64_t ts = *(const uint64_t *)pmax;
        const float *pA = (const float *)(pmax + 16);
        printf("ApplePPM Battery Pmax State: ts=%llu ns  powersA_mW=(%.1f, %.1f, %.1f, %.1f)\n",
               ts, pA[0], pA[1], pA[2], pA[3]);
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

static int cmd_smc_read(const char *key4) {
    if (strlen(key4) != 4) { fprintf(stderr, "SMC key must be 4 chars\n"); return 1; }
    io_connect_t conn = MACH_PORT_NULL;
    if (open_uc("AppleSMCKeysEndpoint", 0, &conn) != KERN_SUCCESS) return 1;

    SMCParamStruct in = {0}, out = {0};
    size_t out_sz = sizeof(out);
    in.key = pack_4cc(key4);
    in.data8 = 9; /* kSMCGetKeyInfo */
    kern_return_t kr = IOConnectCallStructMethod(conn, 2, &in, sizeof(in), &out, &out_sz);
    if (kr != KERN_SUCCESS || out.result != 0) {
        fprintf(stderr, "SMC keyInfo '%s' failed: kr=0x%08x res=0x%02x\n", key4, kr, out.result);
        IOServiceClose(conn);
        return 1;
    }

    char dtype[5];
    unpack_4cc(out.keyInfo.dataType, dtype);
    uint32_t dsize = out.keyInfo.dataSize;

    memset(&in, 0, sizeof(in));
    in.key = pack_4cc(key4);
    in.keyInfo.dataSize = dsize;
    in.data8 = 5; /* kSMCReadKeyWithSMC */
    out_sz = sizeof(out);
    kr = IOConnectCallStructMethod(conn, 2, &in, sizeof(in), &out, &out_sz);
    IOServiceClose(conn);
    if (kr != KERN_SUCCESS || out.result != 0) {
        fprintf(stderr, "SMC read '%s' failed: kr=0x%08x res=0x%02x\n", key4, kr, out.result);
        return 1;
    }

    printf("SMC '%s' type='%s' size=%u bytes=", key4, dtype, dsize);
    for (uint32_t i = 0; i < dsize && i < 32; i++) printf("%02x", out.bytes[i]);
    if (strcmp(dtype, "flt ") == 0 && dsize == 4) {
        float f = 0; memcpy(&f, out.bytes, 4);
        printf(" (float=%.4f)", f);
    } else if (strcmp(dtype, "ui8 ") == 0 && dsize == 1) {
        printf(" (u8=%u)", out.bytes[0]);
    } else if (strcmp(dtype, "ui32") == 0 && dsize == 4) {
        uint32_t u = 0; memcpy(&u, out.bytes, 4);
        printf(" (u32=%u)", u);
    }
    printf("\n");
    return 0;
}

static int smc_read_raw(const char *key4, uint8_t *buf, uint32_t *out_size, uint32_t *out_type) {
    io_connect_t conn = MACH_PORT_NULL;
    if (open_uc("AppleSMCKeysEndpoint", 0, &conn) != KERN_SUCCESS) return 1;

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

static int smc_write_raw(const char *key4, const uint8_t *data, uint32_t size) {
    if (size == 0 || size > 32) return 1;
    io_connect_t conn = MACH_PORT_NULL;
    if (open_uc("AppleSMCKeysEndpoint", 0, &conn) != KERN_SUCCESS) return 1;

    SMCParamStruct in = {0}, out = {0};
    size_t out_sz = sizeof(out);
    in.key = pack_4cc(key4);
    in.keyInfo.dataSize = size;
    in.data8 = 6; /* kSMCWriteKeyWithSMC */
    memcpy(in.bytes, data, size);
    kern_return_t kr = IOConnectCallStructMethod(conn, 2, &in, sizeof(in), &out, &out_sz);
    IOServiceClose(conn);
    if (kr != KERN_SUCCESS || out.result != 0) {
        fprintf(stderr, "SMC write '%s' failed: kr=0x%08x res=0x%02x (requires sudo + amfi_get_out_of_my_way=1)\n",
                key4, kr, out.result);
        return 1;
    }
    return 0;
}

static int cmd_charge(const char *mode) {
    uint8_t buf[32] = {0};
    uint32_t sz = 0;
    int use_chte = (smc_read_raw("CHTE", buf, &sz, NULL) == 0 && sz == 4);
    int use_ch0b = (!use_chte && smc_read_raw("CH0B", buf, &sz, NULL) == 0 && sz == 1);

    if (!use_chte && !use_ch0b) {
        fprintf(stderr, "error: neither SMC 'CHTE' (macOS 15+) nor 'CH0B' (macOS 13/14) found (requires amfi_get_out_of_my_way=1)\n");
        return 1;
    }

    if (strcmp(mode, "status") == 0) {
        if (use_chte) {
            uint32_t v = 0; memcpy(&v, buf, 4);
            printf("AppleSMC Charging Control (CHTE): %s (u32=%u)\n",
                   v != 0 ? "BYPASS / charging inhibited (running on AC)" : "NORMAL / charging enabled", v);
        } else {
            printf("AppleSMC Charging Control (CH0B): %s (u8=0x%02x)\n",
                   buf[0] != 0 ? "BYPASS / charging inhibited (running on AC)" : "NORMAL / charging enabled", buf[0]);
        }
        return 0;
    }

    if (geteuid() != 0) {
        fprintf(stderr, "error: 'm1ctl charge %s' requires sudo (run: sudo m1ctl charge %s)\n", mode, mode);
        return 1;
    }

    int want_bypass = 0;
    if (strcmp(mode, "bypass") == 0) {
        want_bypass = 1;
    } else if (strcmp(mode, "normal") == 0) {
        want_bypass = 0;
    } else {
        fprintf(stderr, "usage: sudo m1ctl charge <status|bypass|normal>\n");
        return 1;
    }

    if (use_chte) {
        uint32_t val = want_bypass ? 1U : 0U;
        uint8_t w[4]; memcpy(w, &val, 4);
        if (smc_write_raw("CHTE", w, 4) != 0) return 1;
        uint8_t rb[32] = {0}; uint32_t rsz = 0;
        if (smc_read_raw("CHTE", rb, &rsz, NULL) == 0 && rsz == 4) {
            uint32_t rv = 0; memcpy(&rv, rb, 4);
            printf("AppleSMC CHTE set to %u -> %s\n", rv,
                   rv != 0 ? "BYPASS charging ON (direct AC power)" : "NORMAL charging ON");
        }
        return 0;
    } else {
        uint8_t v = want_bypass ? 0x02 : 0x00;
        if (smc_write_raw("CH0B", &v, 1) != 0) return 1;
        (void)smc_write_raw("CH0C", &v, 1);
        printf("AppleSMC CH0B/CH0C set to 0x%02x -> %s\n", v,
               want_bypass ? "BYPASS charging ON (direct AC power)" : "NORMAL charging ON");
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

    printf("AppleSMCSensorDispatcher (%llu sensors):\n", count);
    for (uint64_t i = 0; i < count && i < 15; i++) {
        char k[5];
        unpack_4cc(keys[i], k);
        if (strcmp(k, "mTPL") == 0) {
            printf("  [%2llu] '%s' = %d (thermal pressure level)\n", i, k, temps[i]);
        } else {
            float deg_c = 0.0f;
            memcpy(&deg_c, &temps[i], sizeof(deg_c));
            printf("  [%2llu] '%s' = %.2f C\n", i, k, deg_c);
        }
    }
    return 0;
}

/* ---- 5. libIOReport Power Sampler ---- */
static int cmd_power(int ms) {
    if (ms < 100 || ms > 10000) ms = 500;
    CFMutableDictionaryRef ch = IOReportCopyChannelsInGroup(CFSTR("Energy Model"), NULL, 0, NULL, 0);
    if (!ch) { fprintf(stderr, "IOReportCopyChannelsInGroup failed\n"); return 1; }
    CFMutableDictionaryRef subbed = NULL;
    IOReportSubscriptionRef sub = IOReportCreateSubscription(NULL, ch, &subbed, 0, NULL);
    CFRelease(ch);
    if (!sub || !subbed) { fprintf(stderr, "IOReportCreateSubscription failed\n"); return 1; }

    CFDictionaryRef s1 = IOReportCreateSamples(sub, subbed, NULL);
    usleep((useconds_t)ms * 1000);
    CFDictionaryRef s2 = IOReportCreateSamples(sub, subbed, NULL);
    CFDictionaryRef delta = (s1 && s2) ? IOReportCreateSamplesDelta(s1, s2, NULL) : NULL;
    if (s1) CFRelease(s1);
    if (s2) CFRelease(s2);
    if (!delta) { CFRelease(subbed); CFRelease(sub); return 1; }

    double sec = (double)ms / 1000.0;
    printf("IOReport Energy Model (%d ms window):\n", ms);
    IOReportIterate(delta, ^int(IOReportSampleRef sample) {
        if (IOReportChannelGetFormat(sample) != 1) return 0; /* kIOReportFormatSimple */
        CFStringRef cname = IOReportChannelGetChannelName(sample);
        CFStringRef ulabel = IOReportChannelGetUnitLabel(sample);
        char nbuf[64] = "?", ubuf[32] = "";
        if (cname) CFStringGetCString(cname, nbuf, sizeof(nbuf), kCFStringEncodingUTF8);
        if (ulabel) CFStringGetCString(ulabel, ubuf, sizeof(ubuf), kCFStringEncodingUTF8);
        int64_t val = IOReportSimpleGetIntegerValue(sample, NULL);
        if (val > 0 && (strstr(nbuf, "CPU") || strstr(nbuf, "GPU") || strstr(nbuf, "ANE") || strstr(nbuf, "DRAM") || strstr(nbuf, "Package"))) {
            double mw = 0.0;
            if (strcmp(ubuf, "nJ") == 0) mw = (double)val / 1e6 / sec;
            else if (strcmp(ubuf, "uJ") == 0) mw = (double)val / 1e3 / sec;
            else if (strcmp(ubuf, "mJ") == 0) mw = (double)val / sec;
            if (mw > 0.0) printf("  %-24s : %8.2f mW\n", nbuf, mw);
        }
        return 0;
    });
    CFRelease(delta);
    CFRelease(subbed);
    CFRelease(sub);
    return 0;
}

/* ---- 6. ApplePMGR FixedFreq ---- */
static int cmd_pmgr_fixed_freq(const char *domain, uint32_t mhz) {
    char prop[64];
    snprintf(prop, sizeof(prop), "ApplePMGR%sFixedFreq", domain);
    io_service_t svc = find_service("AppleT8103PMGR");
    if (!svc) svc = find_service("ApplePMGR");
    if (!svc) { fprintf(stderr, "ApplePMGR not found\n"); return 1; }

    CFStringRef k = CFStringCreateWithCString(kCFAllocatorDefault, prop, kCFStringEncodingUTF8);
    CFNumberRef v = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &mhz);
    CFMutableDictionaryRef dict = CFDictionaryCreateMutable(
        kCFAllocatorDefault, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(dict, k, v);
    kern_return_t kr = IORegistryEntrySetCFProperties(svc, dict);
    CFRelease(dict); CFRelease(v); CFRelease(k); IOObjectRelease(svc);
    if (kr != KERN_SUCCESS) {
        fprintf(stderr, "IORegistryEntrySetCFProperties(%s) failed: 0x%08x\n", prop, kr);
        return 1;
    }
    printf("%s = %u MHz (%s)\n", prop, mhz, mhz == 0 ? "unlocked" : "fixed");
    return 0;
}

/* ---- 7. Background Daemon E-Core Isolation & Profiles ---- */
#define M1CTL_PROC_FLAG_DARWINBG 0x10000U /* verified in pbi_flags for PRIO_DARWIN_BG */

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
    return strncmp(comm, "mdworker", 8) == 0;
}

/* mode: 1=pin to E-cores (PRIO_DARWIN_BG), 0=restore normal, -1=status */
static int cmd_isolate(int mode) {
    if (mode >= 0 && geteuid() != 0) {
        fprintf(stderr, "error: 'm1ctl isolate %s' requires sudo\n", mode ? "on" : "off");
        return 1;
    }
    int n_est = proc_listallpids(NULL, 0);
    if (n_est <= 0) return 1;
    int cap = n_est + 64;
    pid_t *pids = malloc((size_t)cap * sizeof(pid_t));
    if (!pids) return 1;
    int bytes = proc_listallpids(pids, cap * (int)sizeof(pid_t));
    int count = (bytes > 0) ? (bytes / (int)sizeof(pid_t)) : 0;

    int matched = 0, changed = 0, bg_now = 0;
    for (int i = 0; i < count; i++) {
        if (pids[i] <= 1) continue;
        struct proc_bsdinfo bi = {0};
        if (proc_pidinfo(pids[i], PROC_PIDTBSDINFO, 0, &bi, sizeof(bi)) <= 0) continue;
        if (!is_noisy_daemon(bi.pbi_comm)) continue;
        matched++;
        int is_bg = (bi.pbi_flags & M1CTL_PROC_FLAG_DARWINBG) != 0;
        if (mode < 0) {
            printf("  pid=%-6d %-26s [%s]\n", pids[i], bi.pbi_comm, is_bg ? "BG/E-core" : "normal");
            if (is_bg) bg_now++;
        } else if (mode == 1) {
            if (!is_bg && setpriority(PRIO_DARWIN_PROCESS, pids[i], PRIO_DARWIN_BG) == 0) {
                changed++;
            }
        } else {
            if (is_bg && setpriority(PRIO_DARWIN_PROCESS, pids[i], 0) == 0) {
                changed++;
            }
        }
    }
    free(pids);
    if (mode < 0) {
        printf("Isolate status: %d/%d noisy background daemons pinned to E-cores\n", bg_now, matched);
    } else if (mode == 1) {
        printf("Apple XNU QoS isolate: %d/%d running background daemons pinned to E-cores (PRIO_DARWIN_BG)\n", changed, matched);
    } else {
        printf("Apple XNU QoS isolate: %d/%d background daemons restored to normal\n", changed, matched);
    }
    return 0;
}

static int sysctl_i32_get(const char *name, int *out) {
    size_t sz = sizeof(*out);
    return sysctlbyname(name, out, &sz, NULL, 0);
}

static int sysctl_i32_set(const char *name, int val) {
    int old = 0;
    size_t sz = sizeof(old);
    if (sysctlbyname(name, &old, &sz, &val, sizeof(val)) != 0) {
        perror(name);
        return 1;
    }
    printf("%s: %d -> %d\n", name, old, val);
    return 0;
}

static int cmd_profile_list(void) {
    printf("Available profiles (run with sudo):\n"
           "  default : Apple stock dynamic DVFS (PCPU/ECPU auto, PMP reset, daemons normal, coalesce=1, noidle=0, IOGPU stock)\n"
           "  battery : Max battery saver, sleep-safe (auto DVFS, CLPC sustainable=on + LPM=6W & therm=8W [no turbo], PMP reset, daemons->E-core, coalesce=1, lowpri io throttle=1, noidle=0, IOGPU stock)\n"
           "  medium  : Cool idle + snappy burst, sleep-safe (auto DVFS, PMP reset, daemons->E-core, coalesce=0, noidle=0, IOGPU stock)\n"
           "  high    : Max performance, sleep-safe (PCPU=3204MHz, ECPU=2064MHz, GameMode=on, SOC/DCS=VMAX [auto-extend keepalive + sleep release], daemons->E-core, coalesce=0, noidle=1, IOGPU collector=off & VRAM=6144MB)\n");
    return 0;
}

static int cmd_profile(const char *name) {
    if (geteuid() != 0) {
        fprintf(stderr, "error: 'm1ctl profile %s' requires sudo (run: sudo m1ctl profile %s)\n", name, name);
        return 1;
    }

    int rc = 0;
    if (strcmp(name, "default") == 0) {
        printf("[profile: default]\n");
        pmp_keepalive_stop();
        rc |= cmd_pmgr_fixed_freq("PCPU", 0);
        rc |= cmd_pmgr_fixed_freq("ECPU", 0);
        (void)cmd_clpc_policy("game", "off");
        (void)cmd_clpc_policy("sustainable", "off");
        rc |= cmd_clpc_power_target("therm", "reset");
        rc |= cmd_clpc_power_target("lpm", "reset");
        rc |= pmp_dvfs_reset_internal(1);
        rc |= cmd_isolate(0);
        rc |= sysctl_i32_set("kern.timer.coalescing_enabled", 1);
        rc |= sysctl_i32_set("debug.lowpri_throttle_enabled", 0);
        rc |= sysctl_i32_set("debug.noidle", 0);
        rc |= sysctl_i32_set("iogpu.disable_wired_collector", 0);
        rc |= sysctl_i32_set("iogpu.wired_limit_mb", 0);
    } else if (strcmp(name, "battery") == 0) {
        printf("[profile: battery]\n");
        pmp_keepalive_stop();
        rc |= cmd_pmgr_fixed_freq("PCPU", 0);
        rc |= cmd_pmgr_fixed_freq("ECPU", 0);
        (void)cmd_clpc_policy("game", "off");
        (void)cmd_clpc_policy("sustainable", "on");
        rc |= cmd_clpc_power_target("lpm", "6.0");
        rc |= cmd_clpc_power_target("therm", "8.0");
        rc |= pmp_dvfs_reset_internal(1);
        rc |= cmd_isolate(1);
        rc |= sysctl_i32_set("kern.timer.coalescing_enabled", 1);
        rc |= sysctl_i32_set("debug.lowpri_throttle_enabled", 1);
        rc |= sysctl_i32_set("debug.noidle", 0);
        rc |= sysctl_i32_set("iogpu.disable_wired_collector", 0);
        rc |= sysctl_i32_set("iogpu.wired_limit_mb", 0);
    } else if (strcmp(name, "medium") == 0) {
        printf("[profile: medium]\n");
        pmp_keepalive_stop();
        rc |= cmd_pmgr_fixed_freq("PCPU", 0);
        rc |= cmd_pmgr_fixed_freq("ECPU", 0);
        (void)cmd_clpc_policy("game", "off");
        (void)cmd_clpc_policy("sustainable", "off");
        rc |= cmd_clpc_power_target("therm", "reset");
        rc |= cmd_clpc_power_target("lpm", "reset");
        rc |= pmp_dvfs_reset_internal(1);
        rc |= cmd_isolate(1);
        rc |= sysctl_i32_set("kern.timer.coalescing_enabled", 0);
        rc |= sysctl_i32_set("debug.lowpri_throttle_enabled", 0);
        rc |= sysctl_i32_set("debug.noidle", 0);
        rc |= sysctl_i32_set("iogpu.disable_wired_collector", 0);
        rc |= sysctl_i32_set("iogpu.wired_limit_mb", 0);
    } else if (strcmp(name, "high") == 0) {
        printf("[profile: high]\n");
        rc |= cmd_pmgr_fixed_freq("PCPU", 3204);
        rc |= cmd_pmgr_fixed_freq("ECPU", 2064);
        (void)cmd_clpc_policy("sustainable", "off");
        if (cmd_clpc_policy("game", "on") != 0)
            printf("note: CLPC GameMode skipped (needs reboot with amfi_get_out_of_my_way=1)\n");
        rc |= cmd_clpc_power_target("therm", "reset");
        rc |= cmd_clpc_power_target("lpm", "reset");
        if (pmp_apply_high_vmax() == 0) {
            printf("ApplePMP DVFS: SOC=[2..2] DCS=[2..2] DISP=[0..2] (watchdog=%llus)\n", PMP_HIGH_WATCHDOG_S);
            rc |= pmp_keepalive_start();
        } else {
            rc = 1;
        }
        rc |= cmd_isolate(1);
        rc |= sysctl_i32_set("kern.timer.coalescing_enabled", 0);
        rc |= sysctl_i32_set("debug.lowpri_throttle_enabled", 0);
        rc |= sysctl_i32_set("debug.noidle", 1);
        rc |= sysctl_i32_set("iogpu.disable_wired_collector", 1);
        rc |= sysctl_i32_set("iogpu.wired_limit_mb", 6144);
    } else {
        fprintf(stderr, "unknown profile '%s'\n", name);
        return cmd_profile_list() | 1;
    }
    return rc ? 1 : 0;
}

static int cmd_status(void) {
    int tc = -1, lpt = -1, noidle = -1, gpu_dwc = -1, gpu_wlim = -1;
    sysctl_i32_get("kern.timer.coalescing_enabled", &tc);
    sysctl_i32_get("debug.lowpri_throttle_enabled", &lpt);
    sysctl_i32_get("debug.noidle", &noidle);
    sysctl_i32_get("iogpu.disable_wired_collector", &gpu_dwc);
    sysctl_i32_get("iogpu.wired_limit_mb", &gpu_wlim);
    pid_t kp = pmp_keepalive_get_pid();
    printf("XNU / IOGPU Sysctls:\n"
           "  kern.timer.coalescing_enabled = %d\n"
           "  debug.lowpri_throttle_enabled = %d\n"
           "  debug.noidle                  = %d\n"
           "  iogpu.disable_wired_collector = %d\n"
           "  iogpu.wired_limit_mb          = %d\n"
           "  pmp_sleep_safe_keepalive      = %s",
           tc, lpt, noidle, gpu_dwc, gpu_wlim, kp > 0 ? "active" : "inactive");
    if (kp > 0) printf(" (pid=%d)\n", (int)kp);
    else printf("\n");

    io_service_t clpc = find_service("AppleCLPC");
    if (clpc) {
        const char *keys[3] = { "`pkg-avg-therm-power-target", "`pkg-hip-power-target", "`pkg-low-power-target" };
        printf("AppleCLPC Package Targets:\n");
        for (int i = 0; i < 3; i++) {
            CFStringRef k = CFStringCreateWithCString(kCFAllocatorDefault, keys[i], kCFStringEncodingUTF8);
            CFTypeRef v = IORegistryEntryCreateCFProperty(clpc, k, kCFAllocatorDefault, 0);
            CFRelease(k);
            uint32_t raw = 0;
            if (v && CFGetTypeID(v) == CFNumberGetTypeID()) {
                CFNumberGetValue((CFNumberRef)v, kCFNumberSInt32Type, &raw);
                printf("  %-28s = %.2f W (0x%08x)\n", keys[i], (double)raw / (double)(1U << 24), raw);
            }
            if (v) CFRelease(v);
        }
        IOObjectRelease(clpc);
    }
    if (geteuid() == 0) {
        cmd_clpc_policy("game", "get");
    }
    cmd_pmp_dvfs();
    cmd_smc_sensors();
    return 0;
}

static void usage(void) {
    printf("m1ctl — Apple M1 (T8103) Entitled Power & Performance Controller\n\n"
           "Profiles & isolation (requires sudo for changes):\n"
           "  sudo m1ctl profile <default|battery|medium|high>\n"
           "  m1ctl profile                   (list profile details)\n"
           "  m1ctl isolate status            (check background daemons on E-cores)\n"
           "  sudo m1ctl isolate <on|off>     (pin noisy Apple daemons to E-cores)\n"
           "  sudo m1ctl charge <status|bypass|normal>  (AC bypass charging via AppleSMC CHTE/CH0B)\n"
           "  m1ctl status                    (show live sysctls, CLPC targets, PMP DVFS & temps)\n\n"
           "Read-only telemetry:\n"
           "  m1ctl clpc ver | legend\n"
           "  sudo m1ctl clpc call <getVersionInfo|getStatus|getTopology|getDVFMTable|getPerfDomainInfo|listThreadGroups>\n"
           "  m1ctl pmp dvfs\n"
           "  m1ctl ppm status\n"
           "  m1ctl smc read <4CC> | sensors\n"
           "  m1ctl power [ms]\n\n"
           "Fine-grained controls (bounds-checked):\n"
           "  sudo m1ctl clpc policy <game|sustainable|hip|tasking> <get|on|off>\n"
           "  sudo m1ctl clpc power-target <therm|hip|lpm> <watts|reset>\n"
           "  m1ctl pmp dvfs-set <domain> <min_state> <max_state> [timeout_s]\n"
           "  m1ctl pmp dvfs-reset\n"
           "  m1ctl pmp temp-target <celsius>\n"
           "  sudo m1ctl pmgr fixed-freq <SOC|ECPU|DCS|PCPU|ANE|DISP> <mhz|0>\n");
}

int main(int argc, char **argv) {
    if (argc < 2) { usage(); return 1; }
    if (strcmp(argv[1], "_pmp-keepalive") == 0) {
        return cmd_pmp_keepalive_daemon();
    } else if (strcmp(argv[1], "profile") == 0) {
        return argc >= 3 ? cmd_profile(argv[2]) : cmd_profile_list();
    } else if (strcmp(argv[1], "isolate") == 0) {
        if (argc < 3 || strcmp(argv[2], "status") == 0) return cmd_isolate(-1);
        if (strcmp(argv[2], "on") == 0) return cmd_isolate(1);
        if (strcmp(argv[2], "off") == 0) return cmd_isolate(0);
    } else if (strcmp(argv[1], "charge") == 0) {
        return cmd_charge(argc >= 3 ? argv[2] : "status");
    } else if (strcmp(argv[1], "status") == 0) {
        return cmd_status();
    } else if (strcmp(argv[1], "clpc") == 0 && argc >= 3) {
        if (strcmp(argv[2], "ver") == 0) return cmd_clpc_ver();
        if (strcmp(argv[2], "legend") == 0) return cmd_clpc_legend();
        if (strcmp(argv[2], "call") == 0 && argc >= 4) return cmd_clpc_call(argv[3]);
        if (strcmp(argv[2], "policy") == 0 && argc >= 5) return cmd_clpc_policy(argv[3], argv[4]);
        if (strcmp(argv[2], "power-target") == 0 && argc >= 5) return cmd_clpc_power_target(argv[3], argv[4]);
    } else if (strcmp(argv[1], "pmp") == 0 && argc >= 3) {
        if (strcmp(argv[2], "dvfs") == 0) return cmd_pmp_dvfs();
        if (strcmp(argv[2], "dvfs-set") == 0 && argc >= 6)
            return cmd_pmp_dvfs_set(strtoull(argv[3], NULL, 0), strtoull(argv[4], NULL, 0),
                                    strtoull(argv[5], NULL, 0), argc >= 7 ? strtoull(argv[6], NULL, 0) : PMP_HIGH_WATCHDOG_S);
        if (strcmp(argv[2], "dvfs-reset") == 0) return cmd_pmp_dvfs_reset();
        if (strcmp(argv[2], "temp-target") == 0 && argc >= 4) return cmd_pmp_temp_target(atof(argv[3]));
    } else if (strcmp(argv[1], "ppm") == 0 && argc >= 3) {
        if (strcmp(argv[2], "status") == 0) return cmd_ppm_status();
    } else if (strcmp(argv[1], "smc") == 0 && argc >= 3) {
        if (strcmp(argv[2], "read") == 0 && argc >= 4) return cmd_smc_read(argv[3]);
        if (strcmp(argv[2], "sensors") == 0) return cmd_smc_sensors();
    } else if (strcmp(argv[1], "power") == 0) {
        return cmd_power(argc >= 3 ? atoi(argv[2]) : 500);
    } else if (strcmp(argv[1], "pmgr") == 0 && argc >= 5 && strcmp(argv[2], "fixed-freq") == 0) {
        return cmd_pmgr_fixed_freq(argv[3], (uint32_t)strtoul(argv[4], NULL, 0));
    }
    usage();
    return 1;
}
