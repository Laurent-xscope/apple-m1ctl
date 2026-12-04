#include "m1ctl.h"

#include <errno.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/time.h>
#include <termios.h>
#include <unistd.h>

/* ---- Terminal State ---- */
static struct termios g_orig_term;
static int g_term_raw = 0;
static volatile sig_atomic_t g_quit = 0;
static volatile sig_atomic_t g_resized = 0;

static void tui_restore_term(void) {
    if (!g_term_raw) return;
    g_term_raw = 0;
    const char *seq = "\033[?25h\033[?1049l\033[0m";
    (void)write(STDOUT_FILENO, seq, strlen(seq));
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &g_orig_term);
}

static int tui_enter_raw(void) {
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) return -1;
    if (tcgetattr(STDIN_FILENO, &g_orig_term) != 0) return -1;
    struct termios raw = g_orig_term;
    raw.c_lflag &= (tcflag_t)~(ECHO | ICANON | IEXTEN);
    raw.c_iflag &= (tcflag_t)~(IXON | ICRNL);
    raw.c_cc[VMIN] = 0;
    raw.c_cc[VTIME] = 0;
    if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw) != 0) return -1;
    g_term_raw = 1;
    atexit(tui_restore_term);
    const char *seq = "\033[?1049h\033[?25l\033[2J\033[H";
    (void)write(STDOUT_FILENO, seq, strlen(seq));
    return 0;
}

static void on_sigint(int sig) {
    (void)sig;
    g_quit = 1;
}

static void on_sigwinch(int sig) {
    (void)sig;
    g_resized = 1;
}

static void get_term_size(int *rows, int *cols) {
    struct winsize ws;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0 && ws.ws_row > 0) {
        *rows = ws.ws_row;
        *cols = ws.ws_col;
    } else {
        *rows = 30;
        *cols = 100;
    }
}

/* ---- Dynamic Frame Buffer (Zero-Flicker Single Write) ---- */
typedef struct {
    char *data;
    size_t len;
    size_t cap;
} FrameBuf;

static void fb_init(FrameBuf *fb) {
    fb->cap = 32768;
    fb->len = 0;
    fb->data = malloc(fb->cap);
    if (fb->data) fb->data[0] = '\0';
}

static void fb_free(FrameBuf *fb) {
    free(fb->data);
    fb->data = NULL;
    fb->len = fb->cap = 0;
}

static void fb_appendf(FrameBuf *fb, const char *fmt, ...) {
    if (!fb->data) return;
    va_list ap;
    va_start(ap, fmt);
    char tmp[1024];
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    if ((size_t)n >= sizeof(tmp)) n = (int)sizeof(tmp) - 1;
    if (fb->len + (size_t)n + 1 > fb->cap) {
        size_t ncap = fb->cap * 2 + (size_t)n + 1024;
        char *nd = realloc(fb->data, ncap);
        if (!nd) return;
        fb->data = nd;
        fb->cap = ncap;
    }
    memcpy(fb->data + fb->len, tmp, (size_t)n);
    fb->len += (size_t)n;
    fb->data[fb->len] = '\0';
}

static void fb_repeat(FrameBuf *fb, const char *s, int count) {
    for (int i = 0; i < count; i++) fb_appendf(fb, "%s", s);
}

static void fb_bar(FrameBuf *fb, double val, double max_val, int width, const char *col) {
    if (max_val <= 0.0) max_val = 1.0;
    double r = val / max_val;
    if (r < 0.0) r = 0.0;
    if (r > 1.0) r = 1.0;
    int filled = (int)(r * width + 0.5);
    fb_appendf(fb, "%s", col);
    fb_repeat(fb, "█", filled);
    fb_appendf(fb, "%s", C_DIM);
    fb_repeat(fb, "░", width - filled);
    fb_appendf(fb, "%s", C_RESET);
}

static const char *tui_temp_col(float c) {
    if (c >= 80.0f) return C_RED;
    if (c >= 65.0f) return C_YELLOW;
    if (c >= 45.0f) return C_CYAN;
    return C_GREEN;
}

static const char *tui_watt_col(double w) {
    if (w >= 12.0) return C_RED;
    if (w >= 6.0) return C_YELLOW;
    return C_CYAN;
}

static void fb_sparkline(FrameBuf *fb, const double *hist, int count, double max_val) {
    static const char *const blocks[8] = { "▁", "▂", "▃", "▄", "▅", "▆", "▇", "█" };
    if (max_val < 1.0) max_val = 1.0;
    for (int i = 0; i < count; i++) {
        double v = hist[i];
        int idx = (int)((v / max_val) * 7.0 + 0.5);
        if (idx < 0) idx = 0;
        if (idx > 7) idx = 7;
        fb_appendf(fb, "%s%s%s", tui_watt_col(v), blocks[idx], C_RESET);
    }
}

