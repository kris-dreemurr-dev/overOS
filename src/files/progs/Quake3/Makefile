CC := gcc
LD := ld
NASM := nasm

BUILD_DIR := /tmp/q3_build
CRT0_SRC  := ../../../asm/crt0.asm
TINYGL_LIB := ../../../libs/tinygl/libTinyGL.a
LIBGCC    := $(shell $(CC) -m64 -print-libgcc-file-name)

CFLAGS := -m64 -std=gnu99 -O2 -ffreestanding -fno-pic -fno-pie \
          -fno-stack-protector -fno-builtin -mno-red-zone -mcmodel=large \
          -D__linux__ -DARCH_STRING=\"x86_64\" -DPRODUCT_VERSION=\"1.36\" \
          -DBOTLIB -DUSE_INTERNAL_ZLIB -DUSE_INTERNAL_JPEG -DNO_VM_COMPILED -DSTANDALONE \
          -I. -Icompat -I../Quake2/compat -I../../../libs/tinygl/include -I../../../libs/tinygl/src \
          -I../../../libs -I../../../libs/common \
          -Iioq3/code/qcommon -Iioq3/code/client -Iioq3/code/server -Iioq3/code/botlib \
          -Iioq3/code/renderercommon -Iioq3/code/renderergl1 \
          -Iioq3/code/thirdparty/zlib-1.3.1 -Iioq3/code/thirdparty/jpeg-9f

SRCS_ROOT := overos_q3.c qgl_tinygl.c mini_libc.c

