// gpuref.cpp — эталонная модель ov_gpu_draw для стенда движка на ПК.
//
// На ПК нет Intel HD, поэтому GPU-путь движка (вершины, части кадра, массив
// текстур, туман, небо, глубина для программы) проверяется здесь: этот файл
// делает с вызовом ровно то, что делают пачка ядра (igpu_3d.h,
// r3d_world_parts) и шейдеры world_ps.asm / world_cut_ps.asm:
//   * пиксель — центр (x + 0.5, y + 0.5), веса вершин линейны (у вершин w = 1);
//   * глубина: «больше — ближе», 0 — бесконечность; небо (OV_GPU_SKY) —
//     «всегда» с записью; OV_GPU_ZCLEAR — только глубина «всегда»;
//     OV_GPU_SKYLAST — небо там, где глубина «равно» z вершин, цвет неба
//     вершин, без записи глубины; полупрозрачное не пишет ни глубину, ни zout;
//   * u = (u/w)/(1/w), v = (v/w)/(1/w); ближайший тексель с повтором из слоя
//     round(layer) массива tw x th;
//   * цвет = тексель * яркость, затем c + (небо - c) * sat(туман/w / (1/w));
//   * вырезы — альфа > 0.5; смешивание — src * a + dst * (1 - a);
//   * zout = zk * 1/w + zb.
// Включается переменной GPUREF=1 (иначе GPU «нет» и движок рисует
// процессором) — так один и тот же кадр можно получить обоими путями и
// сравнить попиксельно.
#include <stdint.h>
#include <stdlib.h>
#include <math.h>
#include <stdio.h>
#include "common/ovgpu.h"

extern "C" int ov_gpu_available(void) { return getenv("GPUREF") ? 1 : 0; }

static float* s_z;
static int s_zw, s_zh;
static uint32_t s_fence;                      // общие с ov_gpu_frame: один z-буфер и одна очередь, как у ядра
static void zbuf_fit(int w, int h) {
    if (w <= s_zw && h <= s_zh) return;
    free(s_z);
    s_zw = w; s_zh = h;
    s_z = (float*)calloc((size_t)s_zw * s_zh, sizeof(float));
}

// Растеризатор Intel переводит экранные координаты в фиксированную точку с
// ограниченным диапазоном: вершины дальше ±8192 пикселей у настоящего GPU
// разваливают треугольник. Модель их рисует правильно, но считает — у
// движка с защитной рамкой (guardClip) их быть не должно
static long s_far_tris, s_all_tris;
static float s_max_xy;
struct FarReport {
    ~FarReport() {
        if (s_all_tris) fprintf(stderr, "gpuref: треугольников %ld, с вершиной дальше ±8192 пикселей — %ld (самая дальняя %.0f)\n",
                                s_all_tris, s_far_tris, s_max_xy);
    }
} s_far_report;

static inline float sat(float x) { return x < 0.0f ? 0.0f : x > 1.0f ? 1.0f : x; }
static inline uint32_t unorm(float c) {
    c = sat(c) * 255.0f + 0.5f;
    return (uint32_t)c;
}

