#ifndef OVENGINE_RENDERER_H
#define OVENGINE_RENDERER_H
// =============================================================================
// renderer.h — программный растеризатор, внутренность ovengine.ll.
// Игре этот файл не виден: она работает через oe_* (ovengine.h).
//
// Видеокарты у нас нет, поэтому весь конвейер — на процессоре, как в Quake,
// только на всех ядрах. Кадр идёт тремя параллельными проходами:
//
//   1. геометрия (задача = одна сетка): вершины через матрицы, отсечение по
//      ближней плоскости, деление на w, отбрасывание задних граней. Готовые
//      экранные треугольники кладутся в общий буфер кадра; место в нём поток
//      берёт блоками по 64 одной атомарной операцией.
//   2. раскладка (задача = кусок буфера): какие треугольники задевают какую
//      полосу экрана (16 строк). Сначала подсчёт, потом основной поток
//      расставляет смещения, потом каждый кусок пишет свои номера.
//   3. растеризация (задача = полоса): небо и z-буфер полосы, затем все её
//      треугольники. Полосы не пересекаются, поэтому потоки не мешают друг
//      другу и блокировок нет.
//
// Если есть встроенная графика Intel HD (syscall 148, ov_gpu_draw), проходы
// 2 и 3 заменяет GPU: экранные треугольники прохода 1 переводятся в вершины
// GPU (тоже на всех потоках, сразу по частям кадра) и рисуются одним
// вызовом — небо, непрозрачное, вырезы, полупрозрачное, рука. Шейдер делает
// ту же арифметику: перспектива по u/w, v/w, 1/w, ближайший тексель с
// повтором, яркость, туман к небу; вторым выходом GPU пишет z-буфер движка
// (oe_depth). Нет GPU, он занят или ошибся — кадр рисует процессор.
//
// Текстура интерполируется с поправкой на перспективу (u/w, v/w, 1/w), иначе
// на гранях, уходящих вглубь, она «плывёт». Выборка — ближайший тексель и
// повтор (UV больше 1): пиксельный вид блоков, как в Minecraft. Яркость
// вершин (затенение углов) — линейно по экрану, туман — по расстоянию к
// цвету неба той же строки.
// =============================================================================

#include <stdint.h>
#include "ovengine.h"
#include "jobs.h"
#include "ovos.h"

namespace ov {

struct Texture {
    int w = 0, h = 0;               // степени двойки
    int sh = 0;                     // log2(w): строка текстуры — сдвигом
    uint32_t* px = nullptr;         // 0xAARRGGBB, принадлежит движку
    uint32_t avg = 0;               // средний цвет
    int mode = 0;                   // TEX_OPAQUE / TEX_CUTOUT / TEX_BLEND
};

// Как текстура ложится на экран — по её альфа-каналу:
enum {
    TEX_OPAQUE = 0,                 // альфы нет: обычная выборка
    TEX_CUTOUT = 1,                 // альфа только 0/255: дырки, z пишется (листва, решётки)
    TEX_BLEND  = 2,                 // промежуточная альфа: смешивание вторым проходом (вода, стекло)
};

// Экранный треугольник после геометрии (80 байт)
struct STri {
    float x[3], y[3];               // пиксели внутреннего буфера
    float iw[3];                    // 1/w
    float uw[3], vw[3];             // u/w, v/w
    float s[3];                     // яркость вершины * освещение грани (0..1)
    uint16_t tex;
    int16_t y0, y1;                 // занятые строки [y0, y1)
    uint16_t valid;                 // 0 — пусто, иначе 1 | STRI_OVERLAY
};
enum { STRI_OVERLAY = 2 };

class Rasterizer {
public:
    Rasterizer() = default;
    ~Rasterizer();
    Rasterizer(const Rasterizer&) = delete;
    Rasterizer& operator=(const Rasterizer&) = delete;

    void startThreads(int max) { jobs_.start(max); }
    JobPool& jobs() { return jobs_; }

