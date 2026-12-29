// =============================================================================
// live_installer.c — Live-установщик overOS в ОЗУ (режим загрузки 1).
//
// При наличии /etc/live_installer на загрузочной FAT32-флешке:
//   1. Полностью копирует пакет /install/sysroot.ovr в физическую ОЗУ (PMM).
//   2. Запускает интерактивный мастер установки прямо из ОЗУ:
//        - выбор файловой системы (FAT32 / ext2 / btrfs)
//        - выбор размера корневого раздела (256 / 512 / 1024 МБ / весь диск)
//        - выбор пакетов (Core, Desktop, overGram, Games: DOOM/Quake/overCraft)
//   3. Для ext2 / btrfs создаёт 3-й раздел MBR (type 0x83) после 16 МБ /boot,
//      форматирует его (ext2_format / btrfs_format) и перемонтирует корнем (/).
//   4. Распаковывает только выбранные пакеты из ОЗУ, ставит /etc/oobe=0 и
//      передаёт управление первоначальной настройке (OOBE).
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

#define PKG_CORE     1U
#define PKG_DESKTOP  2U
#define PKG_OVERGRAM 4U
#define PKG_GAMES    8U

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

static uint32_t li_next_free_lba(int disk) {
    uint8_t mbr[512] __attribute__((aligned(64)));
    if (!blk_read(disk, 0, 1, mbr) || mbr[510] != 0x55 || mbr[511] != 0xAA) return 133120;
    uint32_t end = 34816;
    for (int i = 0; i < 2; i++) { // разделы 0 (stage2) и 1 (FAT32 /boot)
        const uint8_t* e = mbr + 446 + i * 16;
        if (!e[4]) continue;
        uint32_t st = (uint32_t)e[8] | ((uint32_t)e[9] << 8) | ((uint32_t)e[10] << 16) | ((uint32_t)e[11] << 24);
        uint32_t sz = (uint32_t)e[12] | ((uint32_t)e[13] << 8) | ((uint32_t)e[14] << 16) | ((uint32_t)e[15] << 24);
        if (st + sz > end) end = st + sz;
    }
    return (end + 2047U) & ~2047U; // выравнивание по 1 МБ
}

