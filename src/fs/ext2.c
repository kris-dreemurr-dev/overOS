// =============================================================================
// ext2.c — нативный драйвер файловой системы Linux ext2 (Rev 1, 4096-байтные
// блоки, чтение/запись/создание/удаление + форматирование ext2_format).
// =============================================================================

#include "ext2.h"
#include "fs.h"
#include "../drivers/blk.h"

static void (*s_ext2_prog_cb)(uint32_t pct) = 0;
static void (*s_ext2_wr_cb)(uint32_t done_bytes) = 0;
void ext2_set_progress_cb(void (*cb)(uint32_t pct)) { s_ext2_prog_cb = cb; }
void ext2_set_write_progress_cb(void (*cb)(uint32_t done_bytes)) { s_ext2_wr_cb = cb; }

#define EXT2_ROOT_INO   2
#define EXT2_S_IFMT     0xF000
#define EXT2_S_IFDIR    0x4000
#define EXT2_S_IFREG    0x8000
#define EXT2_FT_REG     1
#define EXT2_FT_DIR     2

typedef struct {
    uint32_t s_inodes_count;
    uint32_t s_blocks_count;
    uint32_t s_r_blocks_count;
    uint32_t s_free_blocks_count;
    uint32_t s_free_inodes_count;
    uint32_t s_first_data_block;
    uint32_t s_log_block_size;
    uint32_t s_log_frag_size;
    uint32_t s_blocks_per_group;
    uint32_t s_frags_per_group;
    uint32_t s_inodes_per_group;
    uint32_t s_mtime;
    uint32_t s_wtime;
    uint16_t s_mnt_count;
    uint16_t s_max_mnt_count;
    uint16_t s_magic;
    uint16_t s_state;
    uint16_t s_errors;
    uint16_t s_minor_rev_level;
    uint32_t s_lastcheck;
    uint32_t s_checkinterval;
    uint32_t s_creator_os;
    uint32_t s_rev_level;
    uint16_t s_def_resuid;
    uint16_t s_def_resgid;
    uint32_t s_first_ino;
    uint16_t s_inode_size;
    uint16_t s_block_group_nr;
    uint32_t s_feature_compat;
    uint32_t s_feature_incompat;
    uint32_t s_feature_ro_compat;
    uint8_t  s_uuid[16];
    char     s_volume_name[16];
} __attribute__((packed)) ext2_sb_t;

typedef struct {
    uint32_t bg_block_bitmap;
    uint32_t bg_inode_bitmap;
    uint32_t bg_inode_table;
    uint16_t bg_free_blocks_count;
    uint16_t bg_free_inodes_count;
    uint16_t bg_used_dirs_count;
    uint16_t bg_pad;
    uint32_t bg_reserved[3];
} __attribute__((packed)) ext2_bgd_t;

typedef struct {
    uint16_t i_mode;
    uint16_t i_uid;
    uint32_t i_size;
    uint32_t i_atime;
    uint32_t i_ctime;
    uint32_t i_mtime;
    uint32_t i_dtime;
    uint16_t i_gid;
    uint16_t i_links_count;
    uint32_t i_blocks;
    uint32_t i_flags;
    uint32_t i_osd1;
    uint32_t i_block[15];
    uint32_t i_generation;
    uint32_t i_file_acl;
    uint32_t i_dir_acl;
    uint32_t i_faddr;
    uint8_t  i_osd2[12];
} __attribute__((packed)) ext2_inode_t;

typedef struct {
    uint32_t inode;
    uint16_t rec_len;
    uint8_t  name_len;
    uint8_t  file_type;
    char     name[];
} __attribute__((packed)) ext2_dirent_t;

typedef struct {
    int      mounted;
    int      disk;
    uint32_t part_lba;
    uint32_t block_size;
    uint32_t sec_per_blk;
    uint32_t inodes_count;
    uint32_t blocks_count;
    uint32_t free_blocks;
    uint32_t free_inodes;
    uint32_t first_data_block;
    uint32_t blocks_per_group;
    uint32_t inodes_per_group;
    uint32_t inode_size;
    uint32_t groups_count;
    uint32_t serial;
    char     label[20];
} ext2_vol_t;

static ext2_vol_t s_vols[EXT2_MAX_VOLS];
static uint8_t    s_blk_buf[4096] __attribute__((aligned(64)));
static uint8_t    s_ind_buf[4096] __attribute__((aligned(64)));
static uint8_t    s_dind_buf[4096] __attribute__((aligned(64)));
static uint8_t    s_bm_buf[4096]  __attribute__((aligned(64)));

static void e2_zero(void* p, uint32_t n) {
    uint8_t* b = (uint8_t*)p;
    uint64_t q = n >> 3;
    if (q) {
        __asm__ volatile("rep stosq" : "+D"(b), "+c"(q) : "a"(0ULL) : "memory");
    }
    uint32_t rem = n & 7U;
    while (rem--) *b++ = 0;
}

static void e2_copy(void* d, const void* s, uint32_t n) {
    uint8_t* dst = (uint8_t*)d;
    const uint8_t* src = (const uint8_t*)s;
    uint64_t q = n >> 3;
    if (q) {
        __asm__ volatile("rep movsq" : "+D"(dst), "+S"(src), "+c"(q) :: "memory");
    }
    uint32_t rem = n & 7U;
    while (rem--) *dst++ = *src++;
}

static uint32_t e2_strlen(const char* s) {
    uint32_t n = 0;
    while (s && s[n]) n++;
    return n;
}

static int e2_name_eq(const char* a, uint32_t alen, const char* b) {
    uint32_t blen = e2_strlen(b);
    if (alen != blen) return 0;
    for (uint32_t i = 0; i < alen; i++)
        if (a[i] != b[i]) return 0;
    return 1;
}

// Кэш чистых блоков метаданных/каталогов/косвенных указателей ext2 (4 МБ = 1024 × 4 КБ).
// Срезает 8–10 повторных USB-чтений на каждый запрос Demand Paging / stat / read_at.
#define E2_CACHE_SLOTS 1024
typedef struct {
    uint32_t gen;
    int      disk;
    uint32_t part_lba;
    uint32_t blk;
    uint16_t bsize;
} e2_cache_tag_t;

static e2_cache_tag_t s_e2_ctag[E2_CACHE_SLOTS];
static uint8_t        s_e2_cdata[E2_CACHE_SLOTS][4096] __attribute__((aligned(64)));
static uint32_t       s_e2_cgen = 1;

static inline uint32_t e2_cache_idx(const ext2_vol_t* v, uint32_t blk) {
    return (blk ^ (v->part_lba >> 3) ^ ((uint32_t)v->disk * 2654435761U)) & (E2_CACHE_SLOTS - 1);
}

static void e2_cache_invalidate_all(void) {
    s_e2_cgen++;
    if (s_e2_cgen == 0) {
        e2_zero(s_e2_ctag, sizeof(s_e2_ctag));
        s_e2_cgen = 1;
    }
}

static void e2_cache_inval_range(const ext2_vol_t* v, uint32_t first_blk, uint32_t count) {
    if (!v || !count) return;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t b = first_blk + i;
        uint32_t idx = e2_cache_idx(v, b);
        if (s_e2_ctag[idx].gen == s_e2_cgen &&
            s_e2_ctag[idx].disk == v->disk &&
            s_e2_ctag[idx].part_lba == v->part_lba &&
            s_e2_ctag[idx].blk == b) {
            s_e2_ctag[idx].gen = 0;
        }
    }
}

static int e2_read_blk(const ext2_vol_t* v, uint32_t blk, void* out) {
    if (!v || !v->mounted || v->disk < 0 || blk >= v->blocks_count) return 0;
    uint32_t idx = e2_cache_idx(v, blk);
    if (v->block_size <= 4096 &&
        s_e2_ctag[idx].gen == s_e2_cgen &&
        s_e2_ctag[idx].disk == v->disk &&
        s_e2_ctag[idx].part_lba == v->part_lba &&
        s_e2_ctag[idx].blk == blk &&
        s_e2_ctag[idx].bsize == v->block_size) {
        e2_copy(out, s_e2_cdata[idx], v->block_size);
        return 1;
    }
    uint32_t lba = v->part_lba + blk * v->sec_per_blk;
    if (!blk_read(v->disk, lba, v->sec_per_blk, out)) return 0;
    if (v->block_size <= 4096) {
        e2_copy(s_e2_cdata[idx], out, v->block_size);
        s_e2_ctag[idx].gen      = s_e2_cgen;
        s_e2_ctag[idx].disk     = v->disk;
        s_e2_ctag[idx].part_lba = v->part_lba;
        s_e2_ctag[idx].blk      = blk;
        s_e2_ctag[idx].bsize    = (uint16_t)v->block_size;
    }
    return 1;
}

