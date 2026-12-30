#include "fs.h"
#include "fat32.h"
#include "ext2.h"
#include "btrfs.h"
#include "mount.h"

extern void sched_yield(void);
extern volatile uint32_t timer_ticks;
#include "../kernel/sched.h"

static volatile int g_fs_lock = 0;
volatile uint32_t   g_fs_lock_since = 0;
char                g_fs_lock_holder[24] = {0};
char                g_fs_lock_op[16]     = {0};
char                g_fs_lock_path[96]   = {0};

static void fs_wd_set(const char* op, const char* path) {
    int i = 0;
    if (op) while (op[i] && i < 15) { g_fs_lock_op[i] = op[i]; i++; }
    g_fs_lock_op[i] = '\0';
    i = 0;
    if (path) while (path[i] && i < 95) { g_fs_lock_path[i] = path[i]; i++; }
    g_fs_lock_path[i] = '\0';
}

void fs_lock(void) {
    while (__sync_lock_test_and_set(&g_fs_lock, 1)) sched_yield();
    task_t* t = sched_get_current_task();
    int i = 0;
    const char* nm = (t && t->name[0]) ? t->name : "kernel";
    while (nm[i] && i < 23) { g_fs_lock_holder[i] = nm[i]; i++; }
    g_fs_lock_holder[i] = '\0';
    g_fs_lock_op[0] = '\0';
    g_fs_lock_path[0] = '\0';
    g_fs_lock_since = timer_ticks ? timer_ticks : 1;
}

void fs_unlock(void) {
    g_fs_lock_since = 0;
    __sync_lock_release(&g_fs_lock);
}

void fs_lock_touch(void) {
    extern volatile uint32_t g_wd_kmain_hb;
    if (g_fs_lock_since) g_fs_lock_since = timer_ticks ? timer_ticks : 1;
    if (g_wd_kmain_hb) g_wd_kmain_hb = timer_ticks ? timer_ticks : 1;
}


// ----------------------------------------------------------------------------
// Текущий каталог — у каждого свой
//
// Раньше позиция FAT-драйвера была состоянием на всю систему: оболочка TTY
// двигала её командой cd, а при Alt+F1..F6 ядро заново проходило путь нового
// TTY. Программа в фоновом TTY, работавшая с относительным именем, попадала не
// в свой каталог. Теперь позиция драйвера — деталь ОДНОЙ операции: перед каждой
// мы переходим в каталог вызывающего (оболочка своего TTY или процесс), а
// g_fat_dir помнит, где драйвер уже стоит, чтобы не ходить по каталогам зря.
// ----------------------------------------------------------------------------
extern const char* fs_caller_cwd(void);          // ядро: tty_cwd() или task_t.cwd процесса
extern void        fs_caller_set_cwd(const char* abs_path);

// Где сейчас стоит драйвер на каждом томе ("" — неизвестно)
static char g_fat_dirs[FAT32_MAX_VOLS][512];
#define g_fat_dir (g_fat_dirs[0])

