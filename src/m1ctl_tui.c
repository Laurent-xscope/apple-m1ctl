/*
 * m1ctl_tui.c — Live Interactive Terminal Dashboard for Apple Silicon Power & Thermal Tuning
 * Zero external dependencies: pure ANSI/VT100 + termios + poll + clock_gettime_nsec_np.
 */

#include <errno.h>
#include <mach-o/dyld.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include "m1ctl.h"

/* ---- Key Codes ---- */
enum {
    KEY_NONE = 0,
    KEY_UP = 1000,
    KEY_DOWN,
    KEY_LEFT,
    KEY_RIGHT,
    KEY_ENTER,
    KEY_TAB,
    KEY_ESC
};

/* ---- Dynamic Frame Buffer (Flicker-free single write) ---- */
typedef struct {
    char *buf;
    size_t len;
    size_t cap;
} FrameBuf;

static void fb_init(FrameBuf *fb) {
    fb->cap = 32768;
    fb->buf = (char *)malloc(fb->cap);
    fb->len = 0;
}

static void fb_free(FrameBuf *fb) {
    free(fb->buf);
    fb->buf = NULL;
    fb->len = 0;
    fb->cap = 0;
}

static void fb_append(FrameBuf *fb, const char *s, size_t n) {
    if (!fb->buf || n == 0) return;
    if (fb->len + n + 1 >= fb->cap) {
        size_t ncap = fb->cap * 2;
        while (fb->len + n + 1 >= ncap) ncap *= 2;
        char *nb = (char *)realloc(fb->buf, ncap);
        if (!nb) return;
        fb->buf = nb;
        fb->cap = ncap;
    }
    memcpy(fb->buf + fb->len, s, n);
    fb->len += n;
    fb->buf[fb->len] = '\0';
}

static void fb_printf(FrameBuf *fb, const char *fmt, ...) {
    char tmp[4096];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n > 0) {
        if ((size_t)n >= sizeof(tmp)) n = (int)sizeof(tmp) - 1;
        fb_append(fb, tmp, (size_t)n);
    }
}

/* ---- Monotonic Millisecond Clock ---- */
static uint64_t now_ms(void) {
    return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000000ULL;
}

/* ---- Terminal Raw Mode & Signal Handling ---- */
static struct termios g_orig_termios;
static int g_raw_active = 0;
static int g_atexit_registered = 0;
static volatile sig_atomic_t g_running = 1;
static volatile sig_atomic_t g_need_resize = 0;
static volatile sig_atomic_t g_need_redraw = 0;

static void restore_terminal(void) {
    if (g_raw_active) {
        const char *seq = "\033[?25h\033[?1049l\033[0m";
        ssize_t unused = write(STDOUT_FILENO, seq, strlen(seq));
        (void)unused;
        tcsetattr(STDIN_FILENO, TCSAFLUSH, &g_orig_termios);
        g_raw_active = 0;
    }
}

static void enter_raw_mode(void) {
    if (g_raw_active) return;
    if (tcgetattr(STDIN_FILENO, &g_orig_termios) != 0) return;
    if (!g_atexit_registered) {
        atexit(restore_terminal);
        g_atexit_registered = 1;
    }
    struct termios raw = g_orig_termios;
    raw.c_iflag &= (tcflag_t)~(BRKINT | ICRNL | INPCK | ISTRIP | IXON);
    raw.c_oflag &= (tcflag_t)~(OPOST);
    raw.c_cflag |= (CS8);
    raw.c_lflag &= (tcflag_t)~(ECHO | ICANON | IEXTEN | ISIG);
    raw.c_cc[VMIN] = 0;
    raw.c_cc[VTIME] = 0;
    if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw) == 0) {
        g_raw_active = 1;
        const char *seq = "\033[?1049h\033[?25l\033[2J\033[H";
        ssize_t unused = write(STDOUT_FILENO, seq, strlen(seq));
        (void)unused;
    }
}

static void on_term_signal(int sig) {
    (void)sig;
    g_running = 0;
}

static void on_winch_signal(int sig) {
    (void)sig;
    g_need_resize = 1;
}

static void on_tstp_signal(int sig) {
    (void)sig;
    restore_terminal();
    signal(SIGTSTP, SIG_DFL);
    raise(SIGTSTP);
}

static void on_cont_signal(int sig) {
    (void)sig;
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_tstp_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTSTP, &sa, NULL);
    enter_raw_mode();
    g_need_redraw = 1;
}

static void install_signals(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0; /* No SA_RESTART so poll() wakes promptly */

    sa.sa_handler = on_term_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    sigaction(SIGQUIT, &sa, NULL);

    sa.sa_handler = on_winch_signal;
    sigaction(SIGWINCH, &sa, NULL);

    sa.sa_handler = on_tstp_signal;
    sigaction(SIGTSTP, &sa, NULL);

    sa.sa_handler = on_cont_signal;
    sigaction(SIGCONT, &sa, NULL);
}

static void get_term_size(int *rows, int *cols) {
    struct winsize ws;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0 && ws.ws_row > 0) {
        *cols = ws.ws_col;
        *rows = ws.ws_row;
    } else {
        *cols = 90;
        *rows = 30;
    }
}

/* Returns KEY_* or ASCII char, or -1 on EOF/hangup */
static int read_key_timeout(int timeout_ms) {
    struct pollfd pfd = { .fd = STDIN_FILENO, .events = POLLIN, .revents = 0 };
    int rc = poll(&pfd, 1, timeout_ms);
    if (rc <= 0) return KEY_NONE;
    if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) return -1;

    unsigned char c = 0;
    ssize_t n = read(STDIN_FILENO, &c, 1);
    if (n == 0) return -1;
    if (n < 0) return KEY_NONE;

    if (c == '\r' || c == '\n') return KEY_ENTER;
    if (c == '\t') return KEY_TAB;
    if (c == 3) { g_running = 0; return KEY_NONE; } /* Ctrl-C */
    if (c == 27) {
        struct pollfd p2 = { .fd = STDIN_FILENO, .events = POLLIN, .revents = 0 };
        if (poll(&p2, 1, 25) <= 0) return KEY_ESC;
        unsigned char b1 = 0;
        if (read(STDIN_FILENO, &b1, 1) != 1) return KEY_ESC;
        if (b1 == '[') {
            unsigned char first_param = 0;
            unsigned char final_b = 0;
            while (poll(&p2, 1, 25) > 0) {
                unsigned char ch = 0;
                if (read(STDIN_FILENO, &ch, 1) != 1) break;
                if (ch >= 0x40 && ch <= 0x7e) {
                    final_b = ch;
                    break;
                }
                if (!first_param) first_param = ch;
            }
            if (final_b == 'A') return KEY_UP;
            if (final_b == 'B') return KEY_DOWN;
            if (final_b == 'C') return KEY_RIGHT;
            if (final_b == 'D') return KEY_LEFT;
            if (final_b == 'Z') return KEY_TAB;
            (void)first_param;
        } else if (b1 == 'O') {
            unsigned char b2 = 0;
            if (poll(&p2, 1, 25) > 0 && read(STDIN_FILENO, &b2, 1) == 1) {
                if (b2 == 'A') return KEY_UP;
                if (b2 == 'B') return KEY_DOWN;
                if (b2 == 'C') return KEY_RIGHT;
                if (b2 == 'D') return KEY_LEFT;
            }
        }
        return KEY_ESC;
    }
    return (int)c;
}

