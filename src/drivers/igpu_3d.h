// igpu_3d.h — пачка команд 3D-конвейера Haswell: залить прямоугольник
// пиксельным шейдером. Первый шаг рендера на GPU.
//
// Последовательность — как rendercopy_gen7.c из intel-gpu-tools (так Intel
// проверяет свои драйверы): вершинного шейдера нет, вершины сразу в
// экранных координатах — ровно то, что выдаёт геометрия движка overCraft,
// отсечения и viewport нет. Растеризатор GPU делит RECTLIST/TRILIST на
// пиксели и запускает на EU пиксельный шейдер (tools/gpu/shaders/color_ps.asm):
// цвет вершин, интерполированный по треугольнику, — в render target, а
// render target здесь сам экран (GGTT 0).
//
// Только формирование слов, без железа: общий для ядра (igpu.c) и стенда на
// ПК (tools/gpu/r3d_dump.c → ovdecode), который проверяет каждое поле
// декодером Mesa.
//
// Пачка — одна страница 4 КБ (до R3D_MAX_VERTS вершин): команды с 0, состояние с R3D_STATE. Все базы
// STATE_BASE_ADDRESS (поверхности, динамическое состояние, шейдеры) = адрес
// самой пачки, поэтому указатели в командах — смещения внутри неё.
#ifndef IGPU_3D_H
#define IGPU_3D_H

#include <stdint.h>
#include "igpu_cmd.h"

#define R3D_SIZE   4096
#define R3D_STATE  2048

#define GEN4_3D(p, o, s)  ((3u << 29) | ((uint32_t)(p) << 27) | ((uint32_t)(o) << 24) | ((uint32_t)(s) << 16))

// Шейдер «цвет из вершин» (tools/gpu/shaders/color_ps.asm; elk_asm -g hsw)
static const uint32_t r3d_color_ps[] = {
    0x0080005a, 0x2f0077bd, 0x000000c0, 0x008d0040,
    0x0080005a, 0x2f4077bd, 0x000000d0, 0x008d0040,
    0x0080005a, 0x2f8077bd, 0x000000e0, 0x008d0040,
    0x00800001, 0x2fc073fd, 0x00000000, 0x3f800000,
    0x05800032, 0x20000fa8, 0x008d0f00, 0x90031000,
};

// Вершина уже в экранных координатах (как после геометрии движка):
// x, y в пикселях, z, w; цвет 0..1. 32 байта
typedef struct { float x, y, z, w, r, g, b, a; } r3d_vert_t;
#define R3D_MAX_VERTS 32

static inline uint32_t r3d_f2u(float f) { union { float f; uint32_t u; } c; c.f = f; return c.u; }

