// =============================================================================
// names.c — таблицы имён (см. names.h).
// =============================================================================

#include "names.h"

typedef struct { uint16_t id; const char* name; } vname_t;
typedef struct { uint16_t vendor, device; const char* name; } dname_t;

static const vname_t s_vendors[] = {
    { 0x8086, "Intel" },        { 0x8087, "Intel" },        { 0x10DE, "NVIDIA" },
    { 0x1002, "AMD (ATI)" },    { 0x1022, "AMD" },          { 0x10EC, "Realtek" },
    { 0x168C, "Qualcomm Atheros" }, { 0x1969, "Qualcomm Atheros" }, { 0x14E4, "Broadcom" },
    { 0x1B21, "ASMedia" },      { 0x1106, "VIA" },          { 0x1039, "SiS" },
    { 0x11AB, "Marvell" },      { 0x1B4B, "Marvell" },      { 0x144D, "Samsung" },
    { 0x1179, "Toshiba" },      { 0x1C5C, "SK hynix" },     { 0x1987, "Phison" },
    { 0x15B7, "SanDisk" },      { 0x1217, "O2 Micro" },     { 0x1180, "Ricoh" },
    { 0x104C, "Texas Instruments" }, { 0x1912, "Renesas" }, { 0x1033, "NEC" },
    { 0x12D8, "Pericom" },      { 0x1D6A, "Aquantia" },     { 0x197B, "JMicron" },
    { 0x1234, "QEMU (Bochs)" }, { 0x1B36, "Red Hat (QEMU)" }, { 0x1AF4, "Red Hat (virtio)" },
    { 0x15AD, "VMware" },       { 0x80EE, "VirtualBox" },   { 0x1414, "Microsoft" },
    { 0x5333, "S3" },           { 0x102B, "Matrox" },       { 0x1013, "Cirrus Logic" },
    { 0x14C3, "MediaTek" },     { 0x17CB, "Qualcomm" },     { 0x1814, "Ralink" },
};

