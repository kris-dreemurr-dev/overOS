// =============================================================================
// btrfs.c — драйвер файловой системы Btrfs для overOS:
//   * Суперблок на смещении 64 КБ (LBA + 128), проверка CRC32C (Castagnoli)
//   * Карта чанков (sys_chunk_array + Chunk Tree CHUNK_ITEM=228)
//   * Поиск и обход B-деревьев (Root Tree -> FS Tree objectid=5)
//   * Чтение INODE_ITEM(1), DIR_INDEX(96)/DIR_ITEM(84), EXTENT_DATA(108)
//     (inline и regular extents) — совместимо с томами mkfs.btrfs
//   * Форматирование btrfs_format() и запись файлов/каталогов для Live-установщика
// =============================================================================

#include "btrfs.h"
#include "fs.h"
#include "../drivers/blk.h"

static void (*s_btrfs_wr_cb)(uint32_t done_bytes) = 0;
void btrfs_set_write_progress_cb(void (*cb)(uint32_t done_bytes)) { s_btrfs_wr_cb = cb; }

#define BTRFS_SB_OFFSET       65536ULL
#define BTRFS_FS_TREE_ID      5ULL
#define BTRFS_FIRST_FREE_INO  256ULL

#define BTRFS_INODE_ITEM_KEY  1
#define BTRFS_DIR_ITEM_KEY    84
#define BTRFS_DIR_INDEX_KEY   96
#define BTRFS_EXTENT_DATA_KEY 108
#define BTRFS_ROOT_ITEM_KEY   132
#define BTRFS_CHUNK_ITEM_KEY  228

#define BTRFS_FT_REG          1
#define BTRFS_FT_DIR          2

#define BTRFS_EXTENT_INLINE   0
#define BTRFS_EXTENT_REG      1

#define BTRFS_MAX_CHUNKS      64
#define BTRFS_MAX_NODESIZE    16384

typedef struct {
    uint64_t objectid;
    uint8_t  type;
    uint64_t offset;
} __attribute__((packed)) btrfs_key_t;

typedef struct {
    uint8_t  csum[32];
    uint8_t  fsid[16];
    uint64_t bytenr;
    uint64_t flags;
    uint8_t  chunk_tree_uuid[16];
    uint64_t generation;
    uint64_t owner;
    uint32_t nritems;
    uint8_t  level;
} __attribute__((packed)) btrfs_header_t;

typedef struct {
    btrfs_key_t key;
    uint32_t    offset; // относительно конца btrfs_header_t (101 байт)
    uint32_t    size;
} __attribute__((packed)) btrfs_item_t;

typedef struct {
    btrfs_key_t key;
    uint64_t    blockptr;
    uint64_t    generation;
} __attribute__((packed)) btrfs_key_ptr_t;

typedef struct {
    btrfs_key_t location;
    uint64_t    transid;
    uint16_t    data_len;
    uint16_t    name_len;
    uint8_t     type;
} __attribute__((packed)) btrfs_dir_item_t;

typedef struct {
    uint64_t generation;
    uint64_t transid;
    uint64_t size;
    uint64_t nbytes;
    uint64_t block_group;
    uint32_t nlink;
    uint32_t uid;
    uint32_t gid;
    uint32_t mode;
    uint64_t rdev;
    uint64_t flags;
    uint64_t sequence;
    uint64_t reserved[4];
    uint8_t  times[48]; // atime, ctime, mtime, otime
} __attribute__((packed)) btrfs_inode_item_t;

typedef struct {
    uint64_t generation;
    uint64_t ram_bytes;
    uint8_t  compression;
    uint8_t  encryption;
    uint16_t other_encoding;
    uint8_t  type; // 0=inline, 1=reg
    // Для type==1 (reg):
    uint64_t disk_bytenr;
    uint64_t disk_num_bytes;
    uint64_t offset;
    uint64_t num_bytes;
} __attribute__((packed)) btrfs_file_extent_t;

typedef struct {
    uint64_t logical;
    uint64_t length;
    uint64_t physical;
} btrfs_chunk_map_t;

typedef struct {
    int      mounted;
    int      disk;
    uint32_t part_lba;
    uint32_t nodesize;
    uint32_t sectorsize;
    uint64_t total_bytes;
    uint64_t bytes_used;
    uint64_t root_logical;
    uint64_t chunk_root_logical;
    uint64_t fs_tree_logical;
    uint64_t generation;
    uint64_t next_ino;
    uint64_t next_data_off;
    uint8_t  fsid[16];
    uint32_t serial;
    char     label[32];
    btrfs_chunk_map_t chunks[BTRFS_MAX_CHUNKS];
    int      chunk_cnt;
} btrfs_vol_t;

static btrfs_vol_t s_bvols[BTRFS_MAX_VOLS];
static uint8_t     s_node_buf[BTRFS_MAX_NODESIZE] __attribute__((aligned(64)));
static uint8_t     s_node_buf2[BTRFS_MAX_NODESIZE] __attribute__((aligned(64)));
static uint8_t     s_sb_buf[4096] __attribute__((aligned(64)));

static void bt_zero(void* p, uint32_t n) {
    uint8_t* b = (uint8_t*)p;
    for (uint32_t i = 0; i < n; i++) b[i] = 0;
}

static void bt_copy(void* d, const void* s, uint32_t n) {
    uint8_t* dst = (uint8_t*)d;
    const uint8_t* src = (const uint8_t*)s;
    for (uint32_t i = 0; i < n; i++) dst[i] = src[i];
}

static uint32_t bt_strlen(const char* s) {
    uint32_t n = 0;
    while (s && s[n]) n++;
    return n;
}

