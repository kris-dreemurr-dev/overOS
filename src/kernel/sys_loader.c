#include "users.h"
#include "sys_loader.h"
#include "../drivers/api.h"
#include "../fs/fs.h"
#include "sched.h"
#include "tty.h" // Подключаем заголовки TTY
#include "../memory/pmm.h"
#include "../memory/vmm.h"   // PHYS_TO_VIRT

extern void kputs(const char* str, uint32_t color);
extern void kputc(char c, uint32_t color);
extern void kputs_at(int x, int y, const char* str, uint32_t color);
extern void draw_char(int start_x, int start_y, char c, uint32_t color);
extern void itoa(int n, char* str);
extern void clear_screen(uint32_t color);
extern void put_pixel(int x, int y, uint32_t color);
extern uint32_t get_back_pixel(int x, int y);
extern void flush_buffer(void);
extern void sleep_ms(uint32_t ms);
extern void sched_sleep_ms(uint32_t ms);
extern uint8_t inb(uint16_t port);
extern void outb(uint16_t port, uint8_t val);
extern uint16_t inw(uint16_t port);
extern void outw(uint16_t port, uint16_t val);
extern uint32_t inl(uint16_t port);
extern void outl(uint16_t port, uint32_t val);
extern volatile uint32_t timer_ticks;
extern void fs_lock(void);
extern void fs_unlock(void);
#include "../drivers/pci.h"
#include "../drivers/hda.h"
extern uint16_t screen_width;
extern uint16_t screen_height;
extern uint16_t screen_pitch;
extern volatile uint32_t* lfb;

extern void console_save_state(void);
extern void console_restore_state(void);

extern void init_ps2_mouse(void);
extern void update_mouse_state(void);
extern void mouse_feed_byte(uint8_t byte);
extern int get_mouse_x(void);
extern int get_mouse_y(void);
extern int get_mouse_btn(void);

extern void set_term_hook(void (*hook)(const char* text));
extern void sys_exec_cmd(const char* cmd);

extern const ksym_api_t auto_ksyms[];

static const char scancode_ascii[128] = {
    0,    27,  '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', '\b',
    '\t', 'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', '\n',
    0,    'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`',
    0,    '\\', 'z', 'x', 'c', 'v', 'b', 'n', 'm', ',', '.', '/', 0,
    '*',  0,   ' ',  0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
    0,    0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0
};

static int g_module_tty = -1;

extern int tty_check_hotkey(uint8_t scancode);

static int sys_readline(char* buf, int max_len) {
    int idx = 0;
    while (idx < max_len - 1) {
        // Ожидаем байт в контроллере клавиатуры без вызова чужих обработчиков команд
        while (!(inb(0x64) & 1) ||
               (g_module_tty >= 0 && tty_get_active_id() != g_module_tty)) {
            sched_yield();
            __asm__ volatile("pause");
        }

        uint8_t status = inb(0x64);
        if (status & 0x20) {
            inb(0x60); // Пропускаем пакеты мыши
            continue;
        }

        uint8_t sc = inb(0x60);

        // Alt+F1 / Alt+F2 работают всегда
        if (tty_check_hotkey(sc)) {
            continue;
        }

        // Модуль принадлежит своему TTY: с чужого ввод не принимаем
        if (g_module_tty >= 0 && tty_get_active_id() != g_module_tty) {
            continue;
        }

        if (sc & 0x80) continue;

        // Безопасный перехват горячих клавиш TTY (Alt+F1 / Alt+F2)
        if (tty_check_hotkey(sc)) {
            continue; 
        }

        if (sc & 0x80) continue; // Игнорируем отпускание клавиш

        char c = (sc < 128) ? scancode_ascii[sc] : 0;
        if (!c) continue;

        if (c == '\n') {
            kputc('\n', 0xFFFFFF);
            flush_buffer();
            break;
        }

        if (c == '\b') {
            if (idx > 0) {
                idx--;
                kputc('\b', 0xFFFFFF);
                flush_buffer();
            }
            continue;
        }

        buf[idx++] = c;
        kputc(c, 0xFFFFFF);
        flush_buffer();
    }
    buf[idx] = '\0';
    return idx;
}

