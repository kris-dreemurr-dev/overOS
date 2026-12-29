// free.c — /cmd/bin/free.elf (Linux free -m style memory report)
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
    ov_meminfo_t m;
    ov_memset(&m, 0, sizeof(m));
    ov_meminfo(&m);

    uint64_t tot_mb  = m.total / (1024 * 1024);
    uint64_t used_mb = m.used  / (1024 * 1024);
    uint64_t free_mb = (tot_mb > used_mb) ? (tot_mb - used_mb) : 0;

    ov_print_color("              total        used        free    initramfs\n", CON_CYAN);
    ov_print_color("Mem:      ", CON_WHITE);
    pr_u64(tot_mb, CON_GREEN);   ov_print_color(" MiB    ", CON_FG);
    pr_u64(used_mb, CON_YELLOW); ov_print_color(" MiB    ", CON_FG);
    pr_u64(free_mb, CON_GREEN);  ov_print_color(" MiB     1 MiB\n", CON_FG);
    ov_exit(0);
    return 0;
}
