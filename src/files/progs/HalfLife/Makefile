CC := gcc
CXX := g++
LD := ld
NASM := nasm

BUILD_DIR := /tmp/hl_build
CRT0_SRC  := ../../../asm/crt0.asm
LIBGCC    := $(shell $(CC) -m64 -print-libgcc-file-name)

XASH  := xash3d-fwgs
HLSDK := hlsdk-portable

CFLAGS_BASE := -m64 -std=gnu99 -O2 -ffreestanding -fno-pic -fno-pie \
               -fno-stack-protector -fno-builtin -mno-red-zone -mcmodel=large \
               -D__linux__ -DXASH_VIDEO=4 -DXASH_SOUND=0 -DXASH_INPUT=3 -DXASH_TIMER=4 \
               -DXASH_MESSAGEBOX=0 -DXASH_LIB=3 -DXASH_AVI=0 \
               -DXASH_INTERNAL_GAMELIBS -DXASH_REF_SOFT_ENABLED=1 \
               -DXASH_REF_GL_ENABLED=0 -DXASH_NO_ASYNC_NS_RESOLVE \
               -DXASH_GAMEDIR=\"valve\" -DXASH_STATIC_LIBS=1 \
               -I. -Icompat -I../Quake2/compat -I../../../libs -I../../../libs/common \
               -I$(XASH)/3rdparty/library_suffix/include \
               -I$(XASH)/public -I$(XASH)/common -I$(XASH)/pm_shared \
               -I$(XASH)/engine -I$(XASH)/filesystem

CFLAGS_ENG := $(CFLAGS_BASE) -DENGINE_DLL=1 \
              -I$(XASH)/engine -I$(XASH)/engine/common -I$(XASH)/engine/client \
              -I$(XASH)/engine/client/sound -I$(XASH)/engine/client/vgui \
              -I$(XASH)/engine/common/imagelib -I$(XASH)/engine/common/soundlib \
              -I$(XASH)/engine/server -I$(XASH)/engine/platform -I$(XASH)/3rdparty/MultiEmulator/include

CFLAGS_FS  := $(CFLAGS_BASE) -I$(XASH)/filesystem

CFLAGS_REF := $(CFLAGS_BASE) -DREF_DLL=1 -I$(XASH)/ref/soft -I$(XASH)/ref/common -I$(XASH)/engine/common

SRCS_ROOT := overos_hl.c overos_hl_stubs.c mini_libc.c