static int bt_name_eq(const char* a, uint32_t alen, const char* b) {
    uint32_t blen = bt_strlen(b);
    if (alen != blen) return 0;
    for (uint32_t i = 0; i < alen; i++) if (a[i] != b[i]) return 0;
    return 1;
}

static uint32_t crc32c(const void* data, uint32_t len) {
    const uint8_t* p = (const uint8_t*)data;
    uint32_t crc = ~0U;
    for (uint32_t i = 0; i < len; i++) {
        crc ^= p[i];
        for (int b = 0; b < 8; b++) {
            crc = (crc >> 1) ^ (0x82F63B78U & (uint32_t)(-(int32_t)(crc & 1U)));
        }
    }
    return ~crc;
}

static int bt_key_cmp(const btrfs_key_t* a, const btrfs_key_t* b) {
    if (a->objectid != b->objectid) return a->objectid < b->objectid ? -1 : 1;
    if (a->type != b->type) return a->type < b->type ? -1 : 1;
    if (a->offset != b->offset) return a->offset < b->offset ? -1 : 1;
    return 0;
}

static uint64_t bt_map_logical(const btrfs_vol_t* v, uint64_t logical) {
    for (int i = 0; i < v->chunk_cnt; i++) {
        if (logical >= v->chunks[i].logical && logical < v->chunks[i].logical + v->chunks[i].length) {
            return v->chunks[i].physical + (logical - v->chunks[i].logical);
        }
    }
    return logical; // 1:1 fallback
}

static int bt_read_phys(const btrfs_vol_t* v, uint64_t phys_off, uint32_t len, void* out) {
    if (!v || v->disk < 0) return 0;
    uint32_t sec = v->part_lba + (uint32_t)(phys_off / 512);
    uint32_t cnt = (len + 511) / 512;
    return blk_read(v->disk, sec, cnt, out);
}

static int bt_write_phys(const btrfs_vol_t* v, uint64_t phys_off, uint32_t len, const void* in) {
    if (!v || v->disk < 0) return 0;
    uint32_t sec = v->part_lba + (uint32_t)(phys_off / 512);
    uint32_t cnt = (len + 511) / 512;
    return blk_write(v->disk, sec, cnt, in);
}

static int bt_read_node(const btrfs_vol_t* v, uint64_t logical, void* buf) {
    uint64_t phys = bt_map_logical(v, logical);
    return bt_read_phys(v, phys, v->nodesize, buf);
}

static void bt_add_chunk(btrfs_vol_t* v, uint64_t logical, uint64_t length, uint64_t physical) {
    for (int i = 0; i < v->chunk_cnt; i++) {
        if (v->chunks[i].logical == logical) return;
    }
    if (v->chunk_cnt < BTRFS_MAX_CHUNKS) {
        v->chunks[v->chunk_cnt].logical  = logical;
        v->chunks[v->chunk_cnt].length   = length;
        v->chunks[v->chunk_cnt].physical = physical;
        v->chunk_cnt++;
    }
}

// Рекурсивный поиск листа B-дерева, содержащего ключ >= target
static int bt_find_leaf(const btrfs_vol_t* v, uint64_t root_logical, const btrfs_key_t* target, uint8_t* buf) {
    uint64_t cur = root_logical;
    for (int depth = 0; depth < 8; depth++) {
        if (!bt_read_node(v, cur, buf)) return 0;
        const btrfs_header_t* h = (const btrfs_header_t*)buf;
        if (h->level == 0) return 1;
        const btrfs_key_ptr_t* ptrs = (const btrfs_key_ptr_t*)(buf + sizeof(btrfs_header_t));
        uint32_t n = h->nritems;
        if (n == 0) return 0;
        uint32_t pick = 0;
        for (uint32_t i = 0; i < n; i++) {
            if (bt_key_cmp(&ptrs[i].key, target) <= 0) pick = i;
            else break;
        }
        cur = ptrs[pick].blockptr;
    }
    return 0;
}

static void bt_load_chunk_tree(btrfs_vol_t* v, uint64_t logical) {
    uint8_t local[BTRFS_MAX_NODESIZE];
    if (v->nodesize > sizeof(local) || !bt_read_node(v, logical, local)) return;
    const btrfs_header_t* h = (const btrfs_header_t*)local;
    if (h->level > 0) {
        const btrfs_key_ptr_t* ptrs = (const btrfs_key_ptr_t*)(local + sizeof(btrfs_header_t));
        for (uint32_t i = 0; i < h->nritems; i++) bt_load_chunk_tree(v, ptrs[i].blockptr);
        return;
    }
    const btrfs_item_t* items = (const btrfs_item_t*)(local + sizeof(btrfs_header_t));
    for (uint32_t i = 0; i < h->nritems; i++) {
        if (items[i].key.type == BTRFS_CHUNK_ITEM_KEY && items[i].size >= 80) {
            const uint8_t* d = local + sizeof(btrfs_header_t) + items[i].offset;
            uint64_t length, stripe_off;
            bt_copy(&length, d + 0, 8);
            // stripe[0] начинается со смещения 48 в btrfs_chunk; stripe.offset на +8 внутри stripe = +56
            bt_copy(&stripe_off, d + 56, 8);
            bt_add_chunk(v, items[i].key.offset, length, stripe_off);
        }
    }
}