    bool setTarget(uint32_t* fb, int w, int h, int percent);
    // with_alpha = false — альфа пикселей не смотрится (0xRRGGBB), текстура непрозрачна
    int addTexture(int w, int h, uint32_t* px_owned, bool with_alpha = false);
    uint32_t textureColor(int t) const { return (t >= 0 && t < ntex_) ? tex_[t].avg : 0; }
    const float* depthBuffer(int* w, int* h) const {
        if (w) *w = w_;
        if (h) *h = h_;
        return depth_;
    }
    const uint32_t* texturePixels(int t, int* w, int* h) const {
        if (t < 0 || t >= ntex_) return nullptr;
        if (w) *w = tex_[t].w;
        if (h) *h = tex_[t].h;
        return tex_[t].px;
    }

    void begin(const Camera& cam);
    // light >= 0 — яркость вызова (shade * light); < 0 — max(shade * daylight, glow)
    void draw(const Mesh* mesh, const Mat4& model, int flags = 0, float light = -1.0f);
    void end();
    // GPU (F6 в игре): 1 — рисовать на нём, если он есть; ответ — будет ли
    int setGpu(int on);
    // v12: сетки, которые лежат в памяти GPU (мир), из кусков parts со своими
    // вершинами (группы граней по сторонам). key — постоянный номер
    // места сетки у игры, gen — номер её содержимого (новый при каждой
    // перестройке). Пока gen тот же, вершины не копируются и процессор их не
    // трогает: GPU сам переводит их в экран (вершинный шейдер, ov_gpu_frame).
    // Яркость — как у draw без света: max(shade * daylight, glow)
    void drawStatic(const Mesh* parts, int nparts, const Mat4& model, uint64_t key, uint32_t gen);
    // Будет ли drawStatic в этом кадре на GPU (после begin). Нет — игре
    // выгоднее отдавать сетку по сторонам граней обычным draw
    bool staticGpu() const { return static_on_; }
    // v13: где после кадра нужен z-буфер (окно, [x0, x1) x [y0, y1)) — на GPU
    // ядро отдаёт только его (ov_gpu_zread) вместо второго выхода шейдера
    void depthArea(int x0, int y0, int x1, int y1);
    void uploadJob(int i, int thread);
    const FrameStats& stats() const { return stats_; }
#ifdef OE_DEBUG
    void debugPixel(int x, int y) const;    // стенд: какие треугольники лежат на пикселе
#endif

    // Задачи проходов (вызываются из JobPool)
    void geometryJob(int draw, int thread);
    void countJob(int part, int thread);
    void fillJob(int part, int thread);
    void bandJob(int band, int thread);
    void gpuCountJob(int part, int thread);
    void gpuFillJob(int part, int thread);
    int waveDraw0() const { return gdraw0_; }
    void upscaleJob(int band, int thread);

private:
    struct CV {                                   // вершина в пространстве отсечения
        Vec4 p;
        Vec2 uv;
        float s;
    };
    struct Draw {
        const Mesh* mesh;
        Mat4 mvp;
        Mat4 model;
        int flags;
        float light;
    };
    struct ThreadState {                          // место в буфере кадра у потока
        uint32_t cur = 0, end = 0;
        CV* scratch = nullptr;
        int scratch_cap = 0;
        int submitted = 0, drawn = 0, dropped = 0;
        uint16_t tri_flags = 1;                   // valid для треугольников текущей сетки
    };