static int li_setup_mbr_part3(int disk, uint32_t part3_lba, uint32_t part3_secs) {
    uint8_t mbr[512] __attribute__((aligned(64)));
    if (!blk_read(disk, 0, 1, mbr)) return 0;
    if (mbr[510] != 0x55 || mbr[511] != 0xAA) return 0;
    // MBR entry #2 (3-й раздел, смещение 446 + 32 = 478)
    uint8_t* e = mbr + 446 + 2 * 16;
    for (int i = 0; i < 16; i++) e[i] = 0;
    e[0] = 0x00; // не активный (загрузчик на 0x7F / FAT32 /boot)
    e[4] = 0x83; // Linux native (ext2 / btrfs)
    e[8]  = (uint8_t)(part3_lba & 0xFF);
    e[9]  = (uint8_t)((part3_lba >> 8) & 0xFF);
    e[10] = (uint8_t)((part3_lba >> 16) & 0xFF);
    e[11] = (uint8_t)((part3_lba >> 24) & 0xFF);
    e[12] = (uint8_t)(part3_secs & 0xFF);
    e[13] = (uint8_t)((part3_secs >> 8) & 0xFF);
    e[14] = (uint8_t)((part3_secs >> 16) & 0xFF);
    e[15] = (uint8_t)((part3_secs >> 24) & 0xFF);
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

    // 1. Копируем системный пакет /install/sysroot.ovr полностью в ОЗУ
    uint8_t* ram_buf = 0;
    if (bundle_sz >= sizeof(ovr_hdr_t)) {
        size_t pages = (bundle_sz + PAGE_SIZE - 1) / PAGE_SIZE;
        void* phys = pmm_alloc_pages(pages);
        if (!phys) {
            kputs("[ERROR] Недостаточно ОЗУ для копирования Live-образа!\n", 0xFF5555);
            flush_buffer();
            return 0;
        }
        ram_buf = (uint8_t*)PHYS_TO_VIRT(phys);
        kputs("Копирование установочного образа в оперативную память...\n", 0xFFFF55);
        uint32_t done = 0;
        while (done < bundle_sz) {
            uint32_t chunk = bundle_sz - done;
            if (chunk > 262144) chunk = 262144; // 256 КБ за шаг
            fs_lock();
            int r = fs_read_at("/install/sysroot.ovr", done, ram_buf + done, chunk);
            fs_unlock();
            if (r <= 0) break;
            done += (uint32_t)r;
            li_print_bar("RAM Copy", (uint32_t)(((uint64_t)done * 100ULL) / bundle_sz));
        }
        kputs("\nОбраз полностью загружен в ОЗУ (", 0x55FF55);
        li_print_u32(bundle_sz / (1024 * 1024), 0xFFFFFF);
        kputs(" МБ). Установщик работает автономно.\n\n", 0x55FF55);
        flush_buffer();
    } else {
        kputs("[WARN] /install/sysroot.ovr не найден — будет выполнена быстрая разметка.\n\n", 0xFFFF55);
        flush_buffer();
    }

    int disk = mount_root_disk();
    uint32_t disk_mb = (disk >= 0) ? blk_size_mb(disk) : 512;
    kputs("Целевой диск: USB Disk #", 0xAAAAAA);
    li_print_u32(disk >= 0 ? (uint32_t)disk : 0, 0xFFFFFF);
    kputs(" (", 0xAAAAAA);
    li_print_u32(disk_mb, 0xFFFFFF);
    kputs(" МБ)\n\n", 0xAAAAAA);

    // 2. Выбор файловой системы
    char line[32];
    int fs_choice = FS_EXT2;
    kputs("Шаг 1/3 — Выберите файловую систему для overOS:\n", 0x55FFFF);
    kputs("  1) FAT32  (классическая, совместима с Windows/Linux)\n", 0xFFFFFF);
    kputs("  2) ext2   (Linux POSIX ФС, 4К блоки, inode) [Рекомендуется]\n", 0x55FF55);
    kputs("  3) btrfs  (CoW B-tree ФС с контрольными суммами CRC32C)\n", 0xFFFFFF);
    kputs("> ", 0xFFFF55);
    flush_buffer();
    tty_line_read(0, line, sizeof(line));
    if (line[0] == '1')      fs_choice = FS_FAT32;
    else if (line[0] == '3') fs_choice = FS_BTRFS;
    else                     fs_choice = FS_EXT2;

    // 3. Выбор размера раздела
    uint32_t size_mb = 512;
    kputs("\nШаг 2/3 — Выберите размер корневого раздела:\n", 0x55FFFF);
    kputs("  1) 256 МБ\n  2) 512 МБ\n  3) 1024 МБ\n  4) Весь доступный диск\n> ", 0xFFFFFF);
    flush_buffer();
    tty_line_read(0, line, sizeof(line));
    if (line[0] == '1')      size_mb = 256;
    else if (line[0] == '2') size_mb = 512;
    else if (line[0] == '3') size_mb = 1024;
    else                     size_mb = (disk_mb > 32) ? (disk_mb - 20) : 256;

    // 4. Выбор пакетов
    uint32_t pkgs = PKG_CORE | PKG_DESKTOP | PKG_OVERGRAM;
    for (;;) {
        kputs("\nШаг 3/3 — Состав устанавливаемых пакетов (введите 2-4 для переключения, Enter для старта):\n", 0x55FFFF);
        kputs("  [X] 1) Core System (ядро, драйверы, POSIX ELF, libc) [обязательно]\n", 0xAAAAAA);
        kputs((pkgs & PKG_DESKTOP)  ? "  [X]" : "  [ ]", 0x55FF55);
        kputs(" 2) Desktop Suite (рабочий стол, overFiles, overWeb, overTerm)\n", 0xFFFFFF);
        kputs((pkgs & PKG_OVERGRAM) ? "  [X]" : "  [ ]", 0x55FF55);
        kputs(" 3) overGram (Telegram MTProto 2.0 клиент)\n", 0xFFFFFF);
        kputs((pkgs & PKG_GAMES)    ? "  [X]" : "  [ ]", 0x55FF55);
        kputs(" 4) Игры (DOOM, Quake 2/3, overCraft)\n", 0xFFFFFF);
        kputs("Enter = Начать установку > ", 0xFFFF55);
        flush_buffer();
        tty_line_read(0, line, sizeof(line));
        if (line[0] == '2')      pkgs ^= PKG_DESKTOP;
        else if (line[0] == '3') pkgs ^= PKG_OVERGRAM;
        else if (line[0] == '4') pkgs ^= PKG_GAMES;
        else break;
    }

    // 5. Разметка и форматирование
    kputs("\nПодготовка разделов и форматирование...\n", 0xFFFF55);
    flush_buffer();
    if (fs_choice == FS_EXT2 || fs_choice == FS_BTRFS) {
        blk_dev_t* bd = blk_get(disk);
        uint32_t part3_lba = li_next_free_lba(disk); // сразу после FAT32 /boot без перекрытия!
        uint32_t max_secs = (bd && bd->blocks > part3_lba + 4096) ? (bd->blocks - part3_lba) : 0;
        uint32_t want_secs = size_mb * 2048U;
        if (want_secs > max_secs) want_secs = max_secs;
        if (want_secs < 65536) {
            kputs("[ERROR] На диске недостаточно места для раздела ext2/btrfs!\n", 0xFF5555);
            flush_buffer();
            return 0;
        }
        li_setup_mbr_part3(disk, part3_lba, want_secs);
        int fmt_ok = (fs_choice == FS_EXT2)
            ? ext2_format(disk, part3_lba, want_secs, "OVEROS_EXT2")
            : btrfs_format(disk, part3_lba, want_secs, "OVEROS_BTRFS");
        if (!fmt_ok) {
            kputs("[ERROR] Ошибка форматирования целевого раздела!\n", 0xFF5555);
            flush_buffer();
            return 0;
        }
        kputs("[OK] Раздел отформатирован в ", 0x55FF55);
        kputs(fs_choice == FS_EXT2 ? "ext2" : "btrfs", 0xFFFFFF);
        kputs(" (", 0xAAAAAA);
        li_print_u32(want_secs / 2048U, 0xFFFFFF);
        kputs(" МБ). Монтирование нового корня...\n", 0xAAAAAA);
        flush_buffer();

        if (!mount_remount_root(disk, part3_lba, fs_choice)) {
            kputs("[ERROR] Не удалось смонтировать новый корневой раздел!\n", 0xFF5555);
            flush_buffer();
            return 0;
        }
    } else {
        // FAT32: убираем маркер Live-установщика
        fs_lock();
        fs_remove_file("/etc/live_installer");
        fs_unlock();
    }

    // 6. Распаковка выбранных пакетов из ОЗУ на новую ФС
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

                if ((rec->pkg_mask & pkgs) == 0) continue; // пакет исключён пользователем!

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
                if ((i & 7) == 0 || i + 1 == total) {
                    li_print_bar("Install ", (uint32_t)(((uint64_t)(i + 1) * 100ULL) / total));
                }
            }
            kputs("\nУстановлено объектов: ", 0x55FF55);
            li_print_u32(written, 0xFFFFFF);
            kputs("\n", 0xFFFFFF);
        }
    }

    // 7. Гарантируем запуск первоначальной настройки (OOBE) после установки
    fs_lock();
    if (!fs_dir_exists("/etc")) fs_make_folder("/etc");
    fs_write_file("/etc/oobe", "0\n", 2);
    fs_unlock();

    kputs("\n[OK] Установка завершена! Переход к первоначальной настройке (OOBE)...\n", 0x55FF55);
    flush_buffer();
    sched_sleep_ms(1200);
    clear_screen(0x000000);
    return 1;
}
