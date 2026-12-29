// avxtest.prg — проверка того, что ядро сохраняет регистры AVX (ymm, 256 бит).
//
// До XSAVE в switch_to ядро сохраняло только FXSAVE — младшие 128 бит xmm.
// Старшие половины ymm были общими на всю систему: две программы на AVX
// (FFmpeg, движок overCraft) тихо портили бы их друг другу. Да и сам AVX был
// выключен (CR4.OSXSAVE = 0), так что программы его не видели.
//
// Режимы (как у fputest):
//   avxtest          — два процесса держат свои узоры в ymm0..ymm7 через сон
//   avxtest irq      — то же без сисколлов: переключает таймер, 3 секунды
//   avxtest sys      — узор держится через сисколлы (вход в ядро и обратно)
//   avxtest fork     — ребёнок получает ymm родителя таким, как до fork
//   avxtest worker   — AVX на рабочем ядре (там свой XCR0)

#include "ovos.h"

#define ROUNDS 300

static void print_num(const char* label, int v) {
    char b[24], out[160];
    int i = 0, n = v < 0 ? -v : v, p = 0;
    if (n == 0) b[i++] = '0';
    while (n > 0) { b[i++] = (char)('0' + (n % 10)); n /= 10; }
    while (label[p]) { out[p] = label[p]; p++; }
    if (v < 0) out[p++] = '-';
    while (i > 0) out[p++] = b[--i];
    out[p++] = '\n';
    out[p] = '\0';
    ov_print(out);
}

static void cpuid(uint32_t leaf, uint32_t* a, uint32_t* b, uint32_t* c, uint32_t* d) {
    __asm__ volatile("cpuid" : "=a"(*a), "=b"(*b), "=c"(*c), "=d"(*d) : "a"(leaf), "c"(0));
}

