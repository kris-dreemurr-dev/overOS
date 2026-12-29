#ifndef OVINFO_NAMES_H
#define OVINFO_NAMES_H
// =============================================================================
// names.h — как называются вещи, которые ядро отдаёт числами: производители
// и классы устройств PCI, известные модели, кодовые имена процессоров,
// производители памяти по коду JEDEC, типы корпусов и модулей из SMBIOS.
//
// Таблицы короткие и честные: модель называется по имени, только если её
// код точно известен; иначе — производитель и класс, как у lspci без pci.ids.
// =============================================================================

#include <stdint.h>

const char* pci_vendor_name(uint16_t vendor);                 // 0 — неизвестен
const char* pci_device_name(uint16_t vendor, uint16_t device); // 0 — нет в таблице
const char* pci_class_name(uint8_t cls, uint8_t sub, uint8_t progif);

// Кодовое имя ядра и техпроцесс ("Haswell", "22 нм"), 0 — неизвестно
const char* cpu_codename(int intel, int family, int model, int stepping, const char** process);
// Архитектура NVIDIA по коду чипа из NV_PMC_BOOT_0 ("Maxwell") и имя чипа ("GM108")
const char* nv_arch_name(uint32_t chip);
const char* nv_chip_name(uint32_t chip);

const char* mem_vendor_name(const char* smbios_str);           // "802C..." -> "Micron"
const char* mem_type_name(uint8_t type);
const char* mem_form_name(uint8_t form);
const char* chassis_name(uint8_t type);
const char* battery_chem_name(uint8_t chem);

#endif