SRCS_PUBLIC := $(filter-out $(XASH)/public/build_vcs.c, $(wildcard $(XASH)/public/*.c))

SRCS_FS := $(filter-out $(XASH)/filesystem/android.c, $(wildcard $(XASH)/filesystem/*.c))

SRCS_REF_SOFT := $(wildcard $(XASH)/ref/soft/*.c) \
                 $(wildcard $(XASH)/ref/common/*.c)

SRCS_ENG := $(filter-out $(XASH)/engine/common/launcher.c $(XASH)/engine/common/net_ws.c \
            $(XASH)/engine/common/tests.c, $(wildcard $(XASH)/engine/common/*.c)) \
            $(wildcard $(XASH)/engine/common/imagelib/*.c) \
            $(wildcard $(XASH)/engine/common/soundlib/*.c) \
            $(wildcard $(XASH)/engine/common/http/*.c) \
            $(wildcard $(XASH)/engine/client/*.c) \
            $(wildcard $(XASH)/engine/client/dll_int/*.c) \
            $(wildcard $(XASH)/engine/client/input/*.c) \
            $(wildcard $(XASH)/engine/client/parse/*.c) \
            $(filter-out $(XASH)/engine/client/sound/voice.c, $(wildcard $(XASH)/engine/client/sound/*.c)) \
            $(filter-out $(XASH)/engine/client/soundlib/snd_ogg_opus.c $(XASH)/engine/client/soundlib/snd_ogg_vorbis.c $(XASH)/engine/client/soundlib/snd_mp3.c, $(wildcard $(XASH)/engine/client/soundlib/*.c)) \
            $(wildcard $(XASH)/engine/client/vgui/*.c) \
            $(XASH)/engine/client/avi/avi_ffmpeg.c \
            $(wildcard $(XASH)/engine/server/*.c)

ZLIB_DIR := ../Quake3/ioq3/code/thirdparty/zlib-1.3.1
ZLIB_SRCS := adler32.c crc32.c inffast.c inflate.c inftrees.c zutil.c

# ---- hlsdk-portable (server + client) ----
CXXFLAGS_HLSDK := -m64 -O2 -fno-exceptions -fno-rtti -fno-pic -fno-pie \
                  -fno-stack-protector -mno-red-zone -mcmodel=large \
                  -Wno-write-strings -Wno-narrowing -Wno-unused-result -Wno-invalid-offsetof \
                  -D__linux__ -D_LINUX -Dstricmp=strcasecmp -Dstrnicmp=strncasecmp -D_vsnprintf=vsnprintf

CFLAGS_HLSDK   := -m64 -std=gnu99 -O2 -fno-pic -fno-pie \
                  -fno-stack-protector -mno-red-zone -mcmodel=large \
                  -D__linux__ -D_LINUX -Dstricmp=strcasecmp -Dstrnicmp=strncasecmp

INC_SRV := -I$(HLSDK)/dlls -I$(HLSDK)/common -I$(HLSDK)/engine \
           -I$(HLSDK)/pm_shared -I$(HLSDK)/game_shared -I$(HLSDK)/public

INC_CLI := -I$(HLSDK)/cl_dll -I$(HLSDK)/dlls -I$(HLSDK)/common \
           -I$(HLSDK)/engine -I$(HLSDK)/pm_shared -I$(HLSDK)/game_shared \
           -I$(HLSDK)/public -I$(HLSDK)/utils/vgui/include

SRCS_SRV_CPP := $(filter-out $(HLSDK)/dlls/mpstubb.cpp $(HLSDK)/dlls/stats.cpp $(HLSDK)/dlls/Wxdebug.cpp, \
                $(wildcard $(HLSDK)/dlls/*.cpp) $(wildcard $(HLSDK)/dlls/wpn_shared/*.cpp)) \
                $(HLSDK)/game_shared/voice_gamemgr.cpp
SRCS_SRV_C   := $(wildcard $(HLSDK)/pm_shared/*.c) $(HLSDK)/public/safe_snprintf.c \
                $(HLSDK)/external/openbsd/strlcpy.c $(HLSDK)/external/openbsd/strlcat.c

SRCS_CLI_CPP := $(filter-out $(HLSDK)/cl_dll/GameStudioModelRenderer_Sample.cpp \
                $(HLSDK)/cl_dll/voice_status.cpp \
                $(wildcard $(HLSDK)/cl_dll/vgui_*.cpp), \
                $(wildcard $(HLSDK)/cl_dll/*.cpp) $(wildcard $(HLSDK)/cl_dll/hl/*.cpp)) \
                cl_vgui_stub.cpp \
                $(filter-out $(HLSDK)/game_shared/voice_vgui_tweakdlg.cpp \
                $(HLSDK)/game_shared/voice_gamemgr.cpp $(HLSDK)/game_shared/voice_status.cpp \
                $(wildcard $(HLSDK)/game_shared/vgui_*.cpp), \
                $(wildcard $(HLSDK)/game_shared/*.cpp)) \
                $(HLSDK)/dlls/crossbow.cpp $(HLSDK)/dlls/crowbar.cpp $(HLSDK)/dlls/egon.cpp \
                $(HLSDK)/dlls/gauss.cpp $(HLSDK)/dlls/glock.cpp $(HLSDK)/dlls/handgrenade.cpp \
                $(HLSDK)/dlls/hornetgun.cpp $(HLSDK)/dlls/mp5.cpp $(HLSDK)/dlls/python.cpp \
                $(HLSDK)/dlls/rpg.cpp $(HLSDK)/dlls/satchel.cpp $(HLSDK)/dlls/shotgun.cpp \
                $(HLSDK)/dlls/squeakgrenade.cpp $(HLSDK)/dlls/tripmine.cpp
SRCS_CLI_C   := $(wildcard $(HLSDK)/pm_shared/*.c) $(HLSDK)/public/safe_snprintf.c \
                $(HLSDK)/external/openbsd/strlcpy.c $(HLSDK)/external/openbsd/strlcat.c

OBJS_ROOT   := $(patsubst %.c, $(BUILD_DIR)/%.o, $(SRCS_ROOT)) $(BUILD_DIR)/overos_cxx_rt.o
OBJS_PUBLIC := $(patsubst %.c, $(BUILD_DIR)/%.o, $(SRCS_PUBLIC))
OBJS_FS     := $(patsubst %.c, $(BUILD_DIR)/%.o, $(SRCS_FS))
OBJS_REF    := $(patsubst %.c, $(BUILD_DIR)/%.o, $(SRCS_REF_SOFT))
OBJS_ENG    := $(patsubst %.c, $(BUILD_DIR)/%.o, $(SRCS_ENG))
OBJS_ZLIB   := $(patsubst %.c, $(BUILD_DIR)/zlib/%.o, $(ZLIB_SRCS))
OBJS_SRV    := $(patsubst %.cpp, $(BUILD_DIR)/srv/%.o, $(SRCS_SRV_CPP)) \
               $(patsubst %.c, $(BUILD_DIR)/srv/%.o, $(SRCS_SRV_C))
OBJS_CLI    := $(patsubst %.cpp, $(BUILD_DIR)/cli/%.o, $(SRCS_CLI_CPP)) \
               $(patsubst %.c, $(BUILD_DIR)/cli/%.o, $(SRCS_CLI_C))

ALL_OBJS := $(BUILD_DIR)/crt0.o $(OBJS_ROOT) $(OBJS_PUBLIC) \
            $(BUILD_DIR)/libfs_merged.o $(BUILD_DIR)/libref_merged.o \
            $(BUILD_DIR)/libserver_merged.o $(BUILD_DIR)/libclient_merged.o \
            $(OBJS_ENG) $(OBJS_ZLIB)

all: HALFLIFE.PRG

$(BUILD_DIR)/crt0.o: $(CRT0_SRC)
	@mkdir -p $(BUILD_DIR)
	$(NASM) -f elf64 $< -o $@

$(BUILD_DIR)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_ENG) -c $< -o $@

$(BUILD_DIR)/$(XASH)/filesystem/%.o: $(XASH)/filesystem/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_FS) -c $< -o $@

$(BUILD_DIR)/$(XASH)/ref/soft/%.o: $(XASH)/ref/soft/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_REF) -c $< -o $@

$(BUILD_DIR)/$(XASH)/ref/common/%.o: $(XASH)/ref/common/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_REF) -c $< -o $@

$(BUILD_DIR)/zlib/%.o: $(ZLIB_DIR)/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) -I$(ZLIB_DIR) -c $< -o $@

$(BUILD_DIR)/libfs_merged.o: $(OBJS_FS)
	$(LD) -m elf_x86_64 -r $(OBJS_FS) -o $@.tmp
	objcopy --keep-global-symbol=GetFSAPI $@.tmp $@
	rm -f $@.tmp

$(BUILD_DIR)/libref_merged.o: $(OBJS_REF)
	$(LD) -m elf_x86_64 -r $(OBJS_REF) -o $@.tmp
	objcopy --keep-global-symbol=GetRefAPI $@.tmp $@
	rm -f $@.tmp

$(BUILD_DIR)/overos_cxx_rt.o: overos_cxx_rt.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS_HLSDK) -c $< -o $@

$(BUILD_DIR)/srv/%.o: %.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS_HLSDK) -DHL_DLL -DGAME_DLL $(INC_SRV) -c $< -o $@

$(BUILD_DIR)/srv/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_HLSDK) -DHL_DLL -DGAME_DLL $(INC_SRV) -c $< -o $@

$(BUILD_DIR)/cli/%.o: %.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS_HLSDK) -DCLIENT_DLL -DCLIENT_WEAPONS $(INC_CLI) -c $< -o $@

$(BUILD_DIR)/cli/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_HLSDK) -DCLIENT_DLL -DCLIENT_WEAPONS $(INC_CLI) -c $< -o $@

$(BUILD_DIR)/libserver_merged.o: $(OBJS_SRV) gen_syms.py partial.ld
	$(LD) -m elf_x86_64 -r --force-group-allocation -T partial.ld $(OBJS_SRV) -o $(BUILD_DIR)/libserver_raw.o
	python3 gen_syms.py $(BUILD_DIR)/libserver_raw.o g_hl_server_syms $(BUILD_DIR)/srv_exports.c
	$(CC) $(CFLAGS_HLSDK) -c $(BUILD_DIR)/srv_exports.c -o $(BUILD_DIR)/srv_exports.o
	$(LD) -m elf_x86_64 -r --force-group-allocation -T partial.ld $(BUILD_DIR)/libserver_raw.o $(BUILD_DIR)/srv_exports.o -o $@.tmp
	objcopy --keep-global-symbol=g_hl_server_syms $@.tmp $@
	rm -f $@.tmp $(BUILD_DIR)/libserver_raw.o

$(BUILD_DIR)/libclient_merged.o: $(OBJS_CLI) gen_syms.py partial.ld
	$(LD) -m elf_x86_64 -r --force-group-allocation -T partial.ld $(OBJS_CLI) -o $(BUILD_DIR)/libclient_raw.o
	python3 gen_syms.py $(BUILD_DIR)/libclient_raw.o g_hl_client_syms $(BUILD_DIR)/cli_exports.c
	$(CC) $(CFLAGS_HLSDK) -c $(BUILD_DIR)/cli_exports.c -o $(BUILD_DIR)/cli_exports.o
	$(LD) -m elf_x86_64 -r --force-group-allocation -T partial.ld $(BUILD_DIR)/libclient_raw.o $(BUILD_DIR)/cli_exports.o -o $@.tmp
	objcopy --keep-global-symbol=g_hl_client_syms $@.tmp $@
	rm -f $@.tmp $(BUILD_DIR)/libclient_raw.o

$(BUILD_DIR)/halflife.elf: $(ALL_OBJS)
	$(LD) -m elf_x86_64 -T halflife.ld $(ALL_OBJS) $(LIBGCC) -o $@

HALFLIFE.PRG: $(BUILD_DIR)/halflife.elf
	python3 ../../../../tools/elf2prg.py $< $@ --desktop --stack 4096 --icon icon.svg --name "Half-Life" --app halflife
	@echo ">>> HALFLIFE.PRG собран!"

clean:
	rm -rf $(BUILD_DIR) HALFLIFE.PRG