SRCS_QCOMMON := $(filter-out ioq3/code/qcommon/net_ip.c \
                ioq3/code/qcommon/vm_x86.c ioq3/code/qcommon/vm_armv7l.c \
                ioq3/code/qcommon/vm_powerpc.c ioq3/code/qcommon/vm_sparc.c, \
                $(wildcard ioq3/code/qcommon/*.c))

SRCS_CLIENT := $(filter-out ioq3/code/client/cl_http_curl.c ioq3/code/client/cl_http_windows.c \
               ioq3/code/client/libmumblelink.c ioq3/code/client/qal.c \
               ioq3/code/client/snd_altivec.c ioq3/code/client/snd_codec_ogg.c \
               ioq3/code/client/snd_codec_opus.c ioq3/code/client/snd_openal.c, \
               $(wildcard ioq3/code/client/*.c))

SRCS_SERVER := $(filter-out ioq3/code/server/sv_rankings.c, $(wildcard ioq3/code/server/*.c))

SRCS_BOTLIB := $(wildcard ioq3/code/botlib/*.c)

SRCS_RCOMMON := $(filter-out ioq3/code/renderercommon/tr_subs.c, \
                $(wildcard ioq3/code/renderercommon/*.c))

SRCS_RGL1 := $(filter-out ioq3/code/renderergl1/tr_altivec.c, \
             $(wildcard ioq3/code/renderergl1/*.c))

SRCS_ZLIB := ioq3/code/thirdparty/zlib-1.3.1/adler32.c \
             ioq3/code/thirdparty/zlib-1.3.1/crc32.c \
             ioq3/code/thirdparty/zlib-1.3.1/inffast.c \
             ioq3/code/thirdparty/zlib-1.3.1/inflate.c \
             ioq3/code/thirdparty/zlib-1.3.1/inftrees.c \
             ioq3/code/thirdparty/zlib-1.3.1/zutil.c

SRCS_JPEG := ioq3/code/thirdparty/jpeg-9f/jaricom.c \
             ioq3/code/thirdparty/jpeg-9f/jcapimin.c \
             ioq3/code/thirdparty/jpeg-9f/jcapistd.c \
             ioq3/code/thirdparty/jpeg-9f/jcarith.c \
             ioq3/code/thirdparty/jpeg-9f/jccoefct.c \
             ioq3/code/thirdparty/jpeg-9f/jccolor.c \
             ioq3/code/thirdparty/jpeg-9f/jcdctmgr.c \
             ioq3/code/thirdparty/jpeg-9f/jchuff.c \
             ioq3/code/thirdparty/jpeg-9f/jcinit.c \
             ioq3/code/thirdparty/jpeg-9f/jcmainct.c \
             ioq3/code/thirdparty/jpeg-9f/jcmarker.c \
             ioq3/code/thirdparty/jpeg-9f/jcmaster.c \
             ioq3/code/thirdparty/jpeg-9f/jcomapi.c \
             ioq3/code/thirdparty/jpeg-9f/jcparam.c \
             ioq3/code/thirdparty/jpeg-9f/jcprepct.c \
             ioq3/code/thirdparty/jpeg-9f/jcsample.c \
             ioq3/code/thirdparty/jpeg-9f/jctrans.c \
             ioq3/code/thirdparty/jpeg-9f/jdapimin.c \
             ioq3/code/thirdparty/jpeg-9f/jdapistd.c \
             ioq3/code/thirdparty/jpeg-9f/jdarith.c \
             ioq3/code/thirdparty/jpeg-9f/jdatadst.c \
             ioq3/code/thirdparty/jpeg-9f/jdatasrc.c \
             ioq3/code/thirdparty/jpeg-9f/jdcoefct.c \
             ioq3/code/thirdparty/jpeg-9f/jdcolor.c \
             ioq3/code/thirdparty/jpeg-9f/jddctmgr.c \
             ioq3/code/thirdparty/jpeg-9f/jdhuff.c \
             ioq3/code/thirdparty/jpeg-9f/jdinput.c \
             ioq3/code/thirdparty/jpeg-9f/jdmainct.c \
             ioq3/code/thirdparty/jpeg-9f/jdmarker.c \
             ioq3/code/thirdparty/jpeg-9f/jdmaster.c \
             ioq3/code/thirdparty/jpeg-9f/jdmerge.c \
             ioq3/code/thirdparty/jpeg-9f/jdpostct.c \
             ioq3/code/thirdparty/jpeg-9f/jdsample.c \
             ioq3/code/thirdparty/jpeg-9f/jdtrans.c \
             ioq3/code/thirdparty/jpeg-9f/jerror.c \
             ioq3/code/thirdparty/jpeg-9f/jfdctflt.c \
             ioq3/code/thirdparty/jpeg-9f/jfdctfst.c \
             ioq3/code/thirdparty/jpeg-9f/jfdctint.c \
             ioq3/code/thirdparty/jpeg-9f/jidctflt.c \
             ioq3/code/thirdparty/jpeg-9f/jidctfst.c \
             ioq3/code/thirdparty/jpeg-9f/jidctint.c \
             ioq3/code/thirdparty/jpeg-9f/jmemmgr.c \
             ioq3/code/thirdparty/jpeg-9f/jmemnobs.c \
             ioq3/code/thirdparty/jpeg-9f/jquant1.c \
             ioq3/code/thirdparty/jpeg-9f/jquant2.c \
             ioq3/code/thirdparty/jpeg-9f/jutils.c

ALL_SRCS := $(SRCS_ROOT) $(SRCS_QCOMMON) $(SRCS_CLIENT) $(SRCS_SERVER) $(SRCS_BOTLIB) \
            $(SRCS_RCOMMON) $(SRCS_RGL1) $(SRCS_ZLIB) $(SRCS_JPEG)

ALL_OBJS := $(BUILD_DIR)/crt0.o $(patsubst %.c, $(BUILD_DIR)/%.o, $(ALL_SRCS))

all: QUAKE3.PRG

$(BUILD_DIR)/crt0.o: $(CRT0_SRC)
	@mkdir -p $(BUILD_DIR)
	$(NASM) -f elf64 $< -o $@

$(BUILD_DIR)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/quake3.elf: $(ALL_OBJS) $(TINYGL_LIB)
	$(LD) -m elf_x86_64 -T quake3.ld -z muldefs $(ALL_OBJS) $(TINYGL_LIB) $(LIBGCC) -o $@

QUAKE3.PRG: $(BUILD_DIR)/quake3.elf
	python3 ../../../../tools/elf2prg.py $< $@ --desktop --stack 4096 --icon icon.svg --name "Quake III" --app quake3
	@echo ">>> QUAKE3.PRG собран!"

clean:
	rm -rf $(BUILD_DIR) QUAKE3.PRG