static void raster_tri(const ov_gpu_draw_t* d, const ov_gpu_vert_t* v, uint32_t mode) {
    const float x0 = v[0].x, y0 = v[0].y, x1 = v[1].x, y1 = v[1].y, x2 = v[2].x, y2 = v[2].y;
    s_all_tris++;
    bool far = false;
    for (int k = 0; k < 3; k++) {
        float m = fmaxf(fabsf(v[k].x), fabsf(v[k].y));
        if (m > s_max_xy) s_max_xy = m;
        if (m > 8192.0f) far = true;
    }
    if (far) s_far_tris++;
    float area = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0);
    if (area == 0.0f) return;
    const float ia = 1.0f / area;
    int bx0 = (int)floorf(fminf(x0, fminf(x1, x2))), bx1 = (int)ceilf(fmaxf(x0, fmaxf(x1, x2)));
    int by0 = (int)floorf(fminf(y0, fminf(y1, y2))), by1 = (int)ceilf(fmaxf(y0, fmaxf(y1, y2)));
    if (bx0 < 0) bx0 = 0;
    if (by0 < 0) by0 = 0;
    if (bx1 > d->w) bx1 = d->w;
    if (by1 > d->h) by1 = d->h;
    const uint32_t L = d->tw;
    const uint32_t* tex = d->tex;
    for (int y = by0; y < by1; y++)
        for (int x = bx0; x < bx1; x++) {
            const float px = (float)x + 0.5f, py = (float)y + 0.5f;
            // Веса вершин (барицентрика); обход любой — отбраковки нет
            float l0 = ((x1 - px) * (y2 - py) - (y1 - py) * (x2 - px)) * ia;
            float l1 = ((x2 - px) * (y0 - py) - (y2 - py) * (x0 - px)) * ia;
            float l2 = 1.0f - l0 - l1;
            if (l0 < 0.0f || l1 < 0.0f || l2 < 0.0f) continue;
            // Общее ребро двух треугольников не рисуется дважды: пиксель на
            // ребре берём только с одной стороны (как правило «верх-лево»)
            if ((l0 == 0.0f || l1 == 0.0f || l2 == 0.0f) && area < 0.0f) continue;
#define I(f) (l0 * v[0].f + l1 * v[1].f + l2 * v[2].f)
            const float z = I(z);
            float* zp = s_z + (size_t)y * s_zw + x;
            if (mode == OV_GPU_ZCLEAR) { *zp = z; continue; }   // только глубина, шейдера нет
            if (mode == OV_GPU_SKYLAST) {                         // небо — где глубина «равно» (пусто)
                if (!(z == *zp)) continue;
                uint32_t* dst = d->target + (size_t)y * (d->target_pitch / 4) + x;
                *dst = (255u << 24) | (unorm(I(sr)) << 16) | (unorm(I(sg)) << 8) | unorm(I(sb));
                if (d->zout) d->zout[(size_t)y * (d->zout_pitch / 4) + x] = I(zk) * I(iw) + I(zb);
                continue;
            }
            if (mode != OV_GPU_SKY && !(z > *zp)) continue;
            const float iw = I(iw), inv = 1.0f / iw;
            const float u = I(uw) * inv, vv = I(vw) * inv;
            int layer = (int)(I(layer) + 0.5f);
            if (layer < 0) layer = 0;
            if (layer >= d->layers) layer = d->layers - 1;
            float fu = u - floorf(u), fv = vv - floorf(vv);
            uint32_t tx = (uint32_t)(fu * (float)L), ty = (uint32_t)(fv * (float)d->th);
            if (tx >= L) tx = L - 1;
            if (ty >= d->th) ty = d->th - 1;
            const uint32_t t = tex[(size_t)layer * L * d->th + ty * L + tx];
            const float a = (float)(t >> 24) / 255.0f;
            if (mode == OV_GPU_CUTOUT && !(a > 0.5f)) continue;
            const float sh = I(shade);
            float c[3] = { (float)((t >> 16) & 255) / 255.0f * sh, (float)((t >> 8) & 255) / 255.0f * sh,
                           (float)(t & 255) / 255.0f * sh };
            const float fog = sat(I(fogw) * inv);
            const float sky[3] = { I(sr), I(sg), I(sb) };
            for (int k = 0; k < 3; k++) c[k] += (sky[k] - c[k]) * fog;
            uint32_t* dst = d->target + (size_t)y * (d->target_pitch / 4) + x;
            if (mode == OV_GPU_BLEND) {
                const uint32_t o = *dst;
                const float od[3] = { (float)((o >> 16) & 255) / 255.0f, (float)((o >> 8) & 255) / 255.0f,
                                      (float)(o & 255) / 255.0f };
                for (int k = 0; k < 3; k++) c[k] = c[k] * a + od[k] * (1.0f - a);
                *dst = (unorm(c[0]) << 16) | (unorm(c[1]) << 8) | unorm(c[2]);
                continue;                                  // глубину и zout не пишет
            }
            *dst = (unorm(a) << 24) | (unorm(c[0]) << 16) | (unorm(c[1]) << 8) | unorm(c[2]);
            *zp = z;
            if (d->zout) d->zout[(size_t)y * (d->zout_pitch / 4) + x] = I(zk) * iw + I(zb);
#undef I
        }
}

extern "C" int ov_gpu_draw(ov_gpu_draw_t* d) {
    if (!ov_gpu_available()) return -1;
    zbuf_fit(d->w, d->h);
    if (d->flags & OV_GPU_CLEAR_DEPTH)
        for (int i = 0; i < s_zw * s_zh; i++) s_z[i] = 0.0f;
    ov_gpu_part_t one = { 0, d->ntri, d->mode, 0 };
    const ov_gpu_part_t* parts = d->parts ? d->parts : &one;
    const uint32_t np = d->parts ? d->nparts : 1;
    for (uint32_t p = 0; p < np; p++) {
        if (parts[p].first + parts[p].ntri > d->ntri) return -2;
        for (uint32_t t = 0; t < parts[p].ntri; t++)
            raster_tri(d, d->verts + (size_t)(parts[p].first + t) * 3, parts[p].mode);
    }
    d->gpu_us = 0;
    // Модель рисует сразу, поэтому «без ожидания» — то же самое: метка уже пройдена
    d->fence = ++s_fence;
    if (!d->fence) d->fence = ++s_fence;
    d->map_us = 0;
    d->gt_mhz = 0;
    return 0;
}