/* ---- Key Reading ---- */
enum {
    KEY_NONE = 0,
    KEY_UP = 1000,
    KEY_DOWN,
    KEY_LEFT,
    KEY_RIGHT,
    KEY_ENTER,
    KEY_ESC,
    KEY_TAB
};

static int read_key_timeout(int timeout_ms) {
    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(STDIN_FILENO, &rfds);
    struct timeval tv;
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;

    int sel = select(STDIN_FILENO + 1, &rfds, NULL, NULL, &tv);
    if (sel <= 0) return KEY_NONE;

    unsigned char c = 0;
    if (read(STDIN_FILENO, &c, 1) != 1) return KEY_NONE;
    if (c == '\r' || c == '\n') return KEY_ENTER;
    if (c == '\t') return KEY_TAB;
    if (c == 3) return 'q'; /* Ctrl-C */
    if (c == 27) {
        /* Check if escape sequence follows */
        fd_set efds;
        FD_ZERO(&efds);
        FD_SET(STDIN_FILENO, &efds);
        struct timeval etv = { 0, 25000 };
        if (select(STDIN_FILENO + 1, &efds, NULL, NULL, &etv) > 0) {
            unsigned char seq[2] = {0};
            if (read(STDIN_FILENO, &seq[0], 1) == 1 && seq[0] == '[') {
                if (read(STDIN_FILENO, &seq[1], 1) == 1) {
                    if (seq[1] == 'A') return KEY_UP;
                    if (seq[1] == 'B') return KEY_DOWN;
                    if (seq[1] == 'C') return KEY_RIGHT;
                    if (seq[1] == 'D') return KEY_LEFT;
                }
            }
        }
        return KEY_ESC;
    }
    return (int)c;
}

static uint64_t now_ms(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000ULL + (uint64_t)(tv.tv_usec / 1000ULL);
}

/* ---- TUI State ---- */
#define HIST_LEN 28
#define NUM_DASH_ACTIONS 9
#define NUM_TUNE_ITEMS   7

typedef struct {
    int tab;          /* 0=Dashboard, 1=Power & Sensors, 2=Fine-Tune */
    int dash_sel;
    int tune_sel;

    /* Fine-tune staged values */
    int pcpu_mhz;     /* 0=auto, 600..3204 */
    int ecpu_mhz;     /* 0=auto, 600..2064 */
    int therm_w;      /* 4..255 (255=reset) */
    int lpm_w;        /* 4..255 (255=reset) */
    int game_on;      /* 0/1 */
    int sust_on;      /* 0/1 */
    int pmp_temp_c;   /* 60..105 */

    /* Rolling power sparkline */
    double pkg_hist[HIST_LEN];
    int hist_len;

    /* Toast status message */
    char toast[160];
    int toast_err;
} TuiState;

static void push_hist(TuiState *st, double val) {
    if (st->hist_len < HIST_LEN) {
        st->pkg_hist[st->hist_len++] = val;
    } else {
        memmove(st->pkg_hist, st->pkg_hist + 1, (HIST_LEN - 1) * sizeof(double));
        st->pkg_hist[HIST_LEN - 1] = val;
    }
}

static void sync_tune_from_snap(TuiState *st, const M1TelemetrySnapshot *s) {
    if (s->clpc_therm_w >= 4.0 && s->clpc_therm_w <= 255.0) st->therm_w = (int)(s->clpc_therm_w + 0.5);
    if (s->clpc_lpm_w >= 4.0 && s->clpc_lpm_w <= 255.0) st->lpm_w = (int)(s->clpc_lpm_w + 0.5);
    if (s->clpc_game_mode >= 0) st->game_on = s->clpc_game_mode;
    if (s->clpc_sustainable_mode >= 0) st->sust_on = s->clpc_sustainable_mode;
}

