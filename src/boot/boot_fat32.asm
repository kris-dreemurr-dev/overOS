; boot_fat32.asm - Stage 2: ЗАГРУЗКА ЯДРА ИЗ ФАЙЛА /sys/kernel.bin (boot from file, FAT32)
;
; Подключается из boot_stage2.asm директивой %include (один блок сборки, поэтому метки
; boot_drive, gdt_desc и print берутся оттуда). Содержит:
;   enable_a20, enter_unreal   - A20 и Unreal Mode (лимит ES = 4 ГБ в реальном режиме)
;   fat_load_kernel            - MBR -> раздел FAT32 -> BPB -> путь -> цепочка кластеров -> 0x100000
;   данные и сообщения загрузчика, DAP для INT 13h
;
; Вход:  fat_load_kernel (без параметров; DL уже сохранён в [boot_drive], DS=ES=0)
; Выход: ядро лежит в физической памяти с KERNEL_PHYS. При любой ошибке — сообщение и остановка.
; Путь к ядру: строка kernel_path (регистр не важен).

; ---- параметры загрузки ----
KERNEL_PHYS     equ 0x100000        ; куда кладём kernel.bin (физический адрес, как раньше)
KERNEL_MAX      equ 0xE00000        ; максимум 14 МиБ (как в BOOTOS). Можно поднять до 0x1D00000
                                    ; (29 МиБ): linker.ld ограничивает образ+.bss адресом 0x1E00000
BOUNCE          equ 0x7E00          ; буфер INT 13h: 16 секторов (8 КиБ), 0x7E00-0x9DFF
BOUNCE_SECTORS  equ 16
DIRBUF          equ 0x5000          ; сектор каталога      (0x5000-0x57FF свободно:
FATBUF          equ 0x5200          ; сектор таблицы FAT    stage 2 кончается на 0x4FFF,
BPB_BUF         equ 0x5400          ; первый сектор раздела  VBE-буферы 0x7000/0x8000
MBR_BUF         equ 0x5600          ; сектор 0 диска (MBR)   заполняются уже после загрузки)
CFG_BUF         equ 0x6800          ; /sys/display.cfg (до 255 байт + 0) для меню VBE
CFG_MAX         equ 255
BPB_BPS         equ BPB_BUF + 0x0B  ; байт на сектор (word)
BPB_SPC         equ BPB_BUF + 0x0D  ; секторов на кластер (byte)
BPB_RSVD        equ BPB_BUF + 0x0E  ; зарезервированных секторов (word)
BPB_NFATS       equ BPB_BUF + 0x10  ; число FAT (byte)
BPB_SPF         equ BPB_BUF + 0x24  ; секторов на FAT (dword, FAT32)
BPB_ROOT        equ BPB_BUF + 0x2C  ; кластер корневого каталога (dword)


; -----------------------------------------------------------------------------
; A20 и Unreal Mode
; -----------------------------------------------------------------------------
enable_a20:
    mov ax, 0x2401                  ; способ BIOS (результат не важен)
    int 0x15
    in al, 0x92                     ; "fast A20" gate
    test al, 2
    jnz .done
    or al, 2
    and al, 0xFE                    ; бит 0 = RESET системы, его не трогаем никогда
    out 0x92, al
.done:
    ret

; enter_unreal: (пере)включает Unreal Mode — лимит ES/FS = 4 ГБ при работе в реальном режиме.
; Вызывается перед КАЖДЫМ копированием выше 1 МБ: некоторые BIOS перезагружают сегментные
; регистры внутри INT 13h и сбрасывают лимит. Сохраняет все регистры общего назначения.
enter_unreal:
    push eax
    cli
    lgdt [gdt_desc]
    mov eax, cr0
    or al, 1
    mov cr0, eax
    jmp $+2
    mov ax, 0x10
    mov fs, ax
    mov es, ax
    mov eax, cr0
    and al, 0xFE
    mov cr0, eax
    jmp 0x0000:.ok
.ok:
    xor ax, ax
    mov es, ax
    mov fs, ax
    mov ds, ax
    sti
    pop eax
    ret

; =============================================================================
; fs_load_kernel — единый тихий загрузчик /sys/kernel.bin и /sys/display.cfg
;   Перебирает разделы MBR:
;     * 0x0B / 0x0C -> FAT32
;     * 0x83        -> ext2 (magic 0xEF53 @ +1024) или btrfs ("_BHRfS_M" @ +64K)
;   В норме ничего не печатает. Вывод — только при ошибке или отсутствии ядра.
; =============================================================================
fs_load_kernel:
    mov byte [CFG_BUF], 0
    xor eax, eax
    mov bx, MBR_BUF
    call read_sector

    mov si, MBR_BUF + 446
    mov cx, 4
