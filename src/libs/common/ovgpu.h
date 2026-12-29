// ovgpu.h — типы рисования на GPU (syscall 148): вершина, часть кадра, вызов.
// Без системных вызовов: обёртки ov_gpu_available / ov_gpu_draw — в ovos.h,
// а стенд движка на ПК (tools/ovcraft_bench) подключает только этот файл.
#ifndef OVGPU_H
#define OVGPU_H

#include <stdint.h>

// Треугольники уже в экранных координатах кадра; GPU растеризует их,
// берёт тексель из массива текстур (перспектива — по u/w, v/w, 1/w),
// умножает на яркость, подмешивает туман к цвету неба вершины и проверяет
// z-буфер ядра. Небо — тот же примитив с туманом 1. Кадр, вершины и
// текстура — обычная память программы (тронутая заранее): ядро проверяет её
// и отображает для GPU только на время вызова. Ждёт, пока GPU закончит.
typedef struct {
    float x, y;          // пиксели кадра
    float z;             // глубина 0..1, больше — ближе (движок: мир 1/w / 32, рука 0.5 + 1/w / 64)
    float w;             // 1
    float uw, vw;        // u/w, v/w; u, v — в повторах слоя
    float iw;            // 1/w
    float shade;         // яркость 0..1
    float layer;         // слой массива текстур
    float fogw;          // туман * 1/w (GPU делит на 1/w и зажимает в 0..1: туман линеен по w)
    float zk, zb;        // в zout пишется zk * 1/w + zb (мир 1, 0; рука 0, 1e30; небо 0, 0)
    float sr, sg, sb;    // цвет неба в этой точке экрана, 0..1
    float pad;
} ov_gpu_vert_t;

#define OV_GPU_OPAQUE 0  // проверка и запись глубины
#define OV_GPU_CUTOUT 1  // + проверка альфы > 0.5 (листья)
#define OV_GPU_BLEND  2  // смешивание по альфе, глубина без записи (вода, стекло)
#define OV_GPU_SKY    3  // глубина «всегда» с записью: небо (z ~0) заодно очищает z-буфер
#define OV_GPU_ZCLEAR 4  // только глубина «всегда» с записью, без пиксельного шейдера: очистка
#define OV_GPU_SKYLAST 5 // небо после мира: только где глубина «равно» z вершин (ничего не
                         // нарисовано), цвет неба вершин, без текстуры; zout — 0

// Часть кадра: треугольники [first, first + ntri) буфера вершин и режим.
// Весь кадр — один вызов: части рисуются по порядку в одной пачке
typedef struct { uint32_t first, ntri, mode, pad; } ov_gpu_part_t;
#define OV_GPU_MAX_PARTS 12

typedef struct {
    uint32_t*            target;        // кадр XRGB8888
    const ov_gpu_vert_t* verts;         // ntri * 3 вершин
    const uint32_t*      tex;           // массив текстур ARGB8888: layers слоёв tw x th подряд
    float*               zout;          // глубина для программы (w x h float) или 0; BLEND не пишет
    const ov_gpu_part_t* parts;         // части кадра или 0 — тогда одна: все ntri в режиме mode
    uint32_t target_pitch;              // байт в строке кадра
    uint32_t zout_pitch;                // байт в строке zout
    uint16_t w, h;
    uint16_t tw, th;
    uint16_t layers;
    uint16_t mode;                      // режим без parts: OV_GPU_OPAQUE / CUTOUT / BLEND / SKY
    uint32_t ntri;                      // треугольников в verts
    uint32_t flags;                     // OV_GPU_CLEAR_DEPTH (очистка процессором ядра)
    uint32_t gpu_us;                    // ответ: сколько рисовал GPU
    uint32_t nparts;
    uint32_t map_us;                    // ответ: сколько ядро готовило вызов
    uint32_t gt_mhz;                    // ответ: частота GPU в конце кадра
    uint32_t fence;                     // ответ: метка пачки — ждать её ov_gpu_wait
} ov_gpu_draw_t;
#define OV_GPU_CLEAR_DEPTH 1u
#define OV_GPU_ASYNC       2u           // не ждать GPU: вернуться сразу после отправки (метка в fence).
                                        // Память вызова (кадр, вершины, текстуры, zout) не трогать
                                        // и не освобождать, пока метка не пройдена
