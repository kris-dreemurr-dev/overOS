/* vbe_menu.c - Stage 2: опрос видеорежимов VBE, выбор разрешения, установка режима.
 *
 * Режим выбирается сам, без вопросов (как это делают GRUB и Windows):
 *   1. /sys/display.cfg ("1600x900"; его пишет overSettings -> «Экран»);
 *   2. родное разрешение монитора из EDID (VBE/DDC, INT 10h AX=4F15);
 *   3. самый большой режим не больше 1920x1080.
 * Меню показывается, только если в первую секунду нажать любую клавишу
 * (или в display.cfg написано "menu"). Список режимов, EDID и причину выбора
 * получает ядро (bootvideo.h) — по ним overSettings показывает, из чего выбирать.
 *
 * Вызывается из boot_stage2.asm (call dword MENU_ENTRY) уже ПОСЛЕ загрузки kernel.bin.
 * Результат для ядра (как и раньше):
 *   0x7000  VbeInfoBlock  (INT 10h AX=4F00)
 *   0x8000  ModeInfoBlock выбранного режима (INT 10h AX=4F01) - kernel.c читает width/pitch/lfb_ptr
 * и экран уже переключён в выбранный режим с линейным framebuffer.
 *
 * Сборка:  gcc -m16 -Os ...  (см. Makefile)
 */
#include <stdint.h>
#include <stddef.h>
#include "bios.h"
#include "bootvideo.h"

/* ---- структуры VBE (стандарт VESA) ---- */
struct vbe_info {                       /* AX=4F00 */
    char     signature[4];              /* "VESA" */
    uint16_t version;
    uint16_t oem_off, oem_seg;
    uint32_t capabilities;
    uint16_t modes_off, modes_seg;      /* far-указатель на список режимов, конец списка = 0xFFFF */
    uint16_t total_memory;
    uint8_t  rest[512 - 20];
} __attribute__((packed));

struct mode_info {                      /* AX=4F01 */
    uint16_t attributes;                /* бит 4 = графика, бит 7 = линейный framebuffer */
    uint8_t  win_a, win_b;
    uint16_t granularity, win_size, seg_a, seg_b;
    uint32_t win_func;
    uint16_t pitch;
    uint16_t width, height;
    uint8_t  x_char, y_char, planes, bpp, banks, memory_model, bank_size, image_pages, reserved0;
    uint8_t  red_size, red_pos, green_size, green_pos, blue_size, blue_pos, rsv_size, rsv_pos, direct_color;
    uint32_t phys_base;                 /* физический адрес framebuffer */
    uint8_t  rest[256 - 44];
} __attribute__((packed));

_Static_assert(offsetof(struct vbe_info, modes_off) == 0x0E, "VideoModePtr");
_Static_assert(offsetof(struct mode_info, pitch) == 0x10, "BytesPerScanLine");
_Static_assert(offsetof(struct mode_info, width) == 0x12, "XResolution");
_Static_assert(offsetof(struct mode_info, bpp) == 0x19, "BitsPerPixel");
_Static_assert(offsetof(struct mode_info, phys_base) == 0x28, "PhysBasePtr");
_Static_assert(sizeof(struct vbe_info) == 512, "VbeInfoBlock");
_Static_assert(sizeof(struct mode_info) == 256, "ModeInfoBlock");

#ifndef HOST_TEST
#define VBE_INFO_BUF   ((struct vbe_info *)0x7000)
#define MODE_INFO_BUF  ((struct mode_info *)0x8000)
#define BOOT_VIDEO     ((boot_video_t *)BOOT_VIDEO_ADDR)
#define EDID_BUF       ((uint8_t *)BOOT_EDID_ADDR)
#define CFG_STR        ((const char *)BOOT_CFG_ADDR)
#else
extern struct vbe_info  host_vbe_info;
extern struct mode_info host_mode_info;
extern boot_video_t     host_boot_video;
extern uint8_t          host_edid[128];
extern char             host_cfg[256];
#define VBE_INFO_BUF   (&host_vbe_info)
#define MODE_INFO_BUF  (&host_mode_info)
#define BOOT_VIDEO     (&host_boot_video)
#define EDID_BUF       (host_edid)
#define CFG_STR        (host_cfg)
#endif

#define VBE_OK          0x004F
#define NO_MODE         0xFFFF
#define ITEMS           8           /* пунктов со стандартными разрешениями; 9-й = "Auto / MAX" */
#define ITEM_MAX        ITEMS