.scan_part:
    push cx
    push si
    mov dl, [si + 4]
    test dl, dl
    jz .next_part
    cmp dl, 0x7F                    ; служебный раздел Stage 2
    je .next_part
    mov eax, [si + 8]
    test eax, eax
    jz .next_part
    mov [part_lba], eax

    cmp dl, 0x0B
    je .do_fat
    cmp dl, 0x0C
    je .do_fat
    cmp dl, 0x83
    je .do_linux
    jmp .next_part

.do_fat:
    call fat_try_load
    jnc .ok
    jmp .next_part

.do_linux:
    call ext2_try_load
    jnc .ok
    call btrfs_try_load
    jnc .ok

.next_part:
    pop si
    pop cx
    add si, 16
    loop .scan_part

    mov si, msg_no_kernel
    jmp fat_fatal

.ok:
    pop si
    pop cx
    ret

; =============================================================================
; FAT32: загрузка /sys/kernel.bin и /sys/display.cfg (CF=0 при успехе, CF=1 иначе)
; =============================================================================
fat_try_load:
    mov eax, [part_lba]
    mov bx, BPB_BUF
    call read_sector
    cmp word [BPB_BUF + 510], 0xAA55
    jne .fail
    cmp word [BPB_BPS], 512
    jne .fail
    cmp byte [BPB_SPC], 0
    je .fail
    cmp dword [BPB_SPF], 0
    je .fail

    mov dword [fat_cached], 0xFFFFFFFF
    movzx eax, word [BPB_RSVD]
    add eax, [part_lba]
    mov [fat_lba], eax
    movzx ecx, byte [BPB_NFATS]
    imul ecx, [BPB_SPF]
    add eax, ecx
    mov [data_lba], eax

    mov si, kernel_path
    call walk_path                  ; EAX = первый кластер, EDX = размер
    jc .fail
    cmp edx, KERNEL_MAX
    ja .too_big
    call load_file
    call fat_load_config
    clc
    ret
.too_big:
    mov si, msg_fat_big
    jmp fat_fatal
.fail:
    stc
    ret

; =============================================================================
; ext2: загрузка /sys/kernel.bin и /sys/display.cfg (1K / 2K / 4K блоки)
;   Использует 0x1000:0x0000 (4 КБ) для буфера блока / таблицы косвенных блоков.
; =============================================================================
EXT2_SEG        equ 0x1000

ext2_try_load:
    ; Суперблок на смещении +1024 (part_lba + 2, 2 сектора -> BOUNCE)
    mov eax, [part_lba]
    add eax, 2
    mov bx, BOUNCE
    mov dx, 2
    call read_chunk
    cmp word [BOUNCE + 0x38], 0xEF53
    jne .fail

    mov cl, [BOUNCE + 0x18]         ; s_log_block_size (0=1K, 1=2K, 2=4K)
    cmp cl, 2
    ja .fail
    mov eax, 1024
    shl eax, cl
    mov [e2_blk_sz], eax
    shr eax, 9
    mov [e2_spb], eax               ; секторов на блок (2, 4 или 8)

    mov eax, [BOUNCE + 0x28]        ; s_inodes_per_group
    test eax, eax
    jz .fail
    mov [e2_ipg], eax

    mov word [e2_ino_sz], 128
    cmp dword [BOUNCE + 0x4C], 1    ; s_rev_level >= 1?
    jb .got_isz
    mov ax, [BOUNCE + 0x58]
    cmp ax, 128
    jb .got_isz
    mov [e2_ino_sz], ax
.got_isz:
    ; BGDT: блок 2 для 1K-блоков, блок 1 для 2K/4K
    mov eax, 1
    cmp dword [e2_blk_sz], 1024
    jne .bgdt_ok
    mov eax, 2
.bgdt_ok:
    imul eax, [e2_spb]
    add eax, [part_lba]
    mov [e2_bgdt_lba], eax

    ; Ищем /sys (от корня inode=2) -> /sys/kernel.bin
    mov eax, 2
    mov si, str_sys
    call e2_find_in_dir
    jc .fail
    mov [e2_sys_ino], eax

    mov si, str_kernel_bin
    call e2_find_in_dir
    jc .fail
    call e2_load_inode_file
    jc .fail

    ; Необязательный /sys/display.cfg
    mov eax, [e2_sys_ino]
    mov si, str_display_cfg
    call e2_find_in_dir
    jc .done
    call e2_load_cfg
