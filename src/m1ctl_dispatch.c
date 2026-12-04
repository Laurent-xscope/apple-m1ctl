#include <libgen.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>

static int try_exec_from_dir(const char *dir, const char *bin_name, char **argv) {
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/%s", dir, bin_name);
    if (access(path, X_OK) == 0) {
        execv(path, argv);
    }
    return -1;
}

int main(int argc, char **argv) {
    (void)argc;

    char args[1024] = {0};
    size_t sz = sizeof(args) - 1;
    int amfi_off = 0;
    if (sysctlbyname("kern.bootargs", args, &sz, NULL, 0) == 0 &&
        strstr(args, "amfi_get_out_of_my_way=1") != NULL) {
        amfi_off = 1;
    }

    const char *bin_name = amfi_off ? "m1ctl-ent" : "m1ctl-root";
    setenv("M1CTL_DISPATCH_MODE", amfi_off ? "entitled" : "root", 1);

    char raw_exe[PATH_MAX] = {0};
    uint32_t exe_sz = (uint32_t)sizeof(raw_exe);
    if (_NSGetExecutablePath(raw_exe, &exe_sz) != 0) {
        fprintf(stderr, "m1ctl: failed to resolve executable path\n");
        return 127;
    }

    char resolved[PATH_MAX] = {0};
    const char *exe_path = realpath(raw_exe, resolved) ? resolved : raw_exe;
    setenv("M1CTL_LAUNCHER_PATH", exe_path, 1);

    char dir_buf[PATH_MAX];
    strncpy(dir_buf, exe_path, sizeof(dir_buf) - 1);
    dir_buf[sizeof(dir_buf) - 1] = '\0';
    char *exe_dir = dirname(dir_buf);

    /* 1. Same directory as m1ctl (local repo bin/, Caskroom, or flat install) */
    try_exec_from_dir(exe_dir, bin_name, argv);

    /* 2. Sibling ../libexec/m1ctl or ../libexec (Homebrew Formula/Cask layout) */
    char libexec_dir[PATH_MAX];
    snprintf(libexec_dir, sizeof(libexec_dir), "%s/../libexec/m1ctl", exe_dir);
    try_exec_from_dir(libexec_dir, bin_name, argv);

    snprintf(libexec_dir, sizeof(libexec_dir), "%s/../libexec", exe_dir);
    try_exec_from_dir(libexec_dir, bin_name, argv);

    /* 3. Caskroom fallback */
    try_exec_from_dir("/opt/homebrew/Caskroom/m1ctl/latest", bin_name, argv);
    try_exec_from_dir("/usr/local/Caskroom/m1ctl/latest", bin_name, argv);

    fprintf(stderr, "m1ctl: could not locate '%s' next to '%s'\n", bin_name, exe_path);
    return 127;
}
