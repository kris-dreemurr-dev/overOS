#include "prog_loader.h"
#include "user_mode.h"
#include "sched.h"
#include "tty.h"
#include "../memory/vmm.h"
#include "../memory/pmm.h"
#include "users.h"
#include <stdint.h>

extern void kputs(const char* str, uint32_t color);
extern void flush_buffer(void);
extern int      fs_read_file(const char* filename, uint8_t* buffer, uint32_t max_size);
extern int      fs_read_at(const char* filename, uint32_t offset, void* out_buffer, uint32_t max_bytes);
extern uint32_t fs_file_size(const char* filename);
extern int  fs_change_dir(const char* dir);
extern int  fs_go_root(void);
extern void fs_lock(void);
extern void fs_unlock(void);

uint8_t kernel_temp_buf[1024 * 1024 * 4] __attribute__((aligned(4096)));

// Проверка: является ли бинарник самой графической оболочкой
int g_desktop_pid = -1;      // PID композитора: его не убивают Ctrl+Alt+C

static int is_desktop_binary(const char* fn) {
    if (!fn) return 0;
    const char* base = fn;
    for (int i = 0; fn[i]; i++) {
        if (fn[i] == '/') base = &fn[i + 1];
    }
    const char* target = "desktop.prg";
    int i = 0;
    while (base[i] && target[i]) {
        char c1 = base[i];
        char c2 = target[i];
        if (c1 >= 'A' && c1 <= 'Z') c1 += 32;
        if (c2 >= 'A' && c2 <= 'Z') c2 += 32;
        if (c1 != c2) return 0;
        i++;
    }
    return (base[i] == '\0' && target[i] == '\0');
}

typedef struct {
    uint8_t  e_ident[16];
    uint16_t e_type;
    uint16_t e_machine;
    uint32_t e_version;
    uint64_t e_entry;
    uint64_t e_phoff;
    uint64_t e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize;
    uint16_t e_phentsize;
    uint16_t e_phnum;
    uint16_t e_shentsize;
    uint16_t e_shnum;
    uint16_t e_shstrndx;
} __attribute__((packed)) elf64_ehdr_t;

typedef struct {
    uint32_t p_type;
    uint32_t p_flags;
    uint64_t p_offset;
    uint64_t p_vaddr;
    uint64_t p_paddr;
    uint64_t p_filesz;
    uint64_t p_memsz;
    uint64_t p_align;
} __attribute__((packed)) elf64_phdr_t;

static int prg_parse_elf_at(const uint8_t* buf, uint64_t bytes, const char* stream_path,
                            uint64_t pie_base, prg_image_t* out) {
    const elf64_ehdr_t* eh = (const elf64_ehdr_t*)buf;
    uint64_t stack_size = 2 * 1024 * 1024; // 2 МБ стек для крупных ELF (Qt6 / Telegram)
    if (eh->e_ident[4] != 2 || eh->e_ident[5] != 1) return -2;           // не ELF64 LE
    if ((eh->e_type != 2 && eh->e_type != 3) || eh->e_machine != 62) return -2; // ET_EXEC / ET_DYN x86_64
    if (eh->e_phnum == 0 || eh->e_phentsize < sizeof(elf64_phdr_t)) return -2;
    if (eh->e_phoff + (uint64_t)eh->e_phnum * eh->e_phentsize > bytes) return -2;

    out->elf_interp[0] = '\0';
    uint64_t min_v = ~0ULL, max_v = 0;
    uint64_t dyn_vaddr = 0, dyn_size = 0;
    uint8_t nsegs = 0;
    for (uint16_t i = 0; i < eh->e_phnum; i++) {
        const elf64_phdr_t* ph = (const elf64_phdr_t*)(buf + eh->e_phoff + (uint64_t)i * eh->e_phentsize);
        if (ph->p_type == 3) { // PT_INTERP
            if (ph->p_filesz > 0 && ph->p_filesz < sizeof(out->elf_interp) &&
                ph->p_offset + ph->p_filesz <= bytes) {
                if (stream_path) {
                    int r = fs_read_at(stream_path, (uint32_t)ph->p_offset, out->elf_interp, (uint32_t)ph->p_filesz);
                    if (r > 0) out->elf_interp[r < (int)sizeof(out->elf_interp) ? r : (int)sizeof(out->elf_interp) - 1] = '\0';
                } else {
                    for (uint64_t k = 0; k < ph->p_filesz; k++)
                        out->elf_interp[k] = (char)buf[ph->p_offset + k];
                    out->elf_interp[ph->p_filesz] = '\0';
                }
            }
            continue;
        }
        if (ph->p_type == 2) { // PT_DYNAMIC
            dyn_vaddr = ph->p_vaddr;
            dyn_size  = ph->p_memsz ? ph->p_memsz : ph->p_filesz;
            continue;
        }
        if (ph->p_type != 1) continue; // PT_LOAD
        if (ph->p_memsz == 0) continue;
        if (ph->p_filesz > ph->p_memsz) return -2;
        if (ph->p_offset + ph->p_filesz > (uint64_t)bytes) return -2;
        if (nsegs >= PRG_MAX_ELF_SEGS) return -3;

        uint64_t seg_start = ph->p_vaddr & ~0xFFFULL;
        uint64_t seg_end   = ph->p_vaddr + ph->p_memsz;
        if (seg_end < ph->p_vaddr) return -6;
        if (seg_start < min_v) min_v = seg_start;
        if (seg_end > max_v)   max_v = seg_end;

        out->elf_segs[nsegs].vaddr  = ph->p_vaddr;
        out->elf_segs[nsegs].offset = ph->p_offset;
        out->elf_segs[nsegs].filesz = ph->p_filesz;
        out->elf_segs[nsegs].memsz  = ph->p_memsz;
        out->elf_segs[nsegs].flags  = ph->p_flags;
        nsegs++;
    }
    if (nsegs == 0 || max_v <= min_v) return -2;

    uint64_t bias = 0;
    if (eh->e_type == 3) {
        bias = pie_base - min_v;
        for (uint8_t s = 0; s < nsegs; s++) out->elf_segs[s].vaddr += bias;
        min_v += bias;
        max_v += bias;
        if (dyn_vaddr) dyn_vaddr += bias;
    }

    uint64_t phdr_va = 0;
    for (uint8_t s = 0; s < nsegs; s++) {
        if (eh->e_phoff >= out->elf_segs[s].offset &&
            eh->e_phoff < out->elf_segs[s].offset + out->elf_segs[s].filesz) {
            phdr_va = out->elf_segs[s].vaddr + (eh->e_phoff - out->elf_segs[s].offset);
            break;
        }
    }

    out->is_elf         = 1;
    out->elf_seg_count  = nsegs;
    out->elf_bias       = bias;
    out->elf_dyn_vaddr  = dyn_vaddr;
    out->elf_dyn_size   = dyn_size;
    out->elf_phdr_vaddr = phdr_va;
    out->elf_phent      = eh->e_phentsize;
    out->elf_phnum      = eh->e_phnum;
    out->load_base      = min_v;
    out->entry          = eh->e_entry + bias;
    out->payload_offset = 0;
    out->payload_bytes  = max_v - min_v;
    uint64_t image_bytes = max_v - min_v;

    if (image_bytes > PRG_MAX_IMAGE) return -3;
    out->image_pages = (uint32_t)((image_bytes + 4095) / 4096);
    if (out->image_pages == 0) out->image_pages = 1;
    out->stack_pages = (uint32_t)((stack_size + 4095) / 4096);
    out->stack_top   = PRG_STACK_TOP;

    uint64_t image_end   = out->load_base + (uint64_t)out->image_pages * 4096;
    uint64_t stack_floor = out->stack_top - (uint64_t)out->stack_pages * 4096 - 4096;
    if (out->load_base < PRG_USER_MIN || image_end > stack_floor || image_end < out->load_base) return -6;
    if (out->entry < out->load_base || out->entry >= image_end) return -7;
    return 0;
}

