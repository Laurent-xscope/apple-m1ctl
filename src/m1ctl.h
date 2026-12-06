#ifndef M1CTL_H
#define M1CTL_H

#include <stdint.h>
#include <sys/types.h>

#define M1CTL_VERSION    "1.8.0"
#define M1CTL_REPO       "Laurent-xscope/apple-m1ctl"
#define M1CTL_TAP_CASK   "laurent-xscope/tap/m1ctl"

/* ---- Global ANSI Color Control ---- */
extern int g_use_color;

#define C_RESET   (g_use_color ? "\033[0m"        : "")
#define C_BOLD    (g_use_color ? "\033[1m"        : "")
#define C_DIM     (g_use_color ? "\033[2m"        : "")
#define C_RED     (g_use_color ? "\033[38;5;203m" : "")
#define C_GREEN   (g_use_color ? "\033[38;5;78m"  : "")
#define C_YELLOW  (g_use_color ? "\033[38;5;221m" : "")
#define C_BLUE    (g_use_color ? "\033[38;5;75m"  : "")
#define C_CYAN    (g_use_color ? "\033[38;5;80m"  : "")
#define C_MAGENTA (g_use_color ? "\033[38;5;177m" : "")
#define C_WHITE   (g_use_color ? "\033[38;5;255m" : "")
#define C_GRAY    (g_use_color ? "\033[38;5;244m" : "")
#define C_BG_SEL  (g_use_color ? "\033[48;5;237m" : "")
#define C_BG_BAR  (g_use_color ? "\033[48;5;235m" : "")

/* ---- Dynamic Silicon Topology & Telemetry Structures ---- */
typedef struct {
    char name[16];
    uint8_t domain_id;
    int is_pcore;
    uint32_t min_mhz;
    uint32_t max_mhz;
    uint32_t cur_fixed_mhz;
    uint32_t freq_count;
    uint32_t freqs_mhz[32];
} M1CpuDomain;

typedef struct {
    int index;
    float actual_rpm;
    float min_rpm;
    float max_rpm;
    float target_rpm;
    int manual_mode;
} M1FanInfo;

typedef struct {
    char name[16];
    uint64_t num_states;
    uint64_t def_min;
    uint64_t def_max;
    char state_names[16][16];
} M1PmpDomain;

typedef struct {
    char key[5];
    int is_mpl;
    int32_t int_val;
    float temp_c;
} M1SmcSensor;

typedef struct {
    char name[48];
    double mw;
} M1PowerRail;