    void clipAndEmit(ThreadState& ts, const CV& a, const CV& b, const CV& c, int tex);
    static CV lerpCV(const CV& p, const CV& q, float k);
    bool guardNeeded(const CV& a, const CV& b, const CV& c) const;
    int  guardClip(CV* v, int n) const;
    float gx_ = 0.0f, gy_ = 0.0f;                 // защитная рамка GPU (0 — не резать)
    void emit(ThreadState& ts, const CV& a, const CV& b, const CV& c, int tex);
    template <int MODE> void rasterBand(const STri& t, int by0, int by1, float* zbuf);
    void rasterList(uint32_t k0, uint32_t k1, int by0, int by1, bool overlay, float* zbuf);
    void upscaleBand(int band);
    bool gpuTextures();
    int  gpuFrameWaves(bool sky_done);            // 0 — нарисовал GPU; sky_done — небо и мир уже отправил staticFrame
    bool gpuVertexBuffer();                       // буфер вершин GPU на месте (renderer.cpp)
    void geometryWave(int d0, int d1);
    uint32_t gpuConvert(uint32_t ra, uint32_t rb, uint32_t mask, uint32_t base);
    int  gpuSubmit(const ov_gpu_part_t* parts, int np);
    int64_t gpuWaitAll();

    // ---- сетки в памяти GPU (gpustatic.cpp) ----
    struct SRange { uint32_t start, len; };
    struct SBo {                                  // буфер GPU с вершинами сеток
        uint32_t handle = 0;
        ov_gpu_vsvert_t* va = nullptr;
        uint32_t nverts = 0;
        SRange* fr = nullptr;                     // свободные куски, по возрастанию
        int nfr = 0, frcap = 0;
    };
    struct SEntry {
        uint64_t key = 0;
        uint32_t gen = 0;
        int bo = -1;                              // -1 — ничего не занято
        uint32_t first = 0, n_op = 0, n_cut = 0;  // вершины: непрозрачные, потом вырезы
        uint32_t last = 0;                        // кадр, когда рисовалась
        Mesh blend;                               // полупрозрачные грани — процессору (своя копия)
        Vertex* bv = nullptr;
        Face* bf = nullptr;
        const Mesh* src = nullptr;                // куски сетки этого кадра (копировать или отдать процессору)
        int nsrc = 0;
    };
    struct SDraw { int e; Mat4 model; };
    enum { S_MAX = 8192, S_HASH = 16384, S_BOS = 10, S_BO_VERTS = 1 << 19, S_CMDS = 1000 };
    bool staticPrepare();
    int  staticFrame();                           // 0 — мир и небо отправлены на GPU
    void staticToCpu(int from);
    bool sAlloc(uint32_t n, int* bo, uint32_t* first);
    void sFree(int bo, uint32_t first, uint32_t n);
    void sRelease(SEntry& e);
    void sInvalidate();
    void staticStats();
    int  sFind(uint64_t key, bool add);
    bool static_on_ = false;
    int  vs_ok_ = -1;                             // -1 не пробовали, 0 ядро отказало, 1 работает
    SEntry* sent_ = nullptr;
    int nsent_ = 0;
    int* sidx_ = nullptr;
    SBo sbo_[S_BOS];
    int nsbo_ = 0;
    SDraw* sdraw_ = nullptr;
    int nsdraw_ = 0, sdraw_cap_ = 0;
    int* sup_ = nullptr;                          // записи, которые надо скопировать в этом кадре
    int nsup_ = 0;
    ov_gpu_cmd_t* scmd_ = nullptr;
    uint32_t smisc_h_ = 0;                        // небо (вершины) и константы вызовов
    uint8_t* smisc_ = nullptr;
    uint32_t stex_h_ = 0;                         // массив текстур в буфере GPU
    uint32_t* stex_ = nullptr;
    int stex_n_ = 0;
    uint32_t sframe_ = 0;
    int svs_tris_ = 0, svs_cmds_ = 0;
    float sms_upload_ = 0.0f;

    // ---- глубина для игры на GPU (ov_gpu_zread) ----
    float* gpuZout() const { return zr_ok_ != 0 ? nullptr : depth_; }   // второй выход — только если чтение не работает
    void gpuDepthRead();
    int zr_ok_ = -1;                              // -1 не пробовали, 1 работает, 0 — ядро не умеет
    bool zr_want_ = false;
    int zr_x0_ = 0, zr_y0_ = 0, zr_x1_ = 0, zr_y1_ = 0;   // окно
    float* zr_buf_ = nullptr;
    int zr_cap_ = 0;

