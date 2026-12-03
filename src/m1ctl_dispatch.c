#include <stdio.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>

#define BIN_DIR "/Users/blessed/RE/m1-power-re/bin"

int main(int argc, char **argv) {
    (void)argc;
    char args[1024] = {0};
    size_t sz = sizeof(args) - 1;
    int amfi_off = 0;
    if (sysctlbyname("kern.bootargs", args, &sz, NULL, 0) == 0 &&
        strstr(args, "amfi_get_out_of_my_way=1") != NULL) {
        amfi_off = 1;
    }
    const char *target = amfi_off ? BIN_DIR "/m1ctl-ent" : BIN_DIR "/m1ctl-root";
    execv(target, argv);
    perror(target);
    return 127;
}
