CC := gcc
LD := ld
NASM := nasm
BUILD := /tmp/ovdrv_build

CFLAGS := -m64 -std=c99 -O2 -ffreestanding -fno-pic -fno-pie \
          -fno-stack-protector -mno-red-zone -mcmodel=large \
          -I. -I../../../libs -I../../../libs/common

all: ovdrv.prg

$(BUILD)/crt0.o: ../../../asm/crt0.asm
	@mkdir -p $(BUILD)
	$(NASM) -f elf64 $< -o $@

$(BUILD)/ovdrv.o: ovdrv.c
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -c ovdrv.c -o $@

$(BUILD)/ovdrv.elf: $(BUILD)/crt0.o $(BUILD)/ovdrv.o
	$(LD) -m elf_x86_64 -T ../../../../user.ld -no-pie $(BUILD)/crt0.o $(BUILD)/ovdrv.o -o $@

ovdrv.prg: $(BUILD)/ovdrv.elf
	python3 ../../../../tools/elf2prg.py $< $@ --desktop --stack 256 --icon icon.svg --name "Диспетчер драйверов" --app ovdrv
	@echo ">>> ovdrv.prg собран!"

clean:
	rm -rf $(BUILD) ovdrv.prg