.done:
    clc
    ret
.fail:
    stc
    ret

; e2_read_inode: EAX = номер inode (1-based) -> заполняет e2_ino_buf (128 байт)
e2_read_inode:
    pushad
    dec eax
    xor edx, edx
    div dword [e2_ipg]              ; EAX = group, EDX = index in group
    push edx
    ; Читаем нужный сектор BGDT (32 байта на группу -> 16 групп на сектор)
    mov ebx, eax
    shr eax, 4
    add eax, [e2_bgdt_lba]
    push ebx
    mov bx, DIRBUF
    call read_sector
    pop ebx
    and ebx, 15
    shl ebx, 5                      ; * 32
    mov eax, [DIRBUF + bx + 8]      ; bg_inode_table (номер блока)
    imul eax, [e2_spb]
    add eax, [part_lba]             ; LBA начала таблицы inode группы
    pop edx                         ; index in group
    movzx ecx, word [e2_ino_sz]
    imul edx, ecx                   ; байтовое смещение в таблице inode
    mov ecx, edx
    shr edx, 9
    add eax, edx
    and ecx, 511
    mov bx, DIRBUF
    call read_sector
    mov si, DIRBUF
    add si, cx
    mov di, e2_ino_buf
    mov cx, 64                      ; 128 байт = 64 слова
    rep movsw
    popad
    ret

; e2_find_in_dir: EAX = dir inode, DS:SI -> имя (ASCIIZ, регистр не важен)
;   out: CF=0 -> EAX = child inode; CF=1 -> не найдено
e2_find_in_dir:
    mov [e2_want_name], si
    call e2_read_inode
    ; Обходим прямые блоки каталога i_block[0..11]
    mov cx, 12
    mov bp, e2_ino_buf + 40
.dir_blk:
    mov eax, [bp]
    test eax, eax
    jz .next_blk
    push cx
    push bp
    imul eax, [e2_spb]
    add eax, [part_lba]
    mov dx, [e2_spb]
    mov bx, BOUNCE
    call read_chunk                 ; весь блок каталога (<= 4 КБ) в BOUNCE

    mov di, BOUNCE
    mov cx, [e2_blk_sz]
.de_loop:
    cmp cx, 8
    jb .blk_end
    mov ax, [di + 4]                ; rec_len
    cmp ax, 8
    jb .blk_end
    cmp dword [di], 0               ; inode == 0 -> пустая запись
    je .de_next
    movzx bx, byte [di + 6]         ; name_len
    test bx, bx
    jz .de_next
    push di
    push cx
    push ax
    lea di, [di + 8]                ; имя в dirent
    mov si, [e2_want_name]
    call str_ieq_len                ; DS:SI (ASCIIZ) == ES:DI (len BX)?
    pop ax
    pop cx
    pop di
    jc .de_next
    ; Нашли!
    mov eax, [di]
    pop bp
    pop cx
    clc
    ret
.de_next:
    add di, ax
    sub cx, ax
    ja .de_loop
.blk_end:
    pop bp
    pop cx
.next_blk:
    add bp, 4
    loop .dir_blk
    stc
    ret

; e2_load_inode_file: EAX = file inode -> загружает в KERNEL_PHYS
e2_load_inode_file:
    call e2_read_inode
    mov edx, [e2_ino_buf + 4]       ; i_size
    test edx, edx
    jz .fail
    cmp edx, KERNEL_MAX
    ja .too_big
    add edx, 511
    shr edx, 9
    mov [secs_left], edx
    mov dword [hi_dest], KERNEL_PHYS

    ; 1. Прямые блоки i_block[0..11]
    mov cx, 12
    mov si, e2_ino_buf + 40
.direct:
    cmp dword [secs_left], 0
    je .done
    mov eax, [si]
    call e2_load_block
    add si, 4
    loop .direct

    ; 2. Одинарный косвенный блок i_block[12] (покрывает до 4 МиБ при 4K блоках)
    cmp dword [secs_left], 0
    je .done
    mov eax, [e2_ino_buf + 40 + 48]
    test eax, eax
    jz .fail
    imul eax, [e2_spb]
    add eax, [part_lba]
    mov dx, [e2_spb]
    push es
    mov bx, EXT2_SEG
    mov es, bx
    xor bx, bx
    call read_chunk_es              ; таблица указателей блоков -> EXT2_SEG:0000
    pop es

    mov ecx, [e2_blk_sz]
    shr ecx, 2                      ; число записей (256 / 512 / 1024)
    xor si, si