/* стандартные разрешения меню и найденные для них номера режимов VBE (NO_MODE = не поддерживается) */
static const uint16_t res_w[ITEMS] = { 640, 800, 1024, 1280, 1366, 1600, 1920, 2560 };
static const uint16_t res_h[ITEMS] = { 480, 600,  768,  720,  768,  900, 1080, 1440 };
static uint16_t res_mode[ITEMS];

static uint16_t mode_max = NO_MODE;     /* самый большой 32-битный режим */
static uint16_t max_w, max_h;
static uint16_t selected = 2;           /* по умолчанию 1024x768 */

/* все найденные режимы (без повторов по разрешению) и их номера VBE */
static uint16_t all_mode[BV_MAX_MODES];

/* ---------------------------------------------------------------- вывод */

static void halt_msg(const char *s)
{
    while (*s)
        bios_tty(*s++);
    halt_forever();
}

static void tty_str(const char *s)
{
    while (*s)
        bios_tty(*s++);
}

static void tty_repeat(char c, int n)
{
    while (n--)
        bios_tty(c);
}

/* строка с атрибутом начиная с (row, col): символ + атрибут, курсор двигаем сами */
static void put_str_attr(uint8_t row, uint8_t col, const char *s, uint8_t attr)
{
    while (*s) {
        bios_set_cursor(row, col++);
        bios_put_char_attr(*s++, attr);
    }
}

/* ---- сборка строки меню в буфере ---- */
static char line[80];
static uint8_t line_len;

static void lc(char c)              { line[line_len++] = c; }
static void ls(const char *s)       { while (*s) lc(*s++); }
static void ldec(uint16_t v)
{
    char t[6];
    uint8_t n = 0;
    do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (n)
        lc(t[--n]);
}

/* ---------------------------------------------------------------- опрос VBE */

static void probe_modes(void)
{
    struct vbe_info  *vi = VBE_INFO_BUF;
    struct mode_info *mi = MODE_INFO_BUF;

    for (uint8_t i = 0; i < ITEMS; i++)
        res_mode[i] = NO_MODE;

    vi->signature[0] = 'V'; vi->signature[1] = 'B'; vi->signature[2] = 'E'; vi->signature[3] = '2';
    if (bios_vbe(0x4F00, 0, 0, vi) != VBE_OK)
        halt_msg("\r\n[ c ] ERROR: VBE is not supported by this BIOS");

    uint16_t seg = vi->modes_seg, off = vi->modes_off;      /* список могут затереть вызовы ниже */

    for (;; off += 2) {
        uint16_t mode = far_read16(seg, off);
        if (mode == 0xFFFF)
            break;
        if (bios_vbe(0x4F01, 0, mode, mi) != VBE_OK)
            continue;
        if (!(mi->attributes & 0x0090))     /* нужна графика или линейный framebuffer */
            continue;
        if (mi->phys_base == 0)
            continue;
        if (mi->bpp != 32)                  /* только 32 бита на пиксель */
            continue;

        /* в общий список — одно разрешение один раз */
        boot_video_t *bv = BOOT_VIDEO;
        uint16_t k = 0;
        while (k < bv->count && !(bv->modes[k].w == mi->width && bv->modes[k].h == mi->height))
            k++;
        if (k == bv->count && k < BV_MAX_MODES) {
            bv->modes[k].w = mi->width;
            bv->modes[k].h = mi->height;
            all_mode[k] = mode;
            bv->count++;
        }

        /* самый большой режим: по ширине, при равенстве по высоте */
        if (mi->width > max_w || (mi->width == max_w && mi->height > max_h)) {
            max_w = mi->width;
            max_h = mi->height;
            mode_max = mode;
        }
        for (uint8_t i = 0; i < ITEMS; i++)
            if (mi->width == res_w[i] && mi->height == res_h[i])
                res_mode[i] = mode;
    }
}

/* ---------------------------------------------------------------- меню */

#define BOX_COL   3
#define BOX_RIGHT 76
#define ATTR_NORM 0x07
#define ATTR_SEL  0x70                      /* инверсия, как в GRUB */

static void draw_border_char(uint8_t row, uint8_t col)
{
    bios_set_cursor(row, col);
    bios_put_char_attr((char)0xB3, ATTR_NORM);          /* '|' */
}

static void draw_hline(uint8_t row, char left, char right)
{
    bios_set_cursor(row, BOX_COL);
    bios_tty(left);
    tty_repeat((char)0xC4, 72);
    bios_tty(right);
}

