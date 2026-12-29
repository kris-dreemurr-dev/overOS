// =============================================================================
// live_installer.c — Live-установщик overOS в ОЗУ (режим загрузки 1).
//
// Минимальная Live-среда на флешке содержит только ядро, минимальную оболочку
// и единый архив /install/sysroot.ovr. При запуске:
//   1. Архив /install/sysroot.ovr полностью загружается в ОЗУ (PMM).
//   2. Однокнопочный TUI без прокрутки (нажал 1-4 / стрелки — сразу обновилось
//      на месте, без Enter после каждой цифры; Esc — выход в обрезанную Live-среду).
//   3. При выборе ext2 / btrfs раздел #1 (LBA 2048) переразмечается в MBR
//      (type 0x83), форматируется прямо из ОЗУ, перемонтируется корнем (/) и
//      в него распаковываются только выбранные пакеты (включая /sys/KERNEL.BIN).
//   4. Ставится /etc/oobe=0 и выполняется перезагрузка в установленную ОС.
// =============================================================================

#include "live_installer.h"
#include "tty.h"
#include "sched.h"
#include "../fs/fs.h"
#include "../fs/mount.h"
#include "../fs/ext2.h"
#include "../fs/btrfs.h"
#include "../drivers/blk.h"
#include "../memory/pmm.h"
#include "../memory/vmm.h"

extern void kputs(const char* str, uint32_t color);
extern void kputc(char c, uint32_t color);
extern void flush_buffer(void);
extern void clear_screen(uint32_t color);
extern void sys_reboot(void);

#define PKG_CORE     1U
#define PKG_DESKTOP  2U
#define PKG_OVERGRAM 4U
#define PKG_GAMES    8U

#define KEY_NONE  0
#define KEY_1     '1'
#define KEY_2     '2'
#define KEY_3     '3'
#define KEY_4     '4'
#define KEY_ENTER '\n'
#define KEY_ESC   27
#define KEY_BS    8
#define KEY_UP    0x101
#define KEY_DOWN  0x102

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

static void li_print_u32(uint32_t v, uint32_t col) {
    char b[16];
    int n = 0;
    do { b[n++] = (char)('0' + (v % 10)); v /= 10; } while (v && n < 15);
    while (n) kputc(b[--n], col);
}

static void li_print_bar(const char* label, uint32_t pct) {
    if (pct > 100) pct = 100;
    kputs("\r", 0xFFFFFF);
    kputs(label, 0x55FFFF);
    kputs(" [", 0xAAAAAA);
    uint32_t filled = pct / 4; // 25 символов
    for (uint32_t i = 0; i < 25; i++) kputc(i < filled ? '#' : '-', i < filled ? 0x55FF55 : 0x555555);
    kputs("] ", 0xAAAAAA);
    li_print_u32(pct, 0xFFFFFF);
    kputs("%   ", 0xFFFFFF);
    flush_buffer();
}

// Мгновенное чтение одного нажатия клавиши (без Enter) из очереди скан-кодов tty0
static int li_read_key(void) {
    int ext = 0;
    for (;;) {
        uint8_t sc = 0;
        if (!tty_kbd_pop(0, &sc)) {
            sched_sleep_ms(10);
            continue;
        }
        if (sc == 0xE0) { ext = 1; continue; }
        if (sc & 0x80)  { ext = 0; continue; } // отпускание клавиши
        if (ext) {
            ext = 0;
            if (sc == 0x48) return KEY_UP;
            if (sc == 0x50) return KEY_DOWN;
            continue;
        }
        if (sc == 0x01) return KEY_ESC;
        if (sc == 0x1C || sc == 0x39) return KEY_ENTER; // Enter / Space
        if (sc == 0x0E) return KEY_BS;
        if (sc == 0x02) return KEY_1;
        if (sc == 0x03) return KEY_2;
        if (sc == 0x04) return KEY_3;
        if (sc == 0x05) return KEY_4;
    }
}

static void li_header(int disk, uint32_t disk_mb, uint32_t bundle_mb) {
    clear_screen(0x000033);
    kputs("====================================================================\n", 0x55FFFF);
    kputs("   overOS Live RAM Installer  /  Установщик overOS из ОЗУ           \n", 0xFFFFFF);
    kputs("====================================================================\n", 0x55FFFF);
    kputs("  Диск: USB #", 0xAAAAAA);
    li_print_u32(disk >= 0 ? (uint32_t)disk : 0, 0xFFFFFF);
    kputs(" (", 0xAAAAAA);
    li_print_u32(disk_mb, 0xFFFFFF);
    kputs(" МБ)   |   Архив в ОЗУ: ", 0xAAAAAA);
    li_print_u32(bundle_mb, 0x55FF55);
    kputs(" МБ (автономно)\n\n", 0x55FF55);
}

