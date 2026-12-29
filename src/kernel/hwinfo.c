// hwinfo.c — сведения о железе для программ (сисколл 144).
//
// Раньше это были три модуля ядра (cpu.sys, gpu.sys, hwinfo.sys), которые
// печатали в консоль строки, написанные под один ноутбук ("GeForce 840M",
// "Haswell-U" — что бы ни стояло на самом деле). Теперь ядро только достаёт
// сырые данные, до которых Ring 3 не дотянуться: таблицу SMBIOS из памяти
// прошивки, конфигурацию PCI через порты 0xCF8/0xCFC, MSR и регистры
// видеокарты. Разбирает и называет всё это программа (overInfo), как
// dmidecode и lspci в Linux разбирают /sys/firmware/dmi и /sys/bus/pci.

#include "hwinfo.h"
#include "cpu.h"
#include "../memory/vmm.h"

extern uint32_t pci_config_read(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset);

static void hw_copy(void* d, const void* s, uint32_t n) {
    uint8_t* dd = (uint8_t*)d;
    const uint8_t* ss = (const uint8_t*)s;
    for (uint32_t i = 0; i < n; i++) dd[i] = ss[i];
}

// Физический адрес -> указатель ядра. Ниже 4 ГБ — тождественное отображение
// (оно есть в каждом адресном пространстве, только для ядра); выше — прямое.
static const uint8_t* phys_ptr(uint64_t p, uint64_t len) {
    if (p + len <= 0x100000000ULL) return (const uint8_t*)(uintptr_t)p;
    if (p + len <= vmm_dmap_limit()) return (const uint8_t*)PHYS_TO_VIRT(p);
    return 0;
}

// ------------------------------------------------------------------ SMBIOS
static int sum_ok(const uint8_t* p, int n) {
    uint8_t s = 0;
    for (int i = 0; i < n; i++) s += p[i];
    return s == 0;
}

// Серийные номера — только root, как /sys/firmware/dmi в Linux: в копии для
// обычного пользователя их строки забиваются звёздочками (длина та же,
// разбор таблицы не меняется)
static void hide_string(uint8_t* st, uint32_t left, int idx) {
    if (idx <= 0) return;
    uint8_t* s = st + st[1];                       // строки — сразу за форматированной частью
    uint8_t* end = st + left;
    for (int k = 1; k < idx && s < end; k++) { while (s < end && *s) s++; s++; }
    while (s < end && *s) *s++ = '*';
}

static void hide_serials(uint8_t* t, uint32_t len) {
    uint32_t off = 0;
    while (off + 4 <= len) {
        uint8_t* st = t + off;
        uint8_t type = st[0], fl = st[1];
        if (fl < 4 || off + fl > len) break;
        uint32_t left = len - off;
        if ((type == 1 || type == 2 || type == 3) && fl > 7) hide_string(st, left, st[7]);
        if (type == 1 && fl > 0x18) {              // UUID — тоже личное
            for (int i = 8; i < 0x18; i++) st[i] = 0;
        }
        if (type == 4 && fl > 0x20) { hide_string(st, left, st[0x20]); hide_string(st, left, st[0x21]); }
        if (type == 17 && fl > 0x18) { hide_string(st, left, st[0x18]); hide_string(st, left, st[0x19]); }
        if (type == 127) break;
        // конец строк — два нуля подряд
        uint32_t p = off + fl;
        while (p + 1 < len && !(t[p] == 0 && t[p + 1] == 0)) p++;
        off = p + 2;
    }
}

