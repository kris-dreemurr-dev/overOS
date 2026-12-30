// igpu.c — движок копирования (BCS, «blitter») встроенной графики Intel Haswell.
//
// У GPU несколько движков, у каждого своё кольцо команд. Самый простой —
// BLT: XY_COLOR_BLT заливает прямоугольник, XY_SRC_COPY_BLT копирует. Ни
// шейдеров, ни состояния 3D-конвейера, поэтому с него и начинаем: это проверка
// всего пути «команда → GPU → память» на настоящем железе, дальше на нём же
// стоят рендер и вычисления.
//
// Как устроено (так же делает i915 для gen7):
//   * forcewake — GT держится проснувшимся, иначе в RC6 его регистры читаются
//     нулями, а записи теряются;
//   * кольцо 16 КБ и страница статуса 4 КБ — наши страницы PMM, отображённые
//     в GGTT ниже картинки курсора (конец окна GTT; прошивка свои кадры кладёт
//     в начало). Записи GTT с кешированием LLC: на Haswell процессор и GPU
//     делят последний уровень кеша, так что clflush не нужен;
//   * после каждой пачки команд — MI_FLUSH_DW и MI_STORE_DWORD_INDEX со
//     своим номером в страницу статуса: процессор ждёт, пока номер дойдёт;
//   * зависание — по таймауту: печатаем регистры движка, движок выключаем.
//
// Экран — тоже просто адрес в GGTT (кадр VBE лежит с 0, запись GTT
// без кеша, дисплей кеш не читает), так что BLT рисует на него напрямую.
#include <stdint.h>
#include "igpu.h"
#include "igpu_cmd.h"
#include "igpu_3d.h"
#include "igpu_vs.h"
#include "display.h"
#include "../memory/vmm.h"
#include "../memory/pmm.h"

extern uint32_t pci_config_read(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset);
extern void pci_config_write(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset, uint32_t val);
extern uint64_t g_tsc_per_ms;
extern void sched_sleep_ms(uint32_t ms);
extern void kputs(const char* str, uint32_t color);
extern uint16_t screen_width, screen_height, screen_pitch;
extern int display_intel_surf(uint32_t* gtt);
extern void smp_stop_space(uint64_t cr3);

// ---- регистры ----
#define FORCEWAKE_MT        0xA188
#define FORCEWAKE_ACK_HSW   0x130044
#define GT_THREAD_STATUS    0x13805C
#define GT_THREAD_MASK_HSW  0x00070007u
#define RPNSWREQ            0xA008
#define RPSTAT1             0xA01C
#define RP_CONTROL          0xA024
#define RP_STATE_CAP        0x145998     // зеркало MCHBAR
#define GFX_FLSH_CNTL       0x101008
#define GDRST               0x941C
#define GRDOM_BLT           (1u << 3)
#define EIR                 0x20B0
#define ERROR_GEN6          0x40A0

#define MI_STOP_RING        (1u << 8)
#define MI_MODE_IDLE        (1u << 9)
#define ASYNC_FLIP_PERF_DIS (1u << 14)
#define INSTPM_TLB_INV      (1u << 9)
#define INSTPM_FORCE_ORDER  (1u << 7)
#define INSTPM_SYNC_FLUSH   (1u << 5)
#define GFX_MODE_GEN7       0x229C
#define GFX_TLB_INV_EXPL    (1u << 13)
#define GFX_REPLAY_MODE     (1u << 11)
#define INSTDONE            0x206C
#define MASKED_ON(b)        (((b) << 16) | (b))
#define MASKED_OFF(b)       ((b) << 16)

#define RING_SIZE           16384
#define GTT_OURS            8192         // записей GGTT под нас (32 МБ: кольца, z-буфер, пачки, буферы gpu test)
#define GTT_USER            32768        // окно под буферы программ (128 МБ), ниже нашего
#define GTT_BO              65536        // пул буферов GPU (256 МБ), ниже окна программ

// Регистры кольца — по смещению от базы движка (RCS 0x2000, BCS 0x22000)
#define R_TAIL    0x30
#define R_HEAD    0x34
#define R_START   0x38
#define R_CTL     0x3C
#define R_IPEIR   0x64
#define R_IPEHR   0x68
#define R_ACTHD   0x74
#define R_MI_MODE 0x9C
#define R_IMR     0xA8
#define R_INSTPM  0xC0

typedef struct {
    const char* name;
    uint32_t base, hws_pga;
    int      ok, dead;
    uint32_t* ring;
    uint32_t ring_gtt, tail;
    volatile uint32_t* hws;
    uint32_t hws_gtt, seqno;
} engine_t;

static void wbb_forget(void);                             // пачки мира: забыть метки (ниже)

static engine_t s_bcs = { .name = "BLT", .base = 0x22000, .hws_pga = 0x4280 };
static engine_t s_rcs = { .name = "3D", .base = 0x02000, .hws_pga = 0x4080 };

static volatile uint32_t* s_mm;
static volatile uint32_t* s_gtt;
static uint32_t s_gtt_entries, s_gtt_next, s_gtt_end, s_user_base, s_bo_base;
static int      s_fw;

static inline uint32_t rd(uint32_t o) { return s_mm[o / 4]; }
static inline void wr(uint32_t o, uint32_t v) { s_mm[o / 4] = v; }
static inline uint32_t erd(const engine_t* e, uint32_t o) { return rd(e->base + o); }
static inline void ewr(const engine_t* e, uint32_t o, uint32_t v) { wr(e->base + o, v); }

static inline uint64_t tsc(void) {
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}
static uint64_t tpm(void) { return g_tsc_per_ms ? g_tsc_per_ms : 2000000ULL; }

// Ждать (rd(o) & m) == v, не дольше ms; 1 — дождались
static int wait_reg(uint32_t o, uint32_t m, uint32_t v, int ms) {
    uint64_t end = tsc() + tpm() * (uint64_t)ms;
    while ((rd(o) & m) != v) if (tsc() > end) return 0;
    return 1;
}

// ---------------------------------------------------------------- печать
static void put_hex(uint32_t v) {
    char b[11] = "0x";
    for (int i = 0; i < 8; i++) b[2 + i] = "0123456789abcdef"[(v >> (28 - i * 4)) & 0xF];
    b[10] = 0;
    kputs(b, 0xFFFFFF);
}
static void put_dec(uint64_t v) {
    char b[24];
    int i = 23;
    b[i] = 0;
    if (!v) b[--i] = '0';
    while (v) { b[--i] = (char)('0' + v % 10); v /= 10; }
    kputs(b + i, 0xFFFFFF);
}
static void say(const char* s) { kputs(s, 0xAAAAAA); }
static void fail(const char* s) { kputs(s, 0xFF5555); }

// ---------------------------------------------------------------- устройство
static int find_device(void) {
    if (s_mm) return 1;
    uint32_t id = pci_config_read(0, 2, 0, 0);
    if ((id & 0xFFFF) != 0x8086 || (pci_config_read(0, 2, 0, 0x08) >> 24) != 0x03) { fail("Встроенной графики Intel нет\n"); return 0; }
    uint8_t gen = (uint8_t)(id >> 24);
    // Только Haswell: у Broadwell записи GTT 8-байтные и другие регистры движков
    if (gen != 0x04 && gen != 0x0A && gen != 0x0D) { fail("Это не Haswell: драйвер написан под gen7.5\n"); return 0; }
    uint32_t b0 = pci_config_read(0, 2, 0, 0x10);
    if ((b0 & 6) == 4 && pci_config_read(0, 2, 0, 0x14)) { fail("Регистры выше 4 ГБ\n"); return 0; }
    uint16_t gmch = (uint16_t)pci_config_read(0, 2, 0, 0x50);
    uint32_t ggms = (gmch >> 8) & 3;
    if (!ggms) { fail("GTT не выделена прошивкой\n"); return 0; }
    // Без Bus Master движок не достанет до памяти
    uint32_t cmd = pci_config_read(0, 2, 0, 0x04);
    if ((cmd & 6) != 6) pci_config_write(0, 2, 0, 0x04, cmd | 6);
    s_mm = (volatile uint32_t*)(uintptr_t)(b0 & ~0xFu);
    s_gtt = s_mm + 0x200000 / 4;
    s_gtt_entries = (ggms << 20) / 4;
    s_gtt_end = s_gtt_entries - 16;                       // последние 16 — курсор
    s_gtt_next = s_gtt_end - GTT_OURS;
    s_user_base = s_gtt_next - GTT_USER;
    s_bo_base = s_user_base - GTT_BO;                     // при GTT в 1 ГБ — с 624 МБ, прошивке хватает
    return 1;
}

uint32_t igpu_gtt_map(uint64_t phys, uint32_t pages) {
    if (!s_gtt || s_gtt_next + pages > s_gtt_end) return 0;
    uint32_t idx = s_gtt_next;
    for (uint32_t i = 0; i < pages; i++) {
        uint64_t a = phys + (uint64_t)i * 4096;
        // адрес[31:12], адрес[38:32] в битах 10:4, бит 2 — LLC (WB, age 3), бит 0 — есть
        s_gtt[idx + i] = (uint32_t)(a & 0xFFFFF000u) | (uint32_t)((a >> 28) & 0x7F0) | 0x4u | 1u;
    }
    (void)s_gtt[idx + pages - 1];
    wr(GFX_FLSH_CNTL, 1);
    (void)rd(GFX_FLSH_CNTL);
    s_gtt_next += pages;
    return idx << 12;
}

static int forcewake(void) {
    if (s_fw) return 1;
    wr(FORCEWAKE_MT, MASKED_ON(1u));                      // если GT уже держат проснувшимся — ack и так 1
    if (!wait_reg(FORCEWAKE_ACK_HSW, 1, 1, 50)) { fail("forcewake: GT не проснулся\n"); return 0; }
    wait_reg(GT_THREAD_STATUS, GT_THREAD_MASK_HSW, 0, 1);  // потоки GT в C0
    s_fw = 1;
    return 1;
}

static void eng_dump(const engine_t* e) {
    say("  "); say(e->name); say(": HEAD "); put_hex(erd(e, R_HEAD)); say("  TAIL "); put_hex(erd(e, R_TAIL));
    say("  CTL "); put_hex(erd(e, R_CTL)); say("  START "); put_hex(erd(e, R_START)); say("\n");
    say("  ACTHD "); put_hex(erd(e, R_ACTHD)); say("  IPEHR "); put_hex(erd(e, R_IPEHR));
    say("  IPEIR "); put_hex(erd(e, R_IPEIR)); say("  MI_MODE "); put_hex(erd(e, R_MI_MODE)); say("\n");
    say("  EIR "); put_hex(rd(EIR)); say("  ERROR "); put_hex(rd(ERROR_GEN6));
    if (e == &s_rcs) {
        say("  INSTDONE "); put_hex(rd(INSTDONE));
        // Блоки 3D-конвейера (как в отчёте об ошибке i915 для gen7): какой не закончил
        say("\n  SC "); put_hex(rd(0x7100)); say("  SAMPLER "); put_hex(rd(0xE160));
        say("  ROW "); put_hex(rd(0xE164));
    }
    say("  FW ack "); put_hex(rd(FORCEWAKE_ACK_HSW));
    say("  seqno "); put_hex(e->hws ? e->hws[HWS_SEQNO] : 0); say(" / "); put_hex(e->seqno); say("\n");
}

static int eng_stop(engine_t* e) {
    ewr(e, R_MI_MODE, MASKED_ON(MI_STOP_RING));
    int idle = wait_reg(e->base + R_MI_MODE, MI_MODE_IDLE, MI_MODE_IDLE, 200);
    ewr(e, R_CTL, 0);
    ewr(e, R_HEAD, 0);
    ewr(e, R_TAIL, 0);
    return idle && (erd(e, R_HEAD) & 0x1FFFFC) == 0;
}