// ============================================================================
// Загрузка перемещаемых модулей (.SYS формата SREL, см. tools/elf2sys.py)
// ============================================================================
#define SYS_MAX_MEM     (4u * 1024 * 1024)   // потолок: образ + .bss одного модуля
#define SYS_PHYS_LIMIT  0x100000000ULL       // 4 ГБ: прямое окно ядра покрывает всю физпамять

typedef struct __attribute__((packed)) {
    char     magic[4];      // "SREL"
    uint32_t image_size;    // байт образа в файле (без .bss)
    uint32_t mem_size;      // образ + .bss
    uint32_t reloc_off;     // смещение таблицы релокаций в файле
    uint32_t reloc_count;   // число uint32-смещений 64-битных ячеек
} sys_trailer_t;

typedef uint64_t __attribute__((aligned(1))) u64_unaligned;

// Единственный читатель клавиатуры для модулей.
// Байты мыши уходят обработчику мыши, Alt+F1/F2 обрабатываются ядром,
// чужому TTY порт не отдаём.
// Единственный читатель порта 0x60/0x64 на всю систему — ps2_hw_service()
// (keyboard.c), вызывается безусловно из простоя kernel_main. Он уже отфильтровал
// Alt+F1/F2, Ctrl+C и байты мыши и разложил остальное по очередям TTY — модулю
// остаётся только прочитать свою очередь.
static int sys_kbd_poll(uint8_t* out) {
    int tty_id = (g_module_tty >= 0) ? g_module_tty : tty_get_active_id();
    if (g_module_tty >= 0 && tty_get_active_id() != g_module_tty)
        return 0;                                  // не наш TTY сейчас активен

    return tty_kbd_pop(tty_id, out);
}

// Общий api: живёт вечно (резидентные драйверы хранят на него указатель)
static devos_api_t g_kernel_api;

// API модулей: каталог текущей папки. Раньше сюда подставлялся сам
// fs_get_dir_files(path, out, max) приведением типа, и буфер модуля уходил
// в ядро как путь
static int api_get_dir_files(void* out, int max) {
    return fs_get_dir_files(0, (fs_file_info_t*)out, max);
}

// ============================================================================
// Менеджер драйверов (drvman) — загрузка, выгрузка, горячий reload .drv
// ============================================================================
#define DRV_MAX_SLOTS 16

typedef struct {
    int            active;
    char           name[24];
    char           path[96];
    uint64_t       phys;
    uint32_t       pages;
    void         (*poll_fn)(void);
    void         (*stop_fn)(void);
    int          (*status_fn)(char* out, int max);
} drv_slot_t;

static drv_slot_t g_drvs[DRV_MAX_SLOTS];
static int        g_loading_slot = -1;
static int        g_drv_thread_started = 0;
static volatile int g_poll_in_progress = 0;
static char       g_pending_reload[24] = {0};

// Статус сети от net.drv (для панели задач Desktop и syscall 60)
static volatile int      g_drv_net_up = 0;
static volatile uint32_t g_drv_net_ip = 0;
static volatile uint32_t g_drv_net_gw = 0;
static uint8_t           g_drv_net_mac[6] = {0};

static int drv_streq(const char* a, const char* b) {
    if (!a || !b) return 0;
    while (*a && *b && *a == *b) { a++; b++; }
    return (*a == '\0' && *b == '\0');
}

static void drv_strlcpy(char* dst, const char* src, int cap) {
    if (!dst || cap <= 0) return;
    int i = 0;
    if (src) {
        while (src[i] && i < cap - 1) { dst[i] = src[i]; i++; }
    }
    dst[i] = '\0';
}