// Собрать пачку в bb (4 КБ, её адрес в GGTT — bb_gtt). Цель — поверхность
// B8G8R8A8 в GGTT dst (шаг pitch, размер sw x sh). Вершины v: первые nrect
// (0 или 3) — RECTLIST (правый нижний, левый нижний, левый верхний угол),
// за ними ntri треугольников по 3 вершины (TRILIST).
// Возвращает длину командной части в байтах (до MI_BATCH_BUFFER_END включительно)
static inline uint32_t r3d_batch(uint32_t* bb, uint32_t bb_gtt, uint32_t dst, uint32_t pitch,
                                 int sw, int sh, const r3d_vert_t* v, int nrect, int ntri) {
    int nv = nrect + ntri * 3;
    if (nv > R3D_MAX_VERTS) return 0;
    for (int i = 0; i < R3D_SIZE / 4; i++) bb[i] = 0;
    // ---- состояние (с R3D_STATE) ----
    uint32_t* st = bb;
    uint32_t o = R3D_STATE / 4;
    // BLEND_STATE (64): src * 1 + dst * 0, зажать до [0, 1]
    const uint32_t blend = o * 4;
    st[o++] = 0x11u | (0x01u << 5) | (0u << 11);
    st[o++] = 3;
    o = (o + 15) & ~15u;
    // CC_VIEWPORT (32): глубина без ограничений
    const uint32_t ccvp = o * 4;
    st[o++] = r3d_f2u(-1e35f);
    st[o++] = r3d_f2u(1e35f);
    o = (o + 15) & ~15u;
    // шейдер (64)
    const uint32_t kernel = o * 4;
    for (unsigned i = 0; i < sizeof r3d_color_ps / 4; i++) st[o++] = r3d_color_ps[i];
    o = (o + 15) & ~15u;
    // вершины
    const uint32_t vb = o * 4;
    for (int i = 0; i < nv; i++) {
        const float* f = &v[i].x;
        for (int k = 0; k < 8; k++) st[o++] = r3d_f2u(f[k]);
    }
    o = (o + 7) & ~7u;
    // SURFACE_STATE (32) render target: 2D, B8G8R8A8_UNORM, линейный
    const uint32_t surf = o * 4;
    st[o + 0] = (1u << 29) | (0x0C0u << 18);
    st[o + 1] = dst;
    st[o + 2] = ((uint32_t)(sh - 1) << 16) | (uint32_t)(sw - 1);
    st[o + 3] = pitch - 1;
    st[o + 4] = 0;
    st[o + 5] = 1u << 16;                                 // MOCS: L3, кеш по PTE
    st[o + 6] = 0;
    st[o + 7] = (4u << 25) | (5u << 22) | (6u << 19) | (7u << 16);   // HSW: каналы R G B A как есть
    o += 8;
    // BINDING_TABLE (32): одна запись — render target
    const uint32_t bt = o * 4;
    st[o++] = surf;
    o = (o + 7) & ~7u;

    // ---- команды ----
    uint32_t n = 0;
    bb[n++] = GEN4_3D(1, 1, 4) | 0;                        // PIPELINE_SELECT: 3D

    bb[n++] = GEN4_3D(0, 1, 1) | (10 - 2);                 // STATE_BASE_ADDRESS
    bb[n++] = 0;                                           // general
    bb[n++] = bb_gtt | 1;                                  // surface state
    bb[n++] = bb_gtt | 1;                                  // dynamic state
    bb[n++] = 0;                                           // indirect object
    bb[n++] = bb_gtt | 1;                                  // instruction
    bb[n++] = 0;
    bb[n++] = 0 | 1;                                       // границы: без проверки
    bb[n++] = 0;
    bb[n++] = 0 | 1;

    bb[n++] = GEN4_3D(3, 1, 0x0D) | (4 - 2);               // 3DSTATE_MULTISAMPLE: 1 отсчёт
    bb[n++] = 0; bb[n++] = 0; bb[n++] = 0;
    bb[n++] = GEN4_3D(3, 0, 0x18) | (2 - 2);               // 3DSTATE_SAMPLE_MASK
    bb[n++] = 1;

    bb[n++] = GEN4_3D(3, 1, 0x16) | (2 - 2);               // PUSH_CONSTANT_ALLOC_PS
    bb[n++] = 8;
    bb[n++] = GEN4_3D(3, 0, 0x30) | (2 - 2);               // URB_VS: 64 записи
    bb[n++] = 64u | ((2u - 1) << 16) | (1u << 25);
    bb[n++] = GEN4_3D(3, 0, 0x31) | (2 - 2);               // URB_HS
    bb[n++] = 2u << 25;
    bb[n++] = GEN4_3D(3, 0, 0x32) | (2 - 2);               // URB_DS
    bb[n++] = 2u << 25;
    bb[n++] = GEN4_3D(3, 0, 0x33) | (2 - 2);               // URB_GS
    bb[n++] = 1u << 25;

    bb[n++] = GEN4_3D(3, 0, 0x10) | (6 - 2);               // 3DSTATE_VS: нет — вершины как есть
    for (int i = 0; i < 5; i++) bb[n++] = 0;
    bb[n++] = GEN4_3D(3, 0, 0x1b) | (7 - 2);               // HS
    for (int i = 0; i < 6; i++) bb[n++] = 0;
    bb[n++] = GEN4_3D(3, 0, 0x1c) | (4 - 2);               // TE
    for (int i = 0; i < 3; i++) bb[n++] = 0;
    bb[n++] = GEN4_3D(3, 0, 0x1d) | (6 - 2);               // DS
    for (int i = 0; i < 5; i++) bb[n++] = 0;
    bb[n++] = GEN4_3D(3, 0, 0x11) | (7 - 2);               // GS
    for (int i = 0; i < 6; i++) bb[n++] = 0;

    bb[n++] = GEN4_3D(3, 0, 0x12) | (4 - 2);               // CLIP: насквозь
    bb[n++] = 0; bb[n++] = 0; bb[n++] = 0;
    bb[n++] = GEN4_3D(3, 0, 0x21) | (2 - 2);               // VIEWPORT_STATE_POINTERS_SF_CL
    bb[n++] = 0;

    bb[n++] = GEN4_3D(3, 0, 0x13) | (7 - 2);               // SF: без отбраковки
    bb[n++] = 0;
    bb[n++] = 1u << 29;
    bb[n++] = 2u << 25;
    bb[n++] = 0; bb[n++] = 0; bb[n++] = 0;

    bb[n++] = GEN4_3D(3, 0, 0x14) | (3 - 2);               // WM: запускать PS
    bb[n++] = (1u << 29) | (1u << 11);
    bb[n++] = 0;

    bb[n++] = GEN4_3D(3, 0, 0x1e) | (3 - 2);               // STREAMOUT: нет
    bb[n++] = 0; bb[n++] = 0;

    n += (uint32_t)cmd_depth_stall_flush(bb + n);          // gen7: перед сменой буфера глубины
    bb[n++] = GEN4_3D(3, 0, 0x05) | (7 - 2);               // DEPTH_BUFFER: нулевой (NULL, D32F)
    bb[n++] = (7u << 29) | (1u << 18);
    for (int i = 0; i < 5; i++) bb[n++] = 0;
    bb[n++] = GEN4_3D(3, 0, 0x04) | (3 - 2);               // CLEAR_PARAMS
    bb[n++] = 0; bb[n++] = 0;

    bb[n++] = GEN4_3D(3, 0, 0x24) | (2 - 2);               // BLEND_STATE_POINTERS
    bb[n++] = blend;
    bb[n++] = GEN4_3D(3, 0, 0x23) | (2 - 2);               // VIEWPORT_STATE_POINTERS_CC
    bb[n++] = ccvp;

    bb[n++] = GEN4_3D(3, 0, 0x1f) | (14 - 2);              // SBE: один атрибут (как у igt)
    bb[n++] = (1u << 22) | (1u << 11) | (1u << 4);
    for (int i = 0; i < 12; i++) bb[n++] = 0;

    bb[n++] = GEN4_3D(3, 0, 0x20) | (8 - 2);               // 3DSTATE_PS
    bb[n++] = kernel;
    bb[n++] = 1u << 18;                                    // binding table: 1 запись, сэмплеров нет
    bb[n++] = 0;                                           // scratch
    bb[n++] = (40u << 23) | (1u << 12) | (1u << 10) | (1u << 1);   // потоки, sample mask, атрибуты, SIMD16
    bb[n++] = 6u << 16;                                    // начало данных потока в GRF
    bb[n++] = 0; bb[n++] = 0;

    // VUE: заголовок (нули), позиция, атрибут 0 = цвет. Оба — R32G32B32A32_FLOAT
    bb[n++] = GEN4_3D(3, 0, 9) | (2 * 3 + 1 - 2);          // VERTEX_ELEMENTS
    bb[n++] = (0u << 26) | (1u << 25) | (0x000u << 16) | 0;           // заголовок VUE: нули
    bb[n++] = (2u << 28) | (2u << 24) | (2u << 20) | (2u << 16);
    bb[n++] = (0u << 26) | (1u << 25) | (0x000u << 16) | 0;           // x, y, z, w
    bb[n++] = (1u << 28) | (1u << 24) | (1u << 20) | (1u << 16);
    bb[n++] = (0u << 26) | (1u << 25) | (0x000u << 16) | 16;          // r, g, b, a
    bb[n++] = (1u << 28) | (1u << 24) | (1u << 20) | (1u << 16);

    bb[n++] = GEN4_3D(3, 0, 8) | (5 - 2);                  // VERTEX_BUFFERS
    bb[n++] = (0u << 26) | (1u << 14) | 32;                // буфер 0, шаг 32 байта
    bb[n++] = bb_gtt + vb;
    bb[n++] = bb_gtt + vb + (uint32_t)nv * 32 - 1;         // последний байт вершин
    bb[n++] = 0;

    bb[n++] = GEN4_3D(3, 0, 0x2a) | (2 - 2);               // BINDING_TABLE_POINTERS_PS
    bb[n++] = bt;

    bb[n++] = GEN4_3D(3, 1, 0) | (4 - 2);                  // DRAWING_RECTANGLE: весь экран
    bb[n++] = 0;
    bb[n++] = ((uint32_t)(sh - 1) << 16) | (uint32_t)(sw - 1);
    bb[n++] = 0;

    if (nrect) {
        bb[n++] = GEN4_3D(3, 3, 0) | (7 - 2);              // 3DPRIMITIVE: RECTLIST
        bb[n++] = 0x0F;
        bb[n++] = 3;                                       // вершин
        bb[n++] = 0;                                       // с какой
        bb[n++] = 1;                                       // один экземпляр
        bb[n++] = 0;
        bb[n++] = 0;
    }
    if (ntri) {
        bb[n++] = GEN4_3D(3, 3, 0) | (7 - 2);              // 3DPRIMITIVE: TRILIST
        bb[n++] = 0x04;
        bb[n++] = (uint32_t)ntri * 3;
        bb[n++] = (uint32_t)nrect;
        bb[n++] = 1;
        bb[n++] = 0;
        bb[n++] = 0;
    }

    bb[n++] = 0x05000000u;                                 // MI_BATCH_BUFFER_END
    if (n & 1) bb[n++] = 0;
    return n * 4;
}

