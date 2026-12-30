// =============================================================================
// live_installer.c — Live-установщик overOS в стиле Windows XP Text-Mode Setup.
//
// Классический синий интерфейс (#0000AA) с двойными рамками, инверсной серой
// строкой выбора, жёлтым прогресс-баром в двойной рамке и серой нижней панелью
// статуса (подсказки клавиш слева, текущий копируемый файл справа).
//
// Полностью автономен в ОЗУ:
//   1. Загружает /install/sysroot.ovr целиком в ОЗУ (жёлтый прогресс-бар).
//   2. Экран приветствия -> Выбор ФС -> Выбор размера -> Состав пакетов
//      (мгновенный однокнопочный отклик без прокрутки, F3/ESC — выход в Live-RAM).
//   3. Форматирование (ext2/btrfs с прогресс-баром) + распаковка из ОЗУ -> ребут.
// =============================================================================

#include "live_installer.h"
#include "tty.h"
#include "sched.h"
#include "../fs/fs.h"
#include "../fs/mount.h"
#include "../fs/fat32.h"
#include "../fs/ext2.h"
#include "../fs/btrfs.h"
#include "../drivers/blk.h"
#include "../memory/pmm.h"
#include "../memory/vmm.h"

extern uint16_t screen_width;
extern uint16_t screen_height;
extern void put_pixel(int x, int y, uint32_t color);
extern void kputs(const char* str, uint32_t color);
extern void kputs_at(int x, int y, const char* str, uint32_t color);
extern void flush_buffer(void);
extern void clear_screen(uint32_t color);
extern void sys_reboot(void);

// Палитра Windows XP Text-Mode Setup
#define XP_BG        0x0000AAU
#define XP_WHITE     0xFFFFFFU
#define XP_LIGHT     0xCCCCCCU
#define XP_BAR_BG    0xAAAAAAU
#define XP_BLACK     0x000000U
#define XP_YELLOW    0xFFFF00U
#define XP_GREEN     0x55FF55U
#define XP_RED       0xFF5555U
#define XP_DIM       0x8888CCU

#define PKG_CORE     1U
#define PKG_DESKTOP  2U
#define PKG_OVERGRAM 4U
#define PKG_GAMES    8U
#define PKG_TELEGRAM 16U

#define KEY_1        '1'
#define KEY_2        '2'
#define KEY_3        '3'
#define KEY_4        '4'
#define KEY_5        '5'
#define KEY_ENTER    '\n'
#define KEY_ESC      27
#define KEY_BS       8
#define KEY_UP       0x101
#define KEY_DOWN     0x102

typedef struct {
    char     magic[4]; // "OVR1"
    uint32_t version;
    uint32_t entry_count;
    uint32_t reserved;
} __attribute__((packed)) ovr_hdr_t;

typedef struct {
    uint32_t pkg_mask;
    uint32_t is_dir;
    uint32_t path_len;
    uint32_t data_len;
} __attribute__((packed)) ovr_rec_t;

// -----------------------------------------------------------------------------
// Примитивы рисования в стиле Windows XP Setup
// -----------------------------------------------------------------------------
static void xp_fill_rect(int x, int y, int w, int h, uint32_t col) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > (int)screen_width)  w = (int)screen_width - x;
    if (y + h > (int)screen_height) h = (int)screen_height - y;
    for (int r = 0; r < h; r++)
        for (int c = 0; c < w; c++)
            put_pixel(x + c, y + r, col);
}

static void xp_frame(int x, int y, int w, int h, uint32_t col) {
    xp_fill_rect(x, y, w, 1, col);
    xp_fill_rect(x, y + h - 1, w, 1, col);
    xp_fill_rect(x, y, 1, h, col);
    xp_fill_rect(x + w - 1, y, 1, h, col);
}

static void xp_double_box(int x, int y, int w, int h, uint32_t col) {
    xp_frame(x, y, w, h, col);
    xp_frame(x + 3, y + 3, w - 6, h - 6, col);
}

static int xp_utf8_chars(const char* s) {
    int n = 0;
    while (s && *s) {
        if (((uint8_t)*s & 0xC0) != 0x80) n++;
        s++;
    }
    return n;
}

static void xp_puts_center(int y, const char* s, uint32_t col) {
    int w = xp_utf8_chars(s) * 8;
    int x = ((int)screen_width - w) / 2;
    if (x < 8) x = 8;
    kputs_at(x, y, s, col);
}

