// uptime.c — /cmd/bin/uptime.elf
#include "ovos.h"
#include "contheme.h"

static void pr_u64(uint64_t v, uint32_t col) {
    char b[32]; int i = 0;
    if (v == 0) b[i++] = '0';
    else {
        char t[32]; int k = 0;
        while (v > 0) { t[k++] = '0' + (char)(v % 10); v /= 10; }
        while (k > 0) b[i++] = t[--k];
    }
    b[i] = '\0';
    ov_print_color(b, col);
}

int main(void) {
    uint64_t ms = ov_ms();
    uint64_t sec = ms / 1000;
    uint64_t mins = sec / 60;
    uint64_t hrs = mins / 60;
    mins %= 60; sec %= 60;

    ov_print_color(" up ", CON_CYAN);
    if (hrs) { pr_u64(hrs, CON_WHITE); ov_print_color("h ", CON_FG); }
    pr_u64(mins, CON_WHITE); ov_print_color("m ", CON_FG);
    pr_u64(sec, CON_WHITE); ov_print_color("s | format: native ELF64 (/cmd/bin/uptime.elf)\n", CON_DIM);
    ov_exit(0);
    return 0;
}