// Поднять кольцо движка: страницы, страница статуса, запуск (как i915 gen7)
static int eng_init(engine_t* e) {
    if (e->ok && !e->dead) return 1;
    if (!find_device()) return 0;
    if (!forcewake()) return 0;
    if (!e->ring) {
        void* rp = pmm_alloc_pages(RING_SIZE / 4096);
        void* hp = pmm_alloc_pages(1);
        if (!rp || !hp) { fail("Нет памяти под кольцо\n"); return 0; }
        e->ring = (uint32_t*)PHYS_TO_VIRT((uint64_t)(uintptr_t)rp);
        e->hws = (volatile uint32_t*)PHYS_TO_VIRT((uint64_t)(uintptr_t)hp);
        e->ring_gtt = igpu_gtt_map((uint64_t)(uintptr_t)rp, RING_SIZE / 4096);
        e->hws_gtt = igpu_gtt_map((uint64_t)(uintptr_t)hp, 1);
        if (!e->ring_gtt || !e->hws_gtt) { fail("Нет места в GTT\n"); return 0; }
    }
    for (int i = 0; i < RING_SIZE / 4; i++) e->ring[i] = MI_NOOP;
    for (int i = 0; i < 1024; i++) e->hws[i] = 0;
    e->seqno = 0;
    e->tail = 0;

    if (!eng_stop(e)) { fail("Движок "); fail(e->name); fail(" не остановился:\n"); eng_dump(e); return 0; }
    ewr(e, R_IMR, 0xFFFFFFFFu);                           // прерываний не ждём — опрос
    wr(e->hws_pga, e->hws_gtt);
    (void)rd(e->hws_pga);
    ewr(e, R_INSTPM, MASKED_ON(INSTPM_TLB_INV | INSTPM_SYNC_FLUSH));
    wait_reg(e->base + R_INSTPM, INSTPM_SYNC_FLUSH, 0, 100);
    if (e == &s_rcs) {
        // Как init_render_ring у i915 для gen7: выключить оптимизацию async flip,
        // явная инвалидация TLB (WaBCSVCSTlbInvalidationMode) и порядок команд
        ewr(e, R_MI_MODE, MASKED_ON(ASYNC_FLIP_PERF_DIS));
        wr(GFX_MODE_GEN7, MASKED_ON(GFX_TLB_INV_EXPL | GFX_REPLAY_MODE));
        ewr(e, R_INSTPM, MASKED_ON(INSTPM_FORCE_ORDER));
    }
    ewr(e, R_START, e->ring_gtt);
    ewr(e, R_HEAD, 0);
    ewr(e, R_TAIL, 0);
    ewr(e, R_CTL, ((RING_SIZE - 4096) & 0x1FF000) | 1);
    if (!wait_reg(e->base + R_CTL, 1, 1, 50) || erd(e, R_START) != e->ring_gtt || (erd(e, R_HEAD) & 0x1FFFFC)) {
        fail("Кольцо "); fail(e->name); fail(" не запустилось:\n"); eng_dump(e); return 0;
    }
    ewr(e, R_MI_MODE, MASKED_OFF(MI_STOP_RING));
    e->ok = 1;
    e->dead = 0;
    if (e == &s_rcs) wbb_forget();                        // номера пачек начались заново
    return 1;
}

int igpu_ready(void) { return s_bcs.ok && !s_bcs.dead; }
int igpu_init(void) { return eng_init(&s_bcs); }

// ---------------------------------------------------------------- кольцо
// Место под n слов; у конца кольца — добить NOOP и начать с нуля
static int eng_begin(engine_t* e, int n) {
    uint32_t need = (uint32_t)n * 4;
    if (e->tail + need > RING_SIZE) {
        // Не влезает до конца: дождаться, пока GPU доберёт всё, что есть,
        // добить хвост NOOP (их он пройдёт перед переходом на начало)
        if (!wait_reg(e->base + R_HEAD, 0x1FFFFC, e->tail, 200)) return 0;
        while (e->tail < RING_SIZE) { e->ring[e->tail / 4] = MI_NOOP; e->tail += 4; }
        e->tail = 0;
    }
    uint64_t end = tsc() + tpm() * 200;
    for (;;) {
        uint32_t h = erd(e, R_HEAD) & 0x1FFFFC;
        uint32_t space = h > e->tail ? h - e->tail : RING_SIZE - e->tail + h;
        if (h == e->tail || space > need + 8) return 1;
        if (tsc() > end) return 0;
    }
}

// Метки времени пачек 3D: в странице статуса по 16 байт на пачку (начало и
// конец, счётчик TIMESTAMP GPU), 64 последние по кругу
#define TS_SLOTS    64
#define TS_BASE     0x400
static uint32_t ts_slot(const engine_t* e, uint32_t seq) { return e->hws_gtt + TS_BASE + (seq & (TS_SLOTS - 1)) * 16; }

// Сколько GPU выполнял пачку seq, мкс (TIMESTAMP тикает раз в 80 нс)
static uint32_t ts_us(const engine_t* e, uint32_t seq) {
    const volatile uint32_t* t = e->hws + (TS_BASE + (seq & (TS_SLOTS - 1)) * 16) / 4;
    uint64_t a = ((uint64_t)t[1] << 32) | t[0], b = ((uint64_t)t[3] << 32) | t[2];
    return b > a ? (uint32_t)((b - a) * 80 / 1000) : 0;
}

// Закрыть пачку: сбросить кеши движка, записать номер, отдать хвост
static uint32_t eng_submit(engine_t* e) {
    uint32_t seq = ++e->seqno;
    uint32_t* p = e->ring + e->tail / 4;
    e->tail += (uint32_t)(e == &s_rcs ? cmd_rcs_seqno(p, seq, ts_slot(e, seq) + 8) : cmd_bcs_seqno(p, seq)) * 4;
    if (e->tail >= RING_SIZE) e->tail = 0;
    __asm__ volatile("sfence" ::: "memory");
    ewr(e, R_TAIL, e->tail);
    return seq;
}

static int eng_wait(engine_t* e, uint32_t seq, int ms) {
    if (!e->ok || e->dead) return 0;
    uint64_t end = tsc() + tpm() * (uint64_t)ms;
    while ((int32_t)(e->hws[HWS_SEQNO] - seq) < 0) {
        if (tsc() > end) {
            fail("GPU не выполнил команду — движок "); fail(e->name); fail(" выключен:\n");
            eng_dump(e);
            e->dead = 1;
            return 0;
        }
        __asm__ volatile("pause");
    }
    return 1;
}

int igpu_wait(uint32_t seq, int ms) { return eng_wait(&s_bcs, seq, ms); }

// Пачка 3D: сбросить кеши чтения, запустить пачку, номер. 0 — кольцо стоит
static uint32_t rcs_run_batch(uint32_t gtt) {
    engine_t* e = &s_rcs;
    if (!e->ok || e->dead) return 0;
    if (!eng_begin(e, 10 + 6 + 2 + 14)) return 0;
    e->tail += (uint32_t)cmd_rcs_invalidate(e->ring + e->tail / 4, e->hws_gtt + 0x300) * 4;   // служебное слово — в странице статуса
    e->tail += (uint32_t)cmd_rcs_timestamp(e->ring + e->tail / 4, ts_slot(e, e->seqno + 1)) * 4;   // время начала
    e->tail += (uint32_t)cmd_batch_start(e->ring + e->tail / 4, gtt) * 4;
    return eng_submit(e);
}

// Сброс одного движка (GDRST) и новый запуск его кольца. 1 — снова работает
#define GRDOM_RENDER (1u << 1)
static int eng_reset(engine_t* e, uint32_t dom) {
    wr(GDRST, dom);
    if (!wait_reg(GDRST, dom, 0, 500)) return 0;
    e->ok = 0;
    e->dead = 0;
    return eng_init(e);
}

uint32_t igpu_fill(uint32_t dst, uint32_t pitch, int x, int y, int w, int h, uint32_t argb) {
    engine_t* e = &s_bcs;
    if (!e->ok || e->dead || w <= 0 || h <= 0) return 0;
    if (!eng_begin(e, 6 + 8)) { e->dead = 1; fail("Кольцо BLT не двигается\n"); return 0; }
    e->tail += (uint32_t)cmd_color_blt(e->ring + e->tail / 4, dst, pitch, x, y, w, h, argb) * 4;
    return eng_submit(e);
}

uint32_t igpu_copy(uint32_t dst, uint32_t dpitch, int dx, int dy,
                   uint32_t src, uint32_t spitch, int sx, int sy, int w, int h) {
    engine_t* e = &s_bcs;
    if (!e->ok || e->dead || w <= 0 || h <= 0) return 0;
    if (!eng_begin(e, 8 + 8)) { e->dead = 1; fail("Кольцо BLT не двигается\n"); return 0; }
    e->tail += (uint32_t)cmd_src_copy(e->ring + e->tail / 4, dst, dpitch, dx, dy, src, spitch, sx, sy, w, h) * 4;
    return eng_submit(e);
}

// ---------------------------------------------------------------- частота GT
static void print_freq(void) {
    uint32_t cap = rd(RP_STATE_CAP);
    uint32_t cagf = (rd(RPSTAT1) >> 7) & 0x7F;
    say("Частота GT: сейчас "); put_dec(cagf * 50);
    say(" МГц, минимум "); put_dec(((cap >> 16) & 0xFF) * 50);
    say(", номинал "); put_dec(((cap >> 8) & 0xFF) * 50);
    say(", максимум "); put_dec((cap & 0xFF) * 50);
    say(" МГц (запрос "); put_dec(((rd(RPNSWREQ) >> 24) & 0x7F) * 50);
    say(", RP_CONTROL "); put_hex(rd(RP_CONTROL)); say(")\n");
}

// ---------------------------------------------------------------- самопроверка
// 4 МБ на буфер: два вместе больше L3 (3 МБ у i5-4210U), иначе процессор
// мерился бы скоростью кеша, а не памяти
#define TEST_PAGES 1024                                   // 1024x1024 пикселей
#define TEST_W     1024
static uint32_t* s_ta;  static uint32_t s_ta_gtt;
static uint32_t* s_tb;  static uint32_t s_tb_gtt;

static int test_buffers(void) {
    if (s_ta) return 1;
    void* a = pmm_alloc_pages(TEST_PAGES);
    void* b = pmm_alloc_pages(TEST_PAGES);
    if (!a || !b) { fail("Нет 8 МБ подряд под проверку\n"); return 0; }
    s_ta = (uint32_t*)PHYS_TO_VIRT((uint64_t)(uintptr_t)a);
    s_tb = (uint32_t*)PHYS_TO_VIRT((uint64_t)(uintptr_t)b);
    s_ta_gtt = igpu_gtt_map((uint64_t)(uintptr_t)a, TEST_PAGES);
    s_tb_gtt = igpu_gtt_map((uint64_t)(uintptr_t)b, TEST_PAGES);
    return s_ta_gtt && s_tb_gtt;
}

static void put_rate(uint64_t bytes, uint64_t ticks) {
    uint64_t us = ticks * 1000 / tpm();
    if (!us) us = 1;
    put_dec(bytes / us);                                  // байт/мкс = МБ/с
    say(" МБ/с");
}