/* ---- TUI Control Model ---- */
typedef enum {
    TAB_DASHBOARD = 0,
    TAB_SENSORS,
    TAB_POWER,
    TAB_DOMAINS,
    TAB_COUNT
} TuiTab;

enum {
    ACT_PROF_ULTRA = 0,
    ACT_PROF_HIGH,
    ACT_PROF_MED,
    ACT_PROF_DEF,
    ACT_PROF_BAT,
    ACT_EXTRA_UI,
    ACT_EXTRA_NET,
    ACT_EXTRA_PURGE,
    ACT_CHARGE,
    ACT_ISOLATE,
    ACT_PCPU_FREQ,
    ACT_ECPU_FREQ,
    ACT_GPU_PURGE,
    ACT_CLPC_GAME,
    ACT_CLPC_SUSTAIN,
    ACT_CLPC_THERM,
    ACT_CLPC_HIP,
    ACT_CLPC_LPM,
    ACT_PMP_TEMP,
    ACT_PMP_RESET,
    ACT_DEEPSLEEP,
    ACT_COUNT
};

typedef struct {
    TuiTab tab;
    int selected;
    int scroll_top;
    int paused;
    int show_help;
    int rainbow_phase;
    int pcpu_mhz;     /* 0 = Auto */
    int ecpu_mhz;     /* 0 = Auto */
    int last_hw_pcpu;
    int last_hw_ecpu;
    int has_synced_cpu;
    int therm_w;      /* 255 = unlimited */
    int hip_w;        /* 255 = unlimited */
    int lpm_w;        /* 255 = off */
    double pmp_temp_c;
    char status_msg[192];
    int status_err;
    uint64_t status_expire_ms;
    int last_rows;
    int last_cols;
} TuiState;

static void set_toast(TuiState *st, int err, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(st->status_msg, sizeof(st->status_msg), fmt, ap);
    va_end(ap);
    st->status_err = err;
    st->status_expire_ms = now_ms() + 4500;
}

static void sync_state_from_snap(TuiState *st, const M1TelemetrySnapshot *s) {
    if (!st->has_synced_cpu || (int)s->pcpu_fixed_mhz != st->last_hw_pcpu) {
        st->pcpu_mhz = (int)s->pcpu_fixed_mhz;
        st->last_hw_pcpu = (int)s->pcpu_fixed_mhz;
    }
    if (!st->has_synced_cpu || (int)s->ecpu_fixed_mhz != st->last_hw_ecpu) {
        st->ecpu_mhz = (int)s->ecpu_fixed_mhz;
        st->last_hw_ecpu = (int)s->ecpu_fixed_mhz;
    }
    st->has_synced_cpu = 1;

    if (s->clpc_therm_w >= 0.0) {
        st->therm_w = (s->clpc_therm_w >= 250.0) ? 255 : (int)llround(s->clpc_therm_w);
    }
    if (s->clpc_hip_w >= 0.0) {
        st->hip_w = (s->clpc_hip_w >= 250.0) ? 255 : (int)llround(s->clpc_hip_w);
    }
    if (s->clpc_lpm_w >= 0.0) {
        st->lpm_w = (s->clpc_lpm_w >= 250.0) ? 255 : (int)llround(s->clpc_lpm_w);
    }
}

/* ---- Visual Helpers ---- */
static void make_bar(char *out, size_t sz, double frac, int width) {
    if (frac < 0.0) frac = 0.0;
    if (frac > 1.0) frac = 1.0;
    int filled = (int)(frac * width + 0.5);
    size_t pos = 0;
    for (int i = 0; i < width && pos + 4 < sz; i++) {
        const char *ch = (i < filled) ? "\xe2\x96\x88" : "\xe2\x96\x91"; /* █ / ░ */
        size_t l = strlen(ch);
        memcpy(out + pos, ch, l);
        pos += l;
    }
    out[pos] = '\0';
}

static const char *temp_color(float c) {
    if (c >= 85.0f) return C_RED;
    if (c >= 70.0f) return C_YELLOW;
    return C_GREEN;
}

/* ---- Render Top Chrome ---- */
static void render_header(FrameBuf *fb, const M1TelemetrySnapshot *s, const TuiState *st, int cols) {
    fb_printf(fb, "\033[H");
    fb_printf(fb, "%s%s%s  m1ctl v%s %s\xe2\x80\x94%s %s",
              C_BG_BAR, C_BOLD, C_CYAN, M1CTL_VERSION, C_GRAY, C_WHITE, s->chip_brand);
    if (s->total_ram_mb > 0) {
        fb_printf(fb, " %s(%lluGB)%s", C_GRAY, (unsigned long long)(s->total_ram_mb / 1024), C_WHITE);
    }
    fb_printf(fb, " %s[%s%s%s]%s",
              C_GRAY, s->is_root ? C_GREEN : C_YELLOW,
              s->is_root ? "ROOT" : "READ-ONLY", C_GRAY, C_RESET);

    if (strcasecmp(s->active_profile, "ULTRA") == 0) {
        char rbuf[256];
        m1_format_rainbow_phase("ULTRA", rbuf, sizeof(rbuf), 1, st->rainbow_phase);
        fb_printf(fb, "  Profile:%s", rbuf);
    } else {
        const char *prof_col = C_CYAN;
        if (strcasecmp(s->active_profile, "HIGH") == 0) prof_col = C_RED;
        else if (strcasecmp(s->active_profile, "MEDIUM") == 0) prof_col = C_YELLOW;
        else if (strcasecmp(s->active_profile, "BATTERY") == 0) prof_col = C_GREEN;
        fb_printf(fb, "  Profile:%s%s%s", prof_col, s->active_profile, C_RESET);
    }
    if (s->extra_ui_on || s->extra_net_on) {
        const char *ex_tag = (s->extra_ui_on && s->extra_net_on) ? "UI+NET"
                           : (s->extra_ui_on ? "UI" : "NET");
        fb_printf(fb, "  %sExtra:%s%s[%s]%s", C_CYAN, C_BOLD, C_GREEN, ex_tag, C_RESET);
    }
    if (s->update_available && s->latest_version[0]) {
        fb_printf(fb, "  %s%s[v%s avail: u]%s", C_BOLD, C_YELLOW, s->latest_version, C_RESET);
    }
    fb_printf(fb, "\033[K\r\n");

    const char *tabs[TAB_COUNT] = {
        "1:Dashboard", "2:Sensors", "3:Power Rails", "4:PMP & Sysctls"
    };
    fb_printf(fb, " ");
    for (int i = 0; i < TAB_COUNT; i++) {
        if (i == (int)st->tab) {
            fb_printf(fb, "%s%s[%s]%s ", C_BOLD, C_CYAN, tabs[i], C_RESET);
        } else {
            fb_printf(fb, "%s %s %s ", C_GRAY, tabs[i], C_RESET);
        }
    }
    if (st->paused) fb_printf(fb, " %s[PAUSED]%s", C_YELLOW, C_RESET);
    fb_printf(fb, "\033[K\r\n");

    fb_printf(fb, "%s", C_GRAY);
    int line_w = cols > 120 ? 120 : cols;
    for (int i = 0; i < line_w; i++) fb_append(fb, "\xe2\x94\x80", 3);
    fb_printf(fb, "%s\033[K\r\n", C_RESET);
}