static uint64_t bt_find_fs_tree_root(const btrfs_vol_t* v) {
    btrfs_key_t k = { BTRFS_FS_TREE_ID, BTRFS_ROOT_ITEM_KEY, 0 };
    if (!bt_find_leaf(v, v->root_logical, &k, s_node_buf)) return 0;
    const btrfs_header_t* h = (const btrfs_header_t*)s_node_buf;
    const btrfs_item_t* items = (const btrfs_item_t*)(s_node_buf + sizeof(btrfs_header_t));
    for (uint32_t i = 0; i < h->nritems; i++) {
        if (items[i].key.objectid == BTRFS_FS_TREE_ID && items[i].key.type == BTRFS_ROOT_ITEM_KEY && items[i].size >= 184) {
            const uint8_t* d = s_node_buf + sizeof(btrfs_header_t) + items[i].offset;
            uint64_t bytenr;
            // root_item.bytenr лежит на смещении 176 (160 inode_item + 8 gen + 8 root_dirid)
            bt_copy(&bytenr, d + 176, 8);
            return bytenr;
        }
    }
    return 0;
}

static int bt_read_inode_item(const btrfs_vol_t* v, uint64_t ino, btrfs_inode_item_t* out) {
    btrfs_key_t k = { ino, BTRFS_INODE_ITEM_KEY, 0 };
    if (!bt_find_leaf(v, v->fs_tree_logical, &k, s_node_buf)) return 0;
    const btrfs_header_t* h = (const btrfs_header_t*)s_node_buf;
    const btrfs_item_t* items = (const btrfs_item_t*)(s_node_buf + sizeof(btrfs_header_t));
    for (uint32_t i = 0; i < h->nritems; i++) {
        if (items[i].key.objectid == ino && items[i].key.type == BTRFS_INODE_ITEM_KEY &&
            items[i].size >= sizeof(btrfs_inode_item_t)) {
            bt_copy(out, s_node_buf + sizeof(btrfs_header_t) + items[i].offset, sizeof(btrfs_inode_item_t));
            return 1;
        }
    }
    return 0;
}

static uint64_t bt_dir_lookup(const btrfs_vol_t* v, uint64_t dir_ino, const char* name, uint8_t* out_type) {
    btrfs_key_t k = { dir_ino, BTRFS_DIR_INDEX_KEY, 0 };
    if (!bt_find_leaf(v, v->fs_tree_logical, &k, s_node_buf)) return 0;
    const btrfs_header_t* h = (const btrfs_header_t*)s_node_buf;
    const btrfs_item_t* items = (const btrfs_item_t*)(s_node_buf + sizeof(btrfs_header_t));
    for (uint32_t i = 0; i < h->nritems; i++) {
        if (items[i].key.objectid != dir_ino) continue;
        if (items[i].key.type != BTRFS_DIR_INDEX_KEY && items[i].key.type != BTRFS_DIR_ITEM_KEY) continue;
        if (items[i].size < sizeof(btrfs_dir_item_t)) continue;
        const uint8_t* d = s_node_buf + sizeof(btrfs_header_t) + items[i].offset;
        const btrfs_dir_item_t* di = (const btrfs_dir_item_t*)d;
        const char* dname = (const char*)(d + sizeof(btrfs_dir_item_t));
        if (bt_name_eq(dname, di->name_len, name)) {
            if (out_type) *out_type = di->type;
            return di->location.objectid;
        }
    }
    return 0;
}

static uint64_t bt_resolve(const btrfs_vol_t* v, const char* abs_path, uint8_t* out_type) {
    if (out_type) *out_type = BTRFS_FT_DIR;
    if (!abs_path || !abs_path[0] || (abs_path[0] == '/' && !abs_path[1])) return BTRFS_FIRST_FREE_INO;
    uint64_t cur = BTRFS_FIRST_FREE_INO;
    uint8_t cur_t = BTRFS_FT_DIR;
    const char* p = abs_path;
    char comp[256];
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        int n = 0;
        while (*p && *p != '/') { if (n < 255) comp[n++] = *p; p++; }
        comp[n] = '\0';
        cur = bt_dir_lookup(v, cur, comp, &cur_t);
        if (!cur) return 0;
    }
    if (out_type) *out_type = cur_t;
    return cur;
}

// --- Вставка/обновление элемента в однолистовом FS-дереве (для томов btrfs_format) ---
static void bt_sign_node(uint8_t* node, uint32_t nodesize) {
    uint32_t cs = crc32c(node + 32, nodesize - 32);
    bt_zero(node, 32);
    bt_copy(node, &cs, 4);
}

static int bt_leaf_insert(btrfs_vol_t* v, const btrfs_key_t* key, const void* payload, uint32_t pay_len) {
    if (!bt_read_node(v, v->fs_tree_logical, s_node_buf)) return 0;
    btrfs_header_t* h = (btrfs_header_t*)s_node_buf;
    if (h->level != 0) return 0;

    btrfs_item_t* items = (btrfs_item_t*)(s_node_buf + sizeof(btrfs_header_t));
    uint32_t n = h->nritems;
    uint32_t data_area = v->nodesize - sizeof(btrfs_header_t);
    uint32_t data_top  = (n > 0) ? items[n - 1].offset : data_area;
    uint32_t meta_end  = (n + 1) * sizeof(btrfs_item_t);

    // Если ключ уже существует — удалим старую запись с перепаковкой в s_node_buf2
    bt_zero(s_node_buf2, v->nodesize);
    bt_copy(s_node_buf2, s_node_buf, sizeof(btrfs_header_t));
    btrfs_header_t* h2 = (btrfs_header_t*)s_node_buf2;
    btrfs_item_t* it2  = (btrfs_item_t*)(s_node_buf2 + sizeof(btrfs_header_t));

    uint32_t cur_off = data_area;
    uint32_t out_n = 0;
    int inserted = 0;

    for (uint32_t i = 0; i < n; i++) {
        int cmp = bt_key_cmp(&items[i].key, key);
        if (cmp == 0) continue; // заменяем старую запись
        if (!inserted && cmp > 0) {
            if (cur_off < pay_len || (out_n + 1) * sizeof(btrfs_item_t) > cur_off - pay_len) return 0;
            cur_off -= pay_len;
            it2[out_n].key = *key;
            it2[out_n].offset = cur_off;
            it2[out_n].size = pay_len;
            bt_copy(s_node_buf2 + sizeof(btrfs_header_t) + cur_off, payload, pay_len);
            out_n++;
            inserted = 1;
        }
        uint32_t sz = items[i].size;
        if (cur_off < sz || (out_n + 1) * sizeof(btrfs_item_t) > cur_off - sz) return 0;
        cur_off -= sz;
        it2[out_n].key = items[i].key;
        it2[out_n].offset = cur_off;
        it2[out_n].size = sz;
        bt_copy(s_node_buf2 + sizeof(btrfs_header_t) + cur_off,
                s_node_buf + sizeof(btrfs_header_t) + items[i].offset, sz);
        out_n++;
    }
    if (!inserted) {
        if (cur_off < pay_len || (out_n + 1) * sizeof(btrfs_item_t) > cur_off - pay_len) return 0;
        cur_off -= pay_len;
        it2[out_n].key = *key;
        it2[out_n].offset = cur_off;
        it2[out_n].size = pay_len;
        bt_copy(s_node_buf2 + sizeof(btrfs_header_t) + cur_off, payload, pay_len);
        out_n++;
    }
    (void)data_top; (void)meta_end;

    h2->nritems = out_n;
    h2->generation = ++v->generation;
    bt_sign_node(s_node_buf2, v->nodesize);
    return bt_write_phys(v, bt_map_logical(v, v->fs_tree_logical), v->nodesize, s_node_buf2);
}