static const dname_t s_devices[] = {
    // Haswell-ULT и платформа 8-й серии (ноутбуки 2013–2014 года)
    { 0x8086, 0x0A04, "Haswell-ULT DRAM Controller" },
    { 0x8086, 0x0A0C, "Haswell-ULT HD Audio Controller" },
    { 0x8086, 0x0A16, "HD Graphics 4400" },
    { 0x8086, 0x0A1E, "HD Graphics 4200" },
    { 0x8086, 0x0A26, "HD Graphics 5000" },
    { 0x8086, 0x0A2E, "Iris Graphics 5100" },
    { 0x8086, 0x0A03, "Haswell-ULT Thermal Subsystem" },
    { 0x8086, 0x9C24, "8 Series Thermal" },
    { 0x8086, 0x9C03, "8 Series SATA Controller (AHCI)" },
    { 0x8086, 0x9C20, "8 Series HD Audio Controller" },
    { 0x8086, 0x9C22, "8 Series SMBus Controller" },
    { 0x8086, 0x9C26, "8 Series USB EHCI #1" },
    { 0x8086, 0x9C31, "8 Series USB xHCI HC" },
    { 0x8086, 0x9C3A, "8 Series HECI #0 (ME)" },
    { 0x8086, 0x9C43, "8 Series LPC Controller" },
    { 0x8086, 0x9C10, "8 Series PCI Express Root Port 1" },
    { 0x8086, 0x9C12, "8 Series PCI Express Root Port 2" },
    { 0x8086, 0x9C14, "8 Series PCI Express Root Port 3" },
    { 0x8086, 0x9C16, "8 Series PCI Express Root Port 4" },
    { 0x8086, 0x9C18, "8 Series PCI Express Root Port 5" },
    { 0x8086, 0x9C1A, "8 Series PCI Express Root Port 6" },
    // Встроенная графика Intel
    { 0x8086, 0x0102, "HD Graphics 2000" },
    { 0x8086, 0x0112, "HD Graphics 3000" },
    { 0x8086, 0x0116, "HD Graphics 3000" },
    { 0x8086, 0x0126, "HD Graphics 3000" },
    { 0x8086, 0x0152, "HD Graphics 2500" },
    { 0x8086, 0x0162, "HD Graphics 4000" },
    { 0x8086, 0x0166, "HD Graphics 4000" },
    { 0x8086, 0x0412, "HD Graphics 4600" },
    { 0x8086, 0x0416, "HD Graphics 4600" },
    { 0x8086, 0x1616, "HD Graphics 5500" },
    { 0x8086, 0x1626, "HD Graphics 6000" },
    { 0x8086, 0x1916, "HD Graphics 520" },
    { 0x8086, 0x1912, "HD Graphics 530" },
    { 0x8086, 0x5916, "HD Graphics 620" },
    { 0x8086, 0x5912, "HD Graphics 630" },
    { 0x8086, 0x5917, "UHD Graphics 620" },
    { 0x8086, 0x3EA0, "UHD Graphics 620" },
    { 0x8086, 0x3E92, "UHD Graphics 630" },
    { 0x8086, 0x3E9B, "UHD Graphics 630" },
    { 0x8086, 0x9A49, "Iris Xe Graphics" },
    { 0x8086, 0x46A6, "Iris Xe Graphics" },
    // NVIDIA
    { 0x10DE, 0x1341, "GeForce 840M" },
    { 0x10DE, 0x1340, "GeForce 830M" },
    // Беспроводные и проводные сети
    { 0x168C, 0x0036, "QCA9565 / AR9565 Wireless Network Adapter" },
    { 0x168C, 0x0034, "AR9462 Wireless Network Adapter" },
    { 0x168C, 0x0032, "AR9485 Wireless Network Adapter" },
    { 0x168C, 0x003E, "QCA6174 802.11ac Wireless Network Adapter" },
    { 0x10EC, 0x8168, "RTL8111/8168 PCI Express Gigabit Ethernet" },
    { 0x10EC, 0x8136, "RTL810xE PCI Express Fast Ethernet" },
    { 0x10EC, 0x5229, "RTS5229 PCI Express Card Reader" },
    { 0x10EC, 0x5287, "RTL8411B PCI Express Card Reader" },
    { 0x10EC, 0x5227, "RTS5227 PCI Express Card Reader" },
    // Виртуальные машины (QEMU, VMware, VirtualBox)
    { 0x1234, 0x1111, "QEMU Standard VGA" },
    { 0x8086, 0x1237, "440FX — 82441FX PMC [Natoma]" },
    { 0x8086, 0x7000, "82371SB PIIX3 ISA" },
    { 0x8086, 0x7010, "82371SB PIIX3 IDE" },
    { 0x8086, 0x7020, "82371SB PIIX3 USB (UHCI)" },
    { 0x8086, 0x7113, "82371AB/EB/MB PIIX4 ACPI" },
    { 0x8086, 0x100E, "82540EM Gigabit Ethernet (e1000)" },
    { 0x8086, 0x10D3, "82574L Gigabit Network Connection" },
    { 0x8086, 0x2668, "82801FB HD Audio (ICH6)" },
    { 0x8086, 0x293E, "82801I HD Audio (ICH9)" },
    { 0x8086, 0x24CD, "82801DB USB2 EHCI (ICH4)" },
    { 0x8086, 0x293A, "82801I USB2 EHCI #1 (ICH9)" },
    { 0x8086, 0x29C0, "82G33/G31/P35/P31 DRAM Controller" },
    { 0x8086, 0x2918, "82801IB LPC Interface (ICH9)" },
    { 0x8086, 0x2922, "82801IR SATA Controller (AHCI)" },
    { 0x8086, 0x2930, "82801I SMBus Controller (ICH9)" },
    { 0x1B36, 0x000D, "QEMU xHCI Host Controller" },
    { 0x1B36, 0x0100, "QXL paravirtual graphic card" },
    { 0x1AF4, 0x1000, "Virtio network device" },
    { 0x1AF4, 0x1001, "Virtio block device" },
    { 0x1AF4, 0x1050, "Virtio GPU" },
    { 0x15AD, 0x0405, "SVGA II Adapter" },
    { 0x80EE, 0xBEEF, "VirtualBox Graphics Adapter" },
};