static void run_test(void) {
    if (!igpu_init()) return;
    print_freq();
    // 1. пустая пачка: доходит ли до GPU вообще
    uint64_t t0 = tsc();
    if (!eng_begin(&s_bcs, 8)) return;
    uint32_t s = eng_submit(&s_bcs);
    if (!igpu_wait(s, 500)) return;
    say("Кольцо BCS отвечает: "); put_dec((tsc() - t0) * 1000000 / tpm()); say(" нс на пустую пачку\n");
    if (!test_buffers()) return;

    // 2. заливка — проверить каждое слово
    const int n = TEST_W * TEST_W;
    for (int i = 0; i < n; i++) s_ta[i] = 0;
    s = igpu_fill(s_ta_gtt, TEST_W * 4, 0, 0, TEST_W, TEST_W, 0x11223344u);
    if (!igpu_wait(s, 500)) return;
    int bad = 0;
    for (int i = 0; i < n; i++) if (s_ta[i] != 0x11223344u) bad++;
    say("Заливка 1024x1024: "); if (bad) { fail("неверных пикселей "); put_dec((uint64_t)bad); } else kputs("верно", 0x55FF55); say("\n");

    // 3. копирование узора
    for (int i = 0; i < n; i++) { s_ta[i] = (uint32_t)i * 2654435761u; s_tb[i] = 0; }
    s = igpu_copy(s_tb_gtt, TEST_W * 4, 0, 0, s_ta_gtt, TEST_W * 4, 0, 0, TEST_W, TEST_W);
    if (!igpu_wait(s, 500)) return;
    bad = 0;
    for (int i = 0; i < n; i++) if (s_tb[i] != (uint32_t)i * 2654435761u) bad++;
    say("Копирование 1024x1024: "); if (bad) { fail("неверных пикселей "); put_dec((uint64_t)bad); } else kputs("верно", 0x55FF55); say("\n");
    if (bad) return;

    // 4. скорость: 16 раз по 4 МБ, GPU против процессора (rep stos/movs)
    const uint64_t total = 16ULL * TEST_PAGES * 4096;
    t0 = tsc();
    for (int r = 0; r < 16; r++) s = igpu_fill(s_ta_gtt, TEST_W * 4, 0, 0, TEST_W, TEST_W, (uint32_t)r);
    if (!igpu_wait(s, 2000)) return;
    uint64_t g_fill = tsc() - t0;
    t0 = tsc();
    for (int r = 0; r < 16; r++) {
        void* d = s_ta; uint64_t c = (uint64_t)n;
        __asm__ volatile("rep stosl" : "+D"(d), "+c"(c) : "a"((uint32_t)r) : "memory");
    }
    uint64_t c_fill = tsc() - t0;
    t0 = tsc();
    for (int r = 0; r < 16; r++) s = igpu_copy(s_tb_gtt, TEST_W * 4, 0, 0, s_ta_gtt, TEST_W * 4, 0, 0, TEST_W, TEST_W);
    if (!igpu_wait(s, 2000)) return;
    uint64_t g_copy = tsc() - t0;
    t0 = tsc();
    for (int r = 0; r < 16; r++) {
        void* d = s_tb; const void* sp = s_ta; uint64_t c = (uint64_t)n * 4;
        __asm__ volatile("rep movsb" : "+D"(d), "+S"(sp), "+c"(c) :: "memory");
    }
    uint64_t c_copy = tsc() - t0;
    say("Заливка:     GPU "); put_rate(total, g_fill); say(", процессор "); put_rate(total, c_fill); say("\n");
    say("Копирование: GPU "); put_rate(total, g_copy); say(", процессор "); put_rate(total, c_copy); say("\n");
    print_freq();
}

// ---- gpu bench: скорость BLT на разных частотах и вывод кадра на экран ----
extern volatile uint32_t* lfb;

static void set_ratio(uint32_t r) {
    wr(RPNSWREQ, r << 24);
    uint64_t end = tsc() + tpm() * 30;                    // дать частоте встать
    while (tsc() < end) {}
}

// 16 заливок и 16 копий по 4 МБ; CAGF читается посреди работы
static void bench_ratio(uint32_t r) {
    set_ratio(r);
    const uint64_t total = 16ULL * TEST_PAGES * 4096;
    uint32_t s = 0, cagf = 0;
    uint64_t t0 = tsc();
    for (int i = 0; i < 16; i++) {
        s = igpu_fill(s_ta_gtt, TEST_W * 4, 0, 0, TEST_W, TEST_W, (uint32_t)i);
        if (i == 8) cagf = (rd(RPSTAT1) >> 7) & 0x7F;
    }
    if (!igpu_wait(s, 3000)) return;
    uint64_t tf = tsc() - t0;
    t0 = tsc();
    for (int i = 0; i < 16; i++) s = igpu_copy(s_tb_gtt, TEST_W * 4, 0, 0, s_ta_gtt, TEST_W * 4, 0, 0, TEST_W, TEST_W);
    if (!igpu_wait(s, 3000)) return;
    uint64_t tc = tsc() - t0;
    say("  запрос "); put_dec(r * 50); say(" МГц, GT держал "); put_dec(cagf * 50);
    say(": заливка "); put_rate(total, tf); say(", копирование "); put_rate(total, tc); say("\n");
}

static void run_bench(void) {
    if (!igpu_init() || !test_buffers()) return;
    uint32_t cap = rd(RP_STATE_CAP), old = rd(RPNSWREQ);
    uint32_t rn = (cap >> 16) & 0xFF, r1 = (cap >> 8) & 0xFF, r0 = cap & 0xFF;
    say("BLT, буферы по 4 МБ в памяти (процессор: см. gpu test):\n");
    bench_ratio(rn);
    if (r1 != rn) bench_ratio(r1);
    if (r0 != r1) bench_ratio(r0);

    // Кадр на экран — то, что делает рабочий стол каждый кадр. Сначала GPU
    // снимает кусок экрана в буфер, потом его же кладут обратно: картинка
    // не меняется, а замер честный (память → кадр в stolen-памяти)
    uint32_t fb;
    if (display_intel_surf(&fb) && lfb) {
        int w = screen_width < TEST_W ? screen_width : TEST_W;
        int h = screen_height < TEST_W ? screen_height : TEST_W;
        uint32_t s = igpu_copy(s_tb_gtt, TEST_W * 4, 0, 0, fb, screen_pitch, 0, 0, w, h);
        if (!igpu_wait(s, 500)) return;
        uint64_t bytes = 16ULL * (uint64_t)w * (uint64_t)h * 4;
        uint64_t t0 = tsc();
        for (int i = 0; i < 16; i++) s = igpu_copy(fb, screen_pitch, 0, 0, s_tb_gtt, TEST_W * 4, 0, 0, w, h);
        if (!igpu_wait(s, 3000)) return;
        uint64_t tg = tsc() - t0;
        t0 = tsc();
        for (int i = 0; i < 16; i++)
            for (int y = 0; y < h; y++) {
                void* d = (uint8_t*)lfb + (uint64_t)y * screen_pitch;
                const void* sp = s_tb + (uint64_t)y * TEST_W;
                uint64_t c = (uint64_t)w * 4;
                __asm__ volatile("rep movsb" : "+D"(d), "+S"(sp), "+c"(c) :: "memory");
            }
        uint64_t tp = tsc() - t0;
        uint64_t frame = (uint64_t)screen_width * screen_height * 4;
        say("Кадр на экран ("); put_dec((uint64_t)w); say("x"); put_dec((uint64_t)h);
        say(", частота "); put_dec(r0 * 50); say(" МГц): GPU "); put_rate(bytes, tg);
        say(", процессор "); put_rate(bytes, tp); say("\n");
        say("  целый кадр "); put_dec(screen_width); say("x"); put_dec(screen_height); say(": GPU ");
        put_dec(frame * tg / bytes * 1000 / tpm()); say(" мкс, процессор ");
        put_dec(frame * tp / bytes * 1000 / tpm()); say(" мкс\n");
    }
    wr(RPNSWREQ, old);                                     // частоту — как была
    print_freq();
}

// Видимая проверка: GPU сам рисует на экране три полосы и копирует одну из них
static void run_screen(void) {
    uint32_t fb;
    if (!display_intel_surf(&fb)) { fail("Экран выводит не Intel-драйвер — не знаю его адрес в GTT\n"); return; }
    if (!igpu_init()) return;
    int w = 240, h = 40, x = screen_width - w - 20, y = 20;
    igpu_fill(fb, screen_pitch, x, y, w, h, 0xFFE04040u);
    igpu_fill(fb, screen_pitch, x, y + h, w, h, 0xFF40C040u);
    igpu_fill(fb, screen_pitch, x, y + 2 * h, w, h, 0xFF4060E0u);
    uint32_t s = igpu_copy(fb, screen_pitch, x, y + 3 * h + 10, fb, screen_pitch, x, y, w, 3 * h);
    if (igpu_wait(s, 500)) say("Справа вверху две одинаковые тройки полос (красная, зелёная, синяя): нижнюю GPU скопировал с верхней\n");
}

// ---- gpu 3d: рисунок 3D-конвейером ----
// Пачка из igpu_3d.h (проверена декодером Mesa на ПК): оранжевый RECTLIST
// 400x300 в центре экрана и треугольник с красной, зелёной и синей
// вершинами справа от него. Цвет пикселям считает шейдер на EU. Потом
// процессор читает пиксели из кадра и сверяет с ожидаемым
extern volatile uint32_t* lfb;
static uint32_t* s_bb;
static uint32_t s_bb_gtt;

static void check_px(const char* what, int x, int y, uint32_t want, int tol) {
    uint32_t got = lfb[(uint64_t)y * (screen_pitch / 4) + (uint64_t)x] & 0xFFFFFFu;
    int ok = 1;
    for (int sh = 0; sh < 24; sh += 8) {
        int d = (int)((got >> sh) & 0xFF) - (int)((want >> sh) & 0xFF);
        if (d > tol || d < -tol) ok = 0;
    }
    say("  "); say(what); say(": "); put_hex(got); say(" (ждали "); put_hex(want); say(") ");
    kputs(ok ? "верно\n" : "НЕ ТО\n", ok ? 0x55FF55 : 0xFF5555);
}

static void run_3d(void) {
    uint32_t fb;
    if (!display_intel_surf(&fb) || !lfb) { fail("Экран выводит не Intel-драйвер — не знаю его адрес в GTT\n"); return; }
    if (!eng_init(&s_rcs)) return;
    if (!s_bb) {
        void* p = pmm_alloc_pages(1);
        if (!p) { fail("Нет памяти под пачку\n"); return; }
        s_bb = (uint32_t*)PHYS_TO_VIRT((uint64_t)(uintptr_t)p);
        s_bb_gtt = igpu_gtt_map((uint64_t)(uintptr_t)p, 1);
        if (!s_bb_gtt) { fail("Нет места в GTT\n"); return; }
    }
    float w = 400, h = 300, x = (float)((screen_width - 400 - 340) / 2), y = (float)((screen_height - 300) / 2);
    float tx = x + w + 40;
    const r3d_vert_t v[] = {
        { x + w, y + h, 0, 1,  1, 0.5f, 0, 1 }, { x, y + h, 0, 1,  1, 0.5f, 0, 1 }, { x, y, 0, 1,  1, 0.5f, 0, 1 },
        { tx, y + h, 0, 1,  1, 0, 0, 1 }, { tx + 300, y + h, 0, 1,  0, 1, 0, 1 }, { tx + 150, y, 0, 1,  0, 0, 1, 1 },
    };
    if (!r3d_batch(s_bb, s_bb_gtt, fb, screen_pitch, screen_width, screen_height, v, 3, 1)) return;
    __asm__ volatile("mfence" ::: "memory");
    uint64_t t0 = tsc();
    uint32_t s = rcs_run_batch(s_bb_gtt);
    if (!s) { fail("Кольцо 3D не двигается\n"); return; }
    if (!eng_wait(&s_rcs, s, 1000)) return;
    say("3D-конвейер выполнил пачку за "); put_dec((tsc() - t0) * 1000000 / tpm()); say(" нс. Пиксели из кадра:\n");
    int ix = (int)x, iy = (int)y, itx = (int)tx;
    check_px("прямоугольник, центр (оранжевый)", ix + 200, iy + 150, 0xFF8000, 2);
    check_px("треугольник у красной вершины  ", itx + 12, iy + 294, 0xFF0000, 24);
    check_px("треугольник у зелёной вершины  ", itx + 288, iy + 294, 0x00FF00, 24);
    check_px("треугольник у синей вершины    ", itx + 150, iy + 8, 0x0000FF, 24);
    check_px("треугольник, центр (серый)     ", itx + 150, iy + 200, 0x555555, 8);
}

// GPU-память из отдельных страниц (GPU всё равно видит её через GGTT
// подряд); страницы обнулены. 0 — нет памяти или места в GTT
static uint32_t gtt_alloc_pages(uint32_t pages) {
    if (!s_gtt || s_gtt_next + pages > s_gtt_end) return 0;
    uint32_t idx = s_gtt_next;
    for (uint32_t i = 0; i < pages; i++) {
        void* p = pmm_alloc_page();
        if (!p) return 0;
        uint64_t a = (uint64_t)(uintptr_t)p;
        uint64_t* z = (uint64_t*)PHYS_TO_VIRT(a);
        for (int k = 0; k < 512; k++) z[k] = 0;
        s_gtt[idx + i] = (uint32_t)(a & 0xFFFFF000u) | (uint32_t)((a >> 28) & 0x7F0) | 0x4u | 1u;
    }
    (void)s_gtt[idx + pages - 1];
    wr(GFX_FLSH_CNTL, 1);
    (void)rd(GFX_FLSH_CNTL);
    s_gtt_next += pages;
    return idx << 12;
}

