// dmesg.c — /cmd/bin/dmesg.elf (Linux-style kernel ring buffer viewer for overOS)
#include "ovos.h"
#include "contheme.h"

static char g_buf[65536];

static void pr(const char* s, uint32_t col) {
    ov_print_color(s, col);
}

static int has_substr(const char* line, const char* sub) {
    for (int i = 0; line[i]; i++) {
        int j = 0;
        while (sub[j] && line[i + j] == sub[j]) j++;
        if (!sub[j]) return 1;
    }
    return 0;
}

int main(void) {
    int64_t n = ov_klog(g_buf, sizeof(g_buf));
    if (n <= 0) {
        pr("dmesg: kernel log buffer is empty (reboot into new KERNEL.BIN)\n", CON_YELLOW);
        ov_exit(0);
    }
    g_buf[n] = '\0';

    char line[256];
    int pos = 0;
    for (int i = 0; i <= (int)n; i++) {
        char c = g_buf[i];
        if (c == '\n' || c == '\0') {
            line[pos] = '\0';
            if (pos > 0) {
                uint32_t col = CON_FG;
                if (has_substr(line, "[FAILED]") || has_substr(line, "Error") || has_substr(line, "Failed"))
                    col = CON_RED;
                else if (has_substr(line, "[  OK  ]"))
                    col = CON_GREEN;
                else if (has_substr(line, "overOS version") || has_substr(line, "initramfs") || has_substr(line, "binfmt_elf"))
                    col = CON_CYAN;
                else if (has_substr(line, "BIOS-e820"))
                    col = CON_WHITE;

                // Печатаем таймстамп [    0.xxx] серым, остаток цветом
                if (line[0] == '[' && pos > 15 && line[13] == ']') {
                    char ts[16];
                    for (int k = 0; k < 15; k++) ts[k] = line[k];
                    ts[15] = '\0';
                    pr(ts, CON_DIM);
                    pr(line + 15, col);
                } else {
                    pr(line, col);
                }
                pr("\n", CON_FG);
            }
            pos = 0;
        } else if (pos < (int)sizeof(line) - 1) {
            line[pos++] = c;
        }
    }
    ov_exit(0);
    return 0;
}