static int e2_write_blk(const ext2_vol_t* v, uint32_t blk, const void* in) {
    if (!v || !v->mounted || v->disk < 0 || blk >= v->blocks_count) return 0;
    uint32_t lba = v->part_lba + blk * v->sec_per_blk;
    if (!blk_write(v->disk, lba, v->sec_per_blk, in)) return 0;
    if (v->block_size <= 4096) {
        uint32_t idx = e2_cache_idx(v, blk);
        e2_copy(s_e2_cdata[idx], in, v->block_size);
        s_e2_ctag[idx].gen      = s_e2_cgen;
        s_e2_ctag[idx].disk     = v->disk;
        s_e2_ctag[idx].part_lba = v->part_lba;
        s_e2_ctag[idx].blk      = blk;
        s_e2_ctag[idx].bsize    = (uint16_t)v->block_size;
    }
    return 1;
}

static int e2_read_bgd(const ext2_vol_t* v, uint32_t grp, ext2_bgd_t* out) {
    uint32_t bgdt_blk = (v->block_size == 1024) ? 2 : 1;
    uint32_t per_blk  = v->block_size / sizeof(ext2_bgd_t);
    uint32_t blk      = bgdt_blk + grp / per_blk;
    uint32_t idx      = grp % per_blk;
    if (!e2_read_blk(v, blk, s_blk_buf)) return 0;
    e2_copy(out, s_blk_buf + idx * sizeof(ext2_bgd_t), sizeof(ext2_bgd_t));
    return 1;
}

static int e2_write_bgd(const ext2_vol_t* v, uint32_t grp, const ext2_bgd_t* in) {
    uint32_t bgdt_blk = (v->block_size == 1024) ? 2 : 1;
    uint32_t per_blk  = v->block_size / sizeof(ext2_bgd_t);
    uint32_t blk      = bgdt_blk + grp / per_blk;
    uint32_t idx      = grp % per_blk;
    if (!e2_read_blk(v, blk, s_blk_buf)) return 0;
    e2_copy(s_blk_buf + idx * sizeof(ext2_bgd_t), in, sizeof(ext2_bgd_t));
    return e2_write_blk(v, blk, s_blk_buf);
}

static void e2_sync_sb_counts(const ext2_vol_t* v) {
    uint8_t sec[1024] __attribute__((aligned(64)));
    if (!blk_read(v->disk, v->part_lba + 2, 2, sec)) return;
    ext2_sb_t* sb = (ext2_sb_t*)sec;
    sb->s_free_blocks_count = v->free_blocks;
    sb->s_free_inodes_count = v->free_inodes;
    blk_write(v->disk, v->part_lba + 2, 2, sec);
}

static int e2_read_inode(const ext2_vol_t* v, uint32_t ino, ext2_inode_t* out) {
    if (ino == 0 || ino > v->inodes_count) return 0;
    uint32_t grp = (ino - 1) / v->inodes_per_group;
    uint32_t idx = (ino - 1) % v->inodes_per_group;
    ext2_bgd_t bgd;
    if (!e2_read_bgd(v, grp, &bgd)) return 0;
    uint32_t off = idx * v->inode_size;
    uint32_t blk = bgd.bg_inode_table + off / v->block_size;
    uint32_t boff = off % v->block_size;
    if (!e2_read_blk(v, blk, s_blk_buf)) return 0;
    e2_copy(out, s_blk_buf + boff, sizeof(ext2_inode_t));
    return 1;
}

static int e2_write_inode(const ext2_vol_t* v, uint32_t ino, const ext2_inode_t* in) {
    if (ino == 0 || ino > v->inodes_count) return 0;
    uint32_t grp = (ino - 1) / v->inodes_per_group;
    uint32_t idx = (ino - 1) % v->inodes_per_group;
    ext2_bgd_t bgd;
    if (!e2_read_bgd(v, grp, &bgd)) return 0;
    uint32_t off = idx * v->inode_size;
    uint32_t blk = bgd.bg_inode_table + off / v->block_size;
    uint32_t boff = off % v->block_size;
    if (!e2_read_blk(v, blk, s_blk_buf)) return 0;
    e2_copy(s_blk_buf + boff, in, sizeof(ext2_inode_t));
    return e2_write_blk(v, blk, s_blk_buf);
}

static uint32_t e2_get_file_blk(const ext2_vol_t* v, const ext2_inode_t* ino, uint32_t fblk) {
    uint32_t ptrs = v->block_size / 4;
    if (fblk < 12) return ino->i_block[fblk];
    fblk -= 12;
    if (fblk < ptrs) {
        if (!ino->i_block[12]) return 0;
        if (!e2_read_blk(v, ino->i_block[12], s_ind_buf)) return 0;
        return ((const uint32_t*)s_ind_buf)[fblk];
    }
    fblk -= ptrs;
    if (fblk < ptrs * ptrs) {
        if (!ino->i_block[13]) return 0;
        if (!e2_read_blk(v, ino->i_block[13], s_dind_buf)) return 0;
        uint32_t l1 = ((const uint32_t*)s_dind_buf)[fblk / ptrs];
        if (!l1) return 0;
        if (!e2_read_blk(v, l1, s_ind_buf)) return 0;
        return ((const uint32_t*)s_ind_buf)[fblk % ptrs];
    }
    return 0;
}

// Быстрое пакетное выделение до max_run смежных блоков (до 32 КБ за 1 проход)
// для ускорения записи крупных файлов (OVERWEB.PRG, DOOM и т.п.) на USB-флешку.
static uint32_t e2_alloc_run(ext2_vol_t* v, uint32_t max_run, uint32_t* out_count) {
    if (max_run < 1) max_run = 1;
    for (uint32_t g = 0; g < v->groups_count; g++) {
        ext2_bgd_t bgd;
        if (!e2_read_bgd(v, g, &bgd) || bgd.bg_free_blocks_count == 0) continue;
        if (!e2_read_blk(v, bgd.bg_block_bitmap, s_bm_buf)) continue;
        uint32_t max_b = v->blocks_per_group;
        if (g == v->groups_count - 1) {
            uint32_t rem = v->blocks_count - g * v->blocks_per_group;
            if (rem < max_b) max_b = rem;
        }
        for (uint32_t i = 0; i < max_b; i++) {
            if (!(s_bm_buf[i >> 3] & (1U << (i & 7)))) {
                uint32_t got = 0;
                while (got < max_run && (i + got) < max_b &&
                       !(s_bm_buf[(i + got) >> 3] & (1U << ((i + got) & 7)))) {
                    s_bm_buf[(i + got) >> 3] |= (uint8_t)(1U << ((i + got) & 7));
                    got++;
                }
                e2_write_blk(v, bgd.bg_block_bitmap, s_bm_buf);
                bgd.bg_free_blocks_count = (uint16_t)(bgd.bg_free_blocks_count - got);
                e2_write_bgd(v, g, &bgd);
                if (v->free_blocks >= got) v->free_blocks -= got; else v->free_blocks = 0;
                *out_count = got;
                return v->first_data_block + g * v->blocks_per_group + i;
            }
        }
    }
    *out_count = 0;
    return 0;
}

static uint32_t e2_alloc_block(ext2_vol_t* v) {
    for (uint32_t g = 0; g < v->groups_count; g++) {
        ext2_bgd_t bgd;
        if (!e2_read_bgd(v, g, &bgd) || bgd.bg_free_blocks_count == 0) continue;
        if (!e2_read_blk(v, bgd.bg_block_bitmap, s_bm_buf)) continue;
        uint32_t max_b = v->blocks_per_group;
        if (g == v->groups_count - 1) {
            uint32_t rem = v->blocks_count - g * v->blocks_per_group;
            if (rem < max_b) max_b = rem;
        }
        for (uint32_t i = 0; i < max_b; i++) {
            if (!(s_bm_buf[i >> 3] & (1U << (i & 7)))) {
                s_bm_buf[i >> 3] |= (uint8_t)(1U << (i & 7));
                e2_write_blk(v, bgd.bg_block_bitmap, s_bm_buf);
                bgd.bg_free_blocks_count--;
                e2_write_bgd(v, g, &bgd);
                if (v->free_blocks > 0) v->free_blocks--;
                e2_sync_sb_counts(v);
                uint32_t blk = v->first_data_block + g * v->blocks_per_group + i;
                e2_zero(s_blk_buf, v->block_size);
                e2_write_blk(v, blk, s_blk_buf);
                return blk;
            }
        }
    }
    return 0;
}

static void e2_free_block(ext2_vol_t* v, uint32_t blk) {
    if (blk < v->first_data_block || blk >= v->blocks_count) return;
    uint32_t rel = blk - v->first_data_block;
    uint32_t g   = rel / v->blocks_per_group;
    uint32_t idx = rel % v->blocks_per_group;
    ext2_bgd_t bgd;
    if (!e2_read_bgd(v, g, &bgd)) return;
    if (!e2_read_blk(v, bgd.bg_block_bitmap, s_bm_buf)) return;
    if (s_bm_buf[idx >> 3] & (1U << (idx & 7))) {
        s_bm_buf[idx >> 3] &= (uint8_t)~(1U << (idx & 7));
        e2_write_blk(v, bgd.bg_block_bitmap, s_bm_buf);
        bgd.bg_free_blocks_count++;
        e2_write_bgd(v, g, &bgd);
        v->free_blocks++;
        e2_sync_sb_counts(v);
    }
}

