#ifndef M1CTL_H
#define M1CTL_H

#include <stdint.h>
#include <sys/types.h>

#define M1CTL_VERSION    "1.5.0"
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

/* ---- Live Telemetry Snapshot (shared between CLI & TUI) ---- */
typedef struct {
    char name[16];
    uint64_t num_states;
    uint64_t def_min;
    uint64_t def_max;
    char state_names[4][12];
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
    /* Environment */
    char chip_brand[128];
    char macos_ver[64];
    int is_root;
    int amfi_off;

    /* XNU / IOGPU sysctls */
    int timer_coalesce;
    int lowpri_throttle;
    int noidle;
    int gpu_disable_collector;
    int gpu_wired_limit_mb;
    pid_t keepalive_pid;

    /* AppleCLPC */
    double clpc_therm_w;
    double clpc_hip_w;
    double clpc_lpm_w;
    int clpc_game_mode;        /* -1 if unknown/unprivileged */
    int clpc_sustainable_mode; /* -1 if unknown/unprivileged */

    /* ApplePMP */
    int pmp_ok;
    uint64_t pmp_ping_ticks;
    uint64_t pmp_num_domains;
    M1PmpDomain pmp_domains[4];

    /* AppleSMC sensors */
    int smc_ok;
    int smc_sensor_count;
    M1SmcSensor smc_sensors[16];
    float max_die_temp_c;
    int thermal_pressure;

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
    M1PowerRail rails[24];

    /* ApplePPM */
    int ppm_ok;
    uint32_t ppm_sys_cap[3];
    int32_t ppm_load_mw[2];
    uint32_t ppm_op_mode;
    float ppm_full_frac;

    /* Inferred active profile name */
    char active_profile[32];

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

/* ---- Update Checker & Self-Updater ---- */
int  m1_semver_gt(const char *remote, const char *local);
void m1_read_cached_update(char *out_ver, size_t out_sz, int *out_avail);
void m1_spawn_bg_update_check(void);
int  cmd_update(int check_only);

/* ---- Interactive TUI Entrypoint ---- */
int  cmd_tui(void);

#endif /* M1CTL_H */