/* ---- Rendering ---- */
static void render_header(FrameBuf *fb, const M1TelemetrySnapshot *s, const TuiState *st, int cols) {
    int line_w = cols > 104 ? 104 : (cols > 20 ? cols - 2 : 20);

    fb_appendf(fb, "\033[H");
    /* Title bar */
    fb_appendf(fb, " %s%s⚡ apple-m1ctl%s %sv%s%s  %s│%s  %s%s%s %s(macOS %s)%s  %s│%s  ",
               C_BOLD, C_CYAN, C_RESET, C_DIM, M1CTL_VERSION, C_RESET,
               C_DIM, C_RESET, C_BOLD, s->chip_brand, C_RESET, C_DIM, s->macos_ver, C_RESET,
               C_DIM, C_RESET);
    fb_appendf(fb, "%s%s%s  %s%s%s\033[K\n",
               s->amfi_off ? C_GREEN : C_YELLOW, s->amfi_off ? "● ENTITLED" : "● ROOT-ONLY", C_RESET,
               s->is_root ? C_GREEN : C_YELLOW, s->is_root ? "● SUDO" : "○ READ-ONLY (press 's' for sudo)", C_RESET);

    /* Update banner if available */
    if (s->update_available) {
        fb_appendf(fb, " %s↑ Update available: v%s → %s%s  %s(press 'u' to update or run: brew upgrade --cask m1ctl)%s\033[K\n",
                   C_YELLOW, M1CTL_VERSION, C_GREEN, s->latest_version, C_DIM, C_RESET);
    }

    /* Tab bar */
    fb_appendf(fb, " ");
    const char *tabs[3] = { "1 Dashboard", "2 Power & Sensors", "3 Fine-Tune" };
    for (int i = 0; i < 3; i++) {
        if (st->tab == i) {
            fb_appendf(fb, "%s%s %s %s  ", C_BG_SEL, C_CYAN, tabs[i], C_RESET);
        } else {
            fb_appendf(fb, "%s %s %s  ", C_DIM, tabs[i], C_RESET);
        }
    }
    fb_appendf(fb, "%s│%s  Profile: %s%s%s\033[K\n", C_DIM, C_RESET, C_MAGENTA, s->active_profile, C_RESET);

    fb_appendf(fb, " %s", C_DIM);
    fb_repeat(fb, "─", line_w);
    fb_appendf(fb, "%s\033[K\n", C_RESET);
}

static const char *mtpl_label(int lvl) {
    switch (lvl) {
        case 0: return "Nominal";
        case 1: return "Moderate";
        case 2: return "Heavy";
        case 3: return "Trapping";
        default: return "Critical";
    }
}

