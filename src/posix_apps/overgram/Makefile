BR := ../../libs/bearssl
CC := gcc
CFLAGS := -O2 -Wall -Wextra -pthread -I. -I$(BR)/inc -I$(BR)/src

BR_SRCS := \
	$(BR)/src/hash/sha1.c \
	$(BR)/src/hash/sha2small.c \
	$(BR)/src/codec/dec32be.c \
	$(BR)/src/codec/enc32be.c \
	$(BR)/src/codec/ccopy.c \
	$(BR)/src/symcipher/aes_big_cbcenc.c \
	$(BR)/src/symcipher/aes_big_cbcdec.c \
	$(BR)/src/symcipher/aes_big_enc.c \
	$(BR)/src/symcipher/aes_big_dec.c \
	$(BR)/src/symcipher/aes_common.c \
	$(BR)/src/rsa/rsa_i31_pub.c \
	$(wildcard $(BR)/src/int/i31_*.c) \
	$(BR)/src/int/i32_div32.c

all: overgram.elf

overgram.elf: overgram.c mtproto.c mtproto.h qr.h tg_keys.h
	$(CC) $(CFLAGS) overgram.c mtproto.c $(BR_SRCS) -o $@

clean:
	rm -f overgram.elf

.PHONY: all clean