static int query_smbios(uint8_t* out, uint32_t size, int is_root) {
    if (size < sizeof(hw_smbios_hdr_t)) return -1;
    const uint8_t* rom = phys_ptr(0xF0000, 0x10000);
    hw_smbios_hdr_t h = { 0 };
    uint64_t taddr = 0;
    // Сначала 64-битная точка входа (_SM3_, SMBIOS 3.x), потом старая (_SM_)
    for (int pass = 0; pass < 2 && !taddr; pass++) {
        for (uint32_t off = 0; off + 32 <= 0x10000; off += 16) {
            const uint8_t* e = rom + off;
            if (pass == 0 && e[0] == '_' && e[1] == 'S' && e[2] == 'M' && e[3] == '3' && e[4] == '_') {
                if (e[6] < 0x18 || !sum_ok(e, e[6])) continue;
                h.major = e[7]; h.minor = e[8]; h.docrev = e[9]; h.is64 = 1;
                h.len = *(const uint32_t*)(e + 0x0C);
                taddr = *(const uint64_t*)(e + 0x10);
                break;
            }
            if (pass == 1 && e[0] == '_' && e[1] == 'S' && e[2] == 'M' && e[3] == '_') {
                if (e[5] < 0x1F || !sum_ok(e, e[5])) continue;
                h.major = e[6]; h.minor = e[7];
                h.len = *(const uint16_t*)(e + 0x16);
                taddr = *(const uint32_t*)(e + 0x18);
                h.count = *(const uint16_t*)(e + 0x1C);
                break;
            }
        }
    }
    if (!taddr || !h.len || h.len > 0x100000) return -1;
    const uint8_t* t = phys_ptr(taddr, h.len);
    if (!t) return -1;
    h.addr = (uint32_t)taddr;
    uint32_t n = h.len;
    if (n > size - sizeof h) n = size - (uint32_t)sizeof h;
    h.len = n;
    hw_copy(out, &h, sizeof h);
    hw_copy(out + sizeof h, t, n);
    if (!is_root) hide_serials(out + sizeof h, n);
    return (int)(sizeof h + n);
}

// --------------------------------------------------------------------- PCI
static uint16_t cfg16(int b, int d, int f, int off) {
    return (uint16_t)(pci_config_read((uint8_t)b, (uint8_t)d, (uint8_t)f, (uint8_t)(off & 0xFC)) >> ((off & 2) * 8));
}

static void pcie_link(hw_pci_dev_t* o) {
    if (!(o->status & (1u << 4))) return;          // списка возможностей нет
    int cap = pci_config_read(o->bus, o->dev, o->fn, 0x34) & 0xFC;
    for (int guard = 0; cap >= 0x40 && guard < 48; guard++) {
        uint32_t v = pci_config_read(o->bus, o->dev, o->fn, (uint8_t)cap);
        if ((v & 0xFF) == 0x10) {                  // PCI Express
            uint32_t lcap = pci_config_read(o->bus, o->dev, o->fn, (uint8_t)(cap + 0x0C));
            uint16_t lst = cfg16(o->bus, o->dev, o->fn, cap + 0x12);
            o->link_max_gen = (uint8_t)(lcap & 0xF);
            o->link_max_width = (uint8_t)((lcap >> 4) & 0x3F);
            o->link_gen = (uint8_t)(lst & 0xF);
            o->link_width = (uint8_t)((lst >> 4) & 0x3F);
            return;
        }
        cap = (int)((v >> 8) & 0xFC);
    }
}

