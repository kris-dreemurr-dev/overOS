#include <stdint.h>
#include "display.h"
#include "../memory/vmm.h"
#include "../memory/pmm.h"

extern uint32_t pci_config_read(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset);
extern void outw(uint16_t port, uint16_t val);
extern uint16_t inw(uint16_t port);
extern uint64_t g_tsc_per_ms;

extern uint64_t* vmm_get_kernel_pml4_phys(void);
extern void kputs(const char* str, uint32_t color);

static inline void outl(uint16_t port, uint32_t val) {
    __asm__ __volatile__("outl %0, %1" : : "a"(val), "Nd"(port));
}

static inline uint32_t inl(uint16_t port) {
    uint32_t ret;
    __asm__ __volatile__("inl %1, %0" : "=a"(ret) : "Nd"(port));
    return ret;
}

// Кэшированный указатель на регистр подсветки
static volatile uint32_t* s_backlight_ctl = 0;
static uint32_t s_max_pwm = 0;

void intel_set_backlight(int percent, int silent) {
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;

    // Инициализация при первом вызове
    if (!s_backlight_ctl) {
        // Только встроенная графика Intel: в слоте 00:02.0 бывает и чужая
        // карта (у QEMU там Bochs VGA, и BAR0 — это сам кадр), а писать в
        // чужие регистры наугад нельзя
        if ((pci_config_read(0, 2, 0, 0) & 0xFFFF) != 0x8086 ||
            (pci_config_read(0, 2, 0, 0x08) >> 24) != 0x03) {
            if (!silent) kputs("[-] No Intel integrated graphics.\n", 0xFF5555);
            return;
        }
        uint32_t address = (1U << 31) | (0 << 16) | (2 << 11) | (0 << 8) | 0x10;
        outl(0xCF8, address);
        uint32_t bar0 = inl(0xCFC);

        if (bar0 == 0 || bar0 == 0xFFFFFFFF) {
            if (!silent) kputs("[-] Intel GPU MMIO BAR0 not found!\n", 0xFF5555);
            return;
        }

        uint32_t mmio_base = bar0 & 0xFFFFFFF0;
        uintptr_t reg_phys = mmio_base + 0x48254;

        // Маппим 4 КБ страницу регистра
        uintptr_t page = reg_phys & ~0xFFFULL;
        vmm_map_page(vmm_get_kernel_pml4_phys(), page, page, VMM_FLAG_PRESENT | VMM_FLAG_WRITABLE | (1 << 4));

        s_backlight_ctl = (volatile uint32_t*)reg_phys;
        s_max_pwm = (*s_backlight_ctl >> 16) & 0xFFFF;
        if (s_max_pwm == 0) s_max_pwm = 300;
    }

    // Мгновенная запись нового уровня без задержек шины
    // 0..100% ложатся на [min_pwm .. max]: 0% — самая тусклая подсветка, но не чёрный экран (как в KDE)
    uint32_t min_pwm = s_max_pwm / 50;
    if (min_pwm == 0) min_pwm = 1;
    uint32_t target_val = min_pwm + ((s_max_pwm - min_pwm) * (uint32_t)percent) / 100;
    *s_backlight_ctl = (s_max_pwm << 16) | target_val;

    if (silent == 0) {
        kputs("[+] Display backlight adjusted successfully.\n", 0x55FF55);
    }
}

// =============================================================================
// Смена разрешения на лету.
//
// VBE умеет менять режим только из реального режима процессора, то есть в
// загрузчике. Поэтому после загрузки режим меняет драйвер того, кто реально
// выводит кадр:
//   * Bochs/QEMU/VirtualBox — у их видеокарты есть регистры DISPI (порты
//     0x1CE/0x1CF): размер и глубина цвета пишутся прямо, кадр остаётся там же;
//   * Intel Haswell/Broadwell — панель ноутбука работает только в родном
//     режиме, остальное растягивает panel fitter. Тайминги, PLL и eDP-линию,
//     которые настроил BIOS, не трогаем вовсе: меняется только размер
//     источника pipe (PIPESRC), окно масштабирования и строка плоскости —
//     так i915 в Linux делает «fastset».
// Новый режим не больше загрузочного: под него выделены буферы консолей и
// отображение кадра, а панель всё равно не покажет больше своих точек.
// =============================================================================