.ind_loop:
    cmp dword [secs_left], 0
    je .done
    push es
    mov ax, EXT2_SEG
    mov es, ax
    mov eax, [es:si]
    pop es
    call e2_load_block
    add si, 4
    dec ecx
    jnz .ind_loop

.done:
    cmp dword [secs_left], 0
    jne .fail
    clc
    ret
.too_big:
    mov si, msg_fat_big
    jmp fat_fatal
.fail:
    stc
    ret

; e2_load_block: EAX = номер блока -> читает min(e2_spb, secs_left) секторов и copy_up
e2_load_block:
    pushad
    test eax, eax
    jz .zero_blk
    imul eax, [e2_spb]
    add eax, [part_lba]
    mov edx, [e2_spb]
    cmp edx, [secs_left]
    jbe .n_ok
    mov edx, [secs_left]
.n_ok:
    mov bx, BOUNCE
    call read_chunk
    call copy_up
    sub [secs_left], edx
.zero_blk:
    popad
    ret

; e2_load_cfg: EAX = inode /sys/display.cfg -> первый сектор в CFG_BUF
e2_load_cfg:
    call e2_read_inode
    mov edx, [e2_ino_buf + 4]
    test edx, edx
    jz .none
    mov eax, [e2_ino_buf + 40]      ; первый прямой блок
    test eax, eax
    jz .none
    imul eax, [e2_spb]
    add eax, [part_lba]
    mov bx, CFG_BUF
    call read_sector
    cmp edx, CFG_MAX
    jbe .term
    mov edx, CFG_MAX
.term:
    mov byte [CFG_BUF + edx], 0
.none:
    ret

; =============================================================================
; btrfs: загрузка /sys/kernel.bin и /sys/display.cfg (суперблок @ +64K, лист 16K)
;   Лист 16 КБ читаем в EXT2_SEG:0000 (0x10000..0x13FFF).
; =============================================================================
btrfs_try_load:
    ; Суперблок на смещении +64 КБ (part_lba + 128)
    mov eax, [part_lba]
    add eax, 128
    mov bx, BOUNCE
    call read_sector
    cmp dword [BOUNCE + 0x40], 0x5248425F   ; "_BHR"
    jne .fail
    cmp dword [BOUNCE + 0x44], 0x4D5F5366   ; "fS_M"
    jne .fail

    ; Читаем Root Tree (16 КБ = 32 сектора) -> EXT2_SEG:0000
    mov eax, [BOUNCE + 0x50]        ; root_tree_addr (low 32)
    shr eax, 9
    add eax, [part_lba]
    call bt_read_leaf

    ; Ищем BTRFS_ROOT_ITEM_KEY (objectid=5, type=132) -> fs_tree_addr (+176)
    push es
    mov ax, EXT2_SEG
    mov es, ax
    mov ecx, [es:96]                ; nritems
    mov si, 101                     ; начало массива btrfs_item_t (по 25 байт)
.rt_loop:
    test ecx, ecx
    jz .rt_fail
    cmp dword [es:si], 5            ; objectid == 5 (FS_TREE)
    jne .rt_next
    cmp byte [es:si + 8], 132       ; type == BTRFS_ROOT_ITEM_KEY
    jne .rt_next
    mov bx, [es:si + 17]            ; data_offset (relative to header end 101)
    mov eax, [es:bx + 101 + 176]    ; fs_tree_addr (low 32)
    pop es
    jmp .got_fs_tree
.rt_next:
    add si, 25
    dec ecx
    jmp .rt_loop
.rt_fail:
    pop es
.fail:
    stc
    ret

.got_fs_tree:
    shr eax, 9
    add eax, [part_lba]
    call bt_read_leaf               ; FS Tree лист 16 КБ -> EXT2_SEG:0000

    ; 1. / (ino=256) -> "sys"
    mov eax, 256
    mov si, str_sys
    call bt_find_dir
    jc .fail
    mov [e2_sys_ino], eax

    ; 2. /sys -> "kernel.bin"
    mov si, str_kernel_bin
    call bt_find_dir
    jc .fail
    call bt_load_extent
    jc .fail

    ; 3. Необязательный /sys/display.cfg
    mov eax, [e2_sys_ino]
    mov si, str_display_cfg
    call bt_find_dir
    jc .done
    call bt_load_cfg