// ---- gpu tex: текстура с перспективой и z-буфер ----
// Сцена r3d_test_scene (igpu_3d.h): стена, за ней уходящий вдаль пол в
// шахматку. Стена рисуется первой; без z-буфера дальний пол закрасил бы её низ
static uint32_t* s_tex;
static uint32_t s_tex_gtt, s_depth_gtt, s_depth_pages, s_depth_pitch;

static int px_near(uint32_t got, uint32_t want, int tol) {
    for (int sh = 0; sh < 24; sh += 8) {
        int d = (int)((got >> sh) & 0xFF) - (int)((want >> sh) & 0xFF);
        if (d > tol || d < -tol) return 0;
    }
    return 1;
}
static uint32_t scale_rgb(uint32_t c, float k) {
    uint32_t r = (uint32_t)((float)((c >> 16) & 0xFF) * k + 0.5f);
    uint32_t g = (uint32_t)((float)((c >> 8) & 0xFF) * k + 0.5f);
    uint32_t b = (uint32_t)((float)(c & 0xFF) * k + 0.5f);
    return (r << 16) | (g << 8) | b;
}

static void tex_debug_table(void);

// z-буфер в тайлах Y: строка кратна 128 байтам, высота — 32 строкам.
// Один на всех (GPU рисует по очереди), размером не меньше w x h
static int depth_ensure(int w, int h) {
    uint32_t dpitch = ((uint32_t)w * 4 + 127) & ~127u;
    uint32_t dpages = (dpitch * (((uint32_t)h + 31) & ~31u) + 4095) / 4096;
    if (s_depth_gtt && dpitch <= s_depth_pitch && dpages <= s_depth_pages) return 1;
    // мало — берём сразу под самый большой экран, чтобы не терять место в GTT
    extern uint16_t screen_max_w, screen_max_h;
    int mw = w > screen_max_w ? w : screen_max_w, mh = h > screen_max_h ? h : screen_max_h;
    dpitch = ((uint32_t)mw * 4 + 127) & ~127u;
    dpages = (dpitch * (((uint32_t)mh + 31) & ~31u) + 4095) / 4096;
    s_depth_gtt = gtt_alloc_pages(dpages);
    if (!s_depth_gtt) { s_depth_pages = 0; return 0; }
    s_depth_pages = dpages;
    s_depth_pitch = dpitch;
    return 1;
}

// Очистить глубину (первые h строк): 0 — «бесконечно далеко» (глубина — 1/w)
static void depth_clear(int h) {
    uint32_t pages = (s_depth_pitch * (((uint32_t)h + 31) & ~31u) + 4095) / 4096;
    if (pages > s_depth_pages) pages = s_depth_pages;
    for (uint32_t i = 0; i < pages; i++) {
        uint32_t pte = s_gtt[(s_depth_gtt >> 12) + i];
        uint64_t a = (uint64_t)(pte & 0xFFFFF000u) | ((uint64_t)(pte & 0x7F0) << 28);
        uint64_t* z = (uint64_t*)PHYS_TO_VIRT(a);
        for (int k = 0; k < 512; k++) z[k] = 0;
    }
}

static void run_tex(int flags) {
    const int debug = flags & R3D_DEBUG;
    uint32_t fb;
    if (!display_intel_surf(&fb) || !lfb) { fail("Экран выводит не Intel-драйвер — не знаю его адрес в GTT\n"); return; }
    if (!eng_init(&s_rcs)) return;
    if (!s_bb) {
        void* p = pmm_alloc_pages(1);
        if (!p) { fail("Нет памяти под пачку\n"); return; }
        s_bb = (uint32_t*)PHYS_TO_VIRT((uint64_t)(uintptr_t)p);
        s_bb_gtt = igpu_gtt_map((uint64_t)(uintptr_t)p, 1);
        if (!s_bb_gtt) { fail("Нет места в GTT\n"); return; }
    }
    if (!s_tex) {
        void* p = pmm_alloc_pages(1);
        if (!p) { fail("Нет памяти под текстуру\n"); return; }
        s_tex = (uint32_t*)PHYS_TO_VIRT((uint64_t)(uintptr_t)p);
        s_tex_gtt = igpu_gtt_map((uint64_t)(uintptr_t)p, 1);
        for (int y = 0; y < 16; y++)
            for (int x = 0; x < 16; x++) s_tex[y * 16 + x] = 0xFF000000u | r3d_checker(x, y);
    }
    if (!depth_ensure(screen_width, screen_height)) { fail("Нет памяти или места в GTT под z-буфер\n"); return; }
    depth_clear(screen_height);
    r3d_tvert_t v[R3D_MAX_VERTS];
    int ntri = r3d_test_scene(v, screen_width, screen_height);
    if (!r3d_tex_batch(s_bb, s_bb_gtt, fb, screen_pitch, screen_width, screen_height,
                       s_tex_gtt, 16, 16, s_depth_gtt, s_depth_pitch, v, 0, ntri, flags)) { fail("Пачка не влезла\n"); return; }
    __asm__ volatile("mfence" ::: "memory");
    uint64_t t0 = tsc();
    uint32_t s = rcs_run_batch(s_bb_gtt);
    if (!s) { fail("Кольцо 3D не двигается\n"); return; }
    if (!eng_wait(&s_rcs, s, 1000)) return;
    say("3D-конвейер выполнил пачку за "); put_dec((tsc() - t0) * 1000000 / tpm()); say(" нс\n");
    if (debug) { tex_debug_table(); return; }

    const int sw = screen_width, sh = screen_height, cx = sw / 2, cy = sh / 2;
    const uint32_t stride = screen_pitch / 4;
    // 1. z-буфер: точка стены, на которую на экране ложится дальний пол
    uint32_t got = lfb[(uint64_t)(cy + 40) * stride + (uint64_t)cx] & 0xFFFFFFu;
    int zok = px_near(got, scale_rgb(R3D_WHITE, 0.6f), 3) || px_near(got, scale_rgb(R3D_BLUE, 0.6f), 3);
    say("  z-буфер (стена за полом): "); put_hex(got);
    kputs(zok ? " — стена, верно\n" : " — НЕ стена: пол прошёл сквозь неё\n", zok ? 0x55FF55 : 0xFF5555);
    // 2. текстура и перспектива: сетка точек по полу против формулы
    int good = 0, bad = 0;
    uint32_t bad_got = 0, bad_want = 0;
    int bad_x = 0, bad_y = 0;
    for (int py = cy + 30; py < sh - 4; py += 7)
        for (int px = 8; px < sw - 8; px += 23) {
            uint32_t want = r3d_floor_expect(px, py, sw, sh);
            if (!want) continue;
            float Z = R3D_F / ((float)py + 0.5f - (float)cy);
            float X = ((float)px + 0.5f - (float)cx) * Z / R3D_F;
            if (X < -1.95f || X > 1.95f || Z < 1.05f) continue;           // вне пола
            if (Z > 5.9f && (float)px + 0.5f > (float)cx - R3D_F * 1.1f / 6.0f &&
                (float)px + 0.5f < (float)cx + R3D_F * 1.1f / 6.0f) continue;   // за стеной
            uint32_t g = lfb[(uint64_t)py * stride + (uint64_t)px] & 0xFFFFFFu;
            if (px_near(g, want, 3)) good++;
            else { if (!bad) { bad_got = g; bad_want = want; bad_x = px; bad_y = py; } bad++; }
        }
    say("  текстура пола: верно "); put_dec((uint64_t)good); say(", не то "); put_dec((uint64_t)bad);
    if (bad) {
        say(" (первая: "); put_dec((uint64_t)bad_x); say(","); put_dec((uint64_t)bad_y);
        say(" — "); put_hex(bad_got); say(", ждали "); put_hex(bad_want); say(")");
    }
    kputs(bad == 0 && good > 0 ? " — верно\n" : "\n", 0x55FF55);
}

// Таблица отладки: в пикселе R = дробь u, G = дробь v, B = 1/w (по 0..255)
static int frac255(float f) {
    f -= (float)(int)f;
    if (f < 0) f += 1.0f;
    return (int)(f * 255.0f + 0.5f);
}
static void dbg_row(const char* what, int px, int py, float u, float v, float iw) {
    uint32_t g = lfb[(uint64_t)py * (screen_pitch / 4) + (uint64_t)px];
    say("  "); say(what); say(" "); put_dec((uint64_t)px); say(","); put_dec((uint64_t)py);
    say(":  u "); put_dec((g >> 16) & 0xFF); say("/"); put_dec((uint64_t)frac255(u));
    say("  v "); put_dec((g >> 8) & 0xFF); say("/"); put_dec((uint64_t)frac255(v));
    say("  1/w "); put_dec(g & 0xFF); say("/"); put_dec((uint64_t)(int)(iw * 255.0f + 0.5f)); say("\n");
}
static void tex_debug_table(void) {
    const int sw = screen_width, sh = screen_height;
    const float cx = (float)sw * 0.5f, cy = (float)sh * 0.5f;
    say("Получили/ждали (0..255): дробь u, дробь v, 1/w\n");
    static const int fl[][2] = { { -300, 380 }, { -100, 380 }, { 0, 380 }, { 150, 380 }, { 300, 300 },
                                 { -200, 200 }, { 60, 150 }, { -40, 100 }, { 20, 40 } };
    for (unsigned i = 0; i < sizeof fl / sizeof fl[0]; i++) {
        int px = (int)cx + fl[i][0], py = (int)cy + fl[i][1];
        float pz = (float)py + 0.5f - cy;
        if (pz <= 0 || py >= sh) continue;
        float Z = R3D_F / pz, X = ((float)px + 0.5f - cx) * Z / R3D_F;
        if (Z > 5.9f && X > -1.1f && X < 1.1f) continue;  // за стеной
        dbg_row("пол  ", px, py, X + 2.0f, Z, 1.0f / Z);
    }
    static const int wl[][2] = { { -50, -80 }, { 0, -20 }, { 40, 30 } };
    for (unsigned i = 0; i < sizeof wl / sizeof wl[0]; i++) {
        int px = (int)cx + wl[i][0], py = (int)cy + wl[i][1];
        float X = ((float)px + 0.5f - cx) * 6.0f / R3D_F, Y = (cy - (float)py - 0.5f) * 6.0f / R3D_F;
        dbg_row("стена", px, py, X + 1.0f, Y + 1.0f, 1.0f / 6.0f);
    }
}

// ---- рисование для программ (syscall 148) ----
static volatile int s_gpu_busy;
// Пачки — по кругу: вызов без ожидания возвращается, пока GPU ещё читает
// свою пачку, и следующий вызов не должен писать в ту же. Своё кольцо у пачек
// мира (8 КБ, r3d_world_parts) и у пачек с вершинным шейдером (64 КБ, r3d_vs_batch)
#define WBB_N 4
typedef struct {
    uint32_t* bb[WBB_N];
    uint32_t  gtt[WBB_N];
    uint32_t  seq[WBB_N];                                 // метка последней пачки в этом буфере
    int       next;
    uint32_t  size;
} bbpool_t;
static bbpool_t s_wpool = { .size = R3D_WSIZE };
static bbpool_t s_vpool = { .size = R3D_VSIZE };
static void wbb_forget(void) { for (int i = 0; i < WBB_N; i++) { s_wpool.seq[i] = 0; s_vpool.seq[i] = 0; } }
static int s_hangs, s_gpu_off;                            // зависания подряд; 1 — больше не рисуем
static volatile int s_gpu_pid = -1;                       // чей кадр сейчас на GPU
static uint64_t s_dummy_phys;                             // сюда смотрят снятые записи

// Потоков пиксельного шейдера у этого Haswell (Mesa, intel_device_info:
// max_wm_threads): уровень GT — биты 5:4 номера устройства (0x0A06 GT1,
// 0x0A16 GT2 — HD 4400, 0x0A26 GT3)
static int hsw_gt(void) {
    uint32_t dev = pci_config_read(0, 2, 0, 0) >> 16;
    return (int)((dev >> 4) & 3) + 1;
}
static int hsw_ps_threads(void) {
    switch (hsw_gt()) {
        case 1:  return 102;
        case 2:  return 204;
        default: return 408;
    }
}
// Потоков вершинного шейдера (max_vs_threads): GT1 — 70, GT2 и GT3 — 280
static int hsw_vs_threads(void) { return hsw_gt() == 1 ? 70 : 280; }