static void drv_append(char* out, int max, int* pos, const char* s) {
    if (!out || !s || !pos) return;
    while (*s && *pos < max - 1) out[(*pos)++] = *s++;
    out[*pos] = '\0';
}

static int api_list_dir_abs(const char* path, void* out, int max) {
    return fs_get_dir_files(path, (fs_file_info_t*)out, max);
}

static int api_pci_find_by_class(uint8_t base_class, uint8_t subclass, void* out_dev) {
    return pci_find_by_class(base_class, subclass, (pci_device_t*)out_dev);
}

static void api_pci_enable_bus_master(const void* dev) {
    pci_enable_bus_master((const pci_device_t*)dev);
}

static int64_t (*g_drv_udp_fn)(uint64_t op, uint64_t arg1, uint64_t arg2) = 0;

static void api_drv_register_udp(int64_t (*udp_fn)(uint64_t op, uint64_t arg1, uint64_t arg2)) {
    g_drv_udp_fn = udp_fn;
}

int64_t drv_udp_call(uint64_t op, uint64_t arg1, uint64_t arg2) {
    int64_t (*fn)(uint64_t, uint64_t, uint64_t) = g_drv_udp_fn;
    if (!fn) return -1;
    return fn(op, arg1, arg2);
}

static void api_drv_register_hooks(const char* name,
                                   void (*poll_fn)(void),
                                   void (*stop_fn)(void),
                                   int  (*status_fn)(char* out, int max)) {
    int idx = g_loading_slot;
    if (idx < 0 || idx >= DRV_MAX_SLOTS) return;
    if (name && name[0]) drv_strlcpy(g_drvs[idx].name, name, sizeof(g_drvs[idx].name));
    g_drvs[idx].stop_fn   = stop_fn;
    g_drvs[idx].status_fn = status_fn;
    __asm__ volatile("" ::: "memory");
    g_drvs[idx].poll_fn   = poll_fn;
}

static void api_drv_set_net_status(int up, uint32_t ip, uint32_t gw, const uint8_t* mac) {
    g_drv_net_up = up;
    g_drv_net_ip = ip;
    g_drv_net_gw = gw;
    if (mac) {
        for (int i = 0; i < 6; i++) g_drv_net_mac[i] = mac[i];
    }
}

static int api_drv_request_reload(const char* name) {
    if (!name || !name[0]) return -1;
    drv_strlcpy(g_pending_reload, name, sizeof(g_pending_reload));
    return 0;
}

extern int net_builtin_get_info(void* out_buf);

int drvman_get_net_info(void* out_buf) {
    if (!out_buf) return -1;
    if (!g_drv_net_up) return net_builtin_get_info(out_buf);
    typedef struct {
        uint32_t state;
        uint32_t ip;
        uint32_t gateway_ip;
        uint16_t link_speed;
    } __attribute__((packed)) k_net_info_t;
    k_net_info_t* info = (k_net_info_t*)out_buf;
    info->state      = (g_drv_net_up == 2) ? 2 : 1;
    info->ip         = g_drv_net_ip;
    info->gateway_ip = g_drv_net_gw;
    info->link_speed = 1000;
    return 0;
}

