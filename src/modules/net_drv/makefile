# Сборка перезагружаемого сетевого драйвера /drivers/net.drv
CC := gcc
LD := ld
BUILD := /tmp/net_drv_build

CFLAGS := -m64 -std=c99 -O2 -ffreestanding -fPIE -fvisibility=hidden -fno-plt \
          -fno-stack-protector -mno-red-zone -Wall -Wextra

all: net.drv

$(BUILD)/net_drv.o: net_drv.c ../../drivers/api.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -c net_drv.c -o $@

$(BUILD)/net_drv.elf: $(BUILD)/net_drv.o ../module.ld
	$(LD) -m elf_x86_64 -T ../module.ld --emit-relocs -e driver_entry $< -o $@

net.drv: $(BUILD)/net_drv.elf
	python3 ../../../tools/elf2sys.py $< $@
	@echo ">>> net.drv готов!"