int prg_parse_image(const uint8_t* buf, int bytes, prg_image_t* out) {
    if (bytes <= 0) return -1;
    const devos_prg_header_t* hdr = (const devos_prg_header_t*)buf;
    uint64_t stack_size = 512 * 1024;
    uint64_t image_bytes;

    out->flags = 0;
    out->is_elf = 0;
    out->elf_seg_count = 0;
    out->elf_bias = 0;
    out->elf_dyn_vaddr = 0;
    out->elf_dyn_size = 0;
    out->elf_phdr_vaddr = 0;
    out->elf_phent = 0;
    out->elf_phnum = 0;
    out->elf_interp[0] = '\0';

    // --- Нативный ELF64 (ET_EXEC или ET_DYN PIE, статический или с PT_INTERP) ---
    if (bytes >= (int)sizeof(elf64_ehdr_t) &&
        buf[0] == 0x7F && buf[1] == 'E' && buf[2] == 'L' && buf[3] == 'F') {
        return prg_parse_elf_at(buf, (uint64_t)bytes, NULL, PROG_LOAD_BASE, out);
    }

    if (bytes >= (int)sizeof(devos_prg_header_t) &&
        hdr->magic[0] == 'D' && hdr->magic[1] == 'P' && hdr->magic[2] == 'R' && hdr->magic[3] == 'G') {
        out->load_base      = hdr->load_vaddr ? hdr->load_vaddr : PROG_LOAD_BASE;
        out->payload_offset = sizeof(devos_prg_header_t);
        out->payload_bytes  = hdr->code_size;
        out->entry          = hdr->entry_point ? hdr->entry_point : out->load_base;
        out->flags          = hdr->flags;
        if (hdr->stack_size) stack_size = hdr->stack_size;
        if (out->payload_bytes > (uint64_t)bytes - sizeof(devos_prg_header_t)) return -2;  // код длиннее файла
        if (hdr->bss_size > PRG_MAX_IMAGE) return -3;
        image_bytes = out->payload_bytes + hdr->bss_size;
    } else {
        // Плоский бинарник: весь файл — код с PROG_LOAD_BASE
        out->load_base      = PROG_LOAD_BASE;
        out->payload_offset = 0;
        out->payload_bytes  = (uint64_t)bytes;
        out->entry          = PROG_LOAD_BASE;
        image_bytes         = (uint64_t)bytes;
    }

    if (image_bytes > PRG_MAX_IMAGE) return -3;
    if (stack_size < 4096 || stack_size > PRG_MAX_STACK) return -4;
    if (out->load_base & 0xFFF) return -5;

    out->image_pages = (uint32_t)((image_bytes + 4095) / 4096);
    if (out->image_pages == 0) out->image_pages = 1;
    out->stack_pages = (uint32_t)((stack_size + 4095) / 4096);
    out->stack_top   = PRG_STACK_TOP;

    uint64_t image_end   = out->load_base + (uint64_t)out->image_pages * 4096;
    uint64_t stack_floor = out->stack_top - (uint64_t)out->stack_pages * 4096 - 4096;   // + защитная страница
    if (out->load_base < PRG_USER_MIN || image_end > stack_floor || image_end < out->load_base) return -6;
    if (out->entry < out->load_base || out->entry >= out->load_base + out->payload_bytes) return -7;
    return 0;
}