static void sys_api_fill(void) {
    devos_api_t* a = &g_kernel_api;
    a->kputs = kputs;               a->kputc = kputc;
    a->kputs_at = kputs_at;         a->draw_char = draw_char;
    a->itoa = itoa;                 a->clear_screen = clear_screen;
    a->put_pixel = put_pixel;       a->get_back_pixel = get_back_pixel;
    a->flush_buffer = flush_buffer; a->sleep_ms = sleep_ms;
    a->console_save_state = console_save_state;
    a->console_restore_state = console_restore_state;
    a->inb = inb;                   a->outb = outb;
    a->readline = sys_readline;
    a->init_ps2_mouse = init_ps2_mouse;
    a->update_mouse_state = update_mouse_state;
    a->get_mouse_x = get_mouse_x;   a->get_mouse_y = get_mouse_y;
    a->get_mouse_btn = get_mouse_btn;
    a->set_term_hook = set_term_hook;
    a->exec_cmd = sys_exec_cmd;
    a->screen_width = screen_width; a->screen_height = screen_height;
    a->screen_pitch = screen_pitch; a->lfb = lfb;
    a->fs_is_mounted = fs_is_mounted;
    a->fs_mount = fs_mount;
    a->fs_go_root = fs_go_root;
    a->fs_change_dir = fs_change_dir;
    a->fs_make_folder = fs_make_folder;
    a->fs_read_file = fs_read_file;
    a->fs_write_file = fs_write_file;
    a->fs_get_dir_files = api_get_dir_files;
    a->kernel_symbols = auto_ksyms;
    a->current_path = tty_cwd();   // путь TTY, в котором модуль запускают
    a->kbd_poll = sys_kbd_poll;

    // API v2 для .drv драйверов
    a->inw = inw;                   a->outw = outw;
    a->inl = inl;                   a->outl = outl;
    a->pci_config_read       = pci_config_read;
    a->pci_config_write      = pci_config_write;
    a->pci_find_by_class     = api_pci_find_by_class;
    a->pci_enable_bus_master = api_pci_enable_bus_master;
    a->timer_ticks_ptr       = &timer_ticks;
    a->sched_yield           = sched_yield;
    a->fs_lock               = fs_lock;
    a->fs_unlock             = fs_unlock;
    a->fs_list_dir_abs       = api_list_dir_abs;
    a->fs_remove_file        = fs_remove_file;
    a->pmm_alloc_pages       = pmm_alloc_pages;
    a->pmm_free_page         = pmm_free_page;
    a->drv_register_hooks    = api_drv_register_hooks;
    a->drv_set_net_status    = api_drv_set_net_status;
    a->drv_request_reload    = api_drv_request_reload;
    a->drv_register_udp      = api_drv_register_udp;
    a->hda_init              = hda_init;
    a->hda_stop              = hda_stop;
    a->hda_get_status        = hda_get_status;
    a->hda_jack_poll         = hda_jack_poll;
    a->hda_get_volume        = hda_get_volume;
    a->hda_get_target        = hda_get_target;
    a->hda_headphones_plugged = hda_headphones_plugged;
}

// fs_* общие с sys_open/sys_read/sys_write/prog_loader/tty_switch: один замок на всех
extern void fs_lock(void);
extern void fs_unlock(void);
static void sys_load_lock(void)   { fs_lock(); }
static void sys_load_unlock(void) { fs_unlock(); }

static void sys_free_pages(uint64_t phys, uint32_t first_page, uint32_t end_page) {
    for (uint32_t i = first_page; i < end_page; i++)
        pmm_free_page((void*)(phys + (uint64_t)i * PAGE_SIZE));
}

static int sys_load_fail(uint64_t phys, const char* msg) {
    sys_free_pages(phys, 0, SYS_MAX_MEM / PAGE_SIZE);
    kputs(msg, 0xFF5555);
    return 0;
}

