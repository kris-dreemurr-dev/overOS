// vsref.c — программная модель кадра с вершинным шейдером (ov_gpu_frame) для
// проверки тестов на ПК: делает с вызовом то, что делают пачка ядра
// (igpu_vs.h) и шейдеры vs.asm / vs_ps.asm, как их описывает документация:
//   * VS: clip = m * (x, y, z, 1); туман = (w - fog_start) * fog_inv, w, zk, zb,
//     небо — константы;
//   * CLIP (D3D): многоугольник режется по z >= 0 и z <= w, атрибуты — линейно
//     в координатах отсечения;
//   * SF: деление на w, перевод в пиксели (m00 = w/2, m11 = -h/2), отбраковка:
//     лицевая грань — против часовой на экране (y вниз: площадь < 0);
//   * растр: центры пикселей, глубина z/w линейно по экрану, атрибуты — с
//     перспективой; глубина «больше — ближе»;
//   * PS: ближайший тексель с повтором из слоя, * яркость, туман к небу
//     sky0 + sky_dy * (y + 0.5), zout = zk / w + zb.
// Буферы GPU — malloc, номера с 1. Сборка — tools/gpu/vstest.sh
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include "ovos.h"

void ov_print(const char* s) { fputs(s, stdout); }
int ov_get_arg(char* buf, int max) {
    const char* a = getenv("GPUTEST_ARG");
    if (!a) a = "";
    int i = 0;
    while (a[i] && i < max - 1) { buf[i] = a[i]; i++; }
    buf[i] = 0;
    return i;
}
uint64_t ov_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000;
}
int ov_gpu_available(void) { return 1; }
int ov_gpu_draw(ov_gpu_draw_t* d) { (void)d; return -1; }

#define BO_MAX 128
static struct { void* p; uint64_t size; } s_bo[BO_MAX];
static uint32_t s_fence;
int64_t ov_gpu_wait(uint32_t fence, uint32_t ms) { (void)ms; return fence && fence <= s_fence ? 100 : -1; }
int ov_gpu_bo_create(ov_gpu_bo_t* b) {
    if (!b->size || b->size > (128ULL << 20)) return -2;
    for (int i = 0; i < BO_MAX; i++)
        if (!s_bo[i].p) {
            uint64_t sz = (b->size + 4095) & ~4095ULL;
            s_bo[i].p = aligned_alloc(4096, sz);
            memset(s_bo[i].p, 0, sz);
            s_bo[i].size = sz;
            b->va = (uint64_t)(uintptr_t)s_bo[i].p;
            b->handle = (uint32_t)i + 1;
            return 0;
        }
    return -3;
}
int ov_gpu_bo_destroy(uint32_t h) {
    if (!h || h > BO_MAX || !s_bo[h - 1].p) return -2;
    free(s_bo[h - 1].p);
    s_bo[h - 1].p = 0;
    return 0;
}
static void* bo(uint32_t h, uint64_t* size) {
    if (!h || h > BO_MAX || !s_bo[h - 1].p) return 0;
    *size = s_bo[h - 1].size;
    return s_bo[h - 1].p;
}

// Вершина после VS: позиция отсечения и 16 атрибутов (u v shade layer fog w zk zb sky0 rgb skydy rgb)
typedef struct { float c[4]; float a[14]; } pv_t;
#define NA 14

static float* s_depth;
static int s_dw, s_dh;

static float sat(float x) { return x < 0 ? 0 : x > 1 ? 1 : x; }
static uint32_t unorm(float c) { return (uint32_t)(sat(c) * 255.0f + 0.5f); }