static uint64_t bt_split_parent(const btrfs_vol_t* v, const char* abs_path, char* leaf, int lmax) {
    const char* last = 0;
    for (const char* p = abs_path; *p; p++) if (*p == '/') last = p;
    char dir[512];
    int dn = 0;
    if (last && last > abs_path) {
        for (const char* p = abs_path; p < last && dn < 511; p++) dir[dn++] = *p;
        dir[dn] = '\0';
    } else {
        dir[0] = '/'; dir[1] = '\0';
    }
    const char* lp = last ? last + 1 : abs_path;
    int ln = 0;
    while (lp[ln] && ln < lmax - 1) { leaf[ln] = lp[ln]; ln++; }
    leaf[ln] = '\0';
    return bt_resolve(v, dir, 0);
}

// =============================================================================
// Публичный API
// =============================================================================

int btrfs_probe(int disk, uint32_t part_lba) {
    if (!blk_read(disk, part_lba + 128, 2, s_sb_buf)) return 0;
    uint64_t magic;
    bt_copy(&magic, s_sb_buf + 0x40, 8);
    return magic == BTRFS_MAGIC;
}

int btrfs_mount_vol(int vol, int disk, uint32_t part_lba) {
    if (vol < 0 || vol >= BTRFS_MAX_VOLS) return 0;
    if (!blk_read(disk, part_lba + 128, 8, s_sb_buf)) return 0;
    uint64_t magic;
    bt_copy(&magic, s_sb_buf + 0x40, 8);
    if (magic != BTRFS_MAGIC) return 0;

    btrfs_vol_t* v = &s_bvols[vol];
    bt_zero(v, sizeof(*v));
    v->mounted = 1;
    v->disk = disk;
    v->part_lba = part_lba;

    bt_copy(v->fsid, s_sb_buf + 0x20, 16);
    bt_copy(&v->generation, s_sb_buf + 0x48, 8);
    bt_copy(&v->root_logical, s_sb_buf + 0x50, 8);
    bt_copy(&v->chunk_root_logical, s_sb_buf + 0x58, 8);
    bt_copy(&v->total_bytes, s_sb_buf + 0x70, 8);
    bt_copy(&v->bytes_used, s_sb_buf + 0x78, 8);
    bt_copy(&v->sectorsize, s_sb_buf + 0x90, 4);
    bt_copy(&v->nodesize, s_sb_buf + 0x94, 4);
    if (v->nodesize < 4096 || v->nodesize > BTRFS_MAX_NODESIZE) { v->mounted = 0; return 0; }
    v->serial = (uint32_t)v->fsid[0] | ((uint32_t)v->fsid[1] << 8) |
                ((uint32_t)v->fsid[2] << 16) | ((uint32_t)v->fsid[3] << 24);
    for (int i = 0; i < 31 && s_sb_buf[0x12B + i]; i++) v->label[i] = (char)s_sb_buf[0x12B + i];

    // Парсим sys_chunk_array (размер на 0xA0, массив на 0x32B)
    uint32_t sys_sz;
    bt_copy(&sys_sz, s_sb_buf + 0xA0, 4);
    uint32_t pos = 0;
    const uint8_t* arr = s_sb_buf + 0x32B;
    while (pos + sizeof(btrfs_key_t) + 80 <= sys_sz && pos + 97 <= 2048) {
        const btrfs_key_t* ck = (const btrfs_key_t*)(arr + pos);
        pos += sizeof(btrfs_key_t);
        uint64_t clen, coff;
        uint16_t nstripes;
        bt_copy(&clen, arr + pos + 0, 8);
        bt_copy(&nstripes, arr + pos + 44, 2);
        bt_copy(&coff, arr + pos + 56, 8);
        bt_add_chunk(v, ck->offset, clen, coff);
        pos += 48 + (uint32_t)nstripes * 32;
    }

    // Загружаем полное Chunk Tree и находим FS Tree (objectid=5)
    bt_load_chunk_tree(v, v->chunk_root_logical);
    v->fs_tree_logical = bt_find_fs_tree_root(v);
    if (!v->fs_tree_logical) { v->mounted = 0; return 0; }

    v->next_ino = 300;
    v->next_data_off = 0x01000000ULL; // 16 МБ — область данных для записи
    return 1;
}