static void xp_u32_str(uint32_t v, char* out) {
    char tmp[16];
    int n = 0;
    do { tmp[n++] = (char)('0' + (v % 10)); v /= 10; } while (v && n < 15);
    int k = 0;
    while (n) out[k++] = tmp[--n];
    out[k] = '\0';
}

static void xp_cat(char* dst, int cap, const char* s) {
    int n = 0;
    while (dst[n] && n < cap - 1) n++;
    while (s && *s && n < cap - 1) dst[n++] = *s++;
    dst[n] = '\0';
}

static void xp_draw_chrome(const char* status_left, const char* status_right) {
    int sw = (int)screen_width;
    int sh = (int)screen_height;
    clear_screen(XP_BG);

    // Верхний заголовок с двойным подчёркиванием (как Windows XP Setup)
    kputs_at(16, 12, "Программа установки overOS (Live RAM Setup)", XP_LIGHT);
    xp_fill_rect(0, 32, 380, 1, XP_LIGHT);
    xp_fill_rect(0, 35, 380, 1, XP_LIGHT);

    // Нижняя серая строка состояния
    int bar_y = sh - 24;
    xp_fill_rect(0, bar_y, sw, 24, XP_BAR_BG);
    if (status_left && status_left[0]) {
        kputs_at(16, bar_y + 4, status_left, XP_BLACK);
    }
    if (status_right && status_right[0]) {
        int rw = xp_utf8_chars(status_right) * 8 + 24;
        int rx = sw - rw;
        if (rx < sw / 2) rx = sw / 2;
        xp_fill_rect(rx - 8, bar_y + 2, 2, 20, XP_BLACK);
        kputs_at(rx, bar_y + 4, status_right, XP_BLACK);
    }
}

static void xp_update_status_right(const char* status_right) {
    int sw = (int)screen_width;
    int sh = (int)screen_height;
    int bar_y = sh - 24;
    // Фиксированная черта-разделитель: не дёргается при смене длины имени файла!
    int div_x = sw - 420;
    if (div_x < sw / 2) div_x = sw / 2;
    int clear_x = div_x - 120;
    if (clear_x < 240) clear_x = 240;
    xp_fill_rect(clear_x, bar_y, sw - clear_x, 24, XP_BAR_BG);
    if (status_right && status_right[0]) {
        // Если строка содержит '|', левую часть (счётчик файлов) рисуем СЛЕВА от фиксированной черты,
        // а правую часть ("Копирование: ...") — СПРАВА от неё.
        const char* bar = 0;
        for (const char* p = status_right; *p; p++) {
            if (*p == '|') { bar = p; break; }
        }
        xp_fill_rect(div_x, bar_y + 2, 2, 20, XP_BLACK);
        if (bar) {
            char left_part[32];
            int ln = 0;
            for (const char* p = status_right; p < bar && ln < 31; p++) left_part[ln++] = *p;
            while (ln > 0 && left_part[ln - 1] == ' ') ln--;
            left_part[ln] = '\0';
            const char* right_part = bar + 1;
            while (*right_part == ' ') right_part++;
            if (left_part[0]) {
                int lw = xp_utf8_chars(left_part) * 8;
                int lx = div_x - 10 - lw;
                if (lx < clear_x) lx = clear_x;
                kputs_at(lx, bar_y + 4, left_part, XP_BLACK);
            }
            if (right_part[0]) {
                kputs_at(div_x + 10, bar_y + 4, right_part, XP_BLACK);
            }
        } else {
            kputs_at(div_x + 10, bar_y + 4, status_right, XP_BLACK);
        }
    }
}