// ---------------------------------------------------------------- текстура и глубина
// Шейдер «текстура с перспективой и яркостью» (tools/gpu/shaders/tex_ps.asm)
static const uint32_t r3d_tex_ps[] = {
    0x0080005a, 0x228077bd, 0x000000c0, 0x008d0040,
    0x0080005a, 0x22c077bd, 0x000000d0, 0x008d0040,
    0x0080005a, 0x230077bd, 0x000000e0, 0x008d0040,
    0x0080005a, 0x234077bd, 0x000000f0, 0x008d0040,
    0x01800038, 0x238073bd, 0x008d0300, 0x008d0000,
    0x00800041, 0x2e2077bd, 0x008d0280, 0x008d0380,
    0x00800041, 0x2e6077bd, 0x008d02c0, 0x008d0380,
    0x02800031, 0x21800fa9, 0x008d0e20, 0x08840001,
    0x00800041, 0x2f0077bd, 0x008d0180, 0x008d0340,
    0x00800041, 0x2f4077bd, 0x008d01c0, 0x008d0340,
    0x00800041, 0x2f8077bd, 0x008d0200, 0x008d0340,
    0x00800001, 0x2fc073fd, 0x00000000, 0x3f800000,
    0x05800032, 0x20000fa8, 0x008d0f00, 0x90031000,
};

// Отладка (tools/gpu/shaders/texdbg_ps.asm): R = дробь u, G = дробь v, B = 1/w
static const uint32_t r3d_texdbg_ps[] = {
    0x0080005a, 0x228077bd, 0x000000c0, 0x008d0040,
    0x0080005a, 0x22c077bd, 0x000000d0, 0x008d0040,
    0x0080005a, 0x230077bd, 0x000000e0, 0x008d0040,
    0x0080005a, 0x234077bd, 0x000000f0, 0x008d0040,
    0x01800038, 0x238073bd, 0x008d0300, 0x008d0000,
    0x00800041, 0x2e2077bd, 0x008d0280, 0x008d0380,
    0x00800041, 0x2e6077bd, 0x008d02c0, 0x008d0380,
    0x00800043, 0x2f0003bd, 0x008d0e20, 0x00000000,
    0x00800043, 0x2f4003bd, 0x008d0e60, 0x00000000,
    0x00800001, 0x2f8003bd, 0x008d0300, 0x00000000,
    0x00800001, 0x2fc073fd, 0x00000000, 0x3f800000,
    0x05800032, 0x20000fa8, 0x008d0f00, 0x90031000,
};

// Вершина для текстуры: x, y в пикселях, z = 1/w (глубина, больше — ближе),
// w = 1; u/w, v/w (u, v — в повторах текстуры), 1/w, яркость 0..1
typedef struct { float x, y, z, w, uw, vw, iw, shade; } r3d_tvert_t;

#define R3D_DEBUG  1   // отладочный шейдер (texdbg_ps.asm)
#define R3D_LINEAR 2   // барицентрика «без перспективы» (нужен бит в 3DSTATE_CLIP)