int prg_map_image(uint64_t* pml4, const prg_image_t* img) {
    for (uint32_t i = 0; i < img->image_pages; i++) {
        void* p = pmm_alloc_page();
        if (!p) return -1;
        if (!vmm_map_page(pml4, img->load_base + (uint64_t)i * 4096, (uint64_t)p, VMM_FLAG_USER | VMM_FLAG_WRITABLE)) {
            pmm_free_page(p);
            return -1;
        }
    }
    uint64_t stack_base = img->stack_top - (uint64_t)img->stack_pages * 4096;
    for (uint32_t i = 0; i < img->stack_pages; i++) {
        void* p = pmm_alloc_page();
        if (!p) return -1;
        if (!vmm_map_page(pml4, stack_base + (uint64_t)i * 4096, (uint64_t)p, VMM_FLAG_USER | VMM_FLAG_WRITABLE)) {
            pmm_free_page(p);
            return -1;
        }
    }
    return 0;
}

static void elf_ser_puts(const char* s) {
    while (s && *s) {
        uint8_t st;
        do { __asm__ volatile("inb %1, %0" : "=a"(st) : "Nd"((uint16_t)0x3FD)); } while (!(st & 0x20));
        __asm__ volatile("outb %0, %1" :: "a"(*s++), "Nd"((uint16_t)0x3F8));
    }
}

