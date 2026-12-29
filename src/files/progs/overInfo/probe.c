// =============================================================================
// probe.c — сбор сведений о железе и страницы overInfo (см. probe.h).
// =============================================================================

#include "ovos.h"
#include "probe.h"
#include "names.h"

const char* const PAGE_NAMES[PG_COUNT] = {
    "Сводка", "Процессор", "Датчики", "Системная плата", "Память",
    "Видео", "Накопители", "Шина PCI", "Система",
};

#define COL_GOOD  0x27AE60
#define COL_WARM  0xF67400
#define COL_HOT   0xDA4453
#define COL_MUTED 0x8F98A0

// ------------------------------------------------------------ сборка строк
typedef struct { char* b; int n, cap; } sb_t;

// Не влезло — обрезаем по границе символа: разорванная посередине русская
// буква (два байта UTF-8) сбивает разбор строки при отрисовке
static sb_t* S(sb_t* s, const char* t) {
    if (!t) return s;
    while (*t && s->n < s->cap - 1) s->b[s->n++] = *t++;
    if (*t) while (s->n > 0 && ((unsigned char)s->b[s->n - 1] & 0xC0) == 0x80) s->n--;
    if (*t && s->n > 0 && ((unsigned char)s->b[s->n - 1] & 0xC0) == 0xC0) s->n--;
    s->b[s->n] = 0;
    return s;
}
static sb_t* U(sb_t* s, uint64_t v) {
    char t[24]; int n = 0;
    do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (n && s->n < s->cap - 1) s->b[s->n++] = t[--n];
    s->b[s->n] = 0;
    return s;
}
static sb_t* I(sb_t* s, int64_t v) {
    if (v < 0) { S(s, "-"); v = -v; }
    return U(s, (uint64_t)v);
}
static sb_t* X(sb_t* s, uint64_t v, int digits) {
    char t[20]; int n = 0;
    do { t[n++] = "0123456789abcdef"[v & 15]; v >>= 4; } while (v && n < 16);
    while (n < digits) t[n++] = '0';
    while (n && s->n < s->cap - 1) s->b[s->n++] = t[--n];
    s->b[s->n] = 0;
    return s;
}
static sb_t* F(sb_t* s, double v, int dec) {        // число с dec знаками после запятой
    if (v < 0) { S(s, "-"); v = -v; }
    uint64_t k = 1;
    for (int i = 0; i < dec; i++) k *= 10;
    uint64_t x = (uint64_t)(v * (double)k + 0.5);
    U(s, x / k);
    if (dec) {
        S(s, ",");
        uint64_t f = x % k, d = k / 10;
        while (d) { U(s, (f / d) % 10); d /= 10; }
    }
    return s;
}
// Объём в удобных единицах из килобайт
static sb_t* SZ(sb_t* s, uint64_t kb) {
    if (kb >= 1024ull * 1024 * 10) return S(U(s, kb / (1024 * 1024)), " ГБ");
    if (kb >= 1024ull * 1024) return S(F(s, (double)kb / (1024.0 * 1024.0), 1), " ГБ");
    if (kb >= 1024) return S(U(s, kb / 1024), " МБ");
    return S(U(s, kb), " КБ");
}

static rows_t* s_out;
static sb_t s_sb;

static row_t* add(int kind, const char* key) {
    if (s_out->n >= s_out->cap) return 0;
    row_t* r = &s_out->r[s_out->n++];
    r->kind = (uint8_t)kind;
    r->color = 0;
    ov_strlcpy(r->key, key ? key : "", sizeof r->key);
    r->val[0] = 0;
    s_sb.b = r->val; s_sb.n = 0; s_sb.cap = sizeof r->val;
    return r;
}
static void HEAD(const char* t) { add(ROW_HEAD, t); }
// Новая строка «ключ»; значение дописывается через возвращённый sb
static sb_t* KV(const char* key) {
    static char dummy[8];
    if (!add(ROW_KV, key)) { s_sb.b = dummy; s_sb.n = 0; s_sb.cap = sizeof dummy; }
    return &s_sb;
}
static void NOTE(const char* t) { add(ROW_NOTE, ""); S(&s_sb, t); }
static void COLOR(uint32_t c) { if (s_out->n) s_out->r[s_out->n - 1].color = c; }

static uint32_t temp_color(int t, int tj) {
    if (t >= tj - 10) return COL_HOT;
    if (t >= 70) return COL_WARM;
    return COL_GOOD;
}

// ------------------------------------------------------------------ CPUID
typedef struct { int level, type, kb, ways, line, share; } cache_t;

static struct {
    char vendor[13], brand[49], hv[13];
    int intel, amd, vm;
    int family, model, stepping;
    uint32_t sig, max_leaf, max_ext;
    uint32_t f1c, f1d, f6a, f7b, f7c, f7d, e1c, e1d, e7d;
    int phys_bits, virt_bits, logical;
    cache_t cache[8];
    int ncache;
} C;

static void cpuid(uint32_t leaf, uint32_t sub, uint32_t* a, uint32_t* b, uint32_t* c, uint32_t* d) {
    __asm__ volatile ("cpuid" : "=a"(*a), "=b"(*b), "=c"(*c), "=d"(*d) : "a"(leaf), "c"(sub));
}

static void put4(char* p, uint32_t v) { p[0] = (char)v; p[1] = (char)(v >> 8); p[2] = (char)(v >> 16); p[3] = (char)(v >> 24); }

static void cache_add(int level, int type, int kb, int ways, int line, int share) {
    if (C.ncache >= 8 || kb <= 0) return;
    cache_t* c = &C.cache[C.ncache++];
    c->level = level; c->type = type; c->kb = kb; c->ways = ways; c->line = line; c->share = share;
}

static void probe_cpuid(void) {
    uint32_t a, b, c, d;
    cpuid(0, 0, &a, &b, &c, &d);
    C.max_leaf = a;
    put4(C.vendor, b); put4(C.vendor + 4, d); put4(C.vendor + 8, c); C.vendor[12] = 0;
    C.intel = ov_streq(C.vendor, "GenuineIntel");
    C.amd = ov_streq(C.vendor, "AuthenticAMD") || ov_streq(C.vendor, "HygonGenuine");
    cpuid(1, 0, &a, &b, &c, &d);
    C.sig = a; C.f1c = c; C.f1d = d;
    C.logical = (int)((b >> 16) & 0xFF);
    int fam = (int)((a >> 8) & 0xF), mod = (int)((a >> 4) & 0xF);
    if (fam == 0xF) fam += (int)((a >> 20) & 0xFF);
    if (fam == 0x6 || fam >= 0xF) mod |= (int)((a >> 12) & 0xF0);
    C.family = fam; C.model = mod; C.stepping = (int)(a & 0xF);
    if (C.max_leaf >= 6) { cpuid(6, 0, &a, &b, &c, &d); C.f6a = a; }
    if (C.max_leaf >= 7) { cpuid(7, 0, &a, &b, &c, &d); C.f7b = b; C.f7c = c; C.f7d = d; }
    cpuid(0x80000000, 0, &a, &b, &c, &d);
    C.max_ext = a;
    if (C.max_ext >= 0x80000001) { cpuid(0x80000001, 0, &a, &b, &c, &d); C.e1c = c; C.e1d = d; }
    if (C.max_ext >= 0x80000004) {
        for (uint32_t i = 0; i < 3; i++) {
            cpuid(0x80000002 + i, 0, &a, &b, &c, &d);
            put4(C.brand + i * 16, a); put4(C.brand + i * 16 + 4, b);
            put4(C.brand + i * 16 + 8, c); put4(C.brand + i * 16 + 12, d);
        }
        C.brand[48] = 0;
        // Строка модели часто начинается с пробелов (у Intel — выравнивание вправо)
        int k = 0; while (C.brand[k] == ' ') k++;
        if (k) { int j = 0; while (C.brand[k]) C.brand[j++] = C.brand[k++]; C.brand[j] = 0; }
    }
    if (C.max_ext >= 0x80000007) { cpuid(0x80000007, 0, &a, &b, &c, &d); C.e7d = d; }
    if (C.max_ext >= 0x80000008) {
        cpuid(0x80000008, 0, &a, &b, &c, &d);
        C.phys_bits = (int)(a & 0xFF); C.virt_bits = (int)((a >> 8) & 0xFF);
    }
    if (C.f1c & (1u << 31)) {                               // под гипервизором
        C.vm = 1;
        cpuid(0x40000000, 0, &a, &b, &c, &d);
        put4(C.hv, b); put4(C.hv + 4, c); put4(C.hv + 8, d); C.hv[12] = 0;
    }
    // Кеши: у Intel — лист 4, у AMD — 0x8000001D (если есть), иначе 0x80000005/6
    uint32_t leaf = 0;
    if (C.intel && C.max_leaf >= 4) leaf = 4;
    if (C.amd && (C.e1c & (1u << 22)) && C.max_ext >= 0x8000001D) leaf = 0x8000001D;
    if (leaf) {
        for (uint32_t i = 0; i < 8; i++) {
            cpuid(leaf, i, &a, &b, &c, &d);
            int type = (int)(a & 31);
            if (!type) break;
            int ways = (int)((b >> 22) & 0x3FF) + 1, parts = (int)((b >> 12) & 0x3FF) + 1;
            int line = (int)(b & 0xFFF) + 1, sets = (int)c + 1;
            cache_add((int)((a >> 5) & 7), type, (int)((uint64_t)ways * parts * line * sets / 1024), ways, line,
                      (int)((a >> 14) & 0xFFF) + 1);
        }
    } else if (C.amd && C.max_ext >= 0x80000006) {
        cpuid(0x80000005, 0, &a, &b, &c, &d);
        cache_add(1, 1, (int)(c >> 24), (int)((c >> 16) & 0xFF), (int)(c & 0xFF), 1);
        cache_add(1, 2, (int)(d >> 24), (int)((d >> 16) & 0xFF), (int)(d & 0xFF), 1);
        cpuid(0x80000006, 0, &a, &b, &c, &d);
        cache_add(2, 3, (int)(c >> 16), 0, (int)(c & 0xFF), 1);
        cache_add(3, 3, (int)(d >> 18) * 512, 0, (int)(d & 0xFF), 0);
    }
}

