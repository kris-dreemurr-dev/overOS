#ifndef DRIVER_API_H
#define DRIVER_API_H

#include <stdint.h>

#define SYS_MAGIC_0 'D'
#define SYS_MAGIC_1 'S'
#define SYS_MAGIC_2 'Y'
#define SYS_MAGIC_3 'S'

#define SYS_LOAD_BASE 0x02000000   /* устарело: модули больше не привязаны к адресу */

/* sys_header_t.flags */
#define SYS_FLAG_RESIDENT 0x00000001  /* драйвер: после driver_entry остаётся в памяти */

typedef struct devos_api devos_api_t;
typedef int (*driver_entry_t)(const devos_api_t* api);

// Унифицированная структура информации о файле с поддержкой длинных имен
// Раскладка — как fs_file_info_t ядра (fs/fs.h); раньше здесь было name[64],
// и модуль читал поля со сдвигом
typedef struct {
    char name[32];
    uint8_t attr;
    uint32_t size;
    uint32_t cluster;
    char clean_name[256];
} __attribute__((packed)) fs_file_info_api_t;

typedef struct {
    const char* name;
    uint32_t addr;
} ksym_api_t;

struct devos_api {
    // Вывод текста и графика
    void (*kputs)(const char* str, uint32_t color);
    void (*kputc)(char c, uint32_t color);
    void (*kputs_at)(int x, int y, const char* str, uint32_t color);
    void (*draw_char)(int start_x, int start_y, char c, uint32_t color);
    void (*itoa)(int n, char* str);
    void (*clear_screen)(uint32_t color);
    void (*put_pixel)(int x, int y, uint32_t color);
    uint32_t (*get_back_pixel)(int x, int y);
    void (*flush_buffer)(void);
    void (*sleep_ms)(uint32_t ms);

    // Управление состоянием экрана и консоли
    void (*console_save_state)(void);
    void (*console_restore_state)(void);

    // Порты ввода-вывода
    uint8_t (*inb)(uint16_t port);
    void (*outb)(uint16_t port, uint8_t val);

    // Ввод строк
    int (*readline)(char* buf, int max);

    // Мышь PS/2
    void (*init_ps2_mouse)(void);
    void (*update_mouse_state)(void);
    int (*get_mouse_x)(void);
    int (*get_mouse_y)(void);
    int (*get_mouse_btn)(void);

    // Интеграция с шеллом ядра
    void (*set_term_hook)(void (*hook)(const char* text));
    void (*exec_cmd)(const char* cmd);

    // Параметры экрана и фреймбуфер
    uint16_t screen_width;
    uint16_t screen_height;
    uint16_t screen_pitch;
    volatile uint32_t* lfb;

    // Интерфейс файловой системы fs (полноценная поддержка LFN)
    int (*fs_is_mounted)(void);
    int (*fs_mount)(int partition_lba);
    void (*fs_go_root)(void);
    int (*fs_change_dir)(const char* filename);
    int (*fs_make_folder)(const char* filename);
    int (*fs_read_file)(const char* filename, void* buffer, uint32_t max_bytes);
    int (*fs_write_file)(const char* filename, const void* data, uint32_t size);
    int (*fs_get_dir_files)(void* out_files, int max_files);

    // Таблица экспортируемых символов ядра для JIT
    const ksym_api_t* kernel_symbols;
    char* current_path;

    // Единый вход клавиатуры для модулей
    int (*kbd_poll)(uint8_t* scancode);

    // === Расширение API v2 для загружаемых драйверов (.DRV / drvman) ===
    uint16_t (*inw)(uint16_t port);
    void     (*outw)(uint16_t port, uint16_t val);
    uint32_t (*inl)(uint16_t port);
    void     (*outl)(uint16_t port, uint32_t val);

    uint32_t (*pci_config_read)(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset);
    void     (*pci_config_write)(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset, uint32_t val);
    int      (*pci_find_by_class)(uint8_t base_class, uint8_t subclass, void* out_dev);
    void     (*pci_enable_bus_master)(const void* dev);

    volatile uint32_t* timer_ticks_ptr;
    void     (*sched_yield)(void);

    void     (*fs_lock)(void);
    void     (*fs_unlock)(void);
    int      (*fs_list_dir_abs)(const char* path, void* out_files, int max_files);
    int      (*fs_remove_file)(const char* path);

    void*    (*pmm_alloc_pages)(uint64_t count);
    void     (*pmm_free_page)(void* phys);

    // Регистрация коллбэков драйвера в менеджере драйверов (drvman)
    void     (*drv_register_hooks)(const char* name,
                                   void (*poll_fn)(void),
                                   void (*stop_fn)(void),
                                   int  (*status_fn)(char* out, int max));
    void     (*drv_set_net_status)(int up, uint32_t ip, uint32_t gw, const uint8_t* mac);
    int      (*drv_request_reload)(const char* name);

    // Интерфейс Intel HDA для /drivers/audio.drv (фоновый jack-poll и горячий рестарт)
    int      (*hda_init)(void);
    void     (*hda_stop)(void);
    int      (*hda_get_status)(void);
    int      (*hda_jack_poll)(void);
    int      (*hda_get_volume)(void);
    int      (*hda_get_target)(void);
    int      (*hda_headphones_plugged)(void);

    // Регистрация Ring-3 UDP-сокетов из /drivers/net.drv (сисколл 156)
    void     (*drv_register_udp)(int64_t (*udp_fn)(uint64_t op, uint64_t arg1, uint64_t arg2));
};

typedef struct {
    char           magic[4];
    driver_entry_t entry_point;
    uint32_t       required_api_ver;
    char           driver_name[16];
    uint32_t       flags;
} __attribute__((packed)) sys_header_t;

#endif