static int fs_streq(const char* a, const char* b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

// Проход по абсолютному пути напрямую драйвером (без синхронизации — её делаем мы)
static void fat_goto(const char* path) {
    fat32_go_root();
    if (!path) return;
    char comp[FS_NAME_MAX];
    const char* p = path;
    while (*p) {
        while (*p == '/') p++;
        int n = 0;
        while (*p && *p != '/') {
            if (n < (int)sizeof(comp) - 1) comp[n++] = *p;
            p++;
        }
        comp[n] = '\0';
        if (n > 0) fat32_change_dir(comp);
    }
}

static void fs_sync_cwd(void) {
    fat32_select(0);
    const char* want = fs_caller_cwd();
    if (!want || !want[0]) want = "/";
    if (g_fat_dir[0] && fs_streq(g_fat_dir, want)) return;
    fat_goto(want);
    int i = 0;
    while (want[i] && i < (int)sizeof(g_fat_dir) - 1) { g_fat_dir[i] = want[i]; i++; }
    g_fat_dir[i] = '\0';
}

// Драйвер сдвинули вручную (cd, go_root, монтирование) — кэш больше не верен
static void fs_dir_cache_drop(void) { g_fat_dir[0] = '\0'; }

// Запоминаем, где стоит драйвер
static void fs_dir_cache_set(const char* path) {
    int i = 0;
    while (path[i] && i < (int)sizeof(g_fat_dir) - 1) { g_fat_dir[i] = path[i]; i++; }
    g_fat_dir[i] = '\0';
}

// Монтирование теперь дело fs/mount.c: корень ищется среди всех дисков
int fs_mount(int root_mode) {
    (void)root_mode;
    return mount_root();
}

// Том перемонтирован или снят: позиция драйвера на нём больше не верна
void fs_volume_changed(int vol) {
    if (vol >= 0 && vol < FAT32_MAX_VOLS) g_fat_dirs[vol][0] = '\0';
}

// ----------------------------------------------------------------------------
// Точки монтирования
//
// Путь внутри /media/<имя> ведёт на другой том. Для таких путей fs.c сам
// собирает абсолютный путь (каталог вызывающего + имя, с "." и ".."),
// выбирает том и отдаёт драйверу путь уже ВНУТРИ тома. Всё остальное идёт на
// корень ровно так же, как раньше, -- со всеми привычками старого кода
// (относительные имена от каталога вызывающего), чтобы ничего не сломать.
// ----------------------------------------------------------------------------
static int fs_starts(const char* s, const char* p) {
    while (*p) if (*s++ != *p++) return 0;
    return 1;
}

// Внутри ли путь точки монтирования (или это сам /media)
static int in_media(const char* abs) {
    return fs_starts(abs, MOUNT_MEDIA) && (abs[6] == '\0' || abs[6] == '/');
}

// Абсолютный нормализованный путь: base + name, без "." и "..", без двойных '/'
static void fs_abs(const char* name, char* out, int max) {
    char tmp[512];
    int n = 0;
    if (name[0] != '/') {
        const char* base = fs_caller_cwd();
        if (!base || !base[0]) base = "/";
        while (base[n] && n < (int)sizeof(tmp) - 2) { tmp[n] = base[n]; n++; }
        tmp[n++] = '/';
    }
    for (int i = 0; name[i] && n < (int)sizeof(tmp) - 1; i++) tmp[n++] = name[i];
    tmp[n] = '\0';

    int o = 0;
    out[o++] = '/';
    const char* p = tmp;
    while (*p) {
        while (*p == '/') p++;
        const char* seg = p;
        int len = 0;
        while (p[len] && p[len] != '/') len++;
        p += len;
        if (!len || (len == 1 && seg[0] == '.')) continue;
        if (len == 2 && seg[0] == '.' && seg[1] == '.') {
            while (o > 1 && out[o - 1] != '/') o--;
            if (o > 1) o--;
            continue;
        }
        if (o > 1 && o < max - 1) out[o++] = '/';
        for (int k = 0; k < len && o < max - 1; k++) out[o++] = seg[k];
    }
    out[o] = '\0';
}

// Куда идёт операция с именем name. 0 -- по-старому, на корень (драйвер уже
// стоит в каталоге вызывающего, имя отдаётся как есть). Иначе -- номер тома,
// а в *path -- путь внутри него. Каталог вызывающего внутри /media, а имя
// уводит наружу ("../../etc") -- тоже том 0, но с готовым абсолютным путём.
static char s_route_buf[512];
static int fs_route(const char* name, const char** path) {
    if (!name) { *path = ""; return 0; }
    const char* cwd = fs_caller_cwd();
    int cwd_media = cwd && in_media(cwd);
    if (!cwd_media && !(name[0] == '/' && in_media(name))) { *path = name; return 0; }
    fs_abs(name, s_route_buf, sizeof(s_route_buf));
    const char* rest;
    int vol = mount_route(s_route_buf, &rest);
    *path = vol ? rest : s_route_buf;
    return vol ? vol : -1;                     // -1: корень, но путь уже абсолютный
}

// Выбрать том перед вызовом драйвера. Для тома 0 по-старому -- ещё и
// перейти в каталог вызывающего.
static void fs_enter(int vol) {
    if (vol <= 0) {
        fat32_select(0);
        if (vol == 0) fs_sync_cwd();
        return;
    }
    fat32_select(vol);
}

// Разбить абсолютный путь на каталог и последний элемент ("/a/b/c" -> "/a/b", "c")
static const char* split_leaf(const char* p, char* dir, int max) {
    const char* last = 0;
    for (const char* c = p; *c; c++) if (*c == '/') last = c;
    int n = 0;
    if (last) for (const char* c = p; c < last && n < max - 1; c++) dir[n++] = *c;
    if (n == 0) dir[n++] = '/';
    dir[n] = '\0';
    return last ? last + 1 : p;
}

// Создание файла/каталога по пути: сами переходим в каталог-родитель, потому что
// fat32_make_folder умеет только имя внутри текущего каталога (раньше из-за этого
// "mkdir a/b" молча создавал мусор, а ядро обходило путь руками в user_mode.c).
static int fs_vol_idx(int vol) { return vol < 0 ? 0 : vol; }

static void fs_resolve_vol_abs(int vol, const char* rp, char* out, int max) {
    if (vol == 0) fs_abs(rp, out, max);
    else {
        int i = 0;
        while (rp[i] && i < max - 1) { out[i] = rp[i]; i++; }
        out[i] = '\0';
    }
}

static int fs_create_entry(const char* path, int is_dir) {
    if (!path || !path[0]) return 0;

    const char* rp;
    int vol = fs_route(path, &rp);
    int vidx = fs_vol_idx(vol);
    int fst = mount_vol_fs(vidx);
    if (fst == FS_EXT2 || fst == FS_BTRFS) {
        char absp[512];
        fs_resolve_vol_abs(vol, rp, absp, sizeof(absp));
        if (vol < 0 && in_media(absp)) return 0;
        if (fst == FS_EXT2) return is_dir ? ext2_make_folder(vidx, absp) : ext2_touch(vidx, absp);
        return is_dir ? btrfs_make_folder(vidx, absp) : btrfs_touch(vidx, absp);
    }
    if (vol != 0) {                    // на съёмный том или абсолютным путём из /media
        char dir[512];
        const char* leaf = split_leaf(rp, dir, sizeof(dir));
        if (!leaf[0] || (vol < 0 && in_media(rp))) return 0;   // в самом /media создавать нечего
        fs_enter(vol);
        fat_goto(dir);
        int r = is_dir ? fat32_make_folder(leaf) : fat32_touch(leaf);
        fs_volume_changed(vol < 0 ? 0 : vol);
        return r;
    }

    const char* last_slash = 0;
    for (const char* c = path; *c; c++) if (*c == '/') last_slash = c;

    if (!last_slash) {                 // просто имя — в каталоге вызывающего
        fs_sync_cwd();
        return is_dir ? fat32_make_folder(path) : fat32_touch(path);
    }

    char dir[512];
    int n = 0;
    if (path[0] != '/') {              // относительный: дописываем к каталогу вызывающего
        const char* base = fs_caller_cwd();
        if (!base || !base[0]) base = "/";
        while (base[n] && n < (int)sizeof(dir) - 2) { dir[n] = base[n]; n++; }
        if (n == 0 || dir[n - 1] != '/') dir[n++] = '/';
    }
    for (const char* c = path; c < last_slash && n < (int)sizeof(dir) - 1; c++) dir[n++] = *c;
    dir[n] = '\0';
    if (n == 0) { dir[0] = '/'; dir[1] = '\0'; }

    fat32_select(0);
    fat_goto(dir);
    int r = is_dir ? fat32_make_folder(last_slash + 1) : fat32_touch(last_slash + 1);
    fs_dir_cache_drop();
    return r;
}

int fs_touch(const char* name) {
    return fs_create_entry(name, 0);
}

// Листинг текущего каталога в консоли ядра
void fs_dir(void) {
    const char* cwd = fs_caller_cwd();
    if (cwd && in_media(cwd)) {
        const char* rest;
        int vol = mount_route(cwd, &rest);
        fat32_select(vol);
        fat_goto(vol ? rest : cwd);
        fat32_dir();
        fs_volume_changed(vol);
        return;
    }
    fs_sync_cwd();
    fat32_dir();
}

void fs_go_root(void) {
    if (mount_vol_fs(0) == FS_FAT32) {
        fat32_select(0);
        fat32_go_root();
    }
    fs_caller_set_cwd("/");
    fs_dir_cache_set("/");
}

int fs_change_dir(const char* name) {
    const char* rp;
    int vol = fs_route(name, &rp);
    int vidx = fs_vol_idx(vol);
    int fst = mount_vol_fs(vidx);
    if (fst == FS_EXT2 || fst == FS_BTRFS) {
        char target[512];
        fs_abs(name, target, sizeof(target));
        char vpath[512];
        fs_resolve_vol_abs(vol, rp, vpath, sizeof(vpath));
        int ok = (vpath[0] == '/' && !vpath[1]) ||
                 (fst == FS_EXT2 ? ext2_dir_exists(vidx, vpath) : btrfs_dir_exists(vidx, vpath));
        if (!ok) return 0;
        fs_caller_set_cwd(target);
        fs_dir_cache_drop();
        return 1;
    }
    if (vol != 0) {
        // Путь уже собран целиком (s_route_buf): проверяем, что каталог есть
        char target[512];
        int n = 0;
        while (s_route_buf[n] && n < (int)sizeof(target) - 1) { target[n] = s_route_buf[n]; n++; }
        target[n] = '\0';
        int ok;
        if (vol > 0) { fat32_select(vol); ok = (rp[0] == '/' && !rp[1]) || fat32_dir_exists(rp); }
        else if (in_media(target) && !target[6]) ok = 1;        // сам /media есть всегда
        else { fat32_select(0); ok = fat32_dir_exists(target); }
        if (!ok) return 0;
        fs_caller_set_cwd(target);
        fs_dir_cache_drop();
        return 1;
    }

    fs_sync_cwd();
    if (!fat32_change_dir(name)) return 0;

    const char* base = fs_caller_cwd();
    if (!base || !base[0]) base = "/";

    char next[512];
    int n = 0;
    while (base[n] && n < (int)sizeof(next) - 1) { next[n] = base[n]; n++; }
    next[n] = '\0';

    if (name[0] == '.' && name[1] == '.' && name[2] == '\0') {        // на уровень вверх
        while (n > 1 && next[n - 1] != '/') next[--n] = '\0';
        if (n > 1 && next[n - 1] == '/') next[--n] = '\0';
    } else if (!(name[0] == '.' && name[1] == '\0')) {               // вход в подкаталог
        const char* real = fat32_get_last_dir_name();
        const char* leaf = (real && real[0]) ? real : name;
        if (n == 0 || next[n - 1] != '/') next[n++] = '/';
        for (int i = 0; leaf[i] && n < (int)sizeof(next) - 1; i++) next[n++] = leaf[i];
        next[n] = '\0';
    }
    if (n == 0) { next[0] = '/'; next[1] = '\0'; }

    fs_caller_set_cwd(next);
    fs_dir_cache_set(next);
    return 1;
}

int fs_read_file(const char* name, void* out_buffer, uint32_t max_bytes) {
    fs_wd_set("read", name);
    const char* p; int vol = fs_route(name, &p);
    int vidx = fs_vol_idx(vol), fst = mount_vol_fs(vidx);
    if (fst == FS_EXT2 || fst == FS_BTRFS) {
        char absp[512]; fs_resolve_vol_abs(vol, p, absp, sizeof(absp));
        return (fst == FS_EXT2) ? ext2_read_file(vidx, absp, out_buffer, max_bytes)
                                : btrfs_read_file(vidx, absp, out_buffer, max_bytes);
    }
    fs_enter(vol);
    return fat32_read_file(p, out_buffer, max_bytes);
}

int fs_write_file(const char* name, const void* in_buffer, uint32_t bytes_to_write) {
    fs_wd_set("write", name);
    const char* p; int vol = fs_route(name, &p);
    if (vol < 0 && in_media(p)) return 0;
    int vidx = fs_vol_idx(vol), fst = mount_vol_fs(vidx);
    if (fst == FS_EXT2 || fst == FS_BTRFS) {
        char absp[512]; fs_resolve_vol_abs(vol, p, absp, sizeof(absp));
        return (fst == FS_EXT2) ? ext2_write_file(vidx, absp, in_buffer, bytes_to_write)
                                : btrfs_write_file(vidx, absp, in_buffer, bytes_to_write);
    }
    fs_enter(vol);
    return fat32_write_file(p, in_buffer, bytes_to_write);
}

int fs_write_at(const char* name, uint32_t offset, const void* in_buffer, uint32_t bytes_to_write) {
    fs_wd_set("write_at", name);
    const char* p; int vol = fs_route(name, &p);
    if (vol < 0 && in_media(p)) return -1;
    int vidx = fs_vol_idx(vol), fst = mount_vol_fs(vidx);
    if (fst == FS_EXT2) {
        char absp[512]; fs_resolve_vol_abs(vol, p, absp, sizeof(absp));
        return ext2_write_at(vidx, absp, offset, in_buffer, bytes_to_write);
    }
    return -2; // не поддерживается этой ФС (вызывающий использует RMW fallback)
}

int fs_rename(const char* old_name, const char* new_name) {
    fs_wd_set("rename", old_name);
    const char* op; int ovol = fs_route(old_name, &op);
    const char* np; int nvol = fs_route(new_name, &np);
    if (ovol != nvol) return -2; // разные тома
    int vidx = fs_vol_idx(ovol), fst = mount_vol_fs(vidx);
    if (fst == FS_EXT2) {
        char oabs[512], nabs[512];
        fs_resolve_vol_abs(ovol, op, oabs, sizeof(oabs));
        fs_resolve_vol_abs(nvol, np, nabs, sizeof(nabs));
        return ext2_rename(vidx, oabs, nabs) ? 0 : -1;
    }
    return -2;
}

int fs_remove_file(const char* name) {
    fs_wd_set("remove", name);
    const char* p; int vol = fs_route(name, &p);
    if (vol < 0 && in_media(p)) return 0;
    if (vol > 0 && p[0] == '/' && !p[1]) return 0;               // корень тома не удаляется
    int vidx = fs_vol_idx(vol), fst = mount_vol_fs(vidx);
    if (fst == FS_EXT2 || fst == FS_BTRFS) {
        char absp[512]; fs_resolve_vol_abs(vol, p, absp, sizeof(absp));
        return (fst == FS_EXT2) ? ext2_remove_file(vidx, absp) : btrfs_remove_file(vidx, absp);
    }
    fs_enter(vol);
    return fat32_remove_file(p);
}

int fs_make_folder(const char* name) {
    return fs_create_entry(name, 1);
}

// Есть ли такой каталог (путь считается от каталога вызывающего, если он относительный)
int fs_dir_exists(const char* path) {
    const char* p; int vol = fs_route(path, &p);
    if (vol < 0 && in_media(p) && !p[6]) return 1;               // /media
    if (vol > 0 && p[0] == '/' && !p[1]) return 1;               // корень тома
    int vidx = fs_vol_idx(vol), fst = mount_vol_fs(vidx);
    if (fst == FS_EXT2 || fst == FS_BTRFS) {
        char absp[512]; fs_resolve_vol_abs(vol, p, absp, sizeof(absp));
        return (fst == FS_EXT2) ? ext2_dir_exists(vidx, absp) : btrfs_dir_exists(vidx, absp);
    }
    fs_enter(vol);
    return fat32_dir_exists(p);
}

int fs_file_exists(const char* name) {
    const char* p; int vol = fs_route(name, &p);
    int vidx = fs_vol_idx(vol), fst = mount_vol_fs(vidx);
    if (fst == FS_EXT2 || fst == FS_BTRFS) {
        char absp[512]; fs_resolve_vol_abs(vol, p, absp, sizeof(absp));
        return (fst == FS_EXT2) ? ext2_file_exists(vidx, absp) : btrfs_file_exists(vidx, absp);
    }
    fs_enter(vol);
    return fat32_file_exists(p);
}

int fs_is_mounted(void) {
    int fst = mount_vol_fs(0);
    if (fst == FS_EXT2) return ext2_is_mounted(0);
    if (fst == FS_BTRFS) return btrfs_is_mounted(0);
    return fat32_is_mounted();
}

int fs_get_dir_files(const char* path, fs_file_info_t* out_list, int max_files) {
    const char* q = (path && path[0]) ? path : ".";
    const char* p;
    int vol = fs_route(q, &p);
    int vidx = fs_vol_idx(vol), fst = mount_vol_fs(vidx);
    if (fst == FS_EXT2 || fst == FS_BTRFS) {
        char absp[512]; fs_resolve_vol_abs(vol, p, absp, sizeof(absp));
        int n = (fst == FS_EXT2) ? ext2_get_dir_files(vidx, absp, out_list, max_files)
                                 : btrfs_get_dir_files(vidx, absp, out_list, max_files);
        if (n < 0) n = 0;
        if (vol <= 0 && in_media(absp) && !absp[6]) n += mount_media_entries(out_list + n, max_files - n);
        return n;
    }
    if (vol == 0) {
        fs_sync_cwd();
        return fat32_get_dir_files(path, out_list, max_files);
    }
    fs_enter(vol);
    if (vol < 0 && in_media(p) && !p[6]) {
        // /media: что лежит на диске (обычно пусто) плюс подключённые тома
        int n = fat32_get_dir_files(p, out_list, max_files);
        if (n < 0) n = 0;
        return n + mount_media_entries(out_list + n, max_files - n);
    }
    return fat32_get_dir_files(p, out_list, max_files);
}

const char* fs_get_last_dir_name(void) {
    return fat32_get_last_dir_name();
}

void fs_get_stats(uint32_t* out_used_mb, uint32_t* out_total_mb) {
    int fst = mount_vol_fs(0);
    if (fst == FS_EXT2)       { ext2_get_stats(0, out_used_mb, out_total_mb); return; }
    if (fst == FS_BTRFS)      { btrfs_get_stats(0, out_used_mb, out_total_mb); return; }
    fat32_select(0);
    fat32_get_stats(out_used_mb, out_total_mb);
}
// Переход драйвера в каталог по абсолютному пути (fs_lock уже взят).
// Нужен, чтобы вернуть FAT в текущий каталог оболочки после операций, начинавшихся с корня.
void fs_goto_abs(const char* path) {
    if (mount_vol_fs(0) != FS_FAT32) return;
    fat32_select(0);
    fat_goto(path);
    fs_dir_cache_drop();
}

int fs_read_at(const char* name, uint32_t offset, void* out_buffer, uint32_t max_bytes) {
    const char* p; int vol = fs_route(name, &p);
    int vidx = fs_vol_idx(vol), fst = mount_vol_fs(vidx);
    if (fst == FS_EXT2 || fst == FS_BTRFS) {
        char absp[512]; fs_resolve_vol_abs(vol, p, absp, sizeof(absp));
        return (fst == FS_EXT2) ? ext2_read_at(vidx, absp, offset, out_buffer, max_bytes)
                                : btrfs_read_at(vidx, absp, offset, out_buffer, max_bytes);
    }
    fs_enter(vol);
    return fat32_read_at(p, offset, out_buffer, max_bytes);
}

uint32_t fs_file_size(const char* name) {
    const char* p; int vol = fs_route(name, &p);
    int vidx = fs_vol_idx(vol), fst = mount_vol_fs(vidx);
    if (fst == FS_EXT2 || fst == FS_BTRFS) {
        char absp[512]; fs_resolve_vol_abs(vol, p, absp, sizeof(absp));
        return (fst == FS_EXT2) ? ext2_file_size(vidx, absp) : btrfs_file_size(vidx, absp);
    }
    fs_enter(vol);
    return fat32_file_size(p);
}