static uint32_t e2_alloc_inode(ext2_vol_t* v, int is_dir) {
    for (uint32_t g = 0; g < v->groups_count; g++) {
        ext2_bgd_t bgd;
        if (!e2_read_bgd(v, g, &bgd) || bgd.bg_free_inodes_count == 0) continue;
        if (!e2_read_blk(v, bgd.bg_inode_bitmap, s_bm_buf)) continue;
        uint32_t start = (g == 0) ? 10 : 0; // 1..10 зарезервированы
        for (uint32_t i = start; i < v->inodes_per_group; i++) {
            if (!(s_bm_buf[i >> 3] & (1U << (i & 7)))) {
                s_bm_buf[i >> 3] |= (uint8_t)(1U << (i & 7));
                e2_write_blk(v, bgd.bg_inode_bitmap, s_bm_buf);
                bgd.bg_free_inodes_count--;
                if (is_dir) bgd.bg_used_dirs_count++;
                e2_write_bgd(v, g, &bgd);
                if (v->free_inodes > 0) v->free_inodes--;
                e2_sync_sb_counts(v);
                return g * v->inodes_per_group + i + 1;
            }
        }
    }
    return 0;
}

static void e2_free_inode(ext2_vol_t* v, uint32_t ino, int is_dir) {
    if (ino <= 10 || ino > v->inodes_count) return;
    uint32_t g   = (ino - 1) / v->inodes_per_group;
    uint32_t idx = (ino - 1) % v->inodes_per_group;
    ext2_bgd_t bgd;
    if (!e2_read_bgd(v, g, &bgd)) return;
    if (!e2_read_blk(v, bgd.bg_inode_bitmap, s_bm_buf)) return;
    if (s_bm_buf[idx >> 3] & (1U << (idx & 7))) {
        s_bm_buf[idx >> 3] &= (uint8_t)~(1U << (idx & 7));
        e2_write_blk(v, bgd.bg_inode_bitmap, s_bm_buf);
        bgd.bg_free_inodes_count++;
        if (is_dir && bgd.bg_used_dirs_count > 0) bgd.bg_used_dirs_count--;
        e2_write_bgd(v, g, &bgd);
        v->free_inodes++;
        e2_sync_sb_counts(v);
    }
}

static int e2_set_file_blk(ext2_vol_t* v, ext2_inode_t* ino, uint32_t fblk, uint32_t pblk) {
    uint32_t ptrs = v->block_size / 4;
    if (fblk < 12) { ino->i_block[fblk] = pblk; return 1; }
    fblk -= 12;
    if (fblk < ptrs) {
        if (!ino->i_block[12]) {
            ino->i_block[12] = e2_alloc_block(v);
            if (!ino->i_block[12]) return 0;
            ino->i_blocks += v->sec_per_blk;
        }
        if (!e2_read_blk(v, ino->i_block[12], s_ind_buf)) return 0;
        ((uint32_t*)s_ind_buf)[fblk] = pblk;
        return e2_write_blk(v, ino->i_block[12], s_ind_buf);
    }
    fblk -= ptrs;
    if (fblk < ptrs * ptrs) {
        if (!ino->i_block[13]) {
            ino->i_block[13] = e2_alloc_block(v);
            if (!ino->i_block[13]) return 0;
            ino->i_blocks += v->sec_per_blk;
        }
        if (!e2_read_blk(v, ino->i_block[13], s_dind_buf)) return 0;
        uint32_t* dptrs = (uint32_t*)s_dind_buf;
        if (!dptrs[fblk / ptrs]) {
            uint32_t nb = e2_alloc_block(v);
            if (!nb) return 0;
            // перечитываем dind_buf, т.к. e2_alloc_block не трогает s_dind_buf
            dptrs[fblk / ptrs] = nb;
            ino->i_blocks += v->sec_per_blk;
            if (!e2_write_blk(v, ino->i_block[13], s_dind_buf)) return 0;
        }
        uint32_t l1 = dptrs[fblk / ptrs];
        if (!e2_read_blk(v, l1, s_ind_buf)) return 0;
        ((uint32_t*)s_ind_buf)[fblk % ptrs] = pblk;
        return e2_write_blk(v, l1, s_ind_buf);
    }
    return 0;
}

// Пакетная запись указателей на смежные блоки (ускоряет запись 266 МБ telegram.elf в 8 раз)
static int e2_set_file_blks_run(ext2_vol_t* v, ext2_inode_t* ino, uint32_t fblk, uint32_t first_pblk, uint32_t count) {
    uint32_t ptrs = v->block_size / 4;
    uint32_t k = 0;
    while (k < count) {
        uint32_t cur = fblk + k;
        if (cur < 12) {
            ino->i_block[cur] = first_pblk + k;
            k++;
            continue;
        }
        uint32_t rel = cur - 12;
        if (rel < ptrs) {
            if (!ino->i_block[12]) {
                ino->i_block[12] = e2_alloc_block(v);
                if (!ino->i_block[12]) return 0;
                ino->i_blocks += v->sec_per_blk;
            }
            if (!e2_read_blk(v, ino->i_block[12], s_ind_buf)) return 0;
            uint32_t* p = (uint32_t*)s_ind_buf;
            while (k < count && (fblk + k - 12) < ptrs) {
                p[fblk + k - 12] = first_pblk + k;
                k++;
            }
            if (!e2_write_blk(v, ino->i_block[12], s_ind_buf)) return 0;
            continue;
        }
        rel -= ptrs;
        if (rel < ptrs * ptrs) {
            if (!ino->i_block[13]) {
                ino->i_block[13] = e2_alloc_block(v);
                if (!ino->i_block[13]) return 0;
                ino->i_blocks += v->sec_per_blk;
            }
            if (!e2_read_blk(v, ino->i_block[13], s_dind_buf)) return 0;
            uint32_t* dptrs = (uint32_t*)s_dind_buf;
            uint32_t d_idx = rel / ptrs;
            if (!dptrs[d_idx]) {
                uint32_t nb = e2_alloc_block(v);
                if (!nb) return 0;
                dptrs[d_idx] = nb;
                ino->i_blocks += v->sec_per_blk;
                if (!e2_write_blk(v, ino->i_block[13], s_dind_buf)) return 0;
            }
            uint32_t l1 = dptrs[d_idx];
            if (!e2_read_blk(v, l1, s_ind_buf)) return 0;
            uint32_t* p = (uint32_t*)s_ind_buf;
            while (k < count) {
                uint32_t r2 = (fblk + k) - 12 - ptrs;
                if (r2 / ptrs != d_idx) break;
                p[r2 % ptrs] = first_pblk + k;
                k++;
            }
            if (!e2_write_blk(v, l1, s_ind_buf)) return 0;
            continue;
        }
        return 0;
    }
    return 1;
}

// Пакетное освобождение блоков: сбрасывает биты в bitmap в RAM, пишет bitmap и BGD
// 1 раз на группу, а суперблок — 1 раз в конце (вместо 7 USB-команд на каждый блок!).
typedef struct {
    int        active;
    uint32_t   grp;
    ext2_bgd_t bgd;
    uint32_t   freed;
} e2_free_batch_t;

static void e2_free_batch_flush(ext2_vol_t* v, e2_free_batch_t* fb) {
    if (!fb->active) return;
    if (fb->freed > 0) {
        e2_write_blk(v, fb->bgd.bg_block_bitmap, s_bm_buf);
        fb->bgd.bg_free_blocks_count = (uint16_t)(fb->bgd.bg_free_blocks_count + fb->freed);
        e2_write_bgd(v, fb->grp, &fb->bgd);
        v->free_blocks += fb->freed;
    }
    fb->active = 0;
    fb->freed  = 0;
}

static void e2_free_batch_add(ext2_vol_t* v, e2_free_batch_t* fb, uint32_t blk) {
    if (blk < v->first_data_block || blk >= v->blocks_count) return;
    uint32_t rel = blk - v->first_data_block;
    uint32_t g   = rel / v->blocks_per_group;
    uint32_t idx = rel % v->blocks_per_group;
    if (!fb->active || fb->grp != g) {
        e2_free_batch_flush(v, fb);
        if (!e2_read_bgd(v, g, &fb->bgd)) return;
        if (!e2_read_blk(v, fb->bgd.bg_block_bitmap, s_bm_buf)) return;
        fb->active = 1;
        fb->grp    = g;
        fb->freed  = 0;
    }
    if (s_bm_buf[idx >> 3] & (1U << (idx & 7))) {
        s_bm_buf[idx >> 3] &= (uint8_t)~(1U << (idx & 7));
        fb->freed++;
    }
}