const char* pci_vendor_name(uint16_t vendor) {
    for (unsigned i = 0; i < sizeof s_vendors / sizeof s_vendors[0]; i++)
        if (s_vendors[i].id == vendor) return s_vendors[i].name;
    return 0;
}

const char* pci_device_name(uint16_t vendor, uint16_t device) {
    for (unsigned i = 0; i < sizeof s_devices / sizeof s_devices[0]; i++)
        if (s_devices[i].vendor == vendor && s_devices[i].device == device) return s_devices[i].name;
    return 0;
}

const char* pci_class_name(uint8_t cls, uint8_t sub, uint8_t progif) {
    switch (cls) {
        case 0x00: return sub == 0x01 ? "VGA-устройство" : "Устройство";
        case 0x01:
            switch (sub) {
                case 0x00: return "Контроллер SCSI";
                case 0x01: return "Контроллер IDE";
                case 0x05: return "Контроллер ATA";
                case 0x06: return progif == 0x01 ? "Контроллер SATA (AHCI)" : "Контроллер SATA";
                case 0x07: return "Контроллер SAS";
                case 0x08: return "Контроллер NVMe";
                default:   return "Контроллер накопителей";
            }
        case 0x02:
            switch (sub) {
                case 0x00: return "Контроллер Ethernet";
                case 0x80: return "Сетевой контроллер";
                default:   return "Сетевой контроллер";
            }
        case 0x03:
            switch (sub) {
                case 0x00: return "VGA-совместимый видеоадаптер";
                case 0x02: return "3D-контроллер";
                default:   return "Видеоадаптер";
            }
        case 0x04:
            switch (sub) {
                case 0x01: return "Аудиоустройство";
                case 0x03: return "Звук High Definition Audio";
                default:   return "Мультимедийное устройство";
            }
        case 0x05: return "Контроллер памяти";
        case 0x06:
            switch (sub) {
                case 0x00: return "Хост-мост";
                case 0x01: return "Мост ISA (LPC)";
                case 0x04: return "Мост PCI-PCI";
                case 0x07: return "Мост CardBus";
                default:   return "Мост";
            }
        case 0x07: return sub == 0x00 ? "Последовательный порт" : "Коммуникационный контроллер";
        case 0x08: return sub == 0x05 ? "Контроллер SD" : "Системное устройство";
        case 0x09: return "Устройство ввода";
        case 0x0C:
            switch (sub) {
                case 0x03:
                    switch (progif) {
                        case 0x00: return "Контроллер USB 1.1 (UHCI)";
                        case 0x10: return "Контроллер USB 1.1 (OHCI)";
                        case 0x20: return "Контроллер USB 2.0 (EHCI)";
                        case 0x30: return "Контроллер USB 3.0 (xHCI)";
                        default:   return "Контроллер USB";
                    }
                case 0x05: return "Контроллер SMBus";
                case 0x00: return "Контроллер FireWire";
                default:   return "Контроллер шины";
            }
        case 0x0D: return sub == 0x11 ? "Bluetooth" : "Беспроводной контроллер";
        case 0x10: return "Криптоконтроллер";
        case 0x11: return sub == 0x80 ? "Контроллер датчиков" : "Сигнальный процессор";
        case 0x12: return "Ускоритель вычислений";
        default:   return "Устройство";
    }
}

// --------------------------------------------------------------- процессоры
typedef struct { uint8_t model; const char* name; const char* process; } cpu_name_t;