.done:
    clc
    ret

; bt_read_leaf: EAX = LBA начала 16-КБ листа -> читает 32 сектора в EXT2_SEG:0000
bt_read_leaf:
    pushad
    push es
    mov bx, EXT2_SEG
    mov es, bx
    xor bx, bx
    mov dx, 16
    call read_chunk_es
    add eax, 16
    mov bx, 8192
    mov dx, 16
    call read_chunk_es
    pop es
    popad
    ret

; bt_find_dir: EAX = parent ino, DS:SI -> имя (ASCIIZ) -> CF=0, EAX = child ino
bt_find_dir:
    push es
    mov [e2_want_name], si
    mov edx, eax
    mov ax, EXT2_SEG
    mov es, ax
    mov ecx, [es:96]                ; nritems
    mov si, 101
.loop:
    test ecx, ecx
    jz .not_found
    cmp [es:si], edx                ; key.objectid == parent_ino
    jne .next
    mov al, [es:si + 8]             ; key.type
    cmp al, 84                      ; DIR_ITEM
    je .chk
    cmp al, 96                      ; DIR_INDEX
    jne .next
.chk:
    mov di, [es:si + 17]            ; data_offset
    add di, 101
    mov bx, [es:di + 27]            ; name_len
    push di
    push si
    push ecx
    add di, 30                      ; имя начинается с +30
    mov si, [e2_want_name]
    call str_ieq_len
    pop ecx
    pop si
    pop di
    jc .next
    mov eax, [es:di]                ; location.objectid
    pop es
    clc
    ret
.next:
    add si, 25
    dec ecx
    jmp .loop
.not_found:
    pop es
    stc
    ret

; bt_load_extent: EAX = file ino -> загружает EXTENT_DATA в KERNEL_PHYS
bt_load_extent:
    push es
    mov edx, eax
    mov ax, EXT2_SEG
    mov es, ax
    mov ecx, [es:96]
    mov si, 101
.loop:
    test ecx, ecx
    jz .fail
    cmp [es:si], edx
    jne .next
    cmp byte [es:si + 8], 108       ; EXTENT_DATA
    jne .next
    mov di, [es:si + 17]
    add di, 101
    cmp byte [es:di + 20], 1        ; regular extent (1)
    jne .next
    mov eax, [es:di + 21]           ; disk_bytenr (low 32)
    mov ebx, [es:di + 45]           ; num_bytes (low 32)
    pop es
    test ebx, ebx
    jz .fail_no_pop
    cmp ebx, KERNEL_MAX
    ja .too_big
    shr eax, 9
    add eax, [part_lba]             ; LBA начала файла
    add ebx, 511
    shr ebx, 9
    mov [secs_left], ebx
    mov dword [hi_dest], KERNEL_PHYS
.rd:
    cmp dword [secs_left], 0
    je .ok
    mov edx, [secs_left]
    cmp edx, BOUNCE_SECTORS
    jbe .n_ok
    mov edx, BOUNCE_SECTORS
.n_ok:
    mov bx, BOUNCE
    call read_chunk
    call copy_up
    add eax, edx
    sub [secs_left], edx
    jmp .rd
.ok:
    clc
    ret
.next:
    add si, 25
    dec ecx
    jmp .loop
.fail:
    pop es
.fail_no_pop:
    stc
    ret
.too_big:
    mov si, msg_fat_big
    jmp fat_fatal

; bt_load_cfg: EAX = ino /sys/display.cfg -> CFG_BUF
bt_load_cfg:
    push es
    mov edx, eax
    mov ax, EXT2_SEG
    mov es, ax
    mov ecx, [es:96]
    mov si, 101
.loop:
    test ecx, ecx
    jz .done
    cmp [es:si], edx
    jne .next
    cmp byte [es:si + 8], 108
    jne .next
    mov di, [es:si + 17]
    add di, 101
    mov al, [es:di + 20]
    cmp al, 0                       ; inline extent
    je .inline
    cmp al, 1                       ; regular extent
    jne .done
    mov eax, [es:di + 21]
    mov edx, [es:di + 45]
    pop es
    shr eax, 9
    add eax, [part_lba]
    mov bx, CFG_BUF
    call read_sector
    cmp edx, CFG_MAX
    jbe .term
    mov edx, CFG_MAX
.term:
    mov byte [CFG_BUF + edx], 0
    ret
.inline:
    mov cx, [es:di + 8]             ; ram_bytes
    cmp cx, CFG_MAX
    jbe .cp_ok
    mov cx, CFG_MAX