/* ---- Render Footer ---- */
static void render_footer(FrameBuf *fb, const M1TelemetrySnapshot *s, const TuiState *st, int rows) {
    fb_printf(fb, "\033[%d;1H", rows - 1);
    if (st->status_msg[0] && now_ms() < st->status_expire_ms) {
        fb_printf(fb, " %s%s%s\033[K\r\n",
                  st->status_err ? C_RED : C_GREEN, st->status_msg, C_RESET);
    } else if (!s->is_root) {
        fb_printf(fb, " %sRead-only mode. Press 's' to elevate with sudo for live tuning.%s\033[K\r\n",
                  C_YELLOW, C_RESET);
    } else {
        fb_printf(fb, " %sLive root mode: changes apply immediately to AppleSMC / AppleCLPC / ApplePMGR / AGX.%s\033[K\r\n",
                  C_GRAY, C_RESET);
    }
    fb_printf(fb, "%s%s [\xe2\x86\x91\xe2\x86\x93/jk] Select  [\xe2\x86\x90\xe2\x86\x92/hl] Adjust  [Enter/Space] Apply  [1-4/Tab] View  [p] Pause  [?] Help  [q] Quit%s\033[K",
              C_BG_BAR, C_WHITE, C_RESET);
}

/* ---- Tab 1: Interactive Dashboard ---- */
static void render_dashboard(FrameBuf *fb, const M1TelemetrySnapshot *s, TuiState *st, int rows) {
    double pkg_max = (s->clpc_max_pkg_w > 5.0) ? s->clpc_max_pkg_w : 30.0;
    char pkg_bar[96], therm_bar[96], cpu_bar[96], gpu_bar[96];
    make_bar(pkg_bar, sizeof(pkg_bar), s->pkg_w / pkg_max, 18);
    make_bar(cpu_bar, sizeof(cpu_bar), s->cpu_w / pkg_max, 14);
    make_bar(gpu_bar, sizeof(gpu_bar), s->gpu_w / pkg_max, 14);
    make_bar(therm_bar, sizeof(therm_bar), s->max_die_temp_c / 105.0, 18);

    fb_printf(fb, " %s%sLIVE TELEMETRY%s                                        %s%sENVIRONMENT & DAEMONS%s\033[K\r\n",
              C_BOLD, C_CYAN, C_RESET, C_BOLD, C_CYAN, C_RESET);

    fb_printf(fb, "   Pkg Power : %s%s%-5.2f W%s %s%s%s   ",
              C_BOLD, C_WHITE, s->pkg_w, C_RESET, C_CYAN, pkg_bar, C_RESET);
    if (s->smc_power_ok) {
        fb_printf(fb, "Sys/DC: %s%.1fW / %.1fW%s   ", C_WHITE, s->sys_w, s->dcin_w, C_RESET);
    } else {
        fb_printf(fb, "Kernel: %smacOS %-8s%s ", C_WHITE, s->macos_ver, C_RESET);
    }
    fb_printf(fb, "Keepalive: %s%s%s",
              s->keepalive_pid > 0 ? C_GREEN : C_GRAY,
              s->keepalive_pid > 0 ? "ACTIVE" : "OFF   ", C_RESET);
    if (s->keepalive_pid > 0) fb_printf(fb, " (%d)", s->keepalive_pid);
    fb_printf(fb, "\033[K\r\n");

    fb_printf(fb, "   CPU / GPU : %s%.2fW%s %s%s%s  GPU %s%.2fW%s %s%s%s  ",
              C_GREEN, s->cpu_w, C_RESET, C_GREEN, cpu_bar, C_RESET,
              C_MAGENTA, s->gpu_w, C_RESET, C_MAGENTA, gpu_bar, C_RESET);
    fb_printf(fb, "Isolate  : %s%s%s (%d/%d)\033[K\r\n",
              s->isolate_bg > 0 ? C_YELLOW : C_GREEN,
              s->isolate_bg > 0 ? "THROTTLED" : "DEFAULT  ", C_RESET,
              s->isolate_bg, s->isolate_total);

    const char *tcol = temp_color(s->max_die_temp_c);
    fb_printf(fb, "   Max Die T : %s%5.1f C%s %s%s%s  Press:%s%d%s   ",
              tcol, s->max_die_temp_c, C_RESET, tcol, therm_bar, C_RESET,
              s->thermal_pressure == 0 ? C_GREEN : C_RED, s->thermal_pressure, C_RESET);
    if (s->has_battery) {
        const char *ac_str = !s->ac_connected ? "ON BATTERY"
                           : (s->charge_bypass ? "BYPASSED (AC)" : "NORMAL (AC)");
        const char *ac_col = !s->ac_connected ? C_YELLOW
                           : (s->charge_bypass ? C_YELLOW : C_GREEN);
        fb_printf(fb, "AC Charge: %s%s%s", ac_col, ac_str, C_RESET);
    } else {
        fb_printf(fb, "Power    : %sDESKTOP AC%s", C_CYAN, C_RESET);
    }
    fb_printf(fb, "\033[K\r\n");

    fb_printf(fb, "   GPU / Fan : ");
    if (s->gpu_stats_ok) {
        fb_printf(fb, "%s%d%% util%s VRAM %s%.0f/%.0fMB%s",
                  C_CYAN, s->gpu_util_pct, C_RESET,
                  C_WHITE, s->gpu_inuse_mb, s->gpu_alloc_mb, C_RESET);
    } else {
        fb_printf(fb, "%sGPU stats N/A%s", C_GRAY, C_RESET);
    }
    if (s->fan_count > 0) {
        fb_printf(fb, "  Fan0:%s%.0f RPM%s", C_CYAN, s->fans[0].actual_rpm, C_RESET);
    } else {
        fb_printf(fb, "  %sFanless%s", C_GRAY, C_RESET);
    }
    fb_printf(fb, "   CLPC Limits: %sT=%.0f H=%.0f L=%.0f%s\033[K\r\n",
              C_WHITE, s->clpc_therm_w, s->clpc_hip_w, s->clpc_lpm_w, C_RESET);

    fb_printf(fb, "\033[K\r\n");

    typedef struct {
        int id;
        const char *section;
        const char *label;
        char val[64];
    } DashItem;
    DashItem items[ACT_COUNT];

    int n = 0;
    items[n].id = ACT_PROF_ULTRA;   items[n].section = "PROFILES";  items[n].label = "Profile: Ultra (Max Burst + 105C + AC Lock)";
    snprintf(items[n].val, 64, "%s",
             strcasecmp(s->active_profile, "ultra") == 0 ? "[ACTIVE]"
             : (s->ac_connected ? "Apply" : "[AC REQUIRED]"));
    n++;

    items[n].id = ACT_PROF_HIGH;    items[n].section = NULL;        items[n].label = "Profile: High (Max Clocks + Keepalive + AGX)";
    snprintf(items[n].val, 64, "%s", strcasecmp(s->active_profile, "high") == 0 ? "[ACTIVE]" : "Apply"); n++;

    items[n].id = ACT_PROF_MED;     items[n].section = NULL;        items[n].label = "Profile: Medium (Balanced Perf + Low-Jitter)";
    snprintf(items[n].val, 64, "%s", strcasecmp(s->active_profile, "medium") == 0 ? "[ACTIVE]" : "Apply"); n++;

    items[n].id = ACT_PROF_DEF;     items[n].section = NULL;        items[n].label = "Profile: Default (Restore macOS Defaults)";
    snprintf(items[n].val, 64, "%s", strcasecmp(s->active_profile, "default") == 0 ? "[ACTIVE]" : "Apply"); n++;

    items[n].id = ACT_PROF_BAT;     items[n].section = NULL;        items[n].label = "Profile: Battery (Eco + Power Saver)";
    snprintf(items[n].val, 64, "%s", strcasecmp(s->active_profile, "battery") == 0 ? "[ACTIVE]" : "Apply"); n++;

    items[n].id = ACT_EXTRA_UI;     items[n].section = "EXTRA TWEAKS"; items[n].label = "Extra: Compositor Turbo (No Blur/Shadows)";
    snprintf(items[n].val, 64, "%s", s->extra_ui_on ? "< ON >" : "< OFF >"); n++;

    items[n].id = ACT_EXTRA_NET;    items[n].section = NULL;           items[n].label = "Extra: Low-Latency Net (Skywalk + TCP)";
    snprintf(items[n].val, 64, "%s", s->extra_net_on ? "< ON >" : "< OFF >"); n++;

    items[n].id = ACT_EXTRA_PURGE;  items[n].section = NULL;           items[n].label = "Extra: Purge RAM & Idle VRAM";
    snprintf(items[n].val, 64, "Execute"); n++;

    if (s->has_battery) {
        items[n].id = ACT_CHARGE;   items[n].section = "POWER & DAEMONS"; items[n].label = "AC Charge Bypass (Run Direct on Adapter)";
        snprintf(items[n].val, 64, "%s", s->charge_bypass ? "< ON (Bypass) >" : "< OFF (Normal) >"); n++;
    }

    items[n].id = ACT_ISOLATE;      items[n].section = s->has_battery ? NULL : "POWER & DAEMONS";
    items[n].label = "Background Daemon Isolation (taskpolicy)";
    snprintf(items[n].val, 64, "%s", s->isolate_bg > 0 ? "< ON (Throttled) >" : "< OFF (Normal) >"); n++;

    items[n].id = ACT_PCPU_FREQ;    items[n].section = "CLOCKS & GPU"; items[n].label = "P-CPU Fixed Clock (ApplePMGR)";
    if (st->pcpu_mhz == 0) snprintf(items[n].val, 64, "< Auto (0) >");
    else snprintf(items[n].val, 64, "< %d MHz >", st->pcpu_mhz);
    n++;

    items[n].id = ACT_ECPU_FREQ;    items[n].section = NULL;        items[n].label = "E-CPU Fixed Clock (ApplePMGR)";
    if (st->ecpu_mhz == 0) snprintf(items[n].val, 64, "< Auto (0) >");
    else snprintf(items[n].val, 64, "< %d MHz >", st->ecpu_mhz);
    n++;

    items[n].id = ACT_GPU_PURGE;    items[n].section = NULL;        items[n].label = "GPU Purge Idle VRAM (IOGPU)";
    snprintf(items[n].val, 64, "Execute"); n++;

    items[n].id = ACT_CLPC_GAME;    items[n].section = "CLPC & PMP"; items[n].label = "CLPC Game Mode";
    snprintf(items[n].val, 64, "%s", s->clpc_game_mode == 1 ? "< ON >" : (s->clpc_game_mode == 0 ? "< OFF >" : "< ? >")); n++;

    items[n].id = ACT_CLPC_SUSTAIN; items[n].section = NULL;        items[n].label = "CLPC Sustainable Mode";
    snprintf(items[n].val, 64, "%s", s->clpc_sustainable_mode == 1 ? "< ON >" : (s->clpc_sustainable_mode == 0 ? "< OFF >" : "< ? >")); n++;

    items[n].id = ACT_CLPC_THERM;   items[n].section = NULL;        items[n].label = "CLPC Thermal Power Limit";
    if (st->therm_w >= 255) snprintf(items[n].val, 64, "< 255 W (Unlim) >");
    else snprintf(items[n].val, 64, "< %d W >", st->therm_w);
    n++;

    items[n].id = ACT_CLPC_HIP;     items[n].section = NULL;        items[n].label = "CLPC High-Power Target";
    if (st->hip_w >= 255) snprintf(items[n].val, 64, "< 255 W (Unlim) >");
    else snprintf(items[n].val, 64, "< %d W >", st->hip_w);
    n++;

    items[n].id = ACT_CLPC_LPM;     items[n].section = NULL;        items[n].label = "CLPC Low-Power Mode Target";
    if (st->lpm_w >= 255) snprintf(items[n].val, 64, "< 255 W (Off) >");
    else snprintf(items[n].val, 64, "< %d W >", st->lpm_w);
    n++;

    items[n].id = ACT_PMP_TEMP;     items[n].section = NULL;        items[n].label = "PMP Thermal Ceiling Target";
    snprintf(items[n].val, 64, "< %.0f C >", st->pmp_temp_c); n++;

    items[n].id = ACT_PMP_RESET;    items[n].section = NULL;        items[n].label = "PMP Reset DVFS Floor/Ceiling";
    snprintf(items[n].val, 64, "Execute"); n++;

    items[n].id = ACT_DEEPSLEEP;    items[n].section = NULL;        items[n].label = "DeepSleep (Clamshell/Idle Power-Save)";
    snprintf(items[n].val, 64, "Execute"); n++;

    if (n > 0) {
        if (st->selected < 0) st->selected = 0;
        if (st->selected >= n) st->selected = n - 1;
    }

    typedef struct {
        int is_section;
        int item_idx;
        const char *section_title;
    } DashLine;
    DashLine lines[ACT_COUNT + 8];
    int total_lines = 0;
    int sel_line = 0;

    for (int i = 0; i < n; i++) {
        if (items[i].section) {
            lines[total_lines].is_section = 1;
            lines[total_lines].item_idx = i;
            lines[total_lines].section_title = items[i].section;
            total_lines++;
        }
        if (i == st->selected) sel_line = total_lines;
        lines[total_lines].is_section = 0;
        lines[total_lines].item_idx = i;
        lines[total_lines].section_title = NULL;
        total_lines++;
    }

    int cur_row = 10;
    int max_row = rows - 2;
    int avail = max_row - 10;
    if (avail < 0) avail = 0;

    if (avail > 0 && total_lines > 0) {
        int want_top = (sel_line > 0 && lines[sel_line - 1].is_section) ? sel_line - 1 : sel_line;
        if (want_top < st->scroll_top) st->scroll_top = want_top;
        if (sel_line >= st->scroll_top + avail) st->scroll_top = sel_line - avail + 1;
        int max_top = total_lines - avail;
        if (max_top < 0) max_top = 0;
        if (st->scroll_top > max_top) st->scroll_top = max_top;
        if (st->scroll_top < 0) st->scroll_top = 0;
    } else {
        st->scroll_top = 0;
    }

    fb_printf(fb, " %s%sINTERACTIVE CONTROLS%s  %s(Root required for writes)%s",
              C_BOLD, C_CYAN, C_RESET, C_GRAY, C_RESET);
    if (avail > 0 && total_lines > avail) {
        int end_line = st->scroll_top + avail;
        if (end_line > total_lines) end_line = total_lines;
        fb_printf(fb, "  %s[%s%d-%d/%d%s]%s",
                  C_GRAY, C_CYAN, st->scroll_top + 1, end_line, total_lines, C_GRAY, C_RESET);
    }
    fb_printf(fb, "\033[K\r\n");

    for (int li = st->scroll_top; li < total_lines && cur_row < max_row; li++) {
        if (lines[li].is_section) {
            fb_printf(fb, "   %s%s%s%s\033[K\r\n", C_BOLD, C_BLUE, lines[li].section_title, C_RESET);
            cur_row++;
            continue;
        }
        int i = lines[li].item_idx;
        const DashItem *it = &items[i];
        int sel = (i == st->selected);
        if (it->id == ACT_PROF_ULTRA) {
            char rlabel[2048];
            m1_format_rainbow_phase(it->label, rlabel, sizeof(rlabel), 1, st->rainbow_phase);
            int pad = 48 - (int)strlen(it->label);
            if (pad < 0) pad = 0;
            int ultra_active = (strcasecmp(s->active_profile, "ultra") == 0);

            if (sel) fb_printf(fb, " %s%s%s> ", C_BG_SEL, C_BOLD, C_WHITE);
            else     fb_printf(fb, "   ");

            fb_append(fb, rlabel, strlen(rlabel));
            fb_printf(fb, "%s%*s ", sel ? C_BG_SEL : "", pad, "");

            if (ultra_active) {
                char rval[512];
                m1_format_rainbow_phase(it->val, rval, sizeof(rval), 1, st->rainbow_phase);
                int vpad = 20 - (int)strlen(it->val);
                if (vpad < 0) vpad = 0;
                fb_printf(fb, "%*s", vpad, "");
                fb_append(fb, rval, strlen(rval));
                fb_printf(fb, "%s%s%s\033[K\r\n", sel ? C_BG_SEL : "", sel ? " " : "", sel ? C_RESET : "");
            } else {
                const char *vcol = sel ? (s->ac_connected ? C_WHITE : C_YELLOW)
                                       : (s->ac_connected ? C_CYAN  : C_YELLOW);
                fb_printf(fb, "%s%s%20s%s%s\033[K\r\n",
                          sel ? C_BOLD : "", vcol, it->val, sel ? " " : "", C_RESET);
            }
        } else if (sel) {
            fb_printf(fb, " %s%s%s> %-48s %20s %s\033[K\r\n",
                      C_BG_SEL, C_BOLD, C_WHITE, it->label, it->val, C_RESET);
        } else {
            int extra_active = (it->id == ACT_EXTRA_UI && s->extra_ui_on) ||
                               (it->id == ACT_EXTRA_NET && s->extra_net_on);
            fb_printf(fb, "   %-48s %s%20s%s\033[K\r\n",
                      it->label, extra_active ? C_GREEN : C_CYAN, it->val, C_RESET);
        }
        cur_row++;
    }
    while (cur_row < max_row) {
        fb_printf(fb, "\033[K\r\n");
        cur_row++;
    }
}