static int query_pci(hw_pci_dev_t* out, uint32_t size) {
    uint32_t max = size / sizeof(hw_pci_dev_t), n = 0;
    for (int b = 0; b < 256; b++)
        for (int d = 0; d < 32; d++) {
            uint32_t id0 = pci_config_read((uint8_t)b, (uint8_t)d, 0, 0);
            if ((id0 & 0xFFFF) == 0xFFFF || (id0 & 0xFFFF) == 0) continue;
            int multi = (pci_config_read((uint8_t)b, (uint8_t)d, 0, 0x0C) >> 16) & 0x80;
            for (int f = 0; f < (multi ? 8 : 1); f++) {
                uint32_t id = f ? pci_config_read((uint8_t)b, (uint8_t)d, (uint8_t)f, 0) : id0;
                if ((id & 0xFFFF) == 0xFFFF || (id & 0xFFFF) == 0) continue;
                if (n >= max) return (int)(n * sizeof(hw_pci_dev_t));
                hw_pci_dev_t o;
                uint8_t* z = (uint8_t*)&o;
                for (uint32_t i = 0; i < sizeof o; i++) z[i] = 0;
                o.bus = (uint8_t)b; o.dev = (uint8_t)d; o.fn = (uint8_t)f;
                o.vendor = (uint16_t)id; o.device = (uint16_t)(id >> 16);
                uint32_t cr = pci_config_read(o.bus, o.dev, o.fn, 0x08);
                o.rev = (uint8_t)cr; o.progif = (uint8_t)(cr >> 8); o.sub = (uint8_t)(cr >> 16); o.cls = (uint8_t)(cr >> 24);
                uint32_t cs = pci_config_read(o.bus, o.dev, o.fn, 0x04);
                o.command = (uint16_t)cs; o.status = (uint16_t)(cs >> 16);
                o.hdr = (uint8_t)((pci_config_read(o.bus, o.dev, o.fn, 0x0C) >> 16) & 0x7F);
                o.irq = (uint8_t)pci_config_read(o.bus, o.dev, o.fn, 0x3C);
                int nbar = o.hdr == 0 ? 6 : (o.hdr == 1 ? 2 : 0);
                for (int i = 0; i < nbar; i++) o.bar[i] = pci_config_read(o.bus, o.dev, o.fn, (uint8_t)(0x10 + i * 4));
                if (o.hdr == 0) {
                    uint32_t ss = pci_config_read(o.bus, o.dev, o.fn, 0x2C);
                    o.sub_vendor = (uint16_t)ss; o.sub_device = (uint16_t)(ss >> 16);
                }
                pcie_link(&o);
                hw_copy(&out[n++], &o, sizeof o);
            }
        }
    return (int)(n * sizeof(hw_pci_dev_t));
}

// ------------------------------------------------------- энергия и датчики
#define MSR_UCODE_REV        0x0000008B
#define MSR_RAPL_UNIT        0x00000606
#define MSR_PKG_ENERGY       0x00000611
#define MSR_PKG_POWER_INFO   0x00000614
#define MSR_DRAM_ENERGY      0x00000619
#define MSR_PP0_ENERGY       0x00000639
#define MSR_PP1_ENERGY       0x00000641
#define MSR_AMD_RAPL_UNIT    0xC0010299
#define MSR_AMD_CORE_ENERGY  0xC001029A
#define MSR_AMD_PKG_ENERGY   0xC001029B

// Температура NVIDIA, как в nouveau: до Pascal — 0x20400 (градусы как есть),
// с Pascal (архитектура 0x130) — 0x20460 в 1/256 °C. Карту не будим: если
// прошивка выключила её (Optimus, D3cold) или не включила декодирование
// памяти, датчика просто нет.
// Где карта — ищется один раз: обход всей шины — тысячи обращений к портам
// под cli, а программа спрашивает каждую секунду
static int s_nv_bus = -2, s_nv_dev = 0;

static void nvidia_temp(hw_power_t* o) {
    if (s_nv_bus == -2) {
        s_nv_bus = -1;
        for (int b = 0; b < 256 && s_nv_bus < 0; b++)
            for (int d = 0; d < 32; d++) {
                uint32_t id = pci_config_read((uint8_t)b, (uint8_t)d, 0, 0);
                if ((id & 0xFFFF) != 0x10DE) continue;
                if ((pci_config_read((uint8_t)b, (uint8_t)d, 0, 0x08) >> 24) != 0x03) continue;   // не видеокарта (звук HDMI)
                s_nv_bus = b; s_nv_dev = d;
                break;
            }
    }
    if (s_nv_bus < 0) return;
    int b = s_nv_bus, d = s_nv_dev;
    uint32_t id = pci_config_read((uint8_t)b, (uint8_t)d, 0, 0);
    if ((id & 0xFFFF) != 0x10DE) return;
    o->gpu_vendor = 0x10DE;
    o->gpu_device = (uint16_t)(id >> 16);
    if (!(pci_config_read((uint8_t)b, (uint8_t)d, 0, 0x04) & 2)) return;
    uint32_t bar = pci_config_read((uint8_t)b, (uint8_t)d, 0, 0x10);
    uint64_t base = bar & ~0xFULL;
    if ((bar & 6) == 4) base |= (uint64_t)pci_config_read((uint8_t)b, (uint8_t)d, 0, 0x14) << 32;
    const volatile uint32_t* mmio = (const volatile uint32_t*)phys_ptr(base, 0x21000);
    if (!base || !mmio) return;
    uint32_t boot0 = mmio[0];
    if (boot0 == 0xFFFFFFFFu || boot0 == 0) return;
    o->gpu_boot0 = boot0;
    uint32_t arch = (boot0 >> 20) & 0x1FF;
    int t;
    if (arch >= 0x130) t = (int)((mmio[0x20460 / 4] & 0x1FFF8) >> 8);
    else               t = (int)(mmio[0x20400 / 4] & 0x3FFF);
    if (t > 0 && t < 130) o->gpu_temp_c = t;
}