// Создаёт процесс из файла (без ожидания): общий путь для оболочки и sys_spawn.
// uid/gid — от чьего имени запускать (право X проверяется для них). *err — PROG_E* при неудаче.
task_t* prog_spawn(const char* filename, const char* arg, int uid, int gid, int allow_desktop_app, int* err) {
    *err = 0;
    // Относительные пути — от каталога того, кто запускает (оболочка Ring 3 или TTY)
    extern const char* fs_caller_cwd(void);
    const char* base = fs_caller_cwd();
    if (!perm_check(uid, gid, filename, base, PERM_X)) { *err = PROG_EPERM; return NULL; }

    fs_lock();

    // 1. Проверяем размер файла: крупные ELF64 (> 4 МБ, напр. Telegram Desktop 266 МБ)
    //    читаем потоково чанками через fs_read_at, не требуя гигантского буфера.
    uint32_t file_sz = fs_file_size(filename);
    int stream_elf = 0;
    prg_image_t img;
    if (file_sz > sizeof(kernel_temp_buf)) {
        elf_ser_puts("[elf] stream-loading large ELF: "); elf_ser_puts(filename); elf_ser_puts("\n");
        int hdr_bytes = fs_read_at(filename, 0, kernel_temp_buf, 65536);
        if (hdr_bytes < (int)sizeof(elf64_ehdr_t) ||
            kernel_temp_buf[0] != 0x7F || kernel_temp_buf[1] != 'E' ||
            kernel_temp_buf[2] != 'L' || kernel_temp_buf[3] != 'F') {
            fs_unlock();
            *err = PROG_ENOEXEC;
            return NULL;
        }
        for (uint64_t z = 0; z < sizeof(img); z++) ((uint8_t*)&img)[z] = 0;
        if (prg_parse_elf_at(kernel_temp_buf, (uint64_t)file_sz, filename, PROG_LOAD_BASE, &img) != 0) {
            fs_unlock();
            *err = PROG_ENOEXEC;
            return NULL;
        }
        stream_elf = 1;
    } else {
        int bytes = fs_read_file(filename, kernel_temp_buf, sizeof(kernel_temp_buf));
        if (bytes <= 0) { fs_unlock(); *err = PROG_ENOENT; return NULL; }
        if (prg_parse_image(kernel_temp_buf, bytes, &img) != 0) { fs_unlock(); *err = PROG_ENOEXEC; return NULL; }
    }
    if ((img.flags & PRG_FLAG_DESKTOP) && !allow_desktop_app) { fs_unlock(); *err = PROG_ENOEXEC; return NULL; }

    // 3. Адресное пространство и страницы
    uint64_t* proc_pml4 = vmm_create_address_space();
    if (!proc_pml4) { fs_unlock(); *err = PROG_ENOMEM; return NULL; }
    if (prg_map_image(proc_pml4, &img) != 0) {
        vmm_destroy_address_space(proc_pml4);
        fs_unlock();
        *err = PROG_ENOMEM;
        return NULL;
    }

    // 4. Копирование образа
    uint64_t original_cr3;
    uint64_t cp_flags;
    __asm__ volatile("mov %%cr3, %0" : "=r"(original_cr3));

    uint8_t* target = (uint8_t*)img.load_base;
    uint64_t user_sp = img.stack_top;
    uint64_t start_entry = img.entry;
    uint64_t at_base = 0;
    char elf_home_dir[96];
    elf_home_dir[0] = '\0';

    if (img.is_elf) {
        uint64_t total_img = (uint64_t)img.image_pages * 4096;
        if (stream_elf) {
            // Потоковая загрузка крупного ELF64 чанками по 4 МБ с включёнными прерываниями на I/O
            __asm__ volatile("pushfq; popq %0; cli" : "=r"(cp_flags) :: "memory");
            vmm_switch_directory(proc_pml4);
            for (uint64_t i = 0; i < total_img; i += 8) *(uint64_t*)(target + i) = 0;
            __asm__ volatile("mov %0, %%cr3" :: "r"(original_cr3) : "memory");
            __asm__ volatile("pushq %0; popfq" :: "r"(cp_flags) : "memory", "cc");

            for (uint8_t s = 0; s < img.elf_seg_count; s++) {
                uint64_t done = 0;
                uint64_t seg_fsz = img.elf_segs[s].filesz;
                uint64_t next_dot = 16ULL * 1024 * 1024;
                while (done < seg_fsz) {
                    uint64_t chunk = seg_fsz - done;
                    if (chunk > (512 * 1024)) chunk = 512 * 1024;
                    int rd = fs_read_at(filename, (uint32_t)(img.elf_segs[s].offset + done),
                                        kernel_temp_buf, (uint32_t)chunk);
                    if (rd <= 0) break;
                    __asm__ volatile("pushfq; popq %0; cli" : "=r"(cp_flags) :: "memory");
                    vmm_switch_directory(proc_pml4);
                    uint8_t* dst = (uint8_t*)(img.elf_segs[s].vaddr + done);
                    uint64_t n = (uint64_t)rd;
                    {
                        void* d = dst; const void* sp_c = kernel_temp_buf; uint64_t q = n >> 3;
                        __asm__ volatile("rep movsq" : "+D"(d), "+S"(sp_c), "+c"(q) :: "memory");
                        for (uint64_t i = n & ~7ULL; i < n; i++) dst[i] = kernel_temp_buf[i];
                    }
                    __asm__ volatile("mov %0, %%cr3" :: "r"(original_cr3) : "memory");
                    __asm__ volatile("pushq %0; popfq" :: "r"(cp_flags) : "memory", "cc");
                    done += n;
                    if (done >= next_dot) { elf_ser_puts("."); next_dot += 16ULL * 1024 * 1024; }
                    // Отдаём квант планировщику (курсор и окна desktop.prg остаются плавными!)
                    sched_yield();
                }
            }
            __asm__ volatile("pushfq; popq %0; cli" : "=r"(cp_flags) :: "memory");
            vmm_switch_directory(proc_pml4);
            elf_ser_puts("\n[elf] stream-load segments DONE, loading interp...\n");
        } else {
            __asm__ volatile("pushfq; popq %0; cli" : "=r"(cp_flags) :: "memory");
            vmm_switch_directory(proc_pml4);
            for (uint64_t i = 0; i < total_img; i++) target[i] = 0;
            for (uint8_t s = 0; s < img.elf_seg_count; s++) {
                uint8_t* dst = (uint8_t*)img.elf_segs[s].vaddr;
                uint8_t* src = kernel_temp_buf + img.elf_segs[s].offset;
                for (uint64_t i = 0; i < img.elf_segs[s].filesz; i++) dst[i] = src[i];
            }
        }

        // Если указан PT_INTERP (динамический ELF -> /lib64/ld-linux-x86-64.so.2):
        // грузим интерпретатор в INTERP_LOAD_BASE, а релокациями займётся сам ld.so.
        if (img.elf_interp[0]) {
            __asm__ volatile("mov %0, %%cr3" :: "r"(original_cr3) : "memory");
            __asm__ volatile("pushq %0; popfq" :: "r"(cp_flags) : "memory", "cc");
            int ibytes = fs_read_file(img.elf_interp, kernel_temp_buf, sizeof(kernel_temp_buf));
            if (ibytes <= 0)
                ibytes = fs_read_file("/lib/ld-linux-x86-64.so.2", kernel_temp_buf, sizeof(kernel_temp_buf));
            prg_image_t interp;
            if (ibytes <= 0 || prg_parse_elf_at(kernel_temp_buf, (uint64_t)ibytes, NULL, INTERP_LOAD_BASE, &interp) != 0) {
                vmm_destroy_address_space(proc_pml4);
                fs_unlock();
                *err = PROG_ENOEXEC;
                return NULL;
            }
            // Мапим страницы интерпретатора в proc_pml4
            for (uint32_t i = 0; i < interp.image_pages; i++) {
                void* p = pmm_alloc_page();
                if (!p || !vmm_map_page(proc_pml4, interp.load_base + (uint64_t)i * 4096,
                                        (uint64_t)p, VMM_FLAG_USER | VMM_FLAG_WRITABLE)) {
                    if (p) pmm_free_page(p);
                    vmm_destroy_address_space(proc_pml4);
                    fs_unlock();
                    *err = PROG_ENOMEM;
                    return NULL;
                }
            }
            __asm__ volatile("pushfq; popq %0; cli" : "=r"(cp_flags) :: "memory");
            vmm_switch_directory(proc_pml4);
            elf_ser_puts("[elf] stream-load segments DONE, loading interp...\n");
            uint8_t* itgt = (uint8_t*)interp.load_base;
            for (uint64_t i = 0; i < (uint64_t)interp.image_pages * 4096; i++) itgt[i] = 0;
            for (uint8_t s = 0; s < interp.elf_seg_count; s++) {
                uint8_t* dst = (uint8_t*)interp.elf_segs[s].vaddr;
                uint8_t* src = kernel_temp_buf + interp.elf_segs[s].offset;
                for (uint64_t i = 0; i < interp.elf_segs[s].filesz; i++) dst[i] = src[i];
            }
            at_base     = interp.load_base;
            start_entry = interp.entry;
        } else if (img.elf_bias && img.elf_dyn_vaddr && img.elf_dyn_size >= 16) {
            // Статический PIE (без PT_INTERP): применяем R_X86_64_RELATIVE (8)
            typedef struct { int64_t d_tag; uint64_t d_val; } elf64_dyn_t;
            typedef struct { uint64_t r_offset; uint64_t r_info; int64_t r_addend; } elf64_rela_t;
            const elf64_dyn_t* dyn = (const elf64_dyn_t*)img.elf_dyn_vaddr;
            uint64_t rela_va = 0, rela_sz = 0, rela_ent = sizeof(elf64_rela_t);
            uint64_t max_dyn = img.elf_dyn_size / sizeof(elf64_dyn_t);
            for (uint64_t i = 0; i < max_dyn && dyn[i].d_tag != 0; i++) {
                if (dyn[i].d_tag == 7) rela_va  = dyn[i].d_val + img.elf_bias; // DT_RELA
                if (dyn[i].d_tag == 8) rela_sz  = dyn[i].d_val;                // DT_RELASZ
                if (dyn[i].d_tag == 9) rela_ent = dyn[i].d_val;                // DT_RELAENT
            }
            if (rela_va && rela_sz && rela_ent >= sizeof(elf64_rela_t)) {
                uint64_t img_end = img.load_base + total_img;
                for (uint64_t off = 0; off + sizeof(elf64_rela_t) <= rela_sz; off += rela_ent) {
                    const elf64_rela_t* r = (const elf64_rela_t*)(rela_va + off);
                    uint32_t rtype = (uint32_t)(r->r_info & 0xFFFFFFFFULL);
                    if (rtype == 8) { // R_X86_64_RELATIVE
                        uint64_t loc = img.elf_bias + r->r_offset;
                        if (loc >= img.load_base && loc + 8 <= img_end) {
                            *(uint64_t*)loc = (uint64_t)((int64_t)img.elf_bias + r->r_addend);
                        }
                    }
                }
            }
        }

        // Формируем начальный стек по System V AMD64 ABI (argc, argv, envp, auxv)
        uint64_t sp = img.stack_top;
        #define PUSH_STR(dst_ptr, s) do { \
            const char* _p = (s); \
            uint64_t _l = 0; while (_p[_l]) _l++; \
            sp -= (_l + 1); \
            for (uint64_t _k = 0; _k <= _l; _k++) ((char*)sp)[_k] = _p[_k]; \
            (dst_ptr) = sp; \
        } while (0)

        uint64_t argv_ptrs[2];
        int argc = 1;
        PUSH_STR(argv_ptrs[0], filename ? filename : "elf");
        if (arg && arg[0]) {
            PUSH_STR(argv_ptrs[1], arg);
            argc = 2;
        }

        // Определяем реальный HOME целевого пользователя (по параметру uid, а НЕ cur->uid!
        // Иначе при запуске от desktop.prg (root) процесс пользователя kris (uid=1000)
        // получал HOME=/root и ловил отказ прав при записи в /root/TelegramDesktop!)
        char home_dir[96];
        home_dir[0] = '\0';
        {
            user_info_t ui;
            if (users_find_by_uid(uid, &ui) && ui.home[0]) {
                int i = 0; while (ui.home[i] && i < 95) { home_dir[i] = ui.home[i]; i++; }
                home_dir[i] = '\0';
            } else {
                const char* def = "/root";
                int i = 0; while (def[i]) { home_dir[i] = def[i]; i++; }
                home_dir[i] = '\0';
            }
            { int i = 0; while (home_dir[i] && i < 95) { elf_home_dir[i] = home_dir[i]; i++; } elf_home_dir[i] = '\0'; }
        }
        char env_home[128], env_xdg_cfg[128], env_xdg_data[128], env_xdg_cache[128];
        {
            const char* pfx[4] = { "HOME=", "XDG_CONFIG_HOME=", "XDG_DATA_HOME=", "XDG_CACHE_HOME=" };
            char* dsts[4] = { env_home, env_xdg_cfg, env_xdg_data, env_xdg_cache };
            for (int e = 0; e < 4; e++) {
                int k = 0;
                for (int i = 0; pfx[e][i] && k < 127; i++) dsts[e][k++] = pfx[e][i];
                for (int i = 0; home_dir[i] && k < 127; i++) dsts[e][k++] = home_dir[i];
                dsts[e][k] = '\0';
            }
        }
        const char* k_envs[] = {
            "XDG_RUNTIME_DIR=/run/user/0",
            "WAYLAND_DISPLAY=wayland-0",
            "EGL_PLATFORM=wayland",
            "GALLIUM_DRIVER=llvmpipe",
            "LIBGL_ALWAYS_SOFTWARE=1",
            "VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.x86_64.json",
            "QT_QPA_PLATFORM=wayland",
            "QT_QPA_PLATFORMTHEME=generic",
            "QT_QUICK_BACKEND=software",
            "TDESKTOP_DISABLE_GTK_INTEGRATION=1",
            "TDESKTOP_DISABLE_DBUS_INTEGRATION=1",
            env_xdg_cfg,
            env_xdg_data,
            env_xdg_cache,
            "LD_LIBRARY_PATH=/usr/lib:/lib:/lib64",
            "TERM=linux",
            env_home,
            "PATH=/cmd/bin:/programs"
        };
        const int nenv = (int)(sizeof(k_envs) / sizeof(k_envs[0]));
        uint64_t env_ptrs[20];
        for (int e = 0; e < nenv; e++) PUSH_STR(env_ptrs[e], k_envs[e]);
        #undef PUSH_STR

        // 16 байт для AT_RANDOM
        sp -= 16;
        uint64_t rand_va = sp;
        for (int r = 0; r < 16; r++) ((uint8_t*)rand_va)[r] = (uint8_t)(0xA5 ^ (r * 37));

        sp &= ~15ULL;
        // 1(argc) + argc + 1(NULL) + nenv + 1(NULL) + 26(13 пар auxv)
        uint64_t nwords = 1 + (uint64_t)argc + 1 + (uint64_t)nenv + 1 + 26;
        if (nwords & 1) sp -= 8;

        uint64_t* w = (uint64_t*)(sp - nwords * 8);
        user_sp = (uint64_t)w;
        int idx = 0;
        w[idx++] = (uint64_t)argc;
        for (int a = 0; a < argc; a++) w[idx++] = argv_ptrs[a];
        w[idx++] = 0;
        for (int e = 0; e < nenv; e++) w[idx++] = env_ptrs[e];
        w[idx++] = 0;
        // auxv
        w[idx++] = 6;  w[idx++] = 4096;               // AT_PAGESZ
        w[idx++] = 3;  w[idx++] = img.elf_phdr_vaddr; // AT_PHDR
        w[idx++] = 4;  w[idx++] = img.elf_phent;      // AT_PHENT
        w[idx++] = 5;  w[idx++] = img.elf_phnum;      // AT_PHNUM
        w[idx++] = 7;  w[idx++] = at_base;            // AT_BASE (INTERP_LOAD_BASE или 0)
        w[idx++] = 9;  w[idx++] = img.entry;          // AT_ENTRY (точка входа основной программы)
        w[idx++] = 11; w[idx++] = (uint64_t)uid;      // AT_UID
        w[idx++] = 12; w[idx++] = (uint64_t)uid;      // AT_EUID
        w[idx++] = 13; w[idx++] = (uint64_t)gid;      // AT_GID
        w[idx++] = 14; w[idx++] = (uint64_t)gid;      // AT_EGID
        w[idx++] = 23; w[idx++] = 0;                  // AT_SECURE
        w[idx++] = 25; w[idx++] = rand_va;            // AT_RANDOM
        w[idx++] = 0;  w[idx++] = 0;                  // AT_NULL
    } else {
        __asm__ volatile("pushfq; popq %0; cli" : "=r"(cp_flags) :: "memory");
        vmm_switch_directory(proc_pml4);
        uint8_t* src = kernel_temp_buf + img.payload_offset;
        for (uint64_t i = 0; i < img.payload_bytes; i++) target[i] = src[i];
        for (uint64_t i = img.payload_bytes; i < (uint64_t)img.image_pages * 4096; i++) target[i] = 0;
    }

    __asm__ volatile("mov %0, %%cr3" :: "r"(original_cr3) : "memory");
    fs_unlock();
    __asm__ volatile("pushq %0; popfq" :: "r"(cp_flags) : "memory", "cc");

    // Безопасно создаём домашний каталог пользователя и /tmp (уже ПОСЛЕ fs_unlock и с IF=1!)
    if (elf_home_dir[0]) {
        extern int fs_dir_exists(const char* path);
        extern int fs_make_folder(const char* path);
        fs_lock();
        if (!fs_dir_exists(elf_home_dir)) fs_make_folder(elf_home_dir);
        if (!fs_dir_exists("/tmp")) fs_make_folder("/tmp");
        fs_unlock();
    }

    // 5. Процесс
    uint64_t total_mem  = (uint64_t)(img.image_pages + img.stack_pages) * 4096;
    uint64_t heap_start = img.load_base + (uint64_t)img.image_pages * 4096;
    // Имя процесса — только имя файла, без пути: в ps/диспетчере задач поле
    // короткое (16 байт), и «/desprogs/ovfiles.prg» обрезалось до «/desprogs/ovfil»
    const char* base_name = filename;
    for (const char* p = filename; *p; p++) if (*p == '/' || *p == '\\') base_name = p + 1;

    task_t* proc = sched_spawn_process(base_name, (uint64_t)proc_pml4, total_mem,
                                       start_entry, user_sp, heap_start);
    if (!proc) {
        vmm_destroy_address_space(proc_pml4);
        *err = PROG_ENOMEM;
        return NULL;
    }
    proc->uid = uid;
    proc->gid = gid;
    {
        task_t* me = sched_get_current_task();
        sched_set_exe(proc, filename, me ? me->cwd : "/");
    }
    int i = 0;
    if (arg) while (arg[i] && i < (int)sizeof(proc->arg) - 1) { proc->arg[i] = arg[i]; i++; }
    proc->arg[i] = '\0';

    // Текущий каталог процесса = каталог того, кто его запустил
    const char* cwd = base;
    int c = 0;
    while (cwd[c] && c < (int)sizeof(proc->cwd) - 1) { proc->cwd[c] = cwd[c]; c++; }
    proc->cwd[c] = '\0';
    return proc;
}

