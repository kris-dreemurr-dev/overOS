// =============================================================================
// linux_abi.c — слой совместимости Linux x86_64 POSIX ABI для overOS.
//
// Поддерживает:
//   * static-pie и динамические ELF64 через ld-linux-x86-64.so.2 (файловый mmap,
//     MAP_FIXED, fstat/newfstatat с реальными st_size/st_ino, pread64, mprotect,
//     arch_prctl с per-task FS_BASE, /proc/self/exe)
//   * консольные программы (write/writev/read/open/openat/close/uname/getpid/
//     clock_gettime/brk/getcwd/dup/dup2/fcntl/pipe2/eventfd2/epoll/futex)
//   * графические Wayland-клиенты (socket(AF_UNIX)/connect/sendmsg/recvmsg/poll +
//     memfd_create/ftruncate/mmap), транслируемые в протокол desktop.prg.
// =============================================================================

#include "linux_abi.h"
#include "sched.h"
#include "smp.h"
#include "ipc.h"
#include "tty.h"
#include "../fs/vfs.h"
#include "../fs/fs.h"
#include "../memory/pmm.h"
#include "../memory/vmm.h"
#include "../drivers/igpu.h"
#include "../drivers/hda.h"

extern uint32_t timer_ticks;
extern void sched_sleep_ms(uint32_t ms);
extern void kputs(const char* str, uint32_t color);
extern void flush_dirty(void);
extern int64_t drv_udp_call(uint64_t op, uint64_t arg1, uint64_t arg2);
extern uint8_t inb(uint16_t port);
extern void    outb(uint16_t port, uint8_t val);

static uint8_t cmos_read_reg(uint8_t reg) {
    outb(0x70, reg);
    return inb(0x71);
}
static uint8_t bcd_to_bin(uint8_t v) { return (uint8_t)((v & 0x0F) + ((v >> 4) * 10)); }

static int64_t rtc_unix_time_hw(void) {
    uint8_t sec = cmos_read_reg(0x00), min = cmos_read_reg(0x02), hr = cmos_read_reg(0x04);
    uint8_t day = cmos_read_reg(0x07), mon = cmos_read_reg(0x08), yr = cmos_read_reg(0x09);
    uint8_t regb = cmos_read_reg(0x0B);
    if (!(regb & 0x04)) {
        sec = bcd_to_bin(sec); min = bcd_to_bin(min); hr = bcd_to_bin(hr & 0x7F);
        day = bcd_to_bin(day); mon = bcd_to_bin(mon); yr = bcd_to_bin(yr);
    }
    int y = 2000 + (int)yr;
    static const int mdays[12] = { 31,28,31,30,31,30,31,31,30,31,30,31 };
    int64_t days = 0;
    for (int yy = 1970; yy < y; yy++)
        days += ((yy % 4 == 0 && yy % 100 != 0) || (yy % 400 == 0)) ? 366 : 365;
    int leap = ((y % 4 == 0 && y % 100 != 0) || (y % 400 == 0));
    for (int mm = 1; mm < (int)mon && mm <= 12; mm++)
        days += mdays[mm - 1] + (mm == 2 && leap ? 1 : 0);
    if (day > 0) days += (int64_t)(day - 1);
    return days * 86400LL + (int64_t)hr * 3600LL + (int64_t)min * 60LL + (int64_t)sec;
}

// Строго монотонные кэшированные часы realtime в миллисекундах (без скачков на границе секунды!).
static int64_t  s_rtc_base_unix = 0;
static uint32_t s_rtc_base_tick = 0;
static int      s_rtc_inited    = 0;

static int64_t rtc_unix_ms(void) {
    uint32_t now = *(volatile uint32_t*)&timer_ticks;
    if (!s_rtc_inited) {
        s_rtc_base_unix = rtc_unix_time_hw();
        s_rtc_base_tick = now;
        s_rtc_inited    = 1;
    }
    return s_rtc_base_unix * 1000LL + (int64_t)(uint32_t)(now - s_rtc_base_tick);
}

static int64_t rtc_unix_time(void) {
    return rtc_unix_ms() / 1000LL;
}

static inline int task_tgid(task_t* t) {
    if (!t) return 0;
    return (int)(t->tgid ? t->tgid : t->pid);
}

static inline int64_t net_drv_call(uint64_t op, uint64_t a1, uint64_t a2) {
    __asm__ volatile("sti");
    int64_t r = drv_udp_call(op, a1, a2);
    __asm__ volatile("cli");
    return r;
}

static inline uint16_t bswap16(uint16_t v) { return (uint16_t)((v >> 8) | (v << 8)); }
static inline uint32_t bswap32(uint32_t v) {
    return ((v & 0xFFU) << 24) | ((v & 0xFF00U) << 8) | ((v >> 8) & 0xFF00U) | ((v >> 24) & 0xFFU);
}

// --- Очередь ожидания futex (128 слотов с поколением gen против гонки переиспользования) ---
#define FUTEX_MAX_WAITERS 128
typedef struct {
    int      used;
    uint32_t gen;
    uint64_t cr3;
    uint64_t uaddr;
    task_t*  task;
} futex_waiter_t;
static futex_waiter_t s_futex_waiters[FUTEX_MAX_WAITERS];
static uint32_t       s_futex_gen = 1;

static volatile int s_linux_bkl = 0;
static inline void linux_bkl_lock(void) {
    while (__atomic_test_and_set(&s_linux_bkl, __ATOMIC_ACQUIRE)) {
        __asm__ volatile("pause" ::: "memory");
    }
}
static inline void linux_bkl_unlock(void) {
    __atomic_clear(&s_linux_bkl, __ATOMIC_RELEASE);
}

static volatile int s_ev_lock = 0;
static inline void ev_spin_lock(void) {
    while (__atomic_test_and_set(&s_ev_lock, __ATOMIC_ACQUIRE)) {
        __asm__ volatile("pause" ::: "memory");
    }
}
static inline void ev_spin_unlock(void) {
    __atomic_clear(&s_ev_lock, __ATOMIC_RELEASE);
}

static int futex_wake_addr(uint64_t cr3, uint64_t uaddr, int max_wake) {
    int woken = 0;
    ev_spin_lock();
    for (int i = 0; i < FUTEX_MAX_WAITERS && woken < max_wake; i++) {
        if (s_futex_waiters[i].used && s_futex_waiters[i].cr3 == cr3 && s_futex_waiters[i].uaddr == uaddr) {
            task_t* t = s_futex_waiters[i].task;
            s_futex_waiters[i].used = 0;
            if (t && t->state == TASK_SLEEPING) {
                t->wait_flags = 0;
                t->state = TASK_READY;
                woken++;
            }
        }
    }
    ev_spin_unlock();
    if (woken < max_wake) {
        woken += smp_wake_futex_aps(cr3, uaddr, max_wake - woken);
    }
    return woken;
}

static int futex_wait_addr(task_t* me, uint64_t uaddr, uint32_t expected, int timeout_ms) {
    if (!vmm_user_range_ok(uaddr, 4)) return -14;
    if (*(volatile uint32_t*)uaddr != expected) return -11; // EAGAIN
    if (timeout_ms == 0) return -110; // ETIMEDOUT
    int slot = -1;
    for (int i = 0; i < FUTEX_MAX_WAITERS; i++) {
        if (!s_futex_waiters[i].used) { slot = i; break; }
    }
    if (slot < 0) { sched_sleep_ms(1); return -11; }

    uint32_t my_gen = ++s_futex_gen;
    if (!my_gen) my_gen = ++s_futex_gen;
    s_futex_waiters[slot].gen   = my_gen;
    s_futex_waiters[slot].cr3   = me->cr3;
    s_futex_waiters[slot].uaddr = uaddr;
    s_futex_waiters[slot].task  = me;
    s_futex_waiters[slot].used  = 1;

    uint32_t start = timer_ticks;
    int timed_out = 0;
    while (s_futex_waiters[slot].used && s_futex_waiters[slot].gen == my_gen) {
        if (*(volatile uint32_t*)uaddr != expected) break;
        if (timeout_ms >= 0 && (int32_t)(timer_ticks - start) >= timeout_ms) {
            timed_out = 1;
            break;
        }
        uint32_t step = 1000; // при бесконечном ожидании — 1 Гц страховка вместо 200 Гц (5 мс)
        if (timeout_ms > 0) {
            int32_t rem = timeout_ms - (int32_t)(timer_ticks - start);
            if (rem <= 0) { timed_out = 1; break; }
            step = (uint32_t)rem;
        }
        me->wake_tick  = timer_ticks + step;
        me->wait_flags = WAIT_TIMER;
        me->state      = TASK_SLEEPING;
        __sync_synchronize();
        if (!s_futex_waiters[slot].used || s_futex_waiters[slot].gen != my_gen ||
            *(volatile uint32_t*)uaddr != expected) {
            me->state = TASK_RUNNING;
            me->wait_flags = 0;
            break;
        }
        sched_yield();
        me->wait_flags = 0;
    }
    if (s_futex_waiters[slot].gen == my_gen) s_futex_waiters[slot].used = 0;
    return timed_out ? -110 : 0; // -ETIMEDOUT при истечении таймаута
}

// Linux errno (отрицательные возвраты сисколлов)
#define L_ESRCH        3
#define L_ENOENT       2
#define L_EBADF        9
#define L_ECHILD       10
#define L_EAGAIN       11
#define L_ENOMEM       12
#define L_EFAULT       14
#define L_EEXIST       17
#define L_EINVAL       22
#define L_EMFILE       24
#define L_ENOSYS       38
#define L_ENOTSOCK     88
#define L_EAFNOSUPPORT 97
#define L_ECONNREFUSED 111

// --- Stage 1: POSIX-сигналы (per-tgid sigaction + per-tid sigmask/sigaltstack) ---
#define LINUX_NSIG       65
#define LINUX_SIG_PROCS  32
#define LINUX_SIG_THRDS  64

#define L_SA_SIGINFO     0x00000004ULL
#define L_SA_RESTORER    0x04000000ULL
#define L_SA_ONSTACK     0x08000000ULL
#define L_SA_RESETHAND   0x80000000ULL
#define L_SS_DISABLE     2

typedef struct {
    uint64_t sa_handler;
    uint64_t sa_flags;
    uint64_t sa_restorer;
    uint64_t sa_mask;
} linux_ksigaction_t;

typedef struct {
    int                used;
    int                tgid;
    linux_ksigaction_t actions[LINUX_NSIG];
} linux_sig_proc_t;

typedef struct {
    int      used;
    int      tid;
    uint64_t sigmask;
    uint64_t alt_sp;
    uint64_t alt_size;
    int32_t  alt_flags;
} linux_sig_thread_t;

static linux_sig_proc_t   s_sig_procs[LINUX_SIG_PROCS];
static linux_sig_thread_t s_sig_threads[LINUX_SIG_THRDS];

static linux_sig_proc_t* sig_proc_get(int tgid, int create) {
    if (tgid <= 0) return NULL;
    for (int i = 0; i < LINUX_SIG_PROCS; i++)
        if (s_sig_procs[i].used && s_sig_procs[i].tgid == tgid) return &s_sig_procs[i];
    if (!create) return NULL;
    for (int i = 0; i < LINUX_SIG_PROCS; i++) {
        if (!s_sig_procs[i].used) {
            uint8_t* p = (uint8_t*)&s_sig_procs[i];
            for (uint64_t k = 0; k < sizeof(linux_sig_proc_t); k++) p[k] = 0;
            s_sig_procs[i].used = 1;
            s_sig_procs[i].tgid = tgid;
            return &s_sig_procs[i];
        }
    }
    return NULL;
}

static linux_sig_thread_t* sig_thread_get(int tid, int create) {
    if (tid <= 0) return NULL;
    for (int i = 0; i < LINUX_SIG_THRDS; i++)
        if (s_sig_threads[i].used && s_sig_threads[i].tid == tid) return &s_sig_threads[i];
    if (!create) return NULL;
    for (int i = 0; i < LINUX_SIG_THRDS; i++) {
        if (!s_sig_threads[i].used) {
            s_sig_threads[i].used      = 1;
            s_sig_threads[i].tid       = tid;
            s_sig_threads[i].sigmask   = 0;
            s_sig_threads[i].alt_sp    = 0;
            s_sig_threads[i].alt_size  = 0;
            s_sig_threads[i].alt_flags = L_SS_DISABLE;
            return &s_sig_threads[i];
        }
    }
    return NULL;
}

// Специальные файловые дескрипторы Linux-слоя (не пересекаются с VFS 0..127)
#define LINUX_FD_BASE   200
#define LINUX_FD_SLOTS  128
#define PIPE_BUF_SIZE   4096
#define EPOLL_MAX_ITEMS 64

enum {
    LFD_NONE    = 0,
    LFD_MEMFD   = 1,
    LFD_WLSOCK  = 2,
    LFD_PIPE_R  = 3,
    LFD_PIPE_W  = 4,
    LFD_EVENTFD = 5,
    LFD_EPOLL   = 6,
    LFD_TCP     = 7,
    LFD_UDP     = 8,
    LFD_TIMERFD = 9,
    LFD_INOTIFY = 10,
    LFD_DRM     = 11,
    LFD_SND_PCM = 12,
    LFD_SND_CTL = 13,
    LFD_VFILE   = 14,
};

typedef struct {
    int      used;
    uint8_t  buf[PIPE_BUF_SIZE];
    uint32_t rpos, wpos, count;
    int      readers, writers;
} linux_pipe_t;

typedef struct {
    int      fd;
    uint32_t events;
    uint64_t data;
} epoll_item_t;

typedef struct {
    int          used;
    int          pid;
    int          fd;
    int          kind;
    int          shm_id;     // LFD_MEMFD
    uint64_t     size;       // LFD_MEMFD
    int          wl_handle;  // LFD_WLSOCK (-1 до connect)
    int          pipe_idx;   // LFD_PIPE_R / LFD_PIPE_W
    int          net_idx;    // LFD_TCP / LFD_UDP индекс в net.drv (-1 до connect/open)
    uint32_t     peer_ip;    // LFD_TCP / LFD_UDP (host-order)
    uint16_t     peer_port;
    uint64_t     ev_counter; // LFD_EVENTFD
    uint32_t     timer_exp;  // LFD_TIMERFD (timer_ticks когда сработает, 0 = выключен)
    uint32_t     timer_int;  // LFD_TIMERFD (интервал в мс)
    uint32_t     snd_rate;   // LFD_SND_PCM (Гц, по умолчанию 48000)
    int          snd_ch;     // LFD_SND_PCM (каналы, по умолчанию 2)
    int          snd_bits;   // LFD_SND_PCM (бит, по умолчанию 16)
    int          snd_open;   // LFD_SND_PCM (1 = hda_pcm_open вызван)
    const char*  vdata;      // LFD_VFILE (виртуальные системные файлы /sys/dmi, /etc/os-release)
    uint32_t     vlen;
    uint32_t     vpos;
    int          nonblock;
    int          ep_count;
    epoll_item_t ep_items[EPOLL_MAX_ITEMS];
} linux_fd_t;

static linux_fd_t   s_lfds[LINUX_FD_SLOTS];
static linux_pipe_t s_pipes[32];

static void abi_serial_putc(char c) {
    uint8_t st;
    do { __asm__ volatile("inb %1, %0" : "=a"(st) : "Nd"((uint16_t)0x3FD)); } while (!(st & 0x20));
    __asm__ volatile("outb %0, %1" :: "a"(c), "Nd"((uint16_t)0x3F8));
}
static void abi_serial_puts(const char* s) { while (s && *s) abi_serial_putc(*s++); }
static void abi_serial_u64(uint64_t v) {
    char b[24]; int n = 0;
    do { b[n++] = (char)('0' + (v % 10)); v /= 10; } while (v && n < 23);
    while (n) abi_serial_putc(b[--n]);
}
static uint8_t s_unimpl_seen[512];

// Анонимные и файловые mmap-области (между INTERP=0x440000000000 и SHM_BASE=0x500000000000)
#define LINUX_MMAP_BASE 0x0000480000000000ULL
typedef struct {
    int      pid;
    uint64_t next_va;
} linux_mm_t;

#define LINUX_MM_SLOTS 32
static linux_mm_t s_mms[LINUX_MM_SLOTS];

static uint64_t alloc_anon_va(int pid, uint64_t size) {
    uint64_t aligned = (size + 4095ULL) & ~4095ULL;
    if (aligned == 0) aligned = 4096;
    for (int i = 0; i < LINUX_MM_SLOTS; i++) {
        if (s_mms[i].pid == pid) {
            uint64_t r = s_mms[i].next_va;
            s_mms[i].next_va += aligned;
            return r;
        }
    }
    for (int i = 0; i < LINUX_MM_SLOTS; i++) {
        if (s_mms[i].pid == 0) {
            s_mms[i].pid = pid;
            s_mms[i].next_va = LINUX_MMAP_BASE + aligned;
            return LINUX_MMAP_BASE;
        }
    }
    return 0;
}

static linux_fd_t* lfd_find(int pid, int fd) {
    if (fd < LINUX_FD_BASE) return NULL;
    for (int i = 0; i < LINUX_FD_SLOTS; i++) {
        if (s_lfds[i].used && s_lfds[i].pid == pid && s_lfds[i].fd == fd)
            return &s_lfds[i];
    }
    return NULL;
}

static linux_fd_t* lfd_alloc(int pid, int kind) {
    int next_fd = -1;
    for (int candidate = LINUX_FD_BASE; candidate < LINUX_FD_BASE + LINUX_FD_SLOTS; candidate++) {
        if (!lfd_find(pid, candidate)) { next_fd = candidate; break; }
    }
    if (next_fd < 0) return NULL;
    for (int i = 0; i < LINUX_FD_SLOTS; i++) {
        if (!s_lfds[i].used) {
            s_lfds[i].used       = 1;
            s_lfds[i].pid        = pid;
            s_lfds[i].fd         = next_fd;
            s_lfds[i].kind       = kind;
            s_lfds[i].shm_id     = -1;
            s_lfds[i].size       = 0;
            s_lfds[i].wl_handle  = -1;
            s_lfds[i].pipe_idx   = -1;
            s_lfds[i].net_idx    = -1;
            s_lfds[i].peer_ip    = 0;
            s_lfds[i].peer_port  = 0;
            s_lfds[i].ev_counter = 0;
            s_lfds[i].nonblock   = 0;
            s_lfds[i].ep_count   = 0;
            return &s_lfds[i];
        }
    }
    return NULL;
}

static void lfd_free(struct task* me, linux_fd_t* s) {
    if (!s || !s->used) return;
    if (s->kind == LFD_WLSOCK && s->wl_handle >= 0) {
        wl_bridge_close(s->wl_handle);
    }
    if (s->kind == LFD_TCP && s->net_idx >= 0) {
        net_drv_call(13 /* OV_TCP_CLOSE */, (uint64_t)s->net_idx, 0);
    }
    if (s->kind == LFD_UDP && s->net_idx >= 0) {
        net_drv_call(2 /* OV_UDP_CLOSE */, (uint64_t)s->net_idx, 0);
    }
    if (s->kind == LFD_MEMFD && s->shm_id >= 0 && me) {
        // Не уничтожаем shm_id при close(dup_fd) в libwayland-client (F_DUPFD_CLOEXEC),
        // т.к. композитор desktop.prg держит отображение этого shm_id
    }
    if ((s->kind == LFD_PIPE_R || s->kind == LFD_PIPE_W) && s->pipe_idx >= 0 && s->pipe_idx < 32) {
        linux_pipe_t* p = &s_pipes[s->pipe_idx];
        if (s->kind == LFD_PIPE_R && p->readers > 0) p->readers--;
        if (s->kind == LFD_PIPE_W && p->writers > 0) p->writers--;
        if (p->readers == 0 && p->writers == 0) p->used = 0;
    }
    if (s->kind == LFD_SND_PCM && s->snd_open) {
        hda_pcm_close((uint64_t)s->pid);
        s->snd_open = 0;
    }
    s->used = 0;
    s->pid  = 0;
    s->fd   = 0;
    s->kind = LFD_NONE;
    s->shm_id = -1;
    s->wl_handle = -1;
    s->pipe_idx = -1;
}