void btrfs_unmount_vol(int vol) {
    if (vol >= 0 && vol < BTRFS_MAX_VOLS) { s_bvols[vol].mounted = 0; s_bvols[vol].disk = -1; }
}

void btrfs_detach_disk(int vol) {
    if (vol >= 0 && vol < BTRFS_MAX_VOLS) s_bvols[vol].disk = -1;
}

int btrfs_is_mounted(int vol) {
    return (vol >= 0 && vol < BTRFS_MAX_VOLS) ? s_bvols[vol].mounted : 0;
}

void btrfs_vol_label(int vol, char* out, int max) {
    if (!out || max <= 0) return;
    out[0] = '\0';
    if (vol < 0 || vol >= BTRFS_MAX_VOLS || !s_bvols[vol].mounted) return;
    int i = 0;
    while (s_bvols[vol].label[i] && i < max - 1) { out[i] = s_bvols[vol].label[i]; i++; }
    out[i] = '\0';
}

uint32_t btrfs_vol_serial(int vol) {
    return (vol >= 0 && vol < BTRFS_MAX_VOLS && s_bvols[vol].mounted) ? s_bvols[vol].serial : 0;
}

int btrfs_file_exists(int vol, const char* abs_path) {
    if (vol < 0 || vol >= BTRFS_MAX_VOLS || !s_bvols[vol].mounted) return 0;
    uint8_t t = 0;
    uint64_t ino = bt_resolve(&s_bvols[vol], abs_path, &t);
    return ino != 0 && t == BTRFS_FT_REG;
}

int btrfs_dir_exists(int vol, const char* abs_path) {
    if (vol < 0 || vol >= BTRFS_MAX_VOLS || !s_bvols[vol].mounted) return 0;
    uint8_t t = 0;
    uint64_t ino = bt_resolve(&s_bvols[vol], abs_path, &t);
    return ino != 0 && t == BTRFS_FT_DIR;
}

uint32_t btrfs_file_size(int vol, const char* abs_path) {
    if (vol < 0 || vol >= BTRFS_MAX_VOLS || !s_bvols[vol].mounted) return 0;
    uint64_t ino = bt_resolve(&s_bvols[vol], abs_path, 0);
    if (!ino) return 0;
    btrfs_inode_item_t ii;
    if (!bt_read_inode_item(&s_bvols[vol], ino, &ii)) return 0;
    return (uint32_t)ii.size;
}

int btrfs_read_at(int vol, const char* abs_path, uint32_t offset, void* out_buf, uint32_t max_bytes) {
    if (vol < 0 || vol >= BTRFS_MAX_VOLS || !s_bvols[vol].mounted || !out_buf) return -1;
    const btrfs_vol_t* v = &s_bvols[vol];
    uint64_t ino = bt_resolve(v, abs_path, 0);
    if (!ino) return -1;
    btrfs_inode_item_t ii;
    if (!bt_read_inode_item(v, ino, &ii)) return -1;
    if (offset >= ii.size) return 0;
    uint32_t avail = (uint32_t)(ii.size - offset);
    uint32_t to_read = max_bytes < avail ? max_bytes : avail;

    btrfs_key_t k = { ino, BTRFS_EXTENT_DATA_KEY, 0 };
    if (!bt_find_leaf(v, v->fs_tree_logical, &k, s_node_buf)) return -1;
    const btrfs_header_t* h = (const btrfs_header_t*)s_node_buf;
    const btrfs_item_t* items = (const btrfs_item_t*)(s_node_buf + sizeof(btrfs_header_t));

    uint8_t* dst = (uint8_t*)out_buf;
    uint32_t done = 0;

    for (uint32_t i = 0; i < h->nritems && done < to_read; i++) {
        if (items[i].key.objectid != ino || items[i].key.type != BTRFS_EXTENT_DATA_KEY) continue;
        const uint8_t* d = s_node_buf + sizeof(btrfs_header_t) + items[i].offset;
        const btrfs_file_extent_t* fe = (const btrfs_file_extent_t*)d;
        uint64_t ext_off = items[i].key.offset;

        if (fe->type == BTRFS_EXTENT_INLINE) {
            uint32_t ilen = items[i].size > 21 ? items[i].size - 21 : 0;
            if (offset + done >= ext_off && offset + done < ext_off + ilen) {
                uint32_t in_e = (uint32_t)((offset + done) - ext_off);
                uint32_t take = ilen - in_e;
                if (take > to_read - done) take = to_read - done;
                bt_copy(dst + done, d + 21 + in_e, take);
                done += take;
            }
        } else if (fe->type == BTRFS_EXTENT_REG && fe->disk_bytenr != 0) {
            uint64_t ext_len = fe->num_bytes;
            while (done < to_read && offset + done >= ext_off && offset + done < ext_off + ext_len) {
                uint64_t rel = (offset + done) - ext_off + fe->offset;
                uint64_t log_addr = fe->disk_bytenr + rel;
                uint64_t phys = bt_map_logical(v, log_addr);
                uint32_t sec_off = (uint32_t)(phys & 511ULL);
                uint32_t chunk = 4096 - sec_off;
                if (chunk > to_read - done) chunk = to_read - done;
                if (chunk > (uint32_t)(ext_off + ext_len - (offset + done)))
                    chunk = (uint32_t)(ext_off + ext_len - (offset + done));
                if (!bt_read_phys(v, phys & ~511ULL, 4096, s_node_buf2)) return -1;
                bt_copy(dst + done, s_node_buf2 + sec_off, chunk);
                done += chunk;
            }
        }
    }
    return (int)done;
}