static int query_power(hw_power_t* o, uint32_t size) {
    if (size < sizeof *o) return -1;
    uint8_t* z = (uint8_t*)o;
    for (uint32_t i = 0; i < sizeof *o; i++) z[i] = 0;
    o->gpu_temp_c = -1;
    const cpu_info_t* ci = cpu_get();
    uint64_t v;
    if (ci->is_intel) {
        // Ревизия микрокода: записать 0, выполнить CPUID(1), прочитать старшую половину
        uint32_t a, b, c, d;
        cpu_msr_write(MSR_UCODE_REV, 0);
        __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1), "c"(0));
        if (cpu_msr_read(MSR_UCODE_REV, &v)) o->microcode = (uint32_t)(v >> 32);
        if (cpu_msr_read(MSR_RAPL_UNIT, &v)) {
            uint32_t pu = (uint32_t)(v & 0xF);
            o->energy_unit = (uint32_t)((v >> 8) & 0x1F);
            uint64_t e;
            // Нулевой счётчик — не счётчик: KVM отвечает на эти MSR нулями
            if (cpu_msr_read(MSR_PKG_ENERGY, &e) && (uint32_t)e) { o->rapl |= 1; o->pkg_raw = (uint32_t)e; }
            if (cpu_msr_read(MSR_PP0_ENERGY, &e) && (uint32_t)e) { o->rapl |= 2; o->core_raw = (uint32_t)e; }
            if (cpu_msr_read(MSR_PP1_ENERGY, &e) && (uint32_t)e) { o->rapl |= 4; o->gpu_raw = (uint32_t)e; }
            if (cpu_msr_read(MSR_DRAM_ENERGY, &e) && (uint32_t)e) { o->rapl |= 8; o->dram_raw = (uint32_t)e; }
            if (cpu_msr_read(MSR_PKG_POWER_INFO, &e)) o->tdp_mw = (uint32_t)(((e & 0x7FFF) * 1000) >> pu);
        }
    } else if (ci->is_amd) {
        if (cpu_msr_read(MSR_UCODE_REV, &v)) o->microcode = (uint32_t)v;
        if (ci->family >= 0x17 && cpu_msr_read(MSR_AMD_RAPL_UNIT, &v)) {
            o->energy_unit = (uint32_t)((v >> 8) & 0x1F);
            uint64_t e;
            if (cpu_msr_read(MSR_AMD_PKG_ENERGY, &e) && (uint32_t)e) { o->rapl |= 1; o->pkg_raw = (uint32_t)e; }
            if (cpu_msr_read(MSR_AMD_CORE_ENERGY, &e) && (uint32_t)e) { o->rapl |= 2; o->core_raw = (uint32_t)e; }
        }
    }
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    o->tsc = ((uint64_t)hi << 32) | lo;
    nvidia_temp(o);
    return (int)sizeof *o;
}

// ------------------------------------------------------------------ VBE
// Загрузчик (boot/vbe_menu.c) оставляет VbeInfoBlock по 0x7000 и
// ModeInfoBlock режима по 0x8000; второй потом занимает трамплин ap_boot
static uint8_t s_vbe_info[512], s_vbe_mode[256];
static hw_video_t s_video;
static int s_vbe_saved = 0;
extern int g_lfb_wc_entries;