void linux_abi_task_exit(int pid) {
    wl_bridge_task_exit(pid);
    for (int i = 0; i < LINUX_FD_SLOTS; i++) {
        if (s_lfds[i].used && s_lfds[i].pid == pid) {
            lfd_free(NULL, &s_lfds[i]);
        }
    }
    for (int i = 0; i < LINUX_MM_SLOTS; i++) {
        if (s_mms[i].pid == pid) {
            s_mms[i].pid = 0;
            s_mms[i].next_va = 0;
        }
    }
    for (int i = 0; i < LINUX_SIG_PROCS; i++) {
        if (s_sig_procs[i].used && s_sig_procs[i].tgid == pid) {
            s_sig_procs[i].used = 0;
            s_sig_procs[i].tgid = 0;
        }
    }
    for (int i = 0; i < LINUX_SIG_THRDS; i++) {
        if (s_sig_threads[i].used && s_sig_threads[i].tid == pid) {
            s_sig_threads[i].used = 0;
            s_sig_threads[i].tid  = 0;
        }
    }
}

void linux_abi_fork_clone(int parent_tgid, int child_tgid) {
    linux_sig_proc_t* sp = sig_proc_get(parent_tgid, 0);
    if (sp) {
        linux_sig_proc_t* sc = sig_proc_get(child_tgid, 1);
        if (sc) {
            for (int i = 0; i < LINUX_NSIG; i++) sc->actions[i] = sp->actions[i];
        }
    }
    // Клонируем next_va mmap-аллокатора
    for (int i = 0; i < LINUX_MM_SLOTS; i++) {
        if (s_mms[i].pid == parent_tgid) {
            for (int j = 0; j < LINUX_MM_SLOTS; j++) {
                if (s_mms[j].pid == 0) {
                    s_mms[j].pid = child_tgid;
                    s_mms[j].next_va = s_mms[i].next_va;
                    break;
                }
            }
            break;
        }
    }
    // Клонируем Linux-FD (pipe, eventfd и т.д.)
    for (int i = 0; i < LINUX_FD_SLOTS; i++) {
        if (s_lfds[i].used && s_lfds[i].pid == parent_tgid &&
            (s_lfds[i].kind == LFD_PIPE_R || s_lfds[i].kind == LFD_PIPE_W || s_lfds[i].kind == LFD_EVENTFD)) {
            for (int j = 0; j < LINUX_FD_SLOTS; j++) {
                if (!s_lfds[j].used) {
                    const uint8_t* sp_b = (const uint8_t*)&s_lfds[i];
                    uint8_t* dp_b = (uint8_t*)&s_lfds[j];
                    for (uint64_t b = 0; b < sizeof(linux_fd_t); b++) dp_b[b] = sp_b[b];
                    s_lfds[j].pid = child_tgid;
                    if (s_lfds[j].kind == LFD_PIPE_R && s_lfds[j].pipe_idx >= 0) s_pipes[s_lfds[j].pipe_idx].readers++;
                    if (s_lfds[j].kind == LFD_PIPE_W && s_lfds[j].pipe_idx >= 0) s_pipes[s_lfds[j].pipe_idx].writers++;
                    break;
                }
            }
        }
    }
}

void linux_abi_exec_reset(int tgid) {
    linux_sig_proc_t* sp = sig_proc_get(tgid, 0);
    if (sp) {
        for (int i = 1; i < LINUX_NSIG; i++) {
            // POSIX: SIG_IGN сохраняется, пользовательские обработчики сбрасываются в SIG_DFL
            if (sp->actions[i].sa_handler != 1ULL) {
                sp->actions[i].sa_handler  = 0;
                sp->actions[i].sa_flags    = 0;
                sp->actions[i].sa_restorer = 0;
                sp->actions[i].sa_mask     = 0;
            }
        }
    }
    for (int i = 0; i < LINUX_MM_SLOTS; i++) {
        if (s_mms[i].pid == tgid) {
            s_mms[i].next_va = 0x0000460000000000ULL;
            break;
        }
    }
}

// --- Доставка POSIX-сигнала (rt_sigframe на стеке Ring 3) ---
// Точные смещения Linux x86_64 glibc:
//   sizeof(ucontext_t) = 968, uc_mcontext.gregs = 40, uc_mcontext.fpregs = 224, uc_sigmask = 296
//   sizeof(siginfo_t)  = 128, si_signo = 0, si_errno = 4, si_code = 8, si_addr = 16
static int setup_rt_sigframe(task_t* me, int sig, int si_code, uint64_t si_addr,
                             uint64_t err_code, uint64_t trapno,
                             const linux_ksigaction_t* act,
                             uint64_t gregs_in[18], uint64_t* out_rip, uint64_t* out_rsp,
                             uint64_t* out_rdi, uint64_t* out_rsi, uint64_t* out_rdx,
                             uint64_t* out_rflags) {
    if (!me || !act || act->sa_handler <= 1ULL || !act->sa_restorer) return 0;

    linux_sig_thread_t* st = sig_thread_get((int)me->pid, 1);
    uint64_t base_sp = gregs_in[15]; // REG_RSP
    if ((act->sa_flags & L_SA_ONSTACK) && st && !(st->alt_flags & L_SS_DISABLE) &&
        st->alt_sp && st->alt_size >= 4096) {
        if (base_sp < st->alt_sp || base_sp >= st->alt_sp + st->alt_size)
            base_sp = st->alt_sp + st->alt_size;
    }

    // Отступаем 128 байт Red Zone и выравниваем: frame_rsp % 16 == 8 (SysV ABI при входе в handler)
    uint64_t sp = (base_sp - 128ULL) & ~15ULL;
    uint64_t frame_rsp = sp - 1608ULL; // 8 (pretcode) + 968 (ucontext) + 128 (siginfo) + 504 -> 1608
    if (frame_rsp < 0x10000ULL || !vmm_user_range_ok(frame_rsp, 1616ULL)) return 0;

    uint64_t uc_va = frame_rsp + 8ULL;
    uint64_t si_va = uc_va + 968ULL;
    uint64_t fp_va = si_va + 128ULL;

    uint8_t* fptr = (uint8_t*)frame_rsp;
    for (uint64_t i = 0; i < 1616ULL; i++) fptr[i] = 0;

    *(uint64_t*)frame_rsp = act->sa_restorer;

    // ucontext_t
    uint8_t* uc = (uint8_t*)uc_va;
    if (st) {
        *(uint64_t*)(uc + 16) = st->alt_sp;
        *(int32_t*) (uc + 24) = st->alt_flags;
        *(uint64_t*)(uc + 32) = st->alt_size;
        *(uint64_t*)(uc + 296) = st->sigmask;
    } else {
        *(int32_t*)(uc + 24) = L_SS_DISABLE;
    }
    uint64_t* gr = (uint64_t*)(uc + 40);
    for (int i = 0; i < 18; i++) gr[i] = gregs_in[i];
    gr[18] = 0x000000000000001BULL; // CSGSFS (CS=0x1B)
    gr[19] = err_code;              // REG_ERR
    gr[20] = trapno;                // REG_TRAPNO
    gr[21] = st ? st->sigmask : 0;  // REG_OLDMASK
    gr[22] = si_addr;               // REG_CR2
    *(uint64_t*)(uc + 224) = fp_va; // uc_mcontext.fpregs

    // siginfo_t
    uint8_t* si = (uint8_t*)si_va;
    *(int32_t*) (si + 0)  = sig;
    *(int32_t*) (si + 4)  = 0;
    *(int32_t*) (si + 8)  = si_code;
    *(uint64_t*)(si + 16) = si_addr;

    if (st) {
        st->sigmask |= act->sa_mask;
        if (!(act->sa_flags & 0x40000000ULL)) { // !SA_NODEFER
            if (sig >= 1 && sig <= 64) st->sigmask |= (1ULL << (sig - 1));
        }
        st->sigmask &= ~((1ULL << 8) | (1ULL << 18)); // SIGKILL/SIGSTOP не маскируются
    }

    *out_rip    = act->sa_handler;
    *out_rsp    = frame_rsp;
    *out_rdi    = (uint64_t)sig;
    *out_rsi    = si_va;
    *out_rdx    = uc_va;
    *out_rflags = (gregs_in[17] & ~0x400ULL) | 0x200ULL;
    return 1;
}

int linux_signal_deliver_exception(uint64_t* exc_frame, int exc_no, uint64_t cr2) {
    task_t* me = sched_get_current_task();
    if (!me || !me->is_process || !exc_frame) return 0;

    int sig = 0, si_code = 1;
    switch (exc_no) {
        case 14: sig = 11; si_code = (exc_frame[16] & 1) ? 2 : 1; break; // #PF -> SIGSEGV (ACCERR/MAPERR)
        case 13: sig = 11; si_code = 128; break;                         // #GP -> SIGSEGV (SI_KERNEL)
        case 0:  sig = 8;  si_code = 1; break;                           // #DE -> SIGFPE (FPE_INTDIV)
        case 16:
        case 19: sig = 8;  si_code = 7; break;                           // #MF/#XM -> SIGFPE
        case 6:  sig = 4;  si_code = 1; break;                           // #UD -> SIGILL
        case 3:  sig = 5;  si_code = 1; break;                           // #BP -> SIGTRAP
        case 17: sig = 7;  si_code = 1; break;                           // #AC -> SIGBUS
        default: return 0;
    }

    linux_sig_proc_t* sp = sig_proc_get(task_tgid(me), 0);
    if (!sp) return 0;
    linux_ksigaction_t act = sp->actions[sig];
    if (act.sa_handler <= 1ULL) return 0; // SIG_DFL / SIG_IGN -> стандартный crash

    // Снимаем все 18 регистров из кадра interrupts.asm
    uint64_t gregs[18];
    gregs[0]  = exc_frame[7];  // R8
    gregs[1]  = exc_frame[6];  // R9
    gregs[2]  = exc_frame[5];  // R10
    gregs[3]  = exc_frame[4];  // R11
    gregs[4]  = exc_frame[3];  // R12
    gregs[5]  = exc_frame[2];  // R13
    gregs[6]  = exc_frame[1];  // R14
    gregs[7]  = exc_frame[0];  // R15
    gregs[8]  = exc_frame[9];  // RDI
    gregs[9]  = exc_frame[10]; // RSI
    gregs[10] = exc_frame[8];  // RBP
    gregs[11] = exc_frame[13]; // RBX
    gregs[12] = exc_frame[11]; // RDX
    gregs[13] = exc_frame[14]; // RAX
    gregs[14] = exc_frame[12]; // RCX
    gregs[15] = exc_frame[20]; // RSP
    gregs[16] = exc_frame[17]; // RIP
    gregs[17] = exc_frame[19]; // RFLAGS

    uint64_t new_rip, new_rsp, new_rdi, new_rsi, new_rdx, new_rfl;
    if (!setup_rt_sigframe(me, sig, si_code, (exc_no == 14) ? cr2 : exc_frame[17],
                           exc_frame[16], (uint64_t)exc_no, &act, gregs,
                           &new_rip, &new_rsp, &new_rdi, &new_rsi, &new_rdx, &new_rfl)) {
        return 0;
    }

    if (act.sa_flags & L_SA_RESETHAND) sp->actions[sig].sa_handler = 0;

    exc_frame[17] = new_rip;
    exc_frame[20] = new_rsp;
    exc_frame[9]  = new_rdi;
    exc_frame[10] = new_rsi;
    exc_frame[11] = new_rdx;
    exc_frame[19] = new_rfl;
    return 1;
}

// Безопасное копирование строк / буферов
static void bzero_local(void* p, uint64_t n) {
    uint8_t* b = (uint8_t*)p;
    uint64_t q = n >> 3;
    if (q) {
        __asm__ volatile("rep stosq" : "+D"(b), "+c"(q) : "a"(0ULL) : "memory");
    }
    uint64_t rem = n & 7ULL;
    while (rem--) *b++ = 0;
}

static uint64_t cstr_len(const char* s) {
    uint64_t n = 0;
    while (s[n]) n++;
    return n;
}

static void copy_cstr(char* dst, const char* src, uint64_t max) {
    uint64_t i = 0;
    while (src[i] && i + 1 < max) { dst[i] = src[i]; i++; }
    dst[i] = '\0';
}