int igpu_available(void) {
    uint32_t id = pci_config_read(0, 2, 0, 0);
    uint8_t gen = (uint8_t)(id >> 24);
    return (id & 0xFFFF) == 0x8086 && (gen == 0x04 || gen == 0x0A || gen == 0x0D) && !s_gpu_off;
}

static uint32_t dummy_pte(void) {
    return (uint32_t)(s_dummy_phys & 0xFFFFF000u) | (uint32_t)((s_dummy_phys >> 28) & 0x7F0) | 0x4u | 1u;
}

// Окно программ поделено на неподвижные области: у каждого буфера всегда
// одно и то же место в GGTT. Раньше буферы клались подряд, и адрес текстур и
// глубины сдвигался вместе с числом вершин: каждый кадр одни и те же адреса
// GGTT смотрели на другие страницы — опасно, если у GPU остались старые
// переводы адресов (см. cmd_rcs_invalidate). Теперь буфер, который не
// переехал в памяти, получает в GGTT ровно те же записи, что и в прошлом кадре
enum { UR_TARGET, UR_ZOUT, UR_VERTS, UR_TEX, UR_N };
static const uint32_t s_ur_base[UR_N] = { 0, 4096, 8192, 24576 };    // страницы от s_user_base
static const uint32_t s_ur_size[UR_N] = { 4096, 4096, 16384, 8192 }; // 16, 16, 64, 32 МБ
// Окно не снимается после каждого кадра: запись GGTT — медленная запись в
// регистры (тысячи на кадр), а у игры буферы из кадра в кадр те же. Ядро
// помнит, что записано (s_ur_shadow), и пишет только изменившееся. Это
// безопасно: пачку собирает само ядро и ссылается она только на то, что
// только что проверено и отображено; перед каждой пачкой сбрасывается TLB.
// Окно снимается целиком при смене программы, при зависании и при смерти
// той, чья память в нём (igpu_pid_exit)
static uint32_t s_ur_shadow[GTT_USER];
static uint32_t s_ur_hi[UR_N];                 // сколько страниц области занято с последнего снятия
static int      s_ur_owner = -1;               // чья память в окне
static int      s_ur_dirty;                    // записи менялись — сбросить TLB GGTT

// GPU ещё выполняет отправленные пачки (вызов без ожидания)?
static int rcs_in_flight(void) {
    return s_rcs.ok && !s_rcs.dead && (int32_t)(s_rcs.hws[HWS_SEQNO] - s_rcs.seqno) < 0;
}

// Дождаться, пока GPU доделает всё отправленное (с включёнными прерываниями:
// это миллисекунды). Записи окна GGTT меняются только на простаивающем GPU —
// иначе пачка, которая ещё рисует, прочла бы чужие страницы.
// may_sti = 0 — для путей смерти процесса: там задача уже ZOMBIE, и таймер,
// пришедший во время ожидания, увёл бы процессор навсегда (планировщик
// зомби не выбирает) — выход так и не закончился бы
static int rcs_wait_idle_ex(int may_sti) {
    if (!rcs_in_flight()) return 1;
    if (!may_sti) return eng_wait(&s_rcs, s_rcs.seqno, 2000);
    uint64_t fl;
    __asm__ volatile("pushfq; pop %0; sti" : "=r"(fl) :: "memory");
    int ok = eng_wait(&s_rcs, s_rcs.seqno, 2000);
    if (!(fl & 0x200)) __asm__ volatile("cli" ::: "memory");
    return ok;
}
static int rcs_wait_idle(void) { return rcs_wait_idle_ex(1); }

// Отобразить [va, va + len) программы в свою область окна; адрес первого байта или 0
static uint32_t map_user(int region, uint64_t va, uint64_t len, int write) {
    if (!len) return 0;
    uint64_t first = va & ~0xFFFULL, last = (va + len - 1) & ~0xFFFULL;
    uint32_t pages = (uint32_t)((last - first) / 4096 + 1);
    if (pages > s_ur_size[region]) return 0;
    const uint32_t base = s_ur_base[region];
    for (uint32_t i = 0; i < pages; i++) {
        uint64_t pa = vmm_user_page_phys(first + (uint64_t)i * 4096, write);
        if (pa == ~0ULL || pa >= (1ULL << 39)) return 0;   // уже записанное не тронет ни одна пачка
        pa &= ~0xFFFULL;
        uint32_t pte = (uint32_t)(pa & 0xFFFFF000u) | (uint32_t)((pa >> 28) & 0x7F0) | 0x4u | 1u;
        if (s_ur_shadow[base + i] != pte) {
            if (!rcs_wait_idle()) return 0;               // занятые записи не трогаем
            s_gtt[s_user_base + base + i] = pte;
            s_ur_shadow[base + i] = pte;
            s_ur_dirty = 1;
        }
    }
    if (pages > s_ur_hi[region]) s_ur_hi[region] = pages;
    return ((s_user_base + base) << 12) + (uint32_t)(va & 0xFFF);
}

// Снять окно программ: записи — на пустую страницу, TLB GGTT сбросить
static void unmap_user_ex(int may_sti) {
    if (!s_gtt) return;
    if (!rcs_wait_idle_ex(may_sti)) eng_reset(&s_rcs, GRDOM_RENDER);   // до снятия GPU должен закончить
    const uint32_t dp = dummy_pte();
    for (int r = 0; r < UR_N; r++) {
        for (uint32_t i = 0; i < s_ur_hi[r]; i++) {
            uint32_t gi = s_ur_base[r] + i;
            if (s_ur_shadow[gi] != dp) { s_gtt[s_user_base + gi] = dp; s_ur_shadow[gi] = dp; }
        }
        s_ur_hi[r] = 0;
    }
    s_ur_owner = -1;
    s_ur_dirty = 0;
    wr(GFX_FLSH_CNTL, 1);
    (void)rd(GFX_FLSH_CNTL);
}
static void unmap_user(void) { unmap_user_ex(1); }

// Частота GT по нагрузке (как RPS у i915, только программно: на прерывания
// RPS оборудования здесь никто не отвечает). Первое рисование после простоя —
// сразу максимум (кадр не должен ждать разгона); дальше раз в полсекунды
// igpu_tick смотрит, какую долю этого времени 3D-движок был занят (по его
// собственным меткам времени, s_busy_us), и подбирает частоту так, чтобы
// занятость была около 55 %: f = f * занятость / 55 %. Больше 85 % —
// сразу максимум, вниз — не больше 200 МГц за шаг. Секунда без рисования —
// минимум. Зачем: игра на HD 4400 занимала GPU на 26 % при 1000 МГц, а
// процессор и GPU делят один бюджет 15 Вт — лишние мегагерцы GPU отнимают
// турбо у процессора и греют ноутбук. «gpu freq <МГц>|max|min» в оболочке
// ядра выключает регулятор, «gpu freq auto» — включает
extern uint32_t timer_ticks;
static inline uint32_t now_ms(void) { return *(volatile uint32_t*)&timer_ticks; }
static int      s_boost;                                  // GPU разбужен рисованием
static uint32_t s_last_draw;
static int      s_gov = 1;                                // 1 — частота по нагрузке
static uint32_t s_ratio;                                  // текущий запрос, в 50 МГц
static uint64_t s_gov_busy;
static uint32_t s_gov_ms;
static uint64_t s_busy_us;                                // время 3D-движка (учёт ниже)
#define GOV_TARGET 550                                    // ‰ занятости, к которой ведём
#define GOV_PANIC  850                                    // выше — сразу максимум

static void gt_set(uint32_t r) {
    const uint32_t cap = rd(RP_STATE_CAP), lo = (cap >> 16) & 0xFF, hi = cap & 0xFF;
    if (r < lo) r = lo;
    if (r > hi) r = hi;
    wr(RPNSWREQ, r << 24);                                // всегда: «gpu bench» мог поменять запрос сам
    s_ratio = r;
}

static void gt_boost(void) {
    s_last_draw = now_ms();
    if (s_boost) return;
    s_boost = 1;
    s_gov_busy = s_busy_us;
    s_gov_ms = s_last_draw;
    if (s_gov) gt_set(0xFF);                              // максимум (зажмётся до RP0)
}

void igpu_tick(void) {
    if (!s_boost || s_gpu_busy) return;
    const uint32_t now = now_ms();
    if (now - s_last_draw >= 1000) {                      // рисовать перестали — минимум
        if (s_gov) gt_set(0);
        s_boost = 0;
        return;
    }
    if (!s_gov) return;
    const uint32_t dt = now - s_gov_ms;
    if (dt < 400) return;
    const uint64_t busy = s_busy_us - s_gov_busy;
    s_gov_busy = s_busy_us;
    s_gov_ms = now;
    const uint32_t load = (uint32_t)(busy / dt);           // мкс / мс = ‰
    uint32_t r;
    if (load > GOV_PANIC) r = 0xFF;
    else {
        r = (s_ratio * load + GOV_TARGET - 1) / GOV_TARGET;
        if (r + 4 < s_ratio) r = s_ratio - 4;             // вниз плавно: не больше 200 МГц
    }
    gt_set(r);
}

// ---- учёт времени GPU (диспетчер задач) ----
static int32_t  s_ts_pid[TS_SLOTS];                       // кто отправил пачку в этом слоте
static uint32_t s_ts_acc[TS_SLOTS];                       // какая пачка слота уже учтена
static igpu_proc_t s_gproc[IGPU_STAT_PROCS];

// Пачка seq пройдена: её время — в общий счёт и процессу, один раз
static void gpu_account(uint32_t seq) {
    const uint32_t slot = seq & (TS_SLOTS - 1);
    if (!seq || s_ts_acc[slot] == seq) return;
    s_ts_acc[slot] = seq;
    const uint32_t us = ts_us(&s_rcs, seq);
    s_busy_us += us;
    const int32_t pid = s_ts_pid[slot];
    if (pid < 0) return;
    int free_i = -1, low_i = 0;
    for (int i = 0; i < IGPU_STAT_PROCS; i++) {
        if (s_gproc[i].pid == pid) { s_gproc[i].busy_us += us; return; }
        if (s_gproc[i].pid <= 0 && free_i < 0) free_i = i;
        if (s_gproc[i].busy_us < s_gproc[low_i].busy_us) low_i = i;
    }
    const int i = free_i >= 0 ? free_i : low_i;           // места нет — вытеснить самого малого
    s_gproc[i].pid = pid;
    s_gproc[i].busy_us = us;
}

void igpu_stats(igpu_stats_t* o) {
    uint8_t* z = (uint8_t*)o;
    for (unsigned i = 0; i < sizeof *o; i++) z[i] = 0;
    uint32_t id = pci_config_read(0, 2, 0, 0);
    uint8_t gen = (uint8_t)(id >> 24);
    if ((id & 0xFFFF) != 0x8086 || (gen != 0x04 && gen != 0x0A && gen != 0x0D)) return;
    o->present = 1;
    o->device = (uint16_t)(id >> 16);
    o->gt = (uint16_t)(((id >> 20) & 3) + 1);
    o->busy_us = s_busy_us;
    if (s_mm && s_fw) {                                   // GT уже разбужен — частоту читать можно
        uint32_t cap = rd(RP_STATE_CAP);
        o->mhz = ((rd(RPSTAT1) >> 7) & 0x7F) * 50;
        o->min_mhz = ((cap >> 16) & 0xFF) * 50;
        o->max_mhz = (cap & 0xFF) * 50;
    }
    uint32_t n = 0;
    for (int i = 0; i < IGPU_STAT_PROCS; i++)
        if (s_gproc[i].pid > 0) o->proc[n++] = s_gproc[i];
    o->nproc = n;
}

// Пустая страница, на которую смотрят снятые записи GGTT
static int dummy_ensure(void) {
    if (s_dummy_phys) return 1;
    void* p = pmm_alloc_page();
    if (!p) return 0;
    uint64_t* z = (uint64_t*)PHYS_TO_VIRT((uint64_t)(uintptr_t)p);
    for (int k = 0; k < 512; k++) z[k] = 0;
    s_dummy_phys = (uint64_t)(uintptr_t)p;
    return 1;
}