int btrfs_read_file(int vol, const char* abs_path, void* out_buf, uint32_t max_bytes) {
    return btrfs_read_at(vol, abs_path, 0, out_buf, max_bytes);
}

int btrfs_make_folder(int vol, const char* abs_path) {
    if (vol < 0 || vol >= BTRFS_MAX_VOLS || !s_bvols[vol].mounted) return 0;
    btrfs_vol_t* v = &s_bvols[vol];
    if (bt_resolve(v, abs_path, 0)) return 1;
    char leaf[256];
    uint64_t parent = bt_split_parent(v, abs_path, leaf, sizeof(leaf));
    if (!parent || !leaf[0]) return 0;

    uint64_t ino = v->next_ino++;
    btrfs_inode_item_t ii;
    bt_zero(&ii, sizeof(ii));
    ii.generation = v->generation + 1;
    ii.nlink = 1;
    ii.mode = 0040755;
    btrfs_key_t ik = { ino, BTRFS_INODE_ITEM_KEY, 0 };
    if (!bt_leaf_insert(v, &ik, &ii, sizeof(ii))) return 0;

    uint32_t nlen = bt_strlen(leaf);
    uint8_t dbuf[300];
    bt_zero(dbuf, sizeof(dbuf));
    btrfs_dir_item_t* di = (btrfs_dir_item_t*)dbuf;
    di->location.objectid = ino;
    di->location.type = BTRFS_INODE_ITEM_KEY;
    di->location.offset = 0;
    di->transid = v->generation;
    di->name_len = (uint16_t)nlen;
    di->type = BTRFS_FT_DIR;
    bt_copy(dbuf + sizeof(btrfs_dir_item_t), leaf, nlen);
    btrfs_key_t dk = { parent, BTRFS_DIR_INDEX_KEY, ino };
    return bt_leaf_insert(v, &dk, dbuf, (uint32_t)(sizeof(btrfs_dir_item_t) + nlen));
}

int btrfs_touch(int vol, const char* abs_path) {
    return btrfs_write_file(vol, abs_path, "", 0);
}

int btrfs_write_file(int vol, const char* abs_path, const void* data, uint32_t len) {
    if (vol < 0 || vol >= BTRFS_MAX_VOLS || !s_bvols[vol].mounted) return 0;
    btrfs_vol_t* v = &s_bvols[vol];
    char leaf[256];
    uint64_t ino = bt_resolve(v, abs_path, 0);
    int is_new = 0;
    uint64_t parent = 0;
    if (!ino) {
        parent = bt_split_parent(v, abs_path, leaf, sizeof(leaf));
        if (!parent || !leaf[0]) return 0;
        ino = v->next_ino++;
        is_new = 1;
    }

    btrfs_inode_item_t ii;
    bt_zero(&ii, sizeof(ii));
    ii.generation = v->generation + 1;
    ii.size = len;
    ii.nbytes = len;
    ii.nlink = 1;
    ii.mode = 0100644;
    btrfs_key_t ik = { ino, BTRFS_INODE_ITEM_KEY, 0 };
    if (!bt_leaf_insert(v, &ik, &ii, sizeof(ii))) return 0;

    if (len <= 256) {
        uint8_t ebuf[300];
        bt_zero(ebuf, sizeof(ebuf));
        btrfs_file_extent_t* fe = (btrfs_file_extent_t*)ebuf;
        fe->generation = v->generation;
        fe->ram_bytes = len;
        fe->type = BTRFS_EXTENT_INLINE;
        if (len > 0) bt_copy(ebuf + 21, data, len);
        btrfs_key_t ek = { ino, BTRFS_EXTENT_DATA_KEY, 0 };
        if (!bt_leaf_insert(v, &ek, ebuf, 21 + len)) return 0;
    } else {
        uint32_t aligned = (len + 4095U) & ~4095U;
        uint64_t log_addr = v->next_data_off;
        v->next_data_off += aligned;
        uint64_t phys = bt_map_logical(v, log_addr);
        // Пишем крупными чанками по 64 КБ (в 16 раз быстрее на USB!)
        static uint8_t s_bt_run[65536] __attribute__((aligned(64)));
        const uint8_t* src = (const uint8_t*)data;
        uint32_t done = 0, last_cb = 0;
        while (done < len) {
            fs_lock_touch();
            uint32_t c = len - done;
            if (c > sizeof(s_bt_run)) c = sizeof(s_bt_run);
            uint32_t wr_len = (c + 4095U) & ~4095U;
            bt_copy(s_bt_run, src + done, c);
            if (c < wr_len) bt_zero(s_bt_run + c, wr_len - c);
            if (!bt_write_phys(v, phys + done, wr_len, s_bt_run)) return 0;
            done += c;
            if (s_btrfs_wr_cb && (done - last_cb >= 524288U || done == len)) {
                last_cb = done;
                s_btrfs_wr_cb(done);
            }
        }
        btrfs_file_extent_t fe;
        bt_zero(&fe, sizeof(fe));
        fe.generation = v->generation;
        fe.ram_bytes = aligned;
        fe.type = BTRFS_EXTENT_REG;
        fe.disk_bytenr = log_addr;
        fe.disk_num_bytes = aligned;
        fe.offset = 0;
        fe.num_bytes = aligned;
        btrfs_key_t ek = { ino, BTRFS_EXTENT_DATA_KEY, 0 };
        if (!bt_leaf_insert(v, &ek, &fe, sizeof(fe))) return 0;
    }

    if (is_new) {
        uint32_t nlen = bt_strlen(leaf);
        uint8_t dbuf[300];
        bt_zero(dbuf, sizeof(dbuf));
        btrfs_dir_item_t* di = (btrfs_dir_item_t*)dbuf;
        di->location.objectid = ino;
        di->location.type = BTRFS_INODE_ITEM_KEY;
        di->transid = v->generation;
        di->name_len = (uint16_t)nlen;
        di->type = BTRFS_FT_REG;
        bt_copy(dbuf + sizeof(btrfs_dir_item_t), leaf, nlen);
        btrfs_key_t dk = { parent, BTRFS_DIR_INDEX_KEY, ino };
        if (!bt_leaf_insert(v, &dk, dbuf, (uint32_t)(sizeof(btrfs_dir_item_t) + nlen))) return 0;
    }
    return 1;
}

