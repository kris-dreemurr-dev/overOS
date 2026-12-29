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
#include "ipc.h"
#include "tty.h"
#include "../fs/vfs.h"
#include "../fs/fs.h"
#include "../memory/pmm.h"
#include "../memory/vmm.h"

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

static int64_t rtc_unix_time(void) {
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

// --- Очередь ожидания futex ---
#define FUTEX_MAX_WAITERS 32
typedef struct {
    int      used;
    uint64_t cr3;
    uint64_t uaddr;
    task_t*  task;
} futex_waiter_t;
static futex_waiter_t s_futex_waiters[FUTEX_MAX_WAITERS];

static int futex_wake_addr(uint64_t cr3, uint64_t uaddr, int max_wake) {
    int woken = 0;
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
    return woken;
}

static int futex_wait_addr(task_t* me, uint64_t uaddr, uint32_t expected, int timeout_ms) {
    if (!vmm_user_range_ok(uaddr, 4)) return -14;
    if (*(volatile uint32_t*)uaddr != expected) return -11; // EAGAIN
    int slot = -1;
    for (int i = 0; i < FUTEX_MAX_WAITERS; i++) {
        if (!s_futex_waiters[i].used) { slot = i; break; }
    }
    if (slot < 0) { sched_sleep_ms(1); return 0; }

    s_futex_waiters[slot].used  = 1;
    s_futex_waiters[slot].cr3   = me->cr3;
    s_futex_waiters[slot].uaddr = uaddr;
    s_futex_waiters[slot].task  = me;

    uint32_t start = timer_ticks;
    while (s_futex_waiters[slot].used) {
        if (*(volatile uint32_t*)uaddr != expected) break;
        if (timeout_ms >= 0 && (int32_t)(timer_ticks - start) >= timeout_ms) break;
        me->wake_tick  = timer_ticks + 5;
        me->wait_flags = WAIT_TIMER;
        me->state      = TASK_SLEEPING;
        sched_yield();
        me->wait_flags = 0;
    }
    s_futex_waiters[slot].used = 0;
    return 0;
}

// Linux errno (отрицательные возвраты сисколлов)
#define L_ENOENT       2
#define L_EBADF        9
#define L_EAGAIN       11
#define L_ENOMEM       12
#define L_EFAULT       14
#define L_EINVAL       22
#define L_EMFILE       24
#define L_ENOSYS       38
#define L_ENOTSOCK     88
#define L_EAFNOSUPPORT 97
#define L_ECONNREFUSED 111

// Специальные файловые дескрипторы Linux-слоя (не пересекаются с VFS 0..63)
#define LINUX_FD_BASE   128
#define LINUX_FD_SLOTS  64
#define PIPE_BUF_SIZE   2048
#define EPOLL_MAX_ITEMS 16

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
    int          nonblock;
    int          ep_count;
    epoll_item_t ep_items[EPOLL_MAX_ITEMS];
} linux_fd_t;

static linux_fd_t   s_lfds[LINUX_FD_SLOTS];
static linux_pipe_t s_pipes[16];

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
        shm_destroy(me, s->shm_id);
    }
    if ((s->kind == LFD_PIPE_R || s->kind == LFD_PIPE_W) && s->pipe_idx >= 0 && s->pipe_idx < 16) {
        linux_pipe_t* p = &s_pipes[s->pipe_idx];
        if (s->kind == LFD_PIPE_R && p->readers > 0) p->readers--;
        if (s->kind == LFD_PIPE_W && p->writers > 0) p->writers--;
        if (p->readers == 0 && p->writers == 0) p->used = 0;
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
}

