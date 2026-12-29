CC := gcc
AR := ar
BUILD_DIR := /tmp/tinygl_overos_build

CFLAGS := -m64 -std=gnu99 -O3 -ffreestanding -fno-pic -fno-pie \
          -fno-stack-protector -fno-builtin -mno-red-zone -mcmodel=large \
          -Iinclude -Isrc -I../../files/progs/Quake2/compat -I.. -I../common

SRCS := api.c list.c vertex.c init.c matrix.c texture.c \
        misc.c clear.c light.c clip.c select.c get.c \
        zbuffer.c zline.c ztriangle.c \
        zmath.c image_util.c msghandling.c \
        arrays.c specbuf.c memory.c ztext.c zraster.c accum.c zpostprocess.c

OBJS := $(patsubst %.c, $(BUILD_DIR)/%.o, $(SRCS))

all: libTinyGL.a

$(BUILD_DIR)/%.o: src/%.c
	@mkdir -p $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

libTinyGL.a: $(OBJS)
	$(AR) rcs $@ $(OBJS)
	@echo ">>> overOS libTinyGL.a (OpenGL 1.x) ready!"

clean:
	rm -rf $(BUILD_DIR) libTinyGL.a