.cp_ok:
    mov bx, CFG_BUF
    add di, 21
.cp:
    test cx, cx
    jz .cp_end
    mov al, [es:di]
    mov [bx], al
    inc di
    inc bx
    dec cx
    jmp .cp
.cp_end:
    mov byte [bx], 0
    pop es
    ret
.next:
    add si, 25
    dec ecx
    jmp .loop
.done:
    pop es
    ret

; str_ieq_len: сравнение DS:SI (ASCIIZ) с ES:DI длиной BX (без учёта регистра)
;   out: CF=0 равны, CF=1 разные
str_ieq_len:
    push ax
    push bx
    push si
    push di
.cmp:
    test bx, bx
    jz .end_target
    mov al, [si]
    test al, al
    jz .neq
    mov ah, [es:di]
    cmp al, 'A'
    jb .a1
    cmp al, 'Z'
    ja .a1
    add al, 0x20
.a1:
    cmp ah, 'A'
    jb .a2
    cmp ah, 'Z'
    ja .a2
    add ah, 0x20
.a2:
    cmp al, ah
    jne .neq
    inc si
    inc di
    dec bx
    jmp .cmp
.end_target:
    cmp byte [si], 0
    jne .neq
    pop di
    pop si
    pop bx
    pop ax
    clc
    ret
.neq:
    pop di
    pop si
    pop bx
    pop ax
    stc
    ret

; read_chunk_es: прочитать DX секторов (1..16) в ES:BX (in: EAX = LBA)
read_chunk_es:
    pushad
    mov [dap_lba], eax
    mov [dap_off], bx
    mov ax, es
    mov [dap_seg], ax
    mov [dap_cnt], dx
    mov ah, 0x42
    mov dl, [boot_drive]
    mov si, dap
    int 0x13
    mov word [dap_seg], 0
    jc fat_disk_fail
    popad
    ret

fat_truncated:
    mov si, msg_fat_trunc
    jmp fat_fatal
fat_disk_fail:
    mov si, msg_fat_disk
fat_fatal:
    call print
    cli
.halt:
    hlt
    jmp .halt

; fat_load_config: первый сектор /sys/display.cfg -> CFG_BUF строкой с нулём.
;   Файла нет (или он пуст) — CFG_BUF[0] = 0, ошибкой это не считается:
;   тогда меню выбирает режим само. Зовётся после fat_load_kernel (BPB уже разобран).
fat_load_config:
    mov byte [CFG_BUF], 0
    mov si, cfg_path
    call walk_path
    jc .none
    test edx, edx
    jz .none
    cmp eax, 2                      ; пустой файл может не иметь кластера
    jb .none
    push edx
    call cluster_to_lba
    mov bx, CFG_BUF
    call read_sector
    pop edx
    cmp edx, CFG_MAX
    jbe .term
    mov edx, CFG_MAX
.term:
    mov byte [CFG_BUF + edx], 0
.none:
    ret

; walk_path: разбор пути вида "/sys/kernel.bin"
;   in : DS:SI -> путь (строка с нулём в конце)
;   out: CF=0 -> EAX = первый кластер последнего компонента, EDX = его размер
;        CF=1 -> какой-то компонент не найден
walk_path:
    mov eax, [BPB_ROOT]             ; начинаем с корневого каталога
.component:
    cmp byte [si], '/'
    jne .parse
    inc si                          ; пропускаем разделители '/'
    jmp .component
.parse:
    cmp byte [si], 0
    je .end                         ; путь закончился
    call name_to_83                 ; name83 <- следующий компонент, SI -> его конец
    push si
    mov si, name83
    call find_entry                 ; ищем его в каталоге EAX
    pop si
    jc .fail
    jmp .component                  ; EAX — теперь каталог для следующего компонента
.end:
    clc
    ret
.fail:
    stc
    ret

; name_to_83: компонент пути по DS:SI -> 11-байтное имя 8.3 (заглавные, добито пробелами) в name83.
;   После вызова SI указывает на '/' или на завершающий 0. EAX не меняется.
;   (FAT хранит короткие имена в верхнем регистре, поэтому поиск не зависит от регистра.)
name_to_83:
    push di
    push cx
    push bx
    mov di, name83
    mov cx, 11
.pad:
    mov byte [di], ' '
    inc di
    loop .pad
    mov di, name83                  ; DI — куда писать следующий символ
    mov cx, 8                       ; сколько места осталось в текущей части (имя, затем расширение)