// ------------------------------------------------------------------ SMBIOS
static uint8_t s_smb[64 * 1024];
static ov_smbios_hdr_t s_smh;
static int s_smb_ok = 0;

typedef struct { const uint8_t* p; uint8_t type, len; } sm_t;

// idx-я по счёту структура данного типа
static int sm_find(int type, int idx, sm_t* out) {
    if (!s_smb_ok) return 0;
    const uint8_t* t = s_smb + sizeof(ov_smbios_hdr_t);
    uint32_t len = s_smh.len, off = 0;
    while (off + 4 <= len) {
        const uint8_t* st = t + off;
        if (st[1] < 4 || off + st[1] > len) return 0;
        if (st[0] == type && idx-- == 0) { out->p = st; out->type = st[0]; out->len = st[1]; return 1; }
        if (st[0] == 127) return 0;
        uint32_t p = off + st[1];
        while (p + 1 < len && !(t[p] == 0 && t[p + 1] == 0)) p++;
        off = p + 2;
    }
    return 0;
}
static uint8_t sm_b(const sm_t* s, int off) { return off < s->len ? s->p[off] : 0; }
static uint16_t sm_w(const sm_t* s, int off) { return off + 1 < s->len ? (uint16_t)(s->p[off] | (s->p[off + 1] << 8)) : 0; }
static uint32_t sm_d(const sm_t* s, int off) {
    return off + 3 < s->len ? (uint32_t)s->p[off] | ((uint32_t)s->p[off + 1] << 8) | ((uint32_t)s->p[off + 2] << 16) | ((uint32_t)s->p[off + 3] << 24) : 0;
}

// Строка поля (номер строки лежит в байте off); пустая — 0
static const char* sm_raw(const sm_t* s, int off) {
    int idx = sm_b(s, off);
    if (!idx) return 0;
    const uint8_t* end = s_smb + sizeof(ov_smbios_hdr_t) + s_smh.len;
    const char* p = (const char*)s->p + s->len;
    for (int k = 1; k < idx; k++) {
        while ((const uint8_t*)p < end && *p) p++;
        p++;
        if ((const uint8_t*)p >= end || !*p) return 0;
    }
    return (const uint8_t*)p < end ? p : 0;
}

// Значение, которым прошивка обозначает «не заполнено» — то же, что пусто
static int placeholder(const char* v) {
    static const char* const junk[] = {
        "To Be Filled By O.E.M.", "To be filled by O.E.M.", "Default string", "Not Specified",
        "Not Applicable", "None", "N/A", "System Product Name", "System manufacturer",
        "System Version", "0123456789", "Unknown", "Not Available", "Type1ProductConfigId",
    };
    while (*v == ' ') v++;
    if (!*v) return 1;
    for (unsigned i = 0; i < sizeof junk / sizeof junk[0]; i++) if (ov_streq(v, junk[i])) return 1;
    return 0;
}

// Строку — в значение строки отчёта: без хвостовых пробелов, со звёздочками — «скрыт»
static int sm_put(sb_t* sb, const sm_t* s, int off) {
    const char* v = sm_raw(s, off);
    if (!v || placeholder(v)) return 0;
    int stars = 1;
    for (const char* q = v; *q; q++) if (*q != '*') { stars = 0; break; }
    if (stars) { S(sb, "скрыт (виден только root)"); return 1; }
    while (*v == ' ') v++;
    int n = ov_strlen(v);
    while (n > 0 && v[n - 1] == ' ') n--;
    for (int i = 0; i < n && sb->n < sb->cap - 1; i++) sb->b[sb->n++] = v[i];
    sb->b[sb->n] = 0;
    return 1;
}
// Строка «ключ: поле SMBIOS», только если поле заполнено
static void sm_kv(const char* key, const sm_t* s, int off) {
    const char* v = sm_raw(s, off);
    if (!v || placeholder(v)) return;
    sm_put(KV(key), s, off);
}

// ---------------------------------------------------------- прочие данные
static ov_pci_dev_t s_pci[256];
static int s_npci = 0;
static ov_hw_display_t s_disp;
static int s_disp_ok = 0;
static ov_hw_video_t s_vid;
static int s_vid_ok = 0;
static ov_hw_igpu_t s_ig;
static int s_ig_ok = 0;
static ov_cpuinfo_t s_ci;
static int s_ci_ok = 0;
static ov_kernel_info_t s_ki;
static int s_ki_ok = 0;

// Живые показания (probe_tick)
static ov_cpu_sensors_t s_sens;
static int s_sens_ok = 0, s_tmax = -1;
static ov_hw_power_t s_pw, s_pw_prev;
static int s_pw_ok = 0, s_pw_have_prev = 0;
static double s_watt[4] = { -1, -1, -1, -1 };        // пакет, ядра, графика, память
static ov_meminfo_t s_mem;
static ov_smp_info_t s_smp, s_smp_prev;
static int s_smp_ok = 0, s_smp_have_prev = 0;
static int s_core_load[OV_SMP_MAX];
static int s_bsp_load = -1;
static uint64_t s_idle_prev = 0, s_all_prev = 0;
static ov_proc_t s_ps[64];
static int s_nproc = 0;

void probe_init(void) {
    probe_cpuid();
    int n = ov_hwinfo(OV_HW_SMBIOS, s_smb, sizeof s_smb);
    if (n > (int)sizeof(ov_smbios_hdr_t)) {
        ov_memcpy(&s_smh, s_smb, sizeof s_smh);
        s_smb_ok = 1;
    }
    n = ov_hwinfo(OV_HW_PCI, s_pci, sizeof s_pci);
    s_npci = n > 0 ? n / (int)sizeof(ov_pci_dev_t) : 0;
    s_disp_ok = ov_hwinfo(OV_HW_DISPLAY, &s_disp, sizeof s_disp) > 0;
    s_vid_ok = ov_hwinfo(OV_HW_VIDEO, &s_vid, sizeof s_vid) > 0;
    s_ig_ok = ov_hwinfo(OV_HW_IGPU, &s_ig, sizeof s_ig) > 0 && s_ig.vendor;
    ov_memset(&s_ci, 0, sizeof s_ci);
    s_ci_ok = ov_cpuinfo(&s_ci) == 0 || s_ci.brand[0];
    s_ki_ok = ov_kernel_info(&s_ki) >= 0;
    probe_tick();
}

