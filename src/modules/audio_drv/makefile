# Сборка перезагружаемого драйвера звука /drivers/audio.drv
CC := gcc
LD := ld
BUILD := /tmp/audio_drv_build

CFLAGS := -m64 -std=c99 -O2 -ffreestanding -fPIE -fvisibility=hidden -fno-plt \
          -fno-stack-protector -mno-red-zone -Wall -Wextra

all: audio.drv

$(BUILD)/audio_drv.o: audio_drv.c ../../drivers/api.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -c audio_drv.c -o $@

$(BUILD)/audio_drv.elf: $(BUILD)/audio_drv.o ../module.ld
	$(LD) -m elf_x86_64 -T ../module.ld --emit-relocs -e driver_entry $< -o $@

audio.drv: $(BUILD)/audio_drv.elf
	python3 ../../../tools/elf2sys.py $< $@
	@echo ">>> audio.drv готов!"