#define OV_GPU_CW          4u           // ov_gpu_frame: лицевые грани — по часовой на экране (а не против)
#define OV_GPU_PASS_VS     8u           // ov_gpu_frame, диагностика: вершинный шейдер без констант
#define OV_GPU_VID_VS     16u           // диагностика: и без буфера вершин — треугольник на весь экран из номера вершины
#define OV_GPU_NOCLIP     32u           // вместе с OV_GPU_VID_VS / OV_GPU_NOVS: без отсечения
#define OV_GPU_NOVS       64u           // диагностика: VS выключен, вершина как у OV_GPU_PASS_VS прямо из буфера
typedef char ov_gpu_draw_size_check[sizeof(ov_gpu_draw_t) == 88 ? 1 : -1];   // = igpu_draw_t в ядре
typedef char ov_gpu_vert_size_check[sizeof(ov_gpu_vert_t) == 64 ? 1 : -1];   // = r3d_wvert_t


// ---- буферы в памяти GPU и кадр с вершинным шейдером ----
// Буфер GPU (ov_gpu_bo_create) — как буфер GEM в Linux: страницы ядра,
// видны и GPU, и программе по адресу va. Живут между кадрами: вершины,
// константы и текстуры кладутся туда один раз, и процессор их больше не
// трогает — каждую вершину переводит в экран сам GPU (вершинный шейдер ядра).
// Освобождаются ov_gpu_bo_destroy или со смертью процесса
typedef struct {
    uint64_t size;                      // байт (до 128 МБ, округляется до 4 КБ)
    uint64_t va;                        // ответ: адрес в программе (страницы обнулены)
    uint32_t handle;                    // ответ: номер буфера
    uint32_t pad;
} ov_gpu_bo_t;
typedef char ov_gpu_bo_size_check[sizeof(ov_gpu_bo_t) == 24 ? 1 : -1];          // = igpu_bo_t

// Вершина в буфере GPU: позиция в координатах модели, свет факелов, u, v
// (в повторах слоя), яркость от неба, слой массива текстур. 32 байта.
// Яркость в кадре = max(shade * (1 - dark), glow), dark — из констант
typedef struct { float x, y, z, glow, u, v, shade, layer; } ov_gpu_vsvert_t;
typedef char ov_gpu_vsvert_size_check[sizeof(ov_gpu_vsvert_t) == 32 ? 1 : -1];  // = r3d_vsvert_t

// 128 байт констант вызова (в буфере GPU, смещение кратно 32):
// clip = m * (x, y, z, 1) — строки матрицы; z/w — глубина «больше — ближе»
// (обратная: строка z = (0, 0, 0, near) даёт near / w), отсечение — по
// 0 <= z <= w (ближняя плоскость там, где z = w). Туман = (w - fog_start) *
// fog_inv, зажат в 0..1; небо в пикселе = sky0 + sky_dy * (y + 0.5);
// в zout пишется zk / w + zb; dark — насколько погасить яркость неба
// вершин (ночь: 1 - сила дня), свет факелов (glow) она не трогает
typedef struct {
    float m[4][4];                      // строки x, y, z, w
    float fog_start, fog_inv, zk, zb;
    float sky0[4];                      // R, G, B, 0: небо в строке пикселей 0
    float sky_dy[4];                    // R, G, B, 0: прибавка на строку
    float dark, pad[3];
} ov_gpu_consts_t;
typedef char ov_gpu_consts_size_check[sizeof(ov_gpu_consts_t) == 128 ? 1 : -1];