    // ---- GPU ----
    // Группы треугольников кадра (части вызова); полупрозрачные — от дальних к ближним
    enum { GC_OPAQUE, GC_CUTOUT, GC_BLEND, GC_HAND_OPAQUE, GC_HAND_CUTOUT, GC_HAND_BLEND, GC_N };
    int gpu_on_ = 1;                              // игра хочет GPU (F6)
    int gpu_ok_ = -1;                             // -1 не проверено, 0 нет или выключен, 1 есть
    ov_gpu_vert_t* gv_ = nullptr;                 // вершины кадра для GPU
    uint32_t gv_cap_ = 0;                         // вершин
    bool gv_bo_ = false;                          // gv_ — буфер GPU (не delete)
    bool gbo_tried_ = false;
    uint32_t gv_handle_ = 0;
    uint32_t* garr_ = nullptr;                    // массив текстур: слои gl_ x gl_
    int gl_ = 0, gtex_n_ = 0;
    float gsu_[OE_MAX_TEXTURES], gsv_[OE_MAX_TEXTURES];   // u, v текстуры -> доли слоя
    uint32_t* gcount_ = nullptr;                  // [часть][группа]: счёт, потом смещения
    int gcount_cap_ = 0;
    uint32_t gbase_[GC_N], gtotal_[GC_N];         // начало и размер групп в буфере (треугольники)
    float gsky_[6];                               // цвета неба: верх и шаг на строку (RGB, 0..1)
    float gfs_ = 0, gfinv_ = 0;                   // туман: начало и 1/длина
    uint64_t frame_t0_ = 0;
    int gdraw0_ = 0;                              // первая сетка текущей волны геометрии
    uint32_t grange_a_ = 0, grange_b_ = 0, gmask_ = 0;   // что переводит gpuConvert
    uint32_t gprev_tris_ = 0;                     // треугольников в прошлом кадре (размер буфера вершин)
    uint32_t gfence_[8];                          // метки отправленных в этом кадре пачек
    int gnf_ = 0;
    uint64_t gmap_us_ = 0;
    int gmhz_ = 0;

    // Цель
    uint32_t* fb_ = nullptr;                      // окно
    int fbw_ = 0, fbh_ = 0;
    uint32_t* color_ = nullptr;                   // куда рисуем: окно или own_color_
    uint32_t* own_color_ = nullptr;               // внутренний буфер (разрешение меньше 100%)
    int* xmap_ = nullptr;                         // столбец окна -> столбец буфера
    int xmap_cap_ = 0;
    float* depth_ = nullptr;
    float* odepth_ = nullptr;                     // z руки (OE_DRAW_OVERLAY): мировой не трогаем
    int w_ = 0, h_ = 0, pct_ = 100, cap_ = 0;
    uint32_t* sky_ = nullptr;                     // цвет неба по строкам
    int sky_cap_ = 0;

    Texture tex_[OE_MAX_TEXTURES];
    int ntex_ = 0;

    // Кадр
    Camera cam_;
    Mat4 vp_;
    Vec3 to_light_;
    Draw* draws_ = nullptr;
    int ndraws_ = 0, draws_cap_ = 0, max_nv_ = 0;
    STri* tris_ = nullptr;
    uint32_t tris_cap_ = 0;
    volatile uint32_t tri_top_ = 0;
    uint32_t* bins_ = nullptr;                    // номера треугольников по полосам подряд
    uint32_t bins_cap_ = 0;
    int nbands_ = 0, nparts_ = 0, bands_cap_ = 0;
    uint32_t* counts_ = nullptr;                  // [part][band], потом смещения
    uint32_t* band_start_ = nullptr;              // [band + 1]
    ThreadState ts_[OE_MAX_THREADS];
    JobPool jobs_;
    FrameStats stats_ = {};
    uint64_t tsc_per_ms_ = 0;
    bool in_frame_ = false;
};

} // namespace ov

#endif