static const cpu_name_t s_intel6[] = {
    { 0x0F, "Merom", "65 нм" },        { 0x16, "Merom", "65 нм" },
    { 0x17, "Penryn", "45 нм" },       { 0x1D, "Dunnington", "45 нм" },
    { 0x1A, "Nehalem", "45 нм" },      { 0x1E, "Nehalem (Lynnfield)", "45 нм" },
    { 0x1F, "Nehalem", "45 нм" },      { 0x2E, "Nehalem-EX", "45 нм" },
    { 0x25, "Westmere", "32 нм" },     { 0x2C, "Westmere-EP", "32 нм" },
    { 0x2F, "Westmere-EX", "32 нм" },
    { 0x2A, "Sandy Bridge", "32 нм" }, { 0x2D, "Sandy Bridge-E", "32 нм" },
    { 0x3A, "Ivy Bridge", "22 нм" },   { 0x3E, "Ivy Bridge-E", "22 нм" },
    { 0x3C, "Haswell", "22 нм" },      { 0x3F, "Haswell-E", "22 нм" },
    { 0x45, "Haswell-ULT", "22 нм" },  { 0x46, "Haswell (Crystal Well)", "22 нм" },
    { 0x3D, "Broadwell", "14 нм" },    { 0x47, "Broadwell-H", "14 нм" },
    { 0x4F, "Broadwell-E", "14 нм" },  { 0x56, "Broadwell-DE", "14 нм" },
    { 0x4E, "Skylake (мобильный)", "14 нм" }, { 0x5E, "Skylake", "14 нм" },
    { 0x55, "Skylake-SP / Cascade Lake", "14 нм" },
    { 0x66, "Cannon Lake", "10 нм" },
    { 0xA5, "Comet Lake", "14 нм" },   { 0xA6, "Comet Lake", "14 нм" },
    { 0x7D, "Ice Lake", "10 нм" },     { 0x7E, "Ice Lake (мобильный)", "10 нм" },
    { 0x6A, "Ice Lake-SP", "10 нм" },  { 0x6C, "Ice Lake-SP", "10 нм" },
    { 0x8C, "Tiger Lake", "10 нм SuperFin" }, { 0x8D, "Tiger Lake-H", "10 нм SuperFin" },
    { 0xA7, "Rocket Lake", "14 нм" },
    { 0x97, "Alder Lake", "Intel 7" }, { 0x9A, "Alder Lake (мобильный)", "Intel 7" },
    { 0xB7, "Raptor Lake", "Intel 7" }, { 0xBA, "Raptor Lake", "Intel 7" }, { 0xBF, "Raptor Lake", "Intel 7" },
    { 0xAA, "Meteor Lake", "Intel 4" }, { 0xAC, "Meteor Lake", "Intel 4" },
    { 0xBD, "Lunar Lake", "TSMC N3B" }, { 0xC5, "Arrow Lake", "TSMC N3B" }, { 0xC6, "Arrow Lake", "TSMC N3B" },
    { 0x8F, "Sapphire Rapids", "Intel 7" }, { 0xCF, "Emerald Rapids", "Intel 7" },
    { 0x1C, "Atom (Bonnell)", "45 нм" }, { 0x26, "Atom (Bonnell)", "45 нм" },
    { 0x36, "Atom (Saltwell)", "32 нм" },
    { 0x37, "Atom (Silvermont)", "22 нм" }, { 0x4D, "Atom (Silvermont)", "22 нм" },
    { 0x4C, "Atom (Airmont)", "14 нм" },
    { 0x5C, "Goldmont (Apollo Lake)", "14 нм" }, { 0x5F, "Goldmont (Denverton)", "14 нм" },
    { 0x7A, "Goldmont Plus (Gemini Lake)", "14 нм" },
    { 0x86, "Tremont (Snow Ridge)", "10 нм" }, { 0x96, "Tremont (Elkhart Lake)", "10 нм" },
    { 0x9C, "Tremont (Jasper Lake)", "10 нм" },
    { 0xBE, "Gracemont (Alder Lake-N)", "Intel 7" },
};