void probe_tick(void) {
    s_sens_ok = ov_cpu_sensors(&s_sens) > 0 && s_sens.valid;
    if (s_sens_ok && s_sens.pkg_c > s_tmax) s_tmax = s_sens.pkg_c;
    ov_cpuinfo(&s_ci);
    ov_meminfo(&s_mem);

    // Энергия: счётчики RAPL растут на энергию, мощность — их прирост за время
    ov_memcpy(&s_pw_prev, &s_pw, sizeof s_pw);
    int had = s_pw_ok;
    s_pw_ok = ov_hwinfo(OV_HW_POWER, &s_pw, sizeof s_pw) > 0;
    uint64_t per_ms = ov_tsc_per_ms();
    if (s_pw_ok && had && per_ms && s_pw.tsc > s_pw_prev.tsc) {
        double sec = (double)(s_pw.tsc - s_pw_prev.tsc) / (double)per_ms / 1000.0;
        double unit = 1.0 / (double)(1ull << s_pw.energy_unit);
        const uint32_t now[4] = { s_pw.pkg_raw, s_pw.core_raw, s_pw.gpu_raw, s_pw.dram_raw };
        const uint32_t was[4] = { s_pw_prev.pkg_raw, s_pw_prev.core_raw, s_pw_prev.gpu_raw, s_pw_prev.dram_raw };
        for (int i = 0; i < 4; i++)
            s_watt[i] = (s_pw.rapl & (1u << i)) && sec > 0.05 ? (double)(uint32_t)(now[i] - was[i]) * unit / sec : -1;
        s_pw_have_prev = 1;
    }

    // Загрузка рабочих ядер — по их счётчикам, основного — по доле простоя pid 0
    ov_memcpy(&s_smp_prev, &s_smp, sizeof s_smp);
    int had_smp = s_smp_ok;
    s_smp_ok = ov_smp_info(&s_smp) >= 0;
    if (s_smp_ok && had_smp) {
        for (int i = 0; i < OV_SMP_MAX; i++) {
            uint64_t db = s_smp.cpu[i].busy_tsc - s_smp_prev.cpu[i].busy_tsc;
            uint64_t dt = s_smp.cpu[i].total_tsc - s_smp_prev.cpu[i].total_tsc;
            s_core_load[i] = dt ? (int)(db * 100 / dt) : 0;
        }
        s_smp_have_prev = 1;
    }
    s_nproc = ov_ps(s_ps, 64);
    if (s_nproc > 0) {
        uint64_t all = 0, idle = 0;
        for (int i = 0; i < s_nproc; i++) {
            all += s_ps[i].cpu_ms;
            if (s_ps[i].pid == 0) idle = s_ps[i].cpu_ms;
        }
        if (s_all_prev && all > s_all_prev) {
            uint64_t da = all - s_all_prev, di = idle - s_idle_prev;
            s_bsp_load = di >= da ? 0 : (int)(100 - di * 100 / da);
        }
        s_all_prev = all; s_idle_prev = idle;
    }
}

// ------------------------------------------------------------ общие кусочки
static sb_t* pci_name(sb_t* s, const ov_pci_dev_t* d) {
    const char* v = pci_vendor_name(d->vendor);
    const char* n = pci_device_name(d->vendor, d->device);
    if (v) S(S(s, v), " ");
    if (n) S(s, n);
    else S(s, pci_class_name(d->cls, d->sub, d->progif));
    return s;
}
static sb_t* pci_ids(sb_t* s, const ov_pci_dev_t* d) {
    S(s, "["); X(s, d->vendor, 4); S(s, ":"); X(s, d->device, 4); return S(s, "]");
}
static sb_t* pci_addr(sb_t* s, const ov_pci_dev_t* d) {
    X(s, d->bus, 2); S(s, ":"); X(s, d->dev, 2); S(s, "."); return U(s, d->fn);
}
static sb_t* pcie_link(sb_t* s, const ov_pci_dev_t* d) {
    static const char* const gt[] = { "?", "2,5", "5", "8", "16", "32", "64" };
    S(s, "x"); U(s, d->link_width); S(s, " PCIe "); U(s, d->link_gen); S(s, ".0 (");
    S(s, d->link_gen <= 6 ? gt[d->link_gen] : "?"); S(s, " ГТ/с)");
    if (d->link_max_width && (d->link_max_width != d->link_width || d->link_max_gen != d->link_gen)) {
        S(s, ", максимум x"); U(s, d->link_max_width); S(s, " PCIe "); U(s, d->link_max_gen); S(s, ".0");
    }
    return s;
}
static sb_t* mhz(sb_t* s, int m) {
    if (m <= 0) return S(s, "нет данных");
    if (m >= 1000) return S(F(s, m / 1000.0, 2), " ГГц");
    return S(U(s, (uint64_t)(m > 0 ? m : 0)), " МГц");
}
static sb_t* uptime(sb_t* s, uint64_t ms) {
    uint64_t sec = ms / 1000;
    uint64_t d = sec / 86400, h = (sec / 3600) % 24, m = (sec / 60) % 60, ss = sec % 60;
    if (d) S(U(s, d), " д ");
    U(s, h); S(s, ":"); if (m < 10) S(s, "0"); U(s, m); S(s, ":"); if (ss < 10) S(s, "0");
    return U(s, ss);
}
static const char* vendor_pretty(void) {
    if (C.intel) return "Intel";
    if (C.amd) return ov_streq(C.vendor, "HygonGenuine") ? "Hygon" : "AMD";
    return C.vendor;
}
static const char* hv_pretty(void) {
    if (ov_streq(C.hv, "KVMKVMKVM")) return "KVM (QEMU)";
    if (ov_streq(C.hv, "TCGTCGTCGTCG")) return "QEMU (TCG)";
    if (ov_streq(C.hv, "VMwareVMware")) return "VMware";
    if (ov_streq(C.hv, "Microsoft Hv")) return "Hyper-V";
    if (ov_streq(C.hv, "VBoxVBoxVBox")) return "VirtualBox";
    if (ov_streq(C.hv, "XenVMMXenVMM")) return "Xen";
    return C.hv;
}
// Виртуальный процессор (QEMU, VMware...) называет себя чем угодно: семейство
// и модель у него от старого Pentium 4, и кодовое имя по ним — неправда
static int virtual_cpu(void) {
    if (!C.vm) return 0;
    for (const char* p = C.brand; *p; p++)
        if ((p[0] == 'Q' && p[1] == 'E' && p[2] == 'M' && p[3] == 'U') ||
            (p[0] == 'V' && p[1] == 'i' && p[2] == 'r' && p[3] == 't' && p[4] == 'u' && p[5] == 'a' && p[6] == 'l'))
            return 1;
    return 0;
}
static const char* codename(const char** proc) {
    *proc = 0;
    if (virtual_cpu()) return 0;
    return cpu_codename(C.intel, C.family, C.model, C.stepping, proc);
}
static int total_threads(void) { return s_ci.threads > 0 ? s_ci.threads : (C.logical > 0 ? C.logical : 1); }

// Объём модуля памяти (тип 17) в мегабайтах; 0 — пустой слот
static uint32_t dimm_mb(const sm_t* m) {
    uint16_t sz = sm_w(m, 0x0C);
    if (sz == 0 || sz == 0xFFFF) return 0;
    if (sz == 0x7FFF) return sm_d(m, 0x1C);
    return (sz & 0x8000) ? (sz & 0x7FFF) / 1024u : sz;
}

