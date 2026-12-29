// igpu_vs.h — пачка 3D-конвейера Haswell с вершинным шейдером (шаг 2
// «рендера как в Linux»). Вершины в координатах модели лежат в буферах GPU
// (igpu_bo_*), и их больше не трогает процессор: GPU сам умножает каждую на
// матрицу своего вызова (vs.asm), отсекает по ближней плоскости (CLIP),
// переводит в пиксели и отбрасывает задние грани (SF). От программы — только
// список вызовов: какой буфер, какие вершины, где 128 байт констант, режим.
//
// Только формирование слов, без железа: общий для ядра (igpu.c) и стенда на
// ПК (tools/gpu/vs_dump.c → ovdecode), который проверяет каждое поле
// декодером Mesa.
//
// Пачка — R3D_VSIZE байт: состояние с 0, команды с R3D_VSTATE (туда и
// прыгает MI_BATCH_BUFFER_START). Базы STATE_BASE_ADDRESS = начало пачки,
// поэтому указатели состояния — смещения внутри неё.
//
// Сверено с Mesa (crocus, elk, intel_urb_config, intel_guardband):
//   * у VS константы приходят в регистры сразу за g0, данные вершин — за
//     константами, и «Dispatch GRF Start Register For URB Data» — это начало
//     констант (1), а не вершин (elk: vec4_visitor::setup_uniforms);
//   * константы — буфер 3 в 3DSTATE_CONSTANT_VS: на Haswell буфер 0
//     считается от Dynamic State Base, буферы 1..3 — полные адреса GGTT
//     (crocus по той же причине кладёт их в старшие слоты);
//   * URB: в начале 16 КБ констант (32 КБ на GT3), VS — следом; записей не
//     меньше 64 (GT2: intel_device_info urb.min_entries) и кратно 8;
//   * отсечение D3D (0 <= z <= w) с защитной рамкой ±16384 пикселей,
//     перевод в пиксели — в SF (SF_CLIP_VIEWPORT);
//   * обход: FrontWinding = 1, когда лицевая грань идёт против часовой
//     стрелки в том виде, как она видна на экране (crocus для GL по
//     умолчанию); отбрасывают и CLIP (раннее), и SF — у crocus оба.
#ifndef IGPU_VS_H
#define IGPU_VS_H

#include <stdint.h>
#include "igpu_cmd.h"
#include "igpu_3d.h"

enum { R3D_DIAG_NONE = 0, R3D_DIAG_PASS, R3D_DIAG_VID, R3D_DIAG_VID_NOCLIP, R3D_DIAG_NOVS_NOCLIP, R3D_DIAG_NOVS };
#define R3D_VSIZE   65536
#define R3D_VSTATE  4096

// Вершина в буфере GPU, 32 байта: позиция в координатах модели, свет
// факелов, (u, v) — в повторах слоя, яркость неба, слой массива текстур
typedef struct { float x, y, z, glow, u, v, shade, layer; } r3d_vsvert_t;

// Вызов рисования, уже проверенный ядром: всё — адреса GGTT
typedef struct {
    uint32_t vb, vb_end;      // буфер вершин: начало и последний байт
    uint32_t first, count;    // вершины [first, first + count), по 3 на треугольник
    uint32_t consts;          // 128 байт констант вызова, кратно 32
    uint16_t mode;            // R3D_OPAQUE / CUTOUT / BLEND / SKY / ZCLEAR / SKYLAST
    uint16_t cull;            // 1 — отбрасывать задние грани
} r3d_vsdraw_t;

static const uint32_t r3d_vs_kernel[] = {
    0x00600301, 0x2e2f0021, 0x006e0004, 0x00000000,
    0x00000206, 0x2e340c21, 0x00000014, 0x0000ff00,
    0x00600101, 0x2e4f73fd, 0x00000000, 0x00000000,
    0x00600101, 0x2f0f03bd, 0x006e00a4, 0x00000000,
    0x00600101, 0x2f0873fd, 0x00000000, 0x3f800000,
    0x00600154, 0x2e6177bd, 0x006e0f04, 0x000e0024,
    0x00600154, 0x2e6277bd, 0x006e0f04, 0x000e0034,
    0x00600154, 0x2e6477bd, 0x006e0f04, 0x000e0044,
    0x00600154, 0x2e6877bd, 0x006e0f04, 0x000e0054,
    0x00600101, 0x2e8f03bd, 0x006e00c4, 0x00000000,
    0x00600141, 0x2f2177bd, 0x006a00ca, 0x00000090,
    0x00600140, 0x2e8477bd, 0x006a00ca, 0x00604f20,
    0x04600102, 0x2e8477bd, 0x006a0e8a, 0x006f00af,
    0x00600140, 0x2ea177bd, 0x006f0e6f, 0x00004060,
    0x00600141, 0x2ea177bd, 0x00600ea0, 0x00050065,
    0x00600101, 0x2ea203bd, 0x006f0e6f, 0x00000000,
    0x00600101, 0x2eac03bd, 0x000e0064, 0x00000000,
    0x00600101, 0x2ecf03bd, 0x000e0074, 0x00000000,
    0x00600101, 0x2eef03bd, 0x000e0084, 0x00000000,
    0x06600131, 0x200f0fbc, 0x006e0e24, 0x8e08c000,
};