static int str_eq(const char* a, const char* b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static int str_contains(const char* hay, const char* needle) {
    for (int i = 0; hay[i]; i++) {
        int j = 0;
        while (needle[j] && hay[i + j] == needle[j]) j++;
        if (!needle[j]) return 1;
    }
    return 0;
}

static uint64_t hash_path_ino(const char* s) {
    uint64_t h = 1469598103934665603ULL;
    for (int i = 0; s && s[i]; i++) {
        h ^= (uint8_t)s[i];
        h *= 1099511628211ULL;
    }
    return h ? h : 1;
}

// Заполнение Linux x86_64 struct stat (144 байта)
static void fill_linux_stat(void* out, uint64_t ino, uint32_t mode, uint64_t size) {
    bzero_local(out, 144);
    uint8_t* b = (uint8_t*)out;
    *(uint64_t*)(b + 0)  = 1;                      // st_dev
    *(uint64_t*)(b + 8)  = ino ? ino : 1;          // st_ino (нужен ld.so для дедупликации .so)
    *(uint64_t*)(b + 16) = 1;                      // st_nlink
    *(uint32_t*)(b + 24) = mode;                   // st_mode
    *(int64_t*) (b + 48) = (int64_t)size;          // st_size
    *(int64_t*) (b + 56) = 4096;                   // st_blksize
    *(int64_t*) (b + 64) = (int64_t)((size + 511) / 512); // st_blocks
}

// --- Структуры Linux x86_64 ABI ---
typedef struct {
    void*    iov_base;
    uint64_t iov_len;
} linux_iovec_t;

typedef struct {
    void*          msg_name;
    uint32_t       msg_namelen;
    uint32_t       _pad0;
    linux_iovec_t* msg_iov;
    uint64_t       msg_iovlen;
    void*          msg_control;
    uint64_t       msg_controllen;
    int32_t        msg_flags;
    int32_t        _pad1;
} linux_msghdr_t;

typedef struct {
    uint64_t cmsg_len;
    int32_t  cmsg_level;
    int32_t  cmsg_type;
} linux_cmsghdr_t;

typedef struct {
    int32_t fd;
    int16_t events;
    int16_t revents;
} linux_pollfd_t;

typedef struct {
    uint32_t events;
    uint64_t data;
} __attribute__((packed)) linux_epoll_event_t;

typedef struct {
    int64_t tv_sec;
    int64_t tv_nsec;
} linux_timespec_t;

typedef struct {
    char sysname[65];
    char nodename[65];
    char release[65];
    char version[65];
    char machine[65];
    char domainname[65];
} linux_utsname_t;

typedef struct {
    uint16_t sun_family;
    char     sun_path[108];
} linux_sockaddr_un_t;

typedef struct {
    uint16_t sin_family;
    uint16_t sin_port;
    uint32_t sin_addr;
    uint8_t  sin_zero[8];
} __attribute__((packed)) linux_sockaddr_in_t;

typedef struct {
    uint32_t ip;
    uint16_t port;
    uint16_t len;
    uint8_t  data[1472];
} __attribute__((packed)) drv_udp_pkt_t;

// --- Реализация Linux-сисколлов ---
static int64_t lsys_read(task_t* me, int fd, void* buf, uint64_t count) {
    if (!buf && count) return -L_EFAULT;
    if (count && !vmm_user_range_ok((uint64_t)buf, count)) return -L_EFAULT;
    if (fd >= LINUX_FD_BASE) {
        linux_fd_t* s = lfd_find(task_tgid(me), fd);
        if (!s) return -L_EBADF;
        if (s->kind == LFD_WLSOCK) {
            if (s->wl_handle < 0) return -L_ECONNREFUSED;
            return wl_bridge_read(me, s->wl_handle, (uint8_t*)buf, count, s->nonblock);
        }
        if (s->kind == LFD_TCP) {
            if (s->net_idx < 0) return -L_ECONNREFUSED;
            if (count == 0) return 0;
            uint32_t cap = count > 65536 ? 65536 : (uint32_t)count;
            uint32_t start = timer_ticks;
            for (;;) {
                int64_t r = net_drv_call(12 /* OV_TCP_RECV */,
                                         ((uint64_t)(uint32_t)s->net_idx << 32) | cap, (uint64_t)buf);
                if (r > 0) return r;
                if (r < 0) return 0; // EOF / соединение закрыто
                if (s->nonblock) return -L_EAGAIN;
                if ((int32_t)(timer_ticks - start) >= 10000) return -L_EAGAIN;
                sched_sleep_ms(5);
            }
        }
        if (s->kind == LFD_UDP) {
            if (s->net_idx < 0) return -L_EINVAL;
            static drv_udp_pkt_t pkt;
            uint32_t start = timer_ticks;
            for (;;) {
                int64_t r = net_drv_call(4 /* OV_UDP_RECV */, (uint64_t)s->net_idx, (uint64_t)&pkt);
                if (r > 0) {
                    uint64_t n = (uint64_t)r < count ? (uint64_t)r : count;
                    for (uint64_t i = 0; i < n; i++) ((uint8_t*)buf)[i] = pkt.data[i];
                    return (int64_t)n;
                }
                if (s->nonblock) return -L_EAGAIN;
                if ((int32_t)(timer_ticks - start) >= 5000) return -L_EAGAIN;
                sched_sleep_ms(5);
            }
        }
        if (s->kind == LFD_PIPE_R && s->pipe_idx >= 0) {
            ev_spin_lock();
            linux_pipe_t* p = &s_pipes[s->pipe_idx];
            if (p->count == 0) {
                int eof = (p->writers == 0);
                ev_spin_unlock();
                return eof ? 0 : -L_EAGAIN;
            }
            uint64_t n = count < p->count ? count : p->count;
            uint8_t* dst = (uint8_t*)buf;
            for (uint64_t i = 0; i < n; i++) {
                dst[i] = p->buf[p->rpos];
                p->rpos = (p->rpos + 1) % PIPE_BUF_SIZE;
            }
            p->count -= (uint32_t)n;
            ev_spin_unlock();
            return (int64_t)n;
        }
        if (s->kind == LFD_EVENTFD) {
            if (count < 8) return -L_EINVAL;
            ev_spin_lock();
            if (s->ev_counter == 0) { ev_spin_unlock(); return -L_EAGAIN; }
            uint64_t val = s->ev_counter;
            s->ev_counter = 0;
            ev_spin_unlock();
            *(uint64_t*)buf = val;
            return 8;
        }
        if (s->kind == LFD_TIMERFD) {
            if (count < 8) return -L_EINVAL;
            if (s->timer_exp == 0) return -L_EAGAIN;
            uint32_t now = timer_ticks;
            if ((int32_t)(now - s->timer_exp) < 0) {
                if (s->nonblock) return -L_EAGAIN;
                while (s->timer_exp != 0 && (int32_t)(timer_ticks - s->timer_exp) < 0) {
                    sched_sleep_ms(5);
                }
                if (s->timer_exp == 0) return -L_EAGAIN;
                now = timer_ticks;
            }
            uint64_t exp = 1;
            if (s->timer_int > 0) {
                uint32_t over = (uint32_t)(now - s->timer_exp);
                exp += (uint64_t)(over / s->timer_int);
                s->timer_exp += (uint32_t)(exp * s->timer_int);
            } else {
                s->timer_exp = 0; // однократный таймер — снимаем готовность POLLIN!
            }
            *(uint64_t*)buf = exp;
            return 8;
        }
        if (s->kind == LFD_VFILE && s->vdata) {
            if (s->vpos >= s->vlen) return 0;
            uint32_t avail = s->vlen - s->vpos;
            uint64_t n = count < avail ? count : avail;
            uint8_t* dst = (uint8_t*)buf;
            for (uint64_t i = 0; i < n; i++) dst[i] = (uint8_t)s->vdata[s->vpos + i];
            s->vpos += (uint32_t)n;
            return (int64_t)n;
        }
        return -L_EINVAL;
    }
    int64_t r = vfs_sys_read(fd, buf, count);
    return r < 0 ? -L_EBADF : r;
}

static int64_t lsys_write(task_t* me, int fd, const void* buf, uint64_t count) {
    if (!buf && count) return -L_EFAULT;
    if (count && !vmm_user_range_ok((uint64_t)buf, count)) return -L_EFAULT;
    if (fd >= LINUX_FD_BASE) {
        linux_fd_t* s = lfd_find(task_tgid(me), fd);
        if (!s) return -L_EBADF;
        if (s->kind == LFD_WLSOCK) {
            if (s->wl_handle < 0) return -L_ECONNREFUSED;
            return wl_bridge_write(me, s->wl_handle, (const uint8_t*)buf, count, NULL, 0);
        }
        if (s->kind == LFD_TCP) {
            if (s->net_idx < 0) return -L_ECONNREFUSED;
            uint32_t len = count > 65536 ? 65536 : (uint32_t)count;
            int64_t r = net_drv_call(11 /* OV_TCP_SEND */,
                                     ((uint64_t)(uint32_t)s->net_idx << 32) | len, (uint64_t)buf);
            return r < 0 ? -L_ECONNREFUSED : r;
        }
        if (s->kind == LFD_UDP && s->net_idx >= 0 && s->peer_ip && s->peer_port) {
            static drv_udp_pkt_t pkt;
            uint32_t n = count > 1472 ? 1472 : (uint32_t)count;
            pkt.ip = s->peer_ip; pkt.port = s->peer_port; pkt.len = (uint16_t)n;
            for (uint32_t i = 0; i < n; i++) pkt.data[i] = ((const uint8_t*)buf)[i];
            int64_t r = net_drv_call(3 /* OV_UDP_SEND */, (uint64_t)s->net_idx, (uint64_t)&pkt);
            return r < 0 ? -L_EINVAL : r;
        }
        if (s->kind == LFD_PIPE_W && s->pipe_idx >= 0) {
            ev_spin_lock();
            linux_pipe_t* p = &s_pipes[s->pipe_idx];
            uint32_t space = PIPE_BUF_SIZE - p->count;
            if (space == 0) { ev_spin_unlock(); return -L_EAGAIN; }
            uint64_t n = count < space ? count : space;
            const uint8_t* src = (const uint8_t*)buf;
            for (uint64_t i = 0; i < n; i++) {
                p->buf[p->wpos] = src[i];
                p->wpos = (p->wpos + 1) % PIPE_BUF_SIZE;
            }
            p->count += (uint32_t)n;
            ev_spin_unlock();
            sched_wake_poll((uint64_t)task_tgid(me));
            return (int64_t)n;
        }
        if (s->kind == LFD_EVENTFD) {
            if (count < 8) return -L_EINVAL;
            uint64_t add = *(const uint64_t*)buf;
            ev_spin_lock();
            s->ev_counter += add;
            ev_spin_unlock();
            sched_wake_poll((uint64_t)task_tgid(me));
            return 8;
        }
        if (s->kind == LFD_SND_PCM) {
            uint64_t owner = (uint64_t)task_tgid(me);
            if (!s->snd_open) {
                hda_ensure_init();
                if (hda_pcm_open(s->snd_rate ? s->snd_rate : 48000,
                                 s->snd_ch ? s->snd_ch : 2,
                                 s->snd_bits ? s->snd_bits : 16, owner) == 0)
                    s->snd_open = 1;
            }
            if (!s->snd_open) return (int64_t)count; // без HDA (headless QEMU) не роняем игру
            int w = hda_pcm_write(buf, (uint32_t)(count > 65536 ? 65536 : count), owner);
            return w >= 0 ? (int64_t)w : (int64_t)count;
        }
        return -L_EINVAL;
    }
    if ((fd == 1 || fd == 2) && me && me->tty_id <= 0 && ipc_lookup("desktop") > 0) {
        // Буферизуем логи в ОЗУ и сбрасываем в /tmp/app.log только раз в 4 КБ,
        // чтобы не тормозить рабочий стол синхронными записями на USB на каждой строке!
        static uint8_t s_log_buf[32768];
        static uint32_t s_log_len = 0;
        static uint32_t s_log_flushed = 0;
        const uint8_t* src = (const uint8_t*)buf;
        uint32_t add = (count > 2048) ? 2048 : (uint32_t)count;
        if (s_log_len + add > sizeof(s_log_buf)) { s_log_len = 0; s_log_flushed = 0; }
        for (uint32_t i = 0; i < add; i++) s_log_buf[s_log_len++] = src[i];
        if (s_log_len - s_log_flushed >= 4096) {
            s_log_flushed = s_log_len;
            fs_lock();
            if (!fs_dir_exists("/tmp")) fs_make_folder("/tmp");
            fs_write_file("/tmp/app.log", s_log_buf, s_log_len);
            fs_unlock();
        }
        return (int64_t)count;
    }
    int64_t r = vfs_sys_write(fd, buf, count);
    if ((fd == 1 || fd == 2) && r > 0) flush_dirty();
    return r < 0 ? -L_EBADF : r;
}

static int abi_prefix(const char* s, const char* p) {
    while (*p) { if (*s++ != *p++) return 0; }
    return 1;
}

static const char* lsys_vfile_lookup(const char* path) {
    if (!path) return NULL;
    if (str_eq(path, "/sys/devices/virtual/dmi/id/product_name") ||
        str_eq(path, "/sys/class/dmi/id/product_name") ||
        str_eq(path, "/sys/devices/virtual/dmi/id/board_name") ||
        str_eq(path, "/sys/class/dmi/id/board_name") ||
        str_eq(path, "/etc/hostname")) {
        return "overOS\n";
    }
    if (str_eq(path, "/etc/machine-info")) {
        return "PRETTY_HOSTNAME=\"overOS\"\n";
    }
    if (str_eq(path, "/etc/os-release") || str_eq(path, "/usr/lib/os-release")) {
        return "PRETTY_NAME=\"overOS 2.0\"\nNAME=\"overOS\"\nID=overos\nVERSION=\"2.0\"\n";
    }
    if (str_eq(path, "/etc/hosts")) {
        return "127.0.0.1 localhost overos overOS\n";
    }
    return NULL;
}

static int64_t lsys_open_path(task_t* me, const char* path, uint32_t flags) {
    // Виртуальные идентификационные файлы ОС (Telegram Desktop -> "overOS", QSysInfo, JVM hosts)
    if (me) {
        const char* vd = lsys_vfile_lookup(path);
        if (vd) {
            linux_fd_t* s = lfd_alloc(task_tgid(me), LFD_VFILE);
            if (!s) return -L_EMFILE;
            s->vdata = vd;
            s->vlen  = (uint32_t)cstr_len(vd);
            s->vpos  = 0;
            return s->fd;
        }
    }
    // Qt6 / Wayland клиенты создают SHM-буферы окна через open("/run/user/0/...", O_CREAT) + fallocate/ftruncate + mmap!
    if (me && (flags & 0x40) && abi_prefix(path, "/run/user/")) {
        linux_fd_t* s = lfd_alloc(task_tgid(me), LFD_MEMFD);
        if (!s) return -L_EMFILE;
        return s->fd;
    }
    // Stage 3B: Linux DRM/GEM мост поверх встроенного драйвера Intel iGPU (src/drivers/igpu.c)
    if (me && (str_eq(path, "/dev/dri/renderD128") || str_eq(path, "/dev/dri/card0"))) {
        if (!igpu_available()) return -L_ENOENT;
        linux_fd_t* s = lfd_alloc(task_tgid(me), LFD_DRM);
        if (!s) return -L_EMFILE;
        return s->fd;
    }
    // Stage 4B: ALSA PCM + OSS (/dev/snd/pcmC0D0p, /dev/dsp) и ALSA control (/dev/snd/controlC0)
    if (me && (str_eq(path, "/dev/snd/pcmC0D0p") || str_eq(path, "/dev/dsp") || str_eq(path, "/dev/audio"))) {
        linux_fd_t* s = lfd_alloc(task_tgid(me), LFD_SND_PCM);
        if (!s) return -L_EMFILE;
        s->snd_rate = 48000; s->snd_ch = 2; s->snd_bits = 16; s->snd_open = 0;
        hda_ensure_init();
        return s->fd;
    }
    if (me && str_eq(path, "/dev/snd/controlC0")) {
        linux_fd_t* s = lfd_alloc(task_tgid(me), LFD_SND_CTL);
        if (!s) return -L_EMFILE;
        hda_ensure_init();
        return s->fd;
    }
    // Нормализуем путь (убираем // и завершающий /)
    char clean[512];
    int cn = 0;
    for (const char* p = path; p && *p && cn < 511; p++) {
        if (*p == '/' && cn > 0 && clean[cn - 1] == '/') continue;
        clean[cn++] = *p;
    }
    while (cn > 1 && clean[cn - 1] == '/') cn--;
    clean[cn] = '\0';
    path = clean;

    // O_CREAT | O_EXCL: если файл уже существует — вернуть -EEXIST (нужно для Qt QSaveFile/QTemporaryFile)
    if ((flags & 0x40) && (flags & 0x80)) {
        fs_lock();
        int exists = fs_file_exists(path) || fs_dir_exists(path);
        fs_unlock();
        if (exists) return -L_EEXIST;
    }
    // O_TRUNC (0x200) на существующем файле
    if ((flags & 0x200) && ((flags & 3) == 1 || (flags & 3) == 2)) {
        fs_lock();
        if (fs_file_exists(path)) fs_write_file(path, "", 0);
        fs_unlock();
    }
    // Преобразуем Linux-флаги в флаги VFS
    uint32_t vflags = flags & 3;
    if (flags & 0x40) vflags |= O_CREAT;
    int fd = vfs_sys_open(path, vflags);
    if (fd >= 0 && (flags & 0x400)) { // O_APPEND
        vfs_sys_lseek(fd, 0, 2); // SEEK_END
    }
    return fd < 0 ? -L_ENOENT : fd;
}

// Stage 3B: DRM/GEM ioctl диспетчер поверх src/drivers/igpu.c
static int64_t lsys_drm_ioctl(task_t* me, uint64_t req, uint64_t arg) {
    if (!me || !igpu_available()) return -L_EINVAL;
    uint32_t nr = (uint32_t)(req & 0xFFU);
    if (nr == 0x00) { // DRM_IOCTL_VERSION
        if (!arg || !vmm_user_range_ok(arg, 64)) return -L_EFAULT;
        uint8_t* v = (uint8_t*)arg;
        *(int32_t*)(v + 0) = 1; // major
        *(int32_t*)(v + 4) = 6; // minor
        *(int32_t*)(v + 8) = 0; // patchlevel
        const char* name = "i915";
        const char* date = "20261230";
        const char* desc = "overOS Intel iGPU DRM/GEM";
        uint64_t nlen = *(uint64_t*)(v + 16), nptr = *(uint64_t*)(v + 24);
        uint64_t dlen = *(uint64_t*)(v + 32), dptr = *(uint64_t*)(v + 40);
        uint64_t slen = *(uint64_t*)(v + 48), sptr = *(uint64_t*)(v + 56);
        *(uint64_t*)(v + 16) = 4;
        *(uint64_t*)(v + 32) = 8;
        *(uint64_t*)(v + 48) = 25;
        if (nptr && nlen && vmm_user_range_ok(nptr, nlen)) copy_cstr((char*)nptr, name, nlen);
        if (dptr && dlen && vmm_user_range_ok(dptr, dlen)) copy_cstr((char*)dptr, date, dlen);
        if (sptr && slen && vmm_user_range_ok(sptr, slen)) copy_cstr((char*)sptr, desc, slen);
        return 0;
    }
    if (nr == 0x0C) { // DRM_IOCTL_GET_CAP
        if (!arg || !vmm_user_range_ok(arg, 16)) return -L_EFAULT;
        uint64_t* cap = (uint64_t*)arg;
        if (cap[0] == 1) cap[1] = 1;      // DRM_CAP_DUMB_BUFFER
        else if (cap[0] == 6) cap[1] = 1; // DRM_CAP_TIMESTAMP_MONOTONIC
        else cap[1] = 0;
        return 0;
    }
    if (nr == 0x09) { // DRM_IOCTL_GEM_CLOSE
        if (!arg || !vmm_user_range_ok(arg, 8)) return -L_EFAULT;
        uint32_t handle = *(const uint32_t*)arg;
        return igpu_bo_destroy(handle, task_tgid(me), me->cr3) >= 0 ? 0 : -L_EINVAL;
    }
    if (nr == 0x46) { // DRM_IOCTL_I915_GETPARAM
        if (!arg || !vmm_user_range_ok(arg, 16)) return -L_EFAULT;
        int32_t param = *(const int32_t*)arg;
        uint64_t vptr = *(const uint64_t*)(arg + 8);
        if (!vptr || !vmm_user_range_ok(vptr, 4)) return -L_EFAULT;
        int32_t val = 0;
        if (param == 4) val = 0x0416;      // I915_PARAM_CHIPSET_ID (Intel Haswell Mobile GT2)
        else if (param == 5) val = 1;      // HAS_GEM
        else if (param == 11) val = 1;     // HAS_BLT
        *(int32_t*)vptr = val;
        return 0;
    }
    if (nr == 0x5B) { // DRM_IOCTL_I915_GEM_CREATE
        if (!arg || !vmm_user_range_ok(arg, 16)) return -L_EFAULT;
        uint64_t sz = *(const uint64_t*)arg;
        igpu_bo_t bo;
        bo.size = sz; bo.va = 0; bo.handle = 0; bo.pad = 0;
        if (igpu_bo_create(&bo, task_tgid(me), me->cr3) != 0) return -L_ENOMEM;
        *(uint64_t*)(arg + 0) = bo.size;
        *(uint32_t*)(arg + 8) = bo.handle;
        return 0;
    }
    return -L_EINVAL;
}

// Stage 4B: ALSA PCM / ALSA Control / OSS /dev/dsp ioctl диспетчер поверх src/drivers/hda.c
static int64_t lsys_snd_ioctl(task_t* me, linux_fd_t* s, uint64_t req, uint64_t arg) {
    if (!me || !s) return -L_EBADF;
    uint32_t type = (uint32_t)((req >> 8) & 0xFFU);
    uint32_t nr   = (uint32_t)(req & 0xFFU);
    uint64_t owner = (uint64_t)task_tgid(me);

    if (s->kind == LFD_SND_CTL && type == 'U') {
        if (nr == 0x00 && arg && vmm_user_range_ok(arg, 4)) { // SNDRV_CTL_IOCTL_PVERSION
            *(int32_t*)arg = 0x00020009;
            return 0;
        }
        if (nr == 0x01 && arg && vmm_user_range_ok(arg, 376)) { // SNDRV_CTL_IOCTL_CARD_INFO
            bzero_local((void*)arg, 376);
            uint8_t* b = (uint8_t*)arg;
            *(int32_t*)(b + 0) = 0; // card 0
            copy_cstr((char*)(b + 8),  "overOSHDA", 16);
            copy_cstr((char*)(b + 24), "HDA-Intel", 16);
            copy_cstr((char*)(b + 40), "overOS Intel HDA", 32);
            return 0;
        }
        return 0;
    }
    if (s->kind == LFD_SND_PCM) {
        if (type == 'P') { // OSS /dev/dsp ioctls
            if (nr == 0x05 && arg && vmm_user_range_ok(arg, 4)) { // SNDCTL_DSP_SETFMT
                *(int32_t*)arg = 0x10; s->snd_bits = 16; return 0;
            }
            if (nr == 0x06 && arg && vmm_user_range_ok(arg, 4)) { // SNDCTL_DSP_CHANNELS
                int ch = *(int32_t*)arg;
                s->snd_ch = (ch == 1 || ch == 2) ? ch : 2;
                *(int32_t*)arg = s->snd_ch;
                return 0;
            }
            if (nr == 0x02 && arg && vmm_user_range_ok(arg, 4)) { // SNDCTL_DSP_SPEED
                int r = *(int32_t*)arg;
                s->snd_rate = (r >= 8000 && r <= 96000) ? (uint32_t)r : 48000U;
                *(int32_t*)arg = (int32_t)s->snd_rate;
                return 0;
            }
            if (nr == 0x0C && arg && vmm_user_range_ok(arg, 16)) { // SNDCTL_DSP_GETOSPACE
                int32_t* o = (int32_t*)arg;
                o[0] = 8; o[1] = 8; o[2] = 4096; o[3] = 32768;
                return 0;
            }
            if (nr == 0x00 && s->snd_open) { hda_pcm_flush(owner); return 0; } // SNDCTL_DSP_RESET
            return 0;
        }
        if (type == 'A') { // ALSA PCM ioctls
            if (nr == 0x00 && arg && vmm_user_range_ok(arg, 4)) { // SNDRV_PCM_IOCTL_PVERSION
                *(int32_t*)arg = 0x0002000F;
                return 0;
            }
            if (nr == 0x01 && arg && vmm_user_range_ok(arg, 288)) { // SNDRV_PCM_IOCTL_INFO
                bzero_local((void*)arg, 288);
                uint8_t* b = (uint8_t*)arg;
                copy_cstr((char*)(b + 16), "overOS HDA", 64);
                copy_cstr((char*)(b + 80), "Intel HDA PCM", 80);
                *(uint32_t*)(b + 208) = 1; // subdevices_count
                *(uint32_t*)(b + 212) = 1; // subdevices_avail
                return 0;
            }
            if (nr == 0x11) { // SNDRV_PCM_IOCTL_HW_PARAMS
                if (!s->snd_open && hda_pcm_open(s->snd_rate, s->snd_ch, s->snd_bits, owner) == 0)
                    s->snd_open = 1;
                return 0;
            }
            if (nr == 0x43 && s->snd_open) { hda_pcm_flush(owner); return 0; } // DROP
            if (nr == 0x50 && arg && vmm_user_range_ok(arg, 24)) { // SNDRV_PCM_IOCTL_WRITEI_FRAMES
                typedef struct { int64_t result; void* buf; uint64_t frames; } snd_xferi_t;
                snd_xferi_t* x = (snd_xferi_t*)arg;
                uint32_t fb = (uint32_t)(s->snd_ch * (s->snd_bits / 8));
                if (!fb) fb = 4;
                uint64_t bytes = x->frames * fb;
                if (bytes && x->buf && vmm_user_range_ok((uint64_t)x->buf, bytes)) {
                    if (!s->snd_open && hda_pcm_open(s->snd_rate, s->snd_ch, s->snd_bits, owner) == 0)
                        s->snd_open = 1;
                    if (s->snd_open) {
                        int w = hda_pcm_write(x->buf, (uint32_t)(bytes > 65536 ? 65536 : bytes), owner);
                        x->result = (w >= 0) ? (int64_t)(w / (int)fb) : (int64_t)x->frames;
                    } else {
                        x->result = (int64_t)x->frames;
                    }
                    return 0;
                }
                return -L_EFAULT;
            }
            return 0;
        }
    }
    return -L_EINVAL;
}

static int64_t lsys_brk(task_t* me, uint64_t new_brk) {
    if (!me) return -L_ENOMEM;
    task_t* leader = (me->is_thread && me->tgid) ? sched_find_task(me->tgid) : me;
    if (!leader) leader = me;
    if (new_brk == 0 || new_brk < leader->heap_start) return (int64_t)leader->heap_end;
    if (new_brk > 0x000043F000000000ULL) return (int64_t)leader->heap_end;

    uint64_t old_end = (leader->heap_end + 4095ULL) & ~4095ULL;
    uint64_t new_end = (new_brk + 4095ULL) & ~4095ULL;
    uint64_t* pml4 = (uint64_t*)leader->cr3;

    if (new_end > old_end) {
        for (uint64_t va = old_end; va < new_end; va += 4096) {
            void* phys = pmm_alloc_page();
            if (!phys) return (int64_t)leader->heap_end;
            bzero_local((void*)PHYS_TO_VIRT(phys), 4096);
            if (!vmm_map_page(pml4, va, (uint64_t)phys, VMM_FLAG_USER | VMM_FLAG_WRITABLE)) {
                pmm_free_page(phys);
                return (int64_t)leader->heap_end;
            }
        }
    }
    leader->heap_end = new_brk;
    return (int64_t)leader->heap_end;
}

// =============================================================================
// Demand Paging (ленивая подкачка страниц по #PF для крупных ELF и mmap(fd))
// Вместо чтения всех 266 МБ telegram.elf + 32 МБ libicudata.so с USB при старте,
// страницы подгружаются кластерами по 64 КБ только при реальном обращении!
// =============================================================================
#define LINUX_MAX_VMAS 256

typedef struct {
    uint64_t cr3;
    uint64_t va_start;
    uint64_t va_end;
    uint64_t file_off;
    uint64_t file_end;
    uint32_t vmm_flags;
    char     path[128];
    uint8_t  used;
} linux_vma_t;

static linux_vma_t s_vmas[LINUX_MAX_VMAS];
static uint8_t     s_dp_buf[262144] __attribute__((aligned(64)));

void linux_vma_clear(uint64_t cr3) {
    for (int i = 0; i < LINUX_MAX_VMAS; i++) {
        if (s_vmas[i].used && s_vmas[i].cr3 == cr3) s_vmas[i].used = 0;
    }
}

void linux_vma_unmap(uint64_t cr3, uint64_t va_start, uint64_t va_end) {
    for (int i = 0; i < LINUX_MAX_VMAS; i++) {
        if (!s_vmas[i].used || s_vmas[i].cr3 != cr3) continue;
        uint64_t s = s_vmas[i].va_start, e = s_vmas[i].va_end;
        if (va_end <= s || va_start >= e) continue;
        if (va_start <= s && va_end >= e) {
            s_vmas[i].used = 0;
        } else if (va_start <= s) {
            uint64_t delta = va_end - s;
            s_vmas[i].va_start = va_end;
            s_vmas[i].file_off += delta;
        } else if (va_end >= e) {
            s_vmas[i].va_end = va_start;
        } else {
            int free_slot = -1;
            for (int k = 0; k < LINUX_MAX_VMAS; k++) if (!s_vmas[k].used) { free_slot = k; break; }
            if (free_slot >= 0) {
                s_vmas[free_slot] = s_vmas[i];
                s_vmas[free_slot].va_start = va_end;
                s_vmas[free_slot].file_off += (va_end - s);
            }
            s_vmas[i].va_end = va_start;
        }
    }
}

int linux_vma_register(uint64_t cr3, uint64_t va_start, uint64_t va_end,
                       uint64_t file_off, uint64_t file_len, uint32_t vmm_flags, const char* path) {
    if (va_end <= va_start || !path || !path[0]) return 0;
    linux_vma_unmap(cr3, va_start, va_end);
    for (int i = 0; i < LINUX_MAX_VMAS; i++) {
        if (!s_vmas[i].used) {
            s_vmas[i].cr3       = cr3;
            s_vmas[i].va_start  = va_start;
            s_vmas[i].va_end    = va_end;
            s_vmas[i].file_off  = file_off;
            s_vmas[i].file_end  = file_off + file_len;
            s_vmas[i].vmm_flags = vmm_flags;
            copy_cstr(s_vmas[i].path, path, sizeof(s_vmas[i].path));
            s_vmas[i].used      = 1;
            return 1;
        }
    }
    return 0;
}

static linux_vma_t* linux_vma_find(uint64_t cr3, uint64_t va) {
    for (int i = 0; i < LINUX_MAX_VMAS; i++) {
        if (s_vmas[i].used && s_vmas[i].cr3 == cr3 &&
            va >= s_vmas[i].va_start && va < s_vmas[i].va_end) {
            return &s_vmas[i];
        }
    }
    return NULL;
}

int linux_demand_page_fault(uint64_t cr2, uint64_t err_code) {
    if (err_code & 1ULL) return 0;
    task_t* me = sched_get_current_task();
    if (!me || !me->cr3) return 0;
    linux_vma_t* vma = linux_vma_find(me->cr3, cr2);
    if (!vma) return 0;

    uint64_t v_start = vma->va_start;
    uint64_t v_end   = vma->va_end;
    uint64_t v_foff  = vma->file_off;
    uint64_t v_fend  = vma->file_end;
    uint32_t v_flags = vma->vmm_flags;
    char v_path[128];
    copy_cstr(v_path, vma->path, sizeof(v_path));

    uint64_t c_start = cr2 & ~0x3FFFFULL; // кластер подкачки 256 КБ (ровно 1 xHCI USB 3.0 burst!)
    if (c_start < v_start) c_start = v_start;
    uint64_t c_end = c_start + 262144ULL;
    if (c_end > v_end) c_end = v_end;

    // КРИТИЧНО: #PF обработчик в interrupts.asm не сохраняет XMM0..15!
    // Сохраняем FPU/SSE контекст до sti/fs_lock/yield и восстанавливаем перед возвратом в Ring 3,
    // иначе переключение на desktop.prg затирает XMM-регистры прямо посреди memcpy/Qt/JVM!
    uint8_t fpu_save[512] __attribute__((aligned(16)));
    __asm__ volatile("fxsave %0" : "=m"(fpu_save));

    // Разрешаем прерывания на BSP на время чтения с USB, чтобы курсор и таймер не замирали!
    // На AP-ядре остаёмся с IF=0 (AP не обслуживает PIT/USB IRQ).
    int on_ap = smp_on_ap();
    if (!on_ap) __asm__ volatile("sti");
    fs_lock();
    uint64_t c_len = c_end - c_start;
    uint64_t f_start = v_foff + (c_start - v_start);
    uint64_t rd_got = 0;
    if (f_start < v_fend) {
        uint64_t want = v_fend - f_start;
        if (want > c_len) want = c_len;
        int r = fs_read_at(v_path, (uint32_t)f_start, s_dp_buf, (uint32_t)want);
        if (r > 0) rd_got = (uint64_t)r;
    }
    if (rd_got < c_len) bzero_local(s_dp_buf + rd_got, c_len - rd_got);

    int ok = 1;
    uint64_t* pml4 = (uint64_t*)me->cr3;
    for (uint64_t va = c_start; va < c_end; va += 4096ULL) {
        if (!vmm_page_present(pml4, va)) {
            void* phys = pmm_alloc_page();
            if (!phys) { ok = 0; break; }
            uint8_t* dst = (uint8_t*)PHYS_TO_VIRT(phys);
            const uint8_t* src = s_dp_buf + (va - c_start);
            uint64_t q = 512;
            void* d = dst; const void* s = src;
            __asm__ volatile("rep movsq" : "+D"(d), "+S"(s), "+c"(q) :: "memory");
            if (!vmm_map_page(pml4, va, (uint64_t)phys, v_flags)) {
                pmm_free_page(phys);
                ok = 0;
                break;
            }
        }
    }
    fs_unlock();
    if (ok) smp_flush_space(me->cr3); // гарантируем когерентность TLB/paging-cache между BSP и AP
    if (!on_ap) __asm__ volatile("cli");
    __asm__ volatile("fxrstor %0" :: "m"(fpu_save));
    return ok;
}

static int64_t lsys_mmap(task_t* me, uint64_t addr, uint64_t len, uint64_t prot,
                         uint64_t flags, int64_t fd, uint64_t off) {
    if (!me || len == 0) return -L_EINVAL;

    int is_fixed = (flags & 0x10) != 0; // MAP_FIXED
    int is_anon  = (flags & 0x20) != 0; // MAP_ANONYMOUS

    // 1. Отображение memfd -> shm_map()
    if (!is_anon && fd >= LINUX_FD_BASE) {
        linux_fd_t* s = lfd_find(task_tgid(me), (int)fd);
        if (!s || s->kind != LFD_MEMFD) return -L_EBADF;
        if (s->shm_id < 0) {
            uint64_t want = (off + len > s->size) ? (off + len) : s->size;
            if (want == 0) want = 4096;
            if (want > SHM_MAX_SIZE) want = SHM_MAX_SIZE;
            int id = shm_create(me, want);
            if (id < 0) return -L_ENOMEM;
            s->shm_id = id;
            s->size   = want;
        }
        uint64_t va = shm_map(me, s->shm_id);
        if (!va) return -L_ENOMEM;
        return (int64_t)(va + off);
    }

    uint64_t pages = (len + 4095ULL) / 4096ULL;
    // HotSpot JVM резервирует 1-2 ГБ виртуального пространства через mmap(PROT_NONE, MAP_ANONYMOUS)
    // для CompressedClassSpace/CodeCache/Heap — резервируем VA мгновенно без выделения физ. ОЗУ!
    if (is_anon && prot == 0) {
        if (pages > 1048576ULL) return -L_ENOMEM; // до 4 ГБ VA-резервации
        uint64_t base = is_fixed ? (addr & ~4095ULL) : alloc_anon_va(task_tgid(me), pages * 4096ULL);
        if (!base) return -L_ENOMEM;
        if (is_fixed) vmm_protect_range((uint64_t*)me->cr3, base, pages, 0);
        return (int64_t)base;
    }

    if (pages > 131072) return -L_ENOMEM; // потолок 512 МБ на один активный mmap

    uint64_t base = 0;
    if (is_fixed) {
        base = addr & ~4095ULL;
        if (base < 0x0000000100000000ULL || base + pages * 4096ULL > 0x00007FFFFFF00000ULL)
            return -L_EINVAL;
    } else {
        base = alloc_anon_va(task_tgid(me), pages * 4096ULL);
        if (!base) return -L_ENOMEM;
    }

    uint64_t* pml4 = (uint64_t*)me->cr3;

    // 2. Крупный файловый mmap (>= 2 МБ, например libicudata.so 32 МБ / libQt6Gui.so / libLLVM.so):
    // регистрируем как Demand-Paged VMA — 0 мс при mmap(), кластеры по 256 КБ подгружаются по #PF!
    if (!is_anon && fd >= 0 && fd < MAX_FD && len >= (2ULL * 1024ULL * 1024ULL) && (off & 4095ULL) == 0 && (prot & 1U)) {
        file_descriptor_t** fdt = sched_fd_table(me);
        file_descriptor_t* f = fdt ? fdt[fd] : NULL;
        if (!f || !f->node || !f->node->ops || !f->node->ops->read) return -L_EBADF;
        if (is_fixed) vmm_unmap_free_range(pml4, base, pages);
        if (linux_vma_register(me->cr3, base, base + pages * 4096ULL,
                               off, len, VMM_FLAG_USER | VMM_FLAG_WRITABLE, f->node->name)) {
            return (int64_t)base;
        }
    }

    if (is_fixed) {
        linux_vma_unmap(me->cr3, base, base + pages * 4096ULL);
        // Один групповой protect (1 IPI вместо N IPI в цикле!) для уже отображённых PROT_NONE страниц
        vmm_protect_range(pml4, base, pages, 3);
    }

    for (uint64_t i = 0; i < pages; i++) {
        uint64_t va = base + i * 4096ULL;
        if (!is_fixed || !vmm_page_present(pml4, va)) {
            void* phys = pmm_alloc_page();
            if (!phys) return -L_ENOMEM;
            bzero_local((void*)PHYS_TO_VIRT(phys), 4096);
            if (!vmm_map_page(pml4, va, (uint64_t)phys, VMM_FLAG_USER | VMM_FLAG_WRITABLE)) {
                pmm_free_page(phys);
                return -L_ENOMEM;
            }
        } else {
            // Страница уже есть и права RW уже выставлены групповым vmm_protect_range выше
            bzero_local((void*)va, 4096);
        }
    }

    // 2. Файловый mmap (используется ld-linux-x86-64.so.2 и libjimage.so для modules!)
    if (!is_anon && fd >= 0 && fd < MAX_FD) {
        file_descriptor_t** fdt = sched_fd_table(me);
        file_descriptor_t* f = fdt ? fdt[fd] : NULL;
        if (!f || !f->node || !f->node->ops || !f->node->ops->read) return -L_EBADF;
        uint64_t done = 0;
        while (done < len) {
            uint64_t chunk = len - done;
            if (chunk > 4194304ULL) chunk = 4194304ULL;
            int64_t rd = f->node->ops->read(f->node, off + done, chunk, (uint8_t*)base + done);
            if (rd <= 0) break;
            done += (uint64_t)rd;
            extern void fs_lock_touch(void);
            fs_lock_touch();
        }
    }

    return (int64_t)base;
}

static int64_t lsys_sendmsg(task_t* me, int fd, const linux_msghdr_t* msg, uint64_t flags) {
    (void)flags;
    if (!msg || !vmm_user_range_ok((uint64_t)msg, sizeof(linux_msghdr_t))) return -L_EFAULT;
    linux_fd_t* s = lfd_find(task_tgid(me), fd);
    if (!s || s->kind != LFD_WLSOCK) return -L_ENOTSOCK;
    if (s->wl_handle < 0) return -L_ECONNREFUSED;

    int shm_ids[8];
    int n_shms = 0;
    if (msg->msg_control && msg->msg_controllen >= sizeof(linux_cmsghdr_t)) {
        if (!vmm_user_range_ok((uint64_t)msg->msg_control, msg->msg_controllen)) return -L_EFAULT;
        uint64_t off = 0;
        while (off + sizeof(linux_cmsghdr_t) <= msg->msg_controllen) {
            const linux_cmsghdr_t* cm = (const linux_cmsghdr_t*)((const uint8_t*)msg->msg_control + off);
            if (cm->cmsg_len < sizeof(linux_cmsghdr_t) || off + cm->cmsg_len > msg->msg_controllen) break;
            if (cm->cmsg_level == 1 && cm->cmsg_type == 1) { // SOL_SOCKET, SCM_RIGHTS
                uint64_t data_len = cm->cmsg_len - sizeof(linux_cmsghdr_t);
                const int32_t* fds = (const int32_t*)((const uint8_t*)cm + sizeof(linux_cmsghdr_t));
                uint64_t nf = data_len / sizeof(int32_t);
                for (uint64_t k = 0; k < nf && n_shms < 8; k++) {
                    linux_fd_t* mf = lfd_find(task_tgid(me), fds[k]);
                    shm_ids[n_shms++] = (mf && mf->kind == LFD_MEMFD) ? mf->shm_id : -1;
                }
            }
            uint64_t step = (cm->cmsg_len + 7ULL) & ~7ULL;
            if (step == 0) break;
            off += step;
        }
    }

    static uint8_t tx_buf[4096];
    uint64_t total = 0;
    if (msg->msg_iov && msg->msg_iovlen > 0) {
        if (msg->msg_iovlen > 32) return -L_EINVAL;
        if (!vmm_user_range_ok((uint64_t)msg->msg_iov, msg->msg_iovlen * sizeof(linux_iovec_t)))
            return -L_EFAULT;
        for (uint64_t i = 0; i < msg->msg_iovlen; i++) {
            uint64_t l = msg->msg_iov[i].iov_len;
            const uint8_t* p = (const uint8_t*)msg->msg_iov[i].iov_base;
            if (l == 0) continue;
            if (!p || !vmm_user_range_ok((uint64_t)p, l)) return -L_EFAULT;
            if (total + l > sizeof(tx_buf)) l = sizeof(tx_buf) - total;
            for (uint64_t k = 0; k < l; k++) tx_buf[total + k] = p[k];
            total += l;
        }
    }

    return wl_bridge_write(me, s->wl_handle, tx_buf, total, shm_ids, n_shms);
}

static int64_t lsys_recvmsg(task_t* me, int fd, linux_msghdr_t* msg, uint64_t flags) {
    if (!msg || !vmm_user_range_ok((uint64_t)msg, sizeof(linux_msghdr_t))) return -L_EFAULT;
    linux_fd_t* s = lfd_find(task_tgid(me), fd);
    if (!s || s->kind != LFD_WLSOCK) return -L_ENOTSOCK;
    if (s->wl_handle < 0) return -L_ECONNREFUSED;

    msg->msg_controllen = 0;
    msg->msg_flags = 0;
    if (!msg->msg_iov || msg->msg_iovlen == 0) return 0;
    if (!vmm_user_range_ok((uint64_t)msg->msg_iov, msg->msg_iovlen * sizeof(linux_iovec_t)))
        return -L_EFAULT;

    uint8_t* dst = (uint8_t*)msg->msg_iov[0].iov_base;
    uint64_t cap = msg->msg_iov[0].iov_len;
    if (cap && (!dst || !vmm_user_range_ok((uint64_t)dst, cap))) return -L_EFAULT;

    int nonblock = ((flags & 0x40) || s->nonblock) ? 1 : 0; // MSG_DONTWAIT
    int64_t r = wl_bridge_read(me, s->wl_handle, dst, cap, nonblock);
    if (r == 0 && nonblock) return -L_EAGAIN;
    return r;
}

static int lfd_is_readable(task_t* me, linux_fd_t* s, int wait_ms) {
    if (!s) return 0;
    if (s->kind == LFD_WLSOCK && s->wl_handle >= 0) return wl_bridge_poll(me, s->wl_handle, wait_ms);
    if (s->kind == LFD_PIPE_R && s->pipe_idx >= 0) {
        linux_pipe_t* p = &s_pipes[s->pipe_idx];
        return (p->count > 0 || p->writers == 0) ? 1 : 0;
    }
    if (s->kind == LFD_EVENTFD) return s->ev_counter > 0 ? 1 : 0;
    if (s->kind == LFD_TIMERFD) return (s->timer_exp != 0 && timer_ticks >= s->timer_exp) ? 1 : 0;
    return 0;
}

static uint32_t lfd_poll_events(task_t* me, linux_fd_t* s, uint32_t want) {
    if (!s) return 0;
    if (s->kind == LFD_TCP && s->net_idx >= 0) {
        int64_t m = net_drv_call(14 /* OV_TCP_POLL */, (uint64_t)s->net_idx, 0);
        if (m < 0) return 0;
        return ((uint32_t)m) & want;
    }
    if (s->kind == LFD_UDP && s->net_idx >= 0) {
        return want & 4U; // POLLOUT
    }
    if (s->kind == LFD_PIPE_W && s->pipe_idx >= 0) {
        linux_pipe_t* p = &s_pipes[s->pipe_idx];
        if (p->readers == 0) return 8U; // POLLERR
        return (p->count < PIPE_BUF_SIZE) ? (want & 4U) : 0;
    }
    if ((want & 1U) && lfd_is_readable(me, s, 0) > 0) return 1U;
    return 0;
}

static int64_t lsys_fstat(task_t* me, int fd, void* out) {
    if (!vmm_user_range_ok((uint64_t)out, 144)) return -L_EFAULT;
    if (fd >= 0 && fd <= 2) {
        fill_linux_stat(out, (uint64_t)(fd + 1), 0020666, 0);
        return 0;
    }
    if (fd >= LINUX_FD_BASE) {
        linux_fd_t* s = lfd_find(task_tgid(me), fd);
        if (s && s->kind == LFD_VFILE) {
            fill_linux_stat(out, (uint64_t)fd, 0100444, s->vlen);
            return 0;
        }
    }
    file_descriptor_t** fdt = sched_fd_table(me);
    if (fd >= 0 && fd < MAX_FD && fdt && fdt[fd] && fdt[fd]->node) {
        vfs_node_t* n = fdt[fd]->node;
        uint32_t mode = (n->type == VFS_CHARDEVICE) ? 0020666 :
                        (n->type == VFS_DIRECTORY)  ? 0040755 : 0100755;
        uint64_t sz = n->size;
        if (n->type == VFS_FILE && sz == 0) {
            fs_lock();
            sz = fs_file_size(n->name);
            fs_unlock();
            n->size = sz;
        }
        fill_linux_stat(out, hash_path_ino(n->name), mode, sz);
        return 0;
    }
    if (fd >= LINUX_FD_BASE) {
        linux_fd_t* s = lfd_find(task_tgid(me), fd);
        if (!s) return -L_EBADF;
        fill_linux_stat(out, (uint64_t)(1000 + fd), 0100666, s->size);
        return 0;
    }
    return -L_EBADF;
}

static int futex_calc_timeout_ms(uint64_t op_flags, uint64_t ts_uaddr) {
    if (!ts_uaddr || !vmm_user_range_ok(ts_uaddr, sizeof(linux_timespec_t))) return -1;
    const linux_timespec_t* ts = (const linux_timespec_t*)ts_uaddr;
    int64_t val_ms = ts->tv_sec * 1000LL + ts->tv_nsec / 1000000LL;
    int op = (int)(op_flags & 0x7F);
    if (op == 9) { // FUTEX_WAIT_BITSET: абсолютное время (CLOCK_REALTIME при 0x100, иначе CLOCK_MONOTONIC)
        uint32_t t = *(volatile uint32_t*)&timer_ticks;
        int64_t now_ms = (op_flags & 0x100ULL) ? rtc_unix_ms() : (int64_t)t;
        int64_t diff = val_ms - now_ms;
        if (diff <= 0) return 0;
        if (diff > 600000LL) return 600000;
        return (int)diff;
    }
    // FUTEX_WAIT: относительный таймаут
    if (val_ms <= 0 && ts->tv_nsec > 0) return 1;
    if (val_ms < 0) return 0;
    if (val_ms > 600000LL) return 600000;
    return (int)val_ms;
}

static int64_t linux_syscall_dispatch_inner(linux_regs_t* r);

int64_t linux_syscall_dispatch(linux_regs_t* r) {
    int on_ap = smp_on_ap();
    uint64_t nr = r->rax;
    task_t* me = sched_get_current_task();

    // Stage 2 SMP: быстрые lock-free / AP-нативные сисколлы (не держат BKL!)
    if (on_ap) {
        if (nr == 24) { __asm__ volatile("pause" ::: "memory"); return 0; } // sched_yield
        if (nr == 39) return me ? (int64_t)task_tgid(me) : 1;               // getpid
        if (nr == 186) return me ? (int64_t)me->pid : 1;                    // gettid
        if (nr == 231) { // exit_group(code) с AP-ядра: будим/завершаем лидера на BSP и уходим в ap_idle!
            if (me) {
                uint64_t tg = (uint64_t)task_tgid(me);
                linux_bkl_lock();
                sched_kill_thread_group(tg, me->pid);
                task_t* leader = sched_find_task(tg);
                if (leader && leader != me && leader->state != TASK_ZOMBIE && leader->state != TASK_DEAD) {
                    leader->exit_code = (int)r->rdi;
                    __atomic_store_n(&leader->state, TASK_ZOMBIE, __ATOMIC_SEQ_CST);
                }
                linux_bkl_unlock();
            }
            smp_ap_linux_exit();
            return 0;
        }
        if (nr == 60) { // exit(code) потока на AP
            if (me && me->clear_tid_addr && vmm_user_range_ok(me->clear_tid_addr, 4)) {
                *(volatile uint32_t*)me->clear_tid_addr = 0;
                linux_bkl_lock();
                futex_wake_addr(me->cr3, me->clear_tid_addr, 1);
                linux_bkl_unlock();
            }
            smp_ap_linux_exit();
            return 0;
        }
        if (nr == 202) { // futex на AP: WAIT/WAKE без удержания BKL во время сна!
            int op = (int)(r->rsi & 0x7F);
            if (op == 0 || op == 9) {
                int tms = futex_calc_timeout_ms(r->rsi, r->r10);
                return smp_ap_futex_wait(r->rdi, (uint32_t)r->rdx, tms);
            }
            if (op == 1 || op == 10) {
                linux_bkl_lock();
                int w = futex_wake_addr(me ? me->cr3 : 0, r->rdi, (int)r->rdx);
                linux_bkl_unlock();
                return w;
            }
        }
        if (nr == 228 && vmm_user_range_ok(r->rsi, sizeof(linux_timespec_t))) { // clock_gettime на AP (lock-free!)
            linux_timespec_t* ts = (linux_timespec_t*)r->rsi;
            if (r->rdi == 0 || r->rdi == 5) {
                int64_t ms = rtc_unix_ms();
                ts->tv_sec  = ms / 1000LL;
                ts->tv_nsec = (ms % 1000LL) * 1000000LL;
            } else {
                uint32_t t = *(volatile uint32_t*)&timer_ticks;
                ts->tv_sec  = (int64_t)(t / 1000U);
                ts->tv_nsec = (int64_t)((t % 1000U) * 1000000U);
            }
            return 0;
        }
        if (nr == 230 && vmm_user_range_ok(r->rdx, sizeof(linux_timespec_t))) { // clock_nanosleep на AP
            const linux_timespec_t* ts = (const linux_timespec_t*)r->rdx;
            uint64_t ms = (uint64_t)(ts->tv_sec > 0 ? ts->tv_sec : 0) * 1000ULL +
                          (uint64_t)(ts->tv_nsec > 0 ? ts->tv_nsec : 0) / 1000000ULL;
            if (r->rsi & 1) {
                int64_t now_s = (r->rdi == 0 || r->rdi == 5) ? rtc_unix_time() : (int64_t)(*(volatile uint32_t*)&timer_ticks / 1000U);
                int64_t diff = ts->tv_sec - now_s;
                ms = diff > 0 ? (uint64_t)diff * 1000ULL : 1;
            }
            if (ms > 0) smp_ap_sleep_ms((uint32_t)(ms > 10000 ? 10000 : ms));
            return 0;
        }
        if (nr == 35 && vmm_user_range_ok(r->rdi, sizeof(linux_timespec_t))) { // nanosleep на AP
            const linux_timespec_t* ts = (const linux_timespec_t*)r->rdi;
            uint64_t ms = (uint64_t)(ts->tv_sec > 0 ? ts->tv_sec : 0) * 1000ULL +
                          (uint64_t)(ts->tv_nsec > 0 ? ts->tv_nsec : 0) / 1000000ULL;
            if (ms > 0) smp_ap_sleep_ms((uint32_t)(ms > 10000 ? 10000 : ms));
            return 0;
        }
    }

    // Сериализуем общие сисколлы с AP-ядер через BKL (кроме блокирующих read/write/poll/epoll/connect/send/recv,
    // чтобы не держать спинлок во время сна или сетевого ожидания).
    int is_blocking = (nr == 0 || nr == 1 || nr == 7 || nr == 42 || nr == 44 || nr == 45 || nr == 47 || nr == 202 || nr == 232 || nr == 271 || nr == 281);
    int need_bkl = (on_ap && !is_blocking);
    if (need_bkl) linux_bkl_lock();
    int64_t ret = linux_syscall_dispatch_inner(r);
    if (need_bkl) linux_bkl_unlock();
    return ret;
}

// Лёгкий профайлер горячих сисколлов (сбрасывает сводку в /tmp/hotsys.txt раз в 8 с при >15k сисколлов)
static uint32_t s_prof_sys[512];
static uint32_t s_prof_total = 0;
static uint32_t s_prof_tick  = 0;
static uint32_t s_prof_pid[64];
static uint32_t s_prof_pcnt[64];

static void prof_put_u32(char* b, int* pos, int max, uint32_t v) {
    char d[12]; int n = 0;
    do { d[n++] = (char)('0' + (v % 10)); v /= 10; } while (v && n < 11);
    while (n-- && *pos < max - 1) b[(*pos)++] = d[n];
}
static void prof_put_s(char* b, int* pos, int max, const char* s) {
    while (*s && *pos < max - 1) b[(*pos)++] = *s++;
}

static void prof_tick_record(task_t* me, uint64_t nr) {
    if (nr < 512) s_prof_sys[nr]++;
    uint32_t pid = me ? (uint32_t)me->pid : 0;
    for (int i = 0; i < 64; i++) {
        if (s_prof_pid[i] == pid || s_prof_pid[i] == 0) {
            s_prof_pid[i] = pid;
            s_prof_pcnt[i]++;
            break;
        }
    }
    s_prof_total++;
    if (s_prof_total >= 15000U && (uint32_t)(timer_ticks - s_prof_tick) >= 8000U) {
        s_prof_tick = timer_ticks;
        char buf[384]; int pos = 0;
        prof_put_s(buf, &pos, sizeof(buf), "total="); prof_put_u32(buf, &pos, sizeof(buf), s_prof_total);
        prof_put_s(buf, &pos, sizeof(buf), " | top_sys:");
        for (int k = 0; k < 6; k++) {
            int best = -1; uint32_t bv = 0;
            for (int i = 0; i < 512; i++) if (s_prof_sys[i] > bv) { bv = s_prof_sys[i]; best = i; }
            if (best < 0 || bv == 0) break;
            prof_put_s(buf, &pos, sizeof(buf), " "); prof_put_u32(buf, &pos, sizeof(buf), (uint32_t)best);
            prof_put_s(buf, &pos, sizeof(buf), "="); prof_put_u32(buf, &pos, sizeof(buf), bv);
            s_prof_sys[best] = 0;
        }
        prof_put_s(buf, &pos, sizeof(buf), "\ntop_pid:");
        for (int k = 0; k < 5; k++) {
            int best = -1; uint32_t bv = 0;
            for (int i = 0; i < 64; i++) if (s_prof_pcnt[i] > bv) { bv = s_prof_pcnt[i]; best = i; }
            if (best < 0 || bv == 0) break;
            prof_put_s(buf, &pos, sizeof(buf), " p"); prof_put_u32(buf, &pos, sizeof(buf), s_prof_pid[best]);
            prof_put_s(buf, &pos, sizeof(buf), "="); prof_put_u32(buf, &pos, sizeof(buf), bv);
            s_prof_pcnt[best] = 0;
        }
        prof_put_s(buf, &pos, sizeof(buf), "\n");
        buf[pos] = 0;
        for (int i = 0; i < 512; i++) s_prof_sys[i] = 0;
        for (int i = 0; i < 64; i++) { s_prof_pid[i] = 0; s_prof_pcnt[i] = 0; }
        s_prof_total = 0;
        __asm__ volatile("sti");
        fs_lock();
        fs_write_file("/tmp/hotsys.txt", buf, (uint32_t)pos);
        fs_unlock();
        __asm__ volatile("cli");
    }
}

static int64_t linux_syscall_dispatch_inner(linux_regs_t* r) {
    task_t* me = sched_get_current_task();
    uint64_t nr = r->rax;
    (void)prof_tick_record; // отключено: синхронная запись /tmp/hotsys.txt на USB давала фризы каждые 8с
    uint64_t a1 = r->rdi, a2 = r->rsi, a3 = r->rdx;
    uint64_t a4 = r->r10, a5 = r->r8,  a6 = r->r9;

    switch (nr) {
        case 0: // read
            return lsys_read(me, (int)a1, (void*)a2, a3);

        case 1: // write
            return lsys_write(me, (int)a1, (const void*)a2, a3);

        case 2: // open
            if (!vmm_user_str_ok(a1, 256)) return -L_EFAULT;
            return lsys_open_path(me, (const char*)a1, (uint32_t)a2);

        case 3: // close
            if ((int)a1 >= LINUX_FD_BASE) {
                linux_fd_t* s = lfd_find(task_tgid(me), (int)a1);
                if (!s) return -L_EBADF;
                lfd_free(me, s);
                return 0;
            }
            return vfs_sys_close((int)a1) < 0 ? -L_EBADF : 0;

        case 4: // stat(path, statbuf)
        case 6: { // lstat(path, statbuf)
            if (!vmm_user_str_ok(a1, 256) || !vmm_user_range_ok(a2, 144)) return -L_EFAULT;
            const char* path = (const char*)a1;
            if (str_eq(path, "/dev/snd/pcmC0D0p") || str_eq(path, "/dev/snd/controlC0") || str_eq(path, "/dev/dsp")) {
                fill_linux_stat((void*)a2, hash_path_ino(path), 0020666, 0);
                return 0;
            }
            if (str_eq(path, "/dev/snd")) {
                fill_linux_stat((void*)a2, hash_path_ino(path), 0040755, 0);
                return 0;
            }
            if ((str_eq(path, "/dev/dri/renderD128") || str_eq(path, "/dev/dri/card0")) && igpu_available()) {
                fill_linux_stat((void*)a2, hash_path_ino(path), 0020666, 0);
                return 0;
            }
            {
                const char* vd = lsys_vfile_lookup(path);
                if (vd) {
                    fill_linux_stat((void*)a2, hash_path_ino(path), 0100444, cstr_len(vd));
                    return 0;
                }
            }
            fs_lock();
            int is_d = fs_dir_exists(path);
            int ex = is_d || fs_file_exists(path);
            uint32_t sz = (!is_d && ex) ? fs_file_size(path) : 0;
            fs_unlock();
            if (!ex) return -L_ENOENT;
            fill_linux_stat((void*)a2, hash_path_ino(path), is_d ? 0040755 : 0100755, sz);
            return 0;
        }

        case 5: // fstat(fd, statbuf)
            return lsys_fstat(me, (int)a1, (void*)a2);

        case 7: { // poll(fds, nfds, timeout_ms)
            uint64_t nfds = a2;
            int timeout_ms = (int)(int32_t)a3;
            if (nfds > 128) return -L_EINVAL;
            if (nfds && !vmm_user_range_ok(a1, nfds * sizeof(linux_pollfd_t))) return -L_EFAULT;
            linux_pollfd_t* fds = (linux_pollfd_t*)a1;
            uint32_t start = timer_ticks;
            for (;;) {
                int ready = 0;
                for (uint64_t i = 0; i < nfds; i++) {
                    fds[i].revents = 0;
                    linux_fd_t* s = lfd_find(task_tgid(me), fds[i].fd);
                    uint32_t ev = lfd_poll_events(me, s, (uint32_t)(uint16_t)fds[i].events);
                    if (ev) {
                        fds[i].revents = (int16_t)ev;
                        ready++;
                    }
                }
                if (ready > 0 || timeout_ms == 0) return ready;
                uint32_t step = 4;
                if (timeout_ms > 0) {
                    uint32_t elapsed = timer_ticks - start;
                    if (elapsed >= (uint32_t)timeout_ms) return 0;
                    uint32_t rem = (uint32_t)timeout_ms - elapsed;
                    if (rem < step) step = rem;
                }
                sched_sleep_poll_ms(step);
            }
        }

        case 8: // lseek
            return vfs_sys_lseek((int)a1, (int64_t)a2, (int)a3);

        case 9: // mmap
            return lsys_mmap(me, a1, a2, a3, a4, (int64_t)a5, a6);

        case 10: { // mprotect(addr, len, prot) — довыделяет страницы из ленивого PROT_NONE резерва JVM!
            if (!me) return -L_EINVAL;
            if (a1 & 0xFFFULL) return -L_EINVAL;
            if (a2 == 0) return 0;
            uint64_t pages = (a2 + 4095ULL) / 4096ULL;
            uint64_t* pml4 = (uint64_t*)me->cr3;
            if (a3 != 0 && a1 >= 0x0000000100000000ULL && a1 < 0x00007FFFFFF00000ULL) {
                uint32_t mflags = VMM_FLAG_USER | ((a3 & 2U) ? VMM_FLAG_WRITABLE : 0);
                for (uint64_t i = 0; i < pages; i++) {
                    uint64_t va = a1 + i * 4096ULL;
                    if (!vmm_page_present(pml4, va)) {
                        // Не затираем нулями ещё не подкачанные страницы файловой VMA (RELRO)!
                        if (linux_vma_find(me->cr3, va)) continue;
                        void* phys = pmm_alloc_page();
                        if (!phys) return -L_ENOMEM;
                        bzero_local((void*)PHYS_TO_VIRT(phys), 4096);
                        if (!vmm_map_page(pml4, va, (uint64_t)phys, mflags)) {
                            pmm_free_page(phys);
                            return -L_ENOMEM;
                        }
                    }
                }
            }
            vmm_protect_range(pml4, a1, pages, (uint32_t)a3);
            return 0;
        }

        case 11: { // munmap(addr, len)
            if (!me) return -L_EINVAL;
            if (a1 & 0xFFFULL) return -L_EINVAL;
            if (a2 == 0) return 0;
            uint64_t pages = (a2 + 4095ULL) / 4096ULL;
            linux_vma_unmap(me->cr3, a1, a1 + pages * 4096ULL);
            vmm_unmap_free_range((uint64_t*)me->cr3, a1, pages);
            return 0;
        }

        case 12: // brk
            return lsys_brk(me, a1);

        case 13: { // rt_sigaction(signum, act, oldact, sigsetsize)
            int sig = (int)a1;
            if (sig < 1 || sig >= LINUX_NSIG) return -L_EINVAL;
            linux_sig_proc_t* sp = sig_proc_get(task_tgid(me), 1);
            if (!sp) return -L_ENOMEM;
            if (a3) {
                if (!vmm_user_range_ok(a3, sizeof(linux_ksigaction_t))) return -L_EFAULT;
                *(linux_ksigaction_t*)a3 = sp->actions[sig];
            }
            if (a2) {
                if (sig == 9 || sig == 19) return -L_EINVAL; // SIGKILL / SIGSTOP
                if (!vmm_user_range_ok(a2, sizeof(linux_ksigaction_t))) return -L_EFAULT;
                sp->actions[sig] = *(const linux_ksigaction_t*)a2;
            }
            return 0;
        }

        case 14: { // rt_sigprocmask(how, set, oldset, sigsetsize)
            linux_sig_thread_t* st = sig_thread_get(me ? (int)me->pid : 0, 1);
            if (!st) return -L_ENOMEM;
            if (a3) {
                if (!vmm_user_range_ok(a3, 8)) return -L_EFAULT;
                *(uint64_t*)a3 = st->sigmask;
            }
            if (a2) {
                if (!vmm_user_range_ok(a2, 8)) return -L_EFAULT;
                uint64_t nset = *(const uint64_t*)a2;
                if (a1 == 0) st->sigmask |= nset;       // SIG_BLOCK
                else if (a1 == 1) st->sigmask &= ~nset; // SIG_UNBLOCK
                else if (a1 == 2) st->sigmask = nset;   // SIG_SETMASK
                else return -L_EINVAL;
                st->sigmask &= ~((1ULL << 8) | (1ULL << 18));
            }
            return 0;
        }

        case 15: { // rt_sigreturn() — восстанавливает все регистры из ucontext_t на стеке Ring 3
            uint64_t uc_va = r->rsp;
            if (!vmm_user_range_ok(uc_va, 968ULL)) return -L_EFAULT;
            const uint8_t* uc = (const uint8_t*)uc_va;
            const uint64_t* gr = (const uint64_t*)(uc + 40);
            r->r8     = gr[0];
            r->r9     = gr[1];
            r->r10    = gr[2];
            r->r11    = gr[3];
            r->r12    = gr[4];
            r->r13    = gr[5];
            r->r14    = gr[6];
            r->r15    = gr[7];
            r->rdi    = gr[8];
            r->rsi    = gr[9];
            r->rbp    = gr[10];
            r->rbx    = gr[11];
            r->rdx    = gr[12];
            r->rax    = gr[13];
            r->rcx    = gr[14];
            r->rsp    = gr[15];
            r->rip    = gr[16];
            r->rflags = (gr[17] & 0x0003FFFFULL) | 0x202ULL;
            linux_sig_thread_t* st = sig_thread_get(me ? (int)me->pid : 0, 0);
            if (st) st->sigmask = *(const uint64_t*)(uc + 296) & ~((1ULL << 8) | (1ULL << 18));
            return (int64_t)r->rax; // linux_syscall_entry запишет возврат в r->rax!
        }

        case 28: { // madvise(addr, length, advice)
            if (a3 == 4 /* MADV_DONTNEED */ && a2 > 0 && (a1 & 0xFFFULL) == 0) {
                uint64_t pages = (a2 + 4095ULL) / 4096ULL;
                if (pages > 65536) pages = 65536;
                for (uint64_t i = 0; i < pages; i++) {
                    uint64_t va = a1 + i * 4096ULL;
                    if (vmm_user_page_phys(va, 1) != ~0ULL) bzero_local((void*)va, 4096);
                }
            }
            return 0;
        }

        case 131: { // sigaltstack(ss, old_ss)
            linux_sig_thread_t* st = sig_thread_get(me ? (int)me->pid : 0, 1);
            if (!st) return -L_ENOMEM;
            if (a2) {
                if (!vmm_user_range_ok(a2, 24)) return -L_EFAULT;
                *(uint64_t*)(a2 + 0)  = st->alt_sp;
                *(int32_t*) (a2 + 8)  = st->alt_flags;
                *(int32_t*) (a2 + 12) = 0;
                *(uint64_t*)(a2 + 16) = st->alt_size;
            }
            if (a1) {
                if (!vmm_user_range_ok(a1, 24)) return -L_EFAULT;
                int32_t fl = *(const int32_t*)(a1 + 8);
                if (fl & L_SS_DISABLE) {
                    st->alt_sp = 0; st->alt_size = 0; st->alt_flags = L_SS_DISABLE;
                } else {
                    st->alt_sp = *(const uint64_t*)(a1 + 0);
                    st->alt_size = *(const uint64_t*)(a1 + 16);
                    st->alt_flags = 0;
                }
            }
            return 0;
        }

        case 16: { // ioctl
            if ((int)a1 >= LINUX_FD_BASE) {
                linux_fd_t* s = lfd_find(task_tgid(me), (int)a1);
                if (s && s->kind == LFD_DRM) return lsys_drm_ioctl(me, a2, a3);
                if (s && (s->kind == LFD_SND_PCM || s->kind == LFD_SND_CTL))
                    return lsys_snd_ioctl(me, s, a2, a3);
                return -L_EINVAL;
            }
            return vfs_sys_ioctl((int)a1, a2, a3);
        }

        case 309: { // getcpu(cpu, node, tcache)
            if (a1 && vmm_user_range_ok(a1, 4)) *(uint32_t*)a1 = smp_on_ap() ? 1U : 0U;
            if (a2 && vmm_user_range_ok(a2, 4)) *(uint32_t*)a2 = 0U;
            return 0;
        }

        case 324: // membarrier(cmd, flags, cpu_id)
            return (a1 == 0) ? 0x1F : 0;

        case 17: { // pread64(fd, buf, count, offset) — используется ld.so для чтения заголовков .so
            int fd = (int)a1;
            if (a3 && !vmm_user_range_ok(a2, a3)) return -L_EFAULT;
            file_descriptor_t** fdt = sched_fd_table(me);
            if (fd < 0 || fd >= MAX_FD || !fdt || !fdt[fd]) return -L_EBADF;
            file_descriptor_t* f = fdt[fd];
            if (!f->node || !f->node->ops || !f->node->ops->read) return -L_EBADF;
            int64_t rd = f->node->ops->read(f->node, a4, a3, (uint8_t*)a2);
            return rd < 0 ? -L_EINVAL : rd;
        }

        case 20: { // writev(fd, iov, iovcnt)
            if (a3 > 64) return -L_EINVAL;
            if (a3 && !vmm_user_range_ok(a2, a3 * sizeof(linux_iovec_t))) return -L_EFAULT;
            const linux_iovec_t* iov = (const linux_iovec_t*)a2;
            int64_t total = 0;
            for (uint64_t i = 0; i < a3; i++) {
                if (iov[i].iov_len == 0) continue;
                int64_t w = lsys_write(me, (int)a1, iov[i].iov_base, iov[i].iov_len);
                if (w < 0) return total > 0 ? total : w;
                total += w;
            }
            return total;
        }

        case 21: { // access(pathname, mode) — проверяем и файлы, и каталоги (для xkbcommon на ext2!)
            if (!vmm_user_str_ok(a1, 256)) return -L_EFAULT;
            fs_lock();
            int ex = fs_dir_exists((const char*)a1) || fs_file_exists((const char*)a1);
            fs_unlock();
            return ex ? 0 : -L_ENOENT;
        }

        case 22:   // pipe(fds[2])
        case 293: { // pipe2(fds[2], flags)
            if (!vmm_user_range_ok(a1, 8)) return -L_EFAULT;
            int pidx = -1;
            for (int i = 0; i < 16; i++) if (!s_pipes[i].used) { pidx = i; break; }
            if (pidx < 0) return -L_EMFILE;
            linux_fd_t* fr = lfd_alloc(task_tgid(me), LFD_PIPE_R);
            linux_fd_t* fw = lfd_alloc(task_tgid(me), LFD_PIPE_W);
            if (!fr || !fw) {
                if (fr) lfd_free(me, fr);
                if (fw) lfd_free(me, fw);
                return -L_EMFILE;
            }
            bzero_local(&s_pipes[pidx], sizeof(s_pipes[pidx]));
            s_pipes[pidx].used    = 1;
            s_pipes[pidx].readers = 1;
            s_pipes[pidx].writers = 1;
            fr->pipe_idx = pidx;
            fw->pipe_idx = pidx;
            if (nr == 293 && (a2 & 0x800)) { fr->nonblock = 1; fw->nonblock = 1; }
            int32_t* out = (int32_t*)a1;
            out[0] = fr->fd;
            out[1] = fw->fd;
            return 0;
        }

        case 24: // sched_yield
            sched_yield();
            return 0;

        case 32: { // dup(oldfd)
            int oldfd = (int)a1;
            file_descriptor_t** fdt = sched_fd_table(me);
            if (oldfd < 0 || oldfd >= MAX_FD || !fdt || !fdt[oldfd]) return -L_EBADF;
            for (int i = 0; i < MAX_FD; i++) {
                if (!fdt[i]) {
                    fdt[i] = fdt[oldfd];
                    fdt[i]->ref_count++;
                    return i;
                }
            }
            return -L_EMFILE;
        }

        case 33:   // dup2(oldfd, newfd)
        case 292: { // dup3(oldfd, newfd, flags)
            int oldfd = (int)a1, newfd = (int)a2;
            file_descriptor_t** fdt = sched_fd_table(me);
            if (oldfd < 0 || oldfd >= MAX_FD || newfd < 0 || newfd >= MAX_FD || !fdt || !fdt[oldfd])
                return -L_EBADF;
            if (oldfd == newfd) return newfd;
            if (fdt[newfd]) vfs_sys_close(newfd);
            fdt[newfd] = fdt[oldfd];
            fdt[newfd]->ref_count++;
            return newfd;
        }

        case 35: { // nanosleep(req, rem)
            if (!vmm_user_range_ok(a1, sizeof(linux_timespec_t))) return -L_EFAULT;
            const linux_timespec_t* ts = (const linux_timespec_t*)a1;
            uint64_t ms = (uint64_t)(ts->tv_sec > 0 ? ts->tv_sec : 0) * 1000ULL +
                          (uint64_t)(ts->tv_nsec > 0 ? ts->tv_nsec : 0) / 1000000ULL;
            if (ms == 0 && ts->tv_nsec > 0) ms = 1;
            if (ms > 0) sched_sleep_ms((uint32_t)ms);
            return 0;
        }

        case 230: { // clock_nanosleep(clk_id, flags, req, rem) — используется glibc sleep()/usleep()
            if (!vmm_user_range_ok(a3, sizeof(linux_timespec_t))) return -L_EFAULT;
            const linux_timespec_t* ts = (const linux_timespec_t*)a3;
            uint64_t ms;
            if (a2 & 1) { // TIMER_ABSTIME
                int64_t now_s = (a1 == 0 || a1 == 5) ? rtc_unix_time() : (int64_t)(timer_ticks / 1000U);
                int64_t diff = ts->tv_sec - now_s;
                ms = diff > 0 ? (uint64_t)diff * 1000ULL : 10;
            } else {
                ms = (uint64_t)(ts->tv_sec > 0 ? ts->tv_sec : 0) * 1000ULL +
                     (uint64_t)(ts->tv_nsec > 0 ? ts->tv_nsec : 0) / 1000000ULL;
            }
            if (ms == 0 && ts->tv_nsec > 0) ms = 1;
            if (ms > 10000) ms = 10000;
            if (ms > 0) sched_sleep_ms((uint32_t)ms);
            return 0;
        }

        case 39: // getpid (возвращает TGID группы потоков)
            return me ? (int64_t)task_tgid(me) : 1;

        case 186: // gettid (идентификатор текущего потока)
            return me ? (int64_t)me->pid : 1;

        case 56: { // clone(flags, child_stack, parent_tidptr, child_tidptr, tls)
            uint64_t flags = a1, child_stack = a2, ptid = a3, ctid = a4, tls = a5;
            if ((flags & 0x00010100ULL) == 0x00010100ULL && child_stack) { // CLONE_VM | CLONE_THREAD
                task_t* th = sched_spawn_thread(r, child_stack, tls, ptid, ctid, flags);
                return th ? (int64_t)th->pid : -L_ENOMEM;
            }
            // fork-подобный clone (SIGCHLD / CLONE_VFORK)
            task_t* ch = sched_spawn_linux_fork(r, child_stack);
            if (!ch) return -L_ENOMEM;
            if ((flags & 0x00100000ULL) && ptid && vmm_user_range_ok(ptid, 4))
                *(uint32_t*)ptid = (uint32_t)ch->pid;
            return (int64_t)ch->pid;
        }

        case 57:   // fork()
        case 58: { // vfork()
            task_t* ch = sched_spawn_linux_fork(r, 0);
            return ch ? (int64_t)ch->pid : -L_ENOMEM;
        }

        case 59: { // execve(pathname, argv, envp)
            if (!vmm_user_str_ok(a1, 256)) return -L_EFAULT;
            static char kpath[256];
            static char kargv_pool[32768];
            static char* kargv[64];
            static char kenv_buf[32][256];
            static char* kenv[32];
            copy_cstr(kpath, (const char*)a1, sizeof(kpath));
            int argc = 0, envc = 0;
            uint32_t apool = 0;
            if (a2) {
                const uint64_t* av = (const uint64_t*)a2;
                while (argc < 63 && vmm_user_range_ok((uint64_t)&av[argc], 8) && av[argc]) {
                    uint32_t avail = (apool < sizeof(kargv_pool) - 1) ? (uint32_t)(sizeof(kargv_pool) - apool) : 0;
                    if (avail < 2 || !vmm_user_str_ok(av[argc], avail)) break;
                    const char* src = (const char*)av[argc];
                    kargv[argc] = &kargv_pool[apool];
                    uint32_t k = 0;
                    while (src[k] && apool + 1 < sizeof(kargv_pool)) {
                        kargv_pool[apool++] = src[k++];
                    }
                    kargv_pool[apool++] = '\0';
                    argc++;
                }
            }
            if (a3) {
                const uint64_t* ev = (const uint64_t*)a3;
                while (envc < 31 && vmm_user_range_ok((uint64_t)&ev[envc], 8) && ev[envc]) {
                    if (!vmm_user_str_ok(ev[envc], 256)) break;
                    copy_cstr(kenv_buf[envc], (const char*)ev[envc], 256);
                    kenv[envc] = kenv_buf[envc];
                    envc++;
                }
            }
            extern int prog_execve_linux(const char* path, char* const* argv, int argc,
                                         char* const* envp, int envc,
                                         uint64_t* out_entry, uint64_t* out_sp);
            uint64_t new_rip = 0, new_rsp = 0;
            int er = prog_execve_linux(kpath, kargv, argc, kenv, envc, &new_rip, &new_rsp);
            if (er < 0) return -L_ENOENT;
            r->rip    = new_rip;
            r->rsp    = new_rsp;
            r->rdx    = 0;
            r->rax    = 0;
            r->rflags = 0x202ULL;
            return 0;
        }

        case 61: { // wait4(pid, wstatus, options, rusage)
            int target_pid = (int)(int32_t)a1;
            int options    = (int)a3;
            int code = 0;
            for (;;) {
                int reaped = sched_reap_zombie(me, target_pid, &code);
                if (reaped > 0) {
                    if (a2 && vmm_user_range_ok(a2, 4))
                        *(int32_t*)a2 = ((code & 0xFF) << 8); // WIFEXITED(status)
                    return (int64_t)reaped;
                }
                if (!sched_has_child(me, target_pid)) return -L_ECHILD;
                if (options & 1) return 0; // WNOHANG
                sched_sleep_ms(5);
            }
        }

        case 62: { // kill(pid, sig)
            int pid = (int)(int32_t)a1, sig = (int)a2;
            if (sig < 0 || sig >= LINUX_NSIG) return -L_EINVAL;
            if (sig == 0) return sched_pid_alive((uint64_t)pid) ? 0 : -L_ESRCH;
            if (me && (pid == (int)me->pid || pid == task_tgid(me))) {
                linux_sig_proc_t* sp = sig_proc_get(task_tgid(me), 0);
                if (sp && sp->actions[sig].sa_handler > 1ULL && sp->actions[sig].sa_restorer) {
                    uint64_t gregs[18] = {
                        r->r8, r->r9, r->r10, r->r11, r->r12, r->r13, r->r14, r->r15,
                        r->rdi, r->rsi, r->rbp, r->rbx, r->rdx, 0 /* return 0 */, r->rcx,
                        r->rsp, r->rip, r->rflags
                    };
                    uint64_t nrip, nrsp, nrdi, nrsi, nrdx, nrfl;
                    if (setup_rt_sigframe(me, sig, 0, 0, 0, 0, &sp->actions[sig], gregs,
                                          &nrip, &nrsp, &nrdi, &nrsi, &nrdx, &nrfl)) {
                        r->rip = nrip; r->rsp = nrsp; r->rdi = nrdi; r->rsi = nrsi; r->rdx = nrdx; r->rflags = nrfl;
                        return 0;
                    }
                }
                if (sig == 9 || sig == 15 || sig == 6 || sig == 2) {
                    sched_kill_thread_group((uint64_t)task_tgid(me), me->pid);
                    sched_exit_current(128 + sig);
                }
                return 0;
            }
            if (sig == 9 || sig == 15 || sig == 2) {
                return sched_send_signal((uint64_t)pid, sig) == 0 ? 0 : -L_ESRCH;
            }
            return 0;
        }

        case 41: { // socket(domain, type, protocol)
            int stype = (int)(a2 & 0xFF);
            int kind = LFD_NONE;
            if (a1 == 1) kind = LFD_WLSOCK;                           // AF_UNIX
            else if (a1 == 2 && stype == 1) kind = LFD_TCP;           // AF_INET + SOCK_STREAM
            else if (a1 == 2 && stype == 2) kind = LFD_UDP;           // AF_INET + SOCK_DGRAM
            else return -L_EAFNOSUPPORT;

            linux_fd_t* s = lfd_alloc(task_tgid(me), kind);
            if (!s) return -L_EMFILE;
            if (a2 & 0x800) s->nonblock = 1; // SOCK_NONBLOCK
            if (kind == LFD_UDP) {
                s->net_idx = (int)net_drv_call(1 /* OV_UDP_OPEN */, 0, 0);
            }
            return s->fd;
        }

        case 42: { // connect(fd, sockaddr, addrlen)
            linux_fd_t* s = lfd_find(task_tgid(me), (int)a1);
            if (!s) return -L_ENOTSOCK;
            if (s->kind == LFD_WLSOCK) {
                if (a3 < 4 || a3 > sizeof(linux_sockaddr_un_t)) return -L_EINVAL;
                if (!vmm_user_range_ok(a2, a3)) return -L_EFAULT;
                const linux_sockaddr_un_t* sa = (const linux_sockaddr_un_t*)a2;
                if (sa->sun_family != 1) return -L_EAFNOSUPPORT;
                char path[112];
                uint64_t plen = a3 - 2;
                if (plen >= sizeof(path)) plen = sizeof(path) - 1;
                for (uint64_t i = 0; i < plen; i++) path[i] = sa->sun_path[i];
                path[plen] = '\0';
                if (!str_contains(path, "wayland")) return -L_ECONNREFUSED;
                int h = wl_bridge_open(task_tgid(me));
                if (h < 0) return -L_ECONNREFUSED;
                s->wl_handle = h;
                return 0;
            }
            if (s->kind == LFD_TCP || s->kind == LFD_UDP) {
                if (a3 < sizeof(linux_sockaddr_in_t) || !vmm_user_range_ok(a2, sizeof(linux_sockaddr_in_t)))
                    return -L_EFAULT;
                const linux_sockaddr_in_t* sa = (const linux_sockaddr_in_t*)a2;
                if (sa->sin_family != 2) return -L_EAFNOSUPPORT;
                uint32_t rip   = bswap32(sa->sin_addr);
                uint16_t rport = bswap16(sa->sin_port);
                s->peer_ip   = rip;
                s->peer_port = rport;
                if (s->kind == LFD_TCP) {
                    int idx = (int)net_drv_call(10 /* OV_TCP_CONNECT */,
                                                ((uint64_t)rip << 16) | rport, 0);
                    if (idx < 0) return -L_ECONNREFUSED;
                    s->net_idx = idx;
                }
                return 0;
            }
            return -L_ENOTSOCK;
        }

        case 44: { // sendto(fd, buf, len, flags, dest_addr, addrlen)
            linux_fd_t* s = lfd_find(task_tgid(me), (int)a1);
            if (!s) return -L_ENOTSOCK;
            if (a3 && !vmm_user_range_ok(a2, a3)) return -L_EFAULT;
            if (s->kind == LFD_TCP) return lsys_write(me, (int)a1, (const void*)a2, a3);
            if (s->kind == LFD_UDP && s->net_idx >= 0) {
                uint32_t rip = s->peer_ip;
                uint16_t rport = s->peer_port;
                if (a5 && a6 >= sizeof(linux_sockaddr_in_t) && vmm_user_range_ok(a5, sizeof(linux_sockaddr_in_t))) {
                    const linux_sockaddr_in_t* sa = (const linux_sockaddr_in_t*)a5;
                    rip   = bswap32(sa->sin_addr);
                    rport = bswap16(sa->sin_port);
                }
                static drv_udp_pkt_t pkt;
                uint32_t n = a3 > 1472 ? 1472 : (uint32_t)a3;
                pkt.ip = rip; pkt.port = rport; pkt.len = (uint16_t)n;
                for (uint32_t i = 0; i < n; i++) pkt.data[i] = ((const uint8_t*)a2)[i];
                int64_t rv = net_drv_call(3 /* OV_UDP_SEND */, (uint64_t)s->net_idx, (uint64_t)&pkt);
                return rv < 0 ? -L_EINVAL : rv;
            }
            return -L_ENOTSOCK;
        }

        case 45: { // recvfrom(fd, buf, len, flags, src_addr, addrlen)
            linux_fd_t* s = lfd_find(task_tgid(me), (int)a1);
            if (!s) return -L_ENOTSOCK;
            if (a3 && !vmm_user_range_ok(a2, a3)) return -L_EFAULT;
            if (s->kind == LFD_TCP) return lsys_read(me, (int)a1, (void*)a2, a3);
            if (s->kind == LFD_UDP && s->net_idx >= 0) {
                static drv_udp_pkt_t pkt;
                uint32_t start = timer_ticks;
                int nonblock = (s->nonblock || (a4 & 0x40)) ? 1 : 0;
                for (;;) {
                    int64_t rv = net_drv_call(4 /* OV_UDP_RECV */, (uint64_t)s->net_idx, (uint64_t)&pkt);
                    if (rv > 0) {
                        uint64_t n = (uint64_t)rv < a3 ? (uint64_t)rv : a3;
                        for (uint64_t i = 0; i < n; i++) ((uint8_t*)a2)[i] = pkt.data[i];
                        if (a5 && vmm_user_range_ok(a5, sizeof(linux_sockaddr_in_t))) {
                            linux_sockaddr_in_t* sa = (linux_sockaddr_in_t*)a5;
                            bzero_local(sa, sizeof(*sa));
                            sa->sin_family = 2;
                            sa->sin_port   = bswap16(pkt.port);
                            sa->sin_addr   = bswap32(pkt.ip);
                        }
                        return (int64_t)n;
                    }
                    if (rv < 0) return -L_ECONNREFUSED;
                    if (nonblock) return -L_EAGAIN;
                    if ((int32_t)(timer_ticks - start) >= 1500) return -L_EAGAIN;
                    sched_sleep_ms(5);
                }
            }
            return -L_ENOTSOCK;
        }

        case 43:  // accept
        case 288: // accept4
            return -L_EAGAIN;
        case 48: // shutdown
        case 49: // bind
        case 50: // listen (QLocalServer single-instance lock в Telegram Desktop!)
        case 54: // setsockopt
        case 55: { // getsockopt(fd, level, optname, optval, optlen) — обнуляем SO_ERROR!
            if (a4 && a5 && vmm_user_range_ok(a5, 4)) {
                uint32_t len = *(uint32_t*)a5;
                if (len > 64) len = 64;
                if (len && vmm_user_range_ok(a4, len)) bzero_local((void*)a4, len);
            }
            return 0;
        }

        case 46: // sendmsg
            return lsys_sendmsg(me, (int)a1, (const linux_msghdr_t*)a2, a3);

        case 47: // recvmsg
            return lsys_recvmsg(me, (int)a1, (linux_msghdr_t*)a2, a3);

        case 60: { // exit(code) — завершает только текущий поток (+ CLONE_CHILD_CLEARTID для pthread_join)
            if (me && me->clear_tid_addr && vmm_user_range_ok(me->clear_tid_addr, 4)) {
                *(volatile uint32_t*)me->clear_tid_addr = 0;
                futex_wake_addr(me->cr3, me->clear_tid_addr, 1);
            }
            if (me && me->is_process) sched_exit_current((int)a1);
            return 0;
        }

        case 231: { // exit_group(code) — завершает все потоки процесса
            if (me) {
                linux_vma_clear(me->cr3);
                sched_kill_thread_group((uint64_t)task_tgid(me), me->pid);
            }
            if (me && me->is_process) sched_exit_current((int)a1);
            return 0;
        }

        case 234: // tgkill(tgid, tid, sig)
            return 0;

        case 63: { // uname
            if (!vmm_user_range_ok(a1, sizeof(linux_utsname_t))) return -L_EFAULT;
            linux_utsname_t* u = (linux_utsname_t*)a1;
            bzero_local(u, sizeof(*u));
            copy_cstr(u->sysname,    "Linux",                     65);
            copy_cstr(u->nodename,   "overOS",                    65);
            copy_cstr(u->release,    "6.12.0-overOS",             65);
            copy_cstr(u->version,    "#1 overOS Linux-ABI x86_64",65);
            copy_cstr(u->machine,    "x86_64",                    65);
            copy_cstr(u->domainname, "(none)",                    65);
            return 0;
        }

        case 72: { // fcntl(fd, cmd, arg)
            int fd = (int)a1;
            int cmd = (int)a2;
            if (cmd == 0 || cmd == 1030) { // F_DUPFD / F_DUPFD_CLOEXEC (libwayland-client SCM_RIGHTS!)
                if (fd >= LINUX_FD_BASE) {
                    linux_fd_t* src = lfd_find(task_tgid(me), fd);
                    if (!src) return -L_EBADF;
                    linux_fd_t* dst = lfd_alloc(task_tgid(me), src->kind);
                    if (!dst) return -L_EMFILE;
                    dst->shm_id     = src->shm_id;
                    dst->size       = src->size;
                    dst->wl_handle  = src->wl_handle;
                    dst->pipe_idx   = src->pipe_idx;
                    dst->net_idx    = src->net_idx;
                    dst->peer_ip    = src->peer_ip;
                    dst->peer_port  = src->peer_port;
                    dst->ev_counter = src->ev_counter;
                    dst->timer_exp  = src->timer_exp;
                    dst->timer_int  = src->timer_int;
                    dst->nonblock   = src->nonblock;
                    if (dst->kind == LFD_PIPE_R && dst->pipe_idx >= 0) s_pipes[dst->pipe_idx].readers++;
                    if (dst->kind == LFD_PIPE_W && dst->pipe_idx >= 0) s_pipes[dst->pipe_idx].writers++;
                    return dst->fd;
                }
                file_descriptor_t** fdt = sched_fd_table(me);
                if (fd >= 0 && fd < MAX_FD && fdt && fdt[fd]) {
                    int min_fd = (int)a3;
                    if (min_fd < 0) min_fd = 0;
                    for (int n = min_fd; n < MAX_FD; n++) {
                        if (!fdt[n]) {
                            fdt[n] = fdt[fd];
                            fdt[n]->ref_count++;
                            return n;
                        }
                    }
                    return -L_EMFILE;
                }
                return -L_EBADF;
            }
            if (cmd == 1 || cmd == 2) return 0; // F_GETFD / F_SETFD
            if (cmd == 3) { // F_GETFL
                linux_fd_t* s = lfd_find(task_tgid(me), fd);
                return (s && s->nonblock) ? 0x800 : 0;
            }
            if (cmd == 4) { // F_SETFL
                linux_fd_t* s = lfd_find(task_tgid(me), fd);
                if (s) s->nonblock = (a3 & 0x800) ? 1 : 0;
                return 0;
            }
            return 0;
        }

        case 77: { // ftruncate(fd, length)
            linux_fd_t* s = lfd_find(task_tgid(me), (int)a1);
            if (!s || s->kind != LFD_MEMFD) return -L_EBADF;
            if (a2 == 0) {
                s->size = 0;
                return 0;
            }
            if (a2 > SHM_MAX_SIZE) return -L_EINVAL;
            if (s->shm_id >= 0 && a2 <= s->size) {
                s->size = a2;
                return 0;
            }
            if (s->shm_id >= 0) shm_destroy(me, s->shm_id);
            int id = shm_create(me, a2);
            if (id < 0) return -L_ENOMEM;
            s->shm_id = id;
            s->size   = a2;
            return 0;
        }

        case 79: { // getcwd(buf, size)
            if (!a2 || !vmm_user_range_ok(a1, a2)) return -L_EFAULT;
            const char* cwd = (me && me->cwd[0]) ? me->cwd : "/";
            copy_cstr((char*)a1, cwd, a2);
            return (int64_t)(cstr_len(cwd) + 1);
        }

        case 89:   // readlink(path, buf, bufsiz)
        case 267: { // readlinkat(dirfd, path, buf, bufsiz)
            uint64_t p_arg = (nr == 89) ? a1 : a2;
            uint64_t b_arg = (nr == 89) ? a2 : a3;
            uint64_t s_arg = (nr == 89) ? a3 : a4;
            if (!vmm_user_str_ok(p_arg, 256) || !vmm_user_range_ok(b_arg, s_arg)) return -L_EFAULT;
            const char* rp = (const char*)p_arg;
            if (str_eq(rp, "/proc/self/exe") && me && me->exe[0]) {
                uint64_t l = cstr_len(me->exe);
                if (l > s_arg) l = s_arg;
                for (uint64_t i = 0; i < l; i++) ((char*)b_arg)[i] = me->exe[i];
                return (int64_t)l;
            }
            // POSIX: readlink() на обычном файле/каталоге обязан вернуть -EINVAL (иначе realpath() в JVM падает с ENOENT!)
            fs_lock();
            int ex = fs_dir_exists(rp) || fs_file_exists(rp);
            fs_unlock();
            return ex ? -L_EINVAL : -L_ENOENT;
        }

        case 102: // getuid
        case 107: // geteuid
            return me ? (int64_t)me->uid : 0;

        case 104: // getgid
        case 108: // getegid
            return me ? (int64_t)me->gid : 0;

        case 158: { // arch_prctl(code, addr)
            if (a1 == 0x1002) { // ARCH_SET_FS
                if (me) me->fs_base = a2;
                uint32_t lo = (uint32_t)(a2 & 0xFFFFFFFFULL);
                uint32_t hi = (uint32_t)(a2 >> 32);
                __asm__ volatile("wrmsr" :: "c"(0xC0000100U), "a"(lo), "d"(hi));
                return 0;
            }
            if (a1 == 0x1003) { // ARCH_GET_FS
                if (!vmm_user_range_ok(a2, 8)) return -L_EFAULT;
                *(uint64_t*)a2 = me ? me->fs_base : 0;
                return 0;
            }
            return -L_EINVAL;
        }

        case 202: { // futex(uaddr, op, val, timeout, ...) — реальная очередь ожидания FUTEX_WAIT / FUTEX_WAKE
            int op = (int)(a2 & 0x7F);
            if (op == 0 || op == 9) { // FUTEX_WAIT (relative) / FUTEX_WAIT_BITSET (absolute!)
                int tms = futex_calc_timeout_ms(a2, a4);
                return futex_wait_addr(me, a1, (uint32_t)a3, tms);
            }
            if (op == 1 || op == 10) { // FUTEX_WAKE / FUTEX_WAKE_BITSET
                return futex_wake_addr(me->cr3, a1, (int)a3);
            }
            return -L_ENOSYS;
        }

        case 213: // epoll_create
        case 291: { // epoll_create1
            linux_fd_t* s = lfd_alloc(task_tgid(me), LFD_EPOLL);
            return s ? s->fd : -L_EMFILE;
        }

        case 233: { // epoll_ctl(epfd, op, fd, event)
            linux_fd_t* ep = lfd_find(task_tgid(me), (int)a1);
            if (!ep || ep->kind != LFD_EPOLL) return -L_EBADF;
            int op = (int)a2, tfd = (int)a3;
            if (op == 1) { // EPOLL_CTL_ADD (защита от дубликатов)
                if (!vmm_user_range_ok(a4, sizeof(linux_epoll_event_t))) return -L_EFAULT;
                const linux_epoll_event_t* ev = (const linux_epoll_event_t*)a4;
                for (int i = 0; i < ep->ep_count; i++) {
                    if (ep->ep_items[i].fd == tfd) {
                        ep->ep_items[i].events = ev->events;
                        ep->ep_items[i].data   = ev->data;
                        return 0;
                    }
                }
                if (ep->ep_count >= EPOLL_MAX_ITEMS) return -L_ENOMEM;
                ep->ep_items[ep->ep_count].fd     = tfd;
                ep->ep_items[ep->ep_count].events = ev->events;
                ep->ep_items[ep->ep_count].data   = ev->data;
                ep->ep_count++;
                return 0;
            }
            if (op == 2) { // EPOLL_CTL_DEL
                for (int i = 0; i < ep->ep_count; i++) {
                    if (ep->ep_items[i].fd == tfd) {
                        for (int j = i + 1; j < ep->ep_count; j++) ep->ep_items[j - 1] = ep->ep_items[j];
                        ep->ep_count--;
                        break;
                    }
                }
                return 0;
            }
            if (op == 3) { // EPOLL_CTL_MOD
                if (!vmm_user_range_ok(a4, sizeof(linux_epoll_event_t))) return -L_EFAULT;
                const linux_epoll_event_t* ev = (const linux_epoll_event_t*)a4;
                for (int i = 0; i < ep->ep_count; i++) {
                    if (ep->ep_items[i].fd == tfd) {
                        ep->ep_items[i].events = ev->events;
                        ep->ep_items[i].data   = ev->data;
                        break;
                    }
                }
                return 0;
            }
            return -L_EINVAL;
        }

        case 232: // epoll_wait(epfd, events, maxevents, timeout)
        case 281: { // epoll_pwait
            linux_fd_t* ep = lfd_find(task_tgid(me), (int)a1);
            if (!ep || ep->kind != LFD_EPOLL) return -L_EBADF;
            int maxev = (int)a3;
            int timeout_ms = (int)(int32_t)a4;
            if (maxev <= 0 || maxev > 64) return -L_EINVAL;
            if (!vmm_user_range_ok(a2, (uint64_t)maxev * sizeof(linux_epoll_event_t))) return -L_EFAULT;
            linux_epoll_event_t* out = (linux_epoll_event_t*)a2;
            uint32_t start = timer_ticks;
            for (;;) {
                int ready = 0;
                for (int i = 0; i < ep->ep_count && ready < maxev; i++) {
                    linux_fd_t* s = lfd_find(task_tgid(me), ep->ep_items[i].fd);
                    uint32_t ev = lfd_poll_events(me, s, ep->ep_items[i].events);
                    if (ev) {
                        out[ready].events = ev;
                        out[ready].data   = ep->ep_items[i].data;
                        ready++;
                    }
                }
                if (ready > 0 || timeout_ms == 0) return ready;
                uint32_t step = 4;
                if (timeout_ms > 0) {
                    uint32_t elapsed = timer_ticks - start;
                    if (elapsed >= (uint32_t)timeout_ms) return 0;
                    uint32_t rem = (uint32_t)timeout_ms - elapsed;
                    if (rem < step) step = rem;
                }
                sched_sleep_poll_ms(step);
            }
        }

        case 218: // set_tid_address
            return me ? (int64_t)me->pid : 1;

        case 201: { // time(tloc)
            int64_t now = rtc_unix_time();
            if (a1 && vmm_user_range_ok(a1, 8)) *(int64_t*)a1 = now;
            return now;
        }

        case 228: { // clock_gettime(clk_id, tp)
            if (!vmm_user_range_ok(a2, sizeof(linux_timespec_t))) return -L_EFAULT;
            linux_timespec_t* ts = (linux_timespec_t*)a2;
            if (a1 == 0 || a1 == 5) { // CLOCK_REALTIME / CLOCK_REALTIME_COARSE
                int64_t ms = rtc_unix_ms();
                ts->tv_sec  = ms / 1000LL;
                ts->tv_nsec = (ms % 1000LL) * 1000000LL;
            } else {                  // CLOCK_MONOTONIC / прочие
                uint32_t t = *(volatile uint32_t*)&timer_ticks;
                ts->tv_sec  = (int64_t)(t / 1000U);
                ts->tv_nsec = (int64_t)((t % 1000U) * 1000000U);
            }
            return 0;
        }

        case 257: { // openat(dirfd, path, flags, mode)
            if (!vmm_user_str_ok(a2, 256)) return -L_EFAULT;
            return lsys_open_path(me, (const char*)a2, (uint32_t)a3);
        }

        case 262: { // newfstatat(dirfd, path, statbuf, flags)
            if (!vmm_user_str_ok(a2, 256) || !vmm_user_range_ok(a3, 144)) return -L_EFAULT;
            const char* path = (const char*)a2;
            if ((a4 & 0x1000) && path[0] == '\0') { // AT_EMPTY_PATH -> fstat(dirfd)
                return lsys_fstat(me, (int)a1, (void*)a3);
            }
            {
                const char* vd = lsys_vfile_lookup(path);
                if (vd) {
                    fill_linux_stat((void*)a3, hash_path_ino(path), 0100444, cstr_len(vd));
                    return 0;
                }
            }
            fs_lock();
            int is_d = fs_dir_exists(path);
            int ex = is_d || fs_file_exists(path);
            uint32_t sz = (!is_d && ex) ? fs_file_size(path) : 0;
            fs_unlock();
            if (!ex) return -L_ENOENT;
            fill_linux_stat((void*)a3, hash_path_ino(path), is_d ? 0040755 : 0100755, sz);
            return 0;
        }

        case 269: { // faccessat(dirfd, path, mode)
            if (!vmm_user_str_ok(a2, 256)) return -L_EFAULT;
            if (lsys_vfile_lookup((const char*)a2)) return 0;
            fs_lock();
            int ex = fs_dir_exists((const char*)a2) || fs_file_exists((const char*)a2);
            fs_unlock();
            return ex ? 0 : -L_ENOENT;
        }

        case 271: { // ppoll(fds, nfds, tmo_p, sigmask)
            uint64_t nfds = a2;
            int timeout_ms = -1;
            if (a3 && vmm_user_range_ok(a3, sizeof(linux_timespec_t))) {
                const linux_timespec_t* ts = (const linux_timespec_t*)a3;
                int64_t ms = ts->tv_sec * 1000LL + ts->tv_nsec / 1000000LL;
                if (ms == 0 && ts->tv_nsec > 0) ms = 1;
                if (ms < 0) ms = 0;
                if (ms > 600000LL) ms = 600000LL;
                timeout_ms = (int)ms;
            }
            if (nfds > 128) return -L_EINVAL;
            if (nfds && !vmm_user_range_ok(a1, nfds * sizeof(linux_pollfd_t))) return -L_EFAULT;
            linux_pollfd_t* fds = (linux_pollfd_t*)a1;
            uint32_t start = timer_ticks;
            for (;;) {
                int ready = 0;
                for (uint64_t i = 0; i < nfds; i++) {
                    fds[i].revents = 0;
                    linux_fd_t* s = lfd_find(task_tgid(me), fds[i].fd);
                    uint32_t ev = lfd_poll_events(me, s, (uint32_t)(uint16_t)fds[i].events);
                    if (ev) {
                        fds[i].revents = (int16_t)ev;
                        ready++;
                    }
                }
                if (ready > 0 || timeout_ms == 0) return ready;
                uint32_t step = 4;
                if (timeout_ms > 0) {
                    uint32_t elapsed = timer_ticks - start;
                    if (elapsed >= (uint32_t)timeout_ms) return 0;
                    uint32_t rem = (uint32_t)timeout_ms - elapsed;
                    if (rem < step) step = rem;
                }
                sched_sleep_poll_ms(step);
            }
        }

        case 273: // set_robust_list
            return 0;

        case 302: { // prlimit64(pid, resource, new_limit, old_limit)
            if (a4 && vmm_user_range_ok(a4, 16)) {
                uint64_t* ol = (uint64_t*)a4;
                if (a2 == 3) { ol[0] = 2ULL * 1024 * 1024; ol[1] = 8ULL * 1024 * 1024; } // RLIMIT_STACK = 2MB (экономит RAM на потоках)
                else if (a2 == 7) { ol[0] = 256; ol[1] = 256; }                           // RLIMIT_NOFILE
                else { ol[0] = ~0ULL; ol[1] = ~0ULL; }
            }
            return 0;
        }

        case 284: // eventfd
        case 290: { // eventfd2(initval, flags)
            linux_fd_t* s = lfd_alloc(task_tgid(me), LFD_EVENTFD);
            if (!s) return -L_EMFILE;
            s->ev_counter = a1;
            if (nr == 290 && (a2 & 0x800)) s->nonblock = 1;
            return s->fd;
        }

        case 318: { // getrandom(buf, buflen, flags)
            if (a2 && !vmm_user_range_ok(a1, a2)) return -L_EFAULT;
            uint8_t* out = (uint8_t*)a1;
            uint32_t lo, hi;
            __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
            uint64_t st = ((uint64_t)hi << 32) | lo | 1ULL;
            for (uint64_t i = 0; i < a2; i++) {
                st = st * 6364136223846793005ULL + 1442695040888963407ULL;
                out[i] = (uint8_t)(st >> 56);
            }
            return (int64_t)a2;
        }

        case 319: { // memfd_create(name, flags)
            linux_fd_t* s = lfd_alloc(task_tgid(me), LFD_MEMFD);
            if (!s) return -L_EMFILE;
            return s->fd;
        }

        // --- Дополнительные Linux сисколлы для Qt6 / GLib / Telegram Desktop ---
        case 73:  // flock
        case 74:  // fsync
        case 75:  // fdatasync
        case 90:  // chmod
        case 91:  // fchmod
        case 92:  // chown
        case 93:  // fchown
        case 157: // prctl
        case 280: // utimensat
            return 0;

        case 285: { // fallocate(fd, mode, offset, len) — Qt6 Wayland выделяет SHM-буфер через fallocate!
            int fd = (int)a1;
            uint64_t want = a3 + a4;
            if (fd >= LINUX_FD_BASE && want > 0 && want <= SHM_MAX_SIZE) {
                linux_fd_t* s = lfd_find(task_tgid(me), fd);
                if (s && s->kind == LFD_MEMFD) {
                    if (s->shm_id >= 0) shm_destroy(me, s->shm_id);
                    int id = shm_create(me, want);
                    if (id < 0) return -L_ENOMEM;
                    s->shm_id = id;
                    s->size   = want;
                }
            }
            return 0;
        }

        case 51: // getsockname
        case 52: { // getpeername
            if (a2 && a3 && vmm_user_range_ok(a3, 4)) {
                uint32_t* al = (uint32_t*)a3;
                if (*al >= 16 && vmm_user_range_ok(a2, 16)) {
                    uint8_t* sa = (uint8_t*)a2;
                    for (int i = 0; i < 16; i++) sa[i] = 0;
                    *(uint16_t*)sa = 2; // AF_INET
                    *al = 16;
                }
            }
            return 0;
        }

        case 53: { // socketpair(domain, type, protocol, sv[2])
            if (!a4 || !vmm_user_range_ok(a4, 8)) return -L_EFAULT;
            int pi = -1;
            for (int i = 0; i < 32; i++) if (!s_pipes[i].used) { pi = i; break; }
            if (pi < 0) return -L_EMFILE;
            s_pipes[pi].used = 1; s_pipes[pi].rpos = 0; s_pipes[pi].wpos = 0;
            s_pipes[pi].count = 0; s_pipes[pi].readers = 1; s_pipes[pi].writers = 1;
            linux_fd_t* r = lfd_alloc(task_tgid(me), LFD_PIPE_R);
            linux_fd_t* w = lfd_alloc(task_tgid(me), LFD_PIPE_W);
            if (!r || !w) { s_pipes[pi].used = 0; return -L_EMFILE; }
            r->pipe_idx = pi; w->pipe_idx = pi;
            if (a2 & 0x800) { r->nonblock = 1; w->nonblock = 1; }
            ((int32_t*)a4)[0] = r->fd;
            ((int32_t*)a4)[1] = w->fd;
            return 0;
        }

        case 80: { // chdir(path)
            if (!vmm_user_str_ok(a1, 256)) return -L_EFAULT;
            fs_lock();
            int ok = fs_change_dir((const char*)a1);
            fs_unlock();
            return ok ? 0 : -L_ENOENT;
        }

        case 96: { // gettimeofday(tv, tz)
            if (a1 && vmm_user_range_ok(a1, 16)) {
                int64_t* tv = (int64_t*)a1;
                uint32_t t = timer_ticks;
                tv[0] = rtc_unix_time();
                tv[1] = (int64_t)((t % 1000U) * 1000U);
            }
            if (a2 && vmm_user_range_ok(a2, 8)) {
                ((int32_t*)a2)[0] = 0; ((int32_t*)a2)[1] = 0;
            }
            return 0;
        }

        case 229: { // clock_getres(clk_id, res)
            if (a2 && vmm_user_range_ok(a2, sizeof(linux_timespec_t))) {
                linux_timespec_t* ts = (linux_timespec_t*)a2;
                ts->tv_sec = 0; ts->tv_nsec = 1000000;
            }
            return 0;
        }

        case 247: // waitid
            return -10; // ECHILD

        case 82:   // rename(old, new)
        case 264:  // renameat(olddirfd, oldpath, newdirfd, newpath)
        case 316: { // renameat2(olddirfd, oldpath, newdirfd, newpath, flags)
            const char* oldp = (nr == 82) ? (const char*)a1 : (const char*)a2;
            const char* newp = (nr == 82) ? (const char*)a2 : (const char*)a4;
            if (!oldp || !newp || !vmm_user_str_ok((uint64_t)oldp, 256) || !vmm_user_str_ok((uint64_t)newp, 256))
                return -L_EFAULT;
            if (str_eq(oldp, newp)) return 0;
            fs_lock();
            int rr = fs_rename(oldp, newp);
            if (rr == 0) { fs_unlock(); return 0; }
            if (rr == -1) { fs_unlock(); return -L_ENOENT; }
            // Fallback для ФС без атомарного rename (FAT32/btrfs): копируем <= 1 МБ, удаляем ТОЛЬКО при успехе!
            if (!fs_file_exists(oldp)) { fs_unlock(); return -L_ENOENT; }
            uint32_t sz = fs_file_size(oldp);
            if (sz > 1024 * 1024) { fs_unlock(); return -L_ENOSYS; } // НИКОГДА не уничтожаем файлы > 1 МБ!
            static uint8_t ren_buf[1024 * 1024];
            if (sz == 0) {
                if (!fs_write_file(newp, "", 0)) { fs_unlock(); return -L_EINVAL; }
                fs_remove_file(oldp);
            } else {
                int r = fs_read_file(oldp, ren_buf, sz);
                if (r <= 0 || !fs_write_file(newp, ren_buf, (uint32_t)r)) { fs_unlock(); return -L_EINVAL; }
                fs_remove_file(oldp);
            }
            fs_unlock();
            return 0;
        }

        case 83:   // mkdir(path, mode)
        case 258: { // mkdirat(dirfd, path, mode)
            const char* p = (nr == 83) ? (const char*)a1 : (const char*)a2;
            if (!p || !vmm_user_str_ok((uint64_t)p, 256)) return -L_EFAULT;
            char clean[512];
            int cn = 0;
            for (const char* q = p; *q && cn < 511; q++) {
                if (*q == '/' && cn > 0 && clean[cn - 1] == '/') continue;
                clean[cn++] = *q;
            }
            while (cn > 1 && clean[cn - 1] == '/') cn--;
            clean[cn] = '\0';
            if (cn == 0) return -L_ENOENT;
            fs_lock();
            if (fs_dir_exists(clean) || fs_file_exists(clean)) {
                fs_unlock();
                return -L_EEXIST;
            }
            int ok = fs_make_folder(clean);
            fs_unlock();
            return ok ? 0 : -L_ENOENT;
        }

        case 84:   // rmdir
        case 87:   // unlink
        case 263: { // unlinkat
            const char* p = (nr == 263) ? (const char*)a2 : (const char*)a1;
            if (!p || !vmm_user_range_ok((uint64_t)p, 1)) return -L_EFAULT;
            fs_lock();
            fs_remove_file(p);
            fs_unlock();
            return 0;
        }

        case 95:  // umask
            return 022;
        case 98: { // getrusage
            if (a2 && vmm_user_range_ok(a2, 144)) {
                uint8_t* p = (uint8_t*)a2;
                for (int i = 0; i < 144; i++) p[i] = 0;
            }
            return 0;
        }
        case 99: { // sysinfo
            if (!a1 || !vmm_user_range_ok(a1, 112)) return -L_EFAULT;
            uint8_t* p = (uint8_t*)a1;
            for (int i = 0; i < 112; i++) p[i] = 0;
            *(uint64_t*)(p + 0)  = timer_ticks / 1000;
            *(uint64_t*)(p + 32) = 1024ULL * 1024 * 1024; // totalram 1GB
            *(uint64_t*)(p + 40) = 512ULL * 1024 * 1024;  // freeram
            *(uint32_t*)(p + 104) = 1;                    // mem_unit
            return 0;
        }
        case 110: // getppid
        case 111: // getpgrp
        case 112: // setsid
            return (int64_t)task_tgid(me);
        case 115: // getgroups
            return 0;
        case 118: // getresuid
        case 120: { // getresgid
            uint32_t v = (nr == 118) ? (uint32_t)me->uid : (uint32_t)me->gid;
            if (a1 && vmm_user_range_ok(a1, 4)) *(uint32_t*)a1 = v;
            if (a2 && vmm_user_range_ok(a2, 4)) *(uint32_t*)a2 = v;
            if (a3 && vmm_user_range_ok(a3, 4)) *(uint32_t*)a3 = v;
            return 0;
        }

        case 137: // statfs
        case 138: { // fstatfs
            if (!a2 || !vmm_user_range_ok(a2, 120)) return -L_EFAULT;
            uint64_t* sf = (uint64_t*)a2;
            for (int i = 0; i < 15; i++) sf[i] = 0;
            sf[0] = 0xEF53;   // f_type (EXT2_SUPER_MAGIC)
            sf[1] = 4096;     // f_bsize
            sf[2] = 262144;   // f_blocks (1 GB)
            sf[3] = 131072;   // f_bfree
            sf[4] = 131072;   // f_bavail
            sf[5] = 65536;    // f_files
            sf[6] = 60000;    // f_ffree
            sf[8] = 255;      // f_namelen
            sf[9] = 4096;     // f_frsize
            return 0;
        }

        case 204: { // sched_getaffinity(pid, cpusetsize, mask) — сообщаем все доступные ядра (BSP + AP)!
            if (!a3 || a2 < 8 || !vmm_user_range_ok(a3, a2)) return -L_EFAULT;
            uint8_t* m = (uint8_t*)a3;
            for (uint64_t i = 0; i < a2; i++) m[i] = 0;
            int ncpus = 1 + smp_online();
            if (ncpus > 64) ncpus = 64;
            uint64_t mask = (ncpus >= 64) ? ~0ULL : ((1ULL << ncpus) - 1ULL);
            *(uint64_t*)m = mask;
            return 8;
        }

        case 217: { // getdents64(fd, dirp, count)
            if (!a2 || a3 < 32 || !vmm_user_range_ok(a2, a3)) return -L_EFAULT;
            int fd = (int)a1;
            file_descriptor_t** fdt = sched_fd_table(me);
            if (fd < 0 || fd >= MAX_FD || !fdt || !fdt[fd] || !fdt[fd]->node) return -L_EBADF;
            file_descriptor_t* f = fdt[fd];
            static fs_file_info_t dlist[256];
            fs_lock();
            int n = fs_get_dir_files(f->node->name, dlist, 256);
            fs_unlock();
            if (n <= 0 || (int)f->offset >= n) return 0;
            uint8_t* out = (uint8_t*)a2;
            uint64_t pos = 0;
            int i = (int)f->offset;
            for (; i < n; i++) {
                const char* nm = dlist[i].clean_name[0] ? dlist[i].clean_name : dlist[i].name;
                uint64_t nl = 0; while (nm[nl]) nl++;
                uint16_t reclen = (uint16_t)((19 + nl + 1 + 7) & ~7ULL);
                if (pos + reclen > a3) break;
                for (uint16_t z = 0; z < reclen; z++) out[pos + z] = 0;
                *(uint64_t*)(out + pos + 0) = (uint64_t)(i + 2);          // d_ino
                *(uint64_t*)(out + pos + 8) = (uint64_t)(i + 1);          // d_off
                *(uint16_t*)(out + pos + 16) = reclen;                    // d_reclen
                out[pos + 18] = (dlist[i].attr & 0x10) ? 4 : 8;           // DT_DIR(4) / DT_REG(8)
                for (uint64_t k = 0; k < nl; k++) out[pos + 19 + k] = (uint8_t)nm[k];
                pos += reclen;
            }
            f->offset = (uint64_t)i;
            return (int64_t)pos;
        }

        case 253: // inotify_init
        case 294: { // inotify_init1
            linux_fd_t* s = lfd_alloc(task_tgid(me), LFD_INOTIFY);
            if (!s) return -L_EMFILE;
            return s->fd;
        }
        case 254: // inotify_add_watch
            return 1;
        case 255: // inotify_rm_watch
            return 0;

        case 283: { // timerfd_create(clockid, flags)
            linux_fd_t* s = lfd_alloc(task_tgid(me), LFD_TIMERFD);
            if (!s) return -L_EMFILE;
            if (a2 & 0x800) s->nonblock = 1;
            return s->fd;
        }
        case 286: { // timerfd_settime(fd, flags, new_value, old_value)
            linux_fd_t* s = lfd_find(task_tgid(me), (int)a1);
            if (!s || s->kind != LFD_TIMERFD) return -L_EBADF;
            if (a3 && vmm_user_range_ok(a3, 32)) {
                const int64_t* nv = (const int64_t*)a3;
                int64_t int_ms = nv[0] * 1000LL + nv[1] / 1000000LL;
                int64_t val_ms = nv[2] * 1000LL + nv[3] / 1000000LL;
                if (int_ms == 0 && nv[1] > 0) int_ms = 1;
                if (val_ms == 0 && nv[3] > 0) val_ms = 1;
                s->timer_int = int_ms > 0 ? (uint32_t)int_ms : 0;
                if (nv[2] == 0 && nv[3] == 0) {
                    s->timer_exp = 0; // disarmed
                } else if (a2 & 1) { // TFD_TIMER_ABSTIME (CLOCK_MONOTONIC)
                    int64_t now_ms = (int64_t)timer_ticks;
                    int64_t diff = val_ms - now_ms;
                    if (diff < 1) diff = 1;
                    if (diff > 600000LL) diff = 600000LL;
                    s->timer_exp = timer_ticks + (uint32_t)diff;
                } else {
                    if (val_ms < 1) val_ms = 1;
                    if (val_ms > 600000LL) val_ms = 600000LL;
                    s->timer_exp = timer_ticks + (uint32_t)val_ms;
                }
            }
            return 0;
        }
        case 287: { // timerfd_gettime
            if (a2 && vmm_user_range_ok(a2, 32)) {
                uint8_t* p = (uint8_t*)a2;
                for (int i = 0; i < 32; i++) p[i] = 0;
            }
            return 0;
        }

        case 332: { // statx(dirfd, pathname, flags, mask, statxbuf)
            if (!a5 || !vmm_user_range_ok(a5, 256)) return -L_EFAULT;
            const char* p = (const char*)a2;
            uint64_t sz = 0;
            uint64_t ino = 100;
            int is_dir = 0, exists = 0;
            if (p && vmm_user_range_ok((uint64_t)p, 1) && p[0]) {
                fs_lock();
                if (fs_dir_exists(p)) { exists = 1; is_dir = 1; }
                else if (fs_file_exists(p)) { exists = 1; sz = fs_file_size(p); }
                fs_unlock();
                ino = hash_path_ino(p);
            } else if ((int)a1 >= 0 && (int)a1 < MAX_FD) {
                file_descriptor_t** fdt = sched_fd_table(me);
                if (fdt && fdt[(int)a1] && fdt[(int)a1]->node) {
                    exists = 1;
                    is_dir = (fdt[(int)a1]->node->type == VFS_DIRECTORY);
                    sz = fdt[(int)a1]->node->size;
                    ino = hash_path_ino(fdt[(int)a1]->node->name);
                }
            }
            if (!exists) return -L_ENOENT;
            uint8_t* stx = (uint8_t*)a5;
            for (int i = 0; i < 256; i++) stx[i] = 0;
            *(uint32_t*)(stx + 0)  = 0x7FFU;                              // stx_mask
            *(uint32_t*)(stx + 4)  = 4096;                                // stx_blksize
            *(uint32_t*)(stx + 16) = 1;                                   // stx_nlink
            *(uint16_t*)(stx + 28) = is_dir ? 0040755 : 0100755;          // stx_mode
            *(uint64_t*)(stx + 32) = ino ? ino : 100;                     // stx_ino (уникальный для каждого JAR!)
            *(uint64_t*)(stx + 40) = sz;                                  // stx_size
            *(uint64_t*)(stx + 48) = (sz + 511) / 512;                    // stx_blocks
            *(uint32_t*)(stx + 136) = 1;                                  // stx_dev_major
            return 0;
        }

        default:
            if (nr < 512 && !s_unimpl_seen[nr]) {
                s_unimpl_seen[nr] = 1;
                abi_serial_puts("[linux_abi] unimpl syscall ");
                abi_serial_u64(nr);
                abi_serial_puts("\n");
            }
            return -L_ENOSYS;
    }
}