// Общее начало вызова рисования: устройство, кольцо 3D, частота
static int gpu_prepare(void) {
    if (s_gpu_off || !find_device()) return -1;
    if (!eng_init(&s_rcs)) return -1;
    gt_boost();
    return dummy_ensure() ? 0 : -3;
}

// Ждать метку с включёнными прерываниями (см. ниже, зачем)
static int wait_seq_sti(uint32_t seq, int ms) {
    uint64_t fl;
    __asm__ volatile("pushfq; pop %0; sti" : "=r"(fl) :: "memory");
    int ok = eng_wait(&s_rcs, seq, ms);
    if (!(fl & 0x200)) __asm__ volatile("cli" ::: "memory");
    return ok;
}

// Свободный буфер пачки из кольца p: GPU уже прошёл его прошлую метку
// (иначе — дождаться). Номер буфера или ошибка (< 0)
static int bbpool_take(bbpool_t* p) {
    for (int i = 0; i < WBB_N; i++) {
        if (p->bb[i]) continue;
        void* pg = pmm_alloc_pages(p->size / 4096);
        if (!pg) return -3;
        uint32_t g = igpu_gtt_map((uint64_t)(uintptr_t)pg, p->size / 4096);
        if (!g) return -3;
        p->bb[i] = (uint32_t*)PHYS_TO_VIRT((uint64_t)(uintptr_t)pg);
        p->gtt[i] = g;
        p->seq[i] = 0;
    }
    const int wi = p->next;
    p->next = (wi + 1) % WBB_N;
    if (p->seq[wi] && (int32_t)(s_rcs.hws[HWS_SEQNO] - p->seq[wi]) < 0 && !wait_seq_sti(p->seq[wi], 2000)) return -4;
    return wi;
}

// Отправить пачку (команды с адреса start) и, если не IGPU_ASYNC, дождаться
// её: общий хвост обоих вызовов рисования. Ответы — в gpu_us/map_us/gt_mhz/fence
static int submit_batch(bbpool_t* p, int wi, uint32_t start, uint32_t flags, uint64_t t_start, int pid,
                        uint32_t* gpu_us, uint32_t* map_us, uint32_t* gt_mhz, uint32_t* fence) {
    __asm__ volatile("mfence" ::: "memory");
    uint64_t t0 = tsc();
    *map_us = (uint32_t)((t0 - t_start) * 1000 / tpm());
    uint32_t seq = rcs_run_batch(start);
    p->seq[wi] = seq;
    if (seq) { s_ts_pid[seq & (TS_SLOTS - 1)] = pid; s_ts_acc[seq & (TS_SLOTS - 1)] = 0; }
    // Системный вызов идёт с выключенными прерываниями (шлюз 0x80 — interrupt
    // gate), а кадр GPU — это миллисекунды: таймер терял бы тики (часы игры
    // отставали), мышь замирала бы на каждый кадр. Ждём с включёнными, как
    // sched_sleep_ms: таймер может отдать процессор другим, второй вызов GPU
    // отсекает s_gpu_busy, а память программы в GGTT до конца ожидания не трогается
    *fence = seq;
    if (seq && (flags & IGPU_ASYNC)) {                    // без ожидания: метка — программе
        *gpu_us = 0;
        *gt_mhz = ((rd(RPSTAT1) >> 7) & 0x7F) * 50;
        s_hangs = 0;
        return 0;
    }
    int ok = seq ? wait_seq_sti(seq, 2000) : 0;
    if (ok) gpu_account(seq);
    *gpu_us = ok ? ts_us(&s_rcs, seq) : (uint32_t)((tsc() - t0) * 1000 / tpm());   // время самого GPU
    *gt_mhz = ((rd(RPSTAT1) >> 7) & 0x7F) * 50;           // на какой частоте GPU работал
    if (!ok) {
        // Завис: сбросить 3D-движок, тогда память можно снимать — GPU её уже
        // не тронет. Три зависания подряд — выключить рисование совсем
        int again = ++s_hangs < 3 && eng_reset(&s_rcs, GRDOM_RENDER);
        if (!again) s_gpu_off = 1;
        fail(again ? "3D-движок сброшен и запущен снова\n" : "3D-движок выключен до перезагрузки\n");
        unmap_user();                                     // после сброса — с чистого окна
    } else {
        s_hangs = 0;
    }
    return ok ? 0 : -4;
}

static int user_draw_locked(igpu_draw_t* d, int pid) {
    const uint64_t t_start = tsc();
    int r = gpu_prepare();
    if (r) return r;
    const int wi = bbpool_take(&s_wpool);
    if (wi < 0) return wi;
    uint32_t* const wbb = s_wpool.bb[wi];
    const uint32_t wbb_gtt = s_wpool.gtt[wi];
    // Проверка параметров: размеры, кратность, переполнения
    if (d->w < 1 || d->h < 1 || d->w > 4096 || d->h > 4096) return -2;
    if (d->tw < 1 || d->th < 1 || d->tw > 2048 || d->th > 2048) return -2;
    if (d->layers < 1 || d->layers > 2048 || d->mode > R3D_SKYLAST) return -2;
    // Части кадра: своя копия (программа не поменяет их на ходу), каждая —
    // внутри буфера вершин и с известным режимом
    r3d_part_t parts[R3D_MAX_PARTS];
    int np = 0;
    if (d->parts) {
        if (d->nparts < 1 || d->nparts > R3D_MAX_PARTS) return -2;
        if (!vmm_user_range_ok(d->parts, (uint64_t)d->nparts * sizeof(r3d_part_t))) return -2;
        const r3d_part_t* up = (const r3d_part_t*)(uintptr_t)d->parts;
        for (uint32_t i = 0; i < d->nparts; i++) parts[i] = up[i];
        np = (int)d->nparts;
        for (int i = 0; i < np; i++)
            if (parts[i].mode > R3D_SKYLAST || parts[i].first > d->ntri || parts[i].ntri > d->ntri - parts[i].first) return -2;
    } else {
        parts[0].first = 0; parts[0].ntri = d->ntri; parts[0].mode = d->mode; parts[0].pad = 0;
        np = 1;
    }
    if (d->ntri < 1 || d->ntri > (1u << 20)) return -2;
    if ((d->target_pitch & 3) || d->target_pitch < (uint32_t)d->w * 4 || d->target_pitch > 65536) return -2;
    if ((d->target & 3) || (d->verts & 3) || (d->tex & 3) || (d->zout & 3)) return -2;
    if (d->zout && ((d->zout_pitch & 3) || d->zout_pitch < (uint32_t)d->w * 4 || d->zout_pitch > 65536)) return -2;
    uint64_t tlen = (uint64_t)d->target_pitch * (d->h - 1) + (uint64_t)d->w * 4;
    uint64_t vlen = (uint64_t)d->ntri * 3 * sizeof(r3d_wvert_t);
    uint64_t xlen = (uint64_t)d->tw * d->th * 4 * d->layers;
    if (!depth_ensure(d->w, d->h)) return -3;

    if (s_ur_owner != pid) {                              // в окне чужая память — снять её
        if (s_ur_owner >= 0) unmap_user();
        s_ur_owner = pid;
    }
    uint32_t tgt = map_user(UR_TARGET, d->target, tlen, 1);
    uint32_t vb = tgt ? map_user(UR_VERTS, d->verts, vlen, 0) : 0;
    uint32_t tex = vb ? map_user(UR_TEX, d->tex, xlen, 0) : 0;
    uint32_t zo = 0;
    if (tex && d->zout) {
        zo = map_user(UR_ZOUT, d->zout, (uint64_t)d->zout_pitch * (d->h - 1) + (uint64_t)d->w * 4, 1);
        if (!zo) tex = 0;
    }
    if (!tgt || !vb || !tex) return -2;
    if (s_ur_dirty) {                                     // записи менялись — сбросить TLB GGTT
        wr(GFX_FLSH_CNTL, 1);
        (void)rd(GFX_FLSH_CNTL);
        s_ur_dirty = 0;
    }
    if (d->flags & IGPU_CLEAR_DEPTH) depth_clear(d->h);

    if (!r3d_world_parts(wbb, wbb_gtt, tgt, d->target_pitch, d->w, d->h, tex, d->tw, d->th, d->layers,
                         s_depth_gtt, s_depth_pitch, vb, d->ntri, zo, d->zout_pitch, parts, np,
                         hsw_ps_threads())) return -2;
    return submit_batch(&s_wpool, wi, wbb_gtt, d->flags, t_start, pid, &d->gpu_us, &d->map_us, &d->gt_mhz, &d->fence);
}

int igpu_user_draw(igpu_draw_t* d, int pid) {
    uint64_t fl;
    __asm__ volatile("pushfq; pop %0; cli" : "=r"(fl) :: "memory");
    int busy = s_gpu_busy;
    if (!busy) { s_gpu_busy = 1; s_gpu_pid = pid; }
    __asm__ volatile("push %0; popfq" :: "r"(fl) : "memory", "cc");
    if (busy) return -16;
    int r = user_draw_locked(d, pid);
    __asm__ volatile("pushfq; pop %0; cli" : "=r"(fl) :: "memory");
    if (s_gpu_pid == pid) { s_gpu_pid = -1; s_gpu_busy = 0; }   // иначе уже убрал igpu_pid_exit
    __asm__ volatile("push %0; popfq" :: "r"(fl) : "memory", "cc");
    return r;
}

// ---- буферы в памяти GPU (op 4 / 5) ----
// Пул GTT_BO записей GGTT ниже окна программ. Буфер — непрерывный кусок пула,
// его страницы — наши (PMM), отображены и в GGTT, и в программу по адресу
// BO_VA_BASE + место в пуле (VMM_FLAG_SHARED: адресное пространство их не
// освобождает и в fork не копирует — это делает только этот код). Каждый
// вызов рисования ссылается на буферы по номеру, и ядро пускает в пачку
// только буферы того, кто рисует
#define BO_MAX      128
#define BO_VA_BASE  0x0000580000000000ULL
typedef struct { int32_t pid; uint32_t first, pages; } bo_t;
static bo_t     s_bo[BO_MAX];
static uint32_t s_bo_pte[GTT_BO];             // записи GGTT пула: по ним и освобождаются страницы

static uint64_t pte_phys(uint32_t pte) { return (uint64_t)(pte & 0xFFFFF000u) | ((uint64_t)(pte & 0x7F0) << 28); }

// Буфер программы pid по номеру; 0 — нет такого или он чужой
static bo_t* bo_get(uint32_t handle, int pid) {
    if (!handle || handle > BO_MAX) return 0;
    bo_t* b = &s_bo[handle - 1];
    return (b->pages && b->pid == pid) ? b : 0;
}
static uint32_t bo_gtt(const bo_t* b) { return (s_bo_base + b->first) << 12; }

// Первое свободное место на pages страниц в пуле или -1
static int bo_find_gap(uint32_t pages) {
    uint32_t best = ~0u;
    for (int c = -1; c < BO_MAX; c++) {
        if (c >= 0 && !s_bo[c].pages) continue;
        uint32_t start = c < 0 ? 0 : s_bo[c].first + s_bo[c].pages;
        if (start >= best || start + pages > GTT_BO) continue;
        int ok = 1;
        for (int j = 0; j < BO_MAX && ok; j++)
            if (s_bo[j].pages && s_bo[j].first < start + pages && start < s_bo[j].first + s_bo[j].pages) ok = 0;
        if (ok) best = start;
    }
    return best == ~0u ? -1 : (int)best;
}

// Страницы [from, to) буфера с места first: в GGTT — пустая страница, из
// программы снять (один сброс TLB рабочих ядер), страницы — в PMM.
// Вызывать, когда GPU их уже не читает
static void bo_release_pages(uint32_t first, uint32_t from, uint32_t to, uint64_t cr3) {
    const uint32_t dp = dummy_pte();
    for (uint32_t k = from; k < to; k++) s_gtt[s_bo_base + first + k] = dp;
    wr(GFX_FLSH_CNTL, 1);
    (void)rd(GFX_FLSH_CNTL);
    if (cr3 && to > from) vmm_unmap_range((uint64_t*)cr3, BO_VA_BASE + (uint64_t)(first + from) * 4096, to - from);
    for (uint32_t k = from; k < to; k++) {
        const uint32_t pte = s_bo_pte[first + k];
        if (pte) pmm_free_page((void*)(uintptr_t)pte_phys(pte));
        s_bo_pte[first + k] = 0;
    }
}