int sys_load_module(const char* filename, const char* args) {
    // Модуль .SYS исполняется в Ring 0 — это полный доступ к машине, только для root
    if (cred_uid() != UID_ROOT) {
        kputs("[-] Permission denied: kernel modules (.sys) require root. Use su.\n", 0xFF5555);
        return -1;
    }

    // 1. Временно берём максимум непрерывной физической памяти и читаем файл прямо в неё
    const uint32_t max_pages = SYS_MAX_MEM / PAGE_SIZE;

    sys_load_lock();
    uint64_t phys = (uint64_t)pmm_alloc_pages(max_pages);
    if (!phys) {
        sys_load_unlock();
        kputs("[-] Module error: out of physical memory\n", 0xFF5555);
        return 0;
    }
    if (phys + SYS_MAX_MEM > SYS_PHYS_LIMIT) {   // модули грузим в нижнюю память
        sys_load_unlock();
        return sys_load_fail(phys, "[-] Module error: memory above 512 MB is not mapped\n");
    }

    uint8_t* base = (uint8_t*)PHYS_TO_VIRT(phys);
    int bytes = fs_read_file(filename, base, SYS_MAX_MEM);
    sys_load_unlock();

    if (bytes <= 0) {
        kputs("[-] fs read error: file not found [", 0xFF5555);
        kputs(filename, 0xFFFF55);
        kputs("]\n", 0xFF5555);
        sys_free_pages(phys, 0, max_pages);
        return 0;
    }

    // 2. Трейлер и проверка формата
    if (bytes < (int)(sizeof(sys_header_t) + sizeof(sys_trailer_t)))
        return sys_load_fail(phys, "[-] Module error: file too small\n");

    const sys_trailer_t* t = (const sys_trailer_t*)(base + bytes - sizeof(sys_trailer_t));
    if (t->magic[0] != 'S' || t->magic[1] != 'R' || t->magic[2] != 'E' || t->magic[3] != 'L')
        return sys_load_fail(phys, "[-] Module error: no SREL trailer (rebuild the module with elf2sys.py)\n");

    // Копируем поля: при обнулении .bss трейлер и таблица могут быть затёрты
    uint32_t image_size = t->image_size, mem_size = t->mem_size;
    uint32_t reloc_off  = t->reloc_off,  reloc_cnt = t->reloc_count;
    uint32_t data_end   = (uint32_t)bytes - (uint32_t)sizeof(sys_trailer_t);

    if (image_size < sizeof(sys_header_t) || image_size > data_end ||
        mem_size < image_size || mem_size > SYS_MAX_MEM ||
        reloc_off < image_size || (uint64_t)reloc_off + (uint64_t)reloc_cnt * 4 > data_end)
        return sys_load_fail(phys, "[-] Module error: corrupt SREL trailer\n");

    // 3. Релокации: к каждой 64-битной ячейке прибавляем реальный адрес загрузки
    const uint32_t* rel = (const uint32_t*)(base + reloc_off);
    for (uint32_t i = 0; i < reloc_cnt; i++) {
        uint32_t off = rel[i];
        if ((uint64_t)off + 8 > image_size)
            return sys_load_fail(phys, "[-] Module error: bad relocation\n");
        *(u64_unaligned*)(base + off) += (uint64_t)base;
    }

    // 4. Зануляем .bss (после релокаций: таблица лежит в этой же области)
    for (uint32_t i = image_size; i < mem_size; i++) base[i] = 0;

    // 5. Оставляем только нужные страницы
    uint32_t need_pages = (mem_size + PAGE_SIZE - 1) / PAGE_SIZE;
    sys_free_pages(phys, need_pages, max_pages);

    sys_header_t* hdr = (sys_header_t*)base;
    if (hdr->magic[0] != SYS_MAGIC_0 || hdr->magic[1] != SYS_MAGIC_1 ||
        hdr->magic[2] != SYS_MAGIC_2 || hdr->magic[3] != SYS_MAGIC_3) {
        kputs("[-] Module magic mismatch! Read: ", 0xFF5555);
        for (int i = 0; i < 4; i++) kputc(hdr->magic[i], 0xFFFF55);
        kputs("\n", 0xFFFFFF);
        sys_free_pages(phys, 0, need_pages);
        return 0;
    }

    uint64_t entry = (uint64_t)hdr->entry_point;   // после релокации — абсолютный
    if (entry < (uint64_t)base || entry >= (uint64_t)base + image_size) {
        kputs("[-] Module error: entry point out of bounds!\n", 0xFF5555);
        sys_free_pages(phys, 0, need_pages);
        return 0;
    }

    // 6. Запуск
    sys_api_fill();

    int prev_tty = g_module_tty;
    g_module_tty = tty_get_active_id();

    int status = ((int (*)(const devos_api_t*, const char*))entry)(&g_kernel_api, args ? args : "");
    (void)status;

    g_module_tty = prev_tty;

    // 7. Приложение уходит — память возвращаем. Резидентный драйвер остаётся навсегда.
    if (!(hdr->flags & SYS_FLAG_RESIDENT))
        sys_free_pages(phys, 0, need_pages);

    return 1;
}