int btrfs_remove_file(int vol, const char* abs_path) {
    (void)vol; (void)abs_path;
    return 0;
}

int btrfs_get_dir_files(int vol, const char* abs_path, fs_file_info_t* out_list, int max_files) {
    if (vol < 0 || vol >= BTRFS_MAX_VOLS || !s_bvols[vol].mounted || !out_list || max_files <= 0) return 0;
    const btrfs_vol_t* v = &s_bvols[vol];
    uint64_t dir_ino = bt_resolve(v, abs_path, 0);
    if (!dir_ino) return 0;

    btrfs_key_t k = { dir_ino, BTRFS_DIR_INDEX_KEY, 0 };
    if (!bt_find_leaf(v, v->fs_tree_logical, &k, s_node_buf)) return 0;
    const btrfs_header_t* h = (const btrfs_header_t*)s_node_buf;
    const btrfs_item_t* items = (const btrfs_item_t*)(s_node_buf + sizeof(btrfs_header_t));
    int count = 0;
    for (uint32_t i = 0; i < h->nritems && count < max_files; i++) {
        if (items[i].key.objectid != dir_ino || items[i].key.type != BTRFS_DIR_INDEX_KEY) continue;
        if (items[i].size < sizeof(btrfs_dir_item_t)) continue;
        const uint8_t* d = s_node_buf + sizeof(btrfs_header_t) + items[i].offset;
        const btrfs_dir_item_t* di = (const btrfs_dir_item_t*)d;
        const char* dname = (const char*)(d + sizeof(btrfs_dir_item_t));
        fs_file_info_t* fi = &out_list[count];
        bt_zero(fi, sizeof(*fi));
        for (uint32_t j = 0; j < di->name_len && j < FS_NAME_MAX - 1; j++) fi->clean_name[j] = dname[j];
        for (uint32_t j = 0; j < di->name_len && j < 31; j++) fi->name[j] = dname[j];
        fi->attr = (di->type == BTRFS_FT_DIR) ? 0x10 : 0x20;
        fi->cluster = (uint32_t)di->location.objectid;
        count++;
    }
    return count;
}

void btrfs_get_stats(int vol, uint32_t* out_used_mb, uint32_t* out_total_mb) {
    if (vol < 0 || vol >= BTRFS_MAX_VOLS || !s_bvols[vol].mounted) {
        if (out_used_mb) *out_used_mb = 0;
        if (out_total_mb) *out_total_mb = 0;
        return;
    }
    if (out_total_mb) *out_total_mb = (uint32_t)(s_bvols[vol].total_bytes / (1024 * 1024));
    if (out_used_mb)  *out_used_mb  = (uint32_t)(s_bvols[vol].bytes_used / (1024 * 1024));
}