int igpu_bo_create(igpu_bo_t* b, int pid, uint64_t cr3) {
    if (pid <= 0 || !cr3) return -2;
    if (s_gpu_off || !find_device() || !forcewake()) return -1;
    if (!dummy_ensure()) return -3;
    if (!b->size || b->size > (128ULL << 20)) return -2;
    const uint32_t pages = (uint32_t)((b->size + 4095) / 4096);
    int slot = -1;
    for (int i = 0; i < BO_MAX; i++) if (!s_bo[i].pages) { slot = i; break; }
    if (slot < 0) return -3;
    const int first = bo_find_gap(pages);
    if (first < 0) return -3;
    const uint64_t va = BO_VA_BASE + (uint64_t)first * 4096;
    uint32_t done = 0;
    while (done < pages) {
        void* pg = pmm_alloc_page();
        if (!pg) break;
        const uint64_t pa = (uint64_t)(uintptr_t)pg;
        uint64_t* z = (uint64_t*)PHYS_TO_VIRT(pa);
        for (int k = 0; k < 512; k++) z[k] = 0;           // чужие данные программе не отдаём
        if (pa >= (1ULL << 39) || !vmm_map_page((uint64_t*)cr3, va + (uint64_t)done * 4096, pa,
                                                VMM_FLAG_USER | VMM_FLAG_WRITABLE | VMM_FLAG_SHARED)) {
            pmm_free_page(pg);
            break;
        }
        const uint32_t pte = (uint32_t)(pa & 0xFFFFF000u) | (uint32_t)((pa >> 28) & 0x7F0) | 0x4u | 1u;
        s_bo_pte[first + done] = pte;
        s_gtt[s_bo_base + first + done] = pte;
        done++;
    }
    if (done < pages) { bo_release_pages((uint32_t)first, 0, done, cr3); return -3; }
    wr(GFX_FLSH_CNTL, 1);
    (void)rd(GFX_FLSH_CNTL);
    s_bo[slot].pid = pid;
    s_bo[slot].first = (uint32_t)first;
    s_bo[slot].pages = pages;
    b->va = va;
    b->handle = (uint32_t)slot + 1;
    return 0;
}

int64_t igpu_bo_destroy(uint32_t handle, int pid, uint64_t cr3) {
    bo_t* b = bo_get(handle, pid);
    if (!b) return -2;
    // Вызов без ожидания мог ещё читать этот буфер — дождаться GPU
    if (!rcs_wait_idle()) eng_reset(&s_rcs, GRDOM_RENDER);
    const int64_t bytes = (int64_t)b->pages * 4096;
    bo_release_pages(b->first, 0, b->pages, cr3);
    b->pages = 0;
    b->pid = 0;
    return bytes;
}

// ---- кадр с вершинным шейдером (op 6, igpu_vs.h) ----
// Вершины, константы и текстуры — в буферах GPU программы, кадр и глубина
// для процессора — в её обычной памяти (как у op 1). Каждый вызов читается
// из памяти программы один раз и проверяется: свои буферы, вершины и
// константы внутри них, известный режим. Пачку собирает ядро, шейдеры — его
static r3d_vsdraw_t s_vsd[IGPU_MAX_CMDS];        // один вызывающий за раз (s_gpu_busy)

static int user_frame_locked(igpu_frame_t* f, int pid) {
    const uint64_t t_start = tsc();
    int r = gpu_prepare();
    if (r) return r;
    if (f->w < 1 || f->h < 1 || f->w > 4096 || f->h > 4096) return -2;
    if (f->tw < 1 || f->th < 1 || f->tw > 2048 || f->th > 2048) return -2;
    if (f->layers < 1 || f->layers > 2048) return -2;
    if (f->ncmds < 1 || f->ncmds > IGPU_MAX_CMDS) return -2;
    if ((f->target_pitch & 3) || f->target_pitch < (uint32_t)f->w * 4 || f->target_pitch > 65536) return -2;
    if ((f->target & 3) || (f->zout & 3)) return -2;
    if (f->zout && ((f->zout_pitch & 3) || f->zout_pitch < (uint32_t)f->w * 4 || f->zout_pitch > 65536)) return -2;
    const bo_t* tb = bo_get(f->tex, pid);                 // массив текстур — в буфере GPU
    const uint64_t xlen = (uint64_t)f->tw * f->th * 4 * f->layers;
    if (!tb || (f->tex_off & 4095) || (uint64_t)f->tex_off + xlen > (uint64_t)tb->pages * 4096) return -2;
    if (!vmm_user_range_ok(f->cmds, (uint64_t)f->ncmds * sizeof(igpu_cmd_t))) return -2;
    const volatile uint8_t* uc = (const volatile uint8_t*)(uintptr_t)f->cmds;
    for (uint32_t i = 0; i < f->ncmds; i++) {
        igpu_cmd_t c;
        uint8_t* cd = (uint8_t*)&c;
        for (unsigned k = 0; k < sizeof c; k++) cd[k] = uc[i * sizeof c + k];
        const bo_t* vb = bo_get(c.vb, pid);
        const bo_t* cb = bo_get(c.cb, pid);
        if (!vb || !cb || c.mode > R3D_SKYLAST || c.cull > 1 || c.count % 3) return -2;
        const uint64_t nverts = (uint64_t)vb->pages * 4096 / sizeof(r3d_vsvert_t);
        if ((uint64_t)c.first + c.count > nverts) return -2;
        if ((c.cb_off & 31) || (uint64_t)c.cb_off + 128 > (uint64_t)cb->pages * 4096) return -2;
        r3d_vsdraw_t* o = &s_vsd[i];
        o->vb = bo_gtt(vb);
        o->vb_end = o->vb + vb->pages * 4096 - 1;
        o->first = c.first;
        o->count = c.count;
        o->consts = bo_gtt(cb) + c.cb_off;
        o->mode = c.mode;
        o->cull = c.cull;
    }
    const int wi = bbpool_take(&s_vpool);
    if (wi < 0) return wi;
    if (!depth_ensure(f->w, f->h)) return -3;
    if (s_ur_owner != pid) {                              // в окне чужая память — снять её
        if (s_ur_owner >= 0) unmap_user();
        s_ur_owner = pid;
    }
    const uint32_t tgt = map_user(UR_TARGET, f->target, (uint64_t)f->target_pitch * (f->h - 1) + (uint64_t)f->w * 4, 1);
    if (!tgt) return -2;
    uint32_t zo = 0;
    if (f->zout) {
        zo = map_user(UR_ZOUT, f->zout, (uint64_t)f->zout_pitch * (f->h - 1) + (uint64_t)f->w * 4, 1);
        if (!zo) return -2;
    }
    if (s_ur_dirty) {                                     // записи менялись — сбросить TLB GGTT
        wr(GFX_FLSH_CNTL, 1);
        (void)rd(GFX_FLSH_CNTL);
        s_ur_dirty = 0;
    }
    if (f->flags & IGPU_CLEAR_DEPTH) {                    // процессор чистит z, когда GPU его не трогает
        if (!rcs_wait_idle()) return -4;
        depth_clear(f->h);
    }
    const uint32_t start = r3d_vs_batch(s_vpool.bb[wi], s_vpool.gtt[wi], tgt, f->target_pitch, f->w, f->h,
                                        bo_gtt(tb) + f->tex_off, f->tw, f->th, f->layers,
                                        s_depth_gtt, s_depth_pitch, zo, f->zout_pitch,
                                        s_vsd, (int)f->ncmds, hsw_gt(), hsw_ps_threads(), hsw_vs_threads(),
                                        (f->flags & IGPU_FRONT_CW) != 0,
                                        (f->flags & IGPU_NOVS) ? ((f->flags & IGPU_NOCLIP) ? R3D_DIAG_NOVS_NOCLIP : R3D_DIAG_NOVS)
                                        : (f->flags & IGPU_VID_VS) ? ((f->flags & IGPU_NOCLIP) ? R3D_DIAG_VID_NOCLIP : R3D_DIAG_VID)
                                        : (f->flags & IGPU_PASS_VS) ? R3D_DIAG_PASS : R3D_DIAG_NONE);
    if (!start) return -3;                                // вызовы не влезли в пачку
    return submit_batch(&s_vpool, wi, start, f->flags, t_start, pid, &f->gpu_us, &f->map_us, &f->gt_mhz, &f->fence);
}

int igpu_user_frame(igpu_frame_t* f, int pid) {
    uint64_t fl;
    __asm__ volatile("pushfq; pop %0; cli" : "=r"(fl) :: "memory");
    int busy = s_gpu_busy;
    if (!busy) { s_gpu_busy = 1; s_gpu_pid = pid; }
    __asm__ volatile("push %0; popfq" :: "r"(fl) : "memory", "cc");
    if (busy) return -16;
    int r = user_frame_locked(f, pid);
    __asm__ volatile("pushfq; pop %0; cli" : "=r"(fl) :: "memory");
    if (s_gpu_pid == pid) { s_gpu_pid = -1; s_gpu_busy = 0; }
    __asm__ volatile("push %0; popfq" :: "r"(fl) : "memory", "cc");
    return r;
}

// Глубина кадра для программы (op 7, igpu_zread_t в igpu.h). Y-тайл — 4 КБ:
// 8 столбцов по 16 байт, в каждом 32 строки подряд; тайлы — строками по
// pitch. Страницы z-буфера не подряд — физический адрес берётся из его
// записей GTT. GPU пишет глубину через LLC (записи GTT с битом LLC), а
// пачка кончается сбросом кэша глубины, поэтому процессор видит её после
// ожидания GPU
#define ARB_MODE 0x4030
#define TILECTL  0x101000
#define ZREAD_PAGES 4096                                  // z-буфер до 16 МБ (4K-экран)
static int zread_locked(igpu_zread_t* z, int pid) {
    if (!s_rcs.ok || s_rcs.dead || !s_depth_gtt) return -1;
    if (s_ur_owner != pid) return -1;                     // в z-буфере чужой кадр
    const uint32_t pitch = s_depth_pitch, rows = s_depth_pages * 4096 / pitch;
    if (!z->w || !z->h || (uint32_t)z->x + z->w > pitch / 4 || (uint32_t)z->y + z->h > rows) return -2;
    if ((z->out & 3) || (z->pitch & 3) || z->pitch < (uint32_t)z->w * 4 || (uint64_t)z->w * z->h > (4u << 20)) return -2;
    const uint64_t len = (uint64_t)z->pitch * (z->h - 1) + (uint64_t)z->w * 4;
    for (uint64_t p = z->out & ~4095ULL; p < z->out + len; p += 4096)
        if (vmm_user_page_phys(p, 1) == ~0ULL) return -2;
    z->arb = rd(ARB_MODE);
    z->tilectl = rd(TILECTL);
    // Перемешивание включает драйвер (i915: TILECTL_SWZCTL и ARB_MODE_SWIZZLE_IVB);
    // мы его не включаем — значит, оно есть, только если оставила прошивка
    uint32_t swz = z->swz;
    if (swz != 1 && swz != 2) swz = ((z->tilectl & 1) && (z->arb & (1u << 5))) ? 2 : 1;
    z->used = swz;
    if (!rcs_wait_idle()) return -4;
    const uint32_t tpr = pitch / 128;                     // тайлов в строке
    // Записи GTT читаются через MMIO (медленно), а строка прямоугольника
    // задевает новый тайл каждые 32 пикселя — адреса страниц z-буфера
    // запоминаются один раз (z-буфер не переезжает, пока не вырос)
    static uint32_t s_zpte[ZREAD_PAGES];
    static uint32_t s_zpte_gtt, s_zpte_n;
    if (s_depth_pages > ZREAD_PAGES) return -2;
    if (s_zpte_gtt != s_depth_gtt || s_zpte_n != s_depth_pages) {
        for (uint32_t i = 0; i < s_depth_pages; i++) s_zpte[i] = s_gtt[(s_depth_gtt >> 12) + i];
        s_zpte_gtt = s_depth_gtt;
        s_zpte_n = s_depth_pages;
    }
    const uint32_t* gte = s_zpte;
    uint32_t cur_pg = ~0u;
    const uint8_t* pg = 0;
    for (uint32_t r = 0; r < z->h; r++) {
        const uint32_t y = z->y + r;
        float* o = (float*)(uintptr_t)(z->out + (uint64_t)z->pitch * r);
        for (uint32_t c = 0; c < z->w; c++) {
            const uint32_t xb = (z->x + c) * 4;
            uint32_t off = ((y >> 5) * tpr + (xb >> 7)) * 4096 + ((xb & 127) >> 4) * 512 + (y & 31) * 16 + (xb & 15);
            if (swz == 2) off ^= (off >> 3) & 64;
            const uint32_t pn = off >> 12;
            if (pn >= s_zpte_n) return -2;
            if (pn != cur_pg) {
                const uint32_t pte = gte[pn];
                const uint64_t a = (uint64_t)(pte & 0xFFFFF000u) | ((uint64_t)(pte & 0x7F0) << 28);
                pg = (const uint8_t*)PHYS_TO_VIRT(a);
                cur_pg = pn;
            }
            o[c] = *(const volatile float*)(pg + (off & 4095));
        }
    }
    return 0;
}

