#ifndef OVINFO_PROBE_H
#define OVINFO_PROBE_H
// =============================================================================
// probe.h — что overInfo знает о железе и как раскладывает это по страницам.
//
// Данные: CPUID (его можно звать из Ring 3), сисколл 130 (частоты), 143
// (температура), 144 (SMBIOS, PCI, энергия RAPL, VBE), 128/131/134 (память,
// диск, тома). Страница — список строк «ключ: значение» с заголовками
// разделов; один и тот же список рисует окно и пишет отчёт в файл.
// =============================================================================

#include <stdint.h>

#define ROW_KV    0
#define ROW_HEAD  1
#define ROW_NOTE  2          // пояснение во всю ширину, приглушённым цветом

typedef struct {
    uint8_t  kind;
    uint32_t color;          // 0 — обычный цвет значения
    char     key[64];
    char     val[400];
} row_t;

typedef struct {
    row_t* r;
    int    n, cap;
} rows_t;

enum {
    PG_SUMMARY, PG_CPU, PG_SENSORS, PG_BOARD, PG_MEMORY,
    PG_VIDEO, PG_STORAGE, PG_PCI, PG_SYSTEM, PG_COUNT
};
extern const char* const PAGE_NAMES[PG_COUNT];

void probe_init(void);                 // один раз: CPUID, SMBIOS, PCI, VBE
void probe_tick(void);                 // раз в секунду: датчики, энергия, загрузка
void page_build(int page, rows_t* out);

#endif
