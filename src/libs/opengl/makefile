# Standalone сборка /lib/opengl.ll для overOS (без пересборки ОС)
DEVOS_DIR := ../../..
CC        := gcc
LD        := ld
PYTHON    := python3

CFLAGS_LL := -m64 -std=c99 -O2 -ffreestanding -fPIE -fvisibility=hidden -fno-plt \
             -fno-builtin -fno-stack-protector -mno-red-zone -Wall -Wextra \
             -I. -I.. -I../common
LDFLAGS_LL := -m elf_x86_64 -T ../lib.ld -z max-page-size=4096 --emit-relocs -no-pie --no-relax

all: opengl.ll

build/opengl.o: opengl.c gl.h ../common/ovos.h ../common/ovgpu.h
	@mkdir -p build
	$(CC) $(CFLAGS_LL) -c opengl.c -o $@

opengl.ll: build/opengl.o ../lib.ld $(DEVOS_DIR)/tools/elf2ll.py
	$(LD) $(LDFLAGS_LL) build/opengl.o -o build/opengl_ll.elf
	$(PYTHON) $(DEVOS_DIR)/tools/elf2ll.py build/opengl_ll.elf $@
	@echo ">>> opengl.ll собрана!"

clean:
	rm -rf build opengl.ll