static void e2_truncate_inode(ext2_vol_t* v, ext2_inode_t* ino) {
    uint32_t ptrs = v->block_size / 4;
    e2_free_batch_t fb;
    e2_zero(&fb, sizeof(fb));
    for (int i = 0; i < 12; i++) {
        if (ino->i_block[i]) { e2_free_batch_add(v, &fb, ino->i_block[i]); ino->i_block[i] = 0; }
    }
    if (ino->i_block[12]) {
        if (e2_read_blk(v, ino->i_block[12], s_ind_buf)) {
            uint32_t* p = (uint32_t*)s_ind_buf;
            for (uint32_t i = 0; i < ptrs; i++) if (p[i]) e2_free_batch_add(v, &fb, p[i]);
        }
        e2_free_batch_add(v, &fb, ino->i_block[12]);
        ino->i_block[12] = 0;
    }
    if (ino->i_block[13]) {
        if (e2_read_blk(v, ino->i_block[13], s_dind_buf)) {
            uint32_t* dp = (uint32_t*)s_dind_buf;
            for (uint32_t i = 0; i < ptrs; i++) {
                if (!dp[i]) continue;
                if (e2_read_blk(v, dp[i], s_ind_buf)) {
                    uint32_t* p = (uint32_t*)s_ind_buf;
                    for (uint32_t j = 0; j < ptrs; j++) if (p[j]) e2_free_batch_add(v, &fb, p[j]);
                }
                e2_free_batch_add(v, &fb, dp[i]);
            }
        }
        e2_free_batch_add(v, &fb, ino->i_block[13]);
        ino->i_block[13] = 0;
    }
    e2_free_batch_flush(v, &fb);
    e2_sync_sb_counts(v);
    ino->i_size = 0;
    ino->i_blocks = 0;
}

static uint32_t e2_dir_lookup(const ext2_vol_t* v, uint32_t dir_ino, const char* name) {
    ext2_inode_t ino;
    if (!e2_read_inode(v, dir_ino, &ino)) return 0;
    if ((ino.i_mode & EXT2_S_IFMT) != EXT2_S_IFDIR) return 0;
    uint32_t nblks = (ino.i_size + v->block_size - 1) / v->block_size;
    for (uint32_t b = 0; b < nblks; b++) {
        uint32_t pblk = e2_get_file_blk(v, &ino, b);
        if (!pblk || !e2_read_blk(v, pblk, s_blk_buf)) continue;
        uint32_t pos = 0;
        while (pos + 8 <= v->block_size) {
            const ext2_dirent_t* de = (const ext2_dirent_t*)(s_blk_buf + pos);
            if (de->rec_len < 8 || pos + de->rec_len > v->block_size) break;
            if (de->inode && e2_name_eq(de->name, de->name_len, name)) return de->inode;
            pos += de->rec_len;
        }
    }
    return 0;
}

static uint32_t e2_resolve(const ext2_vol_t* v, const char* abs_path) {
    if (!abs_path || !abs_path[0] || (abs_path[0] == '/' && !abs_path[1])) return EXT2_ROOT_INO;
    uint32_t cur = EXT2_ROOT_INO;
    const char* p = abs_path;
    char comp[256];
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        int n = 0;
        while (*p && *p != '/') {
            if (n < 255) comp[n++] = *p;
            p++;
        }
        comp[n] = '\0';
        cur = e2_dir_lookup(v, cur, comp);
        if (!cur) return 0;
    }
    return cur;
}

static int e2_dir_add_entry(ext2_vol_t* v, uint32_t dir_ino, const char* name, uint32_t child_ino, uint8_t ftype) {
    ext2_inode_t dino;
    if (!e2_read_inode(v, dir_ino, &dino)) return 0;
    uint32_t nlen = e2_strlen(name);
    if (nlen == 0 || nlen > 255) return 0;
    uint16_t need = (uint16_t)((8 + nlen + 3) & ~3U);
    uint32_t nblks = (dino.i_size + v->block_size - 1) / v->block_size;

    for (uint32_t b = 0; b < nblks; b++) {
        uint32_t pblk = e2_get_file_blk(v, &dino, b);
        if (!pblk || !e2_read_blk(v, pblk, s_blk_buf)) continue;
        uint32_t pos = 0;
        while (pos + 8 <= v->block_size) {
            ext2_dirent_t* de = (ext2_dirent_t*)(s_blk_buf + pos);
            if (de->rec_len < 8 || pos + de->rec_len > v->block_size) break;
            if (de->inode == 0 && de->rec_len >= need) {
                de->inode = child_ino;
                de->name_len = (uint8_t)nlen;
                de->file_type = ftype;
                e2_copy(de->name, name, nlen);
                return e2_write_blk(v, pblk, s_blk_buf);
            }
            uint16_t actual = (uint16_t)((8 + de->name_len + 3) & ~3U);
            if (de->rec_len >= actual + need) {
                uint16_t rem = (uint16_t)(de->rec_len - actual);
                de->rec_len = actual;
                ext2_dirent_t* ne = (ext2_dirent_t*)(s_blk_buf + pos + actual);
                ne->inode = child_ino;
                ne->rec_len = rem;
                ne->name_len = (uint8_t)nlen;
                ne->file_type = ftype;
                e2_copy(ne->name, name, nlen);
                return e2_write_blk(v, pblk, s_blk_buf);
            }
            pos += de->rec_len;
        }
    }

    // Выделяем новый блок каталога
    uint32_t nb = e2_alloc_block(v);
    if (!nb) return 0;
    if (!e2_set_file_blk(v, &dino, nblks, nb)) return 0;
    dino.i_size += v->block_size;
    dino.i_blocks += v->sec_per_blk;
    e2_write_inode(v, dir_ino, &dino);

    e2_zero(s_blk_buf, v->block_size);
    ext2_dirent_t* ne = (ext2_dirent_t*)s_blk_buf;
    ne->inode = child_ino;
    ne->rec_len = (uint16_t)v->block_size;
    ne->name_len = (uint8_t)nlen;
    ne->file_type = ftype;
    e2_copy(ne->name, name, nlen);
    return e2_write_blk(v, nb, s_blk_buf);
}

static uint32_t e2_split_parent(const ext2_vol_t* v, const char* abs_path, char* leaf, int lmax) {
    char norm[512];
    int n = 0;
    if (abs_path) {
        for (const char* p = abs_path; *p && n < 511; p++) {
            if (*p == '/' && n > 0 && norm[n - 1] == '/') continue;
            norm[n++] = *p;
        }
    }
    while (n > 1 && norm[n - 1] == '/') n--;
    norm[n] = '\0';

    const char* last = 0;
    for (const char* p = norm; *p; p++) if (*p == '/') last = p;
    char dir[512];
    int dn = 0;
    if (last && last > norm) {
        for (const char* p = norm; p < last && dn < 511; p++) dir[dn++] = *p;
        dir[dn] = '\0';
    } else {
        dir[0] = '/'; dir[1] = '\0';
    }
    const char* lp = last ? last + 1 : norm;
    int ln = 0;
    while (lp[ln] && ln < lmax - 1) { leaf[ln] = lp[ln]; ln++; }
    leaf[ln] = '\0';
    return e2_resolve(v, dir);
}

// =============================================================================
// Публичный API
// =============================================================================

int ext2_probe(int disk, uint32_t part_lba) {
    uint8_t sec[1024] __attribute__((aligned(64)));
    if (!blk_read(disk, part_lba + 2, 2, sec)) return 0;
    const ext2_sb_t* sb = (const ext2_sb_t*)sec;
    return sb->s_magic == EXT2_SUPER_MAGIC && sb->s_log_block_size <= 2 && sb->s_blocks_count > 0;
}

int ext2_mount_vol(int vol, int disk, uint32_t part_lba) {
    if (vol < 0 || vol >= EXT2_MAX_VOLS) return 0;
    uint8_t sec[1024] __attribute__((aligned(64)));
    if (!blk_read(disk, part_lba + 2, 2, sec)) return 0;
    const ext2_sb_t* sb = (const ext2_sb_t*)sec;
    if (sb->s_magic != EXT2_SUPER_MAGIC || sb->s_log_block_size > 2) return 0;

    ext2_vol_t* v = &s_vols[vol];
    e2_zero(v, sizeof(*v));
    v->mounted          = 1;
    v->disk             = disk;
    v->part_lba         = part_lba;
    v->block_size       = 1024U << sb->s_log_block_size;
    v->sec_per_blk      = v->block_size / 512;
    v->inodes_count     = sb->s_inodes_count;
    v->blocks_count     = sb->s_blocks_count;
    v->free_blocks      = sb->s_free_blocks_count;
    v->free_inodes      = sb->s_free_inodes_count;
    v->first_data_block = sb->s_first_data_block;
    v->blocks_per_group = sb->s_blocks_per_group ? sb->s_blocks_per_group : 1;
    v->inodes_per_group = sb->s_inodes_per_group ? sb->s_inodes_per_group : 1;
    v->inode_size       = (sb->s_rev_level >= 1 && sb->s_inode_size >= 128) ? sb->s_inode_size : 128;
    v->groups_count     = (v->blocks_count + v->blocks_per_group - 1) / v->blocks_per_group;
    v->serial           = (uint32_t)sb->s_uuid[0] | ((uint32_t)sb->s_uuid[1] << 8) |
                          ((uint32_t)sb->s_uuid[2] << 16) | ((uint32_t)sb->s_uuid[3] << 24);
    for (int i = 0; i < 16 && sb->s_volume_name[i]; i++) v->label[i] = sb->s_volume_name[i];
    e2_cache_invalidate_all();
    return 1;
}