// Пачка: треугольники ntri с текстурой tex (B8G8R8A8, tw x th, в GGTT) и
// z-буфером depth (D32_FLOAT, тайлы Y, шаг dpitch, размер sw x sh в GGTT).
// Глубина: проверка «больше» (1/w ближе), запись. 0 — не влезло
static inline uint32_t r3d_tex_batch(uint32_t* bb, uint32_t bb_gtt, uint32_t dst, uint32_t pitch,
                                     int sw, int sh, uint32_t tex, int tw, int th,
                                     uint32_t depth, uint32_t dpitch,
                                     const r3d_tvert_t* v, uint32_t vb_gtt, int ntri, int flags) {
    const int debug = flags & R3D_DEBUG;
    const uint32_t* ps = debug ? r3d_texdbg_ps : r3d_tex_ps;
    const unsigned ps_words = debug ? sizeof r3d_texdbg_ps / 4 : sizeof r3d_tex_ps / 4;
    int nv = ntri * 3;
    if (v && nv > R3D_MAX_VERTS) return 0;
    for (int i = 0; i < R3D_SIZE / 4; i++) bb[i] = 0;
    uint32_t* st = bb;
    uint32_t o = R3D_STATE / 4;
    const uint32_t blend = o * 4;                          // BLEND_STATE: src
    st[o++] = 0x11u | (0x01u << 5);
    st[o++] = 3;
    o = (o + 15) & ~15u;
    const uint32_t ccvp = o * 4;                           // CC_VIEWPORT
    st[o++] = r3d_f2u(-1e35f);
    st[o++] = r3d_f2u(1e35f);
    o = (o + 15) & ~15u;
    const uint32_t dss = o * 4;                            // DEPTH_STENCIL_STATE
    st[o++] = 0;
    st[o++] = 0;
    st[o++] = (1u << 31) | (5u << 27) | (1u << 26);        // проверка, GREATER, запись
    o = (o + 15) & ~15u;
    const uint32_t smp = o * 4;                            // SAMPLER_STATE: ближайший, повтор
    st[o++] = 0; st[o++] = 0; st[o++] = 0; st[o++] = 0;
    o = (o + 15) & ~15u;
    const uint32_t kernel = o * 4;
    for (unsigned i = 0; i < ps_words; i++) st[o++] = ps[i];
    o = (o + 15) & ~15u;
    // Вершины: в самой пачке (v) или в чужом буфере, уже отображённом в GGTT
    uint32_t vbaddr = vb_gtt;
    if (v) {
        vbaddr = bb_gtt + o * 4;
        for (int i = 0; i < nv; i++) {
            const float* f = &v[i].x;
            for (int k = 0; k < 8; k++) st[o++] = r3d_f2u(f[k]);
        }
    }
    o = (o + 7) & ~7u;
    const uint32_t surf = o * 4;                           // render target
    st[o + 0] = (1u << 29) | (0x0C0u << 18);
    st[o + 1] = dst;
    st[o + 2] = ((uint32_t)(sh - 1) << 16) | (uint32_t)(sw - 1);
    st[o + 3] = pitch - 1;
    st[o + 5] = 1u << 16;
    st[o + 7] = (4u << 25) | (5u << 22) | (6u << 19) | (7u << 16);
    o += 8;
    const uint32_t tsurf = o * 4;                          // текстура
    st[o + 0] = (1u << 29) | (0x0C0u << 18);
    st[o + 1] = tex;
    st[o + 2] = ((uint32_t)(th - 1) << 16) | (uint32_t)(tw - 1);
    st[o + 3] = (uint32_t)tw * 4 - 1;
    st[o + 5] = 1u << 16;
    st[o + 7] = (4u << 25) | (5u << 22) | (6u << 19) | (7u << 16);
    o += 8;
    const uint32_t bt = o * 4;                             // BINDING_TABLE: 0 — кадр, 1 — текстура
    st[o++] = surf;
    st[o++] = tsurf;
    o = (o + 7) & ~7u;
    if (o * 4 > R3D_SIZE) return 0;

    uint32_t n = 0;
    bb[n++] = GEN4_3D(1, 1, 4);                            // PIPELINE_SELECT: 3D
    bb[n++] = GEN4_3D(0, 1, 1) | (10 - 2);                 // STATE_BASE_ADDRESS
    bb[n++] = 0; bb[n++] = bb_gtt | 1; bb[n++] = bb_gtt | 1; bb[n++] = 0; bb[n++] = bb_gtt | 1;
    bb[n++] = 0; bb[n++] = 1; bb[n++] = 0; bb[n++] = 1;
    bb[n++] = GEN4_3D(3, 1, 0x0D) | (4 - 2);               // MULTISAMPLE
    bb[n++] = 0; bb[n++] = 0; bb[n++] = 0;
    bb[n++] = GEN4_3D(3, 0, 0x18);                         // SAMPLE_MASK
    bb[n++] = 1;
    bb[n++] = GEN4_3D(3, 1, 0x16);                         // PUSH_CONSTANT_ALLOC_PS
    bb[n++] = 8;
    bb[n++] = GEN4_3D(3, 0, 0x30); bb[n++] = 64u | (1u << 16) | (1u << 25);   // URB_VS
    bb[n++] = GEN4_3D(3, 0, 0x31); bb[n++] = 2u << 25;     // URB_HS
    bb[n++] = GEN4_3D(3, 0, 0x32); bb[n++] = 2u << 25;     // URB_DS
    bb[n++] = GEN4_3D(3, 0, 0x33); bb[n++] = 1u << 25;     // URB_GS
    bb[n++] = GEN4_3D(3, 0, 0x10) | 4; for (int i = 0; i < 5; i++) bb[n++] = 0;   // VS
    bb[n++] = GEN4_3D(3, 0, 0x1b) | 5; for (int i = 0; i < 6; i++) bb[n++] = 0;   // HS
    bb[n++] = GEN4_3D(3, 0, 0x1c) | 2; for (int i = 0; i < 3; i++) bb[n++] = 0;   // TE
    bb[n++] = GEN4_3D(3, 0, 0x1d) | 4; for (int i = 0; i < 5; i++) bb[n++] = 0;   // DS
    bb[n++] = GEN4_3D(3, 0, 0x11) | 5; for (int i = 0; i < 6; i++) bb[n++] = 0;   // GS
    // CLIP: насквозь. Бит 8 слова 2 — «нужна барицентрика без перспективы»:
    // без него отсечение её не готовит и PS получает мусорные веса (так и было
    // на ноутбуке: 1/w по полу менялся слева направо, а не с глубиной)
    bb[n++] = GEN4_3D(3, 0, 0x12) | 2;
    bb[n++] = 0;
    bb[n++] = (flags & R3D_LINEAR) ? (1u << 8) : 0;
    bb[n++] = 0;
    bb[n++] = GEN4_3D(3, 0, 0x21); bb[n++] = 0;            // VIEWPORT_STATE_POINTERS_SF_CL
    bb[n++] = GEN4_3D(3, 0, 0x13) | 5;                     // SF: без отбраковки
    bb[n++] = 0; bb[n++] = 1u << 29; bb[n++] = 2u << 25; bb[n++] = 0; bb[n++] = 0; bb[n++] = 0;
    // WM: PS. Барицентрика с перспективой (проверена цветным треугольником):
    // у вершин w = 1, так что она совпадает с линейной, а деление на 1/w
    // делает шейдер. «Без перспективы» (бит 14) — только вместе с битом в CLIP
    bb[n++] = GEN4_3D(3, 0, 0x14) | 1;
    bb[n++] = (1u << 29) | ((flags & R3D_LINEAR) ? (1u << 14) : (1u << 11));
    bb[n++] = 0;
    bb[n++] = GEN4_3D(3, 0, 0x1e) | 1; bb[n++] = 0; bb[n++] = 0;                  // STREAMOUT
    n += (uint32_t)cmd_depth_stall_flush(bb + n);          // gen7: перед сменой буфера глубины
    bb[n++] = GEN4_3D(3, 0, 0x05) | 5;                     // DEPTH_BUFFER: 2D, запись, D32_FLOAT
    bb[n++] = (1u << 29) | (1u << 28) | (1u << 18) | (dpitch - 1);
    bb[n++] = depth;
    bb[n++] = ((uint32_t)(sh - 1) << 18) | ((uint32_t)(sw - 1) << 4);
    bb[n++] = 0; bb[n++] = 0; bb[n++] = 0;
    bb[n++] = GEN4_3D(3, 0, 0x07) | 1; bb[n++] = 0; bb[n++] = 0;                  // HIER_DEPTH: нет
    bb[n++] = GEN4_3D(3, 0, 0x06) | 1; bb[n++] = 0; bb[n++] = 0;                  // STENCIL: нет
    bb[n++] = GEN4_3D(3, 0, 0x04) | 1; bb[n++] = 0; bb[n++] = 0;                  // CLEAR_PARAMS
    bb[n++] = GEN4_3D(3, 0, 0x24); bb[n++] = blend | 1;    // BLEND_STATE_POINTERS
    bb[n++] = GEN4_3D(3, 0, 0x23); bb[n++] = ccvp;         // VIEWPORT_STATE_POINTERS_CC
    bb[n++] = GEN4_3D(3, 0, 0x25); bb[n++] = dss | 1;      // DEPTH_STENCIL_STATE_POINTERS
    bb[n++] = GEN4_3D(3, 0, 0x2f); bb[n++] = smp;          // SAMPLER_STATE_POINTERS_PS
    bb[n++] = GEN4_3D(3, 0, 0x1f) | 12;                    // SBE: один атрибут
    bb[n++] = (1u << 22) | (1u << 11) | (1u << 4);
    for (int i = 0; i < 12; i++) bb[n++] = 0;
    bb[n++] = GEN4_3D(3, 0, 0x20) | 6;                     // PS
    bb[n++] = kernel;
    bb[n++] = (1u << 27) | (2u << 18);                     // 1..4 сэмплера, 2 записи binding table
    bb[n++] = 0;
    bb[n++] = (40u << 23) | (1u << 12) | (1u << 10) | (1u << 1);
    bb[n++] = 6u << 16;
    bb[n++] = 0; bb[n++] = 0;
    bb[n++] = GEN4_3D(3, 0, 9) | (2 * 3 + 1 - 2);          // VERTEX_ELEMENTS
    bb[n++] = (1u << 25); bb[n++] = (2u << 28) | (2u << 24) | (2u << 20) | (2u << 16);
    bb[n++] = (1u << 25) | 0; bb[n++] = (1u << 28) | (1u << 24) | (1u << 20) | (1u << 16);
    bb[n++] = (1u << 25) | 16; bb[n++] = (1u << 28) | (1u << 24) | (1u << 20) | (1u << 16);
    bb[n++] = GEN4_3D(3, 0, 8) | 3;                        // VERTEX_BUFFERS
    bb[n++] = (1u << 14) | 32;
    bb[n++] = vbaddr;
    bb[n++] = vbaddr + (uint32_t)nv * 32 - 1;
    bb[n++] = 0;
    bb[n++] = GEN4_3D(3, 0, 0x2a); bb[n++] = bt;           // BINDING_TABLE_POINTERS_PS
    bb[n++] = GEN4_3D(3, 1, 0) | 2;                        // DRAWING_RECTANGLE
    bb[n++] = 0; bb[n++] = ((uint32_t)(sh - 1) << 16) | (uint32_t)(sw - 1); bb[n++] = 0;
    bb[n++] = GEN4_3D(3, 3, 0) | 5;                        // 3DPRIMITIVE: TRILIST
    bb[n++] = 0x04; bb[n++] = (uint32_t)nv; bb[n++] = 0; bb[n++] = 1; bb[n++] = 0; bb[n++] = 0;
    bb[n++] = 0x05000000u;                                 // MI_BATCH_BUFFER_END
    if (n & 1) bb[n++] = 0;
    if (n * 4 > R3D_STATE) return 0;
    return n * 4;
}