static void render_tab_dashboard(FrameBuf *fb, const M1TelemetrySnapshot *s, const TuiState *st, int cols) {
    int line_w = cols > 104 ? 104 : (cols > 20 ? cols - 2 : 20);

    /* Live Telemetry Summary */
    fb_appendf(fb, " %sLIVE SILICON TELEMETRY%s\033[K\n", C_BOLD, C_RESET);
    fb_appendf(fb, "   SoC      %s%5.2f W%s ", tui_watt_col(s->pkg_w), s->pkg_w, C_RESET);
    fb_bar(fb, s->pkg_w, 20.0, 16, tui_watt_col(s->pkg_w));
    fb_appendf(fb, "   P-Core %s%4.2fW%s · E-Core %s%4.2fW%s · GPU %s%4.2fW%s\033[K\n",
               C_CYAN, s->pcpu_w, C_RESET, C_GREEN, s->ecpu_w, C_RESET, C_MAGENTA, s->gpu_w, C_RESET);

    if (s->smc_power_ok) {
        fb_appendf(fb, "   System   %s%5.2f W%s ", tui_watt_col(s->sys_w), s->sys_w, C_RESET);
        fb_bar(fb, s->sys_w, 30.0, 16, tui_watt_col(s->sys_w));
        fb_appendf(fb, "   DC-In %s%4.2fW%s (SMC) · History: ", C_CYAN, s->dcin_w, C_RESET);
        fb_sparkline(fb, st->pkg_hist, st->hist_len, 22.0);
        fb_appendf(fb, "\033[K\n");
    }

    const char *tp_col = s->thermal_pressure == 0 ? C_GREEN : (s->thermal_pressure == 1 ? C_YELLOW : C_RED);
    fb_appendf(fb, "   Die Peak %s%5.1f °C%s ", tui_temp_col(s->max_die_temp_c), s->max_die_temp_c, C_RESET);
    fb_bar(fb, s->max_die_temp_c, 105.0, 16, tui_temp_col(s->max_die_temp_c));
    fb_appendf(fb, "   Thermal: %s%s (%d)%s", tp_col, mtpl_label(s->thermal_pressure), s->thermal_pressure, C_RESET);
    if (!s->smc_power_ok) {
        fb_appendf(fb, "   History: ");
        fb_sparkline(fb, st->pkg_hist, st->hist_len, 18.0);
    }
    fb_appendf(fb, "\033[K\n\033[K\n");

    /* System & Hardware State Grid */
    fb_appendf(fb, " %sSYSTEM & HARDWARE STATE%s\033[K\n", C_BOLD, C_RESET);
    fb_appendf(fb, "   XNU:      coalesce=%s%d%s  noidle=%s%d%s  lowpri_throttle=%s%d%s   IOGPU: wired=%s%dMB%s  collector=%s%s%s\033[K\n",
               s->timer_coalesce == 0 ? C_MAGENTA : C_CYAN, s->timer_coalesce, C_RESET,
               s->noidle ? C_MAGENTA : C_DIM, s->noidle, C_RESET,
               s->lowpri_throttle ? C_GREEN : C_DIM, s->lowpri_throttle, C_RESET,
               s->gpu_wired_limit_mb > 0 ? C_CYAN : C_DIM, s->gpu_wired_limit_mb, C_RESET,
               s->gpu_disable_collector ? C_MAGENTA : C_DIM, s->gpu_disable_collector ? "OFF" : "ON", C_RESET);

    fb_appendf(fb, "   CLPC:     therm=%s%.1fW%s  lpm=%s%.1fW%s  GameMode=%s%s%s  Sustainable=%s%s%s\033[K\n",
               C_CYAN, s->clpc_therm_w, C_RESET, C_CYAN, s->clpc_lpm_w, C_RESET,
               s->clpc_game_mode > 0 ? C_MAGENTA : C_DIM,
               s->clpc_game_mode < 0 ? "n/a" : (s->clpc_game_mode ? "ON" : "OFF"), C_RESET,
               s->clpc_sustainable_mode > 0 ? C_GREEN : C_DIM,
               s->clpc_sustainable_mode < 0 ? "n/a" : (s->clpc_sustainable_mode ? "ON" : "OFF"), C_RESET);

    fb_appendf(fb, "   ApplePMP: ");
    if (s->pmp_ok) {
        for (uint64_t d = 0; d < s->pmp_num_domains; d++) {
            const M1PmpDomain *dm = &s->pmp_domains[d];
            const char *mn = (dm->def_min < 3 && dm->state_names[dm->def_min][0]) ? dm->state_names[dm->def_min] : "?";
            const char *mx = (dm->def_max < 3 && dm->state_names[dm->def_max][0]) ? dm->state_names[dm->def_max] : "?";
            int vmax = (dm->def_min == 2 && dm->def_max == 2);
            fb_appendf(fb, "%s=%s[%s..%s]%s  ", dm->name, vmax ? C_MAGENTA : C_CYAN, mn, mx, C_RESET);
        }
        fb_appendf(fb, "Keepalive=%s%s%s", s->keepalive_pid > 0 ? C_GREEN : C_DIM,
                   s->keepalive_pid > 0 ? "ACTIVE" : "off", C_RESET);
    } else {
        fb_appendf(fb, "%sunavailable%s", C_DIM, C_RESET);
    }
    fb_appendf(fb, "\033[K\n");

    fb_appendf(fb, "   Charge:   %s%s%s %s(%s)%s   Isolate: %s%d/%d daemons on E-cores%s\033[K\n",
               s->charge_ok ? (s->charge_bypass ? C_YELLOW : C_GREEN) : C_DIM,
               s->charge_ok ? (s->charge_bypass ? "BYPASS (Direct AC)" : "NORMAL") : "n/a (AMFI on)", C_RESET,
               C_DIM, s->charge_ok ? s->charge_key : "-", C_RESET,
               s->isolate_bg > 0 ? C_GREEN : C_DIM, s->isolate_bg, s->isolate_total, C_RESET);

    fb_appendf(fb, " %s", C_DIM);
    fb_repeat(fb, "─", line_w);
    fb_appendf(fb, "%s\033[K\n", C_RESET);

    /* Interactive Action Menu (xkvm style) */
    fb_appendf(fb, " %sQUICK ACTIONS%s  %s(↑/↓ select · Enter apply)%s\033[K\n", C_BOLD, C_RESET, C_DIM, C_RESET);

    char charge_desc[80];
    snprintf(charge_desc, sizeof(charge_desc), "Currently %s — switch to %s",
             s->charge_bypass ? "BYPASS (Direct AC)" : "NORMAL",
             s->charge_bypass ? "NORMAL charging" : "BYPASS (Direct AC)");
    char iso_desc[80];
    snprintf(iso_desc, sizeof(iso_desc), "Currently %d/%d pinned — toggle noisy Apple daemons on E-cores",
             s->isolate_bg, s->isolate_total);

    const char *titles[NUM_DASH_ACTIONS] = {
        "Profile: High Performance",
        "Profile: Medium",
        "Profile: Battery Saver",
        "Profile: Default (Stock Apple)",
        "Toggle AC Charge Bypass",
        "Toggle E-Core Daemon Isolation",
        "Reset ApplePMP Fabric DVFS",
        "Deep Sleep (0W Hibernate)",
        "Check / Install Update"
    };
    const char *descs[NUM_DASH_ACTIONS] = {
        "PCPU 3204 / ECPU 2064 · SOC/DCS VMAX · GameMode · VRAM 6144MB",
        "Auto DVFS · coalesce=0 · daemons->E-core · cool idle + snappy burst",
        "Auto DVFS · sustainable=on · LPM 6W / Therm 8W · lowpri throttle",
        "Restore stock Apple DVFS, CLPC targets, XNU & IOGPU defaults",
        charge_desc,
        iso_desc,
        "Unlock SOC/DCS/DISP back to stock defaults & stop keepalive",
        "Reset to stock, force hibernate=25 now, auto-restore profile on wake",
        "Query GitHub Releases / upgrade via Homebrew Cask"
    };

    for (int i = 0; i < NUM_DASH_ACTIONS; i++) {
        int sel = (st->dash_sel == i);
        if (sel) {
            fb_appendf(fb, "  %s%s▸ %-32s%s %s%s%s\033[K\n",
                       C_BG_SEL, C_CYAN, titles[i], C_RESET, C_WHITE, descs[i], C_RESET);
        } else {
            fb_appendf(fb, "    %-32s %s%s%s\033[K\n", titles[i], C_DIM, descs[i], C_RESET);
        }
    }
}