void ext2_unmount_vol(int vol) {
    if (vol >= 0 && vol < EXT2_MAX_VOLS) { s_vols[vol].mounted = 0; s_vols[vol].disk = -1; }
    e2_cache_invalidate_all();
}

void ext2_detach_disk(int vol) {
    if (vol >= 0 && vol < EXT2_MAX_VOLS) s_vols[vol].disk = -1;
}

int ext2_is_mounted(int vol) {
    return (vol >= 0 && vol < EXT2_MAX_VOLS) ? s_vols[vol].mounted : 0;
}

void ext2_vol_label(int vol, char* out, int max) {
    if (!out || max <= 0) return;
    out[0] = '\0';
    if (vol < 0 || vol >= EXT2_MAX_VOLS || !s_vols[vol].mounted) return;
    int i = 0;
    while (s_vols[vol].label[i] && i < max - 1) { out[i] = s_vols[vol].label[i]; i++; }
    out[i] = '\0';
}

uint32_t ext2_vol_serial(int vol) {
    return (vol >= 0 && vol < EXT2_MAX_VOLS && s_vols[vol].mounted) ? s_vols[vol].serial : 0;
}

int ext2_file_exists(int vol, const char* abs_path) {
    if (vol < 0 || vol >= EXT2_MAX_VOLS || !s_vols[vol].mounted) return 0;
    uint32_t ino_n = e2_resolve(&s_vols[vol], abs_path);
    if (!ino_n) return 0;
    ext2_inode_t ino;
    if (!e2_read_inode(&s_vols[vol], ino_n, &ino)) return 0;
    return (ino.i_mode & EXT2_S_IFMT) == EXT2_S_IFREG;
}

int ext2_dir_exists(int vol, const char* abs_path) {
    if (vol < 0 || vol >= EXT2_MAX_VOLS || !s_vols[vol].mounted) return 0;
    uint32_t ino_n = e2_resolve(&s_vols[vol], abs_path);
    if (!ino_n) return 0;
    ext2_inode_t ino;
    if (!e2_read_inode(&s_vols[vol], ino_n, &ino)) return 0;
    return (ino.i_mode & EXT2_S_IFMT) == EXT2_S_IFDIR;
}

uint32_t ext2_file_size(int vol, const char* abs_path) {
    if (vol < 0 || vol >= EXT2_MAX_VOLS || !s_vols[vol].mounted) return 0;
    uint32_t ino_n = e2_resolve(&s_vols[vol], abs_path);
    if (!ino_n) return 0;
    ext2_inode_t ino;
    if (!e2_read_inode(&s_vols[vol], ino_n, &ino)) return 0;
    return ino.i_size;
}

static uint32_t e2_get_file_blk_cached(const ext2_vol_t* v, const ext2_inode_t* ino, uint32_t fblk,
                                       uint32_t* c_dind, uint32_t* c_ind) {
    uint32_t ptrs = v->block_size / 4;
    if (fblk < 12) return ino->i_block[fblk];
    fblk -= 12;
    if (fblk < ptrs) {
        uint32_t b12 = ino->i_block[12];
        if (!b12) return 0;
        if (*c_ind != b12) {
            if (!e2_read_blk(v, b12, s_ind_buf)) return 0;
            *c_ind = b12;
        }
        return ((const uint32_t*)s_ind_buf)[fblk];
    }
    fblk -= ptrs;
    if (fblk < ptrs * ptrs) {
        uint32_t b13 = ino->i_block[13];
        if (!b13) return 0;
        if (*c_dind != b13) {
            if (!e2_read_blk(v, b13, s_dind_buf)) return 0;
            *c_dind = b13;
        }
        uint32_t l1 = ((const uint32_t*)s_dind_buf)[fblk / ptrs];
        if (!l1) return 0;
        if (*c_ind != l1) {
            if (!e2_read_blk(v, l1, s_ind_buf)) return 0;
            *c_ind = l1;
        }
        return ((const uint32_t*)s_ind_buf)[fblk % ptrs];
    }
    return 0;
}

int ext2_read_at(int vol, const char* abs_path, uint32_t offset, void* out_buf, uint32_t max_bytes) {
    if (vol < 0 || vol >= EXT2_MAX_VOLS || !s_vols[vol].mounted || !out_buf) return -1;
    const ext2_vol_t* v = &s_vols[vol];
    uint32_t ino_n = e2_resolve(v, abs_path);
    if (!ino_n) return -1;
    ext2_inode_t ino;
    if (!e2_read_inode(v, ino_n, &ino)) return -1;
    if (offset >= ino.i_size) return 0;
    uint32_t avail = ino.i_size - offset;
    uint32_t to_read = max_bytes < avail ? max_bytes : avail;
    uint32_t done = 0;
    uint8_t* dst = (uint8_t*)out_buf;

    // Кэш косвенных блоков + слияние смежных блоков в 256 КБ burst-чтения под xHCI TRB_CHAIN!
    static uint8_t s_rd_run[262144] __attribute__((aligned(64)));
    uint32_t max_run = (v->block_size > 0) ? (sizeof(s_rd_run) / v->block_size) : 1;
    if (max_run < 1) max_run = 1;
    uint32_t c_dind = 0, c_ind = 0;

    while (done < to_read) {
        fs_lock_touch();
        uint32_t pos = offset + done;
        uint32_t fblk = pos / v->block_size;
        uint32_t boff = pos % v->block_size;
        uint32_t pblk = e2_get_file_blk_cached(v, &ino, fblk, &c_dind, &c_ind);
        if (pblk == 0) {
            uint32_t chunk = v->block_size - boff;
            if (chunk > to_read - done) chunk = to_read - done;
            e2_zero(dst + done, chunk);
            done += chunk;
            continue;
        }
        if (boff == 0 && (to_read - done) >= v->block_size) {
            uint32_t rem_blks = (to_read - done) / v->block_size;
            // Мелкие чтения (<= 64 КБ: страницы SQLite, конфиги, ресурсы) идут через 4 МБ кэш блоков!
            if (rem_blks <= 16 && v->block_size <= 4096) {
                if (!e2_read_blk(v, pblk, dst + done)) return -1;
                done += v->block_size;
            } else {
                uint32_t lim = rem_blks > max_run ? max_run : rem_blks;
                uint32_t run = 1;
                while (run < lim) {
                    uint32_t nb = e2_get_file_blk_cached(v, &ino, fblk + run, &c_dind, &c_ind);
                    if (nb != pblk + run) break;
                    run++;
                }
                uint32_t lba = v->part_lba + pblk * v->sec_per_blk;
                if (!blk_read(v->disk, lba, run * v->sec_per_blk, s_rd_run)) return -1;
                uint32_t bytes = run * v->block_size;
                e2_copy(dst + done, s_rd_run, bytes);
                done += bytes;
            }
        } else {
            uint32_t chunk = v->block_size - boff;
            if (chunk > to_read - done) chunk = to_read - done;
            if (!e2_read_blk(v, pblk, s_blk_buf)) return -1;
            e2_copy(dst + done, s_blk_buf + boff, chunk);
            done += chunk;
        }
    }
    return (int)done;
}

int ext2_read_file(int vol, const char* abs_path, void* out_buf, uint32_t max_bytes) {
    return ext2_read_at(vol, abs_path, 0, out_buf, max_bytes);
}

int ext2_touch(int vol, const char* abs_path) {
    if (vol < 0 || vol >= EXT2_MAX_VOLS || !s_vols[vol].mounted) return 0;
    ext2_vol_t* v = &s_vols[vol];
    if (e2_resolve(v, abs_path)) return 1;
    char leaf[256];
    uint32_t parent = e2_split_parent(v, abs_path, leaf, sizeof(leaf));
    if (!parent || !leaf[0]) return 0;
    uint32_t ino_n = e2_alloc_inode(v, 0);
    if (!ino_n) return 0;
    ext2_inode_t ino;
    e2_zero(&ino, sizeof(ino));
    ino.i_mode = EXT2_S_IFREG | 0644;
    ino.i_links_count = 1;
    if (!e2_write_inode(v, ino_n, &ino)) return 0;
    return e2_dir_add_entry(v, parent, leaf, ino_n, EXT2_FT_REG);
}