// Диагностика (tools/gpu/shaders/vs_pass.asm): без констант, небо пурпурное
static const uint32_t r3d_vs_pass_kernel[] = {
    0x00600301, 0x2e2f0021, 0x006e0004, 0x00000000,
    0x00000206, 0x2e340c21, 0x00000014, 0x0000ff00,
    0x00600101, 0x2e4f73fd, 0x00000000, 0x00000000,
    0x00600101, 0x2e6f03bd, 0x006e00a4, 0x00000000,
    0x00600101, 0x2e8f03bd, 0x006e00c4, 0x00000000,
    0x00600101, 0x2eaf73fd, 0x00000000, 0x3f800000,
    0x00600101, 0x2ec573fd, 0x00000000, 0x3f800000,
    0x00600101, 0x2eca73fd, 0x00000000, 0x00000000,
    0x00600101, 0x2eef73fd, 0x00000000, 0x00000000,
    0x06600131, 0x200f0fbc, 0x006e0e24, 0x8e08c000,
};

// vs_vid.asm: позиция из номера вершины (STORE_VID), без буфера вершин и констант
static const uint32_t r3d_vs_vid_kernel[] = {
    0x00600301, 0x2e2f0021, 0x006e0004, 0x00000000,
    0x00000206, 0x2e340c21, 0x00000014, 0x0000ff00,
    0x00600101, 0x2e4f73fd, 0x00000000, 0x00000000,
    0x00600101, 0x2141003d, 0x006000a0, 0x00000000,
    0x00600140, 0x21617fbd, 0x00604140, 0x40000000,
    0x00600141, 0x216177bd, 0x00600160, 0x00600140,
    0x00600141, 0x21617fbd, 0x00600160, 0x40800000,
    0x00600140, 0x2e617fbd, 0x00600160, 0xbf800000,
    0x00600140, 0x21817fbd, 0x00600140, 0xbf800000,
    0x00600141, 0x218177bd, 0x00600180, 0x00600140,
    0x00600141, 0x21817fbd, 0x00600180, 0x40000000,
    0x00600140, 0x2e627fbd, 0x00600180, 0xbf800000,
    0x00600101, 0x2e6473fd, 0x00000000, 0x3f000000,
    0x00600101, 0x2e6873fd, 0x00000000, 0x3f800000,
    0x00600101, 0x2e8f73fd, 0x00000000, 0x00000000,
    0x00600101, 0x2eaf73fd, 0x00000000, 0x3f800000,
    0x00600101, 0x2ec573fd, 0x00000000, 0x3f800000,
    0x00600101, 0x2eca73fd, 0x00000000, 0x00000000,
    0x00600101, 0x2eef73fd, 0x00000000, 0x00000000,
    0x06600131, 0x200f0fbc, 0x006e0e24, 0x8e08c000,
};