int prog_load_module(const char* filename, const char* args) {
    // Графические программы (флаг DESKTOP) из консоли не запускаются — кроме самого desktop.prg
    int err;
    task_t* proc = prog_spawn(filename, args, cred_uid(), cred_gid(), is_desktop_binary(filename), &err);
    if (!proc) {
        if (err == PROG_EPERM) {
            kputs("[!] Permission denied: ", 0x00FF5555);
            kputs(filename, 0x00FFFFFF);
            kputs("\n", 0x00FF5555);
        } else if (err == PROG_ENOEXEC) {
            kputs("[!] Not a console program, or invalid/unsafe executable image.\n", 0x00FF5555);
        } else if (err == PROG_ENOMEM) {
            kputs("[!] Out of memory while loading program.\n", 0x00FF5555);
        }
        flush_buffer();
        return err;
    }

    // Запуск на переднем плане TTY: ему клавиатура, оболочка ждёт завершения
    task_t* shell = sched_get_current_task();
    tty_t*  my_tty = (shell && shell->tty_id >= 0) ? tty_get(shell->tty_id) : NULL;
    if (my_tty) {
        if (is_desktop_binary(filename)) { my_tty->gfx_mode = 1; g_desktop_pid = (int)proc->pid; }
        my_tty->fg_pid = (int)proc->pid;
    }
    sched_set_foreground_task(proc);

    // Теперь, когда передний план и графический режим TTY проставлены, процесс
    // можно пускать: до этого момента он ещё не бежал (см. sched_spawn_process).
    sched_start_process(proc);

    int exit_code = sched_wait_child(proc);

    sched_set_foreground_task(NULL);
    if (g_desktop_pid == (int)proc->pid) g_desktop_pid = -1;
    if (my_tty) { my_tty->gfx_mode = 0; my_tty->fg_pid = -1; }

    return exit_code;
}