static void render_tab_telemetry(FrameBuf *fb, const M1TelemetrySnapshot *s, const TuiState *st, int cols) {
    (void)cols;
    fb_appendf(fb, " %sIOReport ENERGY MODEL (Live)%s   Package: %s%.2f W%s  ",
               C_BOLD, C_RESET, tui_watt_col(s->pkg_w), s->pkg_w, C_RESET);
    fb_sparkline(fb, st->pkg_hist, st->hist_len, 18.0);
    fb_appendf(fb, "\033[K\n");

    int shown_rails = s->rail_count > 10 ? 10 : s->rail_count;
    for (int i = 0; i < shown_rails; i++) {
        const char *col = tui_watt_col(s->rails[i].mw / 1000.0);
        fb_appendf(fb, "   %-22s %s%8.2f mW%s  ", s->rails[i].name, col, s->rails[i].mw, C_RESET);
        fb_bar(fb, s->rails[i].mw, 14000.0, 24, col);
        fb_appendf(fb, "\033[K\n");
    }
    if (shown_rails == 0) {
        fb_appendf(fb, "   %s(no IOReport rails sampled)%s\033[K\n", C_DIM, C_RESET);
    }

    fb_appendf(fb, "\033[K\n %sAppleSMC DIE & CHASSIS SENSORS%s\033[K\n", C_BOLD, C_RESET);
    if (s->smc_ok) {
        for (int i = 0; i < s->smc_sensor_count; i += 2) {
            fb_appendf(fb, "   ");
            for (int j = 0; j < 2 && (i + j) < s->smc_sensor_count; j++) {
                const M1SmcSensor *sn = &s->smc_sensors[i + j];
                if (sn->is_mpl) {
                    fb_appendf(fb, "%s%-5s%s %s%5d (mTPL)%s        ",
                               C_BOLD, sn->key, C_RESET, sn->int_val > 0 ? C_RED : C_GREEN, sn->int_val, C_RESET);
                } else {
                    fb_appendf(fb, "%s%-5s%s %s%6.2f °C%s ",
                               C_CYAN, sn->key, C_RESET, tui_temp_col(sn->temp_c), sn->temp_c, C_RESET);
                    fb_bar(fb, sn->temp_c, 105.0, 10, tui_temp_col(sn->temp_c));
                    fb_appendf(fb, "   ");
                }
            }
            fb_appendf(fb, "\033[K\n");
        }
    } else {
        fb_appendf(fb, "   %s(SMC sensors require amfi_get_out_of_my_way=1)%s\033[K\n", C_DIM, C_RESET);
    }

    if (s->ppm_ok) {
        fb_appendf(fb, "\033[K\n %sApplePassthroughPPM CPMS%s\033[K\n", C_BOLD, C_RESET);
        fb_appendf(fb, "   SysCap: %s%u / %u / %u mW%s   SysLoad: %d / %d mW   OpMode: %u   FullFrac: %.2f\033[K\n",
                   C_CYAN, s->ppm_sys_cap[0], s->ppm_sys_cap[1], s->ppm_sys_cap[2], C_RESET,
                   s->ppm_load_mw[0], s->ppm_load_mw[1], s->ppm_op_mode, s->ppm_full_frac);
    }
}