// Отрисовка классического жёлтого прогресс-бара Windows XP Setup в двойной рамке
static void xp_draw_progress(const char* top_msg1, const char* top_msg2,
                             const char* box_label, uint32_t pct,
                             const char* right_status, int full_redraw) {
    if (pct > 100) pct = 100;
    int sw = (int)screen_width;
    int sh = (int)screen_height;

    int bw = (sw * 76) / 100;
    if (bw > 760) bw = 760;
    if (bw < 460) bw = 460;
    int bh = 118;
    int bx = (sw - bw) / 2;
    int by = sh / 2 - 40;

    if (full_redraw) {
        xp_draw_chrome("Пожалуйста, подождите...", right_status);
        if (top_msg1) xp_puts_center(by - 88, top_msg1, XP_LIGHT);
        if (top_msg2) xp_puts_center(by - 64, top_msg2, XP_LIGHT);
        xp_double_box(bx, by, bw, bh, XP_LIGHT);
        if (box_label) kputs_at(bx + 18, by + 16, box_label, XP_LIGHT);
    }

    // Процент строго по центру над полосой
    char pstr[16];
    xp_u32_str(pct, pstr);
    xp_cat(pstr, sizeof(pstr), "%");
    xp_fill_rect(bx + bw / 2 - 36, by + 38, 72, 18, XP_BG);
    xp_puts_center(by + 38, pstr, XP_WHITE);

    // Внутренняя рамка прогресс-бара и жёлтая заливка (#FFFF00)
    int px = bx + 44;
    int py = by + 62;
    int pw = bw - 88;
    int ph = 28;
    xp_frame(px, py, pw, ph, XP_LIGHT);
    int inner_w = pw - 8;
    int fill_w = (int)(((uint64_t)inner_w * pct) / 100ULL);
    if (fill_w > 0)
        xp_fill_rect(px + 4, py + 4, fill_w, ph - 8, XP_YELLOW);
    if (fill_w < inner_w)
        xp_fill_rect(px + 4 + fill_w, py + 4, inner_w - fill_w, ph - 8, XP_BG);

    if (!full_redraw && right_status) {
        xp_update_status_right(right_status);
    }
    flush_buffer();
}

// -----------------------------------------------------------------------------
// Мгновенное чтение одного нажатия клавиши (без Enter) из очереди tty0
// -----------------------------------------------------------------------------
static int li_read_key(void) {
    int ext = 0;
    for (;;) {
        uint8_t sc = 0;
        if (!tty_kbd_pop(0, &sc)) {
            sched_sleep_ms(10);
            continue;
        }
        if (sc == 0xE0) { ext = 1; continue; }
        if (sc & 0x80)  { ext = 0; continue; }
        if (ext) {
            ext = 0;
            if (sc == 0x48) return KEY_UP;
            if (sc == 0x50) return KEY_DOWN;
            continue;
        }
        if (sc == 0x01 || sc == 0x3D) return KEY_ESC;   // Esc или F3 (как в XP Setup)
        if (sc == 0x1C || sc == 0x39) return KEY_ENTER; // Enter / Space
        if (sc == 0x0E) return KEY_BS;
        if (sc == 0x02) return KEY_1;
        if (sc == 0x03) return KEY_2;
        if (sc == 0x04) return KEY_3;
        if (sc == 0x05) return KEY_4;
        if (sc == 0x06) return KEY_5;
    }
}

static void li_fmt_progress(uint32_t pct) {
    xp_draw_progress(0, 0, 0, pct, "Форматирование: ext2", 0);
}

static uint64_t    s_cp_base = 0;
static uint64_t    s_cp_total = 1;
static const char* s_cp_name = "";
static uint32_t    s_cp_flen = 0;
static uint32_t    s_cp_file_idx = 0;
static uint32_t    s_cp_file_total = 0;

static void li_copy_file_progress(uint32_t done_bytes) {
    uint64_t cur = s_cp_base + done_bytes;
    uint32_t pct = (uint32_t)((cur * 100ULL) / s_cp_total);
    char st[128];
    char nb[16];
    st[0] = '\0';
    if (s_cp_file_total > 0) {
        xp_cat(st, sizeof(st), "(");
        xp_u32_str(s_cp_file_idx, nb);
        xp_cat(st, sizeof(st), nb);
        xp_cat(st, sizeof(st), "/");
        xp_u32_str(s_cp_file_total, nb);
        xp_cat(st, sizeof(st), nb);
        xp_cat(st, sizeof(st), ") | ");
    }
    xp_cat(st, sizeof(st), "Копирование: ");
    xp_cat(st, sizeof(st), s_cp_name);
    if (s_cp_flen >= 1024 * 1024) {
        xp_cat(st, sizeof(st), " (");
        xp_u32_str(done_bytes / (1024 * 1024), nb);
        xp_cat(st, sizeof(st), nb);
        xp_cat(st, sizeof(st), "/");
        xp_u32_str((s_cp_flen + 1048575U) / (1024 * 1024), nb);
        xp_cat(st, sizeof(st), nb);
        xp_cat(st, sizeof(st), " MB)");
    } else if (s_cp_flen > 0) {
        xp_cat(st, sizeof(st), " (");
        xp_u32_str((s_cp_flen + 1023U) / 1024U, nb);
        xp_cat(st, sizeof(st), nb);
        xp_cat(st, sizeof(st), " KB)");
    }
    xp_draw_progress(0, 0, 0, pct, st, 0);
}