static int      s_kind = DISP_NONE;
static uint16_t s_max_w, s_max_h, s_panel_w, s_panel_h;
static volatile uint32_t* s_gm;               // MMIO Intel
static uint32_t s_pipe;                       // 0 A, 1 B, 2 C
static uint32_t s_surf;                       // адрес кадра в GTT (не меняем)

int display_kind(void) { return s_kind; }

// Адрес загрузочного кадра в GGTT (для движка BLT, igpu.c); 0 — экран не Intel
int display_intel_surf(uint32_t* gtt) {
    if (s_kind != DISP_INTEL) return 0;
    *gtt = s_surf;
    return 1;
}
const char* display_kind_name(void) {
    return s_kind == DISP_INTEL ? "Intel" : s_kind == DISP_BOCHS ? "Bochs" : "VBE";
}
void display_limits(uint16_t* mw, uint16_t* mh, uint16_t* pw, uint16_t* ph) {
    if (mw) *mw = s_max_w;
    if (mh) *mh = s_max_h;
    if (pw) *pw = s_panel_w;
    if (ph) *ph = s_panel_h;
}

// ---- Bochs DISPI ----
#define VBE_DISPI_IOPORT_INDEX 0x01CE
#define VBE_DISPI_IOPORT_DATA  0x01CF
static void dispi_w(uint16_t idx, uint16_t v) { outw(VBE_DISPI_IOPORT_INDEX, idx); outw(VBE_DISPI_IOPORT_DATA, v); }
static uint16_t dispi_r(uint16_t idx) { outw(VBE_DISPI_IOPORT_INDEX, idx); return inw(VBE_DISPI_IOPORT_DATA); }

static int bochs_probe(uint32_t lfb_phys) {
    for (int dev = 0; dev < 32; dev++) {
        uint32_t id = pci_config_read(0, (uint8_t)dev, 0, 0);
        if (id != 0x11111234u && id != 0xBEEF80EEu) continue;     // QEMU stdvga / VirtualBox
        uint32_t bar = pci_config_read(0, (uint8_t)dev, 0, 0x10) & ~0xFu;
        if (bar != lfb_phys) continue;                           // кадр не её
        uint16_t ver = dispi_r(0);
        if (ver < 0xB0C2 || ver > 0xB0CF) return 0;              // 32 бита — с версии 2
        return 1;
    }
    return 0;
}

static int bochs_set(int w, int h, int* pitch) {
    dispi_w(4, 0);                       // ENABLE = 0
    dispi_w(1, (uint16_t)w);             // XRES
    dispi_w(2, (uint16_t)h);             // YRES
    dispi_w(3, 32);                      // BPP
    dispi_w(6, (uint16_t)w);             // VIRT_WIDTH: строка без запаса
    dispi_w(8, 0);                       // X_OFFSET
    dispi_w(9, 0);                       // Y_OFFSET
    dispi_w(4, 0x01 | 0x40 | 0x80);      // ENABLED | LFB | NOCLEARMEM
    if (dispi_r(1) != w || dispi_r(2) != h) return -3;
    *pitch = w * 4;
    return 0;
}