const char* cpu_codename(int intel, int family, int model, int stepping, const char** process) {
    *process = 0;
    if (intel) {
        if (family != 6) return family == 15 ? "NetBurst (Pentium 4)" : 0;
        // У Kaby/Coffee/Whiskey/Comet Lake одна модель на несколько поколений — различает степпинг
        if (model == 0x8E) {
            *process = "14 нм";
            if (stepping <= 9) return "Kaby Lake (мобильный)";
            if (stepping == 10) return "Kaby Lake R";
            if (stepping == 11) return "Whiskey Lake";
            return "Comet Lake (мобильный)";
        }
        if (model == 0x9E) { *process = "14 нм"; return stepping <= 9 ? "Kaby Lake" : "Coffee Lake"; }
        for (unsigned i = 0; i < sizeof s_intel6 / sizeof s_intel6[0]; i++)
            if (s_intel6[i].model == model) { *process = s_intel6[i].process; return s_intel6[i].name; }
        return 0;
    }
    switch (family) {
        case 0x0F: *process = "90–65 нм"; return "K8 (Athlon 64)";
        case 0x10: *process = "45 нм"; return "K10 (Phenom)";
        case 0x12: *process = "32 нм"; return "Llano";
        case 0x14: *process = "40 нм"; return "Bobcat";
        case 0x15:
            if (model < 0x10) { *process = "32 нм"; return "Bulldozer"; }
            if (model < 0x30) { *process = "32 нм"; return "Piledriver"; }
            if (model < 0x60) { *process = "28 нм"; return "Steamroller"; }
            *process = "28 нм"; return "Excavator";
        case 0x16: *process = "28 нм"; return model < 0x30 ? "Jaguar" : "Puma";
        case 0x17:
            if (model == 0x08 || model == 0x18) { *process = "12 нм"; return "Zen+"; }
            if (model < 0x30) { *process = "14 нм"; return "Zen"; }
            *process = "7 нм"; return "Zen 2";
        case 0x19:
            if ((model >= 0x10 && model <= 0x1F) || (model >= 0x60 && model <= 0x7F) || (model >= 0xA0 && model <= 0xAF)) {
                *process = "5 нм"; return "Zen 4";
            }
            if (model >= 0x40 && model <= 0x4F) { *process = "6 нм"; return "Zen 3+"; }
            *process = "7 нм"; return "Zen 3";
        case 0x1A: *process = "4–3 нм"; return "Zen 5";
        default: return 0;
    }
}

const char* nv_arch_name(uint32_t chip) {
    if (chip < 0x0C0) return "Tesla или старше";
    if (chip < 0x0E0) return "Fermi";
    if (chip < 0x110) return "Kepler";
    if (chip < 0x130) return "Maxwell";
    if (chip < 0x140) return "Pascal";
    if (chip < 0x160) return "Volta";
    if (chip < 0x170) return "Turing";
    if (chip < 0x180) return "Ampere";
    if (chip < 0x1A0) return "Ada Lovelace";
    if (chip < 0x1B0) return "Hopper";
    return "Blackwell или новее";
}

const char* nv_chip_name(uint32_t chip) {
    static const struct { uint16_t c; const char* n; } t[] = {
        { 0x0E4, "GK104" }, { 0x0E6, "GK106" }, { 0x0E7, "GK107" }, { 0x0F0, "GK110" },
        { 0x106, "GK208B" }, { 0x108, "GK208" },
        { 0x117, "GM107" }, { 0x118, "GM108" }, { 0x120, "GM200" }, { 0x124, "GM204" }, { 0x126, "GM206" },
        { 0x132, "GP102" }, { 0x134, "GP104" }, { 0x136, "GP106" }, { 0x137, "GP107" }, { 0x138, "GP108" },
        { 0x162, "TU102" }, { 0x164, "TU104" }, { 0x166, "TU106" }, { 0x167, "TU117" }, { 0x168, "TU116" },
        { 0x172, "GA102" }, { 0x174, "GA104" }, { 0x176, "GA106" }, { 0x177, "GA107" },
        { 0x192, "AD102" }, { 0x193, "AD103" }, { 0x194, "AD104" }, { 0x196, "AD106" }, { 0x197, "AD107" },
    };
    for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++) if (t[i].c == chip) return t[i].n;
    return 0;
}