static void li_mkdir_parents(const char* path) {
    char tmp[512];
    int n = 0;
    for (int i = 0; path[i] && i < 511; i++) {
        tmp[n++] = path[i];
        if (path[i] == '/' && n > 1) {
            tmp[n - 1] = '\0';
            if (!fs_dir_exists(tmp)) fs_make_folder(tmp);
            tmp[n - 1] = '/';
        }
    }
}

static int li_repartition_root(int disk, uint8_t ptype, uint32_t part_lba, uint32_t part_secs) {
    uint8_t mbr[512] __attribute__((aligned(64)));
    if (!blk_read(disk, 0, 1, mbr)) return 0;
    if (mbr[510] != 0x55 || mbr[511] != 0xAA) return 0;

    int slot = 1;
    for (int i = 0; i < 4; i++) {
        uint8_t t = mbr[446 + i * 16 + 4];
        if (t && t != 0x7F) { slot = i; break; }
    }
    for (int i = 0; i < 4; i++) {
        if (mbr[446 + i * 16 + 4] == 0x7F) continue;
        for (int b = 0; b < 16; b++) mbr[446 + i * 16 + b] = 0;
    }

    uint8_t* e = mbr + 446 + slot * 16;
    e[0]  = 0x80;
    e[4]  = ptype;
    e[8]  = (uint8_t)(part_lba & 0xFF);
    e[9]  = (uint8_t)((part_lba >> 8) & 0xFF);
    e[10] = (uint8_t)((part_lba >> 16) & 0xFF);
    e[11] = (uint8_t)((part_lba >> 24) & 0xFF);
    e[12] = (uint8_t)(part_secs & 0xFF);
    e[13] = (uint8_t)((part_secs >> 8) & 0xFF);
    e[14] = (uint8_t)((part_secs >> 16) & 0xFF);
    e[15] = (uint8_t)((part_secs >> 24) & 0xFF);
    return blk_write(disk, 0, 1, mbr);
}

static void xp_draw_option_row(int bx, int bw, int y, int selected, const char* left, const char* right) {
    int rx = bx + 14;
    int rw = bw - 28;
    if (selected) {
        xp_fill_rect(rx, y - 2, rw, 22, XP_BAR_BG);
        kputs_at(rx + 10, y + 1, left, XP_BLACK);
        if (right) {
            int rw_txt = xp_utf8_chars(right) * 8;
            kputs_at(rx + rw - rw_txt - 10, y + 1, right, XP_BLACK);
        }
    } else {
        kputs_at(rx + 10, y + 1, left, XP_LIGHT);
        if (right) {
            int rw_txt = xp_utf8_chars(right) * 8;
            kputs_at(rx + rw - rw_txt - 10, y + 1, right, XP_DIM);
        }
    }
}