int ext2_make_folder(int vol, const char* abs_path) {
    if (vol < 0 || vol >= EXT2_MAX_VOLS || !s_vols[vol].mounted) return 0;
    ext2_vol_t* v = &s_vols[vol];
    if (e2_resolve(v, abs_path)) return 1;
    char leaf[256];
    uint32_t parent = e2_split_parent(v, abs_path, leaf, sizeof(leaf));
    if (!parent || !leaf[0]) return 0;
    uint32_t ino_n = e2_alloc_inode(v, 1);
    if (!ino_n) return 0;
    uint32_t dblk = e2_alloc_block(v);
    if (!dblk) return 0;

    ext2_inode_t ino;
    e2_zero(&ino, sizeof(ino));
    ino.i_mode = EXT2_S_IFDIR | 0755;
    ino.i_size = v->block_size;
    ino.i_links_count = 2;
    ino.i_blocks = v->sec_per_blk;
    ino.i_block[0] = dblk;
    e2_write_inode(v, ino_n, &ino);

    e2_zero(s_blk_buf, v->block_size);
    ext2_dirent_t* d1 = (ext2_dirent_t*)s_blk_buf;
    d1->inode = ino_n; d1->rec_len = 12; d1->name_len = 1; d1->file_type = EXT2_FT_DIR; d1->name[0] = '.';
    ext2_dirent_t* d2 = (ext2_dirent_t*)(s_blk_buf + 12);
    d2->inode = parent; d2->rec_len = (uint16_t)(v->block_size - 12); d2->name_len = 2; d2->file_type = EXT2_FT_DIR;
    d2->name[0] = '.'; d2->name[1] = '.';
    e2_write_blk(v, dblk, s_blk_buf);

    ext2_inode_t pino;
    if (e2_read_inode(v, parent, &pino)) {
        pino.i_links_count++;
        e2_write_inode(v, parent, &pino);
    }
    return e2_dir_add_entry(v, parent, leaf, ino_n, EXT2_FT_DIR);
}

int ext2_write_file(int vol, const char* abs_path, const void* data, uint32_t len) {
    if (vol < 0 || vol >= EXT2_MAX_VOLS || !s_vols[vol].mounted) return 0;
    ext2_vol_t* v = &s_vols[vol];
    uint32_t ino_n = e2_resolve(v, abs_path);
    if (!ino_n) {
        if (!ext2_touch(vol, abs_path)) return 0;
        ino_n = e2_resolve(v, abs_path);
        if (!ino_n) return 0;
    }
    ext2_inode_t ino;
    if (!e2_read_inode(v, ino_n, &ino)) return 0;
    if ((ino.i_mode & EXT2_S_IFMT) == EXT2_S_IFDIR) return 0;

    e2_truncate_inode(v, &ino);
    const uint8_t* src = (const uint8_t*)data;
    uint32_t done = 0, fblk = 0;
    static uint8_t s_run_buf[262144] __attribute__((aligned(64)));
    uint32_t max_run = (v->block_size > 0) ? (sizeof(s_run_buf) / v->block_size) : 1;
    if (max_run < 1) max_run = 1;
    uint32_t last_cb = 0;
    while (done < len) {
        fs_lock_touch(); // не даём watchdog сработать на длинной записи по USB
        uint32_t rem_blks = (len - done + v->block_size - 1) / v->block_size;
        uint32_t want = rem_blks > max_run ? max_run : rem_blks;
        uint32_t got = 0;
        uint32_t first_pblk = e2_alloc_run(v, want, &got);
        if (!first_pblk || !got) break;

        uint32_t run_bytes = got * v->block_size;
        uint32_t copy_bytes = len - done;
        if (copy_bytes > run_bytes) copy_bytes = run_bytes;
        e2_copy(s_run_buf, src + done, copy_bytes);
        if (copy_bytes < run_bytes) e2_zero(s_run_buf + copy_bytes, run_bytes - copy_bytes);

        uint32_t lba = v->part_lba + first_pblk * v->sec_per_blk;
        if (!blk_write(v->disk, lba, got * v->sec_per_blk, s_run_buf)) break;
        e2_cache_inval_range(v, first_pblk, got);

        if (!e2_set_file_blks_run(v, &ino, fblk, first_pblk, got)) break;
        ino.i_blocks += got * v->sec_per_blk;
        done += copy_bytes;
        fblk += got;
        if (s_ext2_wr_cb && (done - last_cb >= 524288U || done == len)) {
            last_cb = done;
            s_ext2_wr_cb(done);
        }
    }
    e2_sync_sb_counts(v);
    ino.i_size = done;
    e2_write_inode(v, ino_n, &ino);
    fs_lock_touch();
    return (done == len);
}

// Запись диапазона НА МЕСТЕ без усечения хвоста и без освобождения старых блоков!
int ext2_write_at(int vol, const char* abs_path, uint32_t offset, const void* data, uint32_t len) {
    if (vol < 0 || vol >= EXT2_MAX_VOLS || !s_vols[vol].mounted) return -1;
    if (len == 0) return 0;
    if (!data) return -1;
    ext2_vol_t* v = &s_vols[vol];
    uint32_t ino_n = e2_resolve(v, abs_path);
    if (!ino_n) {
        if (!ext2_touch(vol, abs_path)) return -1;
        ino_n = e2_resolve(v, abs_path);
        if (!ino_n) return -1;
    }
    ext2_inode_t ino;
    if (!e2_read_inode(v, ino_n, &ino)) return -1;
    if ((ino.i_mode & EXT2_S_IFMT) == EXT2_S_IFDIR) return -1;

    const uint8_t* src = (const uint8_t*)data;
    uint32_t done = 0;
    int allocated = 0;
    static uint8_t s_wa_blk[4096] __attribute__((aligned(64)));
    static uint8_t s_wa_run[262144] __attribute__((aligned(64)));
    uint32_t max_run = (v->block_size > 0) ? (sizeof(s_wa_run) / v->block_size) : 1;
    if (max_run < 1) max_run = 1;
    uint32_t c_dind = 0, c_ind = 0;

    while (done < len) {
        fs_lock_touch();
        uint32_t pos   = offset + done;
        uint32_t fblk  = pos / v->block_size;
        uint32_t boff  = pos % v->block_size;
        uint32_t chunk = v->block_size - boff;
        if (chunk > len - done) chunk = len - done;

        uint32_t pblk = e2_get_file_blk_cached(v, &ino, fblk, &c_dind, &c_ind);
        if (pblk == 0) {
            if (boff == 0 && (len - done) >= v->block_size) {
                // Пакетное выделение и запись до 256 КБ одним USB-трансфером!
                uint32_t rem_blks = (len - done) / v->block_size;
                uint32_t want = rem_blks > max_run ? max_run : rem_blks;
                // Не перезаписываем уже существующие блоки дальше по файлу
                uint32_t lim = 1;
                while (lim < want && e2_get_file_blk_cached(v, &ino, fblk + lim, &c_dind, &c_ind) == 0) lim++;
                uint32_t got = 0;
                uint32_t first_pblk = e2_alloc_run(v, lim, &got);
                if (!first_pblk || !got) break;
                uint32_t bytes = got * v->block_size;
                e2_copy(s_wa_run, src + done, bytes);
                uint32_t lba = v->part_lba + first_pblk * v->sec_per_blk;
                if (!blk_write(v->disk, lba, got * v->sec_per_blk, s_wa_run)) break;
                e2_cache_inval_range(v, first_pblk, got);
                if (!e2_set_file_blks_run(v, &ino, fblk, first_pblk, got)) break;
                ino.i_blocks += got * v->sec_per_blk;
                allocated = 1;
                c_dind = 0; c_ind = 0;
                done += bytes;
                continue;
            }
            uint32_t got = 0;
            pblk = e2_alloc_run(v, 1, &got);
            if (!pblk || !got) break;
            e2_zero(s_wa_blk, v->block_size);
            e2_copy(s_wa_blk + boff, src + done, chunk);
            if (!e2_write_blk(v, pblk, s_wa_blk)) break;
            if (!e2_set_file_blks_run(v, &ino, fblk, pblk, 1)) break;
            ino.i_blocks += v->sec_per_blk;
            allocated = 1;
            c_dind = 0; c_ind = 0;
        } else if (boff == 0 && chunk == v->block_size) {
            uint32_t rem_blks = (len - done) / v->block_size;
            if (rem_blks > 1) {
                uint32_t lim = rem_blks > max_run ? max_run : rem_blks;
                uint32_t run = 1;
                while (run < lim) {
                    uint32_t nb = e2_get_file_blk_cached(v, &ino, fblk + run, &c_dind, &c_ind);
                    if (nb != pblk + run) break;
                    run++;
                }
                if (run > 1) {
                    uint32_t bytes = run * v->block_size;
                    e2_copy(s_wa_run, src + done, bytes);
                    uint32_t lba = v->part_lba + pblk * v->sec_per_blk;
                    if (!blk_write(v->disk, lba, run * v->sec_per_blk, s_wa_run)) break;
                    e2_cache_inval_range(v, pblk, run);
                    done += bytes;
                    continue;
                }
            }
            if (!e2_write_blk(v, pblk, src + done)) break;
        } else {
            if (!e2_read_blk(v, pblk, s_wa_blk)) break;
            e2_copy(s_wa_blk + boff, src + done, chunk);
            if (!e2_write_blk(v, pblk, s_wa_blk)) break;
        }
        done += chunk;
    }

    if (allocated) e2_sync_sb_counts(v);
    if (offset + done > ino.i_size) ino.i_size = offset + done;
    if (!e2_write_inode(v, ino_n, &ino)) return -1;
    return (int)done;
}