extern "C" int64_t ov_gpu_wait(uint32_t fence, uint32_t ms) {
    (void)ms;
    return fence ? 0 : -1;
}

// Буфер GPU: на стенде — обычная обнулённая память (у ядра — страницы,
// видимые и GPU, и программе). FAILBO=1 — ядро отказало, движок должен
// обойтись кучей
static void* s_bo[128];
static uint64_t s_bosz[128];
extern "C" int ov_gpu_bo_create(ov_gpu_bo_t* b) {
    if (!ov_gpu_available() || getenv("FAILBO") || !b->size || b->size > (128ull << 20)) return -2;
    int h = 0;
    while (h < 128 && s_bo[h]) h++;
    if (h == 128) return -12;
    b->size = (b->size + 4095) & ~4095ull;
    void* p = calloc(1, (size_t)b->size);
    if (!p) return -12;
    s_bo[h] = p;
    s_bosz[h] = b->size;
    b->va = (uint64_t)(uintptr_t)p;
    b->handle = (uint32_t)h + 1;
    return 0;
}
extern "C" int ov_gpu_bo_destroy(uint32_t handle) {
    if (handle < 1 || handle > 128 || !s_bo[handle - 1]) return -2;
    free(s_bo[handle - 1]);
    s_bo[handle - 1] = nullptr;
    return 0;
}

// ---- ov_gpu_frame: кадр с вершинным шейдером (igpu_vs.h, vs.asm, vs_ps.asm) ----
// Та же модель, что tools/gpu/vsref.c у gputest, но с общим z-буфером
// ov_gpu_draw: у ядра оба вызова пишут в один z-буфер, и игра рисует мир
// вершинным шейдером, а мобов и руку — старым путём поверх.
//   VS: clip = m * (x, y, z, 1); яркость max(shade * (1 - dark), glow);
//       туман (w - fog_start) * fog_inv; отсечение 0 <= z <= w (D3D);
//   SF: экран x = (1 + x/w) * W/2, y = (1 - y/w) * H/2, z = z/w; задние грани
//       (по часовой на экране) отбрасываются при cull;
//   PS: атрибуты с перспективой; небо в пикселе sky0 + sky_dy * (y + 0.5);
//       zout = zk / w + zb
static void* bo_of(uint32_t h, uint64_t* size) {
    if (h < 1 || h > 128 || !s_bo[h - 1]) return nullptr;
    *size = s_bosz[h - 1];
    return s_bo[h - 1];
}

struct VsPv { float c[4]; float a[14]; };      // u v shade layer fog w zk zb sky0[3] skydy[3]