// Безопасное копирование строк / буферов
static void bzero_local(void* p, uint64_t n) {
    uint8_t* b = (uint8_t*)p;
    for (uint64_t i = 0; i < n; i++) b[i] = 0;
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
            linux_pipe_t* p = &s_pipes[s->pipe_idx];
            if (p->count == 0) return (p->writers == 0) ? 0 : -L_EAGAIN;
            uint64_t n = count < p->count ? count : p->count;
            uint8_t* dst = (uint8_t*)buf;
            for (uint64_t i = 0; i < n; i++) {
                dst[i] = p->buf[p->rpos];
                p->rpos = (p->rpos + 1) % PIPE_BUF_SIZE;
            }
            p->count -= (uint32_t)n;
            return (int64_t)n;
        }
        if (s->kind == LFD_EVENTFD) {
            if (count < 8) return -L_EINVAL;
            if (s->ev_counter == 0) return -L_EAGAIN;
            *(uint64_t*)buf = s->ev_counter;
            s->ev_counter = 0;
            return 8;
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
            linux_pipe_t* p = &s_pipes[s->pipe_idx];
            uint32_t space = PIPE_BUF_SIZE - p->count;
            if (space == 0) return -L_EAGAIN;
            uint64_t n = count < space ? count : space;
            const uint8_t* src = (const uint8_t*)buf;
            for (uint64_t i = 0; i < n; i++) {
                p->buf[p->wpos] = src[i];
                p->wpos = (p->wpos + 1) % PIPE_BUF_SIZE;
            }
            p->count += (uint32_t)n;
            return (int64_t)n;
        }
        if (s->kind == LFD_EVENTFD) {
            if (count < 8) return -L_EINVAL;
            s->ev_counter += *(const uint64_t*)buf;
            return 8;
        }
        return -L_EINVAL;
    }
    int64_t r = vfs_sys_write(fd, buf, count);
    if ((fd == 1 || fd == 2) && r > 0) flush_dirty();
    return r < 0 ? -L_EBADF : r;
}

static int64_t lsys_open_path(const char* path, uint32_t flags) {
    // Преобразуем Linux-флаги в флаги VFS
    uint32_t vflags = flags & 3;
    if (flags & 0x40) vflags |= O_CREAT;
    int fd = vfs_sys_open(path, vflags);
    return fd < 0 ? -L_ENOENT : fd;
}

static int64_t lsys_brk(task_t* me, uint64_t new_brk) {
    if (!me) return -L_ENOMEM;
    if (new_brk == 0 || new_brk < me->heap_start) return (int64_t)me->heap_end;
    if (new_brk > 0x000043F000000000ULL) return (int64_t)me->heap_end;

    uint64_t old_end = (me->heap_end + 4095ULL) & ~4095ULL;
    uint64_t new_end = (new_brk + 4095ULL) & ~4095ULL;
    uint64_t* pml4 = (uint64_t*)me->cr3;

    if (new_end > old_end) {
        for (uint64_t va = old_end; va < new_end; va += 4096) {
            void* phys = pmm_alloc_page();
            if (!phys) return (int64_t)me->heap_end;
            bzero_local((void*)PHYS_TO_VIRT(phys), 4096);
            if (!vmm_map_page(pml4, va, (uint64_t)phys, VMM_FLAG_USER | VMM_FLAG_WRITABLE)) {
                pmm_free_page(phys);
                return (int64_t)me->heap_end;
            }
        }
    }
    me->heap_end = new_brk;
    return (int64_t)me->heap_end;
}