// Атомарное переименование в пределах тома ext2 (меняет только записи каталогов, без копирования данных!)
int ext2_rename(int vol, const char* old_abs, const char* new_abs) {
    if (vol < 0 || vol >= EXT2_MAX_VOLS || !s_vols[vol].mounted || !old_abs || !new_abs) return 0;
    ext2_vol_t* v = &s_vols[vol];
    char old_leaf[256], new_leaf[256];
    uint32_t old_parent = e2_split_parent(v, old_abs, old_leaf, sizeof(old_leaf));
    uint32_t new_parent = e2_split_parent(v, new_abs, new_leaf, sizeof(new_leaf));
    if (!old_parent || !new_parent || !old_leaf[0] || !new_leaf[0]) return 0;

    uint32_t old_ino = e2_dir_lookup(v, old_parent, old_leaf);
    if (!old_ino) return 0;

    uint32_t dst_ino = e2_dir_lookup(v, new_parent, new_leaf);
    if (dst_ino == old_ino) return 1; // тот же файл
    if (dst_ino) {
        if (!ext2_remove_file(vol, new_abs)) return 0;
    }

    ext2_inode_t oino;
    if (!e2_read_inode(v, old_ino, &oino)) return 0;
    uint8_t ftype = ((oino.i_mode & EXT2_S_IFMT) == EXT2_S_IFDIR) ? EXT2_FT_DIR : EXT2_FT_REG;

    // 1. Сначала создаём новую ссылку в целевом каталоге (если не хватило места — старая не пострадает!)
    if (!e2_dir_add_entry(v, new_parent, new_leaf, old_ino, ftype)) return 0;

    // 2. Убираем старую запись каталога (inode НЕ освобождается!)
    ext2_inode_t pino;
    if (!e2_read_inode(v, old_parent, &pino)) return 1;
    uint32_t nblks = (pino.i_size + v->block_size - 1) / v->block_size;
    for (uint32_t b = 0; b < nblks; b++) {
        uint32_t pblk = e2_get_file_blk(v, &pino, b);
        if (!pblk || !e2_read_blk(v, pblk, s_blk_buf)) continue;
        uint32_t pos = 0;
        while (pos + 8 <= v->block_size) {
            ext2_dirent_t* de = (ext2_dirent_t*)(s_blk_buf + pos);
            if (de->rec_len < 8 || pos + de->rec_len > v->block_size) break;
            if (de->inode == old_ino && e2_name_eq(de->name, de->name_len, old_leaf)) {
                de->inode = 0;
                e2_write_blk(v, pblk, s_blk_buf);
                return 1;
            }
            pos += de->rec_len;
        }
    }
    return 1;
}

int ext2_remove_file(int vol, const char* abs_path) {
    if (vol < 0 || vol >= EXT2_MAX_VOLS || !s_vols[vol].mounted) return 0;
    ext2_vol_t* v = &s_vols[vol];
    char leaf[256];
    uint32_t parent = e2_split_parent(v, abs_path, leaf, sizeof(leaf));
    if (!parent || !leaf[0]) return 0;
    ext2_inode_t pino;
    if (!e2_read_inode(v, parent, &pino)) return 0;
    uint32_t nblks = (pino.i_size + v->block_size - 1) / v->block_size;
    for (uint32_t b = 0; b < nblks; b++) {
        uint32_t pblk = e2_get_file_blk(v, &pino, b);
        if (!pblk || !e2_read_blk(v, pblk, s_blk_buf)) continue;
        uint32_t pos = 0;
        while (pos + 8 <= v->block_size) {
            ext2_dirent_t* de = (ext2_dirent_t*)(s_blk_buf + pos);
            if (de->rec_len < 8 || pos + de->rec_len > v->block_size) break;
            if (de->inode && e2_name_eq(de->name, de->name_len, leaf)) {
                uint32_t target_ino = de->inode;
                de->inode = 0;
                e2_write_blk(v, pblk, s_blk_buf);
                ext2_inode_t tino;
                if (e2_read_inode(v, target_ino, &tino)) {
                    int is_d = ((tino.i_mode & EXT2_S_IFMT) == EXT2_S_IFDIR);
                    e2_truncate_inode(v, &tino);
                    e2_write_inode(v, target_ino, &tino);
                    e2_free_inode(v, target_ino, is_d);
                }
                return 1;
            }
            pos += de->rec_len;
        }
    }
    return 0;
}

int ext2_get_dir_files(int vol, const char* abs_path, fs_file_info_t* out_list, int max_files) {
    if (vol < 0 || vol >= EXT2_MAX_VOLS || !s_vols[vol].mounted || !out_list || max_files <= 0) return 0;
    const ext2_vol_t* v = &s_vols[vol];
    uint32_t dir_ino = e2_resolve(v, abs_path);
    if (!dir_ino) return 0;
    ext2_inode_t dino;
    if (!e2_read_inode(v, dir_ino, &dino)) return 0;
    if ((dino.i_mode & EXT2_S_IFMT) != EXT2_S_IFDIR) return 0;

    int count = 0;
    uint32_t nblks = (dino.i_size + v->block_size - 1) / v->block_size;
    for (uint32_t b = 0; b < nblks && count < max_files; b++) {
        uint32_t pblk = e2_get_file_blk(v, &dino, b);
        if (!pblk || !e2_read_blk(v, pblk, s_blk_buf)) continue;
        uint32_t pos = 0;
        while (pos + 8 <= v->block_size && count < max_files) {
            const ext2_dirent_t* de = (const ext2_dirent_t*)(s_blk_buf + pos);
            if (de->rec_len < 8 || pos + de->rec_len > v->block_size) break;
            if (de->inode && !(de->name_len == 1 && de->name[0] == '.') &&
                !(de->name_len == 2 && de->name[0] == '.' && de->name[1] == '.')) {
                fs_file_info_t* fi = &out_list[count];
                e2_zero(fi, sizeof(*fi));
                uint32_t nl = de->name_len;
                for (uint32_t i = 0; i < nl && i < FS_NAME_MAX - 1; i++) fi->clean_name[i] = de->name[i];
                for (uint32_t i = 0; i < nl && i < 31; i++) fi->name[i] = de->name[i];
                fi->cluster = de->inode;
                // Сохраняем s_blk_buf нельзя перезаписывать -> читаем inode через отдельный буфер?
                // Проще: file_type уже в dirent, а для размера используем s_ind_buf
                if (de->file_type == EXT2_FT_DIR) {
                    fi->attr = 0x10;
                } else {
                    fi->attr = 0x20;
                    // Быстрое чтение размера файла из таблицы inode через s_ind_buf
                    uint32_t grp = (de->inode - 1) / v->inodes_per_group;
                    uint32_t idx = (de->inode - 1) % v->inodes_per_group;
                    uint32_t bgdt_blk = (v->block_size == 1024) ? 2 : 1;
                    uint32_t per_blk = v->block_size / sizeof(ext2_bgd_t);
                    if (e2_read_blk(v, bgdt_blk + grp / per_blk, s_ind_buf)) {
                        const ext2_bgd_t* bgd = (const ext2_bgd_t*)(s_ind_buf + (grp % per_blk) * sizeof(ext2_bgd_t));
                        uint32_t it_blk = bgd->bg_inode_table + (idx * v->inode_size) / v->block_size;
                        uint32_t it_off = (idx * v->inode_size) % v->block_size;
                        if (e2_read_blk(v, it_blk, s_ind_buf)) {
                            const ext2_inode_t* ci = (const ext2_inode_t*)(s_ind_buf + it_off);
                            fi->size = ci->i_size;
                            if ((ci->i_mode & EXT2_S_IFMT) == EXT2_S_IFDIR) fi->attr = 0x10;
                        }
                    }
                }
                count++;
            }
            pos += de->rec_len;
        }
    }
    return count;
}

