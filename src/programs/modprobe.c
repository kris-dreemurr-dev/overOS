// modprobe.c — Linux-style утилита загрузки/выгрузки драйверов (/programs/modprobe.prg)
// Примеры: modprobe net, modprobe audio, modprobe -r net
#include "ovos.h"

static void str_cat(char* d, int cap, const char* s) {
    int n = 0; while (d[n] && n < cap - 1) n++;
    while (*s && n < cap - 1) d[n++] = *s++;
    d[n] = '\0';
}

int main(void) {
    char arg[128]; arg[0] = '\0';
    ov_get_arg(arg, sizeof(arg));
    const char* p = arg;
    while (*p == ' ') p++;

    char cmd[160]; cmd[0] = '\0';
    if (p[0] == '-' && p[1] == 'r' && p[2] == ' ') {
        p += 3; while (*p == ' ') p++;
        str_cat(cmd, sizeof(cmd), "unload ");
        str_cat(cmd, sizeof(cmd), p);
    } else if (p[0]) {
        str_cat(cmd, sizeof(cmd), "reload ");
        str_cat(cmd, sizeof(cmd), p);
    } else {
        const char* u = "Usage: modprobe <driver>  |  modprobe -r <driver>\n";
        uint32_t l = 0; while (u[l]) l++;
        ov_write(1, u, l);
        ov_exit(1);
    }

    char out[1024]; out[0] = '\0';
    int rc = (int)(int64_t)ov_sc(155, (uint64_t)cmd, (uint64_t)out, sizeof(out));
    uint32_t n = 0; while (out[n]) n++;
    if (n) ov_write(1, out, n);
    ov_exit(rc == 0 ? 0 : 1);
    return 0;
}