/* ---- Tab 2: Sensors & Fans ---- */
static void render_sensors(FrameBuf *fb, const M1TelemetrySnapshot *s, int rows) {
    fb_printf(fb, " %s%sAPPLESMC THERMAL SENSORS (%d)%s%s   Thermal Pressure: %s%d%s\033[K\r\n",
              C_BOLD, C_CYAN, s->smc_sensor_count,
              s->smc_from_keys_fallback ? " [KeysEndpoint]" : "", C_RESET,
              s->thermal_pressure == 0 ? C_GREEN : C_RED, s->thermal_pressure, C_RESET);

    int cur_row = 4;
    int max_row = rows - 3;
    int half = (s->smc_sensor_count + 1) / 2;
    for (int i = 0; i < half && cur_row < max_row; i++) {
        const M1SmcSensor *a = &s->smc_sensors[i];
        char ba[48];
        make_bar(ba, sizeof(ba), a->temp_c / 105.0, 12);
        fb_printf(fb, "  %s%-4s%s %s%5.1f C%s %s%s%s",
                  C_WHITE, a->key, C_RESET,
                  temp_color(a->temp_c), a->temp_c, C_RESET,
                  temp_color(a->temp_c), ba, C_RESET);

        int j = i + half;
        if (j < s->smc_sensor_count) {
            const M1SmcSensor *b = &s->smc_sensors[j];
            char bb[48];
            make_bar(bb, sizeof(bb), b->temp_c / 105.0, 12);
            fb_printf(fb, "    %s%-4s%s %s%5.1f C%s %s%s%s",
                      C_WHITE, b->key, C_RESET,
                      temp_color(b->temp_c), b->temp_c, C_RESET,
                      temp_color(b->temp_c), bb, C_RESET);
        }
        fb_printf(fb, "\033[K\r\n");
        cur_row++;
    }
    if (s->fan_count > 0 && cur_row + 2 < max_row) {
        fb_printf(fb, "\033[K\r\n %s%sACTIVE COOLING FANS (%d)%s\033[K\r\n", C_BOLD, C_CYAN, s->fan_count, C_RESET);
        cur_row += 2;
        for (int f = 0; f < s->fan_count && cur_row < max_row; f++) {
            const M1FanInfo *fi = &s->fans[f];
            fb_printf(fb, "  Fan %d: %s%.0f RPM%s (min %.0f / max %.0f / target %.0f) [%s]\033[K\r\n",
                      fi->index, C_CYAN, fi->actual_rpm, C_RESET,
                      fi->min_rpm, fi->max_rpm, fi->target_rpm,
                      fi->manual_mode ? "Manual" : "Auto");
            cur_row++;
        }
    }
    while (cur_row < max_row) {
        fb_printf(fb, "\033[K\r\n");
        cur_row++;
    }
}