static void render_tab_finetune(FrameBuf *fb, const M1TelemetrySnapshot *s, const TuiState *st, int cols) {
    (void)s;
    (void)cols;
    fb_appendf(fb, " %sFINE-GRAINED HARDWARE CONTROLS%s  %s(↑/↓ select · ←/→ adjust · Enter apply)%s\033[K\n\033[K\n",
               C_BOLD, C_RESET, C_DIM, C_RESET);

    char vals[NUM_TUNE_ITEMS][48];
    if (st->pcpu_mhz == 0) snprintf(vals[0], sizeof(vals[0]), "AUTO (Dynamic DVFS)");
    else snprintf(vals[0], sizeof(vals[0]), "%d MHz (Fixed)", st->pcpu_mhz);

    if (st->ecpu_mhz == 0) snprintf(vals[1], sizeof(vals[1]), "AUTO (Dynamic DVFS)");
    else snprintf(vals[1], sizeof(vals[1]), "%d MHz (Fixed)", st->ecpu_mhz);

    if (st->therm_w >= 255) snprintf(vals[2], sizeof(vals[2]), "255 W (Stock / Reset)");
    else snprintf(vals[2], sizeof(vals[2]), "%d W", st->therm_w);

    if (st->lpm_w >= 255) snprintf(vals[3], sizeof(vals[3]), "255 W (Stock / Reset)");
    else snprintf(vals[3], sizeof(vals[3]), "%d W", st->lpm_w);

    snprintf(vals[4], sizeof(vals[4]), "%s", st->game_on ? "ON" : "OFF");
    snprintf(vals[5], sizeof(vals[5]), "%s", st->sust_on ? "ON" : "OFF");
    snprintf(vals[6], sizeof(vals[6]), "%d °C", st->pmp_temp_c);

    const char *labels[NUM_TUNE_ITEMS] = {
        "ApplePMGR PCPU Fixed Freq",
        "ApplePMGR ECPU Fixed Freq",
        "AppleCLPC Thermal Power Target",
        "AppleCLPC Low-Power Target",
        "AppleCLPC GameMode Policy",
        "AppleCLPC Sustainable Policy",
        "ApplePMP LifetimeServo Temp"
    };
    const char *hints[NUM_TUNE_ITEMS] = {
        "0 = unlock · max 3204 MHz (M1 P-cores)",
        "0 = unlock · max 2064 MHz (M1 E-cores)",
        "Bounds-checked [4..255 W]",
        "Bounds-checked [4..255 W]",
        "Requires sudo + AMFI off",
        "Requires sudo + AMFI off",
        "Bounds-checked [60..105 °C]"
    };

    for (int i = 0; i < NUM_TUNE_ITEMS; i++) {
        int sel = (st->tune_sel == i);
        if (sel) {
            fb_appendf(fb, "  %s%s▸ %-32s ◀ %-22s ▶%s  %s%s%s\033[K\n",
                       C_BG_SEL, C_CYAN, labels[i], vals[i], C_RESET, C_DIM, hints[i], C_RESET);
        } else {
            fb_appendf(fb, "    %-32s   %-22s    %s%s%s\033[K\n",
                       labels[i], vals[i], C_DIM, hints[i], C_RESET);
        }
    }
}

static void render_footer(FrameBuf *fb, const TuiState *st, int cols) {
    int line_w = cols > 104 ? 104 : (cols > 20 ? cols - 2 : 20);
    fb_appendf(fb, "\033[K\n %s", C_DIM);
    fb_repeat(fb, "─", line_w);
    fb_appendf(fb, "%s\033[K\n", C_RESET);

    if (st->toast[0]) {
        fb_appendf(fb, " %s%s %s%s\033[K\n",
                   st->toast_err ? C_YELLOW : C_GREEN,
                   st->toast_err ? "!" : "✓", st->toast, C_RESET);
    } else {
        fb_appendf(fb, " %sReady — all hardware knobs are bounds-checked & 100%% reversible%s\033[K\n", C_DIM, C_RESET);
    }

    fb_appendf(fb, " %s[↑↓/jk]%s Move  %s[Enter]%s Apply  %s[Tab/1-3]%s View  %s[r]%s Refresh  %s[s]%s Sudo  %s[u]%s Update  %s[q]%s Quit\033[K\033[J",
               C_CYAN, C_RESET, C_CYAN, C_RESET, C_CYAN, C_RESET, C_CYAN, C_RESET,
               C_CYAN, C_RESET, C_CYAN, C_RESET, C_CYAN, C_RESET);
}

static void tui_render(const M1TelemetrySnapshot *s, const TuiState *st) {
    int rows = 30, cols = 100;
    get_term_size(&rows, &cols);
    FrameBuf fb;
    fb_init(&fb);
    render_header(&fb, s, st, cols);
    if (st->tab == 0) render_tab_dashboard(&fb, s, st, cols);
    else if (st->tab == 1) render_tab_telemetry(&fb, s, st, cols);
    else render_tab_finetune(&fb, s, st, cols);
    render_footer(&fb, st, cols);
    if (fb.data && fb.len > 0) {
        (void)write(STDOUT_FILENO, fb.data, fb.len);
    }
    fb_free(&fb);
}

