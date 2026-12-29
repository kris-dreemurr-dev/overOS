# Сборка Yamagi Quake II (engine + game + ref_soft) в один QUAKE2.PRG под overOS
CC        := gcc
LD        := ld
NASM      := nasm
BUILD_DIR := /tmp/q2_build
Y         := yquake2/src

CFLAGS := -m64 -std=gnu99 -O3 -ffreestanding -fno-pic -fno-pie \
          -fno-stack-protector -fno-builtin -mno-red-zone -mcmodel=large \
          -DOVEROS_STATIC -DDEFAULT_REFRESH=\"soft\" -DUSE_SDL2 \
          -DYQ2OSTYPE=\"overOS\" -DYQ2ARCH=\"x86_64\" -DNO_ZIP -DNO_CURL -DNO_OPENAL \
          -I. -Icompat -Icompat/SDL2 -I../../../libs -I../../../libs/common \
          -I$(Y) -I$(Y)/common/header -I$(Y)/client/header

SRCS_COMMON := $(filter-out $(Y)/common/unzip/%, $(wildcard $(Y)/common/*.c) $(wildcard $(Y)/common/shared/*.c))
SRCS_SERVER := $(wildcard $(Y)/server/*.c)
SRCS_CLIENT := $(filter-out $(Y)/client/cl_download.c, $(wildcard $(Y)/client/*.c)) \
               $(wildcard $(Y)/client/menu/*.c) \
               $(Y)/client/vid/vid.c \
               $(Y)/client/sound/sound.c $(Y)/client/sound/wave.c
SRCS_SOFT   := $(wildcard $(Y)/client/refresh/soft/*.c) \
               $(wildcard $(Y)/client/refresh/files/*.c)
SRCS_GAME   := $(wildcard $(Y)/game/*.c) $(wildcard $(Y)/game/player/*.c) \
               $(wildcard $(Y)/game/savegame/*.c) $(wildcard $(Y)/game/monster/*/*.c)
SRCS_OVEROS := overos_q2.c overos_stubs.c mini_libc.c

ALL_SRCS := $(SRCS_COMMON) $(SRCS_SERVER) $(SRCS_CLIENT) $(SRCS_SOFT) $(SRCS_GAME) $(SRCS_OVEROS)
OBJS     := $(BUILD_DIR)/crt0.o $(patsubst %.c,$(BUILD_DIR)/%.o,$(ALL_SRCS))
LIBGCC   := $(shell $(CC) -m64 -print-libgcc-file-name)

all: QUAKE2.PRG

$(BUILD_DIR)/crt0.o: ../../../asm/crt0.asm
	@mkdir -p $(dir $@)
	$(NASM) -f elf64 $< -o $@

$(BUILD_DIR)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/quake2.elf: $(OBJS) quake2.ld
	$(LD) -m elf_x86_64 -T quake2.ld -z muldefs $(OBJS) $(LIBGCC) -o $@

QUAKE2.PRG: $(BUILD_DIR)/quake2.elf icon.svg
	python3 ../../../../tools/elf2prg.py $< $@ --desktop --stack 4096 --icon icon.svg --name "Quake II" --app quake2
	@echo ">>> QUAKE2.PRG собран!"