// ============================================================================
// Менеджер драйверов (.drv) — реализация load / unload / reload / poll thread
// ============================================================================

static void drv_poll_thread(void) {
    while (1) {
        // Отложенная перезагрузка (например, по удалённой команде из самого net.drv)
        if (g_pending_reload[0]) {
            char name_copy[24];
            drv_strlcpy(name_copy, g_pending_reload, sizeof(name_copy));
            g_pending_reload[0] = '\0';
            sleep_ms(50); // даём драйверу доотправить ACK-пакет
            drvman_reload(name_copy);
        }

        g_poll_in_progress = 1;
        for (int i = 0; i < DRV_MAX_SLOTS; i++) {
            void (*fn)(void) = g_drvs[i].poll_fn;
            if (g_drvs[i].active && fn) {
                fn();
            }
        }
        g_poll_in_progress = 0;
        sched_sleep_ms(2);
    }
}

void drvman_start(void) {
    if (g_drv_thread_started) return;
    g_drv_thread_started = 1;
    task_create_kernel(drv_poll_thread, "drvman");
}

static int drvman_find_slot(const char* name_or_path) {
    for (int i = 0; i < DRV_MAX_SLOTS; i++) {
        if (!g_drvs[i].active) continue;
        if (drv_streq(g_drvs[i].name, name_or_path) || drv_streq(g_drvs[i].path, name_or_path))
            return i;
    }
    return -1;
}

int drvman_unload(const char* name) {
    int idx = drvman_find_slot(name);
    if (idx < 0) return -1;

    // 1. Сначала убираем poll_fn и ждём окончания текущего тика drv_poll_thread
    g_drvs[idx].poll_fn = 0;
    __asm__ volatile("" ::: "memory");
    for (int w = 0; w < 50 && g_poll_in_progress; w++) sleep_ms(1);
    sleep_ms(5);

    // 2. Зовём stop_fn драйвера (выключение DMA / сетевухи)
    if (g_drvs[idx].stop_fn) {
        g_drvs[idx].stop_fn();
    }

    // 3. Освобождаем страницы модуля
    uint64_t phys  = g_drvs[idx].phys;
    uint32_t pages = g_drvs[idx].pages;
    g_drvs[idx].active    = 0;
    g_drvs[idx].stop_fn   = 0;
    g_drvs[idx].status_fn = 0;
    g_drvs[idx].phys      = 0;
    g_drvs[idx].pages     = 0;
    g_drvs[idx].name[0]   = '\0';
    g_drvs[idx].path[0]   = '\0';

    if (phys && pages) {
        sys_free_pages(phys, 0, pages);
    }
    return 0;
}