.chr:
    mov bl, [si]
    test bl, bl
    jz .done
    cmp bl, '/'
    je .done
    inc si
    cmp bl, '.'
    jne .plain
    mov di, name83 + 8              ; '.' -> переходим к расширению
    mov cx, 3
    jmp .chr
.plain:
    cmp bl, 'a'
    jb .store
    cmp bl, 'z'
    ja .store
    sub bl, 0x20                    ; в верхний регистр
.store:
    test cx, cx
    jz .chr                         ; часть заполнена: лишние символы отбрасываем
    mov [di], bl
    inc di
    dec cx
    jmp .chr
.done:
    pop bx
    pop cx
    pop di
    ret

; find_entry: поиск 8.3-имени в каталоге
;   in : EAX = первый кластер каталога, DS:SI -> 11-байтное имя
;   out: CF=0 найдено -> EAX = первый кластер записи, EDX = размер файла
;        CF=1 не найдено
find_entry:
    mov [fe_name], si
.next_cluster:
    mov [fe_clu], eax
    call cluster_to_lba             ; EAX = LBA первого сектора кластера
    movzx ecx, byte [BPB_SPC]       ; секторов осталось в этом кластере
.next_sector:
    mov bx, DIRBUF
    call read_sector                ; сектор EAX -> DS:BX (все регистры сохраняются)
    mov di, DIRBUF
    mov dx, 16                      ; 512 / 32 записей в секторе
.entry:
    mov bl, [di]
    test bl, bl
    jz .not_found                   ; 0x00 = больше записей в каталоге нет
    cmp bl, 0xE5
    je .skip                        ; удалено
    cmp byte [di + 0x0B], 0x0F
    je .skip                        ; фрагмент длинного имени (LFN)
    push di
    push ecx
    mov si, [fe_name]
    mov cx, 11
    repe cmpsb                      ; сравниваем [DS:SI] и [ES:DI], 11 байт (ES = 0)
    pop ecx                         ; (pop флаги не трогает)
    pop di
    je .found
.skip:
    add di, 32
    dec dx
    jnz .entry
    inc eax                         ; следующий сектор кластера
    dec ecx
    jnz .next_sector
    mov eax, [fe_clu]               ; кластер закончился -> идём по цепочке FAT
    call next_cluster
    jnc .next_cluster
.not_found:
    stc
    ret
.found:
    movzx eax, word [di + 0x14]     ; первый кластер, старшие 16 бит
    shl eax, 16
    mov ax, [di + 0x1A]             ; первый кластер, младшие 16 бит
    mov edx, [di + 0x1C]            ; размер файла
    clc
    ret

; load_file: загрузить файл по цепочке кластеров в KERNEL_PHYS (1 МиБ и выше)
;   in : EAX = первый кластер, EDX = размер в байтах
;   За один раз читается до 16 секторов (кусок кластера) в BOUNCE и сразу копируется вверх.
load_file:
    add edx, 511
    shr edx, 9                      ; секторов = ceil(размер / 512)
    mov [secs_left], edx
    mov dword [hi_dest], KERNEL_PHYS
.cluster:
    mov [lf_clu], eax
    call cluster_to_lba             ; EAX = LBA первого сектора кластера
    movzx ecx, byte [BPB_SPC]       ; секторов осталось в кластере
.chunk:
    cmp dword [secs_left], 0
    je .done
    mov edx, ecx                    ; n = min(осталось в кластере, осталось в файле, 16)
    cmp edx, BOUNCE_SECTORS
    jbe .n1
    mov edx, BOUNCE_SECTORS
.n1:
    cmp edx, [secs_left]
    jbe .n2
    mov edx, [secs_left]
.n2:
    mov bx, BOUNCE
    call read_chunk                 ; EAX = LBA, BX = куда, DX = сколько секторов
    call copy_up                    ; DX секторов из BOUNCE -> [hi_dest]
    add eax, edx
    sub ecx, edx
    sub [secs_left], edx
    test ecx, ecx
    jnz .chunk                      ; в кластере ещё есть секторы
    cmp dword [secs_left], 0
    je .done
    mov eax, [lf_clu]
    call next_cluster               ; следующий кластер файла
    jnc .cluster
    jmp fat_truncated               ; цепочка кончилась, а файл ещё не закончился
.done:
    ret