/* ---- Tab 3: Power Rails ---- */
static void render_power(FrameBuf *fb, const M1TelemetrySnapshot *s, int rows) {
    fb_printf(fb, " %s%sIOREPORT ENERGY RAILS (%d)%s  PCPU:%s%.2fW%s  ECPU:%s%.2fW%s  GPU:%s%.2fW%s  Pkg:%s%.2fW%s\033[K\r\n",
              C_BOLD, C_CYAN, s->rail_count, C_RESET,
              C_GREEN, s->pcpu_w, C_RESET,
              C_GREEN, s->ecpu_w, C_RESET,
              C_MAGENTA, s->gpu_w, C_RESET,
              C_WHITE, s->pkg_w, C_RESET);

    int cur_row = 4;
    int max_row = rows - 3;
    double scale_mw = (s->pkg_w > 1.0) ? (s->pkg_w * 1000.0) : 10000.0;
    for (int i = 0; i < s->rail_count && cur_row < max_row; i++) {
        char bar[64];
        make_bar(bar, sizeof(bar), s->rails[i].mw / scale_mw, 20);
        fb_printf(fb, "  %-32.32s %s%8.1f mW%s  %s%s%s\033[K\r\n",
                  s->rails[i].name, C_WHITE, s->rails[i].mw, C_RESET, C_CYAN, bar, C_RESET);
        cur_row++;
    }
    while (cur_row < max_row) {
        fb_printf(fb, "\033[K\r\n");
        cur_row++;
    }
}