int drvman_load(const char* path) {
    if (!path || !path[0]) return -1;

    int slot = -1;
    for (int i = 0; i < DRV_MAX_SLOTS; i++) {
        if (!g_drvs[i].active) { slot = i; break; }
    }
    if (slot < 0) return -2;

    const uint32_t max_pages = SYS_MAX_MEM / PAGE_SIZE;
    sys_load_lock();
    uint64_t phys = (uint64_t)pmm_alloc_pages(max_pages);
    if (!phys || phys + SYS_MAX_MEM > SYS_PHYS_LIMIT) {
        if (phys) sys_free_pages(phys, 0, max_pages);
        sys_load_unlock();
        return -3;
    }

    uint8_t* base = (uint8_t*)PHYS_TO_VIRT(phys);
    int bytes = fs_read_file(path, base, SYS_MAX_MEM);
    sys_load_unlock();

    if (bytes <= (int)(sizeof(sys_header_t) + sizeof(sys_trailer_t))) {
        sys_free_pages(phys, 0, max_pages);
        return -4;
    }

    const sys_trailer_t* t = (const sys_trailer_t*)(base + bytes - sizeof(sys_trailer_t));
    if (t->magic[0] != 'S' || t->magic[1] != 'R' || t->magic[2] != 'E' || t->magic[3] != 'L') {
        sys_free_pages(phys, 0, max_pages);
        return -5;
    }

    uint32_t image_size = t->image_size, mem_size = t->mem_size;
    uint32_t reloc_off  = t->reloc_off,  reloc_cnt = t->reloc_count;
    uint32_t data_end   = (uint32_t)bytes - (uint32_t)sizeof(sys_trailer_t);

    if (image_size < sizeof(sys_header_t) || image_size > data_end ||
        mem_size < image_size || mem_size > SYS_MAX_MEM ||
        reloc_off < image_size || (uint64_t)reloc_off + (uint64_t)reloc_cnt * 4 > data_end) {
        sys_free_pages(phys, 0, max_pages);
        return -6;
    }

    const uint32_t* rel = (const uint32_t*)(base + reloc_off);
    for (uint32_t i = 0; i < reloc_cnt; i++) {
        uint32_t off = rel[i];
        if ((uint64_t)off + 8 > image_size) {
            sys_free_pages(phys, 0, max_pages);
            return -7;
        }
        *(u64_unaligned*)(base + off) += (uint64_t)base;
    }

    for (uint32_t i = image_size; i < mem_size; i++) base[i] = 0;
    uint32_t need_pages = (mem_size + PAGE_SIZE - 1) / PAGE_SIZE;
    sys_free_pages(phys, need_pages, max_pages);

    sys_header_t* hdr = (sys_header_t*)base;
    if (hdr->magic[0] != SYS_MAGIC_0 || hdr->magic[1] != SYS_MAGIC_1 ||
        hdr->magic[2] != SYS_MAGIC_2 || hdr->magic[3] != SYS_MAGIC_3) {
        sys_free_pages(phys, 0, need_pages);
        return -8;
    }

    uint64_t entry = (uint64_t)hdr->entry_point;
    if (entry < (uint64_t)base || entry >= (uint64_t)base + image_size) {
        sys_free_pages(phys, 0, need_pages);
        return -9;
    }

    // Если драйвер с таким именем уже загружен — выгрузим старую копию
    char dname[24];
    drv_strlcpy(dname, hdr->driver_name[0] ? hdr->driver_name : path, sizeof(dname));
    if (drvman_find_slot(dname) >= 0) {
        drvman_unload(dname);
    }

    // Регистрируем слот и запускаем точку входа драйвера
    drv_slot_t* s = &g_drvs[slot];
    s->active    = 1;
    drv_strlcpy(s->name, dname, sizeof(s->name));
    drv_strlcpy(s->path, path, sizeof(s->path));
    s->phys      = phys;
    s->pages     = need_pages;
    s->poll_fn   = 0;
    s->stop_fn   = 0;
    s->status_fn = 0;

    sys_api_fill();
    g_loading_slot = slot;
    int rc = ((int (*)(const devos_api_t*, const char*))entry)(&g_kernel_api, "");
    g_loading_slot = -1;

    if (rc < 0) {
        s->active = 0;
        s->poll_fn = 0;
        sys_free_pages(phys, 0, need_pages);
        return rc;
    }
    return 0;
}