// Вызов рисования: вершины [first, first + count) буфера vb (по 3 на
// треугольник), константы — 128 байт с cb_off в буфере cb
typedef struct {
    uint32_t vb;
    uint32_t first, count;
    uint32_t cb, cb_off;
    uint16_t mode;                      // OV_GPU_OPAQUE / CUTOUT / BLEND / SKY / ZCLEAR / SKYLAST
    uint16_t cull;                      // 1 — отбрасывать задние грани (лицевые — против часовой на экране)
} ov_gpu_cmd_t;
typedef char ov_gpu_cmd_size_check[sizeof(ov_gpu_cmd_t) == 24 ? 1 : -1];        // = igpu_cmd_t
#define OV_GPU_MAX_CMDS 1024

// Кадр: вызовы cmds[0..ncmds) в одной пачке. Кадр и zout — обычная память
// программы (как у ov_gpu_draw_t), текстуры — в буфере GPU tex с tex_off
// (кратно 4096). Ответы и флаги — как у ov_gpu_draw_t
typedef struct {
    uint32_t*           target;
    float*              zout;
    const ov_gpu_cmd_t* cmds;
    uint32_t target_pitch, zout_pitch;
    uint16_t w, h, tw, th;
    uint16_t layers, pad0;
    uint32_t tex, tex_off;
    uint32_t ncmds, flags;
    uint32_t gpu_us, map_us, gt_mhz, fence;
    uint32_t pad1;
} ov_gpu_frame_t;
typedef char ov_gpu_frame_size_check[sizeof(ov_gpu_frame_t) == 80 ? 1 : -1];    // = igpu_frame_t


// Глубина кадра (ov_gpu_zread): после кадра — прямоугольник z-буфера GPU в
// память программы, значения как их записал GPU (0..1, больше — ближе).
// Дешевле второго выхода шейдера (zout): тот на Haswell стоил в 2–3 раза
// больше всей остальной работы пикселя. Читать может только тот, кто рисовал
// последним; ядро само ждёт GPU. swz — перемешивание адресов: 0 — как решит
// ядро, 1 — нет, 2 — bit 6 ^= bit 9 (проверка в gputest)
typedef struct {
    float*   out;
    uint32_t pitch;                     // байт в строке out
    uint16_t x, y, w, h;
    uint16_t swz, pad;
    uint32_t used;                      // ответ: какое перемешивание взято
    uint32_t arb, tilectl;              // ответ: регистры, по которым решало ядро
    uint32_t pad2;
} ov_gpu_zread_t;
typedef char ov_gpu_zread_size_check[sizeof(ov_gpu_zread_t) == 40 ? 1 : -1];     // = igpu_zread_t

// Загрузка встроенной графики (ov_gpu_stats): время 3D-движка по меткам
// самого GPU — всего с загрузки и по процессам; проценты — прирост за
// интервал / длина интервала (как ЦП в диспетчере задач)
typedef struct {
    int32_t  pid;
    uint32_t pad;
    uint64_t busy_us;
} ov_gpu_proc_t;
#define OV_GPU_STAT_PROCS 16
typedef struct {
    uint64_t busy_us;                   // сколько 3D-движок выполнял пачки с загрузки, мкс
    uint32_t present;                   // 1 — Intel HD (Haswell) под драйвером overOS
    uint16_t device, gt;                // номер устройства PCI (0x0A16 — HD 4400), уровень GT
    uint32_t mhz, min_mhz, max_mhz;     // частота сейчас (0 — GPU ещё не будили) и пределы
    uint32_t nproc;
    ov_gpu_proc_t proc[OV_GPU_STAT_PROCS];
} ov_gpu_stats_t;
typedef char ov_gpu_stats_size_check[sizeof(ov_gpu_stats_t) == 288 ? 1 : -1];   // = igpu_stats_t в ядре

#endif