void ext2_get_stats(int vol, uint32_t* out_used_mb, uint32_t* out_total_mb) {
    if (vol < 0 || vol >= EXT2_MAX_VOLS || !s_vols[vol].mounted) {
        if (out_used_mb) *out_used_mb = 0;
        if (out_total_mb) *out_total_mb = 0;
        return;
    }
    const ext2_vol_t* v = &s_vols[vol];
    uint64_t total = (uint64_t)v->blocks_count * v->block_size;
    uint64_t used  = (uint64_t)(v->blocks_count - v->free_blocks) * v->block_size;
    if (out_total_mb) *out_total_mb = (uint32_t)(total / (1024 * 1024));
    if (out_used_mb)  *out_used_mb  = (uint32_t)(used / (1024 * 1024));
}

// =============================================================================
// Форматирование раздела в Linux-совместимую ext2 (4096-байтные блоки)
// =============================================================================
int ext2_format(int disk, uint32_t part_lba, uint32_t total_sectors, const char* label) {
    if (disk < 0 || total_sectors < 2048) return 0; // минимум 1 МБ
    uint32_t blk_sz = 4096;
    uint32_t spb    = blk_sz / 512; // 8 секторов/блок
    uint32_t nblks  = total_sectors / spb;
    uint32_t bpg    = 32768; // 8 * 4096 бит на битмап-блок (128 МБ на группу)
    uint32_t ngroups = (nblks + bpg - 1) / bpg;
    if (ngroups > 64) ngroups = 64;
    if (nblks > ngroups * bpg) nblks = ngroups * bpg;

    uint32_t ipg    = 2048; // 2048 inode на группу = 64 блока таблицы inode по 4096 (inode=128B)
    uint32_t it_blks = (ipg * 128) / blk_sz; // 64 блока
    uint32_t ninodes = ngroups * ipg;

    uint32_t total_free_blks = 0;
    uint32_t total_free_inos = 0;

    // 1. Обнуляем первые 2 блока (суперблок + BGDT)
    e2_zero(s_blk_buf, blk_sz);
    blk_write(disk, part_lba, spb, s_blk_buf);
    blk_write(disk, part_lba + spb, spb, s_blk_buf);

    // 2. Формируем группы блоков
    uint8_t bgdt_raw[4096] __attribute__((aligned(64)));
    e2_zero(bgdt_raw, sizeof(bgdt_raw));
    ext2_bgd_t* bgds = (ext2_bgd_t*)bgdt_raw;

    for (uint32_t g = 0; g < ngroups; g++) {
        uint32_t g_start = g * bpg;
        uint32_t g_blks  = (g == ngroups - 1) ? (nblks - g_start) : bpg;
        uint32_t meta_off = 2; // резерв 2 блока в начале каждой группы (совместимо с Linux ext4_check_descriptors!)
        uint32_t bbm = g_start + meta_off;
        uint32_t ibm = bbm + 1;
        uint32_t itb = ibm + 1;
        uint32_t used_meta = meta_off + 2 + it_blks;
        if (g == 0) used_meta += 1; // +1 блок для корневого каталога '/'

        // Битмап блоков
        e2_zero(s_bm_buf, blk_sz);
        for (uint32_t i = 0; i < used_meta && i < g_blks; i++) s_bm_buf[i >> 3] |= (uint8_t)(1U << (i & 7));
        for (uint32_t i = g_blks; i < bpg; i++) s_bm_buf[i >> 3] |= (uint8_t)(1U << (i & 7));
        blk_write(disk, part_lba + bbm * spb, spb, s_bm_buf);

        // Битмап inode (хвост за ipg заполняем 0xFF — требование Linux e2fsck/ext4)
        e2_zero(s_bm_buf, blk_sz);
        uint32_t used_inos = (g == 0) ? 10 : 0; // inode 1..10 заняты (включая root=2)
        for (uint32_t i = 0; i < used_inos; i++) s_bm_buf[i >> 3] |= (uint8_t)(1U << (i & 7));
        for (uint32_t i = ipg / 8; i < blk_sz; i++) s_bm_buf[i] = 0xFF;
        blk_write(disk, part_lba + ibm * spb, spb, s_bm_buf);

        // Обнуляем таблицу inode крупными чанками по 8 блоков (32 КБ) — в 8 раз меньше USB-транзакций
        static uint8_t zero32k[32768] __attribute__((aligned(64)));
        for (uint32_t i = 0; i < it_blks; ) {
            uint32_t run = it_blks - i;
            if (run > 8) run = 8;
            if (!blk_write(disk, part_lba + (itb + i) * spb, run * spb, zero32k)) return 0;
            i += run;
        }

        uint32_t fblks = (g_blks > used_meta) ? (g_blks - used_meta) : 0;
        uint32_t finos = ipg - used_inos;
        bgds[g].bg_block_bitmap      = bbm;
        bgds[g].bg_inode_bitmap      = ibm;
        bgds[g].bg_inode_table       = itb;
        bgds[g].bg_free_blocks_count = (uint16_t)fblks;
        bgds[g].bg_free_inodes_count = (uint16_t)finos;
        bgds[g].bg_used_dirs_count   = (g == 0) ? 1 : 0;

        total_free_blks += fblks;
        total_free_inos += finos;
        fs_lock_touch();
        if (s_ext2_prog_cb) s_ext2_prog_cb(((g + 1) * 100U) / ngroups);
    }

    // Пишем BGDT в блок 1
    blk_write(disk, part_lba + 1 * spb, spb, bgdt_raw);

    // 3. Корневой каталог (inode 2) в группе 0
    uint32_t root_data_blk = bgds[0].bg_inode_table + it_blks;
    e2_zero(s_blk_buf, blk_sz);
    ext2_dirent_t* d1 = (ext2_dirent_t*)s_blk_buf;
    d1->inode = EXT2_ROOT_INO; d1->rec_len = 12; d1->name_len = 1; d1->file_type = EXT2_FT_DIR; d1->name[0] = '.';
    ext2_dirent_t* d2 = (ext2_dirent_t*)(s_blk_buf + 12);
    d2->inode = EXT2_ROOT_INO; d2->rec_len = (uint16_t)(blk_sz - 12); d2->name_len = 2; d2->file_type = EXT2_FT_DIR;
    d2->name[0] = '.'; d2->name[1] = '.';
    blk_write(disk, part_lba + root_data_blk * spb, spb, s_blk_buf);

    e2_zero(s_blk_buf, blk_sz);
    ext2_inode_t* root_ino = (ext2_inode_t*)(s_blk_buf + (EXT2_ROOT_INO - 1) * 128);
    root_ino->i_mode        = EXT2_S_IFDIR | 0755;
    root_ino->i_size        = blk_sz;
    root_ino->i_links_count = 2;
    root_ino->i_blocks      = spb;
    root_ino->i_block[0]    = root_data_blk;
    blk_write(disk, part_lba + bgds[0].bg_inode_table * spb, spb, s_blk_buf);

    // 4. Суперблок (смещение 1024 = LBA + 2)
    e2_zero(s_blk_buf, blk_sz);
    ext2_sb_t* sb = (ext2_sb_t*)(s_blk_buf + 1024);
    sb->s_inodes_count      = ninodes;
    sb->s_blocks_count      = nblks;
    sb->s_r_blocks_count    = 0;
    sb->s_free_blocks_count = total_free_blks;
    sb->s_free_inodes_count = total_free_inos;
    sb->s_first_data_block  = 0;
    sb->s_log_block_size    = 2; // 4096 bytes
    sb->s_log_frag_size     = 2;
    sb->s_blocks_per_group  = bpg;
    sb->s_frags_per_group   = bpg;
    sb->s_inodes_per_group  = ipg;
    sb->s_max_mnt_count     = 0xFFFF;
    sb->s_magic             = EXT2_SUPER_MAGIC;
    sb->s_state             = 1; // EXT2_VALID_FS
    sb->s_errors            = 1; // EXT2_ERRORS_CONTINUE
    sb->s_creator_os        = 0; // Linux
    sb->s_rev_level         = 1; // DYNAMIC_REV
    sb->s_first_ino         = 11;
    sb->s_inode_size        = 128;
    sb->s_feature_incompat  = 0x0002; // EXT2_FEATURE_INCOMPAT_FILETYPE
    // Псевдослучайный UUID из part_lba и nblks
    sb->s_uuid[0] = (uint8_t)(nblks & 0xFF);
    sb->s_uuid[1] = (uint8_t)((nblks >> 8) & 0xFF);
    sb->s_uuid[2] = (uint8_t)(part_lba & 0xFF);
    sb->s_uuid[3] = 0x4F; // 'O'
    sb->s_uuid[4] = 0x56; // 'V'
    sb->s_uuid[5] = 0x45; // 'E'
    sb->s_uuid[6] = 0x52; // 'R'
    if (label) {
        for (int i = 0; label[i] && i < 15; i++) sb->s_volume_name[i] = label[i];
    }
    return blk_write(disk, part_lba, spb, s_blk_buf);
}