int drvman_reload(const char* name_or_path) {
    if (!name_or_path || !name_or_path[0]) return -1;
    char path[96];
    int idx = drvman_find_slot(name_or_path);
    if (idx >= 0) {
        drv_strlcpy(path, g_drvs[idx].path, sizeof(path));
        drvman_unload(g_drvs[idx].name);
        return drvman_load(path);
    }
    // Если передали короткое имя вроде "net" — пробуем "/drivers/<name>.drv"
    if (name_or_path[0] == '/') {
        return drvman_load(name_or_path);
    }
    int p = 0;
    drv_append(path, sizeof(path), &p, "/drivers/");
    drv_append(path, sizeof(path), &p, name_or_path);
    drv_append(path, sizeof(path), &p, ".drv");
    return drvman_load(path);
}

static int drv_starts_with(const char* s, const char* pref) {
    while (*pref) {
        if (*s++ != *pref++) return 0;
    }
    return 1;
}

int drvman_handle_cmd(const char* cmd, char* out, int max) {
    int pos = 0;
    if (out && max > 0) out[0] = '\0';
    if (!cmd) cmd = "list";
    while (*cmd == ' ') cmd++;

    if (!cmd[0] || drv_streq(cmd, "list") || drv_streq(cmd, "status")) {
        int count = 0;
        drv_append(out, max, &pos, "=== overOS Driver Manager (drvman) ===\n");
        for (int i = 0; i < DRV_MAX_SLOTS; i++) {
            if (!g_drvs[i].active) continue;
            count++;
            drv_append(out, max, &pos, "  [OK] ");
            drv_append(out, max, &pos, g_drvs[i].name);
            drv_append(out, max, &pos, "  (");
            drv_append(out, max, &pos, g_drvs[i].path);
            drv_append(out, max, &pos, ")  ");
            if (g_drvs[i].status_fn) {
                char st[160];
                st[0] = '\0';
                g_drvs[i].status_fn(st, sizeof(st));
                drv_append(out, max, &pos, st);
            }
            drv_append(out, max, &pos, "\n");
        }
        if (count == 0) drv_append(out, max, &pos, "  (no .drv drivers loaded)\n");
        return 0;
    }

    if (drv_starts_with(cmd, "load ")) {
        const char* p = cmd + 5;
        while (*p == ' ') p++;
        int r = drvman_load(p);
        if (r == 0) {
            drv_append(out, max, &pos, "[OK] Loaded driver: ");
            drv_append(out, max, &pos, p);
            drv_append(out, max, &pos, "\n");
        } else {
            char eb[16]; itoa(r, eb);
            drv_append(out, max, &pos, "[ERR] Failed to load ");
            drv_append(out, max, &pos, p);
            drv_append(out, max, &pos, " (code ");
            drv_append(out, max, &pos, eb);
            drv_append(out, max, &pos, ")\n");
        }
        return r;
    }

    if (drv_starts_with(cmd, "unload ")) {
        const char* n = cmd + 7;
        while (*n == ' ') n++;
        int r = drvman_unload(n);
        if (r == 0) {
            drv_append(out, max, &pos, "[OK] Unloaded driver: ");
            drv_append(out, max, &pos, n);
            drv_append(out, max, &pos, "\n");
        } else {
            drv_append(out, max, &pos, "[ERR] Driver not found: ");
            drv_append(out, max, &pos, n);
            drv_append(out, max, &pos, "\n");
        }
        return r;
    }

    if (drv_starts_with(cmd, "reload ")) {
        const char* n = cmd + 7;
        while (*n == ' ') n++;
        int r = drvman_reload(n);
        if (r == 0) {
            drv_append(out, max, &pos, "[OK] Reloaded driver: ");
            drv_append(out, max, &pos, n);
            drv_append(out, max, &pos, "\n");
        } else {
            char eb[16]; itoa(r, eb);
            drv_append(out, max, &pos, "[ERR] Reload failed for ");
            drv_append(out, max, &pos, n);
            drv_append(out, max, &pos, " (code ");
            drv_append(out, max, &pos, eb);
            drv_append(out, max, &pos, ")\n");
        }
        return r;
    }

    drv_append(out, max, &pos, "Usage: drvman [list | status | load /drivers/net.drv | reload net | unload net]\n");
    return -1;
}