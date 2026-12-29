// qr.h — компактный, 100% стандартный (ISO/IEC 18004) кодировщик QR-кода
// Version 4-L (33x33 модуля, Byte mode до 78 байт — идеально для tg://login?token=...).
#ifndef OVERGRAM_QR_H
#define OVERGRAM_QR_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#define QR_SIZE 33

typedef struct {
    uint8_t mod[QR_SIZE][QR_SIZE]; // 1 = чёрный, 0 = белый
    uint8_t fn[QR_SIZE][QR_SIZE];  // 1 = служебный модуль (не маскировать)
} qr_code_t;

static uint8_t qr_gf_mul(uint8_t a, uint8_t b) {
    uint8_t r = 0;
    for (int i = 0; i < 8; i++) {
        if (b & 1) r ^= a;
        int hi = a & 0x80;
        a <<= 1;
        if (hi) a ^= 0x1D; // x^8 + x^4 + x^3 + x^2 + 1
        b >>= 1;
    }
    return r;
}

static void qr_set_fn(qr_code_t* q, int x, int y, uint8_t v) {
    if (x >= 0 && x < QR_SIZE && y >= 0 && y < QR_SIZE) {
        q->mod[y][x] = v;
        q->fn[y][x]  = 1;
    }
}

static void qr_draw_finder(qr_code_t* q, int ox, int oy) {
    for (int dy = -1; dy <= 7; dy++) {
        for (int dx = -1; dx <= 7; dx++) {
            int x = ox + dx, y = oy + dy;
            if (x < 0 || x >= QR_SIZE || y < 0 || y >= QR_SIZE) continue;
            uint8_t v = 0;
            if (dx >= 0 && dx <= 6 && dy >= 0 && dy <= 6) {
                if (dx == 0 || dx == 6 || dy == 0 || dy == 6 ||
                    (dx >= 2 && dx <= 4 && dy >= 2 && dy <= 4)) v = 1;
            }
            qr_set_fn(q, x, y, v);
        }
    }
}

static void qr_draw_align(qr_code_t* q, int cx, int cy) {
    for (int dy = -2; dy <= 2; dy++) {
        for (int dx = -2; dx <= 2; dx++) {
            int adx = dx < 0 ? -dx : dx;
            int ady = dy < 0 ? -dy : dy;
            uint8_t v = (adx == 2 || ady == 2 || (dx == 0 && dy == 0)) ? 1 : 0;
            qr_set_fn(q, cx + dx, cy + dy, v);
        }
    }
}

// Кодирует строку text (до 78 байт) в QR Version 4-L (33x33)
static int qr_encode_v4l(const char* text, qr_code_t* q) {
    size_t len = strlen(text);
    if (len > 78) return -1;
    memset(q, 0, sizeof(*q));

    // 1. Поток данных: 80 кодовых слов (640 бит)
    uint8_t codewords[100];
    memset(codewords, 0, sizeof(codewords));
    int bitpos = 0;
    #define PUT_BITS(val, nbits) do { \
        for (int _b = (nbits) - 1; _b >= 0; _b--) { \
            if (((val) >> _b) & 1) codewords[bitpos >> 3] |= (uint8_t)(1U << (7 - (bitpos & 7))); \
            bitpos++; \
        } \
    } while (0)

    PUT_BITS(0x4, 4);        // Byte mode
    PUT_BITS((uint32_t)len, 8);
    for (size_t i = 0; i < len; i++) PUT_BITS((uint8_t)text[i], 8);
    int rem = 640 - bitpos;
    PUT_BITS(0, rem < 4 ? rem : 4); // Terminator
    while (bitpos & 7) bitpos++;
    static const uint8_t pad_bytes[2] = { 0xEC, 0x11 };
    int pi = 0;
    while (bitpos < 640) {
        codewords[bitpos >> 3] = pad_bytes[pi & 1];
        bitpos += 8;
        pi++;
    }
    #undef PUT_BITS

    // 2. Reed-Solomon ECC: 20 проверочных байт (генератор степени 20)
    uint8_t gen[21];
    memset(gen, 0, sizeof(gen));
    gen[0] = 1;
    uint8_t root = 1;
    for (int i = 0; i < 20; i++) {
        for (int j = i + 1; j >= 1; j--)
            gen[j] = gen[j - 1] ^ qr_gf_mul(gen[j], root);
        gen[0] = qr_gf_mul(gen[0], root);
        root = qr_gf_mul(root, 2);
    }
    // Полином деления (gen[20]=1 — старший)
    uint8_t ecc[20];
    memset(ecc, 0, sizeof(ecc));
    for (int i = 0; i < 80; i++) {
        uint8_t factor = codewords[i] ^ ecc[0];
        memmove(ecc, ecc + 1, 19);
        ecc[19] = 0;
        for (int j = 0; j < 20; j++)
            ecc[j] ^= qr_gf_mul(gen[19 - j], factor);
    }
    memcpy(codewords + 80, ecc, 20);

    // 3. Служебные шаблоны
    qr_draw_finder(q, 0, 0);
    qr_draw_finder(q, QR_SIZE - 7, 0);
    qr_draw_finder(q, 0, QR_SIZE - 7);
    qr_draw_align(q, 26, 26);

    for (int i = 8; i < QR_SIZE - 8; i++) {
        qr_set_fn(q, i, 6, (uint8_t)((i & 1) == 0));
        qr_set_fn(q, 6, i, (uint8_t)((i & 1) == 0));
    }
    qr_set_fn(q, 8, QR_SIZE - 8, 1); // Dark module

    // Резервируем форматную информацию (ECC L=01, Mask 0=000 -> 0x77C4)
    uint16_t fmt = 0x77C4;
    for (int i = 0; i <= 5; i++) qr_set_fn(q, 8, i, (uint8_t)((fmt >> i) & 1));
    qr_set_fn(q, 8, 7, (uint8_t)((fmt >> 6) & 1));
    qr_set_fn(q, 8, 8, (uint8_t)((fmt >> 7) & 1));
    qr_set_fn(q, 7, 8, (uint8_t)((fmt >> 8) & 1));
    for (int i = 9; i < 15; i++) qr_set_fn(q, 14 - i, 8, (uint8_t)((fmt >> i) & 1));

    for (int i = 0; i < 8; i++) qr_set_fn(q, QR_SIZE - 1 - i, 8, (uint8_t)((fmt >> i) & 1));
    for (int i = 8; i < 15; i++) qr_set_fn(q, 8, QR_SIZE - 15 + i, (uint8_t)((fmt >> i) & 1));

    // 4. Размещаем биты данных змейкой справа налево + применяем Mask 0: (x + y) % 2 == 0
    int idx = 0, total_bits = 100 * 8;
    int up = 1;
    for (int x = QR_SIZE - 1; x >= 1; x -= 2) {
        if (x == 6) x = 5;
        for (int step = 0; step < QR_SIZE; step++) {
            int y = up ? (QR_SIZE - 1 - step) : step;
            for (int dx = 0; dx < 2; dx++) {
                int xx = x - dx;
                if (q->fn[y][xx]) continue;
                uint8_t bit = 0;
                if (idx < total_bits) {
                    bit = (uint8_t)((codewords[idx >> 3] >> (7 - (idx & 7))) & 1);
                    idx++;
                }
                if (((xx + y) & 1) == 0) bit ^= 1; // Mask 0
                q->mod[y][xx] = bit;
            }
        }
        up = !up;
    }
    return 0;
}

#endif
