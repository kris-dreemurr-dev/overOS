CC := gcc
LD := ld
NASM := nasm
BUILD := /tmp/overweb_build
LIBGCC := $(shell $(CC) -m64 -print-libgcc-file-name)
BEARSSL := ../../../libs/bearssl

CFLAGS := -m64 -std=c99 -O2 -ffreestanding -fno-pic -fno-pie \
          -fno-stack-protector -mno-red-zone -mcmodel=large \
          -I. -I../../../libs -I../../../libs/common -I$(BEARSSL)/inc

all: OVERWEB.PRG

$(BUILD)/crt0.o: ../../../asm/crt0.asm
	@mkdir -p $(BUILD)
	$(NASM) -f elf64 $< -o $@

$(BUILD)/overweb.o: overweb.c net_tls.h html_engine.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -c overweb.c -o $@

$(BUILD)/net_tls.o: net_tls.c net_tls.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -c net_tls.c -o $@

$(BUILD)/html_engine.o: html_engine.c html_engine.h net_tls.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -c html_engine.c -o $@

$(BUILD)/css_engine.o: css_engine.c css_engine.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -c css_engine.c -o $@


OVERWEB.PRG: $(BUILD)/overweb.elf
	python3 ../../../../tools/elf2prg.py $< $@ --desktop --stack 1024 --icon icon.svg --name "overWeb" --app overweb
	@echo ">>> OVERWEB.PRG собран!"

clean:
	rm -rf $(BUILD) OVERWEB.PRG

LH := litehtml
ENGINE := $(BUILD)/duk.o $(BUILD)/jsmath.o $(BUILD)/jumps.o $(patsubst %.cpp,$(BUILD)/%.o,$(wildcard $(LH)/src/*.cpp) port.cpp runtime.cpp js.cpp) \
          $(patsubst %.c,$(BUILD)/%.o,$(wildcard $(LH)/src/gumbo/*.c))
FLAGS := -O2 -DNDEBUG -fno-builtin -fno-stack-protector -fno-pie -mcmodel=large -mno-red-zone \
         -ffunction-sections -fdata-sections -MMD -MP -I$(LH)/include -I$(LH)/include/litehtml \
         -I$(LH)/src/gumbo/include -I$(LH)/src/gumbo/include/gumbo
$(BUILD)/%.o: %.cpp
	@mkdir -p $(@D)
	$(CXX) $(FLAGS) -std=c++17 -fno-rtti -fno-exceptions -fno-threadsafe-statics -c $< -o $@
$(BUILD)/litehtml/%.o: litehtml/%.c ascii.h
	@mkdir -p $(@D)
	$(CC) $(FLAGS) -include ascii.h -c $< -o $@
-include $(ENGINE:.o=.d)
OBJS := $(BUILD)/crt0.o $(BUILD)/overweb.o $(BUILD)/net_tls.o $(BUILD)/html_engine.o $(BUILD)/css_engine.o $(ENGINE)
$(BUILD)/overweb.elf: $(OBJS) $(BUILD)/containers.a overweb.ld $(BEARSSL)/libbearssl.a
	$(LD) --gc-sections -m elf_x86_64 -T overweb.ld -no-pie $(OBJS) $(BEARSSL)/libbearssl.a $(BUILD)/containers.a $(LIBGCC) -o $@

$(BUILD)/containers.a:
	@mkdir -p $(@D)
	cd $(@D) && ar x $(shell $(CXX) -print-file-name=libstdc++.a) tree.o list.o list-aux.o list-aux-2.o && ar rcs containers.a tree.o list.o list-aux.o list-aux-2.o

# Test the same objects and startup constructors on Linux x86-64.
.PHONY: check
check: $(ENGINE) $(BUILD)/containers.a smoke.c ../../../libs/libc/libc.c
	$(CC) $(CFLAGS) -std=gnu99 -ffunction-sections -c smoke.c -o $(BUILD)/smoke.o
	$(CC) $(CFLAGS) -ffunction-sections -Dmalloc=unused_malloc -Dfree=unused_free -Dmemchr=unused_memchr -Dabs=unused_abs -Disdigit=unused_digit -Disspace=unused_space -Disalnum=unused_alnum -Dtolower=unused_lower -c ../../../libs/libc/libc.c -o $(BUILD)/testlib.o
	$(LD) --gc-sections -T overweb.ld $(BUILD)/smoke.o $(BUILD)/testlib.o $(ENGINE) $(BUILD)/containers.a $(LIBGCC) -o $(BUILD)/smoke
	$(BUILD)/smoke

$(BUILD)/duk.o: duktape/duktape.c duktape/duk_config.h duktape/duktape.h
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -ffunction-sections -fdata-sections -c $< -o $@
$(BUILD)/jsmath.o: ../../../libs/libm/libm.c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -ffunction-sections -c $< -o $@
$(BUILD)/jumps.o: jumps.c
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -c $< -o $@
