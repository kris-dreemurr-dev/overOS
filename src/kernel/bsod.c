#include "smp.h"
#include "tty.h"
#include "bsod.h"
#include "user_mode.h"
#include <stdint.h>
#include "config.h"
#include "sched.h"
#include "notify.h"
#include "lib_loader.h"
#include "../memory/vmm.h"

volatile jit_crash_guard_t g_jit_guard = { 0, 0, 0 };

extern void clear_screen(uint32_t color);
extern void kputs(const char* str, uint32_t color);
extern void kputc(char c, uint32_t color);
extern void flush_buffer(void);
extern uint8_t inb(uint16_t port);
extern void outb(uint16_t port, uint8_t val);
extern void sleep_ms(uint32_t ms);

static void bsod_print_num(int val) {
    if (val == 0) { kputc('0', 0xFFFFFF); return; }
    if (val < 0) { kputc('-', 0xFFFFFF); val = -val; }
    char temp[16]; int t = 0;
    while (val > 0) { temp[t++] = '0' + (val % 10); val /= 10; }
    for (int j = t - 1; j >= 0; j--) kputc(temp[j], 0xFFFFFF);
}

static void bsod_print_hex64(uint64_t val) {
    kputs("0x", 0xAAAAAA);
    char hex_chars[] = "0123456789ABCDEF";
    for (int i = 15; i >= 0; i--) {
        kputc(hex_chars[(val >> (i * 4)) & 0xF], 0xFFFF55);
    }
}

static void bsod_print_hex16(uint16_t val) {
    kputs("0x", 0xAAAAAA);
    char hex_chars[] = "0123456789ABCDEF";
    for (int i = 3; i >= 0; i--) {
        kputc(hex_chars[(val >> (i * 4)) & 0xF], 0xFFFF55);
    }
}

static void bsod_print_hex8(uint8_t val) {
    char hex_chars[] = "0123456789ABCDEF";
    kputc(hex_chars[(val >> 4) & 0xF], 0xFFFF55);
    kputc(hex_chars[val & 0xF], 0xFFFF55);
}

static const char* get_exception_name(int exc_no) {
    switch (exc_no) {
        case 0:  return "DIVIDE_BY_ZERO";
        case 1:  return "DEBUG_EXCEPTION";
        case 2:  return "NON_MASKABLE_INTERRUPT";
        case 3:  return "BREAKPOINT";
        case 4:  return "OVERFLOW";
        case 5:  return "BOUND_RANGE_EXCEEDED";
        case 6:  return "INVALID_OPCODE";
        case 7:  return "DEVICE_NOT_AVAILABLE";
        case 8:  return "DOUBLE_FAULT";
        case 10: return "INVALID_TSS";
        case 11: return "SEGMENT_NOT_PRESENT";
        case 12: return "STACK_SEGMENT_FAULT";
        case 13: return "GENERAL_PROTECTION_FAULT";
        case 14: return "PAGE_FAULT";
        case 16: return "x87_FLOAT_EXCEPTION";
        case 17: return "ALIGNMENT_CHECK";
        case 18: return "MACHINE_CHECK";
        case 19: return "SIMD_FLOATING_POINT_FAULT";
        default: return "UNKNOWN_FATAL_EXCEPTION";
    }
}