// ------------------------------------------------------------------ страницы
static void page_summary(void) {
    sm_t s;
    HEAD("Компьютер");
    if (sm_find(3, 0, &s) && chassis_name(sm_b(&s, 5))) S(KV("Тип"), chassis_name(sm_b(&s, 5)));
    if (sm_find(1, 0, &s)) {
        sb_t* v = KV("Модель");
        if (sm_put(v, &s, 4)) S(v, " ");
        if (!sm_put(v, &s, 5) && v->n == 0) S(v, "нет данных");
    }
    if (sm_find(2, 0, &s)) {
        sb_t* v = KV("Системная плата");
        if (sm_put(v, &s, 4)) S(v, " ");
        if (!sm_put(v, &s, 5) && v->n == 0) S(v, "нет данных");
    }
    if (sm_find(0, 0, &s)) {
        sb_t* v = KV("BIOS");
        if (sm_put(v, &s, 4)) S(v, " ");
        sm_put(v, &s, 5);
        if (sm_raw(&s, 8)) { S(v, " ("); sm_put(v, &s, 8); S(v, ")"); }
    }
    if (s_ki_ok) S(S(S(KV("Операционная система"), s_ki.name), " "), s_ki.version);
    if (C.vm) S(KV("Виртуальная машина"), hv_pretty());

    HEAD("Процессор");
    S(KV("Модель"), C.brand[0] ? C.brand : (s_ci_ok ? s_ci.brand : C.vendor));
    const char* proc;
    const char* code = codename(&proc);
    if (code) { sb_t* v = KV("Кодовое имя"); S(v, code); if (proc) S(S(v, ", "), proc); }
    if (s_ci_ok) {
        sb_t* v = KV("Ядер / потоков");
        U(v, (uint64_t)s_ci.cores); S(v, " / "); U(v, (uint64_t)s_ci.threads);
        v = KV("Частота");
        mhz(v, s_ci.cur_mhz);
        if (s_ci.base_mhz > 0) {
            S(v, " (база "); mhz(v, s_ci.base_mhz);
            if (s_ci.max_mhz > s_ci.base_mhz) { S(v, ", турбо до "); mhz(v, s_ci.max_mhz); }
            S(v, ")");
        }
    }
    if (s_sens_ok) { S(U(KV("Температура"), (uint64_t)s_sens.pkg_c), " °C"); COLOR(temp_color(s_sens.pkg_c, s_sens.tjmax_c)); }

    HEAD("Память");
    {
        sb_t* v = KV("Объём");
        SZ(v, s_mem.total / 1024); S(v, ", занято "); SZ(v, s_mem.used / 1024);
        int slots = 0, used = 0;
        sm_t m;
        const sm_t* first = 0;
        sm_t keep;
        for (int i = 0; sm_find(17, i, &m); i++) {
            slots++;
            if (dimm_mb(&m)) {
                if (!used) { keep.p = m.p; keep.type = m.type; keep.len = m.len; first = &keep; }
                used++;
            }
        }
        if (slots) {
            v = KV("Модули");
            U(v, (uint64_t)used); S(v, " из "); U(v, (uint64_t)slots); S(v, " слотов");
            if (first) {
                const char* t = mem_type_name(sm_b(first, 0x12));
                if (t) S(S(v, ", "), t);
                uint16_t sp = sm_w(first, 0x20) ? sm_w(first, 0x20) : sm_w(first, 0x15);
                if (sp && sp != 0xFFFF) S(U(S(v, " "), sp), " МТ/с");
            }
        }
    }

    HEAD("Устройства");
    for (int i = 0; i < s_npci; i++) if (s_pci[i].cls == 0x03) pci_name(KV("Видеоадаптер"), &s_pci[i]);
    if (s_disp_ok && s_disp.width) {
        sb_t* v = KV("Экран");
        U(v, s_disp.width); S(v, " × "); U(v, s_disp.height); S(v, ", "); U(v, s_disp.bpp); S(v, " бит");
    }
    for (int i = 0; i < s_npci; i++) if (s_pci[i].cls == 0x04) pci_name(KV("Звук"), &s_pci[i]);
    for (int i = 0; i < s_npci; i++) if (s_pci[i].cls == 0x02) pci_name(KV("Сеть"), &s_pci[i]);
    {
        int x = 0, e = 0, o = 0;
        for (int i = 0; i < s_npci; i++)
            if (s_pci[i].cls == 0x0C && s_pci[i].sub == 0x03) {
                if (s_pci[i].progif == 0x30) x++; else if (s_pci[i].progif == 0x20) e++; else o++;
            }
        if (x + e + o) {
            sb_t* v = KV("USB");
            int first = 1;
            if (x) { U(v, (uint64_t)x); S(v, " × USB 3.0 (xHCI)"); first = 0; }
            if (e) { if (!first) S(v, ", "); U(v, (uint64_t)e); S(v, " × USB 2.0 (EHCI)"); first = 0; }
            if (o) { if (!first) S(v, ", "); U(v, (uint64_t)o); S(v, " × USB 1.1"); }
        }
    }
    ov_mount_t mt[16];
    int nm = ov_mounts(mt, 16);
    for (int i = 0; i < nm; i++) {
        sb_t* v = KV((mt[i].flags & OV_MOUNT_ROOT) ? "Системный накопитель" : "Съёмный накопитель");
        S(v, mt[i].dev[0] ? mt[i].dev : mt[i].name); S(v, ", "); SZ(v, (uint64_t)mt[i].size_mb * 1024);
    }
}

static void feature_row(const char* key, const char* const* names, const int* have, int n) {
    sb_t* v = KV(key);
    int any = 0;
    for (int i = 0; i < n; i++) if (have[i]) { if (any) S(v, "  "); S(v, names[i]); any = 1; }
    if (!any) S(v, "нет");
}

static void page_cpu(void) {
    HEAD("Процессор");
    S(KV("Название"), C.brand[0] ? C.brand : C.vendor);
    S(S(S(KV("Производитель"), vendor_pretty()), "  ·  "), C.vendor);
    const char* proc;
    const char* code = codename(&proc);
    S(KV("Кодовое имя"), code ? code : (virtual_cpu() ? "виртуальный процессор" : "неизвестно"));
    if (proc) S(KV("Техпроцесс"), proc);
    {
        sb_t* v = KV("Семейство, модель, степпинг");
        X(S(v, "0x"), (uint64_t)C.family, 2); S(v, ", "); X(S(v, "0x"), (uint64_t)C.model, 2); S(v, ", "); U(v, (uint64_t)C.stepping);
        S(v, "  (сигнатура "); X(v, C.sig, 8); S(v, ")");
    }
    if (s_pw_ok && s_pw.microcode) X(S(KV("Микрокод"), "0x"), s_pw.microcode, 0);
    sm_t s4;
    if (sm_find(4, 0, &s4)) sm_kv("Сокет", &s4, 4);
    if (s_ci_ok) {
        sb_t* v = KV("Ядер / потоков");
        U(v, (uint64_t)s_ci.cores); S(v, " / "); U(v, (uint64_t)s_ci.threads);
        if (s_ci.threads > s_ci.cores) S(v, "  (Hyper-Threading)");
        mhz(KV("Базовая частота"), s_ci.base_mhz);
        if (s_ci.max_mhz) mhz(KV("Максимальная (турбо)"), s_ci.max_mhz);
        mhz(KV("Текущая (измеренная)"), s_ci.cur_mhz);
        S(KV("Турбо-режим"), s_ci.turbo_on ? "разрешён" : "выключен или нет");
        S(KV("Управление частотой"), s_ci.governor == OV_CPU_GOV_HWP ? "аппаратное (Intel HWP), на максимум"
                                    : s_ci.governor == OV_CPU_GOV_PSTATE ? "P-state, запрошен максимум" : "только прошивка");
    }
    if (s_pw_ok && s_pw.tdp_mw) S(F(KV("TDP (паспортный)"), s_pw.tdp_mw / 1000.0, 1), " Вт");
    if (C.phys_bits) {
        sb_t* v = KV("Адресация");
        S(U(S(v, "физическая "), (uint64_t)C.phys_bits), " бит, виртуальная ");
        S(U(v, (uint64_t)C.virt_bits), " бит");
    }
    if (C.vm) S(KV("Гипервизор"), hv_pretty());

    HEAD("Кеш");
    const int threads = total_threads();
    for (int i = 0; i < C.ncache; i++) {
        const cache_t* c = &C.cache[i];
        char key[32];
        sb_t k = { key, 0, sizeof key };
        S(U(S(&k, "L"), (uint64_t)c->level), c->type == 1 ? " данных" : c->type == 2 ? " инструкций" : "");
        sb_t* v = KV(key);
        SZ(v, (uint64_t)c->kb);
        int copies = c->share > 0 && c->share < threads ? threads / c->share : 1;
        if (copies > 1) { S(v, " × "); U(v, (uint64_t)copies); }
        if (c->ways) { S(v, ", "); U(v, (uint64_t)c->ways); S(v, "-канальный"); }
        if (c->line) { S(v, ", строка "); U(v, (uint64_t)c->line); S(v, " байт"); }
    }
    if (!C.ncache) NOTE("Процессор не сообщает о кешах.");

    HEAD("Наборы инструкций");
    const int osx = (C.f1c >> 27) & 1;
    {
        static const char* const n[] = { "x86-64", "MMX", "SSE", "SSE2", "SSE3", "SSSE3", "SSE4.1", "SSE4.2", "SSE4a" };
        int h[] = { (int)(C.e1d >> 29) & 1, (int)(C.f1d >> 23) & 1, (int)(C.f1d >> 25) & 1, (int)(C.f1d >> 26) & 1,
                    (int)C.f1c & 1, (int)(C.f1c >> 9) & 1, (int)(C.f1c >> 19) & 1, (int)(C.f1c >> 20) & 1, (int)(C.e1c >> 6) & 1 };
        feature_row("Базовые", n, h, 9);
    }
    {
        static const char* const n[] = { "AVX", "AVX2", "FMA3", "FMA4", "F16C", "AVX-512F", "AVX-512DQ", "AVX-512BW", "AVX-512VL", "AVX-512 VNNI" };
        int h[] = { (int)(C.f1c >> 28) & 1, (int)(C.f7b >> 5) & 1, (int)(C.f1c >> 12) & 1, (int)(C.e1c >> 16) & 1,
                    (int)(C.f1c >> 29) & 1, (int)(C.f7b >> 16) & 1, (int)(C.f7b >> 17) & 1, (int)(C.f7b >> 30) & 1,
                    (int)(C.f7b >> 31) & 1, (int)(C.f7c >> 11) & 1 };
        feature_row("Векторные", n, h, 10);
    }
    {
        static const char* const n[] = { "AES-NI", "PCLMULQDQ", "SHA", "VAES", "GFNI", "RDRAND", "RDSEED" };
        int h[] = { (int)(C.f1c >> 25) & 1, (int)(C.f1c >> 1) & 1, (int)(C.f7b >> 29) & 1, (int)(C.f7c >> 9) & 1,
                    (int)(C.f7c >> 8) & 1, (int)(C.f1c >> 30) & 1, (int)(C.f7b >> 18) & 1 };
        feature_row("Криптография", n, h, 7);
    }
    {
        static const char* const n[] = { "POPCNT", "LZCNT", "BMI1", "BMI2", "ADX", "MOVBE", "CX16", "ERMS" };
        int h[] = { (int)(C.f1c >> 23) & 1, (int)(C.e1c >> 5) & 1, (int)(C.f7b >> 3) & 1, (int)(C.f7b >> 8) & 1,
                    (int)(C.f7b >> 19) & 1, (int)(C.f1c >> 22) & 1, (int)(C.f1c >> 13) & 1, (int)(C.f7b >> 9) & 1 };
        feature_row("Целочисленные", n, h, 8);
    }
    {
        static const char* const n[] = { "VT-x", "AMD-V", "NX", "страницы 1 ГБ", "RDTSCP", "инвариантный TSC", "Turbo Boost", "HWP", "датчик температуры" };
        int h[] = { (int)(C.f1c >> 5) & 1, (int)(C.e1c >> 2) & 1, (int)(C.e1d >> 20) & 1, (int)(C.e1d >> 26) & 1,
                    (int)(C.e1d >> 27) & 1, (int)(C.e7d >> 8) & 1, (int)(C.f6a >> 1) & 1, (int)(C.f6a >> 7) & 1, (int)C.f6a & 1 };
        feature_row("Платформа", n, h, 9);
    }
    if (((C.f1c >> 28) & 1) && !osx)
        NOTE("AVX и новее есть в процессоре, но overOS их не включает: при переключении задач ядро сохраняет только регистры SSE (fxsave), поэтому программы работают на SSE.");
}

