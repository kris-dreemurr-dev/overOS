CC := gcc
LD := ld
NASM := nasm
BUILD := /tmp/cmd_bin_build

CFLAGS := -m64 -std=c99 -O2 -ffreestanding -fno-pic -fno-pie \
          -fno-stack-protector -mno-red-zone -mcmodel=large \
          -I../libs/common

BINS := dmesg.elf uname.elf free.elf uptime.elf

all: $(BINS)

$(BUILD)/crt0.o: ../asm/crt0.asm
	@mkdir -p $(BUILD)
	$(NASM) -f elf64 $< -o $@

%.elf: %.c $(BUILD)/crt0.o elf64.ld
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $(BUILD)/$*.o
	$(LD) -m elf_x86_64 -T elf64.ld -no-pie $(BUILD)/crt0.o $(BUILD)/$*.o -o $@
	@echo ">>> Built native ELF64: $@"

clean:
	rm -rf $(BUILD) $(BINS)