void show_bsod(const char* reason, uint32_t error_code, int exc_no, uint64_t fault_eip, uint64_t fault_esp) {
    __asm__ volatile("cli");
    uint64_t r_rax = 0, r_rbx = 0, r_rcx = 0, r_rdx = 0, r_rsi = 0, r_rdi = 0, r_rbp = 0;
    uint64_t r_r8 = 0,  r_r9 = 0,  r_r10 = 0, r_r11 = 0, r_r12 = 0, r_r13 = 0, r_r14 = 0, r_r15 = 0;
    uint64_t rflags = 0;
    uint64_t cr0 = 0, cr2 = 0, cr3 = 0, cr4 = 0, efer = 0;
    uint16_t cs = 0, ds = 0, ss = 0;

    // 1. Считываем регистры общего назначения, флаги и селекторы
    __asm__ volatile (
        "movq %%rax, %0\n\t"
        "movq %%rbx, %1\n\t"
        "movq %%rcx, %2\n\t"
        "movq %%rdx, %3\n\t"
        "movq %%rsi, %4\n\t"
        "movq %%rdi, %5\n\t"
        "movq %%rbp, %6\n\t"
        "movq %%r8,  %7\n\t"
        "movq %%r9,  %8\n\t"
        "movq %%r10, %9\n\t"
        "movq %%r11, %10\n\t"
        "movq %%r12, %11\n\t"
        "movq %%r13, %12\n\t"
        "movq %%r14, %13\n\t"
        "movq %%r15, %14\n\t"
        "pushfq\n\t"
        "popq %15\n\t"
        "movw %%cs, %16\n\t"
        "movw %%ds, %17\n\t"
        "movw %%ss, %18\n\t"
        : "=m"(r_rax), "=m"(r_rbx), "=m"(r_rcx), "=m"(r_rdx),
          "=m"(r_rsi), "=m"(r_rdi), "=m"(r_rbp),
          "=m"(r_r8),  "=m"(r_r9),  "=m"(r_r10), "=m"(r_r11),
          "=m"(r_r12), "=m"(r_r13), "=m"(r_r14), "=m"(r_r15),
          "=m"(rflags),
          "=m"(cs), "=m"(ds), "=m"(ss)
        :
        : "memory"
    );

    // 2. Считываем системные регистры управления и MSR EFER (0xC0000080)
    __asm__ volatile (
        "movq %%cr0, %%rax\n\t"
        "movq %%rax, %0\n\t"
        "movq %%cr2, %%rax\n\t"
        "movq %%rax, %1\n\t"
        "movq %%cr3, %%rax\n\t"
        "movq %%rax, %2\n\t"
        "movq %%cr4, %%rax\n\t"
        "movq %%rax, %3\n\t"
        "movl $0xC0000080, %%ecx\n\t"
        "rdmsr\n\t"
        "shlq $32, %%rdx\n\t"
        "orq %%rdx, %%rax\n\t"
        "movq %%rax, %4\n\t"
        : "=m"(cr0), "=m"(cr2), "=m"(cr3), "=m"(cr4), "=m"(efer)
        :
        : "rax", "rcx", "rdx", "memory"
    );

    // Экран смерти — на видимый TTY: упасть могла задача фоновой консоли,
    // и тогда синий экран ушёл бы в невидимый буфер
    tty_console_force(tty_get_active_id());

    clear_screen(0x000088); 

    kputs("\n  :(  devOS x86_64 CRASH SCREEN - STOP CODE: ", 0xFFFFFF);
    bsod_print_hex64(error_code);
    kputs("\n\n", 0xFFFFFF);

    kputs("  * Description:     ", 0x55FF55);
    kputs(reason ? reason : "Unknown Error", 0xFFFFFF);
    kputs("\n", 0xFFFFFF);

    if (exc_no >= 0) {
        kputs("  * Exception:       ", 0xFFFF55);
        bsod_print_num(exc_no);
        kputs(" [", 0xAAAAAA);
        kputs(get_exception_name(exc_no), 0xFFFFFF);
        kputs("]\n", 0xAAAAAA);
    }

    // --- REGISTERS (3 колонки с точным выравниванием по 78 символов) ---
    kputs("\n  ------------------ CPU REGISTERS (x86_64) -------------------\n", 0x00FF88);
    kputs("  RIP = ", 0x55FFFF); bsod_print_hex64(fault_eip);
    kputs("  RSP = ", 0x55FFFF); bsod_print_hex64(fault_esp);
    kputs("  RBP = ", 0x55FFFF); bsod_print_hex64(r_rbp); kputs("\n", 0xFFFFFF);

    kputs("  RAX = ", 0x55FFFF); bsod_print_hex64(r_rax);
    kputs("  RBX = ", 0x55FFFF); bsod_print_hex64(r_rbx);
    kputs("  RCX = ", 0x55FFFF); bsod_print_hex64(r_rcx); kputs("\n", 0xFFFFFF);

    kputs("  RDX = ", 0x55FFFF); bsod_print_hex64(r_rdx);
    kputs("  RSI = ", 0x55FFFF); bsod_print_hex64(r_rsi);
    kputs("  RDI = ", 0x55FFFF); bsod_print_hex64(r_rdi); kputs("\n", 0xFFFFFF);

    kputs("  R8  = ", 0x55FFFF); bsod_print_hex64(r_r8);
    kputs("  R9  = ", 0x55FFFF); bsod_print_hex64(r_r9);
    kputs("  R10 = ", 0x55FFFF); bsod_print_hex64(r_r10); kputs("\n", 0xFFFFFF);

    kputs("  R11 = ", 0x55FFFF); bsod_print_hex64(r_r11);
    kputs("  R12 = ", 0x55FFFF); bsod_print_hex64(r_r12);
    kputs("  R13 = ", 0x55FFFF); bsod_print_hex64(r_r13); kputs("\n", 0xFFFFFF);

    kputs("  R14 = ", 0x55FFFF); bsod_print_hex64(r_r14);
    kputs("  R15 = ", 0x55FFFF); bsod_print_hex64(r_r15);
    kputs("  RFL = ", 0x55FFFF); bsod_print_hex64(rflags); kputs("\n", 0xFFFFFF);

    kputs("  CR0 = ", 0xAAAAAA); bsod_print_hex64(cr0);
    kputs("  CR2 = ", 0xFF5555); bsod_print_hex64(cr2);
    kputs("  CR3 = ", 0xAAAAAA); bsod_print_hex64(cr3); kputs("\n", 0xFFFFFF);

    kputs("  CR4 = ", 0xAAAAAA); bsod_print_hex64(cr4);
    kputs("  EFER= ", 0xAAAAAA); bsod_print_hex64(efer);
    kputs("  CS  = ", 0xAAAAAA); bsod_print_hex16(cs);
    if ((cs & 3) == 3) {
        kputs(" [RING 3]\n", 0xFFFF55);
    } else {
        kputs(" [RING 0]\n", 0x55FF55);
    }

    // --- CODE DUMP (16 байт инструкций по адресу RIP) ---
    kputs("\n  ------------------ CODE DUMP (RIP) ---------------------------\n  [RIP+00]: ", 0x00FF88);
    if (fault_eip >= 0x1000) {
        const uint8_t* code = (const uint8_t*)fault_eip;
        for (int i = 0; i < 16; i++) {
            bsod_print_hex8(code[i]);
            kputc(' ', 0xFFFFFF);
        }
    } else {
        kputs("[INVALID RIP ADDRESS]", 0xFF5555);
    }
    kputs("\n", 0xFFFFFF);

    // --- STACK DUMP (первые 4 квадрослова верхушки стека RSP) ---
    kputs("\n  ------------------ STACK DUMP (RSP) --------------------------\n", 0x00FF88);
    if (fault_esp >= 0x1000) {
        const uint64_t* stk = (const uint64_t*)fault_esp;
        kputs("  [RSP+00]: ", 0xAAAAAA); bsod_print_hex64(stk[0]);
        kputs("   [RSP+08]: ", 0xAAAAAA); bsod_print_hex64(stk[1]); kputs("\n", 0xFFFFFF);
        kputs("  [RSP+10]: ", 0xAAAAAA); bsod_print_hex64(stk[2]);
        kputs("   [RSP+18]: ", 0xAAAAAA); bsod_print_hex64(stk[3]); kputs("\n", 0xFFFFFF);
    } else {
        kputs("  [INVALID RSP ADDRESS]\n", 0xFF5555);
    }

    kputs("\n  FATAL KERNEL CRASH. System halted. Press [R] to reboot.", 0xFF5555);

    flush_buffer();

    while (inb(0x64) & 1) inb(0x60);
    while (1) {
        uint8_t st = inb(0x64);
        if (st & 1) {
            uint8_t data = inb(0x60);
            // Игнорируем пакеты мыши (бит 0x20) — иначе движение мыши выходило из BSOD!
            if (!(st & 0x20) && data == 0x13) { // 'R' — перезагрузка
                outb(0x64, 0xFE);
            }
        }
        __asm__ volatile("pause");
    }
}