void hwinfo_save_boot(void) {
    hw_copy(s_vbe_info, (const void*)(uintptr_t)0x7000, sizeof s_vbe_info);
    hw_copy(s_vbe_mode, (const void*)(uintptr_t)0x8000, sizeof s_vbe_mode);
    hw_copy(&s_video.bv, (const void*)(uintptr_t)BOOT_VIDEO_ADDR, sizeof s_video.bv);
    hw_copy(s_video.edid, (const void*)(uintptr_t)BOOT_EDID_ADDR, sizeof s_video.edid);
    hw_copy(s_video.cfg, (const void*)(uintptr_t)BOOT_CFG_ADDR, sizeof s_video.cfg - 1);
    s_video.cfg[sizeof s_video.cfg - 1] = 0;
    if (s_video.bv.magic != BV_MAGIC) {            // stage2 старше этого ядра — блока нет
        uint8_t* z = (uint8_t*)&s_video;
        for (uint32_t i = 0; i < sizeof s_video; i++) z[i] = 0;
    }
    s_vbe_saved = 1;
}

// Строка VBE — дальний указатель сегмент:смещение: либо в самом блоке
// (VBE 2+ кладёт строки туда), либо в ПЗУ видеокарты (0xC0000..)
static void vbe_str(char* d, int max, uint32_t far) {
    d[0] = 0;
    uint32_t a = ((far >> 16) << 4) + (far & 0xFFFF);
    const uint8_t* s;
    uint32_t lim;
    if (a >= 0x7000 && a < 0x7000 + sizeof s_vbe_info) { s = s_vbe_info + (a - 0x7000); lim = 0x7000 + sizeof s_vbe_info - a; }
    else if (a >= 0xC0000 && a < 0x100000) { s = (const uint8_t*)(uintptr_t)a; lim = 0x100000 - a; }
    else return;
    int n = 0;
    while (n < max - 1 && (uint32_t)n < lim && s[n] >= 0x20 && s[n] < 0x7F) { d[n] = (char)s[n]; n++; }
    while (n > 0 && d[n - 1] == ' ') n--;
    d[n] = 0;
}

const hw_video_t* hwinfo_video(void) {
    return (s_vbe_saved && s_video.bv.magic == BV_MAGIC) ? &s_video : 0;
}

_Static_assert(sizeof(hw_video_t) == 404, "hw_video_t = ov_hw_video_t");

static int query_display(hw_display_t* o, uint32_t size) {
    if (size < sizeof *o || !s_vbe_saved) return -1;
    uint8_t* z = (uint8_t*)o;
    for (uint32_t i = 0; i < sizeof *o; i++) z[i] = 0;
    const uint8_t* m = s_vbe_mode;
    o->pitch = *(const uint16_t*)(m + 0x10);
    o->width = *(const uint16_t*)(m + 0x12);
    o->height = *(const uint16_t*)(m + 0x14);
    o->bpp = m[0x19];
    o->lfb = *(const uint32_t*)(m + 0x28);
    o->wc = g_lfb_wc_entries > 0;
    const uint8_t* v = s_vbe_info;
    if (v[0] == 'V' && v[1] == 'E' && v[2] == 'S' && v[3] == 'A') {
        o->vbe_version = *(const uint16_t*)(v + 4);
        o->vram_kb = (uint32_t)*(const uint16_t*)(v + 0x12) * 64;
        vbe_str(o->oem, sizeof o->oem, *(const uint32_t*)(v + 6));
        if (o->vbe_version >= 0x0200) {
            o->oem_rev = *(const uint16_t*)(v + 0x14);
            vbe_str(o->vendor, sizeof o->vendor, *(const uint32_t*)(v + 0x16));
            vbe_str(o->product, sizeof o->product, *(const uint32_t*)(v + 0x1A));
        }
    }
    return (int)sizeof *o;
}