/* ---- Tab 4: PMP Domains & XNU Sysctls ---- */
static void render_domains(FrameBuf *fb, const M1TelemetrySnapshot *s, int rows) {
    fb_printf(fb, " %s%sAPPLEPMP DVFS DOMAINS (%llu)%s\033[K\r\n",
              C_BOLD, C_CYAN, (unsigned long long)s->pmp_num_domains, C_RESET);

    int cur_row = 4;
    int max_row = rows - 3;
    for (uint64_t i = 0; i < s->pmp_num_domains && i < 16 && cur_row < max_row; i++) {
        const M1PmpDomain *d = &s->pmp_domains[i];
        fb_printf(fb, "  [%2llu] %-10s states:%2llu  floor:%llu  ceil:%llu\033[K\r\n",
                  (unsigned long long)i, d->name,
                  (unsigned long long)d->num_states,
                  (unsigned long long)d->def_min,
                  (unsigned long long)d->def_max);
        cur_row++;
    }
    if (cur_row + 3 < max_row) {
        fb_printf(fb, "\033[K\r\n %s%sXNU / IOGPU / APFS SYSCTLS%s\033[K\r\n", C_BOLD, C_CYAN, C_RESET);
        fb_printf(fb, "  timer_coalesce=%d  sched_rt_avoid_cpu0=%d  ulock_spin=%dus  wq_stalled=%dus  wq_reduce=%dus\033[K\r\n",
                  s->timer_coalesce, s->sched_rt_avoid_cpu0, s->ulock_spin_us, s->wq_stalled_us, s->wq_reduce_us);
        cur_row += 3;
    }
    if (cur_row < max_row) {
        fb_printf(fb, "  ipc_throttle_be=%d  apfs_oc_dirty=%d  cluster_pd=%d  gpu_wired_limit=%dMB  gpu_lwm=%dMB  disable_col=%d\033[K\r\n",
                  s->ipc_throttle_be, s->apfs_oc_dirty, s->suspend_cluster_powerdown,
                  s->gpu_wired_limit_mb, s->gpu_wired_lwm_mb, s->gpu_disable_collector);
        cur_row++;
    }
    if (cur_row < max_row) {
        fb_printf(fb, "  Extra Tweaks: ui=%s%s%s (sls=%d)  net=%s%s%s (rx_agg=%d, delack=%d)  free_ram=%s%.0fMB%s\033[K\r\n",
                  s->extra_ui_on ? C_GREEN : C_GRAY, s->extra_ui_on ? "ON" : "OFF", C_RESET,
                  s->extra_ui_sls_on,
                  s->extra_net_on ? C_GREEN : C_GRAY, s->extra_net_on ? "ON" : "OFF", C_RESET,
                  s->skywalk_rx_agg_host, s->tcp_delayed_ack,
                  C_CYAN, s->free_ram_mb, C_RESET);
        cur_row++;
    }
    while (cur_row < max_row) {
        fb_printf(fb, "\033[K\r\n");
        cur_row++;
    }
}

/* ---- Help Overlay ---- */
static void render_help(FrameBuf *fb, int rows) {
    int r = rows / 2 - 6;
    if (r < 4) r = 4;
    fb_printf(fb, "\033[%d;12H%s%s+--------------------------------------------------------+%s", r++, C_BG_BAR, C_CYAN, C_RESET);
    fb_printf(fb, "\033[%d;12H%s%s%s|                   m1ctl TUI Help                       |%s", r++, C_BG_BAR, C_BOLD, C_WHITE, C_RESET);
    fb_printf(fb, "\033[%d;12H%s%s|  Up/Down or j/k : Move selection                       |%s", r++, C_BG_BAR, C_WHITE, C_RESET);
    fb_printf(fb, "\033[%d;12H%s%s|  Left/Right/h/l : Adjust slider / toggle value         |%s", r++, C_BG_BAR, C_WHITE, C_RESET);
    fb_printf(fb, "\033[%d;12H%s%s|  Enter / Space  : Apply selected profile or action     |%s", r++, C_BG_BAR, C_WHITE, C_RESET);
    fb_printf(fb, "\033[%d;12H%s%s|  1 - 4 / Tab    : Switch telemetry views               |%s", r++, C_BG_BAR, C_WHITE, C_RESET);
    fb_printf(fb, "\033[%d;12H%s%s|  p / r / s / u  : Pause / Refresh / Sudo / Self-Update |%s", r++, C_BG_BAR, C_WHITE, C_RESET);
    fb_printf(fb, "\033[%d;12H%s%s|  q / Esc        : Quit TUI                             |%s", r++, C_BG_BAR, C_WHITE, C_RESET);
    fb_printf(fb, "\033[%d;12H%s%s+--------------------------------------------------------+%s", r++, C_BG_BAR, C_CYAN, C_RESET);
}

/* Map visible dashboard row index (0..N-1) back to ACT_* ID */
static int map_vis_to_action(const M1TelemetrySnapshot *s, int vis_idx, int *out_count) {
    int ids[ACT_COUNT];
    int n = 0;
    ids[n++] = ACT_PROF_ULTRA;
    ids[n++] = ACT_PROF_HIGH;
    ids[n++] = ACT_PROF_MED;
    ids[n++] = ACT_PROF_DEF;
    ids[n++] = ACT_PROF_BAT;
    ids[n++] = ACT_EXTRA_UI;
    ids[n++] = ACT_EXTRA_NET;
    ids[n++] = ACT_EXTRA_PURGE;
    if (s->has_battery) ids[n++] = ACT_CHARGE;
    ids[n++] = ACT_ISOLATE;
    ids[n++] = ACT_PCPU_FREQ;
    ids[n++] = ACT_ECPU_FREQ;
    ids[n++] = ACT_GPU_PURGE;
    ids[n++] = ACT_CLPC_GAME;
    ids[n++] = ACT_CLPC_SUSTAIN;
    ids[n++] = ACT_CLPC_THERM;
    ids[n++] = ACT_CLPC_HIP;
    ids[n++] = ACT_CLPC_LPM;
    ids[n++] = ACT_PMP_TEMP;
    ids[n++] = ACT_PMP_RESET;
    ids[n++] = ACT_DEEPSLEEP;
    if (out_count) *out_count = n;
    if (vis_idx < 0 || vis_idx >= n) return -1;
    return ids[vis_idx];
}