// ---- Intel Haswell/Broadwell ----
// Регистры (PRM vol. 2c / i915): у pipe B и C смещение +0x1000/+0x2000,
// у panel fitter — +0x800/+0x1000
#define IG_PIPEDSL(p)    (0x70000 + (p) * 0x1000)
#define IG_PIPESRC(p)    (0x6001C + (p) * 0x1000)
#define IG_DSPCNTR(p)    (0x70180 + (p) * 0x1000)
#define IG_DSPLINOFF(p)  (0x70184 + (p) * 0x1000)
#define IG_DSPSTRIDE(p)  (0x70188 + (p) * 0x1000)
#define IG_DSPSURF(p)    (0x7019C + (p) * 0x1000)
#define IG_DSPTILEOFF(p) (0x701A4 + (p) * 0x1000)
#define IG_PF_CTL(p)     (0x68080 + (p) * 0x800)
#define IG_PF_WIN_POS(p) (0x68070 + (p) * 0x800)
#define IG_PF_WIN_SZ(p)  (0x68074 + (p) * 0x800)
#define IG_TRANS_DDI(t)  ((t) == 3 ? 0x6F400 : 0x60400 + (t) * 0x1000)
#define IG_HTOTAL(t)     ((t) == 3 ? 0x6F000 : 0x60000 + (t) * 0x1000)
#define IG_VTOTAL(t)     ((t) == 3 ? 0x6F00C : 0x6000C + (t) * 0x1000)
#define IG_PIPECONF(t)   ((t) == 3 ? 0x7F008 : 0x70008 + (t) * 0x1000)

static inline uint32_t ig_r(uint32_t off) { return s_gm[off / 4]; }
static inline void ig_w(uint32_t off, uint32_t v) { s_gm[off / 4] = v; }

static int intel_probe(uint32_t lfb_phys, int w, int h, int pitch) {
    uint32_t id = pci_config_read(0, 2, 0, 0);
    if ((id & 0xFFFF) != 0x8086 || (pci_config_read(0, 2, 0, 0x08) >> 24) != 0x03) return 0;
    uint8_t gen = (uint8_t)(id >> 24);                      // старший байт device id
    if (gen != 0x04 && gen != 0x0A && gen != 0x0D && gen != 0x16) return 0;
    if (!(pci_config_read(0, 2, 0, 0x04) & 2)) return 0;
    uint32_t b0 = pci_config_read(0, 2, 0, 0x10);
    if ((b0 & 6) == 4 && pci_config_read(0, 2, 0, 0x14)) return 0;   // выше 4 ГБ — не дотянемся
    uint32_t b2 = pci_config_read(0, 2, 0, 0x18) & ~0xFu;
    if ((pci_config_read(0, 2, 0, 0x18) & 6) == 4 && pci_config_read(0, 2, 0, 0x1C)) return 0;
    s_gm = (volatile uint32_t*)(uintptr_t)(b0 & ~0xFu);    // тождественное отображение < 4 ГБ
    if (!s_gm || lfb_phys < b2) return 0;
    // Какая плоскость показывает загрузочный кадр: линейный XRGB8888,
    // тот же адрес в GTT, та же строка и тот же размер источника
    for (uint32_t p = 0; p < 3; p++) {
        uint32_t ctl = ig_r(IG_DSPCNTR(p));
        if (!(ctl & 0x80000000u)) continue;
        if (((ctl >> 26) & 0xF) != 6 || (ctl & 0x400)) continue;
        if (ig_r(IG_DSPSURF(p)) != lfb_phys - b2) continue;
        if (ig_r(IG_DSPSTRIDE(p)) != (uint32_t)pitch) continue;
        uint32_t src = ig_r(IG_PIPESRC(p));
        if ((int)(src >> 16) + 1 != w || (int)(src & 0xFFFF) + 1 != h) continue;
        // Транскодер этого pipe: eDP (если взял его) или одноимённый
        int t = -1;
        uint32_t edp = ig_r(IG_TRANS_DDI(3));
        if (edp & 0x80000000u) {
            uint32_t in = (edp >> 12) & 7;                 // 0/4 — A, 5 — B, 6 — C
            uint32_t ep = in == 5 ? 1 : in == 6 ? 2 : 0;
            if (ep == p) t = 3;
        }
        if (t < 0 && (ig_r(IG_TRANS_DDI(p)) & 0x80000000u)) t = (int)p;
        if (t < 0 || !(ig_r(IG_PIPECONF(t)) & 0x40000000u)) continue;   // pipe не работает
        uint32_t ht = ig_r(IG_HTOTAL(t)), vt = ig_r(IG_VTOTAL(t));
        s_panel_w = (uint16_t)((ht & 0xFFFF) + 1);
        s_panel_h = (uint16_t)((vt & 0xFFFF) + 1);
        // Без panel fitter источник обязан совпадать с таймингами: его
        // включение на внешнем мониторе — уже не «fastset», туда не лезем
        if (!(ig_r(IG_PF_CTL(p)) & 0x80000000u) && t != 3) return 0;
        s_pipe = p;
        s_surf = lfb_phys - b2;
        return 1;
    }
    return 0;
}