int live_installer_check_and_run(void) {
    fs_lock();
    int is_live = fs_file_exists("/etc/live_installer");
    uint32_t bundle_sz = is_live ? fs_file_size("/install/sysroot.ovr") : 0;
    fs_unlock();
    if (!is_live) return 0;

    // 1. Полностью копируем /install/sysroot.ovr в ОЗУ с классическим XP прогресс-баром
    uint8_t* ram_buf = 0;
    if (bundle_sz >= sizeof(ovr_hdr_t)) {
        size_t pages = (bundle_sz + PAGE_SIZE - 1) / PAGE_SIZE;
        void* phys = pmm_alloc_pages(pages);
        if (!phys) {
            xp_draw_chrome("F3/ESC=Выход", "Ошибка ОЗУ");
            xp_puts_center(180, "ОШИБКА: Недостаточно оперативной памяти для Live-образа!", XP_RED);
            flush_buffer();
            return 0;
        }
        ram_buf = (uint8_t*)PHYS_TO_VIRT(phys);
        xp_draw_progress("Пожалуйста, подождите, пока программа установки загружает",
                         "системный архив overOS в оперативную память (Live RAM).",
                         "Загрузка архива в ОЗУ...", 0, "Чтение: /install/sysroot.ovr", 1);
        uint32_t done = 0;
        while (done < bundle_sz) {
            uint32_t chunk = bundle_sz - done;
            if (chunk > 262144) chunk = 262144;
            fs_lock();
            int r = fs_read_at("/install/sysroot.ovr", done, ram_buf + done, chunk);
            fs_unlock();
            if (r <= 0) break;
            done += (uint32_t)r;
            xp_draw_progress(0, 0, 0, (uint32_t)(((uint64_t)done * 100ULL) / bundle_sz), 0, 0);
        }
    }

    int disk = mount_root_disk();
    uint32_t disk_mb = (disk >= 0) ? blk_size_mb(disk) : 512;
    uint32_t bundle_mb = (bundle_sz + (1024 * 1024 - 1)) / (1024 * 1024);

    char disk_hdr[96];
    disk_hdr[0] = '\0';
    char num_s[16];
    xp_u32_str(disk_mb, num_s);
    xp_cat(disk_hdr, sizeof(disk_hdr), num_s);
    xp_cat(disk_hdr, sizeof(disk_hdr), " МБ  USB-диск #");
    xp_u32_str(disk >= 0 ? (uint32_t)disk : 0, num_s);
    xp_cat(disk_hdr, sizeof(disk_hdr), num_s);
    xp_cat(disk_hdr, sizeof(disk_hdr), " [MBR]   |   Архив в ОЗУ: ");
    xp_u32_str(bundle_mb, num_s);
    xp_cat(disk_hdr, sizeof(disk_hdr), num_s);
    xp_cat(disk_hdr, sizeof(disk_hdr), " МБ");

    int sw = (int)screen_width;
    int bw = sw - 80;
    if (bw > 860) bw = 860;
    int bx = (sw - bw) / 2;

    // 2. Пошаговый мастер в стиле Windows XP Setup (шаги 0..3)
    int step = 0; // 0=Приветствие, 1=ФС, 2=Размер, 3=Пакеты
    int fs_idx = 1; // 0=FAT32, 1=ext2, 2=btrfs
    int sz_idx = 2; // 0=256M, 1=512M, 2=1024M, 3=весь диск
    uint32_t pkgs = PKG_CORE | PKG_DESKTOP | PKG_OVERGRAM | PKG_TELEGRAM;

    while (step >= 0 && step <= 3) {
        if (step == 0) {
            xp_draw_chrome("ENTER=Продолжить   F3/ESC=Выход в консоль", "Live RAM готов");
            kputs_at(44, 78, "Вас приветствует программа установки overOS.", XP_WHITE);
            kputs_at(44, 114, "Эта программа подготовит носитель и установит overOS из оперативной", XP_LIGHT);
            kputs_at(44, 134, "памяти (Live RAM). Архив системы полностью загружен в ОЗУ.", XP_LIGHT);

            kputs_at(72, 184, "* Чтобы приступить к установке overOS, нажмите ENTER.", XP_LIGHT);
            kputs_at(72, 214, "* Чтобы выйти в минимальную консоль восстановления, нажмите F3 или ESC.", XP_LIGHT);

            xp_double_box(bx, 274, bw, 68, XP_LIGHT);
            kputs_at(bx + 18, 290, "Обнаруженный накопитель:", XP_DIM);
            kputs_at(bx + 18, 312, disk_hdr, XP_WHITE);
            flush_buffer();

            int k = li_read_key();
            if (k == KEY_ENTER) step = 1;
            else if (k == KEY_ESC) { step = -1; break; }
        } else if (step == 1) {
            xp_draw_chrome("ENTER=Далее   1-3/Стрелки=Выбор   BACKSPACE=Назад   F3/ESC=Выход", "Шаг 1/3: Файловая система");
            kputs_at(44, 70, "Выберите файловую систему для форматирования раздела overOS.", XP_WHITE);
            kputs_at(44, 96, "Используйте клавиши ВВЕРХ / ВНИЗ или цифры 1-3 для мгновенного выбора:", XP_LIGHT);

            int by = 136, bh = 180;
            xp_double_box(bx, by, bw, bh, XP_LIGHT);
            kputs_at(bx + 18, by + 16, disk_hdr, XP_LIGHT);

            xp_draw_option_row(bx, bw, by + 54,  fs_idx == 0, "1) FAT32  — Классическая ФС (совместима с Windows / Linux)", "FAT32");
            xp_draw_option_row(bx, bw, by + 84,  fs_idx == 1, "2) ext2   — Нативная Linux POSIX ФС (4К блоки, inode)", "[Рекомендуется]");
            xp_draw_option_row(bx, bw, by + 114, fs_idx == 2, "3) btrfs  — CoW B-tree ФС с контрольными суммами CRC32C", "BTRFS");
            flush_buffer();

            int k = li_read_key();
            if (k == KEY_1) fs_idx = 0;
            else if (k == KEY_2) fs_idx = 1;
            else if (k == KEY_3) fs_idx = 2;
            else if (k == KEY_UP && fs_idx > 0) fs_idx--;
            else if (k == KEY_DOWN && fs_idx < 2) fs_idx++;
            else if (k == KEY_BS) step = 0;
            else if (k == KEY_ENTER) step = 2;
            else if (k == KEY_ESC) { step = -1; break; }
        } else if (step == 2) {
            xp_draw_chrome("ENTER=Далее   1-4/Стрелки=Выбор   BACKSPACE=Назад   F3/ESC=Выход", "Шаг 2/3: Размер раздела");
            kputs_at(44, 70, "Выберите размер корневого раздела на целевом накопителе.", XP_WHITE);
            kputs_at(44, 96, "Все данные на выбранном разделе будут заменены новой файловой системой:", XP_LIGHT);

            int by = 136, bh = 210;
            xp_double_box(bx, by, bw, bh, XP_LIGHT);
            kputs_at(bx + 18, by + 16, disk_hdr, XP_LIGHT);

            char all_str[32];
            xp_u32_str(disk_mb > 16 ? disk_mb - 4 : 256, all_str);
            xp_cat(all_str, sizeof(all_str), " МБ");

            xp_draw_option_row(bx, bw, by + 54,  sz_idx == 0, "1) Компактный раздел", "256 МБ");
            xp_draw_option_row(bx, bw, by + 84,  sz_idx == 1, "2) Стандартный раздел [Рекомендуется]", "512 МБ");
            xp_draw_option_row(bx, bw, by + 114, sz_idx == 2, "3) Расширенный раздел", "1024 МБ");
            xp_draw_option_row(bx, bw, by + 144, sz_idx == 3, "4) Весь доступный диск", all_str);
            flush_buffer();

            int k = li_read_key();
            if (k == KEY_1) sz_idx = 0;
            else if (k == KEY_2) sz_idx = 1;
            else if (k == KEY_3) sz_idx = 2;
            else if (k == KEY_4) sz_idx = 3;
            else if (k == KEY_UP && sz_idx > 0) sz_idx--;
            else if (k == KEY_DOWN && sz_idx < 3) sz_idx++;
            else if (k == KEY_BS) step = 1;
            else if (k == KEY_ENTER) step = 3;
            else if (k == KEY_ESC) { step = -1; break; }
        } else if (step == 3) {
            xp_draw_chrome("ENTER=Установить   2-5=Вкл/выкл пакет   BACKSPACE=Назад   F3/ESC=Выход", "Шаг 3/3: Пакеты");
            kputs_at(44, 70, "Выберите компоненты overOS для распаковки из ОЗУ.", XP_WHITE);
            kputs_at(44, 96, "Нажимайте цифры 2-5 для мгновенного переключения пакетов:", XP_LIGHT);

            int by = 136, bh = 246;
            xp_double_box(bx, by, bw, bh, XP_LIGHT);
            kputs_at(bx + 18, by + 16, "Состав устанавливаемой системы:", XP_LIGHT);

            xp_draw_option_row(bx, bw, by + 54,  0, "[X] 1) Core System (ядро, драйверы, POSIX ELF, libc)", "[Обязательно]");
            xp_draw_option_row(bx, bw, by + 84,  (pkgs & PKG_DESKTOP)  != 0,
                               (pkgs & PKG_DESKTOP)  ? "[X] 2) Desktop Suite (рабочий стол, overFiles, overWeb, overTerm)"
                                                     : "[ ] 2) Desktop Suite (рабочий стол, overFiles, overWeb, overTerm)",
                               (pkgs & PKG_DESKTOP)  ? "ВКЛ" : "ВЫКЛ");
            xp_draw_option_row(bx, bw, by + 114, (pkgs & PKG_OVERGRAM) != 0,
                               (pkgs & PKG_OVERGRAM) ? "[X] 3) overGram (нативный MTProto 2.0 клиент)"
                                                     : "[ ] 3) overGram (нативный MTProto 2.0 клиент)",
                               (pkgs & PKG_OVERGRAM) ? "ВКЛ" : "ВЫКЛ");
            xp_draw_option_row(bx, bw, by + 144, (pkgs & PKG_GAMES)    != 0,
                               (pkgs & PKG_GAMES)    ? "[X] 4) Игры (DOOM, Quake 2/3, overCraft)"
                                                     : "[ ] 4) Игры (DOOM, Quake 2/3, overCraft)",
                               (pkgs & PKG_GAMES)    ? "ВКЛ" : "ВЫКЛ");
            xp_draw_option_row(bx, bw, by + 174, (pkgs & PKG_TELEGRAM) != 0,
                               (pkgs & PKG_TELEGRAM) ? "[X] 5) Telegram Desktop (официальный клиент, Qt6)"
                                                     : "[ ] 5) Telegram Desktop (официальный клиент, Qt6)",
                               (pkgs & PKG_TELEGRAM) ? "ВКЛ" : "ВЫКЛ");
            flush_buffer();

            int k = li_read_key();
            if (k == KEY_2) pkgs ^= PKG_DESKTOP;
            else if (k == KEY_3) pkgs ^= PKG_OVERGRAM;
            else if (k == KEY_4) pkgs ^= PKG_GAMES;
            else if (k == KEY_5) pkgs ^= PKG_TELEGRAM;
            else if (k == KEY_BS) step = 2;
            else if (k == KEY_ENTER) step = 4;
            else if (k == KEY_ESC) { step = -1; break; }
        }
    }

    // Пользователь отменил установку — выход в минимальную Live-оболочку
    if (step < 0) {
        clear_screen(0x000000);
        kputs("====================================================================\n", 0xFFFF55);
        kputs("  overOS Live-RAM (установка не завершена)                          \n", 0xFF5555);
        kputs("  На флешке находится только минимальная среда установщика без      \n", 0xAAAAAA);
        kputs("  рабочего стола и программ. Перезагрузите ПК для запуска установки.\n", 0xAAAAAA);
        kputs("====================================================================\n\n", 0xFFFF55);
        flush_buffer();
        return 0;
    }

    int fs_choice = (fs_idx == 0) ? FS_FAT32 : (fs_idx == 1 ? FS_EXT2 : FS_BTRFS);
    uint32_t size_mb = (sz_idx == 0) ? 256 : (sz_idx == 1 ? 512 : (sz_idx == 2 ? 1024 : (disk_mb > 16 ? disk_mb - 4 : 256)));
    if ((pkgs & PKG_TELEGRAM) && size_mb < 1024 && disk_mb >= 1024) size_mb = 1024;

    // 3. Разметка и форматирование с жёлтым XP прогресс-баром
    if (fs_choice == FS_EXT2 || fs_choice == FS_BTRFS) {
        blk_dev_t* bd = blk_get(disk);
        uint32_t part_lba = 2048;
        uint32_t max_secs = (bd && bd->blocks > part_lba + 4096) ? (bd->blocks - part_lba) : 0;
        uint32_t want_secs = size_mb * 2048U;
        if (want_secs > max_secs) want_secs = max_secs;
        if (want_secs < 65536) {
            xp_draw_chrome("F3/ESC=Выход", "Ошибка диска");
            xp_puts_center(200, "ОШИБКА: На диске недостаточно места для раздела!", XP_RED);
            flush_buffer();
            return 0;
        }

        xp_draw_progress("Пожалуйста, подождите, пока программа установки",
                         "форматирует раздел на целевом накопителе.",
                         fs_choice == FS_EXT2 ? "Форматирование раздела в ext2..." : "Форматирование раздела в btrfs...",
                         0, fs_choice == FS_EXT2 ? "Форматирование: ext2" : "Форматирование: btrfs", 1);

        if (!li_repartition_root(disk, 0x83, part_lba, want_secs)) {
            xp_puts_center(200, "ОШИБКА: Не удалось обновить таблицу разделов MBR!", XP_RED);
            flush_buffer();
            return 0;
        }
        ext2_set_progress_cb(li_fmt_progress);
        int fmt_ok = (fs_choice == FS_EXT2)
            ? ext2_format(disk, part_lba, want_secs, "OVEROS_EXT2")
            : btrfs_format(disk, part_lba, want_secs, "OVEROS_BTRFS");
        ext2_set_progress_cb(0);
        if (!fmt_ok) {
            xp_puts_center(200, "ОШИБКА: Сбой форматирования целевого раздела!", XP_RED);
            flush_buffer();
            return 0;
        }
        xp_draw_progress(0, 0, 0, 100, "Монтирование корня...", 0);

        if (!mount_remount_root(disk, part_lba, fs_choice)) {
            xp_puts_center(200, "ОШИБКА: Не удалось смонтировать новый корневой раздел!", XP_RED);
            flush_buffer();
            return 0;
        }
    } else {
        fs_lock();
        fs_remove_file("/etc/live_installer");
        fs_remove_file("/install/sysroot.ovr");
        fs_unlock();
    }

    // 4. Распаковка файлов из ОЗУ с жёлтым XP прогресс-баром по байтам (живой МБ-счётчик на крупных файлах)
    if (ram_buf && bundle_sz >= sizeof(ovr_hdr_t)) {
        const ovr_hdr_t* hdr = (const ovr_hdr_t*)ram_buf;
        if (hdr->magic[0] == 'O' && hdr->magic[1] == 'V' && hdr->magic[2] == 'R' && hdr->magic[3] == '1') {
            uint32_t total = hdr->entry_count;
            // Предподсчёт общего объёма и количества выбранных файлов
            uint64_t total_bytes = 0;
            uint32_t total_files = 0;
            uint32_t scan_pos = sizeof(ovr_hdr_t);
            for (uint32_t i = 0; i < total && scan_pos + sizeof(ovr_rec_t) <= bundle_sz; i++) {
                const ovr_rec_t* rec = (const ovr_rec_t*)(ram_buf + scan_pos);
                scan_pos += sizeof(ovr_rec_t);
                if (scan_pos + rec->path_len + rec->data_len > bundle_sz) break;
                if ((rec->pkg_mask & pkgs) && !rec->is_dir) {
                    total_bytes += rec->data_len;
                    total_files++;
                }
                scan_pos += rec->path_len + rec->data_len;
            }
            if (total_bytes == 0) total_bytes = 1;
            s_cp_total      = total_bytes;
            s_cp_base       = 0;
            s_cp_file_idx   = 0;
            s_cp_file_total = total_files;

            uint32_t pos = sizeof(ovr_hdr_t);
            xp_draw_progress("Пожалуйста, подождите, пока программа установки копирует файлы",
                             "в папки установки overOS. Это может занять несколько минут.",
                             "Копирование файлов системы...", 0, "Копирование...", 1);
            fat32_set_write_progress_cb(li_copy_file_progress);
            ext2_set_write_progress_cb(li_copy_file_progress);
            btrfs_set_write_progress_cb(li_copy_file_progress);
            for (uint32_t i = 0; i < total && pos + sizeof(ovr_rec_t) <= bundle_sz; i++) {
                const ovr_rec_t* rec = (const ovr_rec_t*)(ram_buf + pos);
                pos += sizeof(ovr_rec_t);
                if (pos + rec->path_len + rec->data_len > bundle_sz) break;
                char path[512];
                uint32_t pl = rec->path_len < 511 ? rec->path_len : 511;
                for (uint32_t k = 0; k < pl; k++) path[k] = (char)ram_buf[pos + k];
                path[pl] = '\0';
                const uint8_t* fdata = ram_buf + pos + rec->path_len;
                pos += rec->path_len + rec->data_len;

                if ((rec->pkg_mask & pkgs) == 0) continue;

                const char* base = path;
                for (const char* q = path; *q; q++) if (*q == '/') base = q + 1;
                if (!rec->is_dir) s_cp_file_idx++;
                s_cp_name = base;
                s_cp_flen = rec->is_dir ? 0 : rec->data_len;

                li_copy_file_progress(0);

                fs_lock();
                if (rec->is_dir) {
                    li_mkdir_parents(path);
                    if (!fs_dir_exists(path)) fs_make_folder(path);
                } else {
                    li_mkdir_parents(path);
                    fs_write_file(path, fdata, rec->data_len);
                }
                fs_unlock();
                if (!rec->is_dir) {
                    s_cp_base += rec->data_len;
                    li_copy_file_progress(0);
                }
            }
            fat32_set_write_progress_cb(0);
            ext2_set_write_progress_cb(0);
            btrfs_set_write_progress_cb(0);
        }
    }

    // 5. Ставим /etc/oobe=0 и перезагружаемся в установленную ОС
    fs_lock();
    if (!fs_dir_exists("/etc")) fs_make_folder("/etc");
    fs_write_file("/etc/oobe", "0\n", 2);
    fs_unlock();

    xp_draw_progress("Установка overOS успешно завершена!",
                     "Компьютер будет автоматически перезагружен в установленную систему.",
                     "Завершение установки...", 100, "Перезагрузка...", 1);
    sched_sleep_ms(1500);
    sys_reboot();
    return 1;
}
