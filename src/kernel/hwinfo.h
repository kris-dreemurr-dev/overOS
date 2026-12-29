#ifndef HWINFO_H
#define HWINFO_H
// hwinfo.h — сведения о железе для программ (сисколл 144, см. hwinfo.c).
//
// Раскладки совпадают с ov_smbios_hdr_t / ov_pci_dev_t / ov_hw_power_t в
// ovos.h: структуры копируются в Ring 3 как есть.

#include <stdint.h>
#include "../boot/bootvideo.h"

#define HW_SMBIOS  0      // заголовок + сырая таблица SMBIOS (разбирает программа)
#define HW_PCI     1      // все функции на шине PCI
#define HW_POWER   2      // микрокод, счётчики энергии RAPL, датчик дискретной видеокарты
#define HW_DISPLAY 3      // видеорежим и видеоадаптер по VBE (как его увидел загрузчик)
#define HW_VIDEO   4      // hw_video_t: список режимов, EDID монитора, почему выбран этот режим
#define HW_IGPU    5      // hw_igpu_t: регистры дисплейного движка встроенной графики Intel (только чтение)

typedef struct {
    uint8_t  major, minor, docrev, is64;   // версия; is64 — точка входа _SM3_
    uint32_t len;                          // байт таблицы (после заголовка)
    uint32_t count;                        // структур (0 — неизвестно, у _SM3_ его нет)
    uint32_t addr;                         // физический адрес таблицы (младшие 32 бита)
} hw_smbios_hdr_t;

typedef struct {
    uint8_t  bus, dev, fn, hdr;            // hdr — тип заголовка (0 устройство, 1 мост)
    uint8_t  cls, sub, progif, rev;
    uint16_t vendor, device, sub_vendor, sub_device;
    uint16_t command, status;
    uint8_t  irq;
    uint8_t  link_gen, link_width;         // PCIe: текущие скорость (1..6) и ширина, 0 — не PCIe
    uint8_t  link_max_gen, link_max_width;
    uint8_t  pad[3];
    uint32_t bar[6];                       // как в конфигурации, без измерения размера
} hw_pci_dev_t;

typedef struct {
    uint32_t microcode;                    // ревизия микрокода, 0 — неизвестно
    uint32_t rapl;                         // какие счётчики есть: 1 пакет, 2 ядра, 4 встроенная графика, 8 память
    uint32_t energy_unit;                  // энергия = счётчик / 2^energy_unit Дж
    uint32_t tdp_mw;                       // паспортный TDP пакета, 0 — неизвестно
    uint32_t pkg_raw, core_raw, gpu_raw, dram_raw;   // 32-битные счётчики, идут по кругу
    int32_t  gpu_temp_c;                   // дискретная NVIDIA, -1 — нет или спит
    uint16_t gpu_vendor, gpu_device;       // какая это карта (0 — не нашли)
    uint32_t gpu_boot0;                    // NV_PMC_BOOT_0: архитектура и ревизия чипа
    uint64_t tsc;                          // когда сняты счётчики
} hw_power_t;

typedef struct {
    uint32_t width, height, pitch, bpp;
    uint32_t lfb;                          // физический адрес кадра
    uint32_t vram_kb;                      // видеопамять по VBE (0 — не сообщила)
    uint16_t vbe_version;                  // 0x0300 — VBE 3.0
    uint16_t wc;                           // кадр отображён с write-combining
    uint32_t oem_rev;                      // ревизия продукта (VBE 2+), 0 — нет
    char     oem[80], vendor[64], product[64];
} hw_display_t;

// Раскладка совпадает с ov_hw_video_t в ovos.h
typedef struct {
    boot_video_t bv;                       // magic == BV_MAGIC, иначе загрузчик старый
    uint8_t      edid[128];                // все нули — монитор не ответил
    char         cfg[64];                  // /sys/display.cfg, как его прочитал загрузчик
} __attribute__((packed)) hw_video_t;

// Снимок дисплейного движка Intel (Haswell/Broadwell), только чтение.
// Нужен, чтобы писать драйвер под настоящий ноутбук: в QEMU этой графики нет.
// Раскладка совпадает с ov_hw_igpu_t в ovos.h
#define HW_IGPU_REGS 128
typedef struct { uint32_t off, val; } hw_reg_t;
typedef struct {
    uint16_t vendor, device;               // 0 — встроенной графики Intel нет
    uint16_t gmch_ctl, pci_cmd;            // PCI 0x50 (размер stolen и GTT), 0x04
    uint32_t bdsm;                         // PCI 0x5C: начало stolen memory
    uint32_t nregs;
    uint64_t mmio, aperture;               // BAR0 (регистры + GTT), BAR2 (окно в видеопамять)
    uint32_t surf_pte[3];                  // запись GTT для кадра плоскостей A/B/C (0 — выключена)
    uint32_t gtt_entries;                  // сколько записей GTT (по GMCH_CTL)
    hw_reg_t regs[HW_IGPU_REGS];
} hw_igpu_t;

// Скопировать блоки VBE, пока их не затёр трамплин рабочих ядер (0x8000)
void hwinfo_save_boot(void);

// Что оставил загрузчик о видеорежиме (NULL — старый stage2)
const hw_video_t* hwinfo_video(void);

// Возврат: сколько байт записано в out, -1 — нет таких данных
int hwinfo_query(int what, void* out, uint32_t size, int is_root);

#endif