static void page_sensors(void) {
    HEAD("Температура");
    if (s_sens_ok) {
        S(U(KV("Процессор (пакет)"), (uint64_t)s_sens.pkg_c), " °C"); COLOR(temp_color(s_sens.pkg_c, s_sens.tjmax_c));
        if (s_sens.core_c >= 0) { S(U(KV("Ядро (основное)"), (uint64_t)s_sens.core_c), " °C"); COLOR(temp_color(s_sens.core_c, s_sens.tjmax_c)); }
        S(U(KV("Максимум с запуска overInfo"), (uint64_t)s_tmax), " °C"); COLOR(temp_color(s_tmax, s_sens.tjmax_c));
        S(U(KV("Предел (TjMax)"), (uint64_t)s_sens.tjmax_c), " °C");
        S(I(KV("Запас до троттлинга"), s_sens.tjmax_c - s_sens.pkg_c), " °C");
    } else {
        NOTE("Датчика температуры процессора нет (виртуальная машина или неизвестный процессор).");
    }
    if (s_pw_ok && s_pw.gpu_vendor == 0x10DE) {
        sb_t* v = KV("Видеокарта NVIDIA");
        if (s_pw.gpu_temp_c >= 0) { S(U(v, (uint64_t)s_pw.gpu_temp_c), " °C"); COLOR(temp_color(s_pw.gpu_temp_c, 100)); }
        else S(v, s_pw.gpu_boot0 ? "датчик не отвечает" : "спит (выключена для экономии)");
    }

    HEAD("Частота");
    if (s_ci_ok) {
        mhz(KV("Текущая"), s_ci.cur_mhz);
        mhz(KV("Базовая"), s_ci.base_mhz);
        if (s_ci.max_mhz) mhz(KV("Максимальная"), s_ci.max_mhz);
        if (s_ci.base_mhz && s_ci.cur_mhz && s_sens_ok && s_ci.cur_mhz < s_ci.base_mhz * 8 / 10 && s_sens.pkg_c >= s_sens.tjmax_c - 5)
            { NOTE("Частота ниже базовой при высокой температуре — процессор сбрасывает её от перегрева."); COLOR(COL_HOT); }
    }

    HEAD("Энергопотребление");
    if (s_pw_ok && s_pw.rapl) {
        static const char* const k[4] = { "Процессор целиком", "Ядра", "Встроенная графика", "Память (DRAM)" };
        for (int i = 0; i < 4; i++) {
            if (!(s_pw.rapl & (1u << i))) continue;
            sb_t* v = KV(k[i]);
            if (s_watt[i] >= 0) S(F(v, s_watt[i], 1), " Вт"); else S(v, "измеряется...");
        }
        if (s_pw.tdp_mw) S(F(KV("TDP"), s_pw.tdp_mw / 1000.0, 1), " Вт");
        NOTE("По счётчикам энергии RAPL процессора, за последнюю секунду.");
    } else {
        NOTE("Счётчиков энергии (RAPL) нет: старый процессор или виртуальная машина.");
    }

    HEAD("Загрузка");
    {
        sb_t* v = KV("Память");
        SZ(v, s_mem.used / 1024); S(v, " из "); SZ(v, s_mem.total / 1024);
        if (s_mem.total) { S(v, " ("); U(v, s_mem.used * 100 / s_mem.total); S(v, " %)"); }
    }
    if (s_bsp_load >= 0) S(U(KV("Основное ядро (система)"), (uint64_t)s_bsp_load), " %");
    if (s_smp_ok) {
        int k = 0;
        for (int i = 0; i < OV_SMP_MAX; i++) {
            if (s_smp.cpu[i].state == 0) continue;
            char key[40];
            sb_t kk = { key, 0, sizeof key };
            U(S(&kk, "Рабочее ядро "), (uint64_t)++k);
            sb_t* v = KV(key);
            if (s_smp.cpu[i].state == 1) S(v, "свободно");
            else if (s_smp_have_prev) { U(v, (uint64_t)s_core_load[i]); S(v, " %, у программы "); U(v, (uint64_t)s_smp.cpu[i].owner_pid); }
            else S(v, "занято");
        }
    }
}

static void page_board(void) {
    sm_t s;
    if (!s_smb_ok) { NOTE("Таблицы SMBIOS не найдены: прошивка их не оставила."); return; }
    if (sm_find(1, 0, &s)) {
        HEAD("Система");
        sm_kv("Производитель", &s, 4); sm_kv("Модель", &s, 5); sm_kv("Версия", &s, 6);
        sm_kv("Серийный номер", &s, 7); sm_kv("Семейство", &s, 0x1A); sm_kv("Артикул (SKU)", &s, 0x19);
    }
    if (sm_find(2, 0, &s)) {
        HEAD("Системная плата");
        sm_kv("Производитель", &s, 4); sm_kv("Модель", &s, 5); sm_kv("Версия", &s, 6); sm_kv("Серийный номер", &s, 7);
    }
    if (sm_find(3, 0, &s)) {
        HEAD("Корпус");
        const char* t = chassis_name(sm_b(&s, 5));
        if (t) S(KV("Тип"), t);
        sm_kv("Производитель", &s, 4);
    }
    if (sm_find(0, 0, &s)) {
        HEAD("BIOS");
        sm_kv("Производитель", &s, 4); sm_kv("Версия", &s, 5); sm_kv("Дата", &s, 8);
        if (sm_b(&s, 9) != 0xFF) SZ(KV("Размер ПЗУ"), (uint64_t)(sm_b(&s, 9) + 1) * 64);
        if (s.len > 0x15 && sm_b(&s, 0x14) != 0xFF && (sm_b(&s, 0x14) || sm_b(&s, 0x15))) { sb_t* v = KV("Ревизия"); U(v, sm_b(&s, 0x14)); S(v, "."); U(v, sm_b(&s, 0x15)); }
        if (s.len > 0x13) S(KV("UEFI"), (sm_b(&s, 0x13) & 8) ? "поддерживается" : "нет");
        S(KV("Как загружена overOS"), "BIOS (Legacy), с MBR флешки");
    }
    for (int i = 0; sm_find(22, i, &s); i++) {
        HEAD(i ? "Батарея (ещё одна)" : "Батарея");
        sm_kv("Название", &s, 8); sm_kv("Производитель", &s, 5); sm_kv("Дата выпуска", &s, 6);
        const char* chem = battery_chem_name(sm_b(&s, 9));
        if (chem) S(KV("Химия"), chem);
        uint32_t cap = sm_w(&s, 0x0A), mult = s.len > 0x15 && sm_b(&s, 0x15) ? sm_b(&s, 0x15) : 1;
        if (cap) S(U(KV("Проектная ёмкость"), (uint64_t)cap * mult), " мВт·ч");
        if (sm_w(&s, 0x0C)) S(F(KV("Напряжение"), sm_w(&s, 0x0C) / 1000.0, 2), " В");
        NOTE("Это паспортные данные из прошивки; текущий заряд overOS пока не читает (нужен ACPI).");
    }
    HEAD("SMBIOS");
    {
        sb_t* v = KV("Версия");
        U(v, s_smh.major); S(v, "."); U(v, s_smh.minor);
        S(v, s_smh.is64 ? "  (точка входа _SM3_)" : "  (точка входа _SM_)");
        v = KV("Таблица");
        X(S(v, "0x"), s_smh.addr, 0); S(v, ", "); U(v, s_smh.len); S(v, " байт");
    }
}