// ------------------------------------------------------------------- SMBIOS
const char* mem_vendor_name(const char* s) {
    // Часто прошивка пишет не имя, а код JEDEC (банк + номер): "802C0000802C"
    static const struct { const char* code; const char* name; } t[] = {
        { "80CE", "Samsung" }, { "00CE", "Samsung" }, { "80AD", "SK hynix" }, { "00AD", "SK hynix" },
        { "802C", "Micron" },  { "002C", "Micron" },  { "859B", "Crucial" }, { "059B", "Crucial" },
        { "0198", "Kingston" }, { "8198", "Kingston" }, { "029E", "Corsair" }, { "829E", "Corsair" },
        { "04CB", "A-DATA" },  { "84CB", "A-DATA" },  { "04F1", "Team Group" }, { "84F1", "Team Group" },
        { "0443", "Ramaxel" }, { "8443", "Ramaxel" }, { "014F", "Transcend" }, { "814F", "Transcend" },
        { "04CD", "G.Skill" }, { "84CD", "G.Skill" }, { "8551", "Qimonda" }, { "80C1", "Infineon" },
        { "0194", "Smart Modular" }, { "8394", "Mushkin" }, { "86F1", "Patriot" }, { "8502", "Patriot" },
    };
    if (!s) return 0;
    char up[5];
    int i;
    for (i = 0; i < 4 && s[i]; i++) up[i] = (s[i] >= 'a' && s[i] <= 'f') ? (char)(s[i] - 32) : s[i];
    up[i] = 0;
    if (i < 4) return 0;
    for (unsigned k = 0; k < sizeof t / sizeof t[0]; k++) {
        const char* c = t[k].code;
        if (up[0] == c[0] && up[1] == c[1] && up[2] == c[2] && up[3] == c[3]) return t[k].name;
    }
    return 0;
}

const char* mem_type_name(uint8_t t) {
    switch (t) {
        case 0x07: return "RAM";
        case 0x0F: return "SDRAM";
        case 0x12: return "DDR";
        case 0x13: return "DDR2";
        case 0x14: return "DDR2 FB-DIMM";
        case 0x18: return "DDR3";
        case 0x1A: return "DDR4";
        case 0x1B: return "LPDDR";
        case 0x1C: return "LPDDR2";
        case 0x1D: return "LPDDR3";
        case 0x1E: return "LPDDR4";
        case 0x22: return "DDR5";
        case 0x23: return "LPDDR5";
        default:   return 0;
    }
}

const char* mem_form_name(uint8_t f) {
    switch (f) {
        case 0x09: return "DIMM";
        case 0x0B: return "распаяна на плате";
        case 0x0D: return "SO-DIMM";
        case 0x0F: return "FB-DIMM";
        case 0x10: return "Die";
        default:   return 0;
    }
}

const char* chassis_name(uint8_t t) {
    switch (t & 0x7F) {
        case 0x03: return "настольный компьютер";
        case 0x04: return "низкопрофильный настольный";
        case 0x06: return "мини-башня";
        case 0x07: return "башня";
        case 0x08: return "портативный";
        case 0x09: return "ноутбук (laptop)";
        case 0x0A: return "ноутбук (notebook)";
        case 0x0B: return "карманный";
        case 0x0D: return "моноблок";
        case 0x0E: return "субноутбук";
        case 0x11: return "сервер";
        case 0x17: return "стоечный сервер";
        case 0x1E: return "планшет";
        case 0x1F: return "трансформер";
        case 0x20: return "ноутбук со съёмной клавиатурой";
        case 0x23: return "мини-ПК";
        case 0x24: return "Stick PC";
        case 0x01: return "другой";
        default:   return 0;
    }
}

const char* battery_chem_name(uint8_t c) {
    switch (c) {
        case 0x03: return "свинцово-кислотная";
        case 0x04: return "никель-кадмиевая";
        case 0x05: return "никель-металлгидридная";
        case 0x06: return "литий-ионная";
        case 0x07: return "цинк-воздушная";
        case 0x08: return "литий-полимерная";
        default:   return 0;
    }
}