// ------------------------------------------------------------------ Intel GPU
// Регистры дисплейного движка Haswell (PRM vol. 2c, они же в i915: intel_reg.h).
// Только чтение: ни одной записи в устройство. Регистр в выключенном
// power well читается нулём, это не опасно. Регистры GT (рендер) не трогаем:
// без forcewake они могут спать, а будить их — уже работа драйвера.
static const uint32_t s_igpu_regs[] = {
    0x41000,                                       // VGACNTRL
    0x42014, 0xC2014,                              // FUSE_STRAP, SFUSE_STRAP (какие порты есть)
    0x45400, 0x45404,                              // PWR_WELL_CTL1 (BIOS), CTL2 (драйвер)
    0x130040,                                      // LCPLL_CTL
    0x46040, 0x46060,                              // WRPLL_CTL1/2
    0x46020,                                       // SPLL_CTL
    0x46100, 0x46104, 0x46108, 0x4610C, 0x46110,   // PORT_CLK_SEL DDI A..E
    0x46140, 0x46144, 0x46148,                     // TRANS_CLK_SEL A..C
    0x64000, 0x64100, 0x64200, 0x64300, 0x64400,   // DDI_BUF_CTL A..E
    0x64040, 0x64044,                              // DP_TP_CTL_A, DP_TP_STATUS_A
    0x64010,                                       // DDI_AUX_CTL_A (eDP AUX)
    0x60400, 0x61400, 0x62400, 0x6F400,            // TRANS_DDI_FUNC_CTL A/B/C/EDP
    0x60030, 0x60034, 0x60040, 0x60044,            // TRANS_DATA_M1/N1, LINK_M1/N1 (A)
    0x6F030, 0x6F034, 0x6F040, 0x6F044,            // то же для EDP
    // тайминги транскодеров: HTOTAL HBLANK HSYNC VTOTAL VBLANK VSYNC
    0x60000, 0x60004, 0x60008, 0x6000C, 0x60010, 0x60014,
    0x61000, 0x61004, 0x61008, 0x6100C, 0x61010, 0x61014,
    0x62000, 0x62004, 0x62008, 0x6200C, 0x62010, 0x62014,
    0x6F000, 0x6F004, 0x6F008, 0x6F00C, 0x6F010, 0x6F014,
    0x6001C, 0x6101C, 0x6201C,                     // PIPESRC A/B/C
    0x70008, 0x71008, 0x72008, 0x7F008,            // PIPECONF A/B/C/EDP
    0x70180, 0x70184, 0x70188, 0x7019C, 0x701A4,   // DSPACNTR LINOFF STRIDE SURF TILEOFF
    0x71180, 0x71184, 0x71188, 0x7119C, 0x711A4,
    0x72180, 0x72184, 0x72188, 0x7219C, 0x721A4,
    0x70080, 0x70084, 0x70088,                     // CURACNTR BASE POS
    0x71080, 0x72080,
    0x70280, 0x71280, 0x72280,                     // SPRCTL A/B/C (оверлейные плоскости)
    0x68080, 0x68070, 0x68074,                     // PF_CTL/WIN_POS/WIN_SZ A
    0x68880, 0x68870, 0x68874,
    0x69080, 0x69070, 0x69074,
    0xC7200, 0xC7204, 0xC7208, 0xC720C, 0xC7210,   // PP_STATUS CONTROL ON_DELAYS OFF_DELAYS DIVISOR
    0x48250, 0x48254, 0xC8250, 0xC8254,            // BLC_PWM_CPU_CTL2/CTL, PCH_CTL1/CTL2
    0x44000, 0x44008,                              // DEISR, DEIIR
    0x45100, 0x45104, 0x45108, 0x4510C, 0x45110,   // WM0_PIPE A/B, WM1..WM3_LP (водяные знаки)
    0x70000,                                       // PIPEDSL A (текущая строка развёртки)
};

// Haswell: 0x04xx (десктоп), 0x0Axx (ULT), 0x0Dxx (Iris Pro); Broadwell: 0x16xx
static int igpu_known(uint16_t dev) {
    uint8_t hi = (uint8_t)(dev >> 8);
    return hi == 0x04 || hi == 0x0A || hi == 0x0D || hi == 0x16;
}

_Static_assert(sizeof(hw_igpu_t) == 1072, "hw_igpu_t = ov_hw_igpu_t");

