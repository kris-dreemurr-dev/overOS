/* bootvideo.h - что загрузчик (boot/vbe_menu.c) оставляет ядру о видеорежиме.
 *
 * Общий для 16-битного кода stage2 (gcc -m16) и 64-битного ядра, поэтому
 * только типы фиксированной ширины и packed. Лежит в свободной низкой памяти:
 *   0x6800  /sys/display.cfg как строка (его читает asm-часть stage2)
 *   0x6A00  boot_video_t: какие режимы есть, какой выбран и почему
 *   0x6C00  EDID монитора, 128 байт (если BIOS отдал его по VBE/DDC)
 * Ядро копирует всё это первым делом (hwinfo_save_boot), пока не затёрло.
 */
#ifndef BOOTVIDEO_H
#define BOOTVIDEO_H

#include <stdint.h>

#define BOOT_CFG_ADDR    0x6800
#define BOOT_VIDEO_ADDR  0x6A00
#define BOOT_EDID_ADDR   0x6C00

#define BV_MAGIC      0x4D56564Fu      /* "OVVM" */
#define BV_MAX_MODES  48

/* почему выбран именно этот режим */
#define BV_SRC_CONFIG 1                /* так записано в /sys/display.cfg */
#define BV_SRC_EDID   2                /* родное разрешение монитора из EDID */
#define BV_SRC_AUTO   3                /* EDID нет — самый большой режим до 1920x1080 */
#define BV_SRC_MENU   4                /* выбран вручную в меню загрузчика */

typedef struct {
    uint16_t w, h;
} __attribute__((packed)) bv_mode_t;

typedef struct {
    uint32_t  magic;
    uint16_t  count;                   /* сколько режимов 32 бит с линейным кадром */
    uint16_t  cur_w, cur_h;            /* выбранный режим */
    uint8_t   source;                  /* BV_SRC_* */
    uint8_t   edid_ok;                 /* 1 — EDID прочитан и контрольная сумма сошлась */
    uint16_t  edid_w, edid_h;          /* родное разрешение из EDID (0 — нет) */
    uint16_t  cfg_w, cfg_h;            /* что просил display.cfg (0 — «авто») */
    bv_mode_t modes[BV_MAX_MODES];
} __attribute__((packed)) boot_video_t;

#endif