static void page_memory(void) {
    HEAD("Оперативная память");
    SZ(KV("Всего (доступно системе)"), s_mem.total / 1024);
    SZ(KV("Занято"), s_mem.used / 1024);
    SZ(KV("Свободно"), (s_mem.total - s_mem.used) / 1024);
    sm_t s;
    if (sm_find(16, 0, &s)) {
        HEAD("Массив памяти");
        uint32_t kb = sm_d(&s, 7);
        if (kb == 0x80000000u && s.len >= 0x17) SZ(KV("Максимум на плате"), (uint64_t)sm_d(&s, 0x0F) / 1024);
        else if (kb) SZ(KV("Максимум на плате"), kb);
        if (sm_w(&s, 0x0D)) U(KV("Слотов"), sm_w(&s, 0x0D));
        uint8_t ecc = sm_b(&s, 6);
        S(KV("Коррекция ошибок"), ecc == 3 ? "нет" : ecc == 5 ? "однобитная" : ecc == 6 ? "многобитная" : ecc == 7 ? "CRC" : ecc == 4 ? "чётность" : "нет данных");
    }
    sm_t m;
    int any = 0;
    for (int i = 0; sm_find(17, i, &m); i++) {
        any = 1;
        char key[64];
        sb_t k = { key, 0, sizeof key };
        S(&k, "Слот ");
        if (!sm_put(&k, &m, 0x10)) U(&k, (uint64_t)i + 1);
        if (sm_raw(&m, 0x11) && !placeholder(sm_raw(&m, 0x11))) { S(&k, " · "); sm_put(&k, &m, 0x11); }
        HEAD(key);
        uint32_t mb = dimm_mb(&m);
        if (!mb) { S(KV("Модуль"), "пусто"); COLOR(COL_MUTED); continue; }
        SZ(KV("Объём"), (uint64_t)mb * 1024);
        const char* t = mem_type_name(sm_b(&m, 0x12));
        if (t) S(KV("Тип"), t);
        const char* f = mem_form_name(sm_b(&m, 0x0E));
        if (f) S(KV("Форм-фактор"), f);
        uint16_t sp = sm_w(&m, 0x15), cs = m.len > 0x21 ? sm_w(&m, 0x20) : 0;
        if (sp && sp != 0xFFFF) {
            sb_t* v = KV("Скорость");
            S(U(v, sp), " МТ/с");
            if (cs && cs != sp) { S(v, ", работает на "); S(U(v, cs), " МТ/с"); }
        }
        if (m.len > 0x1A) {
            const char* raw = sm_raw(&m, 0x17);
            const char* vn = mem_vendor_name(raw);
            if (vn) { sb_t* v = KV("Производитель"); S(v, vn); S(v, "  ("); sm_put(v, &m, 0x17); S(v, ")"); }
            else sm_kv("Производитель", &m, 0x17);
            sm_kv("Партномер", &m, 0x1A);
            sm_kv("Серийный номер", &m, 0x18);
        }
        if (sm_w(&m, 0x08) && sm_w(&m, 0x08) != 0xFFFF) {
            sb_t* v = KV("Шина");
            S(U(v, sm_w(&m, 0x0A)), " бит данных");
            if (sm_w(&m, 0x08) > sm_w(&m, 0x0A)) S(v, " + ECC");
        }
        if (m.len > 0x27 && sm_w(&m, 0x26)) S(F(KV("Напряжение"), sm_w(&m, 0x26) / 1000.0, 2), " В");
    }
    if (!any) NOTE("Прошивка не описала модули памяти (в виртуальной машине так бывает).");
}

// ------------------------------------------------------------- монитор (EDID)
static void video_monitor(void) {
    if (!s_vid_ok) return;
    HEAD("Монитор");
    if (!s_vid.edid_ok) {
        NOTE("Монитор не сообщил о себе: BIOS не отдал EDID через VBE/DDC.");
    } else {
        const uint8_t* e = s_vid.edid;
        char name[16] = "";
        for (int d = 54; d <= 108; d += 18) {
            const uint8_t* b = e + d;
            if (b[0] || b[1] || b[3] != 0xFC) continue;
            int n = 0;
            for (int i = 5; i < 18 && b[i] != 0x0A && n < 15; i++) name[n++] = (char)b[i];
            while (n > 0 && name[n - 1] == ' ') n--;
            name[n] = 0;
        }
        uint16_t mf = (uint16_t)(e[8] << 8 | e[9]);
        char pnp[4] = { (char)('@' + ((mf >> 10) & 31)), (char)('@' + ((mf >> 5) & 31)), (char)('@' + (mf & 31)), 0 };
        sb_t* m = KV("Модель");
        S(m, name[0] ? name : "без имени");
        S(S(S(m, "  (производитель "), pnp), ", код ");
        X(m, (uint64_t)(e[10] | e[11] << 8), 4);
        S(m, ")");
        if (s_vid.edid_w) { sb_t* r = KV("Родное разрешение"); U(r, s_vid.edid_w); S(r, " × "); U(r, s_vid.edid_h); }
        if (e[21] && e[22]) {
            sb_t* z = KV("Размер экрана");
            U(z, e[21]); S(z, " × "); U(z, e[22]); S(z, " см, диагональ ");
            double sq = (double)e[21] * e[21] + (double)e[22] * e[22], dg = sq;
            for (int it = 0; it < 40; it++) dg = (dg + sq / dg) / 2;   // корень Ньютоном: libm нет
            F(z, dg / 2.54, 1); S(z, "\"");
        }
        { sb_t* v = KV("Версия EDID"); U(v, e[18]); S(v, "."); U(v, e[19]); }
        S(KV("Подключение"), (e[20] & 0x80) ? "цифровое" : "аналоговое");
    }
    sb_t* c = KV("Как выбран режим");
    S(c, s_vid.source == 1 ? "из /sys/display.cfg (overSettings → Экран)" :
         s_vid.source == 2 ? "родное разрешение монитора (EDID)" :
         s_vid.source == 4 ? "вручную в меню загрузчика" : "автоматически: самый большой до 1920 × 1080");
    U(S(KV("Режимов VBE (32 бит)"), ""), s_vid.count);
}

// ------------------------------------------------------- дисплей Intel (HSW)
static int ig_reg(uint32_t off, uint32_t* v) {
    for (uint32_t i = 0; i < s_ig.nregs && i < OV_IGPU_REGS; i++)
        if (s_ig.regs[i].off == off) { *v = s_ig.regs[i].val; return 1; }
    return 0;
}
static uint32_t IG(uint32_t off) { uint32_t v = 0; ig_reg(off, &v); return v; }