static void draw_item(uint8_t row, uint8_t item)
{
    uint8_t attr = (item == selected) ? ATTR_SEL : ATTR_NORM;

    draw_border_char(row, BOX_COL);

    line_len = 0;
    ls("[ "); lc((char)('1' + item)); ls(" ]  ");
    if (item == ITEM_MAX) {
        ls("Auto / Hardware Limit : ");
        ldec(max_w); lc('x'); ldec(max_h);
        ls("  [ MAX ]");
    } else {
        ldec(res_w[item]); lc('x'); ldec(res_h[item]);
        while (line_len < 21)                           /* столбец статуса */
            lc(' ');
        ls(res_mode[item] != NO_MODE ? "[ OK ]" : "[ ! ] resolution not supported");
    }
    line[line_len] = 0;
    put_str_attr(row, 6, line, attr);

    draw_border_char(row, BOX_RIGHT);
}

static void draw_menu(void)
{
    bios_clear_screen();

    bios_set_cursor(2, 26);
    tty_str("overOS Video Mode Selection");

    draw_hline(4, (char)0xDA, (char)0xBF);
    for (uint8_t i = 0; i < ITEMS; i++)
        draw_item((uint8_t)(5 + i), i);
    draw_hline(13, (char)0xC3, (char)0xB4);
    draw_item(14, ITEM_MAX);
    draw_hline(15, (char)0xC0, (char)0xD9);

    bios_set_cursor(18, 17);
    tty_str("Use UP/DOWN arrows to navigate, ENTER to select");

    bios_set_cursor(24, 79);                            /* курсор в угол */
}

/* возвращает номер режима VBE, выбранный пользователем */
static uint16_t run_menu(void)
{
    for (;;) {
        draw_menu();
        for (;;) {
            uint16_t key = bios_getkey();
            uint8_t ascii = (uint8_t)key, scan = (uint8_t)(key >> 8);

            if (ascii == 0x0D) {
                uint16_t mode = (selected == ITEM_MAX) ? mode_max : res_mode[selected];
                if (mode != NO_MODE)
                    return mode;                        /* на неподдерживаемом пункте Enter игнорируется */
            } else if (scan == 0x48) {                  /* вверх */
                selected = selected ? selected - 1 : ITEM_MAX;
                break;
            } else if (scan == 0x50) {                  /* вниз */
                selected = (selected == ITEM_MAX) ? 0 : selected + 1;
                break;
            }
        }
    }
}

/* ---------------------------------------------------------------- автовыбор */

/* номер режима с таким разрешением или NO_MODE */
static uint16_t find_mode(uint16_t w, uint16_t h)
{
    boot_video_t *bv = BOOT_VIDEO;
    for (uint16_t i = 0; i < bv->count; i++)
        if (bv->modes[i].w == w && bv->modes[i].h == h)
            return all_mode[i];
    return NO_MODE;
}

/* EDID блок 0: заголовок 00 FF..FF 00, сумма байт = 0; родное разрешение —
 * первый подробный тайминг (байты 54..71), его монитор и называет «предпочтительным» */
static void read_edid(void)
{
    boot_video_t *bv = BOOT_VIDEO;
    uint8_t *e = EDID_BUF;
    for (uint8_t i = 0; i < 128; i++)
        e[i] = 0;
    if (bios_vbe_ddc(0, e) != VBE_OK)               /* DDC не поддерживается */
        return;
    if (bios_vbe_ddc(1, e) != VBE_OK)
        return;
    static const uint8_t hdr[8] = { 0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0 };
    uint8_t sum = 0;
    for (uint8_t i = 0; i < 8; i++)
        if (e[i] != hdr[i])
            return;
    for (uint8_t i = 0; i < 128; i++)
        sum += e[i];
    if (sum)
        return;
    bv->edid_ok = 1;
    if (e[54] | e[55]) {                            /* частота пикселей 0 — это не тайминг */
        bv->edid_w = (uint16_t)(e[56] | ((e[58] & 0xF0) << 4));
        bv->edid_h = (uint16_t)(e[59] | ((e[61] & 0xF0) << 4));
    }
}

