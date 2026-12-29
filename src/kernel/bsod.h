#ifndef BSOD_H
#define BSOD_H

#include <stdint.h>

typedef struct {
    uint64_t saved_esp;
    uint64_t saved_ebp;
    uint64_t is_running_jit;
} jit_crash_guard_t;

extern volatile jit_crash_guard_t g_jit_guard;

// 64-битная расширенная версия BSOD (R8-R15, CR4, EFER, Code Dump, Stack Dump)
void show_bsod(const char* reason, uint32_t error_code, int exc_no, uint64_t fault_eip, uint64_t fault_esp);

void handle_cpu_exception(int exc_no, uint64_t fault_eip, uint64_t fault_esp, uint64_t fault_cs,
                          uint64_t* rip_slot);

// Программа упала (Ring 3, на основном или рабочем ядре): строка в консоль и
// уведомление на рабочем столе — файл, смещение, исключение, адрес. Без него
// убитая сбоем программа просто исчезала: код выхода отрицательный, а окно
// ошибки рабочий стол показывает только для положительного.
void crash_report(uint64_t pid, int exc_no, uint64_t rip, uint64_t cr2, int worker);

// Безопасная проба MSR: см. комментарий в bsod.c
extern volatile int g_msr_probe;
extern volatile int g_msr_fault;

#endif // BSOD_H