; copy_up: скопировать DX секторов (<= 16) из BOUNCE в физический адрес [hi_dest] и сдвинуть его.
;   Перед копированием заново включается Unreal Mode. Сохраняет все регистры.
copy_up:
    pushad
    call enter_unreal
    cli                             ; между включением Unreal Mode и копией прерывания не нужны
    mov edi, [hi_dest]
    mov esi, BOUNCE
    movzx ecx, dx
    shl ecx, 7                      ; секторов * 512 / 4 = двойных слов
    a32 rep movsd                   ; DS:ESI -> ES:EDI (лимит ES = 4 ГБ)
    mov [hi_dest], edi
    sti
    popad
    ret

; cluster_to_lba: EAX = номер кластера -> EAX = абсолютный LBA его первого сектора
cluster_to_lba:
    push ecx
    sub eax, 2
    movzx ecx, byte [BPB_SPC]
    imul eax, ecx
    add eax, [data_lba]
    pop ecx
    ret

; next_cluster: EAX = кластер -> EAX = следующий кластер цепочки FAT
;   CF=1, если цепочка закончилась (EAX >= 0x0FFFFFF8)
next_cluster:
    push ebx
    push edx
    mov edx, eax
    shr eax, 7                      ; 128 записей FAT32 в секторе
    add eax, [fat_lba]
    cmp eax, [fat_cached]
    je .cached
    mov [fat_cached], eax
    mov bx, FATBUF
    call read_sector
.cached:
    and edx, 127
    mov eax, [FATBUF + edx * 4]
    and eax, 0x0FFFFFFF             ; FAT32 использует только 28 бит
    cmp eax, 0x0FFFFFF8
    cmc                             ; CF=1, когда EAX >= 0x0FFFFFF8
    pop edx
    pop ebx
    ret

; read_sector: прочитать ОДИН сектор (INT 13h ext) в DS:BX.  in: EAX = абсолютный LBA
;   Сохраняет все регистры. При ошибке диска — сообщение и остановка.
read_sector:
    push dx
    mov dx, 1
    call read_chunk
    pop dx
    ret

; read_chunk: прочитать DX секторов (1..16) в DS:BX.  in: EAX = абсолютный LBA
;   Сохраняет все регистры.
read_chunk:
    pushad
    mov [dap_lba], eax
    mov [dap_off], bx
    mov [dap_cnt], dx
    mov ah, 0x42
    mov dl, [boot_drive]
    mov si, dap
    int 0x13
    jc fat_disk_fail
    popad
    ret

; ---- данные FAT32-загрузчика ----
; --- FAT32 loader ---
part_lba:        dd 0               ; LBA начала раздела FAT32 (из MBR)
fat_lba:         dd 0               ; LBA первой FAT
data_lba:        dd 0               ; LBA кластера №2
fat_cached:      dd 0xFFFFFFFF      ; LBA сектора FAT, который сейчас лежит в FATBUF
fe_name:         dw 0
fe_clu:          dd 0
lf_clu:          dd 0
secs_left:       dd 0               ; сколько секторов файла осталось прочитать
hi_dest:         dd 0               ; следующий свободный адрес выше 1 МиБ
name83:          times 11 db ' '

kernel_path:     db "/sys/kernel.bin", 0   ; <- путь к ядру (регистр не важен)
cfg_path:        db "/sys/display.cfg", 0  ; разрешение экрана, которое выбрали в overSettings
str_sys:         db "sys", 0
str_kernel_bin:  db "kernel.bin", 0
str_display_cfg: db "display.cfg", 0

e2_blk_sz:       dd 0
e2_spb:          dd 0
e2_ipg:          dd 0
e2_bgdt_lba:     dd 0
e2_sys_ino:      dd 0
e2_ino_sz:       dw 128
e2_want_name:    dw 0
e2_ino_buf:      times 128 db 0

msg_no_kernel:   db "[ boot ] ERROR: /sys/kernel.bin not found (FAT32/ext2/btrfs)", 13, 10, 0
msg_fat_big:     db "[ boot ] ERROR: kernel.bin is too big (max 14 MiB)", 13, 10, 0
msg_fat_trunc:   db "[ boot ] ERROR: kernel.bin truncated", 13, 10, 0
msg_fat_disk:    db "[ boot ] ERROR: disk read failed", 13, 10, 0

align 4
dap:
    db 0x10
    db 0
dap_cnt:
    dw 1                ; сколько секторов читать (ставит read_chunk)
dap_off:
    dw BOUNCE           ; смещение буфера
dap_seg:
    dw 0x0000           ; сегмент буфера
dap_lba:
    dq 0                ; LBA (ставит read_chunk)
