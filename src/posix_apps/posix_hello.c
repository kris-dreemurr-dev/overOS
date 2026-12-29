// posix_hello.c — нативный Linux x86_64 ELF (PIE, POSIX syscall ABI).
// Один и тот же бинарник запускается и на CachyOS (Linux), и на overOS.

#include <stdint.h>
#include <stddef.h>

static inline int64_t sc1(uint64_t n, uint64_t a1) {
    int64_t r;
    __asm__ volatile("syscall" : "=a"(r) : "a"(n), "D"(a1) : "rcx", "r11", "memory");
    return r;
}
static inline int64_t sc2(uint64_t n, uint64_t a1, uint64_t a2) {
    int64_t r;
    __asm__ volatile("syscall" : "=a"(r) : "a"(n), "D"(a1), "S"(a2) : "rcx", "r11", "memory");
    return r;
}
static inline int64_t sc3(uint64_t n, uint64_t a1, uint64_t a2, uint64_t a3) {
    int64_t r;
    __asm__ volatile("syscall" : "=a"(r) : "a"(n), "D"(a1), "S"(a2), "d"(a3) : "rcx", "r11", "memory");
    return r;
}
static inline int64_t sc0(uint64_t n) {
    int64_t r;
    __asm__ volatile("syscall" : "=a"(r) : "a"(n) : "rcx", "r11", "memory");
    return r;
}

#define SYS_WRITE         1
#define SYS_GETPID        39
#define SYS_UNAME         63
#define SYS_GETCWD        79
#define SYS_GETUID        102
#define SYS_CLOCK_GETTIME 228
#define SYS_EXIT_GROUP    231

struct utsname {
    char sysname[65];
    char nodename[65];
    char release[65];
    char version[65];
    char machine[65];
    char domainname[65];
};

struct timespec {
    int64_t tv_sec;
    int64_t tv_nsec;
};

static size_t slen(const char* s) {
    size_t n = 0;
    while (s[n]) n++;
    return n;
}

static void puts_fd(int fd, const char* s) {
    sc3(SYS_WRITE, (uint64_t)fd, (uint64_t)s, slen(s));
}

static void put_u64(int fd, uint64_t v) {
    char buf[24];
    int i = 0;
    if (v == 0) { buf[i++] = '0'; }
    else {
        char tmp[24];
        int j = 0;
        while (v) { tmp[j++] = (char)('0' + (v % 10)); v /= 10; }
        while (j > 0) buf[i++] = tmp[--j];
    }
    buf[i] = '\0';
    puts_fd(fd, buf);
}

static const char* find_env(char** envp, const char* key) {
    size_t klen = slen(key);
    for (int i = 0; envp[i]; i++) {
        size_t j = 0;
        while (j < klen && envp[i][j] == key[j]) j++;
        if (j == klen && envp[i][j] == '=') return envp[i] + j + 1;
    }
    return "(not set)";
}

void c_main(uint64_t* sp) {
    uint64_t argc = sp[0];
    char** argv = (char**)&sp[1];
    char** envp = (char**)&sp[1 + argc + 1];

    struct utsname u;
    for (size_t i = 0; i < sizeof(u); i++) ((uint8_t*)&u)[i] = 0;
    sc1(SYS_UNAME, (uint64_t)&u);

    int64_t pid = sc0(SYS_GETPID);
    int64_t uid = sc0(SYS_GETUID);

    struct timespec ts = {0, 0};
    sc2(SYS_CLOCK_GETTIME, 1 /* CLOCK_MONOTONIC */, (uint64_t)&ts);

    char cwd[128];
    cwd[0] = '\0';
    sc2(SYS_GETCWD, (uint64_t)cwd, sizeof(cwd));

    puts_fd(1, "================================================\n");
    puts_fd(1, "  Native x86_64 POSIX ELF (CachyOS <-> overOS)\n");
    puts_fd(1, "================================================\n");
    puts_fd(1, "  OS      : "); puts_fd(1, u.sysname); puts_fd(1, " "); puts_fd(1, u.release);
    puts_fd(1, " ("); puts_fd(1, u.machine); puts_fd(1, ")\n");
    puts_fd(1, "  PID/UID : "); put_u64(1, (uint64_t)pid); puts_fd(1, " / "); put_u64(1, (uint64_t)uid); puts_fd(1, "\n");
    puts_fd(1, "  CWD     : "); puts_fd(1, cwd); puts_fd(1, "\n");
    puts_fd(1, "  Argv[0] : "); puts_fd(1, argc > 0 && argv[0] ? argv[0] : "(none)"); puts_fd(1, "\n");
    puts_fd(1, "  Wayland : "); puts_fd(1, find_env(envp, "WAYLAND_DISPLAY")); puts_fd(1, "\n");
    puts_fd(1, "  Clock   : "); put_u64(1, (uint64_t)ts.tv_sec); puts_fd(1, " s\n");
    puts_fd(1, "================================================\n");

    sc1(SYS_EXIT_GROUP, 0);
}

__attribute__((naked)) void _start(void) {
    __asm__ volatile(
        "mov %rsp, %rdi\n\t"
        "and $-16, %rsp\n\t"
        "call c_main\n\t"
    );
}
