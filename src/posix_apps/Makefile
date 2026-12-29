# Сборка нативных Linux x86_64 POSIX ELF (PIE) на CachyOS.
# Полученные бинарники запускаются напрямую на CachyOS и без изменений на overOS!

CC      := gcc
CFLAGS  := -m64 -std=c99 -O2 -Wall -Wextra -fPIE -nostdlib -ffreestanding -fno-stack-protector
LDFLAGS := -Wl,-pie,--no-dynamic-linker,-e,_start,-z,max-page-size=4096,--build-id=none

all: posix_hello.elf green_triangle.elf

posix_hello.elf: posix_hello.c
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $<

green_triangle.elf: green_triangle.c
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $<

clean:
	rm -f posix_hello.elf green_triangle.elf

.PHONY: all clean