static void video_intel(void) {
    if (!s_ig_ok) return;
    HEAD("Дисплейный движок Intel");
    if (!s_ig.nregs) {
        NOTE((s_ig.pci_cmd & 2) ? "Карта регистров этого поколения overInfo неизвестна (знает Haswell и Broadwell)."
                                : "Декодирование памяти выключено — регистры недоступны.");
        return;
    }
    X(S(KV("Регистры (BAR0)"), "0x"), s_ig.mmio, 8);
    X(S(KV("Окно видеопамяти (BAR2)"), "0x"), s_ig.aperture, 8);
    {
        uint32_t gms = (s_ig.gmch_ctl >> 3) & 0x1F;          // Haswell: по 32 МБ
        sb_t* v = KV("Выделено из ОЗУ (stolen)");
        U(v, gms * 32); S(v, " МБ с 0x"); X(v, s_ig.bdsm & 0xFFF00000u, 8);
        sb_t* g = KV("Таблица GTT");
        U(g, s_ig.gtt_entries); S(g, " записей — окно ");
        U(g, (uint64_t)s_ig.gtt_entries * 4 / 1024); S(g, " МБ");
    }
    uint32_t pw2 = IG(0x45404), pw1 = IG(0x45400);
    sb_t* pw = KV("Power well дисплея");
    S(pw, ((pw1 | pw2) & 0x40000000u) ? "включён" : "выключен");
    S(pw, (pw1 & 0x80000000u) ? " (запросил BIOS)" : (pw2 & 0x80000000u) ? " (запросил драйвер)" : "");
    S(KV("VGA-режим"), (IG(0x41000) & 0x80000000u) ? "выключен" : "включён (картинку выводит VGA-плоскость)");

    static const char* const tn[4] = { "A", "B", "C", "eDP" };
    static const uint32_t tb[4] = { 0x60000, 0x61000, 0x62000, 0x6F000 };
    static const uint32_t pc[4] = { 0x70008, 0x71008, 0x72008, 0x7F008 };
    static const char* const mode[8] = { "HDMI", "DVI", "DisplayPort", "DP MST", "FDI (в PCH)", "?", "?", "?" };
    static const int bpc[8] = { 8, 10, 6, 12, 0, 0, 0, 0 };
    for (int t = 0; t < 4; t++) {
        uint32_t fn = IG(tb[t] + 0x400), conf = IG(pc[t]);
        if (!(fn & 0x80000000u) && !(conf & 0x80000000u)) continue;
        char key[48];
        sb_t k = { key, 0, sizeof key };
        S(S(&k, "Транскодер "), tn[t]);
        sb_t* v = KV(key);
        S(v, (conf & 0x40000000u) ? "работает" : "включён, но стоит");
        S(S(v, ", порт DDI "), (const char*[]){ "A", "B", "C", "D", "E", "?", "?", "?" }[(fn >> 28) & 7]);
        S(S(v, ", "), mode[(fn >> 24) & 7]);
        if (bpc[(fn >> 20) & 7]) { S(v, ", "); U(v, (uint64_t)bpc[(fn >> 20) & 7]); S(v, " бит на канал"); }
        if (t == 3) S(S(v, ", берёт pipe "), ((fn >> 12) & 7) == 5 ? "B" : ((fn >> 12) & 7) == 6 ? "C" : "A");
        uint32_t ht = IG(tb[t]), vt = IG(tb[t] + 0xC);
        sb_t* tm = KV("    тайминги");
        U(tm, (ht & 0xFFFF) + 1); S(tm, " × "); U(tm, (vt & 0xFFFF) + 1);
        S(tm, ", всего "); U(tm, (ht >> 16) + 1); S(tm, " × "); U(tm, (vt >> 16) + 1);
        if (t == 3 || ((fn >> 24) & 7) == 2) {                 // DP: частота пикселей из M/N
            uint32_t lm = IG(tb[t] + 0x40), ln = IG(tb[t] + 0x44);
            if (ln) { S(tm, ", link M/N "); U(tm, lm); S(tm, "/"); U(tm, ln); }
        }
    }
    static const char* const pn[3] = { "A", "B", "C" };
    for (int p = 0; p < 3; p++) {
        uint32_t base = 0x70180 + (uint32_t)p * 0x1000;
        uint32_t ctl = IG(base), src = IG(0x6001C + (uint32_t)p * 0x1000);
        uint32_t pf = IG(0x68080 + (uint32_t)p * 0x800);
        if (!(ctl & 0x80000000u) && !(pf & 0x80000000u)) continue;
        char key[48];
        sb_t k = { key, 0, sizeof key };
        S(S(&k, "Плоскость "), pn[p]);
        sb_t* v = KV(key);
        S(v, (ctl & 0x80000000u) ? "включена" : "выключена");
        S(v, ", источник "); U(v, (src >> 16) + 1); S(v, " × "); U(v, (src & 0xFFFF) + 1);
        uint32_t fmt = (ctl >> 26) & 0xF;
        S(v, fmt == 6 ? ", XRGB 8888" : fmt == 5 ? ", RGB 565" : fmt == 2 ? ", 8 бит палитра" : fmt == 8 ? ", XRGB 2101010" : ", формат ?");
        S(v, (ctl & 0x400) ? ", тайлы X" : ", линейный");
        S(v, ", строка "); U(v, IG(base + 8)); S(v, " байт");
        uint32_t surf = IG(base + 0x1C);
        sb_t* a = KV("    кадр");
        X(S(a, "GTT 0x"), surf, 8);
        uint32_t pte = s_ig.surf_pte[p];
        if (pte & 1) {
            uint64_t phys = (uint64_t)(pte & 0xFFFFF000u) | ((uint64_t)((pte >> 4) & 0xFF) << 32);
            X(S(a, " → память 0x"), phys, 8);
        }
        if (s_disp_ok && s_disp.lfb && s_ig.aperture && s_disp.lfb - (uint32_t)s_ig.aperture == surf)
            S(a, " — это кадр VBE, в который рисует overOS");
        if (pf & 0x80000000u) {
            uint32_t ws = IG(0x68074 + (uint32_t)p * 0x800), wp = IG(0x68070 + (uint32_t)p * 0x800);
            sb_t* f = KV("    масштабирование");
            S(f, "включено, окно "); U(f, ws >> 16); S(f, " × "); U(f, ws & 0xFFFF);
            S(f, " в точке "); U(f, wp >> 16); S(f, ", "); U(f, wp & 0xFFFF);
        }
    }
    {
        uint32_t cc = IG(0x70080 + 0);
        sb_t* c = KV("Аппаратный курсор");
        S(c, ov_hwcursor_available() > 0 ? "используется" : "нет (курсор рисует программа)");
        if (cc) { S(c, ", CURCNTR 0x"); X(c, cc, 2); }
    }
    uint32_t pp = IG(0xC7200);
    S(KV("Питание панели"), (pp & 0x80000000u) ? "включено" : "выключено");
    uint32_t pwm2 = IG(0xC8254);
    if (pwm2 >> 16) {
        sb_t* b = KV("Подсветка (PWM PCH)");
        U(b, (uint64_t)(pwm2 & 0xFFFF) * 100 / (pwm2 >> 16)); S(b, " %, период "); U(b, pwm2 >> 16);
    }
    {
        ov_display_info_t di;
        if (ov_display_info(&di) == 0 && di.kind == 2)
            NOTE("overOS меняет разрешение через этот движок на лету (размер источника pipe и panel fitter — overSettings → «Экран»). Тайминги панели, PLL и линию eDP оставляет такими, как их настроил BIOS.");
        else
            NOTE("Драйвер overOS не взялся за этот движок (состояние не то, что он понимает): картинку выводит режим VBE, который настроил BIOS.");
    }
    HEAD("Регистры дисплея Intel");
    for (uint32_t i = 0; i < s_ig.nregs && i < OV_IGPU_REGS; i++) {
        char key[16];
        sb_t k = { key, 0, sizeof key };
        X(S(&k, "0x"), s_ig.regs[i].off, 5);
        X(S(KV(key), "0x"), s_ig.regs[i].val, 8);
    }
    for (int p = 0; p < 3; p++)
        if (s_ig.surf_pte[p]) {
            char key[24];
            sb_t k = { key, 0, sizeof key };
            S(S(&k, "GTT кадра "), pn[p]);
            X(S(KV(key), "0x"), s_ig.surf_pte[p], 8);
        }
}