int igpu_user_zread(igpu_zread_t* z, int pid) {
    uint64_t fl;
    __asm__ volatile("pushfq; pop %0; cli" : "=r"(fl) :: "memory");
    int busy = s_gpu_busy;
    if (!busy) { s_gpu_busy = 1; s_gpu_pid = pid; }
    __asm__ volatile("push %0; popfq" :: "r"(fl) : "memory", "cc");
    if (busy) return -16;
    int r = zread_locked(z, pid);
    __asm__ volatile("pushfq; pop %0; cli" : "=r"(fl) :: "memory");
    if (s_gpu_pid == pid) { s_gpu_pid = -1; s_gpu_busy = 0; }
    __asm__ volatile("push %0; popfq" :: "r"(fl) : "memory", "cc");
    return r;
}

// Дождаться метки fence (вызов рисования с IGPU_ASYNC). Пока ждём, процессор
// отдаём другим (композитор успевает своё) или спит. Ответ: >= 0 — сколько GPU
// выполнял эту пачку (мкс, по его меткам времени), -1 — нет такой метки,
// -4 — GPU завис (3D-движок сброшен). Ждать можно только своё
int64_t igpu_user_wait(uint32_t fence, int ms, int pid) {
    if (!s_rcs.ok || s_rcs.dead || !fence) return -1;
    if (s_ur_owner != pid) return -1;                     // метки другой программы — не наши
    if ((int32_t)(fence - s_rcs.seqno) > 0) return -1;    // такой ещё не было
    if ((int32_t)(s_rcs.seqno - fence) >= TS_SLOTS) return 0;   // давно выполнена, время забыто
    if (ms < 1) ms = 1;
    if (ms > 5000) ms = 5000;
    uint64_t fl;
    __asm__ volatile("pushfq; pop %0; sti" : "=r"(fl) :: "memory");
    // Первые 0.2 мс — опрос (короткая пачка не платит за сон), дальше —
    // сон до следующего тика таймера (до 1 мс): процессор уходит в hlt. Раньше
    // здесь был опрос с sched_yield, и пока GPU рисовал кадр игры (8 мс на
    // 350 МГц), её поток держал целое ядро — 25 % процессора впустую, хотя
    // регулятор частоты как раз экономил ватты. Прерывания от GPU (MI_USER_
    // INTERRUPT) у нас пока нет, поэтому будит таймер
    const uint64_t t0 = tsc(), end = t0 + tpm() * (uint64_t)ms, spin_end = t0 + tpm() / 5;
    int ok = 1;
    while ((int32_t)(s_rcs.hws[HWS_SEQNO] - fence) < 0) {
        uint64_t now = tsc();
        if (now > end) { ok = 0; break; }
        if (now > spin_end) { sched_sleep_ms(1); continue; }
        __asm__ volatile("pause");
    }
    if (!(fl & 0x200)) __asm__ volatile("cli" ::: "memory");
    if (ok) { gpu_account(fence); return (int64_t)ts_us(&s_rcs, fence); }
    // Завис: сбросить 3D-движок — если GPU сейчас не собирает чужую пачку
    __asm__ volatile("pushfq; pop %0; cli" : "=r"(fl) :: "memory");
    int mine = !s_gpu_busy;
    if (mine) { s_gpu_busy = 1; s_gpu_pid = pid; }
    __asm__ volatile("push %0; popfq" :: "r"(fl) : "memory", "cc");
    if (mine) {
        fail("GPU не выполнил пачку — 3D-движок сбрасывается\n");
        eng_dump(&s_rcs);
        int again = ++s_hangs < 3 && eng_reset(&s_rcs, GRDOM_RENDER);
        if (!again) s_gpu_off = 1;
        unmap_user();
        s_gpu_pid = -1;
        s_gpu_busy = 0;
    }
    return -4;
}

// Процесс умер (exit или kill). Если его убили, пока он ждал GPU (ожидание
// идёт с включёнными прерываниями, задачу могли вытеснить), его вызов уже
// не вернётся: дождаться кадра здесь, забрать окно GGTT и освободить GPU —
// иначе флаг «занят» остался бы навсегда, а GGTT смотрела бы на страницы,
// которые сейчас отдаст сборщик
void igpu_pid_exit(int pid, uint64_t cr3) {
    // Здесь задача уже ZOMBIE (или её убивают из чужого вызова), поэтому
    // ждём GPU, не включая прерываний (rcs_wait_idle_ex(0), unmap_user_ex(0))
    if (s_gpu_busy && s_gpu_pid == pid) {
        if (s_rcs.ok && !s_rcs.dead && !eng_wait(&s_rcs, s_rcs.seqno, 2000)) eng_reset(&s_rcs, GRDOM_RENDER);
        unmap_user_ex(0);
        s_gpu_pid = -1;
        s_gpu_busy = 0;
    }
    if (s_ur_owner == pid) unmap_user_ex(0);              // окно ещё смотрит на его страницы
    // Буферы GPU: сначала снять с адресного пространства его рабочие ядра
    // (они могут писать в буферы), дождаться GPU, потом отдать страницы
    int has = 0;
    for (int i = 0; i < BO_MAX; i++) if (s_bo[i].pages && s_bo[i].pid == pid) has = 1;
    if (has) {
        smp_stop_space(cr3);
        if (s_rcs.ok && !s_rcs.dead && !rcs_wait_idle_ex(0)) eng_reset(&s_rcs, GRDOM_RENDER);
        for (int i = 0; i < BO_MAX; i++)
            if (s_bo[i].pages && s_bo[i].pid == pid) {
                bo_release_pages(s_bo[i].first, 0, s_bo[i].pages, cr3);
                s_bo[i].pages = 0;
                s_bo[i].pid = 0;
            }
    }
    for (int i = 0; i < IGPU_STAT_PROCS; i++)
        if (s_gproc[i].pid == pid) { s_gproc[i].pid = 0; s_gproc[i].busy_us = 0; }
}

int igpu_user_present(const igpu_present_t* p, int pid) {
    if (!p || pid <= 0 || !s_bcs.ok || s_bcs.dead) return -1;
    uint32_t dst_gtt = 0;
    if (!display_intel_surf(&dst_gtt)) return -1;
    if (!screen_width || !screen_height || !screen_pitch || screen_pitch > 65535) return -1;
    if (p->src_pitch == 0 || p->src_pitch > 65535 || p->w <= 0 || p->h <= 0) return -2;
    if (p->x < 0 || p->y < 0 || p->x + p->w > (int)screen_width || p->y + p->h > (int)screen_height) return -2;

    bo_t* bo = bo_get(p->handle, pid);
    if (!bo) return -2;
    uint64_t need = (uint64_t)(uint32_t)(p->y + p->h) * (uint64_t)p->src_pitch;
    if (need > (uint64_t)bo->pages * 4096ULL) return -2;

    __asm__ volatile("sfence" ::: "memory");
    uint32_t seq = igpu_copy(dst_gtt, screen_pitch, p->x, p->y,
                             bo_gtt(bo), p->src_pitch, p->x, p->y, p->w, p->h);
    if (!seq) return -4;
    if (!eng_wait(&s_bcs, seq, 50)) { s_bcs.dead = 1; return -4; }
    extern uint32_t g_lfb_gen;
    g_lfb_gen++;
    return 0;
}

void igpu_command(const char* a) {
    while (*a == ' ') a++;
    if (!a[0]) {
        if (!find_device()) return;
        say("Встроенная графика Intel, BLT: ");
        if (s_bcs.dead) fail("выключен после зависания\n");
        else kputs(s_bcs.ok ? "работает\n" : "не запущен (gpu init)\n", s_bcs.ok ? 0x55FF55 : 0xFFFF55);
        say("3D: ");
        if (s_rcs.dead) fail("выключен после зависания\n");
        else kputs(s_rcs.ok ? "работает\n" : "не запущен (gpu 3d)\n", s_rcs.ok ? 0x55FF55 : 0xFFFF55);
        if (forcewake()) { print_freq(); if (s_bcs.ok) eng_dump(&s_bcs); if (s_rcs.ok) eng_dump(&s_rcs); }
        say("Команды: gpu init | gpu test | gpu bench | gpu screen | gpu 3d | gpu tex [dbg] [lin] | gpu freq max|min|<МГц> | gpu reset\n");
        return;
    }
    if (a[0] == 'i') { if (igpu_init()) kputs("BLT запущен\n", 0x55FF55); return; }
    if (a[0] == 't' && a[1] == 'e' && a[2] == 's') { run_test(); return; }
    if (a[0] == 'b') { run_bench(); return; }
    if (a[0] == '3') { run_3d(); return; }
    if (a[0] == 't' && a[1] == 'e' && a[2] == 'x') {      // gpu tex [dbg]
        const char* p = a;
        while (*p && *p != ' ') p++;
        while (*p == ' ') p++;
        int fl = 0;                                       // gpu tex [dbg] [lin]
        while (*p) {
            if (p[0] == 'd') fl |= R3D_DEBUG;
            if (p[0] == 'l') fl |= R3D_LINEAR;
            while (*p && *p != ' ') p++;
            while (*p == ' ') p++;
        }
        run_tex(fl);
        return;
    }
    if (a[0] == 's') { run_screen(); return; }
    if (a[0] == 'f') {                                    // gpu freq ...
        if (!find_device() || !forcewake()) return;
        const char* p = a;
        while (*p && *p != ' ') p++;
        while (*p == ' ') p++;
        uint32_t cap = rd(RP_STATE_CAP), mhz = 0;
        if (p[0] == 'a') {                                // gpu freq auto — снова по нагрузке
            s_gov = 1;
            say("Частота GPU — по нагрузке\n");
            print_freq();
            return;
        }
        if (p[0] == 'm' && p[1] == 'a') mhz = (cap & 0xFF) * 50;
        else if (p[0] == 'm' && p[1] == 'i') mhz = ((cap >> 16) & 0xFF) * 50;
        else while (*p >= '0' && *p <= '9') mhz = mhz * 10 + (uint32_t)(*p++ - '0');
        if (mhz) {
            uint32_t r = mhz / 50, lo = (cap >> 16) & 0xFF, hi = cap & 0xFF;
            if (r < lo) r = lo;
            if (r > hi) r = hi;
            s_gov = 0;                                    // задали руками — регулятор не трогает
            wr(RPNSWREQ, r << 24);
            s_ratio = r;
            uint64_t end = tsc() + tpm() * 20;
            while (tsc() < end) {}
        }
        print_freq();
        return;
    }
    if (a[0] == 'r') {                                    // gpu reset — сброс одного BLT
        if (!find_device()) return;
        wr(GDRST, GRDOM_BLT);
        if (!wait_reg(GDRST, GRDOM_BLT, 0, 500)) { fail("Сброс BLT не завершился\n"); return; }
        s_bcs.ok = 0;
        s_bcs.dead = 0;
        say("BLT сброшен\n");
        if (igpu_init()) kputs("BLT снова запущен\n", 0x55FF55);
        return;
    }
    fail("Не знаю такой подкоманды gpu\n");
}