static void vs_raster(const ov_gpu_frame_t* f, const VsPv* v, int mode, int cull, const uint32_t* tex) {
    float sx[3], sy[3], sz[3], iw[3];
    for (int k = 0; k < 3; k++) {
        iw[k] = 1.0f / v[k].c[3];
        sx[k] = (float)f->w * 0.5f * (v[k].c[0] * iw[k]) + (float)f->w * 0.5f;
        sy[k] = -(float)f->h * 0.5f * (v[k].c[1] * iw[k]) + (float)f->h * 0.5f;
        sz[k] = v[k].c[2] * iw[k];
    }
    s_all_tris++;
    float area = (sx[1] - sx[0]) * (sy[2] - sy[0]) - (sy[1] - sy[0]) * (sx[2] - sx[0]);
    if (area == 0.0f) return;
    if (getenv("VSNOCULL")) cull = 0;
    if (cull && area > 0.0f) return;               // на экране (y вниз) лицевая — против часовой: площадь < 0
    const float ia = 1.0f / area;
    int x0 = (int)floorf(fminf(sx[0], fminf(sx[1], sx[2]))), x1 = (int)ceilf(fmaxf(sx[0], fmaxf(sx[1], sx[2])));
    int y0 = (int)floorf(fminf(sy[0], fminf(sy[1], sy[2]))), y1 = (int)ceilf(fmaxf(sy[0], fmaxf(sy[1], sy[2])));
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > f->w) x1 = f->w;
    if (y1 > f->h) y1 = f->h;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++) {
            const float px = (float)x + 0.5f, py = (float)y + 0.5f;
            float l0 = ((sx[1] - px) * (sy[2] - py) - (sy[1] - py) * (sx[2] - px)) * ia;
            float l1 = ((sx[2] - px) * (sy[0] - py) - (sy[2] - py) * (sx[0] - px)) * ia;
            float l2 = 1.0f - l0 - l1;
            if (l0 < 0 || l1 < 0 || l2 < 0) continue;
            if ((l0 == 0.0f || l1 == 0.0f || l2 == 0.0f) && area < 0.0f) continue;
            const float z = l0 * sz[0] + l1 * sz[1] + l2 * sz[2];
            float* zp = s_z + (size_t)y * s_zw + x;
            if (mode == OV_GPU_SKYLAST) {                          // vs_sky_ps.asm: где «равно» — цвет строки, zout 0
                if (!(z == *zp)) continue;
                const float* a = v[0].a;                           // небо одинаково во всех вершинах
                f->target[(size_t)y * (f->target_pitch / 4) + x] = (255u << 24) | (unorm(a[8] + a[11] * py) << 16) |
                                                                   (unorm(a[9] + a[12] * py) << 8) | unorm(a[10] + a[13] * py);
                if (f->zout) f->zout[(size_t)y * (f->zout_pitch / 4) + x] = 0.0f;
                continue;
            }
            const bool always = mode == OV_GPU_SKY || mode == OV_GPU_ZCLEAR;
            if (!always && !(z > *zp)) continue;
            if (mode == OV_GPU_ZCLEAR) { *zp = z; continue; }
            float p0 = l0 * iw[0], p1 = l1 * iw[1], p2 = l2 * iw[2];
            const float ps = 1.0f / (p0 + p1 + p2);
            p0 *= ps; p1 *= ps; p2 *= ps;
            float a[14];
            for (int i = 0; i < 14; i++) a[i] = p0 * v[0].a[i] + p1 * v[1].a[i] + p2 * v[2].a[i];
            int layer = (int)(a[3] + 0.5f);
            if (layer < 0) layer = 0;
            if (layer >= f->layers) layer = f->layers - 1;
            const float fu = a[0] - floorf(a[0]), fv = a[1] - floorf(a[1]);
            uint32_t tx = (uint32_t)(fu * f->tw), ty = (uint32_t)(fv * f->th);
            if (tx >= f->tw) tx = f->tw - 1;
            if (ty >= f->th) ty = f->th - 1;
            const uint32_t t = tex[(size_t)layer * f->tw * f->th + ty * f->tw + tx];
            const float al = (float)(t >> 24) / 255.0f;
            if (mode == OV_GPU_CUTOUT && !(al > 0.5f)) continue;
            const float fog = sat(a[4]);
            float c[3] = { (float)((t >> 16) & 255) / 255.0f * a[2], (float)((t >> 8) & 255) / 255.0f * a[2],
                           (float)(t & 255) / 255.0f * a[2] };
            for (int k = 0; k < 3; k++) c[k] += (a[8 + k] + a[11 + k] * py - c[k]) * fog;
            uint32_t* dst = f->target + (size_t)y * (f->target_pitch / 4) + x;
            if (mode == OV_GPU_BLEND) {
                const uint32_t o = *dst;
                const float od[3] = { (float)((o >> 16) & 255) / 255.0f, (float)((o >> 8) & 255) / 255.0f, (float)(o & 255) / 255.0f };
                for (int k = 0; k < 3; k++) c[k] = c[k] * al + od[k] * (1 - al);
                *dst = (unorm(c[0]) << 16) | (unorm(c[1]) << 8) | unorm(c[2]);
                continue;
            }
            *dst = (unorm(al) << 24) | (unorm(c[0]) << 16) | (unorm(c[1]) << 8) | unorm(c[2]);
            *zp = z;
            if (f->zout) f->zout[(size_t)y * (f->zout_pitch / 4) + x] = a[6] / a[5] + a[7];
        }
}

static int vs_clip(const VsPv* in, int n, VsPv* out, int which) {
    int m = 0;
    for (int i = 0; i < n; i++) {
        const VsPv& a = in[i];
        const VsPv& b = in[(i + 1) % n];
        const float da = which ? a.c[3] - a.c[2] : a.c[2], db = which ? b.c[3] - b.c[2] : b.c[2];
        if (da >= 0) out[m++] = a;
        if ((da >= 0) != (db >= 0)) {
            const float t = da / (da - db);
            VsPv& o = out[m++];
            for (int k = 0; k < 4; k++) o.c[k] = a.c[k] + (b.c[k] - a.c[k]) * t;
            for (int k = 0; k < 14; k++) o.a[k] = a.a[k] + (b.a[k] - a.a[k]) * t;
        }
    }
    return m;
}