static void page_video(void) {
    int n = 0;
    for (int i = 0; i < s_npci; i++) {
        const ov_pci_dev_t* d = &s_pci[i];
        if (d->cls != 0x03) continue;
        n++;
        char key[64];
        sb_t k = { key, 0, sizeof key };
        pci_name(&k, d);
        HEAD(key);
        const char* v = pci_vendor_name(d->vendor);
        S(KV("Производитель"), v ? v : "неизвестен");
        const char* dn = pci_device_name(d->vendor, d->device);
        S(KV("Модель"), dn ? dn : "нет в таблице overInfo");
        S(KV("Тип"), pci_class_name(d->cls, d->sub, d->progif));
        sb_t* id = KV("Идентификатор PCI");
        pci_ids(id, d);
        if (d->sub_vendor) { S(id, ", подсистема "); X(id, d->sub_vendor, 4); S(id, ":"); X(id, d->sub_device, 4); }
        X(S(id, ", ревизия "), d->rev, 2);
        pci_addr(KV("Адрес на шине"), d);
        if (d->link_width) pcie_link(KV("Подключение"), d);
        int on = (d->command & 2) != 0;
        S(KV("Состояние"), on ? "включена" : "выключена (прошивка отключила декодирование памяти)");
        if (!on) COLOR(COL_MUTED);
        // Через какую карту идёт картинка: её кадр (VBE) лежит в окне одного из BAR
        if (s_disp_ok && s_disp.lfb)
            for (int b = 0; b < 6; b++) {
                uint32_t bar = d->bar[b] & ~0xFu;
                if (!(d->bar[b] & 1) && bar && s_disp.lfb >= bar && (uint64_t)s_disp.lfb - bar < 0x10000000ull) {
                    S(KV("Вывод изображения"), "да — кадр overOS в её памяти"); COLOR(COL_GOOD);
                    break;
                }
            }
        if (d->vendor == 0x10DE && s_pw_ok) {
            if (s_pw.gpu_boot0) {
                uint32_t chip = (s_pw.gpu_boot0 >> 20) & 0x1FF;
                sb_t* a = KV("Архитектура");
                S(a, nv_arch_name(chip));
                const char* cn = nv_chip_name(chip);
                S(a, ", чип "); if (cn) S(a, cn); else X(S(a, "NV"), chip, 3);
                if (s_pw.gpu_temp_c >= 0) { S(U(KV("Температура"), (uint64_t)s_pw.gpu_temp_c), " °C"); COLOR(temp_color(s_pw.gpu_temp_c, 100)); }
            } else {
                NOTE("Карта спит (Optimus): прошивка выключает её, пока нет драйвера. Будить её overInfo не станет.");
            }
        }
        for (int b = 0; b < 6; b++) {
            if (!d->bar[b]) continue;
            char bk[16];
            sb_t kb = { bk, 0, sizeof bk };
            U(S(&kb, "BAR"), (uint64_t)b);
            sb_t* bv = KV(bk);
            if (d->bar[b] & 1) { X(S(bv, "порты 0x"), d->bar[b] & ~3u, 4); }
            else {
                uint64_t a = d->bar[b] & ~0xFull;
                int is64 = ((d->bar[b] >> 1) & 3) == 2;
                if (is64 && b < 5) { a |= (uint64_t)d->bar[b + 1] << 32; }
                X(S(bv, "память 0x"), a, 8);
                S(bv, is64 ? ", 64 бит" : ", 32 бит");
                if (d->bar[b] & 8) S(bv, ", с предвыборкой");
                if (is64) b++;
            }
        }
    }
    if (!n) NOTE("Видеоадаптеров на шине PCI не найдено.");
    HEAD("Видеорежим (VBE)");
    if (!s_disp_ok) { NOTE("Загрузчик не оставил сведений о видеорежиме."); return; }
    { sb_t* v = KV("Разрешение"); U(v, s_disp.width); S(v, " × "); U(v, s_disp.height); }
    S(U(KV("Цветность"), s_disp.bpp), " бит на пиксель");
    S(U(KV("Строка кадра"), s_disp.pitch), " байт");
    X(S(KV("Кадр в памяти"), "0x"), s_disp.lfb, 8);
    S(KV("Запись в кадр"), s_disp.wc ? "write-combining (быстро)" : "без кеширования (медленно)");
    if (!s_disp.wc) COLOR(COL_WARM);
    if (s_disp.vram_kb) SZ(KV("Видеопамять (по VBE)"), s_disp.vram_kb);
    if (s_disp.vbe_version) { sb_t* v = KV("Версия VBE"); U(v, s_disp.vbe_version >> 8); S(v, "."); U(v, s_disp.vbe_version & 0xFF); }
    if (s_disp.oem[0]) S(KV("BIOS видеокарты"), s_disp.oem);
    if (s_disp.vendor[0]) S(KV("Производитель (VBE)"), s_disp.vendor);
    if (s_disp.product[0]) S(KV("Продукт (VBE)"), s_disp.product);
    video_monitor();
    video_intel();
}

static void page_storage(void) {
    ov_diskinfo_t di;
    ov_memset(&di, 0, sizeof di);
    ov_diskinfo(&di);
    if (di.total_mb) {
        HEAD("Системный раздел (FAT32)");
        SZ(KV("Размер"), di.total_mb * 1024);
        SZ(KV("Занято"), di.used_mb * 1024);
        SZ(KV("Свободно"), (di.total_mb - di.used_mb) * 1024);
        SZ(KV("Прочитано с загрузки"), di.read_kb);
        SZ(KV("Записано с загрузки"), di.write_kb);
    }
    ov_mount_t mt[16];
    int nm = ov_mounts(mt, 16);
    for (int i = 0; i < nm; i++) {
        HEAD((mt[i].flags & OV_MOUNT_ROOT) ? "Том системы" : "Съёмный том");
        S(KV("Путь"), mt[i].path[0] ? mt[i].path : "/");
        if (mt[i].label[0]) S(KV("Метка"), mt[i].label);
        if (mt[i].dev[0]) S(KV("Устройство"), mt[i].dev);
        SZ(KV("Размер накопителя"), (uint64_t)mt[i].size_mb * 1024);
    }
    HEAD("Контроллеры");
    int n = 0;
    for (int i = 0; i < s_npci; i++) {
        const ov_pci_dev_t* d = &s_pci[i];
        if (d->cls != 0x01 && !(d->cls == 0x0C && d->sub == 0x03)) continue;
        sb_t* v = KV(pci_class_name(d->cls, d->sub, d->progif));
        pci_name(v, d);
        n++;
    }
    if (!n) NOTE("Контроллеров накопителей на шине не найдено.");
    NOTE("overOS работает с флешками через USB (EHCI и xHCI). Диски SATA и NVMe она пока не читает.");
}

static void page_pci(void) {
    HEAD("Устройства на шине PCI");
    for (int i = 0; i < s_npci; i++) {
        const ov_pci_dev_t* d = &s_pci[i];
        char key[16];
        sb_t k = { key, 0, sizeof key };
        pci_addr(&k, d);
        sb_t* v = KV(key);
        S(v, pci_class_name(d->cls, d->sub, d->progif)); S(v, ": ");
        pci_name(v, d); S(v, " "); pci_ids(v, d);
        if (d->rev) { S(v, " (rev "); X(v, d->rev, 2); S(v, ")"); }
        if (d->link_width) { S(v, ", "); pcie_link(v, d); }
    }
    { sb_t* v = KV("Всего"); U(v, (uint64_t)s_npci); S(v, " функций"); }
    NOTE("Имена моделей — из встроенной таблицы overInfo; для остальных показаны производитель и класс, как у lspci без базы pci.ids.");
}

static void page_system(void) {
    HEAD("overOS");
    if (s_ki_ok) {
        S(KV("Система"), s_ki.name);
        S(KV("Версия"), s_ki.version);
        S(KV("Архитектура"), s_ki.arch);
    }
    ov_user_t u;
    if (ov_getpwuid(ov_getuid(), &u) == 1) {
        sb_t* v = KV("Пользователь");
        S(v, u.name); S(v, " (uid "); U(v, (uint64_t)ov_getuid()); S(v, ")");
    }
    uptime(KV("С включения"), ov_ms());
    if (s_nproc > 0) U(KV("Задач"), (uint64_t)s_nproc);
    if (s_smp_ok) {
        sb_t* v = KV("Ядер процессора в работе");
        U(v, (uint64_t)s_smp.online + 1); S(v, " (одно — система, остальные — рабочие для программ)");
    }
    S(KV("Загрузка"), "BIOS (Legacy) → MBR → stage2 → ядро");
    S(KV("Набор регистров программ"), "SSE (fxsave при переключении задач и входе в ядро)");
    HEAD("Об overInfo");
    NOTE("Сведения о железе в духе AIDA64 и HWiNFO. Ядро отдаёт сырые данные (сисколл 144: SMBIOS, PCI, счётчики энергии, видеорежим), а называет и раскладывает их эта программа. Отчёт сохраняется кнопкой слева, в домашнюю папку.");
}

void page_build(int page, rows_t* out) {
    s_out = out;
    out->n = 0;
    switch (page) {
        case PG_SUMMARY: page_summary(); break;
        case PG_CPU:     page_cpu(); break;
        case PG_SENSORS: page_sensors(); break;
        case PG_BOARD:   page_board(); break;
        case PG_MEMORY:  page_memory(); break;
        case PG_VIDEO:   page_video(); break;
        case PG_STORAGE: page_storage(); break;
        case PG_PCI:     page_pci(); break;
        case PG_SYSTEM:  page_system(); break;
        default: break;
    }
}