// AVX есть, только если его включила ОС: OSXSAVE и биты SSE|AVX в XCR0
static int avx_ok(int* avx2) {
    uint32_t a, b, c, d;
    cpuid(1, &a, &b, &c, &d);
    if (!((c >> 27) & 1) || !((c >> 28) & 1)) return 0;
    uint32_t lo, hi;
    __asm__ volatile("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
    if ((lo & 6) != 6) return 0;
    cpuid(7, &a, &b, &c, &d);
    *avx2 = (b >> 5) & 1;
    return 1;
}

// Узор на все 256 бит: в старших половинах — не то же, что в младших
static uint64_t s_pat[4] __attribute__((aligned(32)));
static void make_pat(uint64_t v) {
    s_pat[0] = v;
    s_pat[1] = ~v;
    s_pat[2] = v * 0x9E3779B97F4A7C15ULL;
    s_pat[3] = v ^ 0x5555AAAA5555AAAAULL;
}

static void ymm_set(const uint64_t* p) {
    __asm__ volatile(
        "vmovdqu (%0), %%ymm0\n\t vmovdqu (%0), %%ymm1\n\t vmovdqu (%0), %%ymm2\n\t vmovdqu (%0), %%ymm3\n\t"
        "vmovdqu (%0), %%ymm4\n\t vmovdqu (%0), %%ymm5\n\t vmovdqu (%0), %%ymm6\n\t vmovdqu (%0), %%ymm7"
        :: "r"(p)
        : "xmm0","xmm1","xmm2","xmm3","xmm4","xmm5","xmm6","xmm7", "memory");
}

// Номер первого испорченного регистра (1..8) или 0
static int ymm_check(const uint64_t* p) {
    uint64_t got[8][4] __attribute__((aligned(32)));
    __asm__ volatile(
        "vmovdqu %%ymm0, 0(%0)\n\t vmovdqu %%ymm1, 32(%0)\n\t vmovdqu %%ymm2, 64(%0)\n\t vmovdqu %%ymm3, 96(%0)\n\t"
        "vmovdqu %%ymm4, 128(%0)\n\t vmovdqu %%ymm5, 160(%0)\n\t vmovdqu %%ymm6, 192(%0)\n\t vmovdqu %%ymm7, 224(%0)"
        :: "r"(got) : "memory");
    for (int r = 0; r < 8; r++)
        for (int k = 0; k < 4; k++)
            if (got[r][k] != p[k]) return r + 1;
    return 0;
}

static int run_sleep(uint64_t v) {
    make_pat(v);
    int bad = 0;
    for (int r = 0; r < ROUNDS; r++) {
        ymm_set(s_pat);
        ov_sleep(2);
        if (ymm_check(s_pat)) bad++;
    }
    return bad;
}

// Без сисколлов: переключение делает только таймер. ov_ms между проверками —
// не чаще раза в 2^20 итераций, чтобы почти всё время узор жил в регистрах
static int run_spin(uint64_t v, int ms) {
    make_pat(v);
    ymm_set(s_pat);
    uint64_t end = ov_ms() + (uint64_t)ms;
    int bad = 0;
    for (;;) {
        for (int i = 0; i < (1 << 20); i++)
            if (ymm_check(s_pat)) { bad++; ymm_set(s_pat); }
        if (ov_ms() >= end) break;
        ymm_set(s_pat);
    }
    return bad;
}

static int run_sys(uint64_t v) {
    make_pat(v);
    int bad = 0;
    for (int r = 0; r < 2000; r++) {
        ymm_set(s_pat);
        (void)ov_getpid();
        if (ymm_check(s_pat)) bad++;
    }
    return bad;
}

static int two_procs(int mode) {
    int pid = ov_fork();
    if (pid < 0) { ov_print("fork не удался\n"); return 1; }
    uint64_t v = pid == 0 ? 0x1111222233334444ULL : 0xAAAABBBBCCCCDDDDULL;
    int bad = mode == 1 ? run_spin(v, 3000) : run_sleep(v);
    if (pid == 0) ov_exit(bad ? 1 : 0);
    int st = 0;
    ov_waitpid(pid, &st, 0);
    print_num(mode == 1 ? "родитель, испорчено проверок: " : "родитель, испорчено раундов: ", bad);
    print_num("ребёнок вышел с кодом (0 — чисто): ", st);
    return bad || st;
}

static volatile uint32_t s_wdone;
static volatile int32_t s_wres;
static uint8_t s_wstack[16384] __attribute__((aligned(16)));

// На рабочем ядре: если XCR0 там не включили, первая же команда VEX — #UD
static void worker_fn(void* arg) {
    (void)arg;
    static uint64_t w[4] __attribute__((aligned(32))) = { 1, 2, 3, 4 };
    uint64_t out[4] __attribute__((aligned(32)));
    __asm__ volatile("vmovdqu (%1), %%ymm9\n\t vpaddq %%ymm9, %%ymm9, %%ymm9\n\t vmovdqu %%ymm9, (%0)"
                     :: "r"(out), "r"(w) : "xmm9", "memory");
    s_wres = (out[0] == 2 && out[3] == 8) ? 1 : -1;
    s_wdone = 1;
    ov_wake(&s_wdone);
}

int main(void) {
    char arg[64];
    ov_get_arg(arg, sizeof arg);
    int avx2 = 0;
    if (!avx_ok(&avx2)) {
        ov_print("AVX выключен: ОС не включила OSXSAVE/XCR0 (или процессор без AVX)\n");
        return 2;
    }
    ov_print(avx2 ? "AVX и AVX2 включены ОС\n" : "AVX включён ОС (AVX2 у процессора нет)\n");
    if (arg[0] == 'x') {
        // XINUSE (XGETBV с ECX=1): бит 2 — процессор считает старшие половины
        // ymm занятыми. Тогда каждая обычная SSE-команда платит лишнюю
        // зависимость, и весь SSE-код программы идёт в разы медленнее
        uint32_t a, b, c, d, lo, hi;
        __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(0xD), "c"(1));
        if (!((a >> 2) & 1)) { ov_print("XGETBV(1) не поддерживается\n"); return 0; }
        __asm__ volatile("xgetbv" : "=a"(lo), "=d"(hi) : "c"(1));
        print_num("XINUSE при старте программы: ", (int)lo);
        ov_sleep(50);
        __asm__ volatile("xgetbv" : "=a"(lo), "=d"(hi) : "c"(1));
        print_num("XINUSE после сна (переключения задач): ", (int)lo);
        __asm__ volatile("vzeroupper");
        __asm__ volatile("xgetbv" : "=a"(lo), "=d"(hi) : "c"(1));
        print_num("XINUSE после vzeroupper: ", (int)lo);
        ov_sleep(50);
        __asm__ volatile("xgetbv" : "=a"(lo), "=d"(hi) : "c"(1));
        print_num("XINUSE после ещё одного сна: ", (int)lo);
        return 0;
    }
    if (arg[0] == 'i') return two_procs(1);
    if (arg[0] == 's') {
        int bad = run_sys(0x0123456789ABCDEFULL);
        print_num("испорчено после сисколла (из 2000): ", bad);
        return bad != 0;
    }
    if (arg[0] == 'f') {
        make_pat(0x7777666655554444ULL);
        ymm_set(s_pat);
        int pid = ov_fork();
        int bad = ymm_check(s_pat);
        if (pid == 0) ov_exit(bad);
        int st = 0;
        ov_waitpid(pid, &st, 0);
        print_num("у ребёнка после fork испорчен ymm (0 — нет): ", st);
        print_num("у родителя после fork испорчен ymm (0 — нет): ", bad);
        return st || bad;
    }
    if (arg[0] == 'w') {
        if (ov_smp_workers() <= 0) { ov_print("рабочих ядер нет\n"); return 0; }
        s_wdone = 0;
        if (ov_worker_start(worker_fn, 0, s_wstack + sizeof s_wstack) < 0) { ov_print("рабочее ядро не запустилось\n"); return 1; }
        while (s_wdone == 0) ov_wait_u32(&s_wdone, 0, 2000);
        ov_print(s_wres == 1 ? "AVX на рабочем ядре работает\n" : "AVX на рабочем ядре дал неверный ответ\n");
        return s_wres != 1;
    }
    return two_procs(0);
}
