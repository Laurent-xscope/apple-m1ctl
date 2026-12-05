#include <ctype.h>
#include <dirent.h>
#include <libgen.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>

static int bootarg_has_token(const char *bootargs, const char *token) {
    if (!bootargs || !token || !*token) return 0;
    size_t tlen = strlen(token);
    const char *p = bootargs;
    while (*p) {
        while (*p && isspace((unsigned char)*p)) p++;
        if (!*p) break;
        const char *end = p;
        while (*end && !isspace((unsigned char)*end)) end++;
        if ((size_t)(end - p) == tlen && strncmp(p, token, tlen) == 0) {
            return 1;
        }
        p = end;
    }
    return 0;
}

static int amfi_is_disabled(void) {
    char bootargs[1024] = {0};
    size_t len = sizeof(bootargs);
    if (sysctlbyname("kern.bootargs", bootargs, &len, NULL, 0) != 0)
        return 0;
    bootargs[sizeof(bootargs) - 1] = '\0';
    return bootarg_has_token(bootargs, "amfi_get_out_of_my_way=1");
}

static int try_exec_candidate(const char *path, char **argv) {
    if (access(path, X_OK) == 0) {
        execv(path, argv);
    }
    return -1;
}

static void try_exec_caskroom(const char *base_dir, const char *target_name, char **argv) {
    DIR *d = opendir(base_dir);
    if (!d) return;
    struct dirent *ent;
    char best[PATH_MAX] = {0};
    while ((ent = readdir(d)) != NULL) {
        if (ent->d_name[0] == '.') continue;
        char candidate[PATH_MAX];
        snprintf(candidate, sizeof(candidate), "%s/%s/%s", base_dir, ent->d_name, target_name);
        if (access(candidate, X_OK) == 0) {
            /* Keep lexicographically latest version directory */
            if (!best[0] || strcmp(candidate, best) > 0) {
                snprintf(best, sizeof(best), "%s", candidate);
            }
        }
    }
    closedir(d);
    if (best[0]) {
        execv(best, argv);
    }
}

int main(int argc, char **argv) {
    (void)argc;
    char exe_buf[PATH_MAX] = {0};
    uint32_t exe_sz = sizeof(exe_buf);
    if (_NSGetExecutablePath(exe_buf, &exe_sz) != 0) {
        fprintf(stderr, "m1ctl: failed to resolve executable path\n");
        return 1;
    }

    char resolved[PATH_MAX] = {0};
    if (!realpath(exe_buf, resolved))
        snprintf(resolved, sizeof(resolved), "%s", exe_buf);

    setenv("M1CTL_LAUNCHER_PATH", resolved, 1);

    char *dir = dirname(resolved);
    const char *target_name = amfi_is_disabled() ? "m1ctl-ent" : "m1ctl-root";

    char candidate[PATH_MAX];
    snprintf(candidate, sizeof(candidate), "%s/%s", dir, target_name);
    try_exec_candidate(candidate, argv);

    snprintf(candidate, sizeof(candidate), "%s/../libexec/m1ctl/%s", dir, target_name);
    try_exec_candidate(candidate, argv);

    snprintf(candidate, sizeof(candidate), "%s/../libexec/%s", dir, target_name);
    try_exec_candidate(candidate, argv);

    try_exec_caskroom("/opt/homebrew/Caskroom/m1ctl", target_name, argv);
    try_exec_caskroom("/usr/local/Caskroom/m1ctl", target_name, argv);

    fprintf(stderr, "m1ctl: missing backend binary '%s' next to %s\n", target_name, dir);
    return 127;
}
