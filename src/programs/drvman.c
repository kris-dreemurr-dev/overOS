// drvman.c — утилита командной строки Ring 3 для управления .drv драйверами (/programs/drvman.prg)
// Работает как modprobe/lsmod/insmod в Linux: обращается к ядру через сисколл 155 (sys_drvman).
#include "ovos.h"

static inline int ov_drvman(const char* cmd, char* out, uint64_t out_max) {
    return (int)(int64_t)ov_sc(155, (uint64_t)cmd, (uint64_t)out, out_max);
}

static uint32_t slen(const char* s) {
    uint32_t n = 0;
    while (s && s[n]) n++;
    return n;
}

int main(void) {
    char arg[160];
    arg[0] = '\0';
    ov_get_arg(arg, sizeof(arg));

    const char* cmd = arg;
    while (*cmd == ' ') cmd++;
    if (!cmd[0]) cmd = "list";

    char out[1024];
    out[0] = '\0';
    int rc = ov_drvman(cmd, out, sizeof(out));
    if (out[0]) {
        ov_write(1, out, slen(out));
    }
    ov_exit(rc == 0 ? 0 : 1);
    return 0;
}