int prog_execve_linux(const char* filename, char* const* argv, int argc,
                      char* const* envp, int envc,
                      uint64_t* out_entry, uint64_t* out_sp) {
    task_t* cur = sched_get_current_task();
    if (!cur || !filename || !filename[0]) return -1;

    fs_lock();
    uint32_t fsize = fs_file_size(filename);
    if (fsize == 0) { fs_unlock(); return -1; }
    uint32_t hdr_read = fsize < (1024U * 1024U * 4U) ? fsize : 65536U;
    int bytes = (fsize <= 1024U * 1024U * 4U)
        ? fs_read_file(filename, kernel_temp_buf, 1024 * 1024 * 4)
        : fs_read_at(filename, 0, kernel_temp_buf, hdr_read);
    if (bytes <= 0) { fs_unlock(); return -1; }

    prg_image_t img;
    int stream_mode = (fsize > 1024U * 1024U * 4U);
    int parse_ok = stream_mode
        ? prg_parse_elf_at(kernel_temp_buf, (uint64_t)bytes, filename, PROG_LOAD_BASE, &img)
        : prg_parse_image(kernel_temp_buf, bytes, &img);
    if (parse_ok != 0 || !img.is_elf) { fs_unlock(); return -1; }

    uint64_t* new_pml4 = vmm_create_address_space();
    if (!new_pml4) { fs_unlock(); return -1; }
    if (prg_map_image(new_pml4, &img) != 0) {
        vmm_destroy_address_space(new_pml4);
        fs_unlock();
        return -1;
    }

    prg_image_t interp_img;
    int has_interp = 0;
    uint64_t start_entry = img.entry;
    uint64_t at_base = 0;
    static uint8_t s_exec_interp_buf[512 * 1024];
    if (img.elf_interp[0]) {
        int ib = fs_read_file(img.elf_interp, s_exec_interp_buf, sizeof(s_exec_interp_buf));
        if (ib <= 0 || prg_parse_elf_at(s_exec_interp_buf, (uint64_t)ib, NULL, INTERP_LOAD_BASE, &interp_img) != 0 ||
            prg_map_image(new_pml4, &interp_img) != 0) {
            vmm_destroy_address_space(new_pml4);
            fs_unlock();
            return -1;
        }
        has_interp = 1;
        start_entry = interp_img.entry;
        at_base = INTERP_LOAD_BASE;
    }

    uint64_t old_cr3 = cur->cr3;
    uint64_t cp_flags;
    __asm__ volatile("pushfq; popq %0; cli" : "=r"(cp_flags) :: "memory");
    vmm_switch_directory(new_pml4);

    uint8_t* target = (uint8_t*)img.load_base;
    uint64_t total_img = (uint64_t)img.image_pages * 4096ULL;
    for (uint64_t i = 0; i < total_img; i++) target[i] = 0;
    for (uint8_t s = 0; s < img.elf_seg_count; s++) {
        uint8_t* dst = (uint8_t*)img.elf_segs[s].vaddr;
        uint64_t fsz = img.elf_segs[s].filesz;
        if (!stream_mode) {
            uint8_t* src = kernel_temp_buf + img.elf_segs[s].offset;
            for (uint64_t i = 0; i < fsz; i++) dst[i] = src[i];
        } else {
            uint64_t done = 0;
            while (done < fsz) {
                uint32_t chunk = (fsz - done > 65536U) ? 65536U : (uint32_t)(fsz - done);
                __asm__ volatile("mov %0, %%cr3" :: "r"(old_cr3) : "memory");
                int r = fs_read_at(filename, (uint32_t)(img.elf_segs[s].offset + done), kernel_temp_buf, chunk);
                vmm_switch_directory(new_pml4);
                if (r <= 0) break;
                for (int i = 0; i < r; i++) dst[done + (uint64_t)i] = kernel_temp_buf[i];
                done += (uint64_t)r;
            }
        }
    }
    if (has_interp) {
        uint8_t* itgt = (uint8_t*)interp_img.load_base;
        for (uint64_t i = 0; i < (uint64_t)interp_img.image_pages * 4096ULL; i++) itgt[i] = 0;
        for (uint8_t s = 0; s < interp_img.elf_seg_count; s++) {
            uint8_t* dst = (uint8_t*)interp_img.elf_segs[s].vaddr;
            uint8_t* src = s_exec_interp_buf + interp_img.elf_segs[s].offset;
            for (uint64_t i = 0; i < interp_img.elf_segs[s].filesz; i++) dst[i] = src[i];
        }
    }
    fs_unlock();

    // Строим SysV AMD64 стек (argc, argv, envp, auxv)
    uint64_t sp = img.stack_top;
    #define EXEC_PUSH_STR(dst_ptr, str) do { \
        const char* _p = (str); \
        uint64_t _l = 0; while (_p[_l]) _l++; \
        sp -= (_l + 1); \
        for (uint64_t _k = 0; _k <= _l; _k++) ((char*)sp)[_k] = _p[_k]; \
        (dst_ptr) = sp; \
    } while (0)

    uint64_t argv_ptrs[64];
    int narg = (argc > 0 && argc < 64) ? argc : 1;
    if (argc > 0) {
        for (int a = 0; a < narg; a++) EXEC_PUSH_STR(argv_ptrs[a], argv[a]);
    } else {
        EXEC_PUSH_STR(argv_ptrs[0], filename);
    }

    uint64_t env_ptrs[32];
    int nenv = 0;
    if (envc > 0) {
        for (int e = 0; e < envc && e < 32; e++) EXEC_PUSH_STR(env_ptrs[nenv++], envp[e]);
    } else {
        const char* def_envs[] = {
            "PATH=/cmd/bin:/programs",
            "LD_LIBRARY_PATH=/usr/lib:/lib:/lib64",
            "TERM=linux",
            "HOME=/root"
        };
        for (int e = 0; e < 4; e++) EXEC_PUSH_STR(env_ptrs[nenv++], def_envs[e]);
    }
    #undef EXEC_PUSH_STR

    sp -= 16;
    uint64_t rand_va = sp;
    for (int r = 0; r < 16; r++) ((uint8_t*)rand_va)[r] = (uint8_t)(0x5A ^ (r * 29));
    sp &= ~15ULL;

    uint64_t nwords = 1 + (uint64_t)narg + 1 + (uint64_t)nenv + 1 + 26;
    if (nwords & 1) sp -= 8;
    uint64_t* w = (uint64_t*)(sp - nwords * 8);
    int idx = 0;
    w[idx++] = (uint64_t)narg;
    for (int a = 0; a < narg; a++) w[idx++] = argv_ptrs[a];
    w[idx++] = 0;
    for (int e = 0; e < nenv; e++) w[idx++] = env_ptrs[e];
    w[idx++] = 0;
    w[idx++] = 6;  w[idx++] = 4096;
    w[idx++] = 3;  w[idx++] = img.elf_phdr_vaddr;
    w[idx++] = 4;  w[idx++] = img.elf_phent;
    w[idx++] = 5;  w[idx++] = img.elf_phnum;
    w[idx++] = 7;  w[idx++] = at_base;
    w[idx++] = 9;  w[idx++] = img.entry;
    w[idx++] = 11; w[idx++] = (uint64_t)cur->uid;
    w[idx++] = 12; w[idx++] = (uint64_t)cur->uid;
    w[idx++] = 13; w[idx++] = (uint64_t)cur->gid;
    w[idx++] = 14; w[idx++] = (uint64_t)cur->gid;
    w[idx++] = 23; w[idx++] = 0;
    w[idx++] = 25; w[idx++] = rand_va;
    w[idx++] = 0;  w[idx++] = 0;

    cur->cr3 = (uint64_t)new_pml4;
    cur->heap_start = img.load_base + (uint64_t)img.image_pages * 4096ULL;
    cur->heap_end   = cur->heap_start;
    cur->mem_size   = (uint64_t)(img.image_pages + img.stack_pages) * 4096ULL + 4096ULL + PROC_KSTACK_SIZE;
    cur->fs_base    = 0;
    __asm__ volatile("wrmsr" :: "c"(0xC0000100U), "a"(0U), "d"(0U));

    if (old_cr3 && old_cr3 != (uint64_t)vmm_get_kernel_pml4_phys()) {
        vmm_destroy_address_space((uint64_t*)old_cr3);
    }

    const char* bn = filename;
    for (const char* p = filename; *p; p++) if (*p == '/') bn = p + 1;
    int np = 0;
    while (bn[np] && np < 15) { cur->name[np] = bn[np]; np++; }
    cur->name[np] = '\0';
    sched_set_exe(cur, filename, cur->cwd);

    extern void linux_abi_exec_reset(int tgid);
    linux_abi_exec_reset((int)(cur->tgid ? cur->tgid : cur->pid));

    __asm__ volatile("pushq %0; popfq" :: "r"(cp_flags) : "memory", "cc");

    if (out_entry) *out_entry = start_entry;
    if (out_sp)    *out_sp    = (uint64_t)w;
    return 0;
}