/* ---- Execute Action ---- */
static void handle_action(TuiState *st, const M1TelemetrySnapshot *s, int key) {
    int dir = (key == KEY_RIGHT || key == 'l') ? 1 :
              (key == KEY_LEFT || key == 'h') ? -1 : 0;
    int enter = (key == KEY_ENTER || key == ' ');
    char msg[192] = {0};
    int rc = 0;

    int act_id = map_vis_to_action(s, st->selected, NULL);
    int pkg_cap = (s->clpc_max_pkg_w > 10.0 && s->clpc_max_pkg_w < 250.0) ? (int)llround(s->clpc_max_pkg_w) : 100;
    int pcpu_lo = (s->pcpu_min_mhz > 0) ? (int)s->pcpu_min_mhz : 600;
    int pcpu_hi = (s->pcpu_max_mhz > 0) ? (int)s->pcpu_max_mhz : 3204;
    int ecpu_lo = (s->ecpu_min_mhz > 0) ? (int)s->ecpu_min_mhz : 600;
    int ecpu_hi = (s->ecpu_max_mhz > 0) ? (int)s->ecpu_max_mhz : 2064;

    switch (act_id) {
        case ACT_PROF_ULTRA:
            if (enter) { rc = m1_apply_profile_quiet("ultra", msg, sizeof(msg)); set_toast(st, rc != 0, "%s", msg); }
            break;
        case ACT_PROF_HIGH:
            if (enter) { rc = m1_apply_profile_quiet("high", msg, sizeof(msg)); set_toast(st, rc != 0, "%s", msg); }
            break;
        case ACT_PROF_MED:
            if (enter) { rc = m1_apply_profile_quiet("medium", msg, sizeof(msg)); set_toast(st, rc != 0, "%s", msg); }
            break;
        case ACT_PROF_DEF:
            if (enter) { rc = m1_apply_profile_quiet("default", msg, sizeof(msg)); set_toast(st, rc != 0, "%s", msg); }
            break;
        case ACT_PROF_BAT:
            if (enter) { rc = m1_apply_profile_quiet("battery", msg, sizeof(msg)); set_toast(st, rc != 0, "%s", msg); }
            break;
        case ACT_EXTRA_UI:
            if (enter || dir != 0) {
                rc = m1_set_extra_ui_quiet(!s->extra_ui_on, msg, sizeof(msg));
                set_toast(st, rc != 0, "%s", msg);
            }
            break;
        case ACT_EXTRA_NET:
            if (enter || dir != 0) {
                rc = m1_set_extra_net_quiet(!s->extra_net_on, msg, sizeof(msg));
                set_toast(st, rc != 0, "%s", msg);
            }
            break;
        case ACT_EXTRA_PURGE:
            if (enter) {
                rc = m1_extra_purge_quiet(msg, sizeof(msg));
                set_toast(st, rc != 0, "%s", msg);
            }
            break;
        case ACT_CHARGE:
            if (enter || dir != 0) {
                int next = !s->charge_bypass;
                rc = m1_set_charge_quiet(next, msg, sizeof(msg));
                set_toast(st, rc != 0, "%s", msg);
            }
            break;
        case ACT_ISOLATE:
            if (enter || dir != 0) {
                int next = (s->isolate_bg == 0);
                rc = m1_set_isolate_quiet(next, msg, sizeof(msg));
                set_toast(st, rc != 0, "%s", msg);
            }
            break;
        case ACT_PCPU_FREQ:
            if (dir != 0) {
                if (st->pcpu_mhz == 0) st->pcpu_mhz = (dir > 0) ? pcpu_lo : pcpu_hi;
                else {
                    st->pcpu_mhz += dir * 200;
                    if (st->pcpu_mhz > pcpu_hi) st->pcpu_mhz = 0;
                    else if (st->pcpu_mhz < pcpu_lo) st->pcpu_mhz = 0;
                }
            }
            if (enter || dir != 0) {
                rc = m1_set_pmgr_freq_quiet("PCPU", (uint32_t)st->pcpu_mhz, msg, sizeof(msg));
                set_toast(st, rc != 0, "%s", msg);
            }
            break;
        case ACT_ECPU_FREQ:
            if (dir != 0) {
                if (st->ecpu_mhz == 0) st->ecpu_mhz = (dir > 0) ? ecpu_lo : ecpu_hi;
                else {
                    st->ecpu_mhz += dir * 200;
                    if (st->ecpu_mhz > ecpu_hi) st->ecpu_mhz = 0;
                    else if (st->ecpu_mhz < ecpu_lo) st->ecpu_mhz = 0;
                }
            }
            if (enter || dir != 0) {
                rc = m1_set_pmgr_freq_quiet("ECPU", (uint32_t)st->ecpu_mhz, msg, sizeof(msg));
                set_toast(st, rc != 0, "%s", msg);
            }
            break;
        case ACT_GPU_PURGE:
            if (enter) {
                rc = m1_gpu_purge_quiet(msg, sizeof(msg));
                set_toast(st, rc != 0, "%s", msg);
            }
            break;
        case ACT_CLPC_GAME:
            if (enter || dir != 0) {
                int next = (s->clpc_game_mode != 1);
                rc = m1_set_clpc_policy_quiet("game", next, msg, sizeof(msg));
                set_toast(st, rc != 0, "%s", msg);
            }
            break;
        case ACT_CLPC_SUSTAIN:
            if (enter || dir != 0) {
                int next = (s->clpc_sustainable_mode != 1);
                rc = m1_set_clpc_policy_quiet("sustainable", next, msg, sizeof(msg));
                set_toast(st, rc != 0, "%s", msg);
            }
            break;
        case ACT_CLPC_THERM:
            if (dir != 0) {
                if (st->therm_w >= 255) st->therm_w = (dir > 0) ? 5 : pkg_cap;
                else {
                    st->therm_w += dir * 2;
                    if (st->therm_w > pkg_cap || st->therm_w < 4) st->therm_w = 255;
                }
            }
            if (enter || dir != 0) {
                rc = m1_set_clpc_target_quiet("therm", (double)st->therm_w, st->therm_w >= 255, msg, sizeof(msg));
                set_toast(st, rc != 0, "%s", msg);
            }
            break;
        case ACT_CLPC_HIP:
            if (dir != 0) {
                if (st->hip_w >= 255) st->hip_w = (dir > 0) ? 5 : pkg_cap;
                else {
                    st->hip_w += dir * 2;
                    if (st->hip_w > pkg_cap || st->hip_w < 4) st->hip_w = 255;
                }
            }
            if (enter || dir != 0) {
                rc = m1_set_clpc_target_quiet("hip", (double)st->hip_w, st->hip_w >= 255, msg, sizeof(msg));
                set_toast(st, rc != 0, "%s", msg);
            }
            break;
        case ACT_CLPC_LPM:
            if (dir != 0) {
                if (st->lpm_w >= 255) st->lpm_w = (dir > 0) ? 4 : 24;
                else {
                    st->lpm_w += dir * 2;
                    if (st->lpm_w > 24 || st->lpm_w < 4) st->lpm_w = 255;
                }
            }
            if (enter || dir != 0) {
                rc = m1_set_clpc_target_quiet("lpm", (double)st->lpm_w, st->lpm_w >= 255, msg, sizeof(msg));
                set_toast(st, rc != 0, "%s", msg);
            }
            break;
        case ACT_PMP_TEMP:
            if (dir != 0) {
                st->pmp_temp_c += dir * 5.0;
                if (st->pmp_temp_c > 105.0) st->pmp_temp_c = 60.0;
                if (st->pmp_temp_c < 60.0) st->pmp_temp_c = 105.0;
            }
            if (enter || dir != 0) {
                rc = m1_set_pmp_temp_quiet(st->pmp_temp_c, msg, sizeof(msg));
                set_toast(st, rc != 0, "%s", msg);
            }
            break;
        case ACT_PMP_RESET:
            if (enter) {
                rc = m1_reset_pmp_dvfs_quiet(msg, sizeof(msg));
                set_toast(st, rc != 0, "%s", msg);
            }
            break;
        case ACT_DEEPSLEEP:
            if (enter) {
                rc = m1_deepsleep_quiet(0, msg, sizeof(msg));
                set_toast(st, rc != 0, "%s", msg);
            }
            break;
        default:
            break;
    }
}