/* display.cfg: "1600x900", "auto" или "menu"; 1 — просят меню */
static int parse_cfg(void)
{
    boot_video_t *bv = BOOT_VIDEO;
    const char *p = CFG_STR;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
        p++;
    if (p[0] == 'm' && p[1] == 'e' && p[2] == 'n' && p[3] == 'u')
        return 1;
    uint16_t w = 0, h = 0;
    while (*p >= '0' && *p <= '9')
        w = (uint16_t)(w * 10 + (*p++ - '0'));
    if (*p != 'x' && *p != 'X')
        return 0;
    p++;
    while (*p >= '0' && *p <= '9')
        h = (uint16_t)(h * 10 + (*p++ - '0'));
    if (w && h) {
        bv->cfg_w = w;
        bv->cfg_h = h;
    }
    return 0;
}

static uint16_t auto_mode(void)
{
    boot_video_t *bv = BOOT_VIDEO;
    uint16_t m;
    if (bv->cfg_w && (m = find_mode(bv->cfg_w, bv->cfg_h)) != NO_MODE) {
        bv->source = BV_SRC_CONFIG;
        return m;
    }
    if (bv->edid_w && (m = find_mode(bv->edid_w, bv->edid_h)) != NO_MODE) {
        bv->source = BV_SRC_EDID;
        return m;
    }
    /* монитор не сказал: самый большой по площади, но не больше 1920x1080 —
     * у QEMU и некоторых BIOS в списке есть 2560x1600, а кадр такого размера
     * без ускорителя — это 16 МБ на каждый кадр */
    uint32_t best = 0;
    m = NO_MODE;
    for (uint16_t i = 0; i < bv->count; i++) {
        uint32_t a = (uint32_t)bv->modes[i].w * bv->modes[i].h;
        if (bv->modes[i].w <= 1920 && bv->modes[i].h <= 1080 && a > best) {
            best = a;
            m = all_mode[i];
        }
    }
    bv->source = BV_SRC_AUTO;
    return m != NO_MODE ? m : mode_max;
}

/* 1 — в течение секунды нажали клавишу (сама клавиша забирается из буфера) */
static int wait_for_key(void)
{
    for (uint8_t i = 0; i < 20; i++) {
        if (bios_key_ready()) {
            bios_getkey();
            return 1;
        }
        bios_sleep_us(50000);
    }
    return 0;
}

static void tty_dec(uint16_t v)
{
    line_len = 0;
    ldec(v);
    line[line_len] = 0;
    tty_str(line);
}

/* ---------------------------------------------------------------- точка входа */

void menu_main(void) __attribute__((section(".text.entry")));

void menu_main(void)
{
    boot_video_t *bv = BOOT_VIDEO;
    uint8_t *z = (uint8_t *)bv;
    for (uint16_t i = 0; i < sizeof *bv; i++)
        z[i] = 0;

    tty_str("[ c ] Scanning VBE profiles...\r\n");
    probe_modes();
    if (mode_max == NO_MODE)
        halt_msg("\r\n[ c ] ERROR: no 32-bit linear-framebuffer video mode");
    read_edid();
    int want_menu = parse_cfg();
    uint16_t mode = auto_mode();

    if (bios_vbe(0x4F01, 0, mode, MODE_INFO_BUF) == VBE_OK) {
        tty_str("[ c ] Video mode ");
        tty_dec(MODE_INFO_BUF->width);
        tty_str("x");
        tty_dec(MODE_INFO_BUF->height);
        tty_str(bv->source == BV_SRC_CONFIG ? " (display.cfg)" :
                bv->source == BV_SRC_EDID   ? " (monitor EDID)" : " (auto)");
        tty_str(". Press any key for the mode menu...\r\n");
        for (uint8_t i = 0; i < ITEMS; i++)             /* в меню курсор сразу на нём */
            if (res_mode[i] == mode)
                selected = i;
    }
    if (want_menu || wait_for_key()) {
        mode = run_menu();
        bv->source = BV_SRC_MENU;
    }

    bios_clear_screen();
    tty_str("\r\n\r\nBooting overOS...\r\n");

    /* ядро ждёт ModeInfoBlock выбранного режима по адресу 0x8000 */
    if (bios_vbe(0x4F01, 0, mode, MODE_INFO_BUF) != VBE_OK)
        halt_msg("\r\n[ c ] ERROR: VBE mode info failed");
    if (bios_vbe(0x4F02, mode | 0x4000, 0, NULL) != VBE_OK)     /* бит 14 = линейный framebuffer */
        halt_msg("\r\n[ c ] ERROR: cannot set the video mode");
    bv->cur_w = MODE_INFO_BUF->width;
    bv->cur_h = MODE_INFO_BUF->height;
    bv->magic = BV_MAGIC;
}
