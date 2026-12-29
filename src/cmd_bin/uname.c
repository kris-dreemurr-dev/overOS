// uname.c — /cmd/bin/uname.elf
#include "ovos.h"
#include "contheme.h"

int main(void) {
    char arg[128];
    arg[0] = '\0';
    ov_get_arg(arg, sizeof(arg));

    if (arg[0] == '-' && arg[1] == 's') {
        ov_print_color("overOS\n", CON_FG);
    } else if (arg[0] == '-' && arg[1] == 'r') {
        ov_print_color("6.1.0-overos\n", CON_FG);
    } else if (arg[0] == '-' && arg[1] == 'm') {
        ov_print_color("x86_64\n", CON_FG);
    } else {
        ov_print_color("overOS overos-laptop 6.1.0-overos #1 SMP PREEMPT_DYNAMIC x86_64 GNU/overOS\n", CON_FG);
    }
    ov_exit(0);
    return 0;
}