static const uint32_t r3d_vs_ps[] = {
    0x0080005a, 0x228077bd, 0x000000c0, 0x008d0040,
    0x0080005a, 0x22c077bd, 0x000000d0, 0x008d0040,
    0x0080005a, 0x230077bd, 0x000000e0, 0x008d0040,
    0x0080005a, 0x234077bd, 0x000000f0, 0x008d0040,
    0x8080005a, 0x238077bd, 0x00000100, 0x008d0040,
    0x0080005a, 0x23c077bd, 0x00000110, 0x008d0040,
    0x0080005a, 0x240077bd, 0x00000120, 0x008d0040,
    0x0080005a, 0x244077bd, 0x00000130, 0x008d0040,
    0x0080005a, 0x250077bd, 0x00000140, 0x008d0040,
    0x0080005a, 0x254077bd, 0x00000150, 0x008d0040,
    0x0080005a, 0x258077bd, 0x00000160, 0x008d0040,
    0x0080005a, 0x25c077bd, 0x00000180, 0x008d0040,
    0x0080005a, 0x260077bd, 0x00000190, 0x008d0040,
    0x0080005a, 0x264077bd, 0x000001a0, 0x008d0040,
    0x00800040, 0x24806d29, 0x0048002a, 0x11001100,
    0x00800001, 0x24c0013d, 0x008d0480, 0x00000000,
    0x00800040, 0x24c07fbd, 0x008d04c0, 0x3f000000,
    0x00800041, 0x25c077bd, 0x008d05c0, 0x008d04c0,
    0x00800041, 0x260077bd, 0x008d0600, 0x008d04c0,
    0x00800041, 0x264077bd, 0x008d0640, 0x008d04c0,
    0x00800040, 0x250077bd, 0x008d0500, 0x008d05c0,
    0x00800040, 0x254077bd, 0x008d0540, 0x008d0600,
    0x00800040, 0x258077bd, 0x008d0580, 0x008d0640,
    0x00800001, 0x278003bd, 0x008d0280, 0x00000000,
    0x00800001, 0x27c003bd, 0x008d02c0, 0x00000000,
    0x00800001, 0x280003bd, 0x008d0340, 0x00000000,
    0x02800031, 0x28c00fa9, 0x008d0780, 0x0c840002,
    0x00800041, 0x2a0077bd, 0x008d08c0, 0x008d0300,
    0x00800041, 0x2a4077bd, 0x008d0900, 0x008d0300,
    0x00800041, 0x2a8077bd, 0x008d0940, 0x008d0300,
    0x00800040, 0x2ac077bd, 0x008d0500, 0x008d4a00,
    0x00800040, 0x2b0077bd, 0x008d0540, 0x008d4a40,
    0x00800040, 0x2b4077bd, 0x008d0580, 0x008d4a80,
    0x00800041, 0x2ac077bd, 0x008d0ac0, 0x008d0380,
    0x00800041, 0x2b0077bd, 0x008d0b00, 0x008d0380,
    0x00800041, 0x2b4077bd, 0x008d0b40, 0x008d0380,
    0x00800201, 0x2c800021, 0x008d0000, 0x00000000,
    0x00800040, 0x2cc077bd, 0x008d0a00, 0x008d0ac0,
    0x00800040, 0x2d0077bd, 0x008d0a40, 0x008d0b00,
    0x00800040, 0x2d4077bd, 0x008d0a80, 0x008d0b40,
    0x00800001, 0x2d8003bd, 0x008d0980, 0x00000000,
    0x05800032, 0x20000fa8, 0x008d0c80, 0x140b0000,
    0x01800038, 0x2b8073bd, 0x008d03c0, 0x008d0000,
    0x00800041, 0x2bc077bd, 0x008d0b80, 0x008d0400,
    0x00800201, 0x2ec00021, 0x008d0000, 0x00000000,
    0x00000201, 0x2ec80061, 0x00000000, 0x00000001,
    0x00800040, 0x2f0077bd, 0x008d0bc0, 0x008d0440,
    0x00800001, 0x2f4003bd, 0x008d0f00, 0x00000000,
    0x00800001, 0x2f8003bd, 0x008d0f00, 0x00000000,
    0x00800001, 0x2fc003bd, 0x008d0980, 0x00000000,
    0x05800032, 0x20000fa8, 0x008d0ec0, 0x940b1001,
};

