// lsmod.c — Linux-style утилита списка загруженных .drv драйверов (/programs/lsmod.prg)
#include "ovos.h"

int main(void) {
    char out[1024];
    out[0] = '\0';
    ov_sc(155, (uint64_t)"list", (uint64_t)out, sizeof(out));
    uint32_t n = 0; while (out[n]) n++;
    if (n) ov_write(1, out, n);
    ov_exit(0);
    return 0;
}