extern "C" int ov_gpu_frame(ov_gpu_frame_t* f) {
    if (!ov_gpu_available() || getenv("FAILVS")) return -1;
    if (f->w < 1 || f->h < 1 || f->ncmds < 1 || f->ncmds > OV_GPU_MAX_CMDS) return -2;
    uint64_t tsz;
    const uint32_t* tex = (const uint32_t*)bo_of(f->tex, &tsz);
    if (!tex || (f->tex_off & 4095) || (uint64_t)f->tex_off + (uint64_t)f->tw * f->th * 4 * f->layers > tsz) return -2;
    tex = (const uint32_t*)((const uint8_t*)tex + f->tex_off);
    for (uint32_t i = 0; i < f->ncmds; i++) {                 // проверки — как у ядра
        const ov_gpu_cmd_t& c = f->cmds[i];
        uint64_t vsz, csz;
        if (!bo_of(c.vb, &vsz) || !bo_of(c.cb, &csz) || c.mode > OV_GPU_SKYLAST || c.cull > 1 || c.count % 3) return -2;
        if ((uint64_t)c.first + c.count > vsz / 32) return -2;
        if ((c.cb_off & 31) || (uint64_t)c.cb_off + 128 > csz) return -2;
    }
    zbuf_fit(f->w, f->h);
    if (f->flags & OV_GPU_CLEAR_DEPTH)
        for (int i = 0; i < s_zw * s_zh; i++) s_z[i] = 0.0f;
    for (uint32_t i = 0; i < f->ncmds; i++) {
        const ov_gpu_cmd_t& c = f->cmds[i];
        uint64_t vsz, csz;
        const ov_gpu_vsvert_t* vb = (const ov_gpu_vsvert_t*)bo_of(c.vb, &vsz);
        const ov_gpu_consts_t* k = (const ov_gpu_consts_t*)((const uint8_t*)bo_of(c.cb, &csz) + c.cb_off);
        for (uint32_t t = 0; t < c.count; t += 3) {
            VsPv poly[3], tmp[8], out[8];
            for (int j = 0; j < 3; j++) {
                const ov_gpu_vsvert_t& s = vb[c.first + t + j];
                const float p[4] = { s.x, s.y, s.z, 1.0f };
                VsPv& o = poly[j];
                for (int r = 0; r < 4; r++)
                    o.c[r] = k->m[r][0] * p[0] + k->m[r][1] * p[1] + k->m[r][2] * p[2] + k->m[r][3] * p[3];
                const float sh = s.shade - s.shade * k->dark;
                o.a[0] = s.u; o.a[1] = s.v; o.a[2] = sh >= s.glow ? sh : s.glow; o.a[3] = s.layer;
                o.a[4] = (o.c[3] - k->fog_start) * k->fog_inv;
                o.a[5] = o.c[3]; o.a[6] = k->zk; o.a[7] = k->zb;
                for (int q = 0; q < 3; q++) { o.a[8 + q] = k->sky0[q]; o.a[11 + q] = k->sky_dy[q]; }
            }
            int n = vs_clip(poly, 3, tmp, 0);
            n = vs_clip(tmp, n, out, 1);
            for (int j = 1; j + 1 < n; j++) {
                VsPv tri[3] = { out[0], out[j], out[j + 1] };
                vs_raster(f, tri, c.mode, c.cull, tex);
            }
        }
    }
    f->gpu_us = 0; f->map_us = 0; f->gt_mhz = 0;
    f->fence = ++s_fence;
    if (!f->fence) f->fence = ++s_fence;
    return 0;
}

// Глубина кадра (ov_gpu_zread): у модели z-буфер обычный, без тайлов — копия
// прямоугольника; перемешивание — «нет» (used = 1)
extern "C" int ov_gpu_zread(ov_gpu_zread_t* z) {
    if (!ov_gpu_available() || getenv("FAILZREAD")) return -1;
    if (!s_z || !z->w || !z->h || z->x + z->w > s_zw || z->y + z->h > s_zh || z->pitch < (uint32_t)z->w * 4) return -2;
    for (int r = 0; r < z->h; r++)
        for (int c = 0; c < z->w; c++)
            ((float*)((uint8_t*)z->out + (size_t)z->pitch * r))[c] = s_z[(size_t)(z->y + r) * s_zw + z->x + c];
    z->used = 1; z->arb = 0; z->tilectl = 0;
    return 0;
}