static void relaunch_with_sudo(void) {
    char exe_buf[4096];
    uint32_t sz = sizeof(exe_buf);
    const char *bin = NULL;
    if (_NSGetExecutablePath(exe_buf, &sz) == 0) {
        bin = exe_buf;
    } else {
        const char *lp = getenv("M1CTL_LAUNCHER_PATH");
        bin = (lp && lp[0] == '/') ? lp : "m1ctl";
    }
    restore_terminal();
    char *args[] = { "/usr/bin/sudo", (char *)bin, "tui", NULL };
    execv("/usr/bin/sudo", args);
    _exit(127);
}

int cmd_tui(void) {
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) {
        fprintf(stderr, "m1ctl tui: requires an interactive terminal (TTY)\n");
        return 1;
    }

    install_signals();
    enter_raw_mode();

    TuiState st;
    memset(&st, 0, sizeof(st));
    st.tab = TAB_DASHBOARD;
    st.pmp_temp_c = 105.0;
    st.therm_w = 255;
    st.hip_w = 255;
    st.lpm_w = 255;

    M1TelemetrySnapshot snap;
    memset(&snap, 0, sizeof(snap));
    m1_collect_snapshot(&snap, 120);
    sync_state_from_snap(&st, &snap);
    m1_spawn_bg_update_check();

    FrameBuf fb;
    fb_init(&fb);

    uint64_t last_sample = now_ms();
    int dirty = 1;

    while (g_running) {
        if (g_need_resize || g_need_redraw) {
            g_need_resize = 0;
            g_need_redraw = 0;
            dirty = 1;
        }

        uint64_t now = now_ms();
        if (!st.paused && (now - last_sample >= 950)) {
            m1_collect_snapshot(&snap, 100);
            sync_state_from_snap(&st, &snap);
            last_sample = now_ms();
            dirty = 1;
        }

        if (dirty) {
            int rows = 30, cols = 90;
            get_term_size(&rows, &cols);
            if (rows != st.last_rows || cols != st.last_cols) {
                fb_printf(&fb, "\033[2J");
                st.last_rows = rows;
                st.last_cols = cols;
            }
            render_header(&fb, &snap, &st, cols);
            switch (st.tab) {
                case TAB_DASHBOARD: render_dashboard(&fb, &snap, &st, rows); break;
                case TAB_SENSORS:   render_sensors(&fb, &snap, rows); break;
                case TAB_POWER:     render_power(&fb, &snap, rows); break;
                case TAB_DOMAINS:   render_domains(&fb, &snap, rows); break;
                default: break;
            }
            if (st.show_help) render_help(&fb, rows);
            render_footer(&fb, &snap, &st, rows);

            if (fb.len > 0) {
                ssize_t unused = write(STDOUT_FILENO, fb.buf, fb.len);
                (void)unused;
                fb.len = 0;
            }
            st.rainbow_phase = (st.rainbow_phase + 1) & 7;
            dirty = 0;
        }

        int k = read_key_timeout(120);
        if (k < 0) {
            g_running = 0;
            break;
        }
        if (k == KEY_NONE) continue;

        dirty = 1;
        if (st.show_help) {
            st.show_help = 0;
            continue;
        }

        int act_count = ACT_COUNT;
        map_vis_to_action(&snap, 0, &act_count);
        if (act_count > 0 && st.selected >= act_count) st.selected = act_count - 1;

        if (k == 'q' || k == 'Q' || k == KEY_ESC) {
            g_running = 0;
            break;
        } else if (k == '?') {
            st.show_help = 1;
        } else if (k == 'p' || k == 'P') {
            st.paused = !st.paused;
            set_toast(&st, 0, "%s", st.paused ? "Telemetry paused" : "Telemetry resumed");
        } else if (k == 'r' || k == 'R') {
            m1_collect_snapshot(&snap, 100);
            sync_state_from_snap(&st, &snap);
            last_sample = now_ms();
        } else if (k == 's' && !snap.is_root) {
            relaunch_with_sudo();
        } else if (k == 'u' || k == 'U') {
            restore_terminal();
            cmd_update(0);
            printf("\nPress Enter to return to TUI...");
            fflush(stdout);
            clearerr(stdin);
            (void)getchar();
            enter_raw_mode();
            m1_collect_snapshot(&snap, 100);
            sync_state_from_snap(&st, &snap);
        } else if (k == '1') {
            st.tab = TAB_DASHBOARD;
        } else if (k == '2') {
            st.tab = TAB_SENSORS;
        } else if (k == '3') {
            st.tab = TAB_POWER;
        } else if (k == '4') {
            st.tab = TAB_DOMAINS;
        } else if (k == KEY_TAB) {
            st.tab = (TuiTab)((st.tab + 1) % TAB_COUNT);
        } else if (st.tab == TAB_DASHBOARD) {
            if (k == KEY_UP || k == 'k') {
                st.selected = (st.selected - 1 + act_count) % act_count;
            } else if (k == KEY_DOWN || k == 'j') {
                st.selected = (st.selected + 1) % act_count;
            } else if (k == KEY_LEFT || k == 'h' || k == KEY_RIGHT || k == 'l' ||
                       k == KEY_ENTER || k == ' ') {
                handle_action(&st, &snap, k);
                m1_collect_snapshot(&snap, 80);
                sync_state_from_snap(&st, &snap);
                last_sample = now_ms();
            }
        }
    }

    fb_free(&fb);
    restore_terminal();
    return 0;
}