typedef struct {
    /* Environment & Hardware Topology */
    char chip_brand[128];
    char macos_ver[64];
    uint64_t total_ram_mb;
    int has_battery;
    int ac_connected;
    int is_root;
    int amfi_off;

    int cpu_domain_count;
    M1CpuDomain cpu_domains[8];
    uint32_t pcpu_min_mhz;
    uint32_t pcpu_max_mhz;
    uint32_t ecpu_min_mhz;
    uint32_t ecpu_max_mhz;
    uint32_t pcpu_fixed_mhz;
    uint32_t ecpu_fixed_mhz;

    /* XNU / IOGPU / APFS sysctls */
    int timer_coalesce;
    int sched_rt_avoid_cpu0;
    int lowpri_throttle;
    int noidle;
    int suspend_cluster_powerdown;
    int ulock_spin_us;
    int wq_stalled_us;
    int wq_reduce_us;
    int ipc_throttle_be;
    int apfs_oc_dirty;
    int gpu_disable_collector;
    int gpu_wired_limit_mb;
    int gpu_wired_lwm_mb;
    pid_t keepalive_pid;

    /* AGX / GPU Live Stats */
    int gpu_stats_ok;
    int gpu_util_pct;
    double gpu_inuse_mb;
    double gpu_alloc_mb;
    int gpu_pstate_active;     /* -1 if unavailable */

    /* AppleCLPC */
    double clpc_max_pkg_w;
    double clpc_therm_w;
    double clpc_hip_w;
    double clpc_lpm_w;
    int clpc_game_mode;        /* -1 if unknown/unprivileged */
    int clpc_sustainable_mode; /* -1 if unknown/unprivileged */

    /* ApplePMP */
    int pmp_ok;
    uint64_t pmp_ping_ticks;
    uint64_t pmp_num_domains;
    M1PmpDomain pmp_domains[16];

    /* AppleSMC sensors */
    int smc_ok;
    int smc_from_keys_fallback;
    int smc_sensor_count;
    M1SmcSensor smc_sensors[32];
    float max_die_temp_c;
    int thermal_pressure;

    /* Active Cooling Fans */
    int fan_count;
    M1FanInfo fans[4];

    /* AC Charge Bypass */
    int charge_ok;
    int charge_bypass;   /* 1=bypass, 0=normal */
    char charge_key[8];  /* CHTE or CH0B */

    /* Daemon Isolation */
    int isolate_bg;
    int isolate_total;

    /* IOReport + AppleSMC Power */
    int power_ok;
    double pcpu_w;
    double ecpu_w;
    double cpu_w;
    double gpu_w;
    double pkg_w;
    int smc_power_ok;
    double sys_w;        /* AppleSMC PSTR: System Total Power (W) */
    double dcin_w;       /* AppleSMC PDTR: DC-In / Delivery Power (W) */
    int rail_count;
    M1PowerRail rails[48];

    /* ApplePPM */
    int ppm_ok;
    uint32_t ppm_sys_cap[3];
    int32_t ppm_load_mw[2];
    uint32_t ppm_op_mode;
    float ppm_full_frac;

    /* Inferred active profile name */
    char active_profile[32];
    int ultra_active;

    /* Extra Tweaks (stackable alongside any profile) */
    int extra_ui_on;           /* 1=Compositor Turbo (reduceTransparency + SLS shadows/blur/purgeable) */
    int extra_ui_sls_on;       /* 1=SLSSetDebugOptions 0x4000 shadow-off active */
    int extra_net_on;          /* 1=Skywalk rx_agg_tcp_host=0 & tcp.delayed_ack=0 */
    int skywalk_rx_agg_host;
    int tcp_delayed_ack;
    double free_ram_mb;

    /* Update info (non-blocking cached) */
    char latest_version[32];
    int update_available;
} M1TelemetrySnapshot;

/* ---- Core API exported to TUI ---- */
void m1_collect_snapshot(M1TelemetrySnapshot *snap, int power_sample_ms);
int  m1_apply_profile_quiet(const char *name, char *msg_buf, size_t msg_sz);
int  m1_set_charge_quiet(int bypass, char *msg_buf, size_t msg_sz);
int  m1_set_isolate_quiet(int on, char *msg_buf, size_t msg_sz);
int  m1_set_pmgr_freq_quiet(const char *domain, uint32_t mhz, char *msg_buf, size_t msg_sz);
int  m1_set_clpc_policy_quiet(const char *name, int on, char *msg_buf, size_t msg_sz);
int  m1_set_clpc_target_quiet(const char *kind, double watts, int reset, char *msg_buf, size_t msg_sz);
int  m1_set_pmp_temp_quiet(double celsius, char *msg_buf, size_t msg_sz);
int  m1_reset_pmp_dvfs_quiet(char *msg_buf, size_t msg_sz);
int  m1_deepsleep_quiet(int restore_on_wake, char *msg_buf, size_t msg_sz);
int  m1_gpu_purge_quiet(char *msg_buf, size_t msg_sz);
int  m1_set_gpu_pstate_quiet(const char *mode, char *msg_buf, size_t msg_sz);
int  m1_set_fan_quiet(const char *mode_or_rpm, char *msg_buf, size_t msg_sz);
int  m1_set_extra_ui_quiet(int on, char *msg_buf, size_t msg_sz);
int  m1_set_extra_net_quiet(int on, char *msg_buf, size_t msg_sz);
int  m1_extra_purge_quiet(char *msg_buf, size_t msg_sz);
void m1_format_rainbow_phase(const char *text, char *out, size_t out_sz, int bold, int phase);

/* ---- Update Checker & Self-Updater ---- */
int  m1_semver_gt(const char *remote, const char *local);
void m1_read_cached_update(char *out_ver, size_t out_sz, int *out_avail);
void m1_spawn_bg_update_check(void);
int  cmd_update(int check_only);

/* ---- Interactive TUI Entrypoint ---- */
int  cmd_tui(void);

#endif /* M1CTL_H */