static int query_igpu(hw_igpu_t* o, uint32_t size) {
    if (size < sizeof *o) return -1;
    uint8_t* z = (uint8_t*)o;
    for (uint32_t i = 0; i < sizeof *o; i++) z[i] = 0;
    uint32_t id = pci_config_read(0, 2, 0, 0);
    if ((id & 0xFFFF) != 0x8086) return (int)sizeof *o;
    if ((pci_config_read(0, 2, 0, 0x08) >> 24) != 0x03) return (int)sizeof *o;
    o->vendor = 0x8086;
    o->device = (uint16_t)(id >> 16);
    o->pci_cmd = (uint16_t)pci_config_read(0, 2, 0, 0x04);
    o->gmch_ctl = (uint16_t)pci_config_read(0, 2, 0, 0x50);
    o->bdsm = pci_config_read(0, 2, 0, 0x5C);
    uint32_t b0 = pci_config_read(0, 2, 0, 0x10), b2 = pci_config_read(0, 2, 0, 0x18);
    o->mmio = (b0 & ~0xFULL) | ((b0 & 6) == 4 ? (uint64_t)pci_config_read(0, 2, 0, 0x14) << 32 : 0);
    o->aperture = (b2 & ~0xFULL) | ((b2 & 6) == 4 ? (uint64_t)pci_config_read(0, 2, 0, 0x1C) << 32 : 0);
    // Читаем, только если это поколение, чью карту регистров мы знаем, и
    // прошивка оставила декодирование памяти включённым
    if (!igpu_known(o->device) || !(o->pci_cmd & 2) || !o->mmio) return (int)sizeof *o;
    const volatile uint32_t* r = (const volatile uint32_t*)phys_ptr(o->mmio, 0x400000);
    if (!r) return (int)sizeof *o;
    uint32_t n = 0;
    for (uint32_t i = 0; i < sizeof s_igpu_regs / sizeof s_igpu_regs[0] && n < HW_IGPU_REGS; i++) {
        o->regs[n].off = s_igpu_regs[i];
        o->regs[n].val = r[s_igpu_regs[i] / 4];
        n++;
    }
    o->nregs = n;
    // GTT Haswell — вторая половина BAR0 (с 2 МБ), записи по 4 байта:
    // биты 31:12 — адрес[31:12], 11:4 — адрес[39:32], бит 0 — запись действительна.
    // У Broadwell записи 8-байтные и GTT с 8 МБ — их не читаем.
    if ((uint8_t)(o->device >> 8) != 0x16) {
        uint32_t ggms = (o->gmch_ctl >> 8) & 3;            // 0 нет, 1 — 1 МБ, 2 — 2 МБ GTT
        o->gtt_entries = ggms ? (ggms << 20) / 4 : 0;
        const volatile uint32_t* gtt = (const volatile uint32_t*)phys_ptr(o->mmio + 0x200000, 0x200000);
        static const uint32_t surf[3] = { 0x7019C, 0x7119C, 0x7219C }, ctl[3] = { 0x70180, 0x71180, 0x72180 };
        for (int p = 0; p < 3 && gtt; p++) {
            if (!(r[ctl[p] / 4] & 0x80000000u)) continue;
            uint32_t idx = r[surf[p] / 4] >> 12;
            if (idx < o->gtt_entries) o->surf_pte[p] = gtt[idx];
        }
    }
    return (int)sizeof *o;
}

int hwinfo_query(int what, void* out, uint32_t size, int is_root) {
    switch (what) {
        case HW_SMBIOS: return query_smbios((uint8_t*)out, size, is_root);
        case HW_PCI:    return query_pci((hw_pci_dev_t*)out, size);
        case HW_POWER:  return query_power((hw_power_t*)out, size);
        case HW_DISPLAY: return query_display((hw_display_t*)out, size);
        case HW_IGPU:   return query_igpu((hw_igpu_t*)out, size);
        case HW_VIDEO:
            if (size < sizeof s_video || !s_vbe_saved || s_video.bv.magic != BV_MAGIC) return -1;
            hw_copy(out, &s_video, sizeof s_video);
            return (int)sizeof s_video;
        default:        return -1;
    }
}