// ---------------------------------------------------------------- отчёт о падении
static int cr_put(char* b, int p, int max, const char* s) {
    while (*s && p < max - 1) b[p++] = *s++;
    b[p] = 0;
    return p;
}
static int cr_hex(char* b, int p, int max, uint64_t v) {
    char t[20]; int n = 0;
    do { t[n++] = "0123456789abcdef"[v & 15]; v >>= 4; } while (v && n < 16);
    p = cr_put(b, p, max, "0x");
    while (n && p < max - 1) b[p++] = t[--n];
    b[p] = 0;
    return p;
}
static const char* cr_base(const char* path) {
    const char* b = path;
    for (const char* q = path; *q; q++) if (*q == '/') b = q + 1;
    return b;
}

void crash_report(uint64_t pid, int exc_no, uint64_t rip, uint64_t cr2, int worker) {
    task_t* t = sched_find_task(pid);
    const char* name = t ? (t->exe[0] ? cr_base(t->exe) : t->name) : "?";
    char body[200];
    int p = 0;
    p = cr_put(body, p, sizeof body, get_exception_name(exc_no));
    p = cr_put(body, p, sizeof body, worker ? " на рабочем ядре, " : ", ");
    const char* lib; uint64_t off;
    if (lib_where(pid, rip, &lib, &off)) {
        p = cr_put(body, p, sizeof body, cr_base(lib));
        p = cr_put(body, p, sizeof body, "+");
        p = cr_hex(body, p, sizeof body, off);
    } else {
        p = cr_put(body, p, sizeof body, "RIP ");
        p = cr_hex(body, p, sizeof body, rip);
    }
    if (exc_no == 14) {
        p = cr_put(body, p, sizeof body, ", адрес ");
        p = cr_hex(body, p, sizeof body, cr2);
    }
    char title[64];
    int q = cr_put(title, 0, sizeof title, name);
    cr_put(title, q, sizeof title, " завершилась с ошибкой");

    kputs("  [crash] ", 0xFF5555);
    kputs(title, 0xFFFFFF);
    kputs(": ", 0xFFFFFF);
    kputs(body, 0xFFFF55);
    kputs("\n", 0xFFFFFF);

    knotify_t n;
    knotify_fill(&n, "dialog-warning", title, body);
    n.timeout_s = 30;
    knotify_post(&n);
}

