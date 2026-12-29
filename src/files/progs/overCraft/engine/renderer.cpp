// =============================================================================
// renderer.cpp — конвейер растеризатора ovengine.ll (см. renderer.h).
// =============================================================================

#include "renderer.h"
#include "span.h"
#include "cxxrt/cxxrt.h"
#include "ovos.h"

namespace ov {

static const int kBand = 16;                 // строк в полосе растеризации
static const uint32_t kTriCap = 160000;      // треугольников в кадре
static const uint32_t kBlock = 64;           // столько поток берёт за раз
// AVX2: решается один раз при первом кадре (процессор и ОС, см. span_avx2.cpp)
static int s_avx2 = -1;
static const int kSpanMin = 4;     // короче — скалярно: подготовка восьми полос дороже пары пикселей


static inline uint64_t tsc() {
    uint32_t lo, hi;
    __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

Rasterizer::~Rasterizer() {
    delete[] depth_;
    delete[] odepth_;
    delete[] own_color_;
    delete[] xmap_;
    delete[] sky_;
    delete[] draws_;
    delete[] tris_;
    if (gv_bo_) ov_gpu_bo_destroy(gv_handle_);
    else delete[] gv_;
    delete[] garr_;
    delete[] zr_buf_;
    delete[] gcount_;
    delete[] bins_;
    delete[] counts_;
    delete[] band_start_;
    for (int i = 0; i < OE_MAX_THREADS; i++) delete[] ts_[i].scratch;
    for (int i = 0; i < ntex_; i++) delete[] tex_[i].px;
    for (int i = 0; i < nsent_; i++) { delete[] sent_[i].bv; delete[] sent_[i].bf; }
    delete[] sent_;
    delete[] sidx_;
    delete[] sup_;
    delete[] scmd_;
    delete[] sdraw_;
    for (int i = 0; i < nsbo_; i++) { ov_gpu_bo_destroy(sbo_[i].handle); delete[] sbo_[i].fr; }
    if (smisc_h_) ov_gpu_bo_destroy(smisc_h_);
    if (stex_h_) ov_gpu_bo_destroy(stex_h_);
}

int Rasterizer::addTexture(int w, int h, uint32_t* px, bool with_alpha) {
    if (ntex_ >= OE_MAX_TEXTURES) { delete[] px; return OE_ERR_FULL; }
    Texture& t = tex_[ntex_];
    t.w = w;
    t.h = h;
    t.sh = 0;
    while ((1 << t.sh) < w) t.sh++;
    t.px = px;
    // Режим — по альфе: вся 255 — непрозрачная, только 0 и 255 — вырез,
    // иначе — полупрозрачная. Средний цвет — по видимым пикселям.
    bool holes = false, partial = false;
    uint64_t r = 0, g = 0, b = 0, n = 0;
    for (int i = 0; i < w * h; i++) {
        uint32_t a = with_alpha ? px[i] >> 24 : 255;
        if (!with_alpha) px[i] |= 0xFF000000u;
        if (a == 0) { holes = true; continue; }
        if (a < 255) partial = true;
        r += (px[i] >> 16) & 255; g += (px[i] >> 8) & 255; b += px[i] & 255; n++;
    }
    t.mode = partial ? TEX_BLEND : (holes ? TEX_CUTOUT : TEX_OPAQUE);
    if (!n) n = 1;
    t.avg = (uint32_t)(((r / n) << 16) | ((g / n) << 8) | (b / n));
    return ntex_++;
}

// percent — доля разрешения окна, в которой рисуется мир (100 — полное).
// Меньше 100 — внутренний буфер и увеличение ближайшим пикселем в конце
// полосы: так игра держит FPS на слабом процессоре (динамическое разрешение).
bool Rasterizer::setTarget(uint32_t* fb, int w, int h, int percent) {
    if (percent < 25) percent = 25;
    if (percent > 100) percent = 100;
    fb_ = fb;
    fbw_ = w;
    fbh_ = h;
    int iw = w * percent / 100, ih = h * percent / 100;
    if (iw < 1) iw = 1;
    if (ih < 1) ih = 1;
    // Буферы — сразу на всё окно, а не на текущий процент: динамическое
    // разрешение меняет его каждый кадр, и раньше каждый шаг вверх заново
    // выделял три буфера по несколько мегабайт. Освобождённые меньшие куски
    // оставались дырами, куча движка росла, и развёрнутая игра падала с
    // кодом 12 (нехватка памяти в cxxrt). Теперь память меняется только
    // вместе с размером окна, и сначала всё старое освобождается.
    const int full = w * h;
    if (full > cap_) {
        delete[] depth_;
        delete[] odepth_;
        delete[] own_color_;
        depth_ = odepth_ = nullptr;
        own_color_ = nullptr;
        cap_ = full;
        depth_ = new float[cap_];
        odepth_ = new float[cap_];
        own_color_ = new uint32_t[cap_];
    }
    if (percent < 100) {
        color_ = own_color_;
        if (w > xmap_cap_) {
            delete[] xmap_;
            xmap_cap_ = w;
            xmap_ = new int[xmap_cap_];
        }
        for (int x = 0; x < w; x++) xmap_[x] = x * iw / w;     // столбец окна -> столбец буфера
    } else {
        color_ = fb;
    }
    if (ih > sky_cap_) {
        delete[] sky_;
        sky_cap_ = ih;
        sky_ = new uint32_t[sky_cap_];
    }
    pct_ = percent;
    w_ = iw;
    h_ = ih;
    return fb_ && depth_ && color_;
}

static uint32_t lerp_rgb(uint32_t a, uint32_t b, int t, int n) {
    int ra = (a >> 16) & 255, ga = (a >> 8) & 255, ba = a & 255;
    int rb = (b >> 16) & 255, gb = (b >> 8) & 255, bb = b & 255;
    int r = ra + (rb - ra) * t / n, g = ga + (gb - ga) * t / n, bl = ba + (bb - ba) * t / n;
    return (uint32_t)((r << 16) | (g << 8) | bl);
}

void Rasterizer::begin(const Camera& cam) {
    if (s_avx2 < 0) {
        s_avx2 = simd_avx2() ? 1 : 0;
#ifdef OV_FORCE_SCALAR
        s_avx2 = 0;                                      // для сравнения на стенде
#endif
    }
    cam_ = cam;
    vp_ = cam.proj * cam.view;
    to_light_ = normalize(-cam.light.dir);
    ndraws_ = 0;
    max_nv_ = 0;
    in_frame_ = true;
    sframe_++;
    zr_want_ = false;
    static_on_ = staticPrepare();
    for (int y = 0; y < h_; y++) sky_[y] = lerp_rgb(cam.sky_top, cam.sky_bottom, y, h_ > 1 ? h_ - 1 : 1);
}

void Rasterizer::draw(const Mesh* mesh, const Mat4& model, int flags, float light) {
    if (!in_frame_ || !mesh || mesh->nf <= 0 || mesh->nv <= 0) return;
    if (ndraws_ >= draws_cap_) {
        int nc = draws_cap_ ? draws_cap_ * 2 : 256;
        Draw* nd = new Draw[nc];
        for (int i = 0; i < ndraws_; i++) nd[i] = draws_[i];
        delete[] draws_;
        draws_ = nd;
        draws_cap_ = nc;
    }
    Draw& d = draws_[ndraws_++];
    d.mesh = mesh;
    d.model = model;
    d.flags = flags;
    d.light = light;
    d.mvp = (flags & OE_DRAW_OVERLAY) ? cam_.overlay_proj * model : vp_ * model;
    if (mesh->nv > max_nv_) max_nv_ = mesh->nv;
}

// --------------------------------------------------------------- проходы
namespace {
struct Ctx { Rasterizer* r; };
void count_fn(void* c, int i, int t) { ((Ctx*)c)->r->countJob(i, t); }
void fill_fn(void* c, int i, int t)  { ((Ctx*)c)->r->fillJob(i, t); }
void band_fn(void* c, int i, int t)  { ((Ctx*)c)->r->bandJob(i, t); }
void geomw_fn(void* c, int i, int t) { ((Ctx*)c)->r->geometryJob(((Ctx*)c)->r->waveDraw0() + i, t); }
void gcount_fn(void* c, int i, int t) { ((Ctx*)c)->r->gpuCountJob(i, t); }
void gfill_fn(void* c, int i, int t)  { ((Ctx*)c)->r->gpuFillJob(i, t); }
void upscale_fn(void* c, int i, int t) { ((Ctx*)c)->r->upscaleJob(i, t); }
}

void Rasterizer::end() {
    if (!in_frame_) return;
    if (!fb_ || !depth_) { in_frame_ = false; return; }
    if (!tsc_per_ms_) tsc_per_ms_ = ov_tsc_per_ms();
    uint64_t t0 = tsc();
    frame_t0_ = t0;
    jobs_.reset_busy();
    gnf_ = 0;
    gmap_us_ = 0;
    // 0. Сетки в памяти GPU: небо и мир уходят на GPU первыми (без ожидания),
    // пока ядра считают остальное. Не вышло — они уже записаны обычными
    // вызовами (staticToCpu), поэтому кадр ещё открыт
    const bool sky_done = staticFrame() == 0;
    const int static_n = nsdraw_;
    in_frame_ = false;

    // Всё, что задачи будут писать, готовим здесь: им нельзя выделять память
    int nth = jobs_.threads();
    if (!tris_) { tris_ = new STri[kTriCap]; tris_cap_ = kTriCap; }
    for (int i = 0; i < nth; i++) {
        ThreadState& ts = ts_[i];
        if (ts.scratch_cap < max_nv_) {
            delete[] ts.scratch;
            ts.scratch_cap = max_nv_ + 1024;
            ts.scratch = new CV[ts.scratch_cap];
        }
        ts.cur = ts.end = 0;
        ts.submitted = ts.drawn = ts.dropped = 0;
    }
    tri_top_ = 0;
    nbands_ = (h_ + kBand - 1) / kBand;
    int want_parts = nth * 2;
    if (want_parts != nparts_ || nbands_ > bands_cap_) {
        delete[] counts_;
        delete[] band_start_;
        nparts_ = want_parts;
        bands_cap_ = nbands_;
        counts_ = new uint32_t[(size_t)nparts_ * (size_t)bands_cap_];
        band_start_ = new uint32_t[bands_cap_ + 1];
    }

    Ctx ctx = { this };
    // Пойдёт ли кадр на GPU: тогда геометрия режет треугольники ещё и по
    // защитной рамке (guardClip). Если GPU потом откажет, процессору эти
    // треугольники тоже годятся
    if (gpu_on_ && gpu_ok_ < 0) gpu_ok_ = ov_gpu_available() ? 1 : 0;
    const bool want_gpu = sky_done || (gpu_on_ && gpu_ok_ > 0);   // мир уже на GPU — и остальное туда же
    gx_ = want_gpu ? 16000.0f / (float)w_ - 1.0f : 0.0f;
    gy_ = want_gpu ? 16000.0f / (float)h_ - 1.0f : 0.0f;
    if (want_gpu && (gx_ < 1.0f || gy_ < 1.0f)) gx_ = gy_ = 1.0f;
    // 1. Геометрия. На GPU — волнами: ближние чанки уходят рисоваться, пока
    // ядра считают дальние (gpuFrameWaves). Если GPU откажет, геометрия к
    // этому моменту посчитана целиком, и кадр дорисует процессор
    if (want_gpu) {
        const int nd0 = ndraws_;
        if (gpuFrameWaves(sky_done) == 0) return;
        // GPU отказал посреди кадра: мир из буферов GPU — тоже процессору
        // (всё отправленное уже дождано, геометрия остального посчитана)
        if (sky_done && static_n) {
            in_frame_ = true;
            staticToCpu(0);
            in_frame_ = false;
            geometryWave(nd0, ndraws_);
        }
        svs_tris_ = svs_cmds_ = 0;
    } else {
        geometryWave(0, ndraws_);
    }
    uint32_t total = tri_top_ < tris_cap_ ? tri_top_ : tris_cap_;

    // 2. Раскладка по полосам: подсчёт, смещения, номера
    for (int i = 0; i < nparts_ * nbands_; i++) counts_[i] = 0;
    jobs_.run(nparts_, count_fn, &ctx);
    uint32_t run = 0;
    for (int b = 0; b < nbands_; b++) {
        band_start_[b] = run;
        for (int p = 0; p < nparts_; p++) {
            uint32_t c = counts_[p * nbands_ + b];
            counts_[p * nbands_ + b] = run;
            run += c;
        }
    }
    band_start_[nbands_] = run;
    if (run > bins_cap_) {
        delete[] bins_;
        bins_cap_ = run + run / 4 + 1024;
        bins_ = new uint32_t[bins_cap_];
    }
    jobs_.run(nparts_, fill_fn, &ctx);
    uint64_t t1 = tsc();

    // 3. Полосы
    jobs_.run(nbands_, band_fn, &ctx);
    uint64_t t2 = tsc();

    FrameStats& s = stats_;
    s.threads = nth;
    s.simd = s_avx2 > 0 ? 2 : 0;
    s.ms_gpu = s.ms_map = 0.0f;
    s.gt_mhz = 0;
    s.submitted = s.drawn = s.dropped = 0;
    for (int i = 0; i < nth; i++) {
        s.submitted += ts_[i].submitted;
        s.drawn += ts_[i].drawn;
        s.dropped += ts_[i].dropped;
    }
    float k = tsc_per_ms_ ? 1.0f / (float)tsc_per_ms_ : 0.0f;
    s.ms_geometry = (float)(t1 - t0) * k;
    s.ms_raster = (float)(t2 - t1) * k;
    s.ms_total = (float)(t2 - t0) * k;
    for (int i = 0; i < OE_MAX_THREADS; i++)
        s.thread_busy[i] = (i < nth && t2 > t0) ? (float)jobs_.busy(i) / (float)(t2 - t0) : 0.0f;
    staticStats();
}

// ------------------------------------------------------------ GPU
void Rasterizer::depthArea(int x0, int y0, int x1, int y1) {
    if (!in_frame_ || x1 <= x0 || y1 <= y0) return;
    if (zr_want_) {                                       // несколько — общий прямоугольник
        if (x0 > zr_x0_) x0 = zr_x0_;
        if (y0 > zr_y0_) y0 = zr_y0_;
        if (x1 < zr_x1_) x1 = zr_x1_;
        if (y1 < zr_y1_) y1 = zr_y1_;
    }
    zr_x0_ = x0; zr_y0_ = y0; zr_x1_ = x1; zr_y1_ = y1;
    zr_want_ = true;
}

// После кадра на GPU: прямоугольник z-буфера ядра в depth_ (oe_depth). GPU
// пишет глубину 0..1: мир (1/w) / 32, рука 0.5 + ..., очищенное небо ~2^-20;
// игре нужен 1/w, рука — «ближе всего» (1e30), небо — 0, как у процессора
void Rasterizer::gpuDepthRead() {
    if (zr_ok_ == 0 || !zr_want_ || !fbw_ || !fbh_) return;
    int x0 = zr_x0_ * w_ / fbw_, y0 = zr_y0_ * h_ / fbh_;
    int x1 = (zr_x1_ * w_ + fbw_ - 1) / fbw_ + 1, y1 = (zr_y1_ * h_ + fbh_ - 1) / fbh_ + 1;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > w_) x1 = w_;
    if (y1 > h_) y1 = h_;
    if (x1 <= x0 || y1 <= y0) return;
    const int rw = x1 - x0, rh = y1 - y0;
    if (rw * rh > zr_cap_) {
        delete[] zr_buf_;
        zr_cap_ = rw * rh;
        zr_buf_ = new float[zr_cap_];
    }
    ov_gpu_zread_t z;
    z.out = zr_buf_; z.pitch = (uint32_t)rw * 4;
    z.x = (uint16_t)x0; z.y = (uint16_t)y0; z.w = (uint16_t)rw; z.h = (uint16_t)rh;
    z.swz = 0; z.pad = 0; z.used = 0; z.arb = 0; z.tilectl = 0; z.pad2 = 0;
    const int r = ov_gpu_zread(&z);
    if (r != 0) {
        // -16 — GPU занят (другая программа): прямоугольник в этот раз старый;
        // иначе ядро не умеет — дальше снова вторым выходом шейдера
        if (r != -16) zr_ok_ = 0;
        return;
    }
    zr_ok_ = 1;
    for (int y = 0; y < rh; y++) {
        const float* src = zr_buf_ + (size_t)y * rw;
        float* dst = depth_ + (size_t)(y0 + y) * w_ + x0;
        for (int x = 0; x < rw; x++) {
            const float d = src[x];
            dst[x] = d < 2e-6f ? 0.0f : d < 0.5f ? d * 32.0f : 1e30f;
        }
    }
}

int Rasterizer::setGpu(int on) {
    gpu_on_ = on ? 1 : 0;
    if (gpu_on_ && zr_ok_ == 0) zr_ok_ = -1;
    if (gpu_on_ && vs_ok_ == 0) vs_ok_ = -1;              // и сетки в памяти GPU — попробовать снова
    if (gpu_on_ && gpu_ok_ == 0) gpu_ok_ = -1;            // снова включили — проверить ещё раз
    if (gpu_on_ && gpu_ok_ < 0) gpu_ok_ = ov_gpu_available() ? 1 : 0;
    return gpu_on_ && gpu_ok_ > 0;
}

// Массив текстур для GPU: все слои одного размера gl_ x gl_ (самая большая
// текстура, степень двойки). Меньшая повторяется внутри слоя целиком —
// тогда повтор с перспективой (UV > 1 на склеенных гранях) остаётся
// повтором, а u, v сжимаются в долю слоя (gsu_, gsv_)
bool Rasterizer::gpuTextures() {
    if (garr_ && gtex_n_ == ntex_) return true;
    int L = 1;
    for (int i = 0; i < ntex_; i++) {
        if (tex_[i].w > L) L = tex_[i].w;
        if (tex_[i].h > L) L = tex_[i].h;
    }
    if (L > 256 || ntex_ < 1) return false;               // столько памяти на слой не тратим
    uint64_t need = (uint64_t)L * L * ntex_ * 4;
    if (need + 1024 * 1024 > ov_heap_largest_free()) return false;
    delete[] garr_;
    garr_ = new uint32_t[(size_t)L * L * ntex_];
    for (int t = 0; t < ntex_; t++) {
        const Texture& tx = tex_[t];
        uint32_t* dst = garr_ + (size_t)t * L * L;
        for (int y = 0; y < L; y++)
            for (int x = 0; x < L; x++) dst[y * L + x] = tx.px[(y & (tx.h - 1)) * tx.w + (x & (tx.w - 1))];
        gsu_[t] = (float)tx.w / (float)L;
        gsv_[t] = (float)tx.h / (float)L;
    }
    gl_ = L;
    gtex_n_ = ntex_;
    return true;
}

// Буфер вершин для GPU. Лучше всего — буфер GPU (ov_gpu_bo_create) сразу
// на всю ёмкость кадра (kTriCap треугольников + небо, ~31 МБ): он вне кучи
// движка, не переезжает и не переполняется. Раньше буфер жил в куче и рос
// по максимуму кадра ×1.5; в полноэкранном режиме ему уже не хватало места
// рядом с буферами кадра, максимум не уменьшался — и GPU отключался до
// перезапуска игры (F3 показывал только AVX2, F6 не помогал). Ядро отказало
// (старое ядро, нет памяти) — куча, как раньше, но с забыванием максимума
bool Rasterizer::gpuVertexBuffer() {
    const uint32_t full = (tris_cap_ + 2) * 3;
    if (gv_bo_) return true;
    if (!gbo_tried_) {
        gbo_tried_ = true;
        ov_gpu_bo_t b;
        b.size = (uint64_t)full * sizeof(ov_gpu_vert_t);
        b.va = 0; b.handle = 0; b.pad = 0;
        if (ov_gpu_bo_create(&b) == 0 && b.va) {
            delete[] gv_;
            gv_ = (ov_gpu_vert_t*)(uintptr_t)b.va;     // страницы ядра, обнулены и на месте
            gv_cap_ = full;
            gv_bo_ = true;
            gv_handle_ = b.handle;
            return true;
        }
    }
    uint32_t want = (gprev_tris_ + gprev_tris_ / 2 + 16384 + 2) * 3;
    if (want > full) want = full;
    if (want <= gv_cap_) return true;
    // Освободить старый до проверки: его место тоже годится для нового
    delete[] gv_;
    gv_ = nullptr;
    gv_cap_ = 0;
    uint64_t room = ov_heap_largest_free();
    if (room < 2 * 1024 * 1024) return false;
    uint64_t fit = (room - 1024 * 1024) / sizeof(ov_gpu_vert_t);
    if (fit < want) want = (uint32_t)fit;                 // сколько есть: большой кадр уйдёт процессору, обычные — нет
    want -= want % 3;
    gv_ = new ov_gpu_vert_t[want];
    gv_cap_ = want;
    for (uint32_t i = 0; i < want; i += 64) gv_[i].pad = 0.0f;   // страницы должны быть на месте
    return true;
}

static inline int gpu_group(const STri& t, int mode) {
    int g = mode == TEX_CUTOUT ? 1 : mode == TEX_BLEND ? 2 : 0;
    return (t.valid & STRI_OVERLAY) ? g + 3 : g;
}

void Rasterizer::gpuCountJob(int part, int thread) {
    (void)thread;
    const uint32_t ra = grange_a_, rb = grange_b_;
    uint32_t a = ra + (uint32_t)((uint64_t)(rb - ra) * part / nparts_), b = ra + (uint32_t)((uint64_t)(rb - ra) * (part + 1) / nparts_);
    uint32_t* cnt = gcount_ + part * GC_N;
    for (int g = 0; g < GC_N; g++) cnt[g] = 0;
    for (uint32_t i = a; i < b; i++) {
        const STri& t = tris_[i];
        if (!t.valid) continue;
        const int g = gpu_group(t, tex_[t.tex].mode);
        if (gmask_ & (1u << g)) cnt[g]++;
    }
}

void Rasterizer::gpuFillJob(int part, int thread) {
    (void)thread;
    const uint32_t ra = grange_a_, rb = grange_b_;
    uint32_t a = ra + (uint32_t)((uint64_t)(rb - ra) * part / nparts_), b = ra + (uint32_t)((uint64_t)(rb - ra) * (part + 1) / nparts_);
    uint32_t pos[GC_N];
    for (int g = 0; g < GC_N; g++) pos[g] = gcount_[part * GC_N + g];   // номер внутри группы
    const float fs = gfs_, finv = gfinv_;
    for (uint32_t i = a; i < b; i++) {
        const STri& t = tris_[i];
        if (!t.valid) continue;
        const int g = gpu_group(t, tex_[t.tex].mode);
        if (!(gmask_ & (1u << g))) continue;
        uint32_t k = pos[g]++;
        if (g == GC_BLEND || g == GC_HAND_BLEND) k = gtotal_[g] - 1 - k;   // от дальних к ближним
        ov_gpu_vert_t* v = gv_ + (size_t)(gbase_[g] + k) * 3;
        const bool hand = (t.valid & STRI_OVERLAY) != 0;
        const float su = gsu_[t.tex], sv = gsv_[t.tex], layer = (float)t.tex;
        for (int j = 0; j < 3; j++) {
            const float iw = t.iw[j];
            v[j].x = t.x[j];
            v[j].y = t.y[j];
            // Глубина для GPU — в 0..1: мир 1/w / 32 (ближняя плоскость 0.08 —
            // до 0.39), рука 0.5 + 1/w / 64 — всегда перед миром и между своими
            // частями по своей глубине, без второй очистки z-буфера. Больше
            // единицы не даём: GPU может зажимать глубину в 0..1, и тогда рука
            // (раньше 1/w + 1000) и всё ближе блока слиплись бы в одно значение
            v[j].z = hand ? 0.5f + fmin(iw * (1.0f / 64.0f), 0.49f) : fmin(iw * (1.0f / 32.0f), 0.49f);
            v[j].w = 1.0f;
            v[j].uw = t.uw[j] * su;
            v[j].vw = t.vw[j] * sv;
            v[j].iw = iw;
            v[j].shade = t.s[j];
            v[j].layer = layer;
            v[j].fogw = finv > 0.0f ? (1.0f - fs * iw) * finv : 0.0f;   // туман * 1/w, туман = (w - fs) / длина
            v[j].zk = hand ? 0.0f : 1.0f;
            v[j].zb = hand ? 1e30f : 0.0f;
            v[j].sr = gsky_[0] + gsky_[3] * t.y[j];
            v[j].sg = gsky_[1] + gsky_[4] * t.y[j];
            v[j].sb = gsky_[2] + gsky_[5] * t.y[j];
            v[j].pad = 0.0f;
        }
    }
}

// Геометрия сеток [d0, d1) на всех потоках; недобранные хвосты блоков
// гасятся, и следующая волна берёт новые блоки — номера треугольников волн
// не перемешиваются
void Rasterizer::geometryWave(int d0, int d1) {
    if (d1 <= d0) return;
    Ctx ctx = { this };
    gdraw0_ = d0;
    jobs_.run(d1 - d0, geomw_fn, &ctx);
    const uint32_t top = tri_top_ < tris_cap_ ? tri_top_ : tris_cap_;
    for (int i = 0; i < jobs_.threads(); i++) {
        ThreadState& ts = ts_[i];
        for (uint32_t k = ts.cur; k < ts.end && k < top; k++) tris_[k].valid = 0;
        ts.cur = ts.end = 0;
    }
}

// Треугольники групп mask из [ra, rb) — в вершины GPU с позиции base (в
// треугольниках буфера). Ответ — сколько треугольников; ~0 — не влезли
uint32_t Rasterizer::gpuConvert(uint32_t ra, uint32_t rb, uint32_t mask, uint32_t base) {
    Ctx ctx = { this };
    grange_a_ = ra;
    grange_b_ = rb;
    gmask_ = mask;
    jobs_.run(nparts_, gcount_fn, &ctx);
    uint32_t run = base;
    for (int g = 0; g < GC_N; g++) {
        gbase_[g] = run;
        uint32_t sum = 0;
        for (int p = 0; p < nparts_; p++) {
            uint32_t c = gcount_[p * GC_N + g];
            gcount_[p * GC_N + g] = sum;
            sum += c;
        }
        gtotal_[g] = sum;
        run += sum;
    }
    if (run > gv_cap_ / 3) return ~0u;                     // буфер вершин мал — кадр процессору
    jobs_.run(nparts_, gfill_fn, &ctx);
    return run - base;
}

// Отправить части кадра на GPU без ожидания; метка — в fences
int Rasterizer::gpuSubmit(const ov_gpu_part_t* parts, int np) {
    if (np < 1) return 0;
    if (gnf_ >= (int)(sizeof gfence_ / sizeof gfence_[0])) return -2;
    ov_gpu_draw_t d;
    d.target = color_; d.verts = gv_; d.tex = garr_; d.zout = gpuZout(); d.parts = parts;
    d.target_pitch = (uint32_t)w_ * 4; d.zout_pitch = (uint32_t)w_ * 4;
    d.w = (uint16_t)w_; d.h = (uint16_t)h_; d.tw = (uint16_t)gl_; d.th = (uint16_t)gl_;
    d.layers = (uint16_t)ntex_; d.mode = 0;
    d.ntri = gv_cap_ / 3;                                  // весь буфер: его записи GGTT не меняются между волнами
    d.flags = OV_GPU_ASYNC; d.gpu_us = 0;
    d.nparts = (uint32_t)np; d.map_us = 0; d.gt_mhz = 0; d.fence = 0;
    int r = ov_gpu_draw(&d);
    if (r != 0) return r;
    gfence_[gnf_++] = d.fence;
    gmap_us_ += d.map_us;
    gmhz_ = (int)d.gt_mhz;
    return 0;
}

// Дождаться всего отправленного; сумма времени GPU по его меткам (мкс) или
// отрицательное — GPU завис
int64_t Rasterizer::gpuWaitAll() {
    int64_t sum = 0;
    int bad = 0;
    for (int i = 0; i < gnf_; i++) {
        int64_t r = ov_gpu_wait(gfence_[i], 2000);
        if (r < 0) bad = 1;
        else sum += r;
    }
    gnf_ = 0;
    return bad ? -1 : sum;
}

// Кадр на GPU волнами. Ненулевой ответ — рисовать процессором (GPU нет, он
// занят другой программой, буфер вершин мал, не хватило памяти, ошибка); к
// этому моменту геометрия посчитана целиком, отправленное на GPU — дождано
int Rasterizer::gpuFrameWaves(bool sky_done) {
    uint64_t t_geo = 0;
    uint64_t ta = tsc();
    gmhz_ = 0;
    bool ok = gpuTextures();
    if (ok && !gpuVertexBuffer()) ok = false;
    if (nparts_ * GC_N > gcount_cap_) {
        delete[] gcount_;
        gcount_cap_ = nparts_ * GC_N;
        gcount_ = new uint32_t[gcount_cap_];
    }
    // Туман и небо — как у процессорного пути
    gfs_ = cam_.fog_start;
    gfinv_ = cam_.fog_end > cam_.fog_start ? 1.0f / (cam_.fog_end - cam_.fog_start) : 0.0f;
    const float hk = h_ > 1 ? 1.0f / (float)(h_ - 1) : 1.0f;
    for (int c = 0; c < 3; c++) {
        int sh = 16 - c * 8;
        float ca = (float)((cam_.sky_top >> sh) & 255) / 255.0f, cb = (float)((cam_.sky_bottom >> sh) & 255) / 255.0f;
        gsky_[c] = ca;
        gsky_[3 + c] = (cb - ca) * hk;
    }
    if (ok) {
        // Прямоугольник на весь буфер, z = 0: им же очищается глубина (первая
        // волна) и рисуется небо (последний вызов, цвета неба в вершинах)
        const float W = (float)w_, H = (float)h_;
        const float xs[6] = { 0, W, W, 0, W, 0 }, ys[6] = { 0, 0, H, 0, H, H };
        for (int j = 0; j < 6; j++) {
            ov_gpu_vert_t& v = gv_[j];
            v.x = xs[j]; v.y = ys[j]; v.z = 0.0f; v.w = 1.0f;
            v.uw = v.vw = 0.0f; v.iw = 1.0f; v.shade = 1.0f; v.layer = 0.0f;
            v.fogw = 1.0f; v.zk = 0.0f; v.zb = 0.0f;
            v.sr = gsky_[0] + gsky_[3] * ys[j];
            v.sg = gsky_[1] + gsky_[4] * ys[j];
            v.sb = gsky_[2] + gsky_[5] * ys[j];
            v.pad = 0.0f;
        }
    }
    t_geo += tsc() - ta;

    // Волны: геометрия трети сеток (от ближних к дальним) — и сразу на GPU
    const int waves = ndraws_ >= 3 ? 3 : 1;
    uint32_t vcur = 2, done = 0;                           // занято в буфере вершин; отправлено из tris_
    const uint32_t world_solid = (1u << GC_OPAQUE) | (1u << GC_CUTOUT);
    for (int wv = 0; wv < waves; wv++) {
        ta = tsc();
        geometryWave(ndraws_ * wv / waves, ndraws_ * (wv + 1) / waves);
        const uint32_t top = tri_top_ < tris_cap_ ? tri_top_ : tris_cap_;
        if (ok) {
            uint32_t n = gpuConvert(done, top, world_solid, vcur);
            if (n == ~0u) ok = false;
            else {
                ov_gpu_part_t parts[3];
                int np = 0;
                // Первая волна сначала очищает глубину (без пиксельного
                // шейдера — дёшево); небо рисуется в конце, только где пусто
                if (wv == 0 && !sky_done) { parts[np].first = 0; parts[np].ntri = 2; parts[np].mode = OV_GPU_ZCLEAR; parts[np].pad = 0; np++; }
                if (gtotal_[GC_OPAQUE]) { parts[np].first = gbase_[GC_OPAQUE]; parts[np].ntri = gtotal_[GC_OPAQUE]; parts[np].mode = OV_GPU_OPAQUE; parts[np].pad = 0; np++; }
                if (gtotal_[GC_CUTOUT]) { parts[np].first = gbase_[GC_CUTOUT]; parts[np].ntri = gtotal_[GC_CUTOUT]; parts[np].mode = OV_GPU_CUTOUT; parts[np].pad = 0; np++; }
                int r = gpuSubmit(parts, np);
                if (r != 0) { ok = false; if (r != -16) gpu_ok_ = 0; }
                vcur += n;
                done = top;
            }
        }
        t_geo += tsc() - ta;
    }
    const uint32_t total = tri_top_ < tris_cap_ ? tri_top_ : tris_cap_;
    // Запомнить, сколько бывает (нужно, только если буфер в куче): максимум,
    // но медленно забывается — иначе один тяжёлый кадр навсегда требовал бы
    // буфер, которого куча уже не даст
    gprev_tris_ -= gprev_tris_ / 256;
    if (total > gprev_tris_) gprev_tris_ = total;

    // Последний вызов: небо — там, где мир ничего не нарисовал (глубина
    // осталась 0), дешёвым шейдером; потом полупрозрачное мира (после всего
    // непрозрачного и неба, от дальних к ближним) и рука
    ta = tsc();
    if (ok) {
        const uint32_t rest = (1u << GC_BLEND) | (1u << GC_HAND_OPAQUE) | (1u << GC_HAND_CUTOUT) | (1u << GC_HAND_BLEND);
        uint32_t n = gpuConvert(0, total, rest, vcur);
        if (n == ~0u) ok = false;
        else {
            static const uint32_t mode_of[GC_N] = { OV_GPU_OPAQUE, OV_GPU_CUTOUT, OV_GPU_BLEND,
                                                    OV_GPU_OPAQUE, OV_GPU_CUTOUT, OV_GPU_BLEND };
            ov_gpu_part_t parts[5];
            int np = 0;
            if (!sky_done) { parts[np].first = 0; parts[np].ntri = 2; parts[np].mode = OV_GPU_SKYLAST; parts[np].pad = 0; np++; }
            for (int g = GC_BLEND; g < GC_N; g++) {
                if (!gtotal_[g]) continue;
                parts[np].first = gbase_[g]; parts[np].ntri = gtotal_[g]; parts[np].mode = mode_of[g]; parts[np].pad = 0;
                np++;
            }
            int r = gpuSubmit(parts, np);
            if (r != 0) { ok = false; if (r != -16) gpu_ok_ = 0; }
        }
    }
    t_geo += tsc() - ta;

    // Ждём GPU (процессор уже всё отдал); его время — по его меткам
    uint64_t tw = tsc();
    int64_t gpu_us = gpuWaitAll();
    if (gpu_us < 0) { gpu_ok_ = 0; ok = false; }
    if (!ok) return -1;
    gpuDepthRead();
    if (pct_ < 100) {
        Ctx ctx = { this };
        jobs_.run(nbands_, upscale_fn, &ctx);
    }
    uint64_t t2 = tsc();

    FrameStats& s = stats_;
    int nth = jobs_.threads();
    s.threads = nth;
    s.simd = 3;
    s.ms_gpu = (float)gpu_us * 0.001f;
    s.ms_map = (float)gmap_us_ * 0.001f;
    s.gt_mhz = gmhz_;
    s.submitted = s.drawn = s.dropped = 0;
    for (int i = 0; i < nth; i++) {
        s.submitted += ts_[i].submitted;
        s.drawn += ts_[i].drawn;
        s.dropped += ts_[i].dropped;
    }
    float k = tsc_per_ms_ ? 1.0f / (float)tsc_per_ms_ : 0.0f;
    s.ms_geometry = (float)t_geo * k;                      // процессор: геометрия, вершины GPU, отправка
    s.ms_raster = (float)(t2 - tw) * k;                    // сколько ещё ждали GPU после этого
    s.ms_total = (float)(t2 - frame_t0_) * k;
    for (int i = 0; i < OE_MAX_THREADS; i++)
        s.thread_busy[i] = (i < nth && t2 > frame_t0_) ? (float)jobs_.busy(i) / (float)(t2 - frame_t0_) : 0.0f;
    staticStats();
    return 0;
}

// ------------------------------------------------------------ 1. геометрия
void Rasterizer::geometryJob(int di, int thread) {
    const Draw& d = draws_[di];
    const Mesh& m = *d.mesh;
    ThreadState& ts = ts_[thread];
    CV* cv = ts.scratch;
    ts.tri_flags = (d.flags & OE_DRAW_OVERLAY) ? (uint16_t)(1 | STRI_OVERLAY) : (uint16_t)1;
    const float dl = cam_.daylight;
    if (d.light >= 0.0f) {
        for (int i = 0; i < m.nv; i++) {
            cv[i].p = d.mvp * Vec4(m.v[i].pos, 1.0f);
            cv[i].uv = m.v[i].uv;
            cv[i].s = m.v[i].shade * d.light;
        }
    } else {
        for (int i = 0; i < m.nv; i++) {
            cv[i].p = d.mvp * Vec4(m.v[i].pos, 1.0f);
            cv[i].uv = m.v[i].uv;
            float s = m.v[i].shade * dl, g = m.v[i].glow;
            cv[i].s = s > g ? s : g;
        }
    }
    const float amb = cam_.light.ambient;
    const bool lit = amb < 1.0f;
    for (int i = 0; i < m.nf; i++) {
        const Face& f = m.f[i];
        ts.submitted++;
        float k = 1.0f;
        if (lit) {
            Vec3 n = normalize(d.model.rotate(f.normal));
            float lam = dot(n, to_light_);
            if (lam < 0.0f) lam = 0.0f;
            k = amb + (1.0f - amb) * lam;
        }
        CV a = cv[f.a], b = cv[f.b], c = cv[f.c];
        a.s *= k; b.s *= k; c.s *= k;
        clipAndEmit(ts, a, b, c, f.tex < ntex_ ? f.tex : 0);
    }
}

// Отсечение по ближней плоскости (z >= -w в пространстве отсечения). Без него
// вершина за камерой даёт w <= 0, и деление выворачивает треугольник на весь
// экран. Остальные плоскости не нужны: экран и так обрезает растеризатор.
void Rasterizer::clipAndEmit(ThreadState& ts, const CV& a, const CV& b, const CV& c, int tex) {
    const CV* in[3] = { &a, &b, &c };
    float d[3];
    int inside = 0;
    for (int i = 0; i < 3; i++) {
        d[i] = in[i]->p.z + in[i]->p.w;
        if (d[i] >= 0.0f) inside++;
    }
    if (inside == 0) return;
    // Целиком за левым, правым, верхним или нижним краем — дальше не нужен
    if ((a.p.x > a.p.w && b.p.x > b.p.w && c.p.x > c.p.w) ||
        (a.p.x < -a.p.w && b.p.x < -b.p.w && c.p.x < -c.p.w) ||
        (a.p.y > a.p.w && b.p.y > b.p.w && c.p.y > c.p.w) ||
        (a.p.y < -a.p.w && b.p.y < -b.p.w && c.p.y < -c.p.w)) return;
    if (inside == 3 && !guardNeeded(a, b, c)) { emit(ts, a, b, c, tex); return; }

    CV out[12];
    int n = 0;
    if (inside == 3) {
        out[0] = a; out[1] = b; out[2] = c;
        n = 3;
    } else {
        for (int i = 0; i < 3; i++) {
            int j = (i + 1) % 3;
            const CV& p = *in[i];
            const CV& q = *in[j];
            if (d[i] >= 0.0f) out[n++] = p;
            if ((d[i] >= 0.0f) != (d[j] >= 0.0f)) out[n++] = lerpCV(p, q, d[i] / (d[i] - d[j]));
        }
    }
    if (gx_ > 0.0f) n = guardClip(out, n);
    for (int i = 1; i + 1 < n; i++) emit(ts, out[0], out[i], out[i + 1], tex);
}

// Защитная рамка для GPU: растеризатор Intel переводит экранные координаты в
// фиксированную точку, и вершина за сотни тысяч пикселей от экрана (так
// бывает у большой грани пола, уходящей вбок мимо камеры: точка на ближней
// плоскости после деления на w) разваливает треугольник — текстура тянется
// или пропадает. Процессорному растеризатору это всё равно (рёбра в double),
// поэтому рамка включается только для кадров GPU: |x| <= gx·w, |y| <= gy·w в
// пространстве отсечения — это ±8000 пикселей вокруг экрана
Rasterizer::CV Rasterizer::lerpCV(const CV& p, const CV& q, float k) {
    CV m;
    m.p = p.p + (q.p - p.p) * k;
    m.uv = p.uv + (q.uv - p.uv) * k;
    m.s = p.s + (q.s - p.s) * k;
    return m;
}

static inline float guard_d(const Vec4& p, int plane, float gx, float gy) {
    switch (plane) {
        case 0:  return gx * p.w - p.x;
        case 1:  return gx * p.w + p.x;
        case 2:  return gy * p.w - p.y;
        default: return gy * p.w + p.y;
    }
}

bool Rasterizer::guardNeeded(const CV& a, const CV& b, const CV& c) const {
    if (gx_ <= 0.0f) return false;
    for (int k = 0; k < 4; k++)
        if (guard_d(a.p, k, gx_, gy_) < 0.0f || guard_d(b.p, k, gx_, gy_) < 0.0f || guard_d(c.p, k, gx_, gy_) < 0.0f)
            return true;
    return false;
}

// Многоугольник v[0..n) — по четырём плоскостям рамки (Сазерленд — Ходжман);
// результат на месте, не больше 12 вершин. Ответ — сколько вершин осталось
int Rasterizer::guardClip(CV* v, int n) const {
    CV tmp[12];
    CV* src = v;
    CV* dst = tmp;
    for (int k = 0; k < 4 && n >= 3; k++) {
        int m = 0;
        for (int i = 0; i < n; i++) {
            const CV& p = src[i];
            const CV& q = src[(i + 1) % n];
            float dp = guard_d(p.p, k, gx_, gy_), dq = guard_d(q.p, k, gx_, gy_);
            if (dp >= 0.0f && m < 12) dst[m++] = p;
            if ((dp >= 0.0f) != (dq >= 0.0f) && m < 12) dst[m++] = lerpCV(p, q, dp / (dp - dq));
        }
        n = m;
        CV* t = src; src = dst; dst = t;
    }
    if (src != v) for (int i = 0; i < n; i++) v[i] = src[i];
    return n >= 3 ? n : 0;
}

// 1/n для кусков строки: деление в цикле стоило заметную долю кадра
static const float kRecip[17] = { 0.0f, 1.0f, 1.0f / 2, 1.0f / 3, 1.0f / 4, 1.0f / 5, 1.0f / 6, 1.0f / 7, 1.0f / 8,
                                  1.0f / 9, 1.0f / 10, 1.0f / 11, 1.0f / 12, 1.0f / 13, 1.0f / 14, 1.0f / 15, 1.0f / 16 };

// Тексель * яркость (S в 1/65536), затем туман к цвету неба (F в 1/65536 доли)
static inline uint32_t shade_fog(uint32_t c, int32_t S, int32_t F, int sr, int sg, int sb) {
    int s8 = S >> 8;
    if (s8 > 256) s8 = 256; else if (s8 < 0) s8 = 0;
    int r = (int)((((c >> 16) & 255) * (uint32_t)s8) >> 8);
    int g = (int)((((c >> 8) & 255) * (uint32_t)s8) >> 8);
    int b = (int)(((c & 255) * (uint32_t)s8) >> 8);
    int f = F >> 8;
    if (f > 0) {
        if (f > 256) f = 256;
        r += ((sr - r) * f) >> 8;
        g += ((sg - g) * f) >> 8;
        b += ((sb - b) * f) >> 8;
    }
    return ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

// Один пиксель после прошедшей проверки z. Вырез — дырки не пишут ничего;
// смешивание — z не пишется (за стеклом видно то, что нарисовано позже),
// кроме совсем непрозрачных текселей вроде рамки стекла
template <int MODE>
static inline void put_pixel(uint32_t& dst, float& zdst, float z, uint32_t c, int32_t S, int32_t F, int sr, int sg, int sb) {
    if (MODE == TEX_OPAQUE) {
        zdst = z;
        dst = shade_fog(c, S, F, sr, sg, sb);
    } else if (MODE == TEX_CUTOUT) {
        if (c < 0x80000000u) return;
        zdst = z;
        dst = shade_fog(c, S, F, sr, sg, sb);
    } else {
        uint32_t a = c >> 24;
        if (!a) return;
        uint32_t s = shade_fog(c, S, F, sr, sg, sb);
        if (a == 255) { zdst = z; dst = s; return; }
        uint32_t d = dst;
        uint32_t rb = ((d & 0xFF00FF) * (255 - a) + (s & 0xFF00FF) * a) >> 8;
        uint32_t g = ((d & 0x00FF00) * (255 - a) + (s & 0x00FF00) * a) >> 8;
        dst = (rb & 0xFF00FF) | (g & 0x00FF00);
    }
}

static inline float edgef(float ax, float ay, float bx, float by, float px, float py) {
    return (bx - ax) * (py - ay) - (by - ay) * (px - ax);
}

void Rasterizer::emit(ThreadState& ts, const CV& ca, const CV& cb, const CV& cc, int tex) {
    const CV* src[3] = { &ca, &cb, &cc };
    float x[3], y[3], iw[3];
    for (int i = 0; i < 3; i++) {
        iw[i] = 1.0f / src[i]->p.w;
        x[i] = (src[i]->p.x * iw[i] * 0.5f + 0.5f) * (float)w_;
        y[i] = (0.5f - src[i]->p.y * iw[i] * 0.5f) * (float)h_;   // экранная Y — вниз
    }
    // Лицевая грань (против часовой в модели) на экране с Y вниз идёт по
    // часовой — её площадь отрицательна. Положительная — задняя, её не видно.
    float area = edgef(x[0], y[0], x[1], y[1], x[2], y[2]);
    if (area >= 0.0f) return;
    float fy0 = fmin(y[0], fmin(y[1], y[2])), fy1 = fmax(y[0], fmax(y[1], y[2]));
    float fx0 = fmin(x[0], fmin(x[1], x[2])), fx1 = fmax(x[0], fmax(x[1], x[2]));
    if (fx1 < 0.0f || fx0 >= (float)w_ || fy1 < 0.0f || fy0 >= (float)h_) return;
    int y0 = (int)fy0, y1 = (int)fy1 + 1;
    if (y0 < 0) y0 = 0;
    if (y1 > h_) y1 = h_;
    if (y0 >= y1) return;

    if (ts.cur >= ts.end) {
        uint32_t base = __atomic_fetch_add(&tri_top_, kBlock, __ATOMIC_RELAXED);
        if (base >= tris_cap_) { ts.dropped++; return; }
        ts.cur = base;
        ts.end = base + kBlock < tris_cap_ ? base + kBlock : tris_cap_;
    }
    STri& t = tris_[ts.cur++];
    static const int order[3] = { 0, 2, 1 };               // обход становится положительным
    for (int k = 0; k < 3; k++) {
        int i = order[k];
        t.x[k] = x[i];
        t.y[k] = y[i];
        t.iw[k] = iw[i];
        t.uw[k] = src[i]->uv.x * iw[i];
        t.vw[k] = src[i]->uv.y * iw[i];
        t.s[k] = src[i]->s;
    }
    t.tex = (uint16_t)tex;
    t.y0 = (int16_t)y0;
    t.y1 = (int16_t)y1;
    t.valid = ts.tri_flags;
    ts.drawn++;
}

// ------------------------------------------------------------ 2. раскладка
void Rasterizer::countJob(int part, int thread) {
    (void)thread;
    uint32_t total = tri_top_ < tris_cap_ ? tri_top_ : tris_cap_;
    uint32_t a = (uint32_t)((uint64_t)total * part / nparts_), b = (uint32_t)((uint64_t)total * (part + 1) / nparts_);
    uint32_t* cnt = counts_ + part * nbands_;
    for (uint32_t i = a; i < b; i++) {
        const STri& t = tris_[i];
        if (!t.valid) continue;
        int b0 = t.y0 / kBand, b1 = (t.y1 - 1) / kBand;
        for (int k = b0; k <= b1; k++) cnt[k]++;
    }
}

void Rasterizer::fillJob(int part, int thread) {
    (void)thread;
    uint32_t total = tri_top_ < tris_cap_ ? tri_top_ : tris_cap_;
    uint32_t a = (uint32_t)((uint64_t)total * part / nparts_), b = (uint32_t)((uint64_t)total * (part + 1) / nparts_);
    uint32_t* off = counts_ + part * nbands_;
    for (uint32_t i = a; i < b; i++) {
        const STri& t = tris_[i];
        if (!t.valid) continue;
        int b0 = t.y0 / kBand, b1 = (t.y1 - 1) / kBand;
        for (int k = b0; k <= b1; k++) bins_[off[k]++] = i;
    }
}

// ------------------------------------------------------------ 3. полосы
void Rasterizer::bandJob(int band, int thread) {
    (void)thread;
    int by0 = band * kBand, by1 = by0 + kBand;
    if (by1 > h_) by1 = h_;
    for (int y = by0; y < by1; y++) {
        uint32_t c = sky_[y];
        uint32_t* row = color_ + y * w_;
        float* z = depth_ + y * w_;
        for (int x = 0; x < w_; x++) { row[x] = c; z[x] = 0.0f; }   // в z-буфере 1/w: 0 — бесконечность
    }
    const uint32_t k0 = band_start_[band], k1 = band_start_[band + 1];
    bool any_overlay = false;
    for (uint32_t k = k0; k < k1 && !any_overlay; k++) any_overlay = (tris_[bins_[k]].valid & STRI_OVERLAY) != 0;
    rasterList(k0, k1, by0, by1, false, depth_);
    if (any_overlay) {
        // Рука поверх всего: у неё свой z (мир её уже не закроет), а в мировой
        // z, где она легла, пишем «ближе всего» — так рамка блока и прочее,
        // что игра сверяет с oe_depth, прячется и за руку. Обнулять мировой z
        // нельзя: по нему же рамка прячется за блоками на этих строках
        for (int y = by0; y < by1; y++) {
            float* z = odepth_ + y * w_;
            for (int x = 0; x < w_; x++) z[x] = 0.0f;
        }
        rasterList(k0, k1, by0, by1, true, odepth_);
        for (int y = by0; y < by1; y++) {
            const float* o = odepth_ + y * w_;
            float* z = depth_ + y * w_;
            for (int x = 0; x < w_; x++) if (o[x] > 0.0f) z[x] = 1e30f;
        }
    }

    if (pct_ < 100) upscaleBand(band);
}

// Внутренний буфер меньше окна: строки окна, которые берут цвет из строк
// полосы band, — [ceil(by0*H/h), ceil(by1*H/h)), ближайшим пикселем
void Rasterizer::upscaleBand(int band) {
    int by0 = band * kBand, by1 = by0 + kBand;
    if (by1 > h_) by1 = h_;
    int fy0 = (by0 * fbh_ + h_ - 1) / h_, fy1 = (by1 * fbh_ + h_ - 1) / h_;
    if (fy1 > fbh_) fy1 = fbh_;
    for (int fy = fy0; fy < fy1; fy++) {
        const uint32_t* src = color_ + (fy * h_ / fbh_) * w_;
        uint32_t* dst = fb_ + fy * fbw_;
        for (int x = 0; x < fbw_; x++) dst[x] = src[xmap_[x]];
    }
}

void Rasterizer::upscaleJob(int band, int thread) { (void)thread; upscaleBand(band); }

// Треугольники полосы одного слоя (мир или рука). Сначала всё, что пишет z
// (непрозрачное и с вырезами), потом полупрозрачное поверх — в обратном
// порядке: игра отдаёт сетки от ближних к дальним, а смешивать нужно от
// дальних к ближним
void Rasterizer::rasterList(uint32_t k0, uint32_t k1, int by0, int by1, bool overlay, float* zbuf) {
    const uint16_t want = overlay ? STRI_OVERLAY : 0;
    bool any_blend = false;
    for (uint32_t k = k0; k < k1; k++) {
        const STri& t = tris_[bins_[k]];
        if ((t.valid & STRI_OVERLAY) != want) continue;
        switch (tex_[t.tex].mode) {
            case TEX_OPAQUE: rasterBand<TEX_OPAQUE>(t, by0, by1, zbuf); break;
            case TEX_CUTOUT: rasterBand<TEX_CUTOUT>(t, by0, by1, zbuf); break;
            default: any_blend = true; break;
        }
    }
    if (any_blend)
        for (uint32_t k = k1; k-- > k0;) {
            const STri& t = tris_[bins_[k]];
            if ((t.valid & STRI_OVERLAY) == want && tex_[t.tex].mode == TEX_BLEND) rasterBand<TEX_BLEND>(t, by0, by1, zbuf);
        }
}

template <int MODE>
void Rasterizer::rasterBand(const STri& t, int by0, int by1, float* zbuf) {
    int y0 = t.y0 > by0 ? t.y0 : by0, y1 = t.y1 < by1 ? t.y1 : by1;
    if (y0 >= y1) return;
    float fx0 = fmin(t.x[0], fmin(t.x[1], t.x[2])), fx1 = fmax(t.x[0], fmax(t.x[1], t.x[2]));
    int bx0 = (int)fx0, bx1 = (int)fx1 + 1;
    if (bx0 < 0) bx0 = 0;
    if (bx1 > w_) bx1 = w_;
    if (bx0 >= bx1) return;

    float area = edgef(t.x[0], t.y[0], t.x[1], t.y[1], t.x[2], t.y[2]);
    if (area <= 0.0f) return;
    const float ia = 1.0f / area;

    // Рёберные функции: e_i = вес вершины i * area; шаг по x — a_i, по y — b_i
    const float a[3] = { t.y[1] - t.y[2], t.y[2] - t.y[0], t.y[0] - t.y[1] };
    const float b[3] = { t.x[2] - t.x[1], t.x[0] - t.x[2], t.x[1] - t.x[0] };
    const float px = (float)bx0 + 0.5f, py = (float)y0 + 0.5f;
    // Обратные шаги рёбер: концы отрезка строки — умножением, а не делением
    // Концы отрезков строк — в double: рёберная функция крупного треугольника
    // доходит до 1e5 пикс², и во float её шаг по строкам копил ошибку до
    // сотых пикселя. На ребре, где сходятся грани разной длины (склеенные
    // greedy-прямоугольники), это давало сквозную щель в пиксель — небо
    // сквозь блоки
    double inva[3], erd[3];
    for (int k = 0; k < 3; k++) inva[k] = a[k] != 0.0f ? 1.0 / (double)a[k] : 0.0;
    float er[3] = { edgef(t.x[1], t.y[1], t.x[2], t.y[2], px, py),
                    edgef(t.x[2], t.y[2], t.x[0], t.y[0], px, py),
                    edgef(t.x[0], t.y[0], t.x[1], t.y[1], px, py) };
    for (int k = 0; k < 3; k++) {
        const int i = (k + 1) % 3, j = (k + 2) % 3;          // ребро напротив вершины k
        erd[k] = ((double)t.x[j] - t.x[i]) * ((double)py - t.y[i]) - ((double)t.y[j] - t.y[i]) * ((double)px - t.x[i]);
    }

    // Градиенты атрибутов по экрану и значение в (px, py)
    struct Grad { float v, dx, dy; };
    auto grad = [&](const float q[3]) {
        Grad g;
        g.dx = (a[0] * q[0] + a[1] * q[1] + a[2] * q[2]) * ia;
        g.dy = (b[0] * q[0] + b[1] * q[1] + b[2] * q[2]) * ia;
        g.v  = (er[0] * q[0] + er[1] * q[1] + er[2] * q[2]) * ia;
        return g;
    };
    Grad giw = grad(t.iw), guw = grad(t.uw), gvw = grad(t.vw), gs = grad(t.s);

    const Texture& tx = tex_[t.tex];
    const int tmx = tx.w - 1, tmy = tx.h - 1, tsh = tx.sh;
    const float ftw = (float)tx.w * 65536.0f, fth = (float)tx.h * 65536.0f;
    const uint32_t* tp = tx.px;
    const float fs = cam_.fog_start;
    const float finv = cam_.fog_end > cam_.fog_start ? 256.0f / (cam_.fog_end - cam_.fog_start) : 0.0f;
    const bool fog_on = finv > 0.0f;

    // Дальний (или стоящий лицом к камере) треугольник: w по нему почти не
    // меняется, и перспективная поправка незаметна. Тогда u, v и туман
    // линейны по всему треугольнику — ни одного деления на строку. Таких
    // треугольников большинство, а строки у них короткие.
    // Ошибка аффинной выборки растёт с числом текселей на треугольнике: на
    // склеенной грани текстура повторяется до 16 раз, и те же 8 % разброса w
    // сдвинули бы её на несколько текселей. Поэтому порог — по размаху w,
    // умноженному на размах текстуры в текселях: не больше полутекселя.
    float iwmin = fmin(t.iw[0], fmin(t.iw[1], t.iw[2])), iwmax = fmax(t.iw[0], fmax(t.iw[1], t.iw[2]));
    bool affine = false;
    if (iwmax < iwmin * 1.08f) {
        float span = 0.0f;
        for (int k = 0; k < 3; k++) {
            float wk = 1.0f / t.iw[k];
            float du = (t.uw[k] * wk - t.uw[0] / t.iw[0]) * (float)tx.w, dv = (t.vw[k] * wk - t.vw[0] / t.iw[0]) * (float)tx.h;
            span = fmax(span, fmax(du < 0 ? -du : du, dv < 0 ? -dv : dv));
        }
        affine = (iwmax - iwmin) * span < 0.5f * iwmin;
    }
    Grad gu = {}, gv = {}, gf = {};
    if (affine) {
        float uq[3], vq[3], fq[3];
        for (int k = 0; k < 3; k++) {
            float wk = 1.0f / t.iw[k];
            uq[k] = t.uw[k] * wk * ftw;
            vq[k] = t.vw[k] * wk * fth;
            fq[k] = fog_on ? (wk - fs) * finv * 256.0f : 0.0f;
        }
        gu = grad(uq); gv = grad(vq); gf = grad(fq);
    }

    if (MODE != TEX_BLEND && s_avx2 > 0) {
        TriBand tb;
        tb.y0 = y0; tb.y1 = y1; tb.bx0 = bx0; tb.bx1 = bx1; tb.w = w_;
        for (int k = 0; k < 3; k++) { tb.a[k] = a[k]; tb.erd[k] = erd[k]; tb.inva[k] = inva[k]; tb.b[k] = (double)b[k]; }
        tb.iw = giw.v; tb.iw_dx = giw.dx; tb.iw_dy = giw.dy;
        tb.uw = guw.v; tb.uw_dx = guw.dx; tb.uw_dy = guw.dy;
        tb.vw = gvw.v; tb.vw_dx = gvw.dx; tb.vw_dy = gvw.dy;
        tb.s = gs.v; tb.s_dx = gs.dx; tb.s_dy = gs.dy;
        tb.affine = affine;
        tb.u = gu.v; tb.u_dx = gu.dx; tb.u_dy = gu.dy;
        tb.v = gv.v; tb.v_dx = gv.dx; tb.v_dy = gv.dy;
        tb.f = gf.v; tb.f_dx = gf.dx; tb.f_dy = gf.dy;
        tb.ftw = ftw; tb.fth = fth; tb.fs = fs; tb.finv = finv; tb.fog = fog_on;
        tb.color = color_; tb.zbuf = zbuf; tb.sky = sky_; tb.tp = tp;
        tb.tmx = tmx; tb.tmy = tmy; tb.tsh = tsh;
        if (MODE == TEX_OPAQUE) tri_avx2_opaque(tb); else tri_avx2_cutout(tb);
        return;
    }

    for (int y = y0; y < y1; y++) {
        // Отрезок строки: для каждого ребра — с какого x функция >= 0 (a > 0)
        // или до какого (a < 0)
        float xs = (float)bx0, xe = (float)bx1;
        bool empty = false;
        for (int k = 0; k < 3; k++) {
            double e = erd[k];
            float ak = a[k];
            if (ak > 0.0f) { float x = (float)((double)bx0 - e * inva[k]) - 2e-3f; if (x > xs) xs = x; }   // запас: без щелей на общих рёбрах
            else if (ak < 0.0f) { float x = (float)((double)bx0 - e * inva[k]) + 2e-3f; if (x + 1.0f < xe) xe = x + 1.0f; }
            else if (e < 0.0f) { empty = true; break; }
        }
        int ix0 = 0, ix1 = 0;
        if (!empty) {
            ix0 = (int)xs;
            if ((float)ix0 < xs) ix0++;                    // первый центр пикселя внутри
            ix1 = (int)xe;
            if (ix0 < bx0) ix0 = bx0;
            if (ix1 > bx1) ix1 = bx1;
        }
        if (ix0 < ix1) {
            float off = (float)(ix0 - bx0);
            float iw = giw.v + giw.dx * off, uw = guw.v + guw.dx * off, vw = gvw.v + gvw.dx * off;
            float sh = gs.v + gs.dx * off;
            uint32_t* frow = color_ + y * w_;
            float* zrow = zbuf + y * w_;
            const uint32_t sky = sky_[y];
            const int sr = (sky >> 16) & 255, sg = (sky >> 8) & 255, sb = sky & 255;

            if (affine) {
                // u/v — 16.16 по модулю 2^32: важны только младшие биты (wrap
                // текстуры), а перенос у беззнаковых определён, в отличие от int
                uint32_t U = (uint32_t)(int32_t)(gu.v + gu.dx * off), V = (uint32_t)(int32_t)(gv.v + gv.dx * off);
                uint32_t dU = (uint32_t)(int32_t)gu.dx, dV = (uint32_t)(int32_t)gv.dx;
                int32_t F = (int32_t)(gf.v + gf.dx * off), dF = (int32_t)gf.dx;
                int32_t S = (int32_t)(sh * 65536.0f), dS = (int32_t)(gs.dx * 65536.0f);
                float z = iw;
                const float dz = giw.dx;
                if (MODE != TEX_BLEND && s_avx2 > 0 && ix1 - ix0 >= kSpanMin) {
                    Span sp = { frow, zrow, tp, ix0, ix1 - ix0, z, dz, U, dU, V, dV, F, dF, S, dS, tmx, tmy, tsh, sr, sg, sb };
                    if (MODE == TEX_OPAQUE) span_avx2_opaque(sp); else span_avx2_cutout(sp);
                } else
                for (int x = ix0; x < ix1; x++) {
                    if (z > zrow[x]) put_pixel<MODE>(frow[x], zrow[x], z, tp[(((V >> 16) & tmy) << tsh) + ((U >> 16) & tmx)], S, F, sr, sg, sb);
                    z += dz;
                    U += dU; V += dV; F += dF; S += dS;
                }
                ix0 = ix1;                                 // перспективный цикл ниже не нужен
            }
            float w0 = 1.0f / iw;
            int x = ix0;
            while (x < ix1) {
                int n = ix1 - x;
                if (n > 16) n = 16;
                // Концы куска: здесь честная перспектива
                float iw1 = iw + giw.dx * (float)n;
                float w1 = 1.0f / iw1;
                float u0 = uw * w0, v0 = vw * w0;
                float u1 = (uw + guw.dx * (float)n) * w1, v1 = (vw + gvw.dx * (float)n) * w1;
                const float rn = kRecip[n];
                uint32_t U = (uint32_t)(int32_t)(u0 * ftw), V = (uint32_t)(int32_t)(v0 * fth);
                uint32_t dU = (uint32_t)(int32_t)((u1 - u0) * ftw * rn), dV = (uint32_t)(int32_t)((v1 - v0) * fth * rn);
                // Туман и яркость — тоже линейно по куску, в 1/256
                int32_t F = 0, dF = 0;
                if (fog_on) {
                    float f0 = (w0 - fs) * finv, f1 = (w1 - fs) * finv;
                    F = (int32_t)(f0 * 256.0f);
                    dF = (int32_t)((f1 - f0) * 256.0f * rn);
                }
                int32_t S = (int32_t)(sh * 65536.0f), dS = (int32_t)(gs.dx * 65536.0f);
                float z = iw;
                const float dz = giw.dx;
                if (MODE != TEX_BLEND && s_avx2 > 0 && n >= kSpanMin) {
                    Span sp = { frow, zrow, tp, x, n, z, dz, U, dU, V, dV, F, dF, S, dS, tmx, tmy, tsh, sr, sg, sb };
                    if (MODE == TEX_OPAQUE) span_avx2_opaque(sp); else span_avx2_cutout(sp);
                    x += n;
                } else
                for (int i = 0; i < n; i++, x++) {
                    if (z > zrow[x]) put_pixel<MODE>(frow[x], zrow[x], z, tp[(((V >> 16) & tmy) << tsh) + ((U >> 16) & tmx)], S, F, sr, sg, sb);
                    z += dz;
                    U += dU; V += dV; F += dF; S += dS;
                }
                iw = iw1;
                uw += guw.dx * (float)n;
                vw += gvw.dx * (float)n;
                sh += gs.dx * (float)n;
                w0 = w1;
            }
        }
        for (int k = 0; k < 3; k++) erd[k] += (double)b[k];
        giw.v += giw.dy; guw.v += guw.dy; gvw.v += gvw.dy; gs.v += gs.dy;
        gu.v += gu.dy; gv.v += gv.dy; gf.v += gf.dy;        // без этого каждая строка начиналась с того же текселя
    }
}

#ifdef OE_DEBUG
}
#include <stdio.h>
namespace ov {
void Rasterizer::debugPixel(int x, int y) const {
    int band = y / kBand;
    for (uint32_t k = band_start_[band]; k < band_start_[band + 1]; k++) {
        const STri& t = tris_[bins_[k]];
        float fx0 = fmin(t.x[0], fmin(t.x[1], t.x[2])), fx1 = fmax(t.x[0], fmax(t.x[1], t.x[2]));
        if (fx1 < x - 2 || fx0 > x + 3 || y < t.y0 || y >= t.y1) continue;
        double px = x + 0.5, py = y + 0.5, e[3];
        for (int q = 0; q < 3; q++) { int i = (q + 1) % 3, j = (q + 2) % 3;
            e[q] = ((double)t.x[j] - t.x[i]) * (py - t.y[i]) - ((double)t.y[j] - t.y[i]) * (px - t.x[i]); }
        printf("tri %u tex %d: (%.4f,%.4f) (%.4f,%.4f) (%.4f,%.4f)  e=%.4f %.4f %.4f iw=%.5f\n", bins_[k], t.tex,
               t.x[0], t.y[0], t.x[1], t.y[1], t.x[2], t.y[2], e[0], e[1], e[2], t.iw[0]);
    }
}
#endif
} // namespace ov