// ---------------------------------------------------------------- проверочная сцена
// Камера в начале координат, взгляд по +Z, фокус R3D_F пикселей. Пол Y = -1
// от Z = 1 до 20 (X от -2 до 2) — сильная перспектива; стена Z = 6, X от -1
// до 1, Y от -1 до 1.5, темнее (яркость 0.6). Стена рисуется ПЕРВОЙ: дальняя
// часть пола ложится на неё на экране, и без z-буфера закрасила бы её низ.
// Текстура 16x16 — шахматка из клеток 8x8: белая и синяя; одна текстура на
// единицу длины (повтор — сэмплер в режиме WRAP).
#define R3D_F     400.0f
#define R3D_WHITE 0xFFFFFFu
#define R3D_BLUE  0x3060C0u

static inline uint32_t r3d_checker(int tx, int ty) {
    return (((tx >> 3) ^ (ty >> 3)) & 1) ? R3D_BLUE : R3D_WHITE;
}

static inline void r3d_proj(r3d_tvert_t* o, float X, float Y, float Z, float u, float v,
                            float shade, float cx, float cy) {
    float iw = 1.0f / Z;
    o->x = cx + R3D_F * X * iw;
    o->y = cy - R3D_F * Y * iw;
    o->z = iw;
    o->w = 1.0f;
    o->uw = u * iw;
    o->vw = v * iw;
    o->iw = iw;
    o->shade = shade;
}

// Четырёхугольник (a, b, c, d по кругу) — два треугольника
static inline int r3d_quad(r3d_tvert_t* o, const float* q /* 4 x {X,Y,Z,u,v} */, float shade,
                           float cx, float cy) {
    static const int idx[6] = { 0, 1, 2, 0, 2, 3 };
    for (int i = 0; i < 6; i++) {
        const float* p = q + idx[i] * 5;
        r3d_proj(&o[i], p[0], p[1], p[2], p[3], p[4], shade, cx, cy);
    }
    return 2;
}

// Заполнить v; вернуть число треугольников
static inline int r3d_test_scene(r3d_tvert_t* v, int sw, int sh) {
    float cx = (float)sw * 0.5f, cy = (float)sh * 0.5f;
    const float wall[20] = { -1, -1, 6, 0, 0,   1, -1, 6, 2, 0,   1, 1.5f, 6, 2, 2.5f,   -1, 1.5f, 6, 0, 2.5f };
    const float floor_[20] = { -2, -1, 1, 0, 1,   2, -1, 1, 4, 1,   2, -1, 20, 4, 20,   -2, -1, 20, 0, 20 };
    int n = r3d_quad(v, wall, 0.6f, cx, cy);
    n += r3d_quad(v + 6, floor_, 1.0f, cx, cy);
    return n;
}

// Что должно быть в пикселе (px, py) пола (центр пикселя), или 0, если точка
// у границы клетки (там округление сэмплера и наше могут разойтись)
static inline uint32_t r3d_floor_expect(int px, int py, int sw, int sh) {
    float cx = (float)sw * 0.5f, cy = (float)sh * 0.5f;
    float dy = (float)py + 0.5f - cy;
    if (dy <= 0) return 0;
    float Z = R3D_F / dy, X = ((float)px + 0.5f - cx) * Z / R3D_F;
    float u = X + 2.0f, vv = Z;                        // те же u, v, что у вершин пола
    float fu = (u - (float)(int)u) * 16.0f, fv = (vv - (float)(int)vv) * 16.0f;
    int tx = (int)fu, ty = (int)fv;
    float eu = fu - (float)(tx & ~7), ev = fv - (float)(ty & ~7);
    if (eu < 0.5f || eu > 7.5f || ev < 0.5f || ev > 7.5f) return 0;
    return r3d_checker(tx, ty);
}

// ---------------------------------------------------------------- мир overCraft
// Шейдеры мира (tools/gpu/shaders/world_ps.asm и world_cut_ps.asm): массив
// текстур, яркость, туман к цвету неба; два выхода — кадр и глубина для
// процессора, оба сообщения с заголовком (иначе на Haswell при нескольких
// выходах вырезы вешали 3D-движок). Вариант для вырезов передаёт второму
// выходу альфу первого — по ней работает проверка альфы
static const uint32_t r3d_world_ps[] = {
    0x0080005a, 0x228077bd, 0x000000c0, 0x008d0040,
    0x0080005a, 0x22c077bd, 0x000000d0, 0x008d0040,
    0x0080005a, 0x230077bd, 0x000000e0, 0x008d0040,
    0x0080005a, 0x234077bd, 0x000000f0, 0x008d0040,
    0x0080005a, 0x23c077bd, 0x00000100, 0x008d0040,
    0x0080005a, 0x240077bd, 0x00000110, 0x008d0040,
    0x0080005a, 0x244077bd, 0x00000140, 0x008d0040,
    0x0080005a, 0x248077bd, 0x00000150, 0x008d0040,
    0x0080005a, 0x24c077bd, 0x00000160, 0x008d0040,
    0x0080005a, 0x268077bd, 0x00000120, 0x008d0040,
    0x0080005a, 0x26c077bd, 0x00000130, 0x008d0040,
    0x01800038, 0x238073bd, 0x008d0300, 0x008d0000,
    0x80800041, 0x240077bd, 0x008d0400, 0x008d0380,
    0x00800041, 0x278077bd, 0x008d0280, 0x008d0380,
    0x00800041, 0x27c077bd, 0x008d02c0, 0x008d0380,
    0x00800001, 0x280003bd, 0x008d03c0, 0x00000000,
    0x02800031, 0x21800fa9, 0x008d0780, 0x0c840002,
    0x00800041, 0x250077bd, 0x008d0180, 0x008d0340,
    0x00800041, 0x254077bd, 0x008d01c0, 0x008d0340,
    0x00800041, 0x258077bd, 0x008d0200, 0x008d0340,
    0x00800040, 0x25c077bd, 0x008d0440, 0x008d4500,
    0x00800040, 0x260077bd, 0x008d0480, 0x008d4540,
    0x00800040, 0x264077bd, 0x008d04c0, 0x008d4580,
    0x00800041, 0x25c077bd, 0x008d05c0, 0x008d0400,
    0x00800041, 0x260077bd, 0x008d0600, 0x008d0400,
    0x00800041, 0x264077bd, 0x008d0640, 0x008d0400,
    0x00800201, 0x2c800021, 0x008d0000, 0x00000000,
    0x00800040, 0x2cc077bd, 0x008d0500, 0x008d05c0,
    0x00800040, 0x2d0077bd, 0x008d0540, 0x008d0600,
    0x00800040, 0x2d4077bd, 0x008d0580, 0x008d0640,
    0x00800001, 0x2d8003bd, 0x008d0240, 0x00000000,
    0x05800032, 0x20000fa8, 0x008d0c80, 0x140b0000,
    0x00800201, 0x2ec00021, 0x008d0000, 0x00000000,
    0x00000201, 0x2ec80061, 0x00000000, 0x00000001,
    0x00800041, 0x270077bd, 0x008d0300, 0x008d0680,
    0x00800040, 0x2f0077bd, 0x008d0700, 0x008d06c0,
    0x00800001, 0x2f4003bd, 0x008d0f00, 0x00000000,
    0x00800001, 0x2f8003bd, 0x008d0f00, 0x00000000,
    0x00800001, 0x2fc003bd, 0x008d0240, 0x00000000,
    0x05800032, 0x20000fa8, 0x008d0ec0, 0x940b1001,
};
static const uint32_t r3d_world_cut_ps[] = {
    0x0080005a, 0x228077bd, 0x000000c0, 0x008d0040,
    0x0080005a, 0x22c077bd, 0x000000d0, 0x008d0040,
    0x0080005a, 0x230077bd, 0x000000e0, 0x008d0040,
    0x0080005a, 0x234077bd, 0x000000f0, 0x008d0040,
    0x0080005a, 0x23c077bd, 0x00000100, 0x008d0040,
    0x0080005a, 0x240077bd, 0x00000110, 0x008d0040,
    0x0080005a, 0x244077bd, 0x00000140, 0x008d0040,
    0x0080005a, 0x248077bd, 0x00000150, 0x008d0040,
    0x0080005a, 0x24c077bd, 0x00000160, 0x008d0040,
    0x0080005a, 0x268077bd, 0x00000120, 0x008d0040,
    0x0080005a, 0x26c077bd, 0x00000130, 0x008d0040,
    0x01800038, 0x238073bd, 0x008d0300, 0x008d0000,
    0x80800041, 0x240077bd, 0x008d0400, 0x008d0380,
    0x00800041, 0x278077bd, 0x008d0280, 0x008d0380,
    0x00800041, 0x27c077bd, 0x008d02c0, 0x008d0380,
    0x00800001, 0x280003bd, 0x008d03c0, 0x00000000,
    0x02800031, 0x21800fa9, 0x008d0780, 0x0c840002,
    0x00800041, 0x250077bd, 0x008d0180, 0x008d0340,
    0x00800041, 0x254077bd, 0x008d01c0, 0x008d0340,
    0x00800041, 0x258077bd, 0x008d0200, 0x008d0340,
    0x00800040, 0x25c077bd, 0x008d0440, 0x008d4500,
    0x00800040, 0x260077bd, 0x008d0480, 0x008d4540,
    0x00800040, 0x264077bd, 0x008d04c0, 0x008d4580,
    0x00800041, 0x25c077bd, 0x008d05c0, 0x008d0400,
    0x00800041, 0x260077bd, 0x008d0600, 0x008d0400,
    0x00800041, 0x264077bd, 0x008d0640, 0x008d0400,
    0x00800201, 0x2c800021, 0x008d0000, 0x00000000,
    0x00800040, 0x2cc077bd, 0x008d0500, 0x008d05c0,
    0x00800040, 0x2d0077bd, 0x008d0540, 0x008d0600,
    0x00800040, 0x2d4077bd, 0x008d0580, 0x008d0640,
    0x00800001, 0x2d8003bd, 0x008d0240, 0x00000000,
    0x05800032, 0x20000fa8, 0x008d0c80, 0x140b0000,
    0x00800201, 0x2e800021, 0x008d0000, 0x00000000,
    0x00000201, 0x2e880061, 0x00000000, 0x00000001,
    0x00000206, 0x2e800c21, 0x00000e80, 0x00000800,
    0x00800001, 0x2ec003bd, 0x008d0240, 0x00000000,
    0x00800041, 0x270077bd, 0x008d0300, 0x008d0680,
    0x00800040, 0x2f0077bd, 0x008d0700, 0x008d06c0,
    0x00800001, 0x2f4003bd, 0x008d0f00, 0x00000000,
    0x00800001, 0x2f8003bd, 0x008d0f00, 0x00000000,
    0x00800001, 0x2fc003bd, 0x008d0240, 0x00000000,
    0x05800032, 0x20000fa8, 0x008d0e80, 0x980b1001,
};