/* ---- Relaunch with Sudo ---- */
static void relaunch_with_sudo(void) {
    tui_restore_term();
    const char *lp = getenv("M1CTL_LAUNCHER_PATH");
    char exe[PATH_MAX] = {0};
    if (lp && lp[0]) {
        strncpy(exe, lp, sizeof(exe) - 1);
    } else {
        uint32_t sz = (uint32_t)sizeof(exe);
        if (_NSGetExecutablePath(exe, &sz) != 0) snprintf(exe, sizeof(exe), "m1ctl");
    }
    char *args[4] = { "sudo", exe, "tui", NULL };
    execvp("sudo", args);
    perror("sudo");
    _exit(127);
}

/* ---- Action Handlers ---- */
static void handle_dash_enter(TuiState *st, const M1TelemetrySnapshot *s) {
    int rc = 0;
    switch (st->dash_sel) {
        case 0: rc = m1_apply_profile_quiet("high", st->toast, sizeof(st->toast)); break;
        case 1: rc = m1_apply_profile_quiet("medium", st->toast, sizeof(st->toast)); break;
        case 2: rc = m1_apply_profile_quiet("battery", st->toast, sizeof(st->toast)); break;
        case 3: rc = m1_apply_profile_quiet("default", st->toast, sizeof(st->toast)); break;
        case 4: rc = m1_set_charge_quiet(!s->charge_bypass, st->toast, sizeof(st->toast)); break;
        case 5: rc = m1_set_isolate_quiet(s->isolate_bg == 0, st->toast, sizeof(st->toast)); break;
        case 6: rc = m1_reset_pmp_dvfs_quiet(st->toast, sizeof(st->toast)); break;
        case 7: rc = m1_deepsleep_quiet(1, st->toast, sizeof(st->toast)); break;
        case 8: {
            tui_restore_term();
            printf("\n");
            (void)cmd_update(0);
            printf("\nPress Enter to return to m1ctl TUI...");
            fflush(stdout);
            int ch;
            while ((ch = getchar()) != '\n' && ch != EOF) {}
            (void)tui_enter_raw();
            snprintf(st->toast, sizeof(st->toast), "Update check complete");
            rc = 0;
            break;
        }
        default: break;
    }
    st->toast_err = (rc != 0);
}

static void handle_tune_adjust(TuiState *st, int delta) {
    switch (st->tune_sel) {
        case 0: /* PCPU */
            if (st->pcpu_mhz == 0 && delta > 0) st->pcpu_mhz = 1000;
            else if (st->pcpu_mhz <= 600 && delta < 0) st->pcpu_mhz = 0;
            else {
                st->pcpu_mhz += delta * 200;
                if (st->pcpu_mhz > 3204) st->pcpu_mhz = 3204;
                if (st->pcpu_mhz < 0) st->pcpu_mhz = 0;
            }
            break;
        case 1: /* ECPU */
            if (st->ecpu_mhz == 0 && delta > 0) st->ecpu_mhz = 800;
            else if (st->ecpu_mhz <= 600 && delta < 0) st->ecpu_mhz = 0;
            else {
                st->ecpu_mhz += delta * 200;
                if (st->ecpu_mhz > 2064) st->ecpu_mhz = 2064;
                if (st->ecpu_mhz < 0) st->ecpu_mhz = 0;
            }
            break;
        case 2: /* CLPC therm */
            if (st->therm_w >= 255 && delta < 0) st->therm_w = 20;
            else {
                st->therm_w += delta * 2;
                if (st->therm_w > 30 && delta > 0) st->therm_w = 255;
                if (st->therm_w < 4) st->therm_w = 4;
                if (st->therm_w > 255) st->therm_w = 255;
            }
            break;
        case 3: /* CLPC lpm */
            if (st->lpm_w >= 255 && delta < 0) st->lpm_w = 15;
            else {
                st->lpm_w += delta * 2;
                if (st->lpm_w > 30 && delta > 0) st->lpm_w = 255;
                if (st->lpm_w < 4) st->lpm_w = 4;
                if (st->lpm_w > 255) st->lpm_w = 255;
            }
            break;
        case 4: st->game_on = !st->game_on; break;
        case 5: st->sust_on = !st->sust_on; break;
        case 6:
            st->pmp_temp_c += delta * 2;
            if (st->pmp_temp_c < 60) st->pmp_temp_c = 60;
            if (st->pmp_temp_c > 105) st->pmp_temp_c = 105;
            break;
        default: break;
    }
}