// Проба MSR: регистр может отсутствовать, и тогда rdmsr/wrmsr даёт #GP. Ядро
// на живом ноутбуке от этого падать не должно, поэтому перед обращением
// ставится флаг, а обработчик просто перешагивает инструкцию (обе -- по два
// байта: 0F 32 и 0F 30) и помечает попытку неудачной.
volatile int g_msr_probe = 0;
volatile int g_msr_fault = 0;

static const uint64_t* g_exc_frame = 0;

static void bsod_ser_puts(const char* s) {
    while (s && *s) {
        uint8_t st;
        do { __asm__ volatile("inb %1, %0" : "=a"(st) : "Nd"((uint16_t)0x3FD)); } while (!(st & 0x20));
        __asm__ volatile("outb %0, %1" :: "a"(*s++), "Nd"((uint16_t)0x3F8));
    }
}
static void bsod_ser_hex(uint64_t v) {
    const char* h = "0123456789abcdef";
    bsod_ser_puts("0x");
    for (int i = 60; i >= 0; i -= 4) {
        char c[2] = { h[(v >> i) & 0xF], 0 };
        bsod_ser_puts(c);
    }
}

void handle_cpu_exception(int exc_no, uint64_t fault_eip, uint64_t fault_esp, uint64_t fault_cs,
                          uint64_t* rip_slot) {
    if (exc_no == 13 && g_msr_probe && rip_slot) {   // #GP во время пробы MSR
        g_msr_probe = 0;
        g_msr_fault = 1;
        *rip_slot += 2;
        return;
    }
    uint64_t cr2 = 0;
    __asm__ volatile("mov %%cr2, %0" : "=r"(cr2));
    bsod_ser_puts("[EXC] #"); bsod_ser_hex((uint64_t)exc_no);
    bsod_ser_puts(" CS="); bsod_ser_hex(fault_cs);
    bsod_ser_puts(" RIP="); bsod_ser_hex(fault_eip);
    bsod_ser_puts(" RSP="); bsod_ser_hex(fault_esp);
    bsod_ser_puts(" CR2="); bsod_ser_hex(cr2);
    if ((fault_cs & 3) == 3 && vmm_user_range_ok(fault_esp, 8)) {
        bsod_ser_puts(" RET="); bsod_ser_hex(*(const uint64_t*)fault_esp);
    }
    bsod_ser_puts("\n");
    // Сбой самой программы — только если CPU был в Ring 3 (CS.RPL == 3). Сбой в Ring 0
    // посреди сисколла — ошибка ядра: убить процесс и жить дальше нельзя, ядро могло
    // держать fs_lock или быть на середине изменения своих структур.
    (void)g_user_mode_active;
    if ((fault_cs & 3) == 3) {
        kputs("\n  [devOS Guard] Crash caught in User Mode (Ring 3)!\n", 0xFF5555);
        kputs("  * Exception: ", 0xFFFF55);
        bsod_print_num(exc_no);
        kputs(" [", 0xAAAAAA);
        kputs(get_exception_name(exc_no), 0xFFFFFF);
        kputs("]\n", 0xAAAAAA);
        
        kputs("  * Fault RIP: ", 0x55FFFF);
        bsod_print_hex64(fault_eip);
        kputs("   Fault RSP: ", 0x55FFFF);
        bsod_print_hex64(fault_esp);
        kputs("\n", 0xFFFFFF);
        if (g_exc_frame) {
            kputs("  * ERR=", 0xAAAAAA); bsod_print_hex64(g_exc_frame[16]);
            kputs(" RDI=", 0xAAAAAA); bsod_print_hex64(g_exc_frame[9]);
            kputs(" RSI=", 0xAAAAAA); bsod_print_hex64(g_exc_frame[10]);
            kputs(" RDX=", 0xAAAAAA); bsod_print_hex64(g_exc_frame[11]);
            kputs("\n", 0xFFFFFF);
        }

        kputs("  * Action:    Process terminated. Safely returning to kernel shell.\n\n", 0x55FF55);
        flush_buffer();

        // return_from_user_mode() - это старый путь единого общего стека (до того,
        // как появились настоящие процессы со своим CR3/стеком через fork/spawn);
        // сейчас это пустая заглушка и сюда ничего не возвращало бы вообще.
        // Настоящее восстановление - ровно то же, что sys_exit/kill делают для
        // живого процесса: sched_exit_current не возвращается, родитель заберёт
        // код через wait()/waitpid().
        task_t* t = sched_get_current_task();
        if (t && t->is_process) {
            uint64_t cr2;
            __asm__ volatile ("mov %%cr2, %0" : "=r"(cr2));
            crash_report(t->pid, exc_no, fault_eip, cr2, 0);
            extern void sched_kill_thread_group(uint64_t tgid, uint64_t except_pid);
        task_t* cur = sched_get_current_task();
        if (cur) {
            uint64_t tg = cur->tgid ? cur->tgid : cur->pid;
            sched_kill_thread_group(tg, cur->pid);
        }
        sched_exit_current(-1);
        }
        return_from_user_mode(-1);   // страховка: недостижимо для настоящих процессов
        return;
    }

#if BSOD_ENABLED
    show_bsod("KERNEL_CRASH", 0x88880001, exc_no, fault_eip, fault_esp);
#else
    // Если BSOD отключен в конфиге, просто выводим короткое сообщение и зависаем на месте
    kputs("\n[KERNEL PANIC] System halted (BSOD disabled in config).\n", 0xFF5555);
    flush_buffer();
#endif

    __asm__ volatile ("cli; hlt");
    while (1);
}