// Вершина мира, 64 байта: позиция в пикселях кадра и глубина 1/w; u/w, v/w
// (u, v — в повторах слоя), 1/w, яркость; слой массива текстур, туман * 1/w
// (шейдер делит на 1/w и зажимает в 0..1); zk, zb — что писать в глубину
// для процессора: zk * 1/w + zb; цвет неба в этой точке экрана (к нему тянет
// туман). Небо рисуется тем же шейдером: прямоугольник с туманом 1 (fogw = 1,
// iw = 1) и цветами неба в вершинах
typedef struct {
    float x, y, z, w;
    float uw, vw, iw, shade;
    float layer, fogw, zk, zb;
    float sr, sg, sb, pad;
} r3d_wvert_t;

#define R3D_OPAQUE 0   // проверка и запись глубины
#define R3D_CUTOUT 1   // + проверка альфы > 0.5 (листья, рамка стекла)
#define R3D_BLEND  2   // смешивание по альфе, глубина без записи (вода, стекло)
#define R3D_SKY    3   // как OPAQUE, но глубина «всегда» с записью: небо заодно
                       // очищает z-буфер (z вершин ~0) — процессору не нужно его чистить
#define R3D_ZCLEAR 4   // только глубина: «всегда» с записью, пиксельный шейдер не
                       // запускается — очистка z-буфера в разы дешевле неба целиком
#define R3D_SKYLAST 5  // небо после мира: только где глубина «равно» z вершин (0 —
                       // ничего не нарисовано), шейдер неба (sky_ps.asm), без записи глубины

// Шейдер неба (tools/gpu/shaders/sky_ps.asm): цвет неба вершины, второй выход — 0
static const uint32_t r3d_sky_ps[] = {
    0x00800201, 0x2c800021, 0x008d0000, 0x00000000,
    0x0080005a, 0x2cc077bd, 0x00000140, 0x008d0040,
    0x0080005a, 0x2d0077bd, 0x00000150, 0x008d0040,
    0x0080005a, 0x2d4077bd, 0x00000160, 0x008d0040,
    0x00800001, 0x2d8073fd, 0x00000000, 0x3f800000,
    0x05800032, 0x20000fa8, 0x008d0c80, 0x140b0000,
    0x00800201, 0x2ec00021, 0x008d0000, 0x00000000,
    0x00000201, 0x2ec80061, 0x00000000, 0x00000001,
    0x00800001, 0x2f0073fd, 0x00000000, 0x00000000,
    0x00800001, 0x2f4073fd, 0x00000000, 0x00000000,
    0x00800001, 0x2f8073fd, 0x00000000, 0x00000000,
    0x00800001, 0x2fc073fd, 0x00000000, 0x00000000,
    0x05800032, 0x20000fa8, 0x008d0ec0, 0x940b1001,
};

// Часть кадра: треугольники [first, first + ntri) буфера вершин и режим
typedef struct { uint32_t first, ntri, mode, pad; } r3d_part_t;
#define R3D_MAX_PARTS 12

#define R3D_WSIZE  8192            // пачка мира: команды с 0, состояние с R3D_WSTATE
#define R3D_WSTATE 4096