static int s_hw_cw;                         // VSREF_HW_CW=1: «железо» понимает сторону наоборот
static void raster(const ov_gpu_frame_t* f, const pv_t* v, int mode, int cull, const uint32_t* tex) {
    float sx[3], sy[3], sz[3], iw[3];
    for (int k = 0; k < 3; k++) {
        iw[k] = 1.0f / v[k].c[3];
        sx[k] = (float)f->w * 0.5f * (v[k].c[0] * iw[k]) + (float)f->w * 0.5f;
        sy[k] = -(float)f->h * 0.5f * (v[k].c[1] * iw[k]) + (float)f->h * 0.5f;
        sz[k] = v[k].c[2] * iw[k];
    }
    float area = (sx[1] - sx[0]) * (sy[2] - sy[0]) - (sy[1] - sy[0]) * (sx[2] - sx[0]);
    if (area == 0) return;
    const int cw_front = ((f->flags & OV_GPU_CW) != 0) != (s_hw_cw != 0);
    if (cull && (cw_front ? area < 0 : area > 0)) return;  // по умолчанию задняя — по часовой на экране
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
            float z = l0 * sz[0] + l1 * sz[1] + l2 * sz[2];
            float* zp = s_depth + (size_t)y * s_dw + x;
            if (mode == OV_GPU_SKYLAST) {                    // vs_sky_ps.asm: где «равно» — цвет строки, zout 0
                if (!(z == *zp)) continue;
                const float* a = v[0].a;
                f->target[(size_t)y * (f->target_pitch / 4) + x] = (255u << 24) | (unorm(a[8] + a[11] * py) << 16) |
                                                                   (unorm(a[9] + a[12] * py) << 8) | unorm(a[10] + a[13] * py);
                if (f->zout) f->zout[(size_t)y * (f->zout_pitch / 4) + x] = 0.0f;
                continue;
            }
            const int always = mode == OV_GPU_SKY || mode == OV_GPU_ZCLEAR;
            if (!always && !(z > *zp)) continue;
            if (mode == OV_GPU_ZCLEAR) { *zp = z; continue; }
            // перспектива: веса l_k / w_k
            float p0 = l0 * iw[0], p1 = l1 * iw[1], p2 = l2 * iw[2], ps = 1.0f / (p0 + p1 + p2);
            p0 *= ps; p1 *= ps; p2 *= ps;
            float a[NA];
            for (int i = 0; i < NA; i++) a[i] = p0 * v[0].a[i] + p1 * v[1].a[i] + p2 * v[2].a[i];
            float u = a[0], vv = a[1], shade = a[2];
            int layer = (int)(a[3] + 0.5f);
            if (layer < 0) layer = 0;
            if (layer >= f->layers) layer = f->layers - 1;
            float fu = u - floorf(u), fv = vv - floorf(vv);
            uint32_t tx = (uint32_t)(fu * f->tw), ty = (uint32_t)(fv * f->th);
            if (tx >= f->tw) tx = f->tw - 1;
            if (ty >= f->th) ty = f->th - 1;
            const uint32_t t = tex[(size_t)layer * f->tw * f->th + ty * f->tw + tx];
            const float al = (float)(t >> 24) / 255.0f;
            if (mode == OV_GPU_CUTOUT && !(al > 0.5f)) continue;
            const float fog = sat(a[4]);
            float c[3] = { (float)((t >> 16) & 255) / 255.0f * shade, (float)((t >> 8) & 255) / 255.0f * shade,
                           (float)(t & 255) / 255.0f * shade };
            for (int k = 0; k < 3; k++) {
                float sky = a[8 + k] + a[11 + k] * py;
                c[k] += (sky - c[k]) * fog;
            }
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

// Отсечение многоугольника по плоскости d(v) >= 0 (линейно в координатах отсечения)
static int clip_plane(const pv_t* in, int n, pv_t* out, int which) {
    int m = 0;
    for (int i = 0; i < n; i++) {
        const pv_t* a = &in[i];
        const pv_t* b = &in[(i + 1) % n];
        float da = which ? a->c[3] - a->c[2] : a->c[2], db = which ? b->c[3] - b->c[2] : b->c[2];
        if (da >= 0) out[m++] = *a;
        if ((da >= 0) != (db >= 0)) {
            float t = da / (da - db);
            pv_t* o = &out[m++];
            for (int k = 0; k < 4; k++) o->c[k] = a->c[k] + (b->c[k] - a->c[k]) * t;
            for (int k = 0; k < NA; k++) o->a[k] = a->a[k] + (b->a[k] - a->a[k]) * t;
        }
    }
    return m;
}

int ov_gpu_frame(ov_gpu_frame_t* f) {
    s_hw_cw = getenv("VSREF_HW_CW") != 0;
    if (f->w < 1 || f->h < 1 || f->ncmds < 1 || f->ncmds > OV_GPU_MAX_CMDS) return -2;
    uint64_t tsz;
    const uint32_t* tex = (const uint32_t*)bo(f->tex, &tsz);
    if (!tex || (f->tex_off & 4095) || (uint64_t)f->tex_off + (uint64_t)f->tw * f->th * 4 * f->layers > tsz) return -2;
    tex = (const uint32_t*)((const uint8_t*)tex + f->tex_off);
    for (uint32_t i = 0; i < f->ncmds; i++) {                // проверки — как у ядра
        const ov_gpu_cmd_t* c = &f->cmds[i];
        uint64_t vsz, csz;
        if (!bo(c->vb, &vsz) || !bo(c->cb, &csz) || c->mode > OV_GPU_SKYLAST || c->cull > 1 || c->count % 3) return -2;
        if ((uint64_t)c->first + c->count > vsz / 32) return -2;
        if ((c->cb_off & 31) || (uint64_t)c->cb_off + 128 > csz) return -2;
    }
    if (f->w > s_dw || f->h > s_dh) {
        free(s_depth);
        s_dw = f->w; s_dh = f->h;
        s_depth = calloc((size_t)s_dw * s_dh, sizeof(float));
    }
    if (f->flags & OV_GPU_CLEAR_DEPTH) memset(s_depth, 0, (size_t)s_dw * s_dh * sizeof(float));
    for (uint32_t i = 0; i < f->ncmds; i++) {
        const ov_gpu_cmd_t* c = &f->cmds[i];
        uint64_t vsz, csz;
        const ov_gpu_vsvert_t* vb = (const ov_gpu_vsvert_t*)bo(c->vb, &vsz);
        const ov_gpu_consts_t* k = (const ov_gpu_consts_t*)((const uint8_t*)bo(c->cb, &csz) + c->cb_off);
        for (uint32_t t = 0; t < c->count; t += 3) {
            pv_t poly[3], tmp[8], out[8];
            for (int j = 0; j < 3; j++) {
                const ov_gpu_vsvert_t* s = &vb[c->first + t + j];
                const float p[4] = { s->x, s->y, s->z, 1 };
                pv_t* o = &poly[j];
                for (int r = 0; r < 4; r++)
                    o->c[r] = k->m[r][0] * p[0] + k->m[r][1] * p[1] + k->m[r][2] * p[2] + k->m[r][3] * p[3];
                o->a[0] = s->u; o->a[1] = s->v; o->a[3] = s->layer;
                {                                    // vs.asm: max(shade * (1 - dark), glow)
                    float sh = s->shade - s->shade * k->dark;
                    o->a[2] = sh >= s->glow ? sh : s->glow;
                }
                o->a[4] = (o->c[3] - k->fog_start) * k->fog_inv;
                o->a[5] = o->c[3]; o->a[6] = k->zk; o->a[7] = k->zb;
                for (int q = 0; q < 3; q++) { o->a[8 + q] = k->sky0[q]; o->a[11 + q] = k->sky_dy[q]; }
                if (f->flags & (OV_GPU_PASS_VS | OV_GPU_VID_VS | OV_GPU_NOVS)) {   // vs_pass/vs_vid.asm: туман 1, небо пурпур
                    for (int r = 0; r < 4; r++) o->c[r] = p[r];
                    if (f->flags & OV_GPU_VID_VS) {          // позиция из номера вершины (STORE_VID)
                        const float vf = (float)(c->first + t + j);
                        o->c[0] = 4.0f * vf * (2.0f - vf) - 1.0f;
                        o->c[1] = 2.0f * vf * (vf - 1.0f) - 1.0f;
                        o->c[2] = 0.5f; o->c[3] = 1.0f;
                        for (int q = 0; q < 4; q++) o->a[q] = 0.0f;
                    }
                    o->a[4] = o->a[5] = o->a[6] = o->a[7] = 1.0f;
                    o->a[8] = 1; o->a[9] = 0; o->a[10] = 1; o->a[11] = o->a[12] = o->a[13] = 0;
                }
            }
            int n = 3;
            if ((f->flags & (OV_GPU_VID_VS | OV_GPU_NOVS)) && (f->flags & OV_GPU_NOCLIP)) for (int j = 0; j < 3; j++) out[j] = poly[j];
            else { n = clip_plane(poly, 3, tmp, 0); n = clip_plane(tmp, n, out, 1); }
            for (int j = 1; j + 1 < n; j++) {
                pv_t tri[3] = { out[0], out[j], out[j + 1] };
                raster(f, tri, c->mode, c->cull, tex);
            }
        }
    }
    f->gpu_us = 0; f->map_us = 0; f->gt_mhz = 0;
    f->fence = ++s_fence;
    return 0;
}

// Глубина кадра (ov_gpu_zread): у модели z-буфер обычный, без тайлов — копия
// прямоугольника; перемешивание — «нет» (used = 1)
int ov_gpu_zread(ov_gpu_zread_t* z) {
    if (!s_depth || !z->w || !z->h || z->x + z->w > s_dw || z->y + z->h > s_dh || z->pitch < (uint32_t)z->w * 4) return -2;
    for (int r = 0; r < z->h; r++)
        for (int c = 0; c < z->w; c++)
            ((float*)((uint8_t*)z->out + (size_t)z->pitch * r))[c] = s_depth[(size_t)(z->y + r) * s_dw + z->x + c];
    z->used = 1; z->arb = 0; z->tilectl = 0;
    return 0;
}