void default_exception_handler(uint64_t* frame) {
    // Сбой на рабочем ядре — дело его программы, не ядра ОС (smp.c).
    // Если smp_ap_exception доставил POSIX-сигнал Linux-потоку, просто возвращаемся в iretq!
    if (smp_on_ap()) { smp_ap_exception(frame); return; }

    // Извлекаем данные из кадра прерывания, сформированного в interrupts.asm
    int      exc_no    = (int)frame[15];
    uint64_t fault_eip = frame[17];
    uint64_t fault_esp = frame[20];
    uint64_t fault_cs  = frame[18];

    // Stage 1 + Demand Paging: сначала пробуем ленивую подкачку файловой страницы (#PF),
    // затем доставку POSIX-сигналов (SIGSEGV/SIGFPE/SIGILL/SIGBUS/SIGTRAP) в Ring 3!
    if ((fault_cs & 3) == 3) {
        uint64_t cr2 = 0;
        if (exc_no == 14) {
            __asm__ volatile("mov %%cr2, %0" : "=r"(cr2));
            extern int linux_demand_page_fault(uint64_t cr2, uint64_t err_code);
            if (linux_demand_page_fault(cr2, frame[16])) {
                return;
            }
        }
        extern int linux_signal_deliver_exception(uint64_t* exc_frame, int exc_no, uint64_t cr2);
        if (linux_signal_deliver_exception(frame, exc_no, cr2)) {
            return;
        }
    }

    g_exc_frame = frame;
    handle_cpu_exception(exc_no, fault_eip, fault_esp, fault_cs, &frame[17]);
}