static void handle_tune_enter(TuiState *st) {
    int rc = 0;
    switch (st->tune_sel) {
        case 0: rc = m1_set_pmgr_freq_quiet("PCPU", (uint32_t)st->pcpu_mhz, st->toast, sizeof(st->toast)); break;
        case 1: rc = m1_set_pmgr_freq_quiet("ECPU", (uint32_t)st->ecpu_mhz, st->toast, sizeof(st->toast)); break;
        case 2: rc = m1_set_clpc_target_quiet("therm", (double)st->therm_w, st->therm_w >= 255, st->toast, sizeof(st->toast)); break;
        case 3: rc = m1_set_clpc_target_quiet("lpm", (double)st->lpm_w, st->lpm_w >= 255, st->toast, sizeof(st->toast)); break;
        case 4: rc = m1_set_clpc_policy_quiet("game", st->game_on, st->toast, sizeof(st->toast)); break;
        case 5: rc = m1_set_clpc_policy_quiet("sustainable", st->sust_on, st->toast, sizeof(st->toast)); break;
        case 6: rc = m1_set_pmp_temp_quiet((double)st->pmp_temp_c, st->toast, sizeof(st->toast)); break;
        default: break;
    }
    st->toast_err = (rc != 0);
}

/* ---- Entry Point ---- */
int cmd_tui(void) {
    if (tui_enter_raw() != 0) {
        fprintf(stderr, "m1ctl tui: requires an interactive terminal (TTY)\n");
        return 1;
    }

    signal(SIGINT, on_sigint);
    signal(SIGTERM, on_sigint);
    signal(SIGWINCH, on_sigwinch);

    TuiState st;
    memset(&st, 0, sizeof(st));
    st.therm_w = 255;
    st.lpm_w = 255;
    st.pmp_temp_c = 95;

    M1TelemetrySnapshot snap;
    m1_collect_snapshot(&snap, 120);
    sync_tune_from_snap(&st, &snap);
    push_hist(&st, snap.smc_power_ok ? snap.sys_w : snap.pkg_w);
    uint64_t last_refresh = now_ms();

    tui_render(&snap, &st);

    while (!g_quit) {
        int key = read_key_timeout(120);
        int need_render = 0;
        int force_refresh = 0;

        if (g_resized) {
            g_resized = 0;
            need_render = 1;
        }

        if (key != KEY_NONE) {
            need_render = 1;
            if (key == 'q' || key == 'Q' || key == KEY_ESC) {
                g_quit = 1;
                break;
            } else if (key == KEY_TAB) {
                st.tab = (st.tab + 1) % 3;
            } else if (key == '1') {
                st.tab = 0;
            } else if (key == '2') {
                st.tab = 1;
            } else if (key == '3') {
                st.tab = 2;
            } else if (key == 'r' || key == 'R') {
                force_refresh = 1;
                snprintf(st.toast, sizeof(st.toast), "Telemetry refreshed");
                st.toast_err = 0;
            } else if (key == 's' || key == 'S') {
                if (!snap.is_root) {
                    relaunch_with_sudo();
                } else {
                    snprintf(st.toast, sizeof(st.toast), "Already running with root privileges");
                    st.toast_err = 0;
                }
            } else if (key == 'u' || key == 'U') {
                tui_restore_term();
                printf("\n");
                (void)cmd_update(0);
                printf("\nPress Enter to return to m1ctl TUI...");
                fflush(stdout);
                int ch;
                while ((ch = getchar()) != '\n' && ch != EOF) {}
                (void)tui_enter_raw();
                force_refresh = 1;
            } else if (key == KEY_UP || key == 'k') {
                if (st.tab == 0) st.dash_sel = (st.dash_sel + NUM_DASH_ACTIONS - 1) % NUM_DASH_ACTIONS;
                else if (st.tab == 2) st.tune_sel = (st.tune_sel + NUM_TUNE_ITEMS - 1) % NUM_TUNE_ITEMS;
            } else if (key == KEY_DOWN || key == 'j') {
                if (st.tab == 0) st.dash_sel = (st.dash_sel + 1) % NUM_DASH_ACTIONS;
                else if (st.tab == 2) st.tune_sel = (st.tune_sel + 1) % NUM_TUNE_ITEMS;
            } else if (key == KEY_LEFT || key == '-' || key == 'h') {
                if (st.tab == 2) handle_tune_adjust(&st, -1);
            } else if (key == KEY_RIGHT || key == '+' || key == '=' || key == 'l') {
                if (st.tab == 2) handle_tune_adjust(&st, 1);
            } else if (key == KEY_ENTER || key == ' ') {
                if (st.tab == 0) {
                    handle_dash_enter(&st, &snap);
                    force_refresh = 1;
                } else if (st.tab == 2) {
                    handle_tune_enter(&st);
                    force_refresh = 1;
                }
            }
        }

        uint64_t now = now_ms();
        if (force_refresh || (now - last_refresh >= 1200)) {
            m1_collect_snapshot(&snap, 120);
            push_hist(&st, snap.smc_power_ok ? snap.sys_w : snap.pkg_w);
            last_refresh = now_ms();
            need_render = 1;
        }

        if (need_render && !g_quit) {
            tui_render(&snap, &st);
        }
    }

    tui_restore_term();
    return 0;
}