// Подождать начала кадра, чтобы все записи легли в один и тот же кадр:
// PIPESRC, окно масштабирования и плоскость защёлкиваются по кадровому гасящему
static void intel_wait_top(void) {
    uint64_t t0, now, lim = g_tsc_per_ms ? g_tsc_per_ms * 40 : 100000000ULL;
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    t0 = ((uint64_t)hi << 32) | lo;
    uint32_t prev = ig_r(IG_PIPEDSL(s_pipe)) & 0x1FFF;
    for (;;) {
        uint32_t line = ig_r(IG_PIPEDSL(s_pipe)) & 0x1FFF;
        if (line < prev) return;                           // строка вернулась к началу
        prev = line;
        __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
        now = ((uint64_t)hi << 32) | lo;
        if (now - t0 > lim) return;
    }
}

static int intel_set(int w, int h, int* pitch) {
    uint32_t p = s_pipe, stride = ((uint32_t)w * 4 + 63) & ~63u;
    // Окно масштабирования с сохранением пропорций: 1024x768 на 16:9 —
    // полосы по бокам, а не растянутая картинка
    uint32_t pw = s_panel_w, ph = s_panel_h, ww, wh;
    if ((uint64_t)w * ph > (uint64_t)h * pw) { ww = pw; wh = (uint32_t)((uint64_t)h * pw / (uint32_t)w); }
    else                                     { wh = ph; ww = (uint32_t)((uint64_t)w * ph / (uint32_t)h); }
    ww &= ~1u; wh &= ~1u;
    uint32_t wx = (pw - ww) / 2, wy = (ph - wh) / 2;
    uint32_t pf = ig_r(IG_PF_CTL(p));
    if (!(pf & 0x80000000u)) pf = 0x80000000u | (1u << 23) | (p << 29);   // вкл, фильтр 3x3, pipe

    uint64_t fl;
    __asm__ volatile("pushfq; pop %0; cli" : "=r"(fl) :: "memory");
    intel_wait_top();
    ig_w(IG_PF_CTL(p), pf);
    ig_w(IG_PF_WIN_POS(p), (wx << 16) | wy);
    ig_w(IG_PF_WIN_SZ(p), (ww << 16) | wh);                 // запись размера взводит fitter
    ig_w(IG_PIPESRC(p), ((uint32_t)(w - 1) << 16) | (uint32_t)(h - 1));
    ig_w(IG_DSPSTRIDE(p), stride);
    ig_w(IG_DSPLINOFF(p), 0);
    ig_w(IG_DSPTILEOFF(p), 0);
    ig_w(IG_DSPSURF(p), s_surf);                            // запись адреса взводит плоскость
    __asm__ volatile("push %0; popfq" :: "r"(fl) : "memory", "cc");

    uint32_t src = ig_r(IG_PIPESRC(p));
    if (src != (((uint32_t)(w - 1) << 16) | (uint32_t)(h - 1))) return -3;
    *pitch = (int)stride;
    return 0;
}

