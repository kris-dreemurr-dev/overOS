# ==============================================================================
# overOS Master Makefile
# Архитектура: x86_64 Bare-Metal (64-bit Long Mode, Two-Stage MBR + FAT32, ядро грузится ФАЙЛОМ /sys/KERNEL.BIN)
# ==============================================================================

BUILD_DIR    := build
SRC_DIR      := src

ifeq ($(filter -j%,$(MAKEFLAGS)),)
MAKEFLAGS += -j$(shell nproc 2>/dev/null || echo 1)
endif

CC    := gcc
LD    := ld
NASM  := nasm

# Флаги компиляции 64-битного ядра и программ overOS
CFLAGS       := -m64 -std=c99 -ffreestanding -fno-pic -fno-pie -fno-stack-protector \
                -mno-red-zone -mcmodel=kernel -U_FORTIFY_SOURCE -O2 -fno-strict-aliasing -Wall -Wextra
CFLAGS       += -I$(SRC_DIR)/libs/common
CFLAGS_MOD   := -m64 -std=c99 -ffreestanding -fPIE -fvisibility=hidden -fno-plt \
                -fno-stack-protector -mno-red-zone -U_FORTIFY_SOURCE -O2 -Wall -Wextra \
                -mgeneral-regs-only -mno-sse -mno-sse2 -mno-mmx
LDFLAGS_MOD  := -m elf_x86_64 -T $(SRC_DIR)/modules/module.ld -z max-page-size=4096 --emit-relocs -no-pie
CFLAGS_LL    := -m64 -std=c99 -ffreestanding -fPIE -fvisibility=hidden -fno-plt -fno-builtin \
                -fno-stack-protector -mno-red-zone -U_FORTIFY_SOURCE -O2 -Wall -Wextra \
                -I$(SRC_DIR)/libs -I$(SRC_DIR)/libs/common
LDFLAGS_LL   := -m elf_x86_64 -T $(SRC_DIR)/libs/lib.ld -z max-page-size=4096 --emit-relocs -no-pie
CFLAGS_PROG  := -m64 -std=c99 -ffreestanding -fno-pic -fno-pie -fno-stack-protector \
                -mno-red-zone -mcmodel=large -O2 -Wall -Wextra \
                -I$(SRC_DIR)/drivers -I$(SRC_DIR)/kernel -I$(SRC_DIR)/libs -I$(SRC_DIR)/libs/common

LDFLAGS      := -m elf_x86_64 -T linker.ld --oformat binary -no-pie
PROG_LDFLAGS := -m elf_x86_64 -T user.ld --oformat binary -no-pie