static int64_t lsys_mmap(task_t* me, uint64_t addr, uint64_t len, uint64_t prot,
                         uint64_t flags, int64_t fd, uint64_t off) {
    (void)prot;
    if (!me || len == 0) return -L_EINVAL;

    int is_fixed = (flags & 0x10) != 0; // MAP_FIXED
    int is_anon  = (flags & 0x20) != 0; // MAP_ANONYMOUS

    // 1. Отображение memfd -> shm_map()
    if (!is_anon && fd >= LINUX_FD_BASE) {
        linux_fd_t* s = lfd_find(task_tgid(me), (int)fd);
        if (!s || s->kind != LFD_MEMFD || s->shm_id < 0) return -L_EBADF;
        uint64_t va = shm_map(me, s->shm_id);
        if (!va) return -L_ENOMEM;
        return (int64_t)(va + off);
    }

    uint64_t pages = (len + 4095ULL) / 4096ULL;
    if (pages > 32768) return -L_ENOMEM; // потолок 128 МБ на один mmap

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
    for (uint64_t i = 0; i < pages; i++) {
        uint64_t va = base + i * 4096ULL;
        if (!is_fixed || !vmm_user_range_ok(va, 4096)) {
            void* phys = pmm_alloc_page();
            if (!phys) return -L_ENOMEM;
            bzero_local((void*)PHYS_TO_VIRT(phys), 4096);
            if (!vmm_map_page(pml4, va, (uint64_t)phys, VMM_FLAG_USER | VMM_FLAG_WRITABLE)) {
                pmm_free_page(phys);
                return -L_ENOMEM;
            }
        } else {
            bzero_local((void*)va, 4096);
        }
    }

    // 2. Файловый mmap (используется ld-linux-x86-64.so.2 для загрузки .so библиотек!)
    if (!is_anon && fd >= 0 && fd < MAX_FD) {
        file_descriptor_t* f = me->fd_table[fd];
        if (!f || !f->node || !f->node->ops || !f->node->ops->read) return -L_EBADF;
        uint64_t done = 0;
        while (done < len) {
            uint64_t chunk = len - done;
            if (chunk > 65536) chunk = 65536;
            int64_t rd = f->node->ops->read(f->node, off + done, chunk, (uint8_t*)base + done);
            if (rd <= 0) break;
            done += (uint64_t)rd;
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
    return 0;
}

static int64_t lsys_fstat(task_t* me, int fd, void* out) {
    if (!vmm_user_range_ok((uint64_t)out, 144)) return -L_EFAULT;
    if (fd >= 0 && fd <= 2) {
        fill_linux_stat(out, (uint64_t)(fd + 1), 0020666, 0);
        return 0;
    }
    if (fd >= 0 && fd < MAX_FD && me && me->fd_table[fd] && me->fd_table[fd]->node) {
        vfs_node_t* n = me->fd_table[fd]->node;
        uint32_t mode = (n->type == VFS_CHARDEVICE) ? 0020666 : 0100755;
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

int64_t linux_syscall_dispatch(linux_regs_t* r) {
    task_t* me = sched_get_current_task();
    uint64_t nr = r->rax;
    uint64_t a1 = r->rdi, a2 = r->rsi, a3 = r->rdx;
    uint64_t a4 = r->r10, a5 = r->r8,  a6 = r->r9;

    switch (nr) {
        case 0: // read
            return lsys_read(me, (int)a1, (void*)a2, a3);

        case 1: // write
            return lsys_write(me, (int)a1, (const void*)a2, a3);

        case 2: // open
            if (!vmm_user_str_ok(a1, 256)) return -L_EFAULT;
            return lsys_open_path((const char*)a1, (uint32_t)a2);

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
            fs_lock();
            int ex = fs_file_exists(path);
            uint32_t sz = ex ? fs_file_size(path) : 0;
            fs_unlock();
            if (!ex) return -L_ENOENT;
            fill_linux_stat((void*)a2, hash_path_ino(path), 0100755, sz);
            return 0;
        }

        case 5: // fstat(fd, statbuf)
            return lsys_fstat(me, (int)a1, (void*)a2);

        case 7: { // poll(fds, nfds, timeout_ms)
            uint64_t nfds = a2;
            int timeout_ms = (int)(int32_t)a3;
            if (nfds > 32) return -L_EINVAL;
            if (nfds && !vmm_user_range_ok(a1, nfds * sizeof(linux_pollfd_t))) return -L_EFAULT;
            linux_pollfd_t* fds = (linux_pollfd_t*)a1;
            int ready = 0;
            for (uint64_t i = 0; i < nfds; i++) {
                fds[i].revents = 0;
                linux_fd_t* s = lfd_find(task_tgid(me), fds[i].fd);
                if (s && lfd_is_readable(me, s, nfds == 1 ? timeout_ms : 0) > 0) {
                    fds[i].revents = 1; // POLLIN
                    ready++;
                }
            }
            if (ready == 0 && timeout_ms > 0 && nfds != 1) {
                sched_sleep_ms((uint32_t)timeout_ms);
            }
            return ready;
        }

        case 8: // lseek
            return vfs_sys_lseek((int)a1, (int64_t)a2, (int)a3);

        case 9: // mmap
            return lsys_mmap(me, a1, a2, a3, a4, (int64_t)a5, a6);

        case 10: // mprotect
        case 11: // munmap
            return 0;

        case 12: // brk
            return lsys_brk(me, a1);

        case 13: // rt_sigaction
        case 14: // rt_sigprocmask
            return 0;

        case 16: // ioctl
            return vfs_sys_ioctl((int)a1, a2, a3);

        case 17: { // pread64(fd, buf, count, offset) — используется ld.so для чтения заголовков .so
            int fd = (int)a1;
            if (a3 && !vmm_user_range_ok(a2, a3)) return -L_EFAULT;
            if (fd < 0 || fd >= MAX_FD || !me || !me->fd_table[fd]) return -L_EBADF;
            file_descriptor_t* f = me->fd_table[fd];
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

        case 21: { // access(pathname, mode)
            if (!vmm_user_str_ok(a1, 256)) return -L_EFAULT;
            fs_lock();
            int ex = fs_file_exists((const char*)a1);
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
            if (oldfd < 0 || oldfd >= MAX_FD || !me || !me->fd_table[oldfd]) return -L_EBADF;
            for (int i = 0; i < MAX_FD; i++) {
                if (!me->fd_table[i]) {
                    me->fd_table[i] = me->fd_table[oldfd];
                    me->fd_table[i]->ref_count++;
                    return i;
                }
            }
            return -L_EMFILE;
        }

        case 33:   // dup2(oldfd, newfd)
        case 292: { // dup3(oldfd, newfd, flags)
            int oldfd = (int)a1, newfd = (int)a2;
            if (oldfd < 0 || oldfd >= MAX_FD || newfd < 0 || newfd >= MAX_FD || !me || !me->fd_table[oldfd])
                return -L_EBADF;
            if (oldfd == newfd) return newfd;
            if (me->fd_table[newfd]) vfs_sys_close(newfd);
            me->fd_table[newfd] = me->fd_table[oldfd];
            me->fd_table[newfd]->ref_count++;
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
            return -L_ENOSYS;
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
                    if (nonblock) return -L_EAGAIN;
                    if ((int32_t)(timer_ticks - start) >= 5000) return -L_EAGAIN;
                    sched_sleep_ms(5);
                }
            }
            return -L_ENOTSOCK;
        }

        case 48: // shutdown
        case 49: // bind
        case 54: // setsockopt
        case 55: // getsockopt
            return 0;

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
            if (me) sched_kill_thread_group((uint64_t)task_tgid(me), me->pid);
            if (me && me->is_process) sched_exit_current((int)a1);
            return 0;
        }

        case 234: // tgkill(tgid, tid, sig)
            return 0;

        case 63: { // uname
            if (!vmm_user_range_ok(a1, sizeof(linux_utsname_t))) return -L_EFAULT;
            linux_utsname_t* u = (linux_utsname_t*)a1;
            bzero_local(u, sizeof(*u));
            copy_cstr(u->sysname,    "overOS",                    65);
            copy_cstr(u->nodename,   "overos",                    65);
            copy_cstr(u->release,    "6.12-overOS-posix",         65);
            copy_cstr(u->version,    "#1 overOS Linux-ABI x86_64",65);
            copy_cstr(u->machine,    "x86_64",                    65);
            copy_cstr(u->domainname, "(none)",                    65);
            return 0;
        }

        case 72: { // fcntl(fd, cmd, arg)
            int fd = (int)a1;
            int cmd = (int)a2;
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
            if (a2 == 0 || a2 > SHM_MAX_SIZE) return -L_EINVAL;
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
            if (str_eq((const char*)p_arg, "/proc/self/exe") && me && me->exe[0]) {
                uint64_t l = cstr_len(me->exe);
                if (l > s_arg) l = s_arg;
                for (uint64_t i = 0; i < l; i++) ((char*)b_arg)[i] = me->exe[i];
                return (int64_t)l;
            }
            return -L_ENOENT;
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
            if (op == 0 || op == 9) { // FUTEX_WAIT / FUTEX_WAIT_BITSET
                int tms = -1;
                if (a4 && vmm_user_range_ok(a4, sizeof(linux_timespec_t))) {
                    const linux_timespec_t* ts = (const linux_timespec_t*)a4;
                    tms = (int)(ts->tv_sec * 1000 + ts->tv_nsec / 1000000);
                    if (tms < 1) tms = 1;
                }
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
            if (op == 1) { // EPOLL_CTL_ADD
                if (!vmm_user_range_ok(a4, sizeof(linux_epoll_event_t))) return -L_EFAULT;
                if (ep->ep_count >= EPOLL_MAX_ITEMS) return -L_ENOMEM;
                const linux_epoll_event_t* ev = (const linux_epoll_event_t*)a4;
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
            int ready = 0;
            for (int i = 0; i < ep->ep_count && ready < maxev; i++) {
                linux_fd_t* s = lfd_find(task_tgid(me), ep->ep_items[i].fd);
                if (s && lfd_is_readable(me, s, ep->ep_count == 1 ? timeout_ms : 0) > 0) {
                    out[ready].events = 1; // EPOLLIN
                    out[ready].data   = ep->ep_items[i].data;
                    ready++;
                }
            }
            if (ready == 0 && timeout_ms > 0 && ep->ep_count != 1) {
                sched_sleep_ms((uint32_t)(timeout_ms > 50 ? 50 : timeout_ms));
            }
            return ready;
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
            uint32_t t = timer_ticks;
            if (a1 == 0 || a1 == 5) { // CLOCK_REALTIME / CLOCK_REALTIME_COARSE
                ts->tv_sec  = rtc_unix_time();
                ts->tv_nsec = (int64_t)((t % 1000U) * 1000000U);
            } else {                  // CLOCK_MONOTONIC / прочие
                ts->tv_sec  = (int64_t)(t / 1000U);
                ts->tv_nsec = (int64_t)((t % 1000U) * 1000000U);
            }
            return 0;
        }

        case 257: // openat(dirfd, path, flags, mode)
            if (!vmm_user_str_ok(a2, 256)) return -L_EFAULT;
            return lsys_open_path((const char*)a2, (uint32_t)a3);

        case 262: { // newfstatat(dirfd, path, statbuf, flags)
            if (!vmm_user_str_ok(a2, 256) || !vmm_user_range_ok(a3, 144)) return -L_EFAULT;
            const char* path = (const char*)a2;
            if ((a4 & 0x1000) && path[0] == '\0') { // AT_EMPTY_PATH -> fstat(dirfd)
                return lsys_fstat(me, (int)a1, (void*)a3);
            }
            fs_lock();
            int ex = fs_file_exists(path);
            uint32_t sz = ex ? fs_file_size(path) : 0;
            fs_unlock();
            if (!ex) return -L_ENOENT;
            fill_linux_stat((void*)a3, hash_path_ino(path), 0100755, sz);
            return 0;
        }

        case 269: { // faccessat(dirfd, path, mode)
            if (!vmm_user_str_ok(a2, 256)) return -L_EFAULT;
            fs_lock();
            int ex = fs_file_exists((const char*)a2);
            fs_unlock();
            return ex ? 0 : -L_ENOENT;
        }

        case 271: { // ppoll(fds, nfds, tmo_p, sigmask)
            uint64_t nfds = a2;
            int timeout_ms = 50;
            if (a3 && vmm_user_range_ok(a3, sizeof(linux_timespec_t))) {
                const linux_timespec_t* ts = (const linux_timespec_t*)a3;
                timeout_ms = (int)(ts->tv_sec * 1000 + ts->tv_nsec / 1000000);
            }
            if (nfds > 32) return -L_EINVAL;
            if (nfds && !vmm_user_range_ok(a1, nfds * sizeof(linux_pollfd_t))) return -L_EFAULT;
            linux_pollfd_t* fds = (linux_pollfd_t*)a1;
            int ready = 0;
            for (uint64_t i = 0; i < nfds; i++) {
                fds[i].revents = 0;
                linux_fd_t* s = lfd_find(task_tgid(me), fds[i].fd);
                if (s && lfd_is_readable(me, s, nfds == 1 ? timeout_ms : 0) > 0) {
                    fds[i].revents = 1;
                    ready++;
                }
            }
            if (ready == 0 && timeout_ms > 0 && nfds != 1) sched_sleep_ms((uint32_t)(timeout_ms > 50 ? 50 : timeout_ms));
            return ready;
        }

        case 273: // set_robust_list
            return 0;

        case 302: { // prlimit64(pid, resource, new_limit, old_limit)
            if (a4 && vmm_user_range_ok(a4, 16)) {
                uint64_t* ol = (uint64_t*)a4;
                if (a2 == 3) { ol[0] = 2ULL * 1024 * 1024; ol[1] = 8ULL * 1024 * 1024; } // RLIMIT_STACK = 2MB (экономит RAM на потоках)
                else if (a2 == 7) { ol[0] = 64; ol[1] = 64; }                            // RLIMIT_NOFILE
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

        default:
            return -L_ENOSYS;
    }
}