// vs_sky_ps.asm: небо после мира (режим SKYLAST) — цвет строки, без текстуры и тумана
static const uint32_t r3d_vs_sky_ps[] = {
    0x00800201, 0x2c800021, 0x008d0000, 0x00000000,
    0x00800040, 0x24806d29, 0x0048002a, 0x11001100,
    0x00800001, 0x24c0013d, 0x008d0480, 0x00000000,
    0x00800040, 0x24c07fbd, 0x008d04c0, 0x3f000000,
    0x0080005a, 0x250077bd, 0x00000140, 0x008d0040,
    0x0080005a, 0x254077bd, 0x00000150, 0x008d0040,
    0x0080005a, 0x258077bd, 0x00000160, 0x008d0040,
    0x0080005a, 0x25c077bd, 0x00000180, 0x008d0040,
    0x0080005a, 0x260077bd, 0x00000190, 0x008d0040,
    0x0080005a, 0x264077bd, 0x000001a0, 0x008d0040,
    0x00800041, 0x25c077bd, 0x008d05c0, 0x008d04c0,
    0x00800041, 0x260077bd, 0x008d0600, 0x008d04c0,
    0x00800041, 0x264077bd, 0x008d0640, 0x008d04c0,
    0x00800040, 0x2cc077bd, 0x008d0500, 0x008d05c0,
    0x00800040, 0x2d0077bd, 0x008d0540, 0x008d0600,
    0x00800040, 0x2d4077bd, 0x008d0580, 0x008d0640,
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

static const uint32_t r3d_vs_cut_ps[] = {
    0x0080005a, 0x228077bd, 0x000000c0, 0x008d0040,
    0x0080005a, 0x22c077bd, 0x000000d0, 0x008d0040,
    0x0080005a, 0x230077bd, 0x000000e0, 0x008d0040,
    0x0080005a, 0x234077bd, 0x000000f0, 0x008d0040,
    0x8080005a, 0x238077bd, 0x00000100, 0x008d0040,
    0x0080005a, 0x23c077bd, 0x00000110, 0x008d0040,
    0x0080005a, 0x240077bd, 0x00000120, 0x008d0040,
    0x0080005a, 0x244077bd, 0x00000130, 0x008d0040,
    0x0080005a, 0x250077bd, 0x00000140, 0x008d0040,
    0x0080005a, 0x254077bd, 0x00000150, 0x008d0040,
    0x0080005a, 0x258077bd, 0x00000160, 0x008d0040,
    0x0080005a, 0x25c077bd, 0x00000180, 0x008d0040,
    0x0080005a, 0x260077bd, 0x00000190, 0x008d0040,
    0x0080005a, 0x264077bd, 0x000001a0, 0x008d0040,
    0x00800040, 0x24806d29, 0x0048002a, 0x11001100,
    0x00800001, 0x24c0013d, 0x008d0480, 0x00000000,
    0x00800040, 0x24c07fbd, 0x008d04c0, 0x3f000000,
    0x00800041, 0x25c077bd, 0x008d05c0, 0x008d04c0,
    0x00800041, 0x260077bd, 0x008d0600, 0x008d04c0,
    0x00800041, 0x264077bd, 0x008d0640, 0x008d04c0,
    0x00800040, 0x250077bd, 0x008d0500, 0x008d05c0,
    0x00800040, 0x254077bd, 0x008d0540, 0x008d0600,
    0x00800040, 0x258077bd, 0x008d0580, 0x008d0640,
    0x00800001, 0x278003bd, 0x008d0280, 0x00000000,
    0x00800001, 0x27c003bd, 0x008d02c0, 0x00000000,
    0x00800001, 0x280003bd, 0x008d0340, 0x00000000,
    0x02800031, 0x28c00fa9, 0x008d0780, 0x0c840002,
    0x00800041, 0x2a0077bd, 0x008d08c0, 0x008d0300,
    0x00800041, 0x2a4077bd, 0x008d0900, 0x008d0300,
    0x00800041, 0x2a8077bd, 0x008d0940, 0x008d0300,
    0x00800040, 0x2ac077bd, 0x008d0500, 0x008d4a00,
    0x00800040, 0x2b0077bd, 0x008d0540, 0x008d4a40,
    0x00800040, 0x2b4077bd, 0x008d0580, 0x008d4a80,
    0x00800041, 0x2ac077bd, 0x008d0ac0, 0x008d0380,
    0x00800041, 0x2b0077bd, 0x008d0b00, 0x008d0380,
    0x00800041, 0x2b4077bd, 0x008d0b40, 0x008d0380,
    0x00800201, 0x2c800021, 0x008d0000, 0x00000000,
    0x00800040, 0x2cc077bd, 0x008d0a00, 0x008d0ac0,
    0x00800040, 0x2d0077bd, 0x008d0a40, 0x008d0b00,
    0x00800040, 0x2d4077bd, 0x008d0a80, 0x008d0b40,
    0x00800001, 0x2d8003bd, 0x008d0980, 0x00000000,
    0x05800032, 0x20000fa8, 0x008d0c80, 0x140b0000,
    0x01800038, 0x2b8073bd, 0x008d03c0, 0x008d0000,
    0x00800041, 0x2bc077bd, 0x008d0b80, 0x008d0400,
    0x00800201, 0x2e800021, 0x008d0000, 0x00000000,
    0x00000201, 0x2e880061, 0x00000000, 0x00000001,
    0x00000206, 0x2e800c21, 0x00000e80, 0x00000800,
    0x00800001, 0x2ec003bd, 0x008d0980, 0x00000000,
    0x00800040, 0x2f0077bd, 0x008d0bc0, 0x008d0440,
    0x00800001, 0x2f4003bd, 0x008d0f00, 0x00000000,
    0x00800001, 0x2f8003bd, 0x008d0f00, 0x00000000,
    0x00800001, 0x2fc003bd, 0x008d0980, 0x00000000,
    0x05800032, 0x20000fa8, 0x008d0e80, 0x980b1001,
};

// Собрать пачку в bb (R3D_VSIZE байт по адресу GGTT bb_gtt): кадр dst
// (B8G8R8A8, шаг pitch, sw x sh), массив текстур tex (layers слоёв tw x th),
// z-буфер ядра depth (Y-тайлы, шаг dpitch), глубина для процессора zout
// (R32_FLOAT, шаг zpitch) или 0, вызовы d[0..nd). gt — уровень GT (1..3),
// ps_threads/vs_threads — потоков у этого GPU; front_cw — лицевые грани идут
// по часовой (обратная сторона, на случай если железо понимает её иначе).
// Возвращает адрес GGTT начала команд или 0, если вызовы не влезли
static inline uint32_t r3d_vs_batch(uint32_t* bb, uint32_t bb_gtt, uint32_t dst, uint32_t pitch,
                                    int sw, int sh, uint32_t tex, int tw, int th, int layers,
                                    uint32_t depth, uint32_t dpitch, uint32_t zout, uint32_t zpitch,
                                    const r3d_vsdraw_t* d, int nd, int gt, int ps_threads, int vs_threads,
                                    int front_cw, int diag) {
    // diag — диагностика (gputest vs): 0 — обычный VS, R3D_DIAG_PASS — без
    // констант, R3D_DIAG_VID — и без буфера вершин (позиция из номера вершины),
    // R3D_DIAG_VID_NOCLIP — то же с выключенным отсечением; R3D_DIAG_NOVS —
    // VS выключен, VF сам кладёт в URB готовую вершину, как у vs_pass.asm
    // (как в пути мира), R3D_DIAG_NOVS_NOCLIP — и без отсечения
    const uint32_t ccw = front_cw ? 0u : 1u;
    if (ps_threads < 2) ps_threads = 2;
    if (ps_threads > 512) ps_threads = 512;
    if (vs_threads < 2) vs_threads = 2;
    if (vs_threads > 280) vs_threads = 280;
    if (nd < 1) return 0;
    for (int i = 0; i < R3D_VSTATE / 4; i++) bb[i] = 0;
    uint32_t* st = bb;
    uint32_t o = 0;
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
    const uint32_t ccvp = o * 4;                           // CC_VIEWPORT: глубина 0..1
    st[o++] = r3d_f2u(0.0f);
    st[o++] = r3d_f2u(1.0f);
    o = (o + 15) & ~15u;
    const uint32_t ccs = o * 4;                            // COLOR_CALC_STATE: порог альфы 0.5
    st[o++] = 1;
    st[o++] = r3d_f2u(0.5f);
    o += 4;
    // DEPTH_STENCIL_STATE: [проверка+запись, всегда+запись (небо, очистка),
    // проверка без записи (смешивание)]
    // [3] — «равно» без записи: небо после мира (SKYLAST), только где осталась очистка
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
    // SF_CLIP_VIEWPORT: NDC -> пиксели (y вниз), z как есть; рамка ±16384
    // пикселей вокруг кадра в NDC (intel_guardband.h)
    o = (o + 15) & ~15u;
    const uint32_t sfvp = o * 4;
    {
        const float hw = (float)sw * 0.5f, hh = (float)sh * 0.5f;
        st[o + 0] = r3d_f2u(hw);
        st[o + 1] = r3d_f2u(-hh);
        st[o + 2] = r3d_f2u(1.0f);
        st[o + 3] = r3d_f2u(hw);
        st[o + 4] = r3d_f2u(hh);
        st[o + 5] = r3d_f2u(0.0f);
        st[o + 8] = r3d_f2u(-16384.0f / hw);
        st[o + 9] = r3d_f2u(16384.0f / hw);
        st[o + 10] = r3d_f2u(-16384.0f / hh);
        st[o + 11] = r3d_f2u(16384.0f / hh);
        o += 16;
    }
    o = (o + 15) & ~15u;
    const uint32_t k_vs = o * 4;
    const int vid = diag == R3D_DIAG_VID || diag == R3D_DIAG_VID_NOCLIP;
    const int novs = diag == R3D_DIAG_NOVS || diag == R3D_DIAG_NOVS_NOCLIP;
    const int noclip = diag == R3D_DIAG_VID_NOCLIP || diag == R3D_DIAG_NOVS_NOCLIP;
    if (diag == R3D_DIAG_PASS) for (unsigned i = 0; i < sizeof r3d_vs_pass_kernel / 4; i++) st[o++] = r3d_vs_pass_kernel[i];
    else if (vid) for (unsigned i = 0; i < sizeof r3d_vs_vid_kernel / 4; i++) st[o++] = r3d_vs_vid_kernel[i];
    else for (unsigned i = 0; i < sizeof r3d_vs_kernel / 4; i++) st[o++] = r3d_vs_kernel[i];
    o = (o + 15) & ~15u;
    const uint32_t k_main = o * 4;
    for (unsigned i = 0; i < sizeof r3d_vs_ps / 4; i++) st[o++] = r3d_vs_ps[i];
    o = (o + 15) & ~15u;
    const uint32_t k_cut = o * 4;
    for (unsigned i = 0; i < sizeof r3d_vs_cut_ps / 4; i++) st[o++] = r3d_vs_cut_ps[i];
    o = (o + 15) & ~15u;
    const uint32_t k_sky = o * 4;
    for (unsigned i = 0; i < sizeof r3d_vs_sky_ps / 4; i++) st[o++] = r3d_vs_sky_ps[i];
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
    const uint32_t nsurf = o * 4;                          // «пустая»: второй выход полупрозрачного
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
    if (o * 4 > R3D_VSTATE) return 0;

    // ---- общее состояние ----
    uint32_t* c = bb + R3D_VSTATE / 4;
    const uint32_t cmax = (R3D_VSIZE - R3D_VSTATE) / 4 - 4;
    uint32_t n = 0;
    // Константы — в начале URB: 16 КБ (GT3 — 32 КБ, единицы по 2 КБ): VS 8 КБ, PS 8 КБ
    const uint32_t pk = gt >= 3 ? 2 : 1;
    const uint32_t urb0 = gt >= 3 ? 4 : 2;                 // начало VS в URB, в 8 КБ
    c[n++] = GEN4_3D(1, 1, 4);                             // PIPELINE_SELECT: 3D
    // STATE_BASE_ADDRESS: поверхности и шейдеры — от начала пачки, а
    // динамическое состояние — от 0: тогда указатели BLEND/DSS/CC/viewport —
    // полные адреса GGTT, и константы VS в буфере 0 тоже читаются по полному
    // адресу, как бы Haswell ни понимал буфер 0 (он считается от Dynamic State
    // Base, если INSTPM не говорит иначе). В первой версии константы лежали в
    // буфере 3 — и на ноутбуке не нарисовалось ничего (нулевая матрица?)
    const uint32_t ds = bb_gtt;                            // прибавка к указателям динамического состояния
    c[n++] = GEN4_3D(0, 1, 1) | (10 - 2);
    // Верхняя граница динамического состояния — настоящая, как в i965
    // (brw_misc_state.c: «документация говорит, что ноль отключает проверку,
    // — это неправда»): теперь через неё идут все указатели и константы
    c[n++] = 0; c[n++] = bb_gtt | 1; c[n++] = 0 | 1; c[n++] = 0; c[n++] = bb_gtt | 1;
    c[n++] = 0; c[n++] = 0xfffff001u; c[n++] = 0; c[n++] = 1;
    c[n++] = GEN4_3D(3, 1, 0x0D) | (4 - 2); c[n++] = 0; c[n++] = 0; c[n++] = 0;   // MULTISAMPLE
    c[n++] = GEN4_3D(3, 0, 0x18); c[n++] = 1;              // SAMPLE_MASK
    c[n++] = GEN4_3D(3, 1, 0x12); c[n++] = (8 / pk) | (0u << 16);         // PUSH_CONSTANT_ALLOC_VS
    c[n++] = GEN4_3D(3, 1, 0x16); c[n++] = (8 / pk) | ((8 / pk) << 16);   // PUSH_CONSTANT_ALLOC_PS
    // URB_VS: 128 записей по 128 байт (6 слотов VUE из 8), с urb0
    c[n++] = GEN4_3D(3, 0, 0x30); c[n++] = 128u | ((2u - 1) << 16) | (urb0 << 25);
    c[n++] = GEN4_3D(3, 0, 0x31); c[n++] = urb0 << 25;     // HS, DS, GS: нет записей
    c[n++] = GEN4_3D(3, 0, 0x32); c[n++] = urb0 << 25;
    c[n++] = GEN4_3D(3, 0, 0x33); c[n++] = urb0 << 25;
    // VS: ядро vs.asm; константы с g1 (4 регистра), вершина — 2 атрибута (1 пара)
    c[n++] = GEN4_3D(3, 0, 0x10) | 4;
    c[n++] = k_vs;
    c[n++] = 0;                                            // без binding table и сэмплеров
    c[n++] = 0;                                            // scratch нет
    c[n++] = (1u << 20) | (1u << 11) | (0u << 4);
    c[n++] = ((uint32_t)(vs_threads - 1) << 23) | (1u << 10) | (novs ? 0u : 1u);
    c[n++] = GEN4_3D(3, 0, 0x1b) | 5; for (int i = 0; i < 6; i++) c[n++] = 0;   // HS
    c[n++] = GEN4_3D(3, 0, 0x1c) | 2; for (int i = 0; i < 3; i++) c[n++] = 0;   // TE
    c[n++] = GEN4_3D(3, 0, 0x1d) | 4; for (int i = 0; i < 5; i++) c[n++] = 0;   // DS
    c[n++] = GEN4_3D(3, 0, 0x11) | 5; for (int i = 0; i < 6; i++) c[n++] = 0;   // GS
    c[n++] = GEN4_3D(3, 0, 0x1e) | 1; c[n++] = 0; c[n++] = 0;                  // STREAMOUT
    c[n++] = GEN4_3D(3, 0, 0x21); c[n++] = ds + sfvp;      // VIEWPORT_STATE_POINTERS_SF_CLIP
    c[n++] = GEN4_3D(3, 0, 0x23); c[n++] = ds + ccvp;      // VIEWPORT_STATE_POINTERS_CC
    c[n++] = GEN4_3D(3, 0, 0x0e); c[n++] = (ds + ccs) | 1; // CC_STATE_POINTERS
    c[n++] = GEN4_3D(3, 0, 0x2f); c[n++] = ds + smp;       // SAMPLER_STATE_POINTERS_PS
    c[n++] = GEN4_3D(3, 0, 0x1f) | 12;                     // SBE: 4 атрибута из слотов 2..5
    c[n++] = (4u << 22) | (2u << 11) | (1u << 4);
    for (int i = 0; i < 12; i++) c[n++] = 0;
    // VERTEX_ELEMENTS: (x, y, z, 1) и (u, v, яркость, слой) — вход VS
    c[n++] = GEN4_3D(3, 0, 9) | (2 * 2 + 1 - 2);
    if (novs) {                                            // VUE целиком из VF: заголовок, позиция, атрибуты
        c[n - 1] = GEN4_3D(3, 0, 9) | (2 * 6 + 1 - 2);
        c[n++] = (1u << 25);                               // 0: заголовок — нули
        c[n++] = (2u << 28) | (2u << 24) | (2u << 20) | (2u << 16);
        c[n++] = (1u << 25) | (0x040u << 16) | 0;          // 1: (x, y, z, 1) как есть
        c[n++] = (1u << 28) | (1u << 24) | (1u << 20) | (3u << 16);
        c[n++] = (1u << 25) | (0x000u << 16) | 16;         // 2: (u, v, яркость, слой)
        c[n++] = (1u << 28) | (1u << 24) | (1u << 20) | (1u << 16);
        c[n++] = (1u << 25);                               // 3: туман, w, zk, zb = 1
        c[n++] = (3u << 28) | (3u << 24) | (3u << 20) | (3u << 16);
        c[n++] = (1u << 25);                               // 4: небо — пурпур (1, 0, 1, 0)
        c[n++] = (3u << 28) | (2u << 24) | (3u << 20) | (2u << 16);
        c[n++] = (1u << 25);                               // 5: прибавка неба — 0
        c[n++] = (2u << 28) | (2u << 24) | (2u << 20) | (2u << 16);
    } else if (vid) {                                      // x = номер вершины, остальное нули: из буфера ничего
        c[n++] = (1u << 25) | (0x002u << 16) | 0;          // R32G32B32A32_UINT
        c[n++] = (5u << 28) | (2u << 24) | (2u << 20) | (2u << 16);   // STORE_VID, 0, 0, 0
        c[n++] = (1u << 25) | (0x000u << 16) | 16;
        c[n++] = (2u << 28) | (2u << 24) | (2u << 20) | (2u << 16);
    } else if (diag == R3D_DIAG_PASS) {                    // vs_pass.asm берёт позицию как есть: w = 1.0
        c[n++] = (1u << 25) | (0x040u << 16) | 0;          // R32G32B32_FLOAT
        c[n++] = (1u << 28) | (1u << 24) | (1u << 20) | (3u << 16);
        c[n++] = (1u << 25) | (0x000u << 16) | 16;         // R32G32B32A32_FLOAT
        c[n++] = (1u << 28) | (1u << 24) | (1u << 20) | (1u << 16);
    } else {
        // (x, y, z, glow): четвёртое слово вершины — свет факелов, vs.asm
        // сам ставит w = 1 для матрицы
        c[n++] = (1u << 25) | (0x000u << 16) | 0;          // R32G32B32A32_FLOAT
        c[n++] = (1u << 28) | (1u << 24) | (1u << 20) | (1u << 16);
        c[n++] = (1u << 25) | (0x000u << 16) | 16;         // R32G32B32A32_FLOAT
        c[n++] = (1u << 28) | (1u << 24) | (1u << 20) | (1u << 16);
    }
    c[n++] = GEN4_3D(3, 1, 0) | 2;                         // DRAWING_RECTANGLE
    c[n++] = 0; c[n++] = ((uint32_t)(sh - 1) << 16) | (uint32_t)(sw - 1); c[n++] = 0;

    // ---- вызовы: состояние меняется только когда меняется ----
    int dwrite = -1, cur_mode = -1, cur_cull = -1;
    uint32_t cur_vb = 0, cur_end = 0;
    for (int i = 0; i < nd; i++) {
        const r3d_vsdraw_t* p = &d[i];
        const int m = (int)p->mode;
        if (!p->count) continue;
        if (n + 80 > cmax) return 0;                       // худший случай вызова — меньше 80 слов
        const int want_dw = (m == R3D_BLEND || m == R3D_SKYLAST) ? 0 : 1;
        if (want_dw != dwrite) {                           // смена записи глубины — через ожидание
            n += (uint32_t)cmd_depth_stall_flush(c + n);
            c[n++] = GEN4_3D(3, 0, 0x05) | 5;              // DEPTH_BUFFER
            c[n++] = (1u << 29) | (want_dw ? (1u << 28) : 0) | (1u << 18) | (dpitch - 1);
            c[n++] = depth;
            c[n++] = ((uint32_t)(sh - 1) << 18) | ((uint32_t)(sw - 1) << 4);
            c[n++] = 0; c[n++] = 0; c[n++] = 0;
            c[n++] = GEN4_3D(3, 0, 0x07) | 1; c[n++] = 0; c[n++] = 0;           // HIER_DEPTH
            c[n++] = GEN4_3D(3, 0, 0x06) | 1; c[n++] = 0; c[n++] = 0;           // STENCIL
            c[n++] = GEN4_3D(3, 0, 0x04) | 1; c[n++] = 0; c[n++] = 0;           // CLEAR_PARAMS
            dwrite = want_dw;
        }
        if (m != cur_mode) {
            const int bm = (m == R3D_CUTOUT || m == R3D_BLEND) ? m : R3D_OPAQUE;
            const int dm = (m == R3D_SKY || m == R3D_ZCLEAR) ? 1 : m == R3D_BLEND ? 2 : m == R3D_SKYLAST ? 3 : 0;
            c[n++] = GEN4_3D(3, 0, 0x24); c[n++] = (ds + blend[bm]) | 1;
            c[n++] = GEN4_3D(3, 0, 0x25); c[n++] = (ds + dss[dm]) | 1;
            c[n++] = GEN4_3D(3, 0, 0x14) | 1;              // WM; вырезы убивают пиксели; очистка — без PS
            c[n++] = (m == R3D_ZCLEAR ? 0 : (1u << 29)) | (1u << 11) | (bm == R3D_CUTOUT ? (1u << 25) : 0);
            c[n++] = 0;
            c[n++] = GEN4_3D(3, 0, 0x20) | 6;              // PS
            c[n++] = bm == R3D_CUTOUT ? k_cut : m == R3D_SKYLAST ? k_sky : k_main;
            c[n++] = (1u << 27) | (3u << 18);              // 1..4 сэмплера, 3 записи binding table
            c[n++] = 0;
            c[n++] = ((uint32_t)(ps_threads - 1) << 23) | (1u << 12) | (1u << 10) | (1u << 1);
            c[n++] = 6u << 16;
            c[n++] = 0; c[n++] = 0;
            c[n++] = GEN4_3D(3, 0, 0x2a); c[n++] = bm == R3D_BLEND ? bt_b : bt_n;
            cur_mode = m;
        }
        if ((int)p->cull != cur_cull) {                    // отбраковка: CLIP (ранняя) и SF
            const uint32_t cm = p->cull ? 3u : 1u;         // BACK : NONE
            c[n++] = GEN4_3D(3, 0, 0x12) | 2;              // CLIP: D3D, z и xy, защитная рамка
            c[n++] = (ccw << 20) | (1u << 18) | (cm << 16) | (1u << 10);
            c[n++] = (noclip ? 0u : (1u << 31)) | (1u << 30) | (1u << 28) | (1u << 27) | (1u << 26) |
                     (2u << 4) | (1u << 2) | 2u;
            c[n++] = (1u << 17) | (2047u << 6) | (1u << 5);
            c[n++] = GEN4_3D(3, 0, 0x13) | 5;              // SF: перевод в пиксели
            c[n++] = ccw | (1u << 1) | (1u << 10) | (1u << 12);
            c[n++] = cm << 29;
            c[n++] = (2u << 29) | (1u << 27) | (2u << 25);
            c[n++] = 0; c[n++] = 0; c[n++] = 0;
            cur_cull = (int)p->cull;
        }
        if (p->vb != cur_vb || p->vb_end != cur_end) {
            c[n++] = GEN4_3D(3, 0, 8) | 3;                 // VERTEX_BUFFERS: шаг 32
            c[n++] = (1u << 14) | 32;
            c[n++] = p->vb;
            c[n++] = p->vb_end;
            c[n++] = 0;
            cur_vb = p->vb;
            cur_end = p->vb_end;
        }
        c[n++] = GEN4_3D(3, 0, 0x15) | 5;                  // CONSTANT_VS: буфер 0, 4 регистра, полный адрес
        c[n++] = 4u;
        c[n++] = 0;
        c[n++] = p->consts;
        c[n++] = 0; c[n++] = 0; c[n++] = 0;
        c[n++] = GEN4_3D(3, 3, 0) | 5;                     // 3DPRIMITIVE: TRILIST
        c[n++] = 0x04; c[n++] = p->count; c[n++] = p->first; c[n++] = 1; c[n++] = 0; c[n++] = 0;
    }
    c[n++] = 0x05000000u;                                  // MI_BATCH_BUFFER_END
    if (n & 1) c[n++] = 0;
    return bb_gtt + R3D_VSTATE;
}

#endif