static void li_fmt_progress(uint32_t pct) {
    li_print_bar("Format  ", pct);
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

// Находит слот раздела данных в MBR (первый не-0x7F раздел, обычно слот 1 на LBA 2048)
// и переписывает его под выбранный тип (0x83 для ext2/btrfs) и размер.
static int li_repartition_root(int disk, uint8_t ptype, uint32_t part_lba, uint32_t part_secs) {
    uint8_t mbr[512] __attribute__((aligned(64)));
    if (!blk_read(disk, 0, 1, mbr)) return 0;
    if (mbr[510] != 0x55 || mbr[511] != 0xAA) return 0;

    int slot = 1;
    for (int i = 0; i < 4; i++) {
        uint8_t t = mbr[446 + i * 16 + 4];
        if (t && t != 0x7F) { slot = i; break; }
    }
    // Очищаем прочие слоты данных (чтобы не оставалось старых разделов)
    for (int i = 0; i < 4; i++) {
        if (mbr[446 + i * 16 + 4] == 0x7F) continue;
        for (int b = 0; b < 16; b++) mbr[446 + i * 16 + b] = 0;
    }

    uint8_t* e = mbr + 446 + slot * 16;
    e[0]  = 0x80; // активный раздел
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

int live_installer_check_and_run(void) {
    fs_lock();
    int is_live = fs_file_exists("/etc/live_installer");
    uint32_t bundle_sz = is_live ? fs_file_size("/install/sysroot.ovr") : 0;
    fs_unlock();
    if (!is_live) return 0;

    clear_screen(0x000033);
    kputs("====================================================================\n", 0x55FFFF);
    kputs("   overOS Live RAM Installer  /  Установщик overOS из ОЗУ           \n", 0xFFFFFF);
    kputs("====================================================================\n\n", 0x55FFFF);

    // 1. Полностью копируем /install/sysroot.ovr в ОЗУ до любых изменений диска
    uint8_t* ram_buf = 0;
    if (bundle_sz >= sizeof(ovr_hdr_t)) {
        size_t pages = (bundle_sz + PAGE_SIZE - 1) / PAGE_SIZE;
        void* phys = pmm_alloc_pages(pages);
        if (!phys) {
            kputs("[ERROR] Недостаточно ОЗУ для загрузки Live-архива!\n", 0xFF5555);
            flush_buffer();
            return 0;
        }
        ram_buf = (uint8_t*)PHYS_TO_VIRT(phys);
        kputs("Загрузка установочного архива в оперативную память...\n", 0xFFFF55);
        uint32_t done = 0;
        while (done < bundle_sz) {
            uint32_t chunk = bundle_sz - done;
            if (chunk > 262144) chunk = 262144;
            fs_lock();
            int r = fs_read_at("/install/sysroot.ovr", done, ram_buf + done, chunk);
            fs_unlock();
            if (r <= 0) break;
            done += (uint32_t)r;
            li_print_bar("RAM Copy", (uint32_t)(((uint64_t)done * 100ULL) / bundle_sz));
        }
        kputs("\n", 0xFFFFFF);
    }

    int disk = mount_root_disk();
    uint32_t disk_mb = (disk >= 0) ? blk_size_mb(disk) : 512;
    uint32_t bundle_mb = (bundle_sz + (1024 * 1024 - 1)) / (1024 * 1024);

    // 2. Однокнопочный мастер установки (шаги 1..3 без прокрутки и лишних Enter)
    int step = 1;
    int fs_idx = 1;     // 0=FAT32, 1=ext2, 2=btrfs
    int sz_idx = 1;     // 0=256M, 1=512M, 2=1024M, 3=весь диск
    uint32_t pkgs = PKG_CORE | PKG_DESKTOP | PKG_OVERGRAM;

    while (step >= 1 && step <= 3) {
        li_header(disk, disk_mb, bundle_mb);
        if (step == 1) {
            kputs("Шаг 1/3 — Файловая система для overOS:\n\n", 0x55FFFF);
            kputs(fs_idx == 0 ? "  [*] " : "  [ ] ", fs_idx == 0 ? 0x55FF55 : 0xAAAAAA);
            kputs("1) FAT32  (совместима с Windows/Linux)\n", fs_idx == 0 ? 0xFFFFFF : 0xAAAAAA);
            kputs(fs_idx == 1 ? "  [*] " : "  [ ] ", fs_idx == 1 ? 0x55FF55 : 0xAAAAAA);
            kputs("2) ext2   (Linux POSIX ФС, 4К блоки, inode) [Рекомендуется]\n", fs_idx == 1 ? 0xFFFFFF : 0xAAAAAA);
            kputs(fs_idx == 2 ? "  [*] " : "  [ ] ", fs_idx == 2 ? 0x55FF55 : 0xAAAAAA);
            kputs("3) btrfs  (CoW B-tree ФС с CRC32C)\n", fs_idx == 2 ? 0xFFFFFF : 0xAAAAAA);
            kputs("\n[1-3 / Стрелки] Выбор   [Enter] Далее   [Esc] Выйти в Live-оболочку\n", 0xFFFF55);
            flush_buffer();

            int k = li_read_key();
            if (k == KEY_1) fs_idx = 0;
            else if (k == KEY_2) fs_idx = 1;
            else if (k == KEY_3) fs_idx = 2;
            else if (k == KEY_UP && fs_idx > 0) fs_idx--;
            else if (k == KEY_DOWN && fs_idx < 2) fs_idx++;
            else if (k == KEY_ENTER) step = 2;
            else if (k == KEY_ESC) { step = 0; break; }
        } else if (step == 2) {
            kputs("Шаг 2/3 — Размер корневого раздела:\n\n", 0x55FFFF);
            const char* labels[4] = {
                "1) 256 МБ",
                "2) 512 МБ",
                "3) 1024 МБ",
                "4) Весь доступный диск"
            };
            for (int i = 0; i < 4; i++) {
                kputs(sz_idx == i ? "  [*] " : "  [ ] ", sz_idx == i ? 0x55FF55 : 0xAAAAAA);
                kputs(labels[i], sz_idx == i ? 0xFFFFFF : 0xAAAAAA);
                kputs("\n", 0xFFFFFF);
            }
            kputs("\n[1-4 / Стрелки] Выбор   [Enter] Далее   [Backspace] Назад   [Esc] Выход\n", 0xFFFF55);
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
            else if (k == KEY_ESC) { step = 0; break; }
        } else if (step == 3) {
            kputs("Шаг 3/3 — Состав устанавливаемых пакетов (нажмите 2-4 для переключения):\n\n", 0x55FFFF);
            kputs("  [X] 1) Core System (ядро, драйверы, POSIX ELF, libc) [обязательно]\n", 0xAAAAAA);
            kputs((pkgs & PKG_DESKTOP)  ? "  [X] " : "  [ ] ", (pkgs & PKG_DESKTOP)  ? 0x55FF55 : 0x777777);
            kputs("2) Desktop Suite (рабочий стол, overFiles, overWeb, overTerm)\n", 0xFFFFFF);
            kputs((pkgs & PKG_OVERGRAM) ? "  [X] " : "  [ ] ", (pkgs & PKG_OVERGRAM) ? 0x55FF55 : 0x777777);
            kputs("3) overGram (Telegram MTProto 2.0 клиент)\n", 0xFFFFFF);
            kputs((pkgs & PKG_GAMES)    ? "  [X] " : "  [ ] ", (pkgs & PKG_GAMES)    ? 0x55FF55 : 0x777777);
            kputs("4) Игры (DOOM, Quake 2/3, overCraft)\n", 0xFFFFFF);
            kputs("\n[2-4] Вкл/выкл пакет   [Enter] Начать установку   [Backspace] Назад   [Esc] Выход\n", 0xFFFF55);
            flush_buffer();

            int k = li_read_key();
            if (k == KEY_2) pkgs ^= PKG_DESKTOP;
            else if (k == KEY_3) pkgs ^= PKG_OVERGRAM;
            else if (k == KEY_4) pkgs ^= PKG_GAMES;
            else if (k == KEY_BS) step = 2;
            else if (k == KEY_ENTER) step = 4;
            else if (k == KEY_ESC) { step = 0; break; }
        }
    }

    // Если пользователь отменил установку — выходим в урезанную Live-оболочку
    if (step == 0) {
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

    // 3. Разметка и форматирование прямо из ОЗУ
    li_header(disk, disk_mb, bundle_mb);
    kputs("Подготовка разделов и форматирование...\n", 0xFFFF55);
    flush_buffer();

    if (fs_choice == FS_EXT2 || fs_choice == FS_BTRFS) {
        blk_dev_t* bd = blk_get(disk);
        uint32_t part_lba = 2048; // 1 МБ (сразу после MBR и Stage 2)
        uint32_t max_secs = (bd && bd->blocks > part_lba + 4096) ? (bd->blocks - part_lba) : 0;
        uint32_t want_secs = size_mb * 2048U;
        if (want_secs > max_secs) want_secs = max_secs;
        if (want_secs < 65536) {
            kputs("[ERROR] На диске недостаточно места!\n", 0xFF5555);
            flush_buffer();
            return 0;
        }
        if (!li_repartition_root(disk, 0x83, part_lba, want_secs)) {
            kputs("[ERROR] Не удалось обновить таблицу разделов MBR!\n", 0xFF5555);
            flush_buffer();
            return 0;
        }
        ext2_set_progress_cb(li_fmt_progress);
        int fmt_ok = (fs_choice == FS_EXT2)
            ? ext2_format(disk, part_lba, want_secs, "OVEROS_EXT2")
            : btrfs_format(disk, part_lba, want_secs, "OVEROS_BTRFS");
        ext2_set_progress_cb(0);
        if (fs_choice == FS_EXT2) kputs("\n", 0xFFFFFF);
        if (!fmt_ok) {
            kputs("[ERROR] Ошибка форматирования раздела!\n", 0xFF5555);
            flush_buffer();
            return 0;
        }
        kputs("[OK] Раздел отформатирован в ", 0x55FF55);
        kputs(fs_choice == FS_EXT2 ? "ext2" : "btrfs", 0xFFFFFF);
        kputs(" (", 0xAAAAAA);
        li_print_u32(want_secs / 2048U, 0xFFFFFF);
        kputs(" МБ). Монтирование нового корня...\n", 0xAAAAAA);
        flush_buffer();

        if (!mount_remount_root(disk, part_lba, fs_choice)) {
            kputs("[ERROR] Не удалось смонтировать новый корневой раздел!\n", 0xFF5555);
            flush_buffer();
            return 0;
        }
    } else {
        // FAT32: убираем маркер и архив установщика, распаковываем поверх
        fs_lock();
        fs_remove_file("/etc/live_installer");
        fs_remove_file("/install/sysroot.ovr");
        fs_unlock();
    }

    // 4. Распаковка выбранных пакетов из ОЗУ на новую ФС
    if (ram_buf && bundle_sz >= sizeof(ovr_hdr_t)) {
        const ovr_hdr_t* hdr = (const ovr_hdr_t*)ram_buf;
        if (hdr->magic[0] == 'O' && hdr->magic[1] == 'V' && hdr->magic[2] == 'R' && hdr->magic[3] == '1') {
            uint32_t pos = sizeof(ovr_hdr_t);
            uint32_t total = hdr->entry_count;
            uint32_t written = 0;
            kputs("Распаковка системы из ОЗУ...\n", 0xFFFF55);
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

                fs_lock();
                if (rec->is_dir) {
                    li_mkdir_parents(path);
                    if (!fs_dir_exists(path)) fs_make_folder(path);
                } else {
                    li_mkdir_parents(path);
                    fs_write_file(path, fdata, rec->data_len);
                }
                fs_unlock();
                written++;
                if ((i & 3) == 0 || i + 1 == total) {
                    li_print_bar("Install ", (uint32_t)(((uint64_t)(i + 1) * 100ULL) / total));
                }
            }
            kputs("\nУстановлено объектов: ", 0x55FF55);
            li_print_u32(written, 0xFFFFFF);
            kputs("\n", 0xFFFFFF);
        }
    }

    // 5. Ставим флаг OOBE (первоначальная настройка) и перезагружаем ПК в основную ОС
    fs_lock();
    if (!fs_dir_exists("/etc")) fs_make_folder("/etc");
    fs_write_file("/etc/oobe", "0\n", 2);
    fs_unlock();

    kputs("\n[OK] Установка overOS завершена! Перезагрузка в установленную систему...\n", 0x55FF55);
    flush_buffer();
    sched_sleep_ms(1500);
    sys_reboot();
    return 1;
}