// Пачка мира: части parts[0..nparts) треугольников r3d_wvert_t по адресу
// vb_gtt (всего vtri треугольников), массив текстур tex (layers слоёв
// tw x th, ARGB подряд), z-буфер ядра depth (Y-тайлы, шаг dpitch).
// zout — float-буфер глубины для процессора (шаг zpitch) или 0. Общее
// состояние — один раз, между частями — только то, что зависит от режима:
// смешивание, глубина, шейдер, отбрасывание пикселей, binding table
// (у полупрозрачного второй выход — «пустая» поверхность). 0 — не влезло
static inline uint32_t r3d_world_parts(uint32_t* bb, uint32_t bb_gtt, uint32_t dst, uint32_t pitch,
                                       int sw, int sh, uint32_t tex, int tw, int th, int layers,
                                       uint32_t depth, uint32_t dpitch, uint32_t vb_gtt, uint32_t vtri,
                                       uint32_t zout, uint32_t zpitch,
                                       const r3d_part_t* parts, int nparts, int ps_threads) {
    if (ps_threads < 2) ps_threads = 2;
    if (ps_threads > 512) ps_threads = 512;
    if (nparts < 1 || nparts > R3D_MAX_PARTS) return 0;
    for (int i = 0; i < R3D_WSIZE / 4; i++) bb[i] = 0;
    uint32_t* st = bb;
    uint32_t o = R3D_WSTATE / 4;
    // BLEND_STATE на режим: [непрозрачное/небо, вырезы, смешивание], по записи на выход
    uint32_t blend[3];
    for (int m = 0; m < 3; m++) {
        o = (o + 15) & ~15u;
        blend[m] = o * 4;
        if (m == R3D_BLEND)                                // src * a + dst * (1 - a)
            st[o++] = (1u << 31) | 0x13u | (0x03u << 5) | (0x13u << 15) | (0x03u << 20);
        else
            st[o++] = 0x11u | (0x01u << 5);
        st[o++] = 3 | (m == R3D_CUTOUT ? (1u << 16) | (5u << 13) : 0);   // зажать; проверка альфы GREATER
        st[o++] = 0x11u | (0x01u << 5);                    // выход 1 (глубина): как есть
        st[o++] = (m == R3D_CUTOUT ? (1u << 16) | (5u << 13) : 0);
    }
    o = (o + 15) & ~15u;
    const uint32_t ccvp = o * 4;                           // CC_VIEWPORT
    st[o++] = r3d_f2u(-1e35f);
    st[o++] = r3d_f2u(1e35f);
    o = (o + 15) & ~15u;
    const uint32_t ccs = o * 4;                            // COLOR_CALC_STATE: порог альфы 0.5 (float)
    st[o++] = 1;
    st[o++] = r3d_f2u(0.5f);
    o += 4;
    // DEPTH_STENCIL_STATE: [проверка+запись, всегда+запись (небо, очистка),
    // проверка без записи, «равно» без записи (небо последним)]
    uint32_t dss[4];
    const uint32_t dsv[4] = { (1u << 31) | (5u << 27) | (1u << 26),
                              (1u << 31) | (0u << 27) | (1u << 26),
                              (1u << 31) | (5u << 27),
                              (1u << 31) | (3u << 27) };
    for (int m = 0; m < 4; m++) {
        o = (o + 15) & ~15u;
        dss[m] = o * 4;
        st[o++] = 0; st[o++] = 0; st[o++] = dsv[m];
    }
    o = (o + 15) & ~15u;
    const uint32_t smp = o * 4;                            // SAMPLER_STATE: ближайший, повтор
    st[o++] = 0; st[o++] = 0; st[o++] = 0; st[o++] = 0;
    o = (o + 15) & ~15u;
    const uint32_t k_main = o * 4;
    for (unsigned i = 0; i < sizeof r3d_world_ps / 4; i++) st[o++] = r3d_world_ps[i];
    o = (o + 15) & ~15u;
    const uint32_t k_cut = o * 4;
    for (unsigned i = 0; i < sizeof r3d_world_cut_ps / 4; i++) st[o++] = r3d_world_cut_ps[i];
    o = (o + 15) & ~15u;
    const uint32_t k_sky = o * 4;
    for (unsigned i = 0; i < sizeof r3d_sky_ps / 4; i++) st[o++] = r3d_sky_ps[i];
    o = (o + 7) & ~7u;
    const uint32_t surf = o * 4;                           // render target
    st[o + 0] = (1u << 29) | (0x0C0u << 18);
    st[o + 1] = dst;
    st[o + 2] = ((uint32_t)(sh - 1) << 16) | (uint32_t)(sw - 1);
    st[o + 3] = pitch - 1;
    st[o + 5] = 1u << 16;
    st[o + 7] = (4u << 25) | (5u << 22) | (6u << 19) | (7u << 16);
    o += 8;
    const uint32_t zsurf = o * 4;                          // глубина для процессора или пустая
    if (zout) {
        st[o + 0] = (1u << 29) | (0x0D8u << 18);
        st[o + 1] = zout;
        st[o + 2] = ((uint32_t)(sh - 1) << 16) | (uint32_t)(sw - 1);
        st[o + 3] = zpitch - 1;
        st[o + 5] = 1u << 16;
        st[o + 7] = (4u << 25) | (5u << 22) | (6u << 19) | (7u << 16);
    } else {
        st[o + 0] = (7u << 29) | (0x0C0u << 18);           // SURFTYPE_NULL
    }
    o += 8;
    const uint32_t nsurf = o * 4;                          // «пустая»: для второго выхода полупрозрачного
    st[o + 0] = (7u << 29) | (0x0C0u << 18);
    o += 8;
    const uint32_t tsurf = o * 4;                          // массив текстур, слои через th строк
    st[o + 0] = (1u << 29) | (1u << 28) | (0x0C0u << 18) | (1u << 10);
    st[o + 1] = tex;
    st[o + 2] = ((uint32_t)(th - 1) << 16) | (uint32_t)(tw - 1);
    st[o + 3] = ((uint32_t)(layers - 1) << 21) | ((uint32_t)tw * 4 - 1);
    st[o + 5] = 1u << 16;
    st[o + 7] = (4u << 25) | (5u << 22) | (6u << 19) | (7u << 16);
    o += 8;
    const uint32_t bt_n = o * 4;                           // 0 — кадр, 1 — глубина, 2 — текстуры
    st[o++] = surf; st[o++] = zsurf; st[o++] = tsurf;
    o = (o + 7) & ~7u;
    const uint32_t bt_b = o * 4;                           // то же, но второй выход пустой
    st[o++] = surf; st[o++] = nsurf; st[o++] = tsurf;
    o = (o + 7) & ~7u;
    if (o * 4 > R3D_WSIZE) return 0;

    // ---- общее состояние ----
    uint32_t n = 0;
    bb[n++] = GEN4_3D(1, 1, 4);                            // PIPELINE_SELECT: 3D
    bb[n++] = GEN4_3D(0, 1, 1) | (10 - 2);                 // STATE_BASE_ADDRESS
    bb[n++] = 0; bb[n++] = bb_gtt | 1; bb[n++] = bb_gtt | 1; bb[n++] = 0; bb[n++] = bb_gtt | 1;
    bb[n++] = 0; bb[n++] = 1; bb[n++] = 0; bb[n++] = 1;
    bb[n++] = GEN4_3D(3, 1, 0x0D) | (4 - 2); bb[n++] = 0; bb[n++] = 0; bb[n++] = 0;   // MULTISAMPLE
    bb[n++] = GEN4_3D(3, 0, 0x18); bb[n++] = 1;            // SAMPLE_MASK
    bb[n++] = GEN4_3D(3, 1, 0x16); bb[n++] = 8;            // PUSH_CONSTANT_ALLOC_PS
    bb[n++] = GEN4_3D(3, 0, 0x30); bb[n++] = 64u | ((3u - 1) << 16) | (1u << 25);    // URB_VS
    bb[n++] = GEN4_3D(3, 0, 0x31); bb[n++] = 2u << 25;
    bb[n++] = GEN4_3D(3, 0, 0x32); bb[n++] = 2u << 25;
    bb[n++] = GEN4_3D(3, 0, 0x33); bb[n++] = 1u << 25;
    bb[n++] = GEN4_3D(3, 0, 0x10) | 4; for (int i = 0; i < 5; i++) bb[n++] = 0;   // VS
    bb[n++] = GEN4_3D(3, 0, 0x1b) | 5; for (int i = 0; i < 6; i++) bb[n++] = 0;   // HS
    bb[n++] = GEN4_3D(3, 0, 0x1c) | 2; for (int i = 0; i < 3; i++) bb[n++] = 0;   // TE
    bb[n++] = GEN4_3D(3, 0, 0x1d) | 4; for (int i = 0; i < 5; i++) bb[n++] = 0;   // DS
    bb[n++] = GEN4_3D(3, 0, 0x11) | 5; for (int i = 0; i < 6; i++) bb[n++] = 0;   // GS
    bb[n++] = GEN4_3D(3, 0, 0x12) | 2; bb[n++] = 0; bb[n++] = 0; bb[n++] = 0;     // CLIP
    bb[n++] = GEN4_3D(3, 0, 0x21); bb[n++] = 0;
    bb[n++] = GEN4_3D(3, 0, 0x13) | 5;                     // SF: без отбраковки
    bb[n++] = 0; bb[n++] = 1u << 29; bb[n++] = 2u << 25; bb[n++] = 0; bb[n++] = 0; bb[n++] = 0;
    bb[n++] = GEN4_3D(3, 0, 0x1e) | 1; bb[n++] = 0; bb[n++] = 0;                  // STREAMOUT
    bb[n++] = GEN4_3D(3, 0, 0x23); bb[n++] = ccvp;
    bb[n++] = GEN4_3D(3, 0, 0x0e); bb[n++] = ccs | 1;      // CC_STATE_POINTERS
    bb[n++] = GEN4_3D(3, 0, 0x2f); bb[n++] = smp;
    bb[n++] = GEN4_3D(3, 0, 0x1f) | 12;                    // SBE: 3 атрибута, читать 2 пары
    bb[n++] = (3u << 22) | (2u << 11) | (1u << 4);
    for (int i = 0; i < 12; i++) bb[n++] = 0;
    bb[n++] = GEN4_3D(3, 0, 9) | (2 * 5 + 1 - 2);          // VERTEX_ELEMENTS: заголовок + 4 x vec4
    bb[n++] = (1u << 25); bb[n++] = (2u << 28) | (2u << 24) | (2u << 20) | (2u << 16);
    for (uint32_t off = 0; off < 64; off += 16) {
        bb[n++] = (1u << 25) | off;
        bb[n++] = (1u << 28) | (1u << 24) | (1u << 20) | (1u << 16);
    }
    bb[n++] = GEN4_3D(3, 0, 8) | 3;                        // VERTEX_BUFFERS: шаг 64
    bb[n++] = (1u << 14) | 64;
    bb[n++] = vb_gtt;
    bb[n++] = vb_gtt + vtri * 3 * 64 - 1;
    bb[n++] = 0;
    bb[n++] = GEN4_3D(3, 1, 0) | 2;                        // DRAWING_RECTANGLE
    bb[n++] = 0; bb[n++] = ((uint32_t)(sh - 1) << 16) | (uint32_t)(sw - 1); bb[n++] = 0;

    // ---- части ----
    int dwrite = -1;                                       // какая запись глубины сейчас в DEPTH_BUFFER
    for (int i = 0; i < nparts; i++) {
        const r3d_part_t* pt = &parts[i];
        const int m = (int)pt->mode;
        if (!pt->ntri) continue;
        const int bm = (m == R3D_CUTOUT || m == R3D_BLEND) ? m : R3D_OPAQUE;   // BLEND_STATE
        const int dm = (m == R3D_SKY || m == R3D_ZCLEAR) ? 1 : m == R3D_BLEND ? 2 : m == R3D_SKYLAST ? 3 : 0;
        const int want_dw = (m == R3D_BLEND || m == R3D_SKYLAST) ? 0 : 1;
        if (want_dw != dwrite) {                           // смена записи глубины — через ожидание
            n += (uint32_t)cmd_depth_stall_flush(bb + n);
            bb[n++] = GEN4_3D(3, 0, 0x05) | 5;             // DEPTH_BUFFER
            bb[n++] = (1u << 29) | (want_dw ? (1u << 28) : 0) | (1u << 18) | (dpitch - 1);
            bb[n++] = depth;
            bb[n++] = ((uint32_t)(sh - 1) << 18) | ((uint32_t)(sw - 1) << 4);
            bb[n++] = 0; bb[n++] = 0; bb[n++] = 0;
            bb[n++] = GEN4_3D(3, 0, 0x07) | 1; bb[n++] = 0; bb[n++] = 0;          // HIER_DEPTH
            bb[n++] = GEN4_3D(3, 0, 0x06) | 1; bb[n++] = 0; bb[n++] = 0;          // STENCIL
            bb[n++] = GEN4_3D(3, 0, 0x04) | 1; bb[n++] = 0; bb[n++] = 0;          // CLEAR_PARAMS
            dwrite = want_dw;
        }
        bb[n++] = GEN4_3D(3, 0, 0x24); bb[n++] = blend[bm] | 1;
        bb[n++] = GEN4_3D(3, 0, 0x25); bb[n++] = dss[dm] | 1;
        bb[n++] = GEN4_3D(3, 0, 0x14) | 1;                 // WM; вырезы убивают пиксели; очистка — без PS
        bb[n++] = (m == R3D_ZCLEAR ? 0 : (1u << 29)) | (1u << 11) | (bm == R3D_CUTOUT ? (1u << 25) : 0);
        bb[n++] = 0;
        bb[n++] = GEN4_3D(3, 0, 0x20) | 6;                 // PS
        bb[n++] = bm == R3D_CUTOUT ? k_cut : m == R3D_SKYLAST ? k_sky : k_main;
        bb[n++] = (1u << 27) | (3u << 18);                 // 1..4 сэмплера, 3 записи binding table
        bb[n++] = 0;
        // Потоков PS — сколько есть у этого GPU (Mesa: max_wm_threads - 1);
        // 40 из примера Intel — в пять раз меньше, чем у HD 4400: потоки
        // ждали текстуры и память, а новые не запускались
        bb[n++] = ((uint32_t)(ps_threads - 1) << 23) | (1u << 12) | (1u << 10) | (1u << 1);
        bb[n++] = 6u << 16;
        bb[n++] = 0; bb[n++] = 0;
        bb[n++] = GEN4_3D(3, 0, 0x2a); bb[n++] = bm == R3D_BLEND ? bt_b : bt_n;
        bb[n++] = GEN4_3D(3, 3, 0) | 5;                    // 3DPRIMITIVE: TRILIST
        bb[n++] = 0x04; bb[n++] = pt->ntri * 3; bb[n++] = pt->first * 3; bb[n++] = 1; bb[n++] = 0; bb[n++] = 0;
        if (n * 4 > R3D_WSTATE - 256) return 0;
    }
    bb[n++] = 0x05000000u;                                 // MI_BATCH_BUFFER_END
    if (n & 1) bb[n++] = 0;
    return n * 4;
}

#endif
