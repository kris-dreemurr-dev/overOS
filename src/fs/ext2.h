#ifndef EXT2_H
#define EXT2_H

#include <stdint.h>
#include "fs.h"

#define EXT2_MAX_VOLS 4
#define EXT2_SUPER_MAGIC 0xEF53

// Проверка: лежит ли на (disk, part_lba) файловая система ext2
int      ext2_probe(int disk, uint32_t part_lba);

// Монтирование / размонтирование тома
int      ext2_mount_vol(int vol, int disk, uint32_t part_lba);
void     ext2_unmount_vol(int vol);
void     ext2_detach_disk(int vol);
int      ext2_is_mounted(int vol);
void     ext2_vol_label(int vol, char* out, int max);
uint32_t ext2_vol_serial(int vol);

// Файловые операции по абсолютному пути внутри тома
int      ext2_file_exists(int vol, const char* abs_path);
int      ext2_dir_exists(int vol, const char* abs_path);
uint32_t ext2_file_size(int vol, const char* abs_path);
int      ext2_read_file(int vol, const char* abs_path, void* out_buf, uint32_t max_bytes);
int      ext2_read_at(int vol, const char* abs_path, uint32_t offset, void* out_buf, uint32_t max_bytes);
int      ext2_write_file(int vol, const char* abs_path, const void* data, uint32_t len);
int      ext2_write_at(int vol, const char* abs_path, uint32_t offset, const void* data, uint32_t len);
int      ext2_rename(int vol, const char* old_abs, const char* new_abs);
int      ext2_touch(int vol, const char* abs_path);
int      ext2_make_folder(int vol, const char* abs_path);
int      ext2_remove_file(int vol, const char* abs_path);
int      ext2_get_dir_files(int vol, const char* abs_path, fs_file_info_t* out_list, int max_files);
void     ext2_get_stats(int vol, uint32_t* out_used_mb, uint32_t* out_total_mb);

// Форматирование раздела в Linux-совместимую ext2 (блоки 4096 байт)
int      ext2_format(int disk, uint32_t part_lba, uint32_t total_sectors, const char* label);
void     ext2_set_progress_cb(void (*cb)(uint32_t pct));
void     ext2_set_write_progress_cb(void (*cb)(uint32_t done_bytes));

#endif