// =============================================================================
// Фоновый загрузчик крупных приложений (>2 МБ) — чтобы desktop.prg не зависал
// и курсор оставался плавным во время чтения telegram.elf с USB/диска!
// =============================================================================
static volatile int* s_bg_pend_ptr = 0;
static char*         s_bg_path_ptr = 0;
static char*         s_bg_arg_ptr  = 0;
static int*          s_bg_uid_ptr  = 0;
static int*          s_bg_gid_ptr  = 0;

static void bg_loader_thread(void) {
    for (;;) {
        if (s_bg_pend_ptr && *s_bg_pend_ptr) {
            int err = 0;
            task_t* p = prog_spawn(s_bg_path_ptr, s_bg_arg_ptr, *s_bg_uid_ptr, *s_bg_gid_ptr, 1, &err);
            if (p) sched_start_process(p);
            *s_bg_pend_ptr = 0;
        }
        sched_sleep_ms(20);
    }
}

void bg_loader_ensure_started(volatile int* pending, char* p, char* a, int* u, int* g) {
    s_bg_pend_ptr = pending;
    s_bg_path_ptr = p;
    s_bg_arg_ptr  = a;
    s_bg_uid_ptr  = u;
    s_bg_gid_ptr  = g;
    task_create_kernel(bg_loader_thread, "bg_loader");
}
