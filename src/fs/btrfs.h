#ifndef BTRFS_H
#define BTRFS_H

#include <stdint.h>
#include "fs.h"

#define BTRFS_MAX_VOLS 4
#define BTRFS_MAGIC    0x4D5F53665248425FULL // "_BHRfS_M"

// Проверка: лежит ли на (disk, part_lba) файловая система Btrfs (суперблок на 64 КБ)
int      btrfs_probe(int disk, uint32_t part_lba);

// Монтирование / размонтирование
int      btrfs_mount_vol(int vol, int disk, uint32_t part_lba);
void     btrfs_unmount_vol(int vol);
void     btrfs_detach_disk(int vol);
int      btrfs_is_mounted(int vol);
void     btrfs_vol_label(int vol, char* out, int max);
uint32_t btrfs_vol_serial(int vol);

// Файловые операции
int      btrfs_file_exists(int vol, const char* abs_path);
int      btrfs_dir_exists(int vol, const char* abs_path);
uint32_t btrfs_file_size(int vol, const char* abs_path);
int      btrfs_read_file(int vol, const char* abs_path, void* out_buf, uint32_t max_bytes);
int      btrfs_read_at(int vol, const char* abs_path, uint32_t offset, void* out_buf, uint32_t max_bytes);
int      btrfs_write_file(int vol, const char* abs_path, const void* data, uint32_t len);
int      btrfs_touch(int vol, const char* abs_path);
int      btrfs_make_folder(int vol, const char* abs_path);
int      btrfs_remove_file(int vol, const char* abs_path);
int      btrfs_get_dir_files(int vol, const char* abs_path, fs_file_info_t* out_list, int max_files);
void     btrfs_get_stats(int vol, uint32_t* out_used_mb, uint32_t* out_total_mb);

// Форматирование раздела в Btrfs (суперблок с CRC32C, Chunk/Root/FS B-деревья)
int      btrfs_format(int disk, uint32_t part_lba, uint32_t total_sectors, const char* label);
void     btrfs_set_write_progress_cb(void (*cb)(uint32_t done_bytes));

#endif