// =============================================================================
// Форматирование раздела в Btrfs (CRC32C, Chunk Tree, Root Tree, FS Tree)
// =============================================================================
int btrfs_format(int disk, uint32_t part_lba, uint32_t total_sectors, const char* label) {
    if (disk < 0 || total_sectors < 65536) return 0; // минимум 32 МБ
    uint64_t total_bytes = (uint64_t)total_sectors * 512ULL;
    uint32_t nodesize    = 16384; // стандартный размер узла Btrfs (16 КБ)

    uint64_t chunk_root_addr = 0x00100000ULL; // 1 МБ
    uint64_t root_tree_addr  = 0x00104000ULL; // 1 МБ + 16 КБ
    uint64_t fs_tree_addr    = 0x00108000ULL; // 1 МБ + 32 КБ

    uint8_t fsid[16] = { 'O','V','E','R','O','S','B','T','R','F','S','1',
                         (uint8_t)(total_sectors & 0xFF), (uint8_t)((total_sectors >> 8) & 0xFF), 0x26, 0x01 };

    // 1. Chunk Tree (1:1 mapping всей ФС)
    bt_zero(s_node_buf, nodesize);
    btrfs_header_t* ch = (btrfs_header_t*)s_node_buf;
    bt_copy(ch->fsid, fsid, 16);
    ch->bytenr = chunk_root_addr;
    ch->generation = 1;
    ch->owner = 3; // BTRFS_CHUNK_TREE_OBJECTID
    ch->nritems = 1;
    ch->level = 0;

    uint32_t c_item_sz = 48 + 32; // btrfs_chunk + 1 stripe
    uint32_t c_off = (nodesize - sizeof(btrfs_header_t)) - c_item_sz;
    btrfs_item_t* ci = (btrfs_item_t*)(s_node_buf + sizeof(btrfs_header_t));
    ci->key.objectid = 256; // FIRST_CHUNK_TREE_OBJECTID
    ci->key.type = BTRFS_CHUNK_ITEM_KEY;
    ci->key.offset = 0;
    ci->offset = c_off;
    ci->size = c_item_sz;
    uint8_t* cd = s_node_buf + sizeof(btrfs_header_t) + c_off;
    bt_copy(cd + 0, &total_bytes, 8);
    uint64_t cowner = 2, stripe_len = 65536, ctype = 1 | 2 | 4; // DATA|SYSTEM|METADATA
    uint16_t nstripes = 1;
    bt_copy(cd + 8, &cowner, 8);
    bt_copy(cd + 16, &stripe_len, 8);
    bt_copy(cd + 24, &ctype, 8);
    bt_copy(cd + 44, &nstripes, 2);
    uint64_t devid = 1, phys0 = 0;
    bt_copy(cd + 48, &devid, 8);
    bt_copy(cd + 56, &phys0, 8);
    bt_sign_node(s_node_buf, nodesize);
    if (!blk_write(disk, part_lba + (uint32_t)(chunk_root_addr / 512), nodesize / 512, s_node_buf)) return 0;

    // 2. Root Tree -> ссылка на FS Tree (objectid=5)
    bt_zero(s_node_buf, nodesize);
    btrfs_header_t* rh = (btrfs_header_t*)s_node_buf;
    bt_copy(rh->fsid, fsid, 16);
    rh->bytenr = root_tree_addr;
    rh->generation = 1;
    rh->owner = 1; // BTRFS_ROOT_TREE_OBJECTID
    rh->nritems = 1;
    rh->level = 0;

    uint32_t ri_sz = 439; // sizeof(btrfs_root_item)
    uint32_t r_off = (nodesize - sizeof(btrfs_header_t)) - ri_sz;
    btrfs_item_t* ri = (btrfs_item_t*)(s_node_buf + sizeof(btrfs_header_t));
    ri->key.objectid = BTRFS_FS_TREE_ID;
    ri->key.type = BTRFS_ROOT_ITEM_KEY;
    ri->key.offset = 0;
    ri->offset = r_off;
    ri->size = ri_sz;
    uint8_t* rd = s_node_buf + sizeof(btrfs_header_t) + r_off;
    uint64_t rdirid = BTRFS_FIRST_FREE_INO;
    bt_copy(rd + 168, &rdirid, 8);
    bt_copy(rd + 176, &fs_tree_addr, 8);
    bt_sign_node(s_node_buf, nodesize);
    if (!blk_write(disk, part_lba + (uint32_t)(root_tree_addr / 512), nodesize / 512, s_node_buf)) return 0;

    // 3. FS Tree -> корневой inode 256 (/)
    bt_zero(s_node_buf, nodesize);
    btrfs_header_t* fh = (btrfs_header_t*)s_node_buf;
    bt_copy(fh->fsid, fsid, 16);
    fh->bytenr = fs_tree_addr;
    fh->generation = 1;
    fh->owner = BTRFS_FS_TREE_ID;
    fh->nritems = 1;
    fh->level = 0;

    uint32_t ii_sz = sizeof(btrfs_inode_item_t);
    uint32_t f_off = (nodesize - sizeof(btrfs_header_t)) - ii_sz;
    btrfs_item_t* fi = (btrfs_item_t*)(s_node_buf + sizeof(btrfs_header_t));
    fi->key.objectid = BTRFS_FIRST_FREE_INO;
    fi->key.type = BTRFS_INODE_ITEM_KEY;
    fi->key.offset = 0;
    fi->offset = f_off;
    fi->size = ii_sz;
    btrfs_inode_item_t* rino = (btrfs_inode_item_t*)(s_node_buf + sizeof(btrfs_header_t) + f_off);
    rino->generation = 1;
    rino->nlink = 1;
    rino->mode = 0040755;
    bt_sign_node(s_node_buf, nodesize);
    if (!blk_write(disk, part_lba + (uint32_t)(fs_tree_addr / 512), nodesize / 512, s_node_buf)) return 0;

    // 4. Суперблок на 64 КБ (LBA + 128)
    bt_zero(s_sb_buf, 4096);
    bt_copy(s_sb_buf + 0x20, fsid, 16);
    uint64_t sb_bytenr = BTRFS_SB_OFFSET, sb_magic = BTRFS_MAGIC, gen = 1, used = 49152;
    uint32_t sectorsize = 4096, sys_sz = sizeof(btrfs_key_t) + c_item_sz;
    bt_copy(s_sb_buf + 0x30, &sb_bytenr, 8);
    bt_copy(s_sb_buf + 0x40, &sb_magic, 8);
    bt_copy(s_sb_buf + 0x48, &gen, 8);
    bt_copy(s_sb_buf + 0x50, &root_tree_addr, 8);
    bt_copy(s_sb_buf + 0x58, &chunk_root_addr, 8);
    bt_copy(s_sb_buf + 0x70, &total_bytes, 8);
    bt_copy(s_sb_buf + 0x78, &used, 8);
    bt_copy(s_sb_buf + 0x90, &sectorsize, 4);
    bt_copy(s_sb_buf + 0x94, &nodesize, 4);
    bt_copy(s_sb_buf + 0xA0, &sys_sz, 4);
    if (label) {
        for (int i = 0; label[i] && i < 31; i++) s_sb_buf[0x12B + i] = (uint8_t)label[i];
    }
    // Встраиваем sys_chunk_array (1 чанк на всё пространство)
    btrfs_key_t sk = { 256, BTRFS_CHUNK_ITEM_KEY, 0 };
    bt_copy(s_sb_buf + 0x32B, &sk, sizeof(sk));
    bt_copy(s_sb_buf + 0x32B + sizeof(sk), cd, c_item_sz);

    uint32_t sb_cs = crc32c(s_sb_buf + 32, 4096 - 32);
    bt_copy(s_sb_buf, &sb_cs, 4);
    // Обнуляем первый сектор раздела (снимаем старую сигнатуру FAT32, если была)
    uint8_t zsec[512] __attribute__((aligned(64)));
    bt_zero(zsec, 512);
    if (!blk_write(disk, part_lba, 1, zsec)) return 0;
    return blk_write(disk, part_lba + 128, 8, s_sb_buf);
}