DISK_IMG     := $(BUILD_DIR)/os.img
PART_IMG     := $(BUILD_DIR)/fat32_part.img
IMAGE_ASSETS := $(wildcard $(SRC_DIR)/files/icons/*.svg $(SRC_DIR)/files/image/*.bmp $(SRC_DIR)/files/image/*.png \
                        $(SRC_DIR)/files/sound/*.wav $(SRC_DIR)/files/sound/*.mp3 \
                        $(SRC_DIR)/files/video/*.mp4)
# Режим загрузки на USB-флешке:
#   installer — Live-установщик в ОЗУ (копирует sysroot.ovr в RAM, выбор ФС FAT32/ext2/btrfs, размера и пакетов -> OOBE)
#   oobe      — только первоначальная настройка (OOBE)
#   ready     — чистая готовая ОС (Europe/Moscow, пользователь admin, пароль 123)
BOOT_MODE       ?= oobe
WITH_OFFICIAL_TG ?= 1
ifeq ($(BOOT_MODE),installer)
ifeq ($(WITH_OFFICIAL_TG),1)
PART_SIZE_MB    ?= 448
else
PART_SIZE_MB    ?= 64
endif
else
PART_SIZE_MB    ?= 1024
endif
INSTALL_MODULES ?= $(MODULES)
INSTALL_PROGS   ?= $(filter-out sh login,$(patsubst $(PROG_DIR)/%.c,%,$(PROG_SRCS)))
WITH_DOOM       ?= 1
WITH_QUAKE      ?= 1
ROOT_PASS       ?=
ifeq ($(BOOT_MODE),ready)
OS_USER         ?= admin
OS_PASS         ?= 123
else
OS_USER         ?=
OS_PASS         ?=
endif

compile-commands:
	@python3 tools/gen_compile_commands.py

.DEFAULT_GOAL := all

ACCOUNTS_STAMP := $(BUILD_DIR)/.accounts

$(ACCOUNTS_STAMP): FORCE
	@mkdir -p $(BUILD_DIR)
	@printf '%s|%s|%s|%s|%s|%s|%s|%s|%s|%s\n' "$(BOOT_MODE)" "$(ROOT_PASS)" "$(OS_USER)" "$(OS_PASS)" \
	    "$(PART_SIZE_MB)" "$(WITH_DOOM)" "$(WITH_QUAKE)" "$(WITH_DESKTOP)" \
	    "$(INSTALL_MODULES)" "$(INSTALL_PROGS)" > $@.tmp
	@cmp -s $@.tmp $@ 2>/dev/null || mv $@.tmp $@
	@rm -f $@.tmp

# ==============================================================================
# СИСТЕМНЫЕ МОДУЛИ (.SYS, Ring 0) И ПЕРЕЗАГРУЖАЕМЫЕ ДРАЙВЕРЫ (.DRV)
# ==============================================================================
MODULES     := mc redactor memedit cloak
LIBS        := libc libm ffmpeg libgfx libui
UI_FONT_TTF ?= $(SRC_DIR)/font/Inter_18pt-Bold.ttf

LIBS_DIR     := $(SRC_DIR)/libs
LIBC_SRC     := $(LIBS_DIR)/libc/libc.c
LIBM_SRC     := $(LIBS_DIR)/libm/libm.c
LIBGFX_SRC   := $(LIBS_DIR)/libgfx/libgfx.c $(LIBS_DIR)/libgfx/ttf.c $(LIBS_DIR)/libgfx/svg.c
LIBUI_SRC    := $(LIBS_DIR)/libui/libui.c $(LIBS_DIR)/libui/ui.c $(LIBS_DIR)/libgfx/ttf.c $(LIBS_DIR)/libgfx/svg.c
FFMPEG_DIR   := $(LIBS_DIR)/ffmpeg
FFMPEG_SRC   := $(FFMPEG_DIR)/avshim.c $(FFMPEG_DIR)/ffsys.c $(FFMPEG_DIR)/ovcc \
                $(FFMPEG_DIR)/av.h $(FFMPEG_DIR)/limiter.h \
                $(wildcard $(FFMPEG_DIR)/include/*.h) \
                $(wildcard $(FFMPEG_DIR)/include/sys/*.h) \
                $(wildcard $(FFMPEG_DIR)/patches/*.patch) \
                $(LIBC_SRC) $(LIBM_SRC)
LIB_BINS    := $(patsubst %, $(BUILD_DIR)/%.ll, $(LIBS))
MODULE_BINS := $(patsubst %, $(BUILD_DIR)/%.sys, $(MODULES))

# Перезагружаемые драйверы (/drivers/*.drv)
NET_DRV_DIR   := $(SRC_DIR)/modules/net_drv
NET_DRV_BIN   := $(NET_DRV_DIR)/net.drv

AUDIO_DRV_DIR := $(SRC_DIR)/modules/audio_drv
AUDIO_DRV_BIN := $(AUDIO_DRV_DIR)/audio.drv

# ==============================================================================
# ПОЛЬЗОВАТЕЛЬСКИЕ ПРОГРАММЫ (.PRG, Ring 3)
# ==============================================================================
PROG_DIR    := $(SRC_DIR)/programs
PROG_SRCS   := $(wildcard $(PROG_DIR)/*.c)
PROG_BINS   := $(patsubst $(PROG_DIR)/%.c, $(BUILD_DIR)/%.prg, $(PROG_SRCS))

DOOM_DIR    := $(SRC_DIR)/files/progs/DOOM
DOOM_PRG    := $(DOOM_DIR)/DOOM.PRG
DOOM_WAD    := $(DOOM_DIR)/DOOM1.WAD

QUAKE_DIR   := $(SRC_DIR)/files/progs/Quake
QUAKE_PRG   := $(QUAKE_DIR)/QUAKE.PRG
QUAKE_PAK   := $(QUAKE_DIR)/pak0.pak

DESKTOP_DIR := $(SRC_DIR)/files/progs/Desktop
DESKTOP_PRG := $(DESKTOP_DIR)/desktop.prg
WITH_DESKTOP ?= 1

OVERFILES_DIR := $(SRC_DIR)/files/progs/overFiles
OVERFILES_PRG := $(OVERFILES_DIR)/ovfiles.prg

NOTEPAD_DIR := $(SRC_DIR)/files/progs/notepad
NOTEPAD_PRG := $(NOTEPAD_DIR)/notepad.prg

OVERIMAGES_DIR := $(SRC_DIR)/files/progs/overImages
OVERIMAGES_PRG := $(OVERIMAGES_DIR)/ovimage.prg

OVPLAYER_DIR := $(SRC_DIR)/files/progs/overPlayer
OVPLAYER_PRG := $(OVPLAYER_DIR)/ovplayer.prg

OVTASK_DIR := $(SRC_DIR)/files/progs/overTask
OVTASK_PRG := $(OVTASK_DIR)/ovtask.prg

OVMARK_DIR := $(SRC_DIR)/files/progs/overMark
OVMARK_PRG := $(OVMARK_DIR)/overmark.prg

OVINFO_DIR := $(SRC_DIR)/files/progs/overInfo
OVINFO_PRG := $(OVINFO_DIR)/overinfo.prg
OVMC_DIR   := $(SRC_DIR)/files/progs/overMC
OVMC_PRG   := $(OVMC_DIR)/overmc.prg

OVTERM_DIR := $(SRC_DIR)/files/progs/overTerm
OVTERM_PRG := $(OVTERM_DIR)/ovterm.prg

OVSET_DIR := $(SRC_DIR)/files/progs/overSettings
OVSET_PRG := $(OVSET_DIR)/ovsettings.prg

OVDRV_DIR := $(SRC_DIR)/files/progs/ovdrv
OVDRV_PRG := $(OVDRV_DIR)/ovdrv.prg

OVERWEB_DIR := $(SRC_DIR)/files/progs/overWeb
OVERWEB_PRG := $(OVERWEB_DIR)/OVERWEB.PRG

OVCRAFT_DIR := $(SRC_DIR)/files/progs/overCraft
OVCRAFT_PRG := $(OVCRAFT_DIR)/ovcraft.prg
OVCRAFT_LL  := $(OVCRAFT_DIR)/ovengine.ll
OVCRAFT_RES := $(shell find $(OVCRAFT_DIR)/resources -type f 2>/dev/null)

# ==============================================================================
# ИСХОДНЫЕ ФАЙЛЫ ЯДРА
# ==============================================================================
C_SRC   := $(SRC_DIR)/kernel/kernel.c \
           $(SRC_DIR)/kernel/loader_kernel.c \
           $(SRC_DIR)/kernel/main.c \
           $(SRC_DIR)/kernel/cpu.c \
           $(SRC_DIR)/kernel/hwinfo.c \
           $(SRC_DIR)/kernel/smp.c \
           $(SRC_DIR)/kernel/tty.c \
           $(SRC_DIR)/kernel/sched.c \
           $(SRC_DIR)/kernel/user_mode.c \
           $(SRC_DIR)/kernel/linux_abi.c \
           $(SRC_DIR)/kernel/linux_wayland.c \
           $(SRC_DIR)/kernel/sys_loader.c \
           $(SRC_DIR)/kernel/prog_loader.c \
           $(SRC_DIR)/kernel/bsod.c \
           $(SRC_DIR)/kernel/keyboard.c \
           $(SRC_DIR)/kernel/sha256.c \
           $(SRC_DIR)/kernel/users.c \
           $(SRC_DIR)/kernel/login.c \
           $(SRC_DIR)/kernel/ipc.c \
           $(SRC_DIR)/kernel/lib_loader.c \
           $(SRC_DIR)/kernel/notify.c \
           $(SRC_DIR)/memory/pmm.c \
           $(SRC_DIR)/memory/vmm.c \
           $(SRC_DIR)/font/fontdata_ru_8x16.c \
           $(SRC_DIR)/drivers/acpi.c \
           $(SRC_DIR)/drivers/display.c \
           $(SRC_DIR)/drivers/igpu.c \
           $(SRC_DIR)/drivers/pci.c \
           $(SRC_DIR)/drivers/ethernet.c \
           $(SRC_DIR)/drivers/hda.c \
           $(SRC_DIR)/drivers/mouse.c \
           $(SRC_DIR)/drivers/blk.c \
           $(SRC_DIR)/drivers/usb/usb.c \
           $(SRC_DIR)/drivers/usb/ehci.c \
           $(SRC_DIR)/drivers/usb/ehci-msc.c \
           $(SRC_DIR)/drivers/usb/xhci.c \
           $(SRC_DIR)/drivers/usb/xhci-msc.c \
           $(SRC_DIR)/drivers/usb/xhci-hid.c \
           $(SRC_DIR)/drivers/usb/hid.c \
           $(SRC_DIR)/fs/fat32.c \
           $(SRC_DIR)/fs/mount.c \
           $(SRC_DIR)/fs/ext2.c \
           $(SRC_DIR)/fs/btrfs.c \
           $(SRC_DIR)/fs/vfs.c \
           $(SRC_DIR)/fs/devfs.c \
           $(SRC_DIR)/fs/fs.c \
           $(SRC_DIR)/kernel/live_installer.c

OBJS    := $(BUILD_DIR)/entry_kernel.o \
           $(BUILD_DIR)/switch.o \
           $(BUILD_DIR)/interrupts.o \
           $(BUILD_DIR)/ap_boot.o \
           $(filter %.o, $(C_SRC:$(SRC_DIR)/%.c=$(BUILD_DIR)/%.o))

# ==============================================================================
# ГЛАВНЫЕ ЦЕЛИ
# ==============================================================================
all: $(DISK_IMG) compile_commands.json

compile_commands.json: tools/gen_compile_commands.py FORCE
	@python3 tools/gen_compile_commands.py >/dev/null

modules: $(MODULE_BINS)

libs: $(LIB_BINS)

progs: $(PROG_BINS)

# ------------------------------------------------------------------------------
# Ассемблерные файлы загрузчика и точки входа (папка src/boot)
# ------------------------------------------------------------------------------
$(BUILD_DIR)/entry_kernel.o: $(SRC_DIR)/boot/entry_kernel.asm
	@mkdir -p $(dir $@)
	$(NASM) -f elf64 $< -o $@

$(BUILD_DIR)/boot_stage1.bin: $(SRC_DIR)/boot/boot_stage1.asm
	@mkdir -p $(BUILD_DIR)
	$(NASM) -f bin $< -o $@

CFLAGS_BOOT16 := -m16 -march=i386 -std=gnu11 -ffreestanding -fno-builtin -fno-pic -fno-pie \
                 -fno-stack-protector -fno-asynchronous-unwind-tables -fcf-protection=none \
                 -fomit-frame-pointer -mno-sse -mno-mmx -fno-tree-loop-distribute-patterns \
                 -Os -Wall -Wextra

$(BUILD_DIR)/boot_menu.o: $(SRC_DIR)/boot/vbe_menu.c $(SRC_DIR)/boot/bios.h $(SRC_DIR)/boot/bootvideo.h
	@mkdir -p $(BUILD_DIR)
	$(CC) $(CFLAGS_BOOT16) -c $< -o $@

$(BUILD_DIR)/boot_menu.bin: $(BUILD_DIR)/boot_menu.o $(SRC_DIR)/boot/stage2_menu.ld
	$(LD) -m elf_i386 -T $(SRC_DIR)/boot/stage2_menu.ld -o $@ $<

$(BUILD_DIR)/boot_stage2.bin: $(SRC_DIR)/boot/boot_stage2.asm $(SRC_DIR)/boot/boot_fat32.asm $(BUILD_DIR)/boot_menu.bin
	@mkdir -p $(BUILD_DIR)
	$(NASM) -f bin -I $(SRC_DIR)/boot/ -I $(BUILD_DIR)/ $< -o $@
	@truncate -s 16384 $@

# ------------------------------------------------------------------------------
# Прочие ассемблерные файлы ядра (папка src/asm)
# ------------------------------------------------------------------------------
$(BUILD_DIR)/switch.o: $(SRC_DIR)/asm/switch.asm
	@mkdir -p $(dir $@)
	$(NASM) -f elf64 $< -o $@

$(BUILD_DIR)/interrupts.o: $(SRC_DIR)/asm/interrupts.asm
	@mkdir -p $(dir $@)
	$(NASM) -f elf64 $< -o $@

$(BUILD_DIR)/ap_boot.o: $(SRC_DIR)/asm/ap_boot.asm
	@mkdir -p $(dir $@)
	$(NASM) -f elf64 $< -o $@

$(BUILD_DIR)/kernel/smp.o: CFLAGS += -mgeneral-regs-only

$(BUILD_DIR)/crt0.o: $(SRC_DIR)/asm/crt0.asm
	@mkdir -p $(BUILD_DIR)
	$(NASM) -f elf64 $< -o $@

# ------------------------------------------------------------------------------
# Компиляция C-файлов ядра в 64 бита
# ------------------------------------------------------------------------------
$(BUILD_DIR)/%.o: $(SRC_DIR)/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

# ------------------------------------------------------------------------------
# Двухпроходная сборка ядра с автоматической таблицей символов (ksyms)
# ------------------------------------------------------------------------------
$(BUILD_DIR)/kernel_stage1.elf: $(OBJS)
	$(LD) -m elf_x86_64 -T linker.ld --defsym=auto_ksyms=0 -no-pie -o $@ $^

$(BUILD_DIR)/ksyms.c: $(BUILD_DIR)/kernel_stage1.elf
	@echo "/* Auto-generated Kernel Symbols (x86_64) */" > $@
	@echo '#include <stdint.h>' >> $@
	@echo 'typedef struct { const char* name; uint64_t addr; } ksym_t;' >> $@
	@echo 'const ksym_t auto_ksyms[] = {' >> $@
	@nm $< | grep -E ' [Tt] ' | awk '{print "    {\"" $$3 "\", 0x" $$1 "},"}' >> $@
	@echo '    {0, 0}' >> $@
	@echo '};' >> $@

$(BUILD_DIR)/ksyms.o: $(BUILD_DIR)/ksyms.c
	$(CC) $(CFLAGS) -c $< -o $@

-include $(OBJS:.o=.d)
-include $(patsubst %.prg,$(BUILD_DIR)/programs/%.d,$(notdir $(PROG_BINS)))
-include $(patsubst %.sys,$(BUILD_DIR)/%_module.d,$(notdir $(MODULE_BINS)))

$(BUILD_DIR)/kernel.bin: $(OBJS) $(BUILD_DIR)/ksyms.o
	$(LD) $(LDFLAGS) -o $@ $^
	@ls -l $@

# ------------------------------------------------------------------------------
# Сборка системных модулей .SYS (Ring 0)
# ------------------------------------------------------------------------------
$(BUILD_DIR)/%.sys: $(SRC_DIR)/modules/%_module.c $(SRC_DIR)/modules/module.ld tools/elf2sys.py
	@mkdir -p $(BUILD_DIR)
	$(CC) $(CFLAGS_MOD) -MMD -MP -MT $@ -c $< -o $(BUILD_DIR)/$*_module.o
	$(LD) $(LDFLAGS_MOD) $(BUILD_DIR)/$*_module.o -o $(BUILD_DIR)/$*.elf
	python3 tools/elf2sys.py $(BUILD_DIR)/$*.elf $@
	@echo ">>> Модуль $@ успешно собран."

$(BUILD_DIR)/redactor.sys: $(SRC_DIR)/modules/redactor_module.c \
                          $(SRC_DIR)/modules/redactor/editor.c \
                          $(SRC_DIR)/modules/redactor/compiler.c \
                          $(wildcard $(SRC_DIR)/modules/redactor/*.h) $(SRC_DIR)/drivers/api.h \
                          $(SRC_DIR)/modules/module.ld tools/elf2sys.py
	@mkdir -p $(BUILD_DIR)/redactor
	$(CC) $(CFLAGS_MOD) -c $(SRC_DIR)/modules/redactor_module.c -o $(BUILD_DIR)/redactor/redactor_module.o
	$(CC) $(CFLAGS_MOD) -c $(SRC_DIR)/modules/redactor/editor.c -o $(BUILD_DIR)/redactor/editor.o
	$(CC) $(CFLAGS_MOD) -c $(SRC_DIR)/modules/redactor/compiler.c -o $(BUILD_DIR)/redactor/compiler.o
	$(LD) $(LDFLAGS_MOD) $(BUILD_DIR)/redactor/redactor_module.o \
	    $(BUILD_DIR)/redactor/editor.o \
	    $(BUILD_DIR)/redactor/compiler.o -o $(BUILD_DIR)/redactor.elf
	python3 tools/elf2sys.py $(BUILD_DIR)/redactor.elf $@
	@echo ">>> Модуль $@ успешно собран."

# ------------------------------------------------------------------------------
# Сборка перезагружаемых драйверов .DRV
# ------------------------------------------------------------------------------
$(NET_DRV_BIN): FORCE
	@if [ -d "$(NET_DRV_DIR)" ]; then \
		echo ">>> Сборка сетевого драйвера net.drv..."; \
		$(MAKE) -C $(NET_DRV_DIR); \
	fi

$(AUDIO_DRV_BIN): FORCE
	@if [ -d "$(AUDIO_DRV_DIR)" ]; then \
		echo ">>> Сборка аудио-драйвера audio.drv..."; \
		$(MAKE) -C $(AUDIO_DRV_DIR); \
	fi

# ------------------------------------------------------------------------------
# Сборка разделяемых библиотек .LL (Ring 3, грузятся сисколлом 119)
# ------------------------------------------------------------------------------
define LL_RULE
$(BUILD_DIR)/$(1).ll: $(2) $(wildcard $(LIBS_DIR)/common/*.h) $(wildcard $(LIBS_DIR)/*/*.h) \
                      $(LIBS_DIR)/lib.ld tools/elf2ll.py
	@mkdir -p $(BUILD_DIR)/libs
	@for f in $(2); do \
	    $(CC) $(CFLAGS_LL) -c $$$$f -o $(BUILD_DIR)/libs/$(1)_`basename $$$$f .c`.o || exit 1; \
	done
	$(LD) $(LDFLAGS_LL) $(patsubst %.c,$(BUILD_DIR)/libs/$(1)_%.o,$(notdir $(2))) \
	      -o $(BUILD_DIR)/$(1)_ll.elf
	python3 tools/elf2ll.py $(BUILD_DIR)/$(1)_ll.elf $$@
	@echo ">>> Библиотека $$@ собрана."
endef

$(eval $(call LL_RULE,libc,$(LIBC_SRC)))
$(eval $(call LL_RULE,libm,$(LIBM_SRC)))
$(eval $(call LL_RULE,libgfx,$(LIBGFX_SRC)))
$(eval $(call LL_RULE,libui,$(LIBUI_SRC)))

$(BUILD_DIR)/ffmpeg.ll: $(FFMPEG_SRC) tools/build_ffmpeg.sh tools/elf2ll.py $(LIBS_DIR)/lib.ld
	@mkdir -p $(BUILD_DIR)
	OUT=$@ ./tools/build_ffmpeg.sh
	@echo ">>> Библиотека $@ собрана (настоящий FFmpeg)."

# ------------------------------------------------------------------------------
# Сборка пользовательских программ .PRG (Ring 3)
# ------------------------------------------------------------------------------
$(BUILD_DIR)/%.prg: $(PROG_DIR)/%.c $(BUILD_DIR)/crt0.o user.ld
	@mkdir -p $(BUILD_DIR)/programs
	$(CC) $(CFLAGS_PROG) -MMD -MP -MT $@ -c $< -o $(BUILD_DIR)/programs/$*.o
	$(LD) -m elf_x86_64 -T user.ld -no-pie $(BUILD_DIR)/crt0.o $(BUILD_DIR)/programs/$*.o -o $(BUILD_DIR)/programs/$*.elf
	python3 tools/elf2prg.py $(BUILD_DIR)/programs/$*.elf $@
	@echo ">>> Программа $@ успешно собрана в формате DPRG."

$(DOOM_PRG):
	@if [ -d "$(DOOM_DIR)" ]; then \
		echo ">>> Полная пересборка DOOM (clean + make)..."; \
		$(MAKE) -C $(DOOM_DIR) clean && $(MAKE) -C $(DOOM_DIR); \
	fi

$(QUAKE_PRG):
	@if [ -d "$(QUAKE_DIR)" ]; then \
		echo ">>> Полная пересборка QUAKE (clean + make)..."; \
		$(MAKE) -C $(QUAKE_DIR) clean && $(MAKE) -C $(QUAKE_DIR); \
	fi

$(DESKTOP_PRG): FORCE
	@if [ -d "$(DESKTOP_DIR)" ]; then \
		echo ">>> Сборка Desktop Environment..."; \
		$(MAKE) -C $(DESKTOP_DIR); \
	fi

$(OVERFILES_PRG): FORCE
	@if [ -d "$(OVERFILES_DIR)" ]; then $(MAKE) -C $(OVERFILES_DIR); fi

$(NOTEPAD_PRG): FORCE
	@if [ -d "$(NOTEPAD_DIR)" ]; then $(MAKE) -C $(NOTEPAD_DIR); fi

$(OVERIMAGES_PRG): FORCE
	@if [ -d "$(OVERIMAGES_DIR)" ]; then $(MAKE) -C $(OVERIMAGES_DIR); fi

$(OVPLAYER_PRG): FORCE
	@if [ -d "$(OVPLAYER_DIR)" ]; then $(MAKE) -C $(OVPLAYER_DIR); fi

$(OVTASK_PRG): FORCE
	@if [ -d "$(OVTASK_DIR)" ]; then $(MAKE) -C $(OVTASK_DIR); fi

$(OVMARK_PRG): FORCE
	@if [ -d "$(OVMARK_DIR)" ]; then $(MAKE) -C $(OVMARK_DIR); fi

$(OVINFO_PRG): FORCE
	@if [ -d "$(OVINFO_DIR)" ]; then $(MAKE) -C $(OVINFO_DIR); fi

$(OVMC_PRG): FORCE
	@if [ -d "$(OVMC_DIR)" ]; then $(MAKE) -C $(OVMC_DIR); fi

$(OVTERM_PRG): FORCE
	@if [ -d "$(OVTERM_DIR)" ]; then $(MAKE) -C $(OVTERM_DIR); fi

$(OVSET_PRG): FORCE
	@if [ -d "$(OVSET_DIR)" ]; then $(MAKE) -C $(OVSET_DIR); fi

$(OVDRV_PRG): FORCE
	@if [ -d "$(OVDRV_DIR)" ] && [ -f "$(OVDRV_DIR)/Makefile" ]; then $(MAKE) -C $(OVDRV_DIR); fi

$(OVERWEB_PRG): FORCE
	@if [ -d "$(OVERWEB_DIR)" ] && [ -f "$(OVERWEB_DIR)/Makefile" ]; then $(MAKE) -C $(OVERWEB_DIR); fi

$(OVCRAFT_PRG): FORCE
	@if [ -d "$(OVCRAFT_DIR)" ]; then $(MAKE) -C $(OVCRAFT_DIR); fi

$(OVCRAFT_LL): $(OVCRAFT_PRG) ;

# -----------------------------------------------------------------------------
# Создание раздела FAT32 и упаковка софта
# -----------------------------------------------------------------------------
$(PART_IMG): $(UI_FONT_TTF) $(BUILD_DIR)/kernel.bin $(BUILD_DIR)/boot_stage1.bin $(MODULE_BINS) $(LIB_BINS) $(PROG_BINS) $(NET_DRV_BIN) $(AUDIO_DRV_BIN) $(DOOM_PRG) $(QUAKE_PRG) $(DESKTOP_PRG) $(OVERFILES_PRG) $(NOTEPAD_PRG) $(OVERIMAGES_PRG) $(OVPLAYER_PRG) $(OVTASK_PRG) $(OVMARK_PRG) $(OVINFO_PRG) $(OVMC_PRG) $(OVTERM_PRG) $(OVSET_PRG) $(OVDRV_PRG) $(OVERWEB_PRG) $(OVCRAFT_PRG) $(OVCRAFT_LL) $(OVCRAFT_RES) tools/mkusers.py $(ACCOUNTS_STAMP) $(IMAGE_ASSETS)
	@mkdir -p $(BUILD_DIR)
	@python3 tools/mkusers.py $(BUILD_DIR)/etc "$(ROOT_PASS)" "$(OS_USER)" "$(OS_PASS)"
	@echo ">>> Создаем раздел FAT32 на $(PART_SIZE_MB) МБ..."
	@rm -f $@
	@truncate -s $(PART_SIZE_MB)M $@
	@mkfs.vfat -F 32 -s 8 -n "OVER_OS" $@ >/dev/null
	@if command -v mcopy >/dev/null 2>&1; then \
	    if [ "$(BOOT_MODE)" = "installer" ]; then \
	        echo ">>> Режим BOOT_MODE=installer: минимальная Live-RAM среда + архив /install/sysroot.ovr..."; \
	        mmd -i $@ ::sys ::etc ::install ::root 2>/dev/null || true; \
	        for f in passwd group shadow perms locale.conf timezone vconsole.conf modules; do \
	            mcopy -i $@ $(BUILD_DIR)/etc/$$f ::etc/$$f; \
	        done; \
	        printf "1\n" > $(BUILD_DIR)/live_oobe.flag; \
	        mcopy -i $@ $(BUILD_DIR)/live_oobe.flag ::etc/oobe; \
	        printf "1\n" > $(BUILD_DIR)/live_installer.flag; \
	        mcopy -i $@ $(BUILD_DIR)/live_installer.flag ::etc/live_installer; \
	        mcopy -i $@ $(BUILD_DIR)/kernel.bin ::sys/KERNEL.BIN; \
	        mcopy -i $@ $(BUILD_DIR)/login.prg ::sys/login.prg; \
	        mcopy -i $@ $(BUILD_DIR)/sh.prg ::sys/sh.prg; \
	        if [ -f "$(SRC_DIR)/files/image/logo.bmp" ]; then mcopy -i $@ $(SRC_DIR)/files/image/logo.bmp ::sys/logo.bmp; fi; \
	        printf "auto\n" > $(BUILD_DIR)/display.cfg; mcopy -i $@ $(BUILD_DIR)/display.cfg ::sys/display.cfg; \
	        rm -rf $(BUILD_DIR)/live_stage; \
	        mkdir -p $(BUILD_DIR)/live_stage/etc $(BUILD_DIR)/live_stage/sys/fonts $(BUILD_DIR)/live_stage/sys/icons \
	                 $(BUILD_DIR)/live_stage/drivers $(BUILD_DIR)/live_stage/lib $(BUILD_DIR)/live_stage/utils \
	                 $(BUILD_DIR)/live_stage/desprogs/overCraft $(BUILD_DIR)/live_stage/autostart \
	                 $(BUILD_DIR)/live_stage/cmd/bin $(BUILD_DIR)/live_stage/lib64 $(BUILD_DIR)/live_stage/usr/lib \
	                 $(BUILD_DIR)/live_stage/programs/DOOM $(BUILD_DIR)/live_stage/programs/Quake \
	                 $(BUILD_DIR)/live_stage/configs $(BUILD_DIR)/live_stage/home $(BUILD_DIR)/live_stage/root $(BUILD_DIR)/live_stage/media $(BUILD_DIR)/live_stage/tmp; \
	        cp -f $(BUILD_DIR)/etc/* $(BUILD_DIR)/live_stage/etc/ 2>/dev/null || true; \
	        printf "0\n" > $(BUILD_DIR)/live_stage/etc/oobe; \
	        cp -f $(BUILD_DIR)/kernel.bin $(BUILD_DIR)/live_stage/sys/KERNEL.BIN; \
	        cp -f $(BUILD_DIR)/login.prg $(BUILD_DIR)/sh.prg $(BUILD_DIR)/display.cfg $(BUILD_DIR)/live_stage/sys/ 2>/dev/null || true; \
	        cp -f $(SRC_DIR)/files/image/logo.bmp $(SRC_DIR)/files/image/wallpaper.bmp $(BUILD_DIR)/live_stage/sys/ 2>/dev/null || true; \
	        if [ -f "$(UI_FONT_TTF)" ]; then cp -f $(UI_FONT_TTF) $(BUILD_DIR)/live_stage/sys/fonts/ui.ttf; fi; \
	        cp -f $(SRC_DIR)/files/icons/*.svg $(BUILD_DIR)/live_stage/sys/icons/ 2>/dev/null || true; \
	        cp -f $(SRC_DIR)/files/image/*.png $(BUILD_DIR)/live_stage/sys/ 2>/dev/null || true; \
	        cp -f $(NET_DRV_BIN) $(AUDIO_DRV_BIN) $(BUILD_DIR)/live_stage/drivers/ 2>/dev/null || true; \
	        for lib in $(LIBS); do [ -f "$(BUILD_DIR)/$$lib.ll" ] && cp -f $(BUILD_DIR)/$$lib.ll $(BUILD_DIR)/live_stage/lib/; done; \
	        for mod in $(INSTALL_MODULES); do [ -f "$(BUILD_DIR)/$$mod.sys" ] && cp -f $(BUILD_DIR)/$$mod.sys $(BUILD_DIR)/live_stage/utils/; done; \
	        for prg in $(INSTALL_PROGS); do [ -f "$(BUILD_DIR)/$$prg.prg" ] && cp -f $(BUILD_DIR)/$$prg.prg $(BUILD_DIR)/live_stage/programs/; done; \
	        cp -f $(DESKTOP_PRG) $(BUILD_DIR)/live_stage/autostart/desktop.prg 2>/dev/null || true; \
	        cp -f $(OVERFILES_PRG) $(NOTEPAD_PRG) $(OVERIMAGES_PRG) $(OVPLAYER_PRG) $(OVTASK_PRG) $(OVMARK_PRG) $(OVINFO_PRG) $(OVMC_PRG) $(OVTERM_PRG) $(OVSET_PRG) $(OVDRV_PRG) $(OVERWEB_PRG) $(BUILD_DIR)/live_stage/desprogs/ 2>/dev/null || true; \
	        cp -f $(SRC_DIR)/posix_apps/overgram/overgram.elf $(BUILD_DIR)/live_stage/desprogs/overgram.elf 2>/dev/null || true; \
	        cp -f $(SRC_DIR)/posix_apps/overgram/overgram.elf $(BUILD_DIR)/live_stage/cmd/bin/overgram.elf 2>/dev/null || true; \
	        cp -f $(SRC_DIR)/posix_apps/posix_hello.elf $(SRC_DIR)/posix_apps/green_triangle.elf $(BUILD_DIR)/live_stage/cmd/bin/ 2>/dev/null || true; \
	        cp -f /lib64/ld-linux-x86-64.so.2 $(BUILD_DIR)/live_stage/lib64/ 2>/dev/null || true; \
	        cp -f /usr/lib/libc.so.6 $(BUILD_DIR)/live_stage/usr/lib/ 2>/dev/null || true; \
	        if [ "$(WITH_OFFICIAL_TG)" = "1" ] && [ -f "/tmp/tg_official/Telegram/Telegram" ] && [ -f "/tmp/tg_real_test.img" ]; then \
	            echo ">>> Включаем официальный Telegram Desktop (Qt6 + .so + шрифты + XKB) в sysroot.ovr..."; \
	            cp -f /tmp/tg_official/Telegram/Telegram $(BUILD_DIR)/live_stage/desprogs/telegram.elf; \
	            mcopy -sn -i /tmp/tg_real_test.img@@1048576 ::usr/lib $(BUILD_DIR)/live_stage/usr/ 2>/dev/null || true; \
	            mcopy -sn -i /tmp/tg_real_test.img@@1048576 ::usr/share $(BUILD_DIR)/live_stage/usr/ 2>/dev/null || true; \
	            mcopy -sn -i /tmp/tg_real_test.img@@1048576 ::etc/fonts $(BUILD_DIR)/live_stage/etc/ 2>/dev/null || true; \
	            mcopy -n -i /tmp/tg_real_test.img@@1048576 ::etc/resolv.conf $(BUILD_DIR)/live_stage/etc/resolv.conf 2>/dev/null || true; \
	        fi; \
	        cp -f $(DOOM_PRG) $(BUILD_DIR)/live_stage/programs/DOOM/ 2>/dev/null || true; \
	        cp -f $(QUAKE_PRG) $(BUILD_DIR)/live_stage/programs/Quake/ 2>/dev/null || true; \
	        cp -f $(OVCRAFT_PRG) $(OVCRAFT_LL) $(BUILD_DIR)/live_stage/desprogs/overCraft/ 2>/dev/null || true; \
	        printf '{\n  "timezone": 3,\n  "langlayout": 1,\n  "brightness": 100,\n  "wallpaper": "/sys/wallpaper.bmp"\n}\n' > $(BUILD_DIR)/live_stage/configs/desktop.json; \
	        python3 tools/mk_installer_bundle.py $(BUILD_DIR)/live_stage $(BUILD_DIR)/sysroot.ovr; \
	        mcopy -i $@ $(BUILD_DIR)/sysroot.ovr ::install/sysroot.ovr; \
	    else \
	    mmd -i $@ ::sys 2>/dev/null || true; \
	    mmd -i $@ ::drivers 2>/dev/null || true; \
	    mmd -i $@ ::utils 2>/dev/null || true; \
	    mmd -i $@ ::lib 2>/dev/null || true; \
	    mmd -i $@ ::programs 2>/dev/null || true; \
	    mmd -i $@ ::programs/DOOM 2>/dev/null || true; \
	    mmd -i $@ ::programs/Quake 2>/dev/null || true; \
	    mmd -i $@ ::configs 2>/dev/null || true; \
	    mmd -i $@ ::desprogs 2>/dev/null || true; \
	    mmd -i $@ ::autostart 2>/dev/null || true; \
	    mmd -i $@ ::etc 2>/dev/null || true; \
	    mmd -i $@ ::sys/fonts 2>/dev/null || true; \
	    mmd -i $@ ::sys/icons 2>/dev/null || true; \
	    mmd -i $@ ::root 2>/dev/null || true; \
	    mmd -i $@ ::home 2>/dev/null || true; \
	    mmd -i $@ ::media 2>/dev/null || true; \
	    if [ -n "$(OS_USER)" ]; then mmd -i $@ ::home/$(OS_USER) 2>/dev/null || true; fi; \
	    for f in passwd group shadow perms oobe locale.conf timezone vconsole.conf modules; do \
	        mcopy -i $@ $(BUILD_DIR)/etc/$$f ::etc/$$f; \
	    done; \
	    mcopy -i $@ $(BUILD_DIR)/kernel.bin ::sys/KERNEL.BIN; \
	    mcopy -i $@ $(BUILD_DIR)/login.prg ::sys/login.prg; \
	    mcopy -i $@ $(BUILD_DIR)/sh.prg ::sys/sh.prg; \
	    if [ -f "$(NET_DRV_BIN)" ]; then \
	        mcopy -i $@ $(NET_DRV_BIN) ::drivers/net.drv; \
	    fi; \
	    if [ -f "$(AUDIO_DRV_BIN)" ]; then \
	        mcopy -i $@ $(AUDIO_DRV_BIN) ::drivers/audio.drv; \
	    fi; \
	    printf "auto\n" > $(BUILD_DIR)/display.cfg; mcopy -i $@ $(BUILD_DIR)/display.cfg ::sys/display.cfg; \
	    if [ -f "$(SRC_DIR)/files/image/logo.bmp" ]; then \
	        mcopy -i $@ $(SRC_DIR)/files/image/logo.bmp ::sys/logo.bmp; \
	    fi; \
	    if [ -f "$(SRC_DIR)/files/image/wallpaper.bmp" ]; then \
	        mcopy -i $@ $(SRC_DIR)/files/image/wallpaper.bmp ::sys/wallpaper.bmp; \
	    elif [ -f "wallpaper.bmp" ]; then \
	        mcopy -i $@ wallpaper.bmp ::sys/wallpaper.bmp; \
	    fi; \
	    if [ -f "$(UI_FONT_TTF)" ]; then \
	        mcopy -i $@ $(UI_FONT_TTF) ::sys/fonts/ui.ttf; \
	    fi; \
	    for ico in $(SRC_DIR)/files/icons/*.svg; do \
	        [ -f "$$ico" ] && mcopy -i $@ $$ico ::sys/icons/`basename $$ico`; \
	    done; \
	    for img in $(SRC_DIR)/files/image/*.png; do \
	        [ -f "$$img" ] && mcopy -i $@ $$img ::sys/`basename $$img`; \
	    done; \
	    for lib in $(LIBS); do \
	        if [ -f "$(BUILD_DIR)/$$lib.ll" ]; then \
	            mcopy -i $@ $(BUILD_DIR)/$$lib.ll ::lib/$$lib.ll; \
	        fi; \
	    done; \
	    for mod in $(INSTALL_MODULES); do \
	        if [ -f "$(BUILD_DIR)/$$mod.sys" ]; then \
	            mcopy -i $@ $(BUILD_DIR)/$$mod.sys ::utils/$$mod.sys; \
	        fi; \
	    done; \
	    for prg in $(INSTALL_PROGS); do \
	        if [ -f "$(BUILD_DIR)/$$prg.prg" ]; then \
	            mcopy -i $@ $(BUILD_DIR)/$$prg.prg ::programs/$$prg.prg; \
	        fi; \
	    done; \
	    if [ "$(WITH_DOOM)" = "1" ] && [ -f "$(DOOM_PRG)" ]; then \
	        mcopy -i $@ $(DOOM_PRG) ::programs/DOOM/DOOM.PRG; \
	        if [ -f "$(DOOM_WAD)" ]; then \
	            mcopy -i $@ $(DOOM_WAD) ::programs/DOOM/DOOM1.WAD; \
	        fi; \
	    fi; \
	    if [ "$(WITH_QUAKE)" = "1" ] && [ -f "$(QUAKE_PRG)" ]; then \
	        mcopy -i $@ $(QUAKE_PRG) ::programs/Quake/QUAKE.PRG; \
	        if [ -f "$(QUAKE_PAK)" ]; then \
	            mcopy -i $@ $(QUAKE_PAK) ::programs/Quake/pak0.pak; \
	        fi; \
	    fi; \
	    if [ "$(WITH_DESKTOP)" = "1" ] && [ -f "$(DESKTOP_PRG)" ]; then \
	        mcopy -i $@ $(DESKTOP_PRG) ::autostart/desktop.prg; \
	    fi; \
	    if [ -f "$(OVERFILES_PRG)" ]; then \
	        mcopy -i $@ $(OVERFILES_PRG) ::desprogs/ovfiles.prg; \
	    fi; \
	    if [ -f "$(NOTEPAD_PRG)" ]; then \
	        mcopy -i $@ $(NOTEPAD_PRG) ::desprogs/notepad.prg; \
	    fi; \
	    if [ -f "$(OVERIMAGES_PRG)" ]; then \
	        mcopy -i $@ $(OVERIMAGES_PRG) ::desprogs/ovimage.prg; \
	    fi; \
	    if [ -f "$(OVPLAYER_PRG)" ]; then \
	        mcopy -i $@ $(OVPLAYER_PRG) ::desprogs/ovplayer.prg; \
	    fi; \
	    if [ -f "$(OVTASK_PRG)" ]; then \
	        mcopy -i $@ $(OVTASK_PRG) ::desprogs/ovtask.prg; \
	    fi; \
	    if [ -f "$(OVMARK_PRG)" ]; then \
	        mcopy -i $@ $(OVMARK_PRG) ::desprogs/overmark.prg; \
	    fi; \
	    if [ -f "$(OVINFO_PRG)" ]; then \
	        mcopy -i $@ $(OVINFO_PRG) ::desprogs/overinfo.prg; \
	    fi; \
	    if [ -f "$(OVMC_PRG)" ]; then \
	        mcopy -i $@ $(OVMC_PRG) ::desprogs/overmc.prg; \
	    fi; \; \
	    if [ -f "$(OVTERM_PRG)" ]; then \
	        mcopy -i $@ $(OVTERM_PRG) ::desprogs/ovterm.prg; \
	    fi; \
	    if [ -f "$(OVSET_PRG)" ]; then \
	        mcopy -i $@ $(OVSET_PRG) ::desprogs/ovsettings.prg; \
	    fi; \
	    if [ -f "$(OVDRV_PRG)" ]; then \
	        mcopy -i $@ $(OVDRV_PRG) ::desprogs/ovdrv.prg; \
	    fi; \
	    if [ -f "$(OVERWEB_PRG)" ]; then \
	        mcopy -i $@ $(OVERWEB_PRG) ::desprogs/overweb.prg; \
	        mcopy -i $@ $(OVERWEB_DIR)/litehtml/LICENSE ::sys/litehtml.txt; \
	        mcopy -i $@ $(OVERWEB_DIR)/litehtml/src/gumbo/LICENSE ::sys/gumbo.txt; \
	        mcopy -i $@ $(OVERWEB_DIR)/duktape/LICENSE.txt ::sys/duktape.txt; \
	    fi; \
	    mmd -i $@ ::cmd 2>/dev/null || true; \
	    mmd -i $@ ::cmd/bin 2>/dev/null || true; \
	    for e in $(SRC_DIR)/cmd_bin/*.elf; do \
	        [ -f "$$e" ] && mcopy -i $@ "$$e" "::cmd/bin/`basename $$e`"; \
	    done; \
	    if [ -f "$(SRC_DIR)/posix_apps/posix_hello.elf" ]; then \
	        mcopy -i $@ $(SRC_DIR)/posix_apps/posix_hello.elf ::cmd/bin/posix_hello.elf; \
	    fi; \
	    if [ -f "$(SRC_DIR)/posix_apps/green_triangle.elf" ]; then \
	        mcopy -i $@ $(SRC_DIR)/posix_apps/green_triangle.elf ::desprogs/green_triangle.elf; \
	        mcopy -i $@ $(SRC_DIR)/posix_apps/green_triangle.elf ::programs/green_triangle.elf; \
	    fi; \
	    if [ -f "$(SRC_DIR)/posix_apps/overgram/overgram.elf" ]; then \
	        mcopy -i $@ $(SRC_DIR)/posix_apps/overgram/overgram.elf ::desprogs/overgram.elf; \
	        mcopy -i $@ $(SRC_DIR)/posix_apps/overgram/overgram.elf ::cmd/bin/overgram.elf; \
	    fi; \
	    if [ -f "$(OVCRAFT_PRG)" ] && [ -f "$(OVCRAFT_LL)" ]; then \
	        mmd -i $@ ::desprogs/overCraft; \
	        mcopy -i $@ $(OVCRAFT_PRG) ::desprogs/overCraft/ovcraft.prg; \
	        mcopy -i $@ $(OVCRAFT_LL) ::desprogs/overCraft/ovengine.ll; \
	        mcopy -s -i $@ $(OVCRAFT_DIR)/resources ::desprogs/overCraft/; \
	    fi; \
	    for snd in $(SRC_DIR)/files/sound/*.mp3; do \
	        [ -f "$$snd" ] && mcopy -i $@ $$snd ::`basename $$snd`; \
	    done; \
	    for vid in $(SRC_DIR)/files/video/*.mp4; do \
	        [ -f "$$vid" ] || continue; \
	        nm=`basename "$$vid" | tr -d '()' | tr ' ' '_'`; \
	        mcopy -i $@ "$$vid" "::$$nm"; \
	    done; \
	    if [ -f "speech.wav" ]; then \
	        mcopy -i $@ speech.wav ::speech.wav; \
	    elif [ -f "$(SRC_DIR)/files/sound/speech.wav" ]; then \
	        mcopy -i $@ $(SRC_DIR)/files/sound/speech.wav ::speech.wav; \
	    fi; \
	    printf '{\n  "timezone": 3,\n  "langlayout": 1,\n  "brightness": 100,\n  "wallpaper": "/sys/wallpaper.bmp"\n}\n' > $(BUILD_DIR)/desktop.json; \
	    mcopy -i $@ $(BUILD_DIR)/desktop.json ::configs/desktop.json; \
	    fi; \
	fi

# ------------------------------------------------------------------------------
# Сборка финального RAW-образа диска
# ------------------------------------------------------------------------------
$(DISK_IMG): $(BUILD_DIR)/boot_stage1.bin $(BUILD_DIR)/boot_stage2.bin $(BUILD_DIR)/kernel.bin $(PART_IMG)
	@echo ">>> Собираем полный образ диска с Two-Stage Boot (FAT32)..."
	@rm -f $@
	@cp $(BUILD_DIR)/boot_stage1.bin $@
	@truncate -s 1M $@
	@dd if=$(BUILD_DIR)/boot_stage2.bin of=$@ bs=512 seek=1 conv=notrunc status=none
	@python3 -c "import struct; f=open('$@','r+b'); \
	    f.seek(446); \
	    p1 = struct.pack('<BBBBBBBBII', 0x80, 0x00, 0x02, 0x00, 0x7F, 0x20, 0x20, 0x00, 1, 2047); \
	    p2 = struct.pack('<BBBBBBBBII', 0x00, 0x20, 0x21, 0x00, 0x0C, 0xFE, 0xFF, 0xFF, 2048, $(PART_SIZE_MB)*2048); \
	    f.write(p1 + p2 + b'\x00'*32 + b'\x55\xAA')"
	@cat $(PART_IMG) >> $@
	@echo ">>> Готово: $(DISK_IMG) (overOS Two-Stage FAT32) успешно собран."

# ------------------------------------------------------------------------------
# Запуск в QEMU x86_64
# ------------------------------------------------------------------------------
# Refresh a separate browser test disk using the existing bootable image.
WEB_IMG := $(BUILD_DIR)/os-web.img
.PHONY: web-image run-web
web-image: $(OVERWEB_PRG) $(NET_DRV_BIN)
	@test -f "$(DISK_IMG)" || { echo "Build the base disk first with make all"; exit 1; }
	cp --sparse=always "$(DISK_IMG)" "$(WEB_IMG).tmp"
	mcopy -o -i "$(WEB_IMG).tmp@@1048576" $(OVERWEB_PRG) ::desprogs/overweb.prg
	mcopy -o -i "$(WEB_IMG).tmp@@1048576" $(NET_DRV_BIN) ::drivers/net.drv
	mcopy -o -i "$(WEB_IMG).tmp@@1048576" $(OVERWEB_DIR)/litehtml/LICENSE ::sys/litehtml.txt
	mcopy -o -i "$(WEB_IMG).tmp@@1048576" $(OVERWEB_DIR)/litehtml/src/gumbo/LICENSE ::sys/gumbo.txt
	mcopy -o -i "$(WEB_IMG).tmp@@1048576" $(OVERWEB_DIR)/duktape/LICENSE.txt ::sys/duktape.txt
	mv "$(WEB_IMG).tmp" "$(WEB_IMG)"

run-web: $(WEB_IMG)
	qemu-system-x86_64 -m 2G -cpu max -vga std -global VGA.vgamem_mb=16 \
	    -netdev user,id=n -device rtl8139,netdev=n -device usb-ehci,id=ehci \
	    -drive if=none,id=usb_drive,file=$(WEB_IMG),format=raw \
	    -device usb-storage,bus=ehci.0,drive=usb_drive

$(WEB_IMG):
	$(MAKE) web-image

run: all
	GDK_BACKEND=x11 qemu-system-x86_64 \
		-m 4G \
		-machine accel=kvm:tcg \
		-cpu max \
		-serial stdio \
		-d cpu_reset,guest_errors \
		-D qemu_error.log \
		-no-reboot \
		-no-shutdown \
		-device usb-ehci,id=ehci \
		-drive if=none,id=usb_drive,file=$(DISK_IMG),format=raw \
		-device usb-storage,bus=ehci.0,drive=usb_drive \
		-audiodev pa,id=snd0 \
		-device intel-hda -device hda-duplex,audiodev=snd0 \
		-vga std -global VGA.vgamem_mb=16

run-debug: all
	GDK_BACKEND=x11 qemu-system-x86_64 \
		-m 4G \
		-accel tcg \
		-cpu max \
		-serial stdio \
		-d int,cpu_reset,guest_errors \
		-D qemu_error.log \
		-no-reboot \
		-no-shutdown \
		-device usb-ehci,id=ehci \
		-drive if=none,id=usb_drive,file=$(DISK_IMG),format=raw \
		-device usb-storage,bus=ehci.0,drive=usb_drive \
		-audiodev pa,id=snd0 \
		-device intel-hda -device hda-duplex,audiodev=snd0 \
		-vga std -global VGA.vgamem_mb=16

run-usb: all
	GDK_BACKEND=x11 qemu-system-x86_64 \
		-m 4G \
		-cpu max \
		-serial stdio \
		-d int,cpu_reset,guest_errors \
		-D qemu_error.log \
		-no-reboot \
		-no-shutdown \
		-device usb-ehci,id=ehci \
		-drive if=none,id=usb_drive,file=/dev/sdc,format=raw \
		-device usb-storage,bus=ehci.0,drive=usb_drive \
		-vga std -global VGA.vgamem_mb=16

# ------------------------------------------------------------------------------
# Быстрое обновление модулей и программ на уже размеченной флешке
# ------------------------------------------------------------------------------
install-modules: $(MODULE_BINS) $(LIB_BINS) $(PROG_BINS)
	@test -n "$(DEV)" || { echo "!! Укажи диск: make install-modules DEV=/dev/sdX"; exit 1; }
	@for mod in $(MODULE_BINS); do \
	    fname=$$(basename $$mod | tr 'a-z' 'A-Z'); \
	    sudo mcopy -o -i $(DEV)2 $$mod ::$$fname; \
	done
	@for prg in $(PROG_BINS); do \
	    [ -f "$$prg" ] || continue; \
	    fname=$$(basename $$prg | tr 'a-z' 'A-Z'); \
	    sudo mcopy -o -i $(DEV)2 $$prg ::$$fname; \
	done
	@if [ -f "DOOM1.WAD" ]; then \
	    sudo mcopy -o -i $(DEV)2 DOOM1.WAD ::DOOM1.WAD; \
	fi
	@if [ -f "$(SRC_DIR)/files/image/wallpaper.bmp" ]; then \
	    sudo mcopy -o -i $(DEV)2 $(SRC_DIR)/files/image/wallpaper.bmp ::sys/wallpaper.bmp; \
	elif [ -f "wallpaper.bmp" ]; then \
	    sudo mcopy -o -i $(DEV)2 wallpaper.bmp ::sys/wallpaper.bmp; \
	fi
	sync
	@echo ">>> Все модули, программы и обои успешно обновлены на $(DEV)2"

install:
	@sudo python3 tools/installer_gui.py

_write_disk:
	@for part in $(TARGET_DEV)*; do \
	    pmp=$$(findmnt -n -o TARGET "$$part" 2>/dev/null); \
	    if [ -n "$$pmp" ]; then \
	        sudo umount "$$part" 2>/dev/null; \
	    fi; \
	done
	@echo ">>> Записываем систему и раздел на $(TARGET_DEV)..."
	sudo dd if=$(DISK_IMG) of=$(TARGET_DEV) bs=1M status=progress conv=fsync
	sync
	@echo ">>> Оповещаем ядро Linux о новой таблице разделов..."
	-sudo partprobe $(TARGET_DEV) 2>/dev/null || sudo blockdev --rereadpt $(TARGET_DEV) 2>/dev/null || true
	@echo ">>> Флешка $(TARGET_DEV) успешно прошита и готова к загрузке."

clean:
	@echo ">>> Полная очистка build-каталогов..."
	rm -rf $(BUILD_DIR)
	@for d in $(SRC_DIR)/files/progs/* $(SRC_DIR)/modules/*; do \
	    if [ -d "$$d" ]; then \
	        if [ -f "$$d/Makefile" ] || [ -f "$$d/makefile" ]; then \
	            $(MAKE) -C "$$d" clean >/dev/null 2>&1 || true; \
	        fi; \
	        rm -rf "$$d/build"; \
	    fi; \
	done
	rm -rf /tmp/overweb_build /tmp/ovdrv_build /tmp/net_drv_build /tmp/audio_drv_build
	rm -f $(NET_DRV_BIN) $(AUDIO_DRV_BIN)
	@echo ">>> Очистка завершена."

FORCE:

.PHONY: FORCE compile-commands all modules progs run run-debug install install-modules clean run-usb _write_disk