// ---- аппаратный курсор Intel ----
// Плоскость курсора pipe: CURCNTR (режим 0x27 — 64x64 ARGB), CURBASE (адрес
// картинки в GTT; запись в него взводит обновление и CURCNTR, и CURPOS),
// CURPOS (знак+модуль по каждой оси, в координатах источника pipe — то есть
// прямо в наших экранных точках, масштабирование fitter'а делает железо).
// Картинка — 16 КБ наших страниц, отображённых в самый конец GTT: прошивка
// кладёт свои кадры в начало окна, конец свободен. Дисплей читает память в
// обход кеша процессора, поэтому после записи картинки — clflush.
#define IG_CURCNTR(p)   (0x70080 + (p) * 0x1000)
#define IG_CURBASE(p)   (0x70084 + (p) * 0x1000)
#define IG_CURPOS(p)    (0x70088 + (p) * 0x1000)
#define CUR_MODE_64ARGB 0x27
#define GFX_FLSH_CNTL   0x101008

static int      s_cur_ok;                 // плоскость готова (картинка в GTT)
static int      s_cur_allowed = 1;        // hwcursor off — выключено руками
static uint32_t* s_cur_img;               // 64x64, через прямое окно
static uint32_t s_cur_gtt;                // адрес картинки в GTT
static int      s_cur_hx, s_cur_hy, s_cur_on, s_cur_pid = -1, s_cur_tty = -1;
static int      s_cur_shown;              // что сейчас записано в CURCNTR
static int      s_cur_x, s_cur_y;
extern int tty_get_active_id(void);

static int intel_cursor_init(void) {
    uint16_t gmch = (uint16_t)pci_config_read(0, 2, 0, 0x50);
    uint32_t ggms = (gmch >> 8) & 3;                       // GTT: 1 или 2 МБ записей
    if (!ggms || (uint8_t)(pci_config_read(0, 2, 0, 0) >> 24) == 0x16) return 0;   // у Broadwell 8-байтные записи
    uint32_t entries = (ggms << 20) / 4;
    void* phys = pmm_alloc_pages(4);                       // 16 КБ подряд, ниже 4 ГБ
    if (!phys) return 0;
    uint64_t pa = (uint64_t)(uintptr_t)phys;
    s_cur_img = (uint32_t*)PHYS_TO_VIRT(pa);
    for (int i = 0; i < 64 * 64; i++) s_cur_img[i] = 0;
    volatile uint32_t* gtt = s_gm + 0x200000 / 4;           // GTT — вторая половина BAR0
    uint32_t idx = entries - 16;                           // последние 64 КБ окна
    for (uint32_t i = 0; i < 4; i++) {
        uint64_t a = pa + i * 4096;
        // Haswell: биты 31:12 — адрес[31:12], 11:4 — адрес[39:32], бит 0 — есть;
        // биты кеширования 0 — без кеша (дисплею всё равно, он кеш не читает)
        gtt[idx + i] = (uint32_t)(a & 0xFFFFF000u) | (uint32_t)((a >> 28) & 0xFF0) | 1u;
    }
    (void)gtt[idx + 3];                                    // дождаться записи
    ig_w(GFX_FLSH_CNTL, 1);                                // сбросить TLB GTT
    (void)ig_r(GFX_FLSH_CNTL);
    if ((gtt[idx] & 0xFFFFF000u) != (uint32_t)(pa & 0xFFFFF000u)) return 0;
    s_cur_gtt = idx << 12;
    // Водяной знак плоскости курсора (WM0_PIPE, биты 7:0 — в строках кеша по
    // 64 байта): прошивка курсор не включала и могла оставить 0 — тогда
    // дисплей не успевает подкачать картинку и курсор мерцает. 16 — с запасом
    // (у Haswell предел 255), остальные поля не трогаем
    uint32_t wm = ig_r(0x45100 + s_pipe * 4);
    if (!(wm & 0xFF)) ig_w(0x45100 + s_pipe * 4, wm | 16);
    return 1;
}

static void cur_flush(void) {
    for (int i = 0; i < 64 * 64 * 4; i += 64)
        __asm__ volatile("clflush (%0)" :: "r"((uint8_t*)s_cur_img + i) : "memory");
    __asm__ volatile("mfence" ::: "memory");
}

