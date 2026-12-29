#ifndef LINUX_ABI_H
#define LINUX_ABI_H

#include <stdint.h>
#include <stddef.h>

// Снимок регистров на входе в linux_syscall_entry (порядок push сверху вниз).
typedef struct {
    uint64_t r15, r14, r13, r12, r11, r10, r9, r8;
    uint64_t rdi, rsi, rdx, rcx, rbx, rax, rbp;
    uint64_t rip, cs, rflags, rsp, ss;
} __attribute__((packed)) linux_regs_t;

// Главный диспетчер Linux x86_64 syscall (вызывается из user_mode.c)
int64_t linux_syscall_dispatch(linux_regs_t* r);

// Освободить все Linux-ресурсы процесса (memfd, Wayland-сокеты, сигналы) при exit/kill
void linux_abi_task_exit(int pid);

// Клонировать Linux-ресурсы (сигналы, Linux-FD) при fork()
void linux_abi_fork_clone(int parent_tgid, int child_tgid);

// Сбросить обработчики сигналов к SIG_DFL при execve()
void linux_abi_exec_reset(int tgid);

// Доставить исключение CPU (Ring 3) как POSIX-сигнал (SIGSEGV/SIGFPE/SIGILL/...).
// Возвращает 1, если кадр exc_frame перенаправлен на sa_handler.
int  linux_signal_deliver_exception(uint64_t* exc_frame, int exc_no, uint64_t cr2);

// Внутренний мост Wayland <-> desktop.prg (linux_wayland.c)
struct task;
int     wl_bridge_open(int pid);
void    wl_bridge_close(int handle);
void    wl_bridge_task_exit(int pid);
int64_t wl_bridge_write(struct task* me, int handle, const uint8_t* data, uint64_t len,
                        const int* shm_ids, int n_shms);
int64_t wl_bridge_read(struct task* me, int handle, uint8_t* dst, uint64_t max_len, int nonblock);
int     wl_bridge_poll(struct task* me, int handle, int timeout_ms);

#endif