static void cur_write_pos(void) {
    int x = s_cur_x - s_cur_hx, y = s_cur_y - s_cur_hy;
    uint32_t pos = 0;
    if (x < 0) pos |= 0x8000u | (uint32_t)(-x & 0xFFF); else pos |= (uint32_t)(x & 0xFFF);
    if (y < 0) pos |= 0x80000000u | ((uint32_t)(-y & 0xFFF) << 16); else pos |= (uint32_t)(y & 0xFFF) << 16;
    ig_w(IG_CURPOS(s_pipe), pos);
    ig_w(IG_CURBASE(s_pipe), s_cur_gtt);                   // взводит обновление
}

// Включить/выключить плоскость по текущему состоянию
static void cur_apply(void) {
    if (!s_cur_ok) return;
    int vis = s_cur_allowed && s_cur_on && s_cur_pid >= 0 && tty_get_active_id() == s_cur_tty;
    uint64_t fl;
    __asm__ volatile("pushfq; pop %0; cli" : "=r"(fl) :: "memory");
    if (vis != s_cur_shown) {
        ig_w(IG_CURCNTR(s_pipe), vis ? CUR_MODE_64ARGB : 0);
        s_cur_shown = vis;
    }
    cur_write_pos();
    __asm__ volatile("push %0; popfq" :: "r"(fl) : "memory", "cc");
}

int display_cursor_available(void) { return s_cur_ok && s_cur_allowed; }
int display_cursor_enabled(void) { return s_cur_allowed; }

int display_cursor_set_image(const uint32_t* argb, int hx, int hy, int pid, int tty) {
    if (!s_cur_ok || !s_cur_allowed) return -1;
    for (int i = 0; i < 64 * 64; i++) s_cur_img[i] = argb[i];
    cur_flush();
    s_cur_hx = hx & 63;
    s_cur_hy = hy & 63;
    s_cur_pid = pid;
    s_cur_tty = tty;
    cur_apply();
    return 0;
}

void display_cursor_show(int on) { s_cur_on = on; cur_apply(); }

void display_cursor_moved(int x, int y) {
    s_cur_x = x;
    s_cur_y = y;
    if (s_cur_shown) cur_write_pos();
}

void display_cursor_refresh(void) { cur_apply(); }

void display_cursor_pid_exit(int pid) {
    if (pid != s_cur_pid) return;
    s_cur_pid = -1;
    cur_apply();
}

void display_cursor_enable(int on) {
    s_cur_allowed = on;
    cur_apply();
}

int display_init(uint32_t lfb_phys, int w, int h, int pitch) {
    s_kind = DISP_NONE;
    s_max_w = (uint16_t)w;
    s_max_h = (uint16_t)h;
    s_panel_w = (uint16_t)w;
    s_panel_h = (uint16_t)h;
    if (intel_probe(lfb_phys, w, h, pitch)) s_kind = DISP_INTEL;
    else if (bochs_probe(lfb_phys)) s_kind = DISP_BOCHS;
    if (s_kind == DISP_INTEL) {                 // больше панели всё равно не показать
        if (s_max_w > s_panel_w) s_max_w = s_panel_w;
        if (s_max_h > s_panel_h) s_max_h = s_panel_h;
        // Плоскость курсора должна быть выключена: её мог оставить BIOS
        if (!(ig_r(IG_CURCNTR(s_pipe)) & 0x27)) s_cur_ok = intel_cursor_init();
    }
    return s_kind;
}

int display_hw_set(int w, int h, int* pitch) {
    if (s_kind == DISP_NONE) return -1;
    if (w < 640 || h < 480 || w > s_max_w || h > s_max_h || (w & 7) || (h & 1)) return -2;
    return s_kind == DISP_INTEL ? intel_set(w, h, pitch) : bochs_set(w, h, pitch);
}
