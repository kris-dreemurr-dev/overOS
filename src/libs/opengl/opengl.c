// =============================================================================
// opengl.ll — OpenGL 1.1 для overOS поверх аппаратного ovgpu (Intel iGPU)
// с автоматическим софтверным фоллбэком (Z-буфер + перспективные текстуры).
// =============================================================================

#include <stdint.h>
#include <stddef.h>
#include "gl.h"
#include "ovos.h"
#include "ovgpu.h"

#define GL_API __attribute__((visibility("default")))

#define GL_PI        3.1415926535f
#define GL_TWO_PI    6.2831853071f
#define MAX_MV_STACK 16
#define MAX_PR_STACK 4
#define MAX_VERTS    16384       // до ~5460 треугольников за кадр
#define TEX_SLOTS    16          // слой 0 = белая, 1..15 = пользовательские
#define TEX_DIM      64
#define MAX_ZBUF     (1280 * 800)

// --- Математика (freestanding) ---
static float g_fabs(float x) { return x < 0.0f ? -x : x; }
static float g_sin(float x) {
    while (x >  GL_PI) x -= GL_TWO_PI;
    while (x < -GL_PI) x += GL_TWO_PI;
    float y = (1.27323954f * x) + (-0.405284735f * x * g_fabs(x));
    return 0.225f * (y * g_fabs(y) - y) + y;
}
static float g_cos(float x) { return g_sin(x + GL_PI * 0.5f); }
static float g_tan(float x) {
    float c = g_cos(x);
    if (g_fabs(c) < 1e-4f) c = (c < 0.0f) ? -1e-4f : 1e-4f;
    return g_sin(x) / c;
}
static float g_sqrt(float x) {
    if (x <= 0.0f) return 0.0f;
    union { float f; uint32_t i; } u = { x };
    u.i = 0x1FBD1DF5u + (u.i >> 1);
    float r = u.f;
    r = 0.5f * (r + x / r);
    r = 0.5f * (r + x / r);
    return 0.5f * (r + x / r);
}

// --- Состояние OpenGL ---
typedef struct {
    float x, y, z, w;
    float u, v;
    float r, g, b, a;
} clip_v_t;

typedef struct {
    float sx, sy, sz, iw;
    float uw, vw;
    float r, g, b, a;
    int   layer;
    int   blend;
} soft_v_t;

static uint32_t* s_target   = NULL;
static int       s_w        = 0;
static int       s_h        = 0;
static int       s_vp_x     = 0, s_vp_y = 0, s_vp_w = 0, s_vp_h = 0;
static int       s_use_gpu  = 0;
static int       s_inited   = 0;

static uint32_t  s_clear_col = 0x00101418;
static int       s_need_zclr = 0;

static int       s_en_depth = 1;
static int       s_en_tex   = 0;
static int       s_en_blend = 0;
static int       s_en_cull  = 0;

// Стеки матриц 4x4 (column-major, как в спецификации OpenGL 1.1)
static GLenum    s_mat_mode = GL_MODELVIEW;
static float     s_mv[MAX_MV_STACK][16];
static int       s_mv_top   = 0;
static float     s_pr[MAX_PR_STACK][16];
static int       s_pr_top   = 0;
static float     s_mvp[16];
static int       s_mvp_dirty = 1;

// Текстуры (единый массив TEX_SLOTS x 64x64 ARGB8888 — готов для ov_gpu_draw!)
static uint32_t  s_tex_atlas[TEX_SLOTS * TEX_DIM * TEX_DIM] __attribute__((aligned(4096)));
static GLuint    s_bound_tex = 0;
static GLuint    s_next_tex  = 1;

// Текущая вершина immediate mode
static int       s_in_begin  = 0;
static GLenum    s_prim_mode = GL_TRIANGLES;
static float     s_cur_r = 1.0f, s_cur_g = 1.0f, s_cur_b = 1.0f, s_cur_a = 1.0f;
static float     s_cur_u = 0.0f, s_cur_v = 0.0f;
static clip_v_t  s_prim_buf[4];
static int       s_prim_cnt  = 0;

// Буферы треугольников кадра
static ov_gpu_vert_t s_gpu_verts[MAX_VERTS] __attribute__((aligned(4096)));
static soft_v_t      s_soft_verts[MAX_VERTS];
static int           s_tri_count = 0;
static int           s_last_tris = 0;
static float         s_zbuf[MAX_ZBUF];

// --- Операции с матрицами 4x4 (column-major) ---
static void mat_ident(float* m) {
    for (int i = 0; i < 16; i++) m[i] = 0.0f;
    m[0] = m[5] = m[10] = m[15] = 1.0f;
}

static void mat_mul(float* out, const float* a, const float* b) {
    float r[16];
    for (int c = 0; c < 4; c++) {
        for (int row = 0; row < 4; row++) {
            r[c * 4 + row] =
                a[0 * 4 + row] * b[c * 4 + 0] +
                a[1 * 4 + row] * b[c * 4 + 1] +
                a[2 * 4 + row] * b[c * 4 + 2] +
                a[3 * 4 + row] * b[c * 4 + 3];
        }
    }
    for (int i = 0; i < 16; i++) out[i] = r[i];
}

static float* cur_mat(void) {
    return (s_mat_mode == GL_PROJECTION) ? s_pr[s_pr_top] : s_mv[s_mv_top];
}

static void update_mvp(void) {
    if (!s_mvp_dirty) return;
    mat_mul(s_mvp, s_pr[s_pr_top], s_mv[s_mv_top]);
    s_mvp_dirty = 0;
}

static void ensure_init(void) {
    if (s_inited) return;
    s_inited = 1;
    mat_ident(s_mv[0]);
    mat_ident(s_pr[0]);
    // Слой 0 — чисто белая текстура (используется когда GL_TEXTURE_2D выключен)
    for (int i = 0; i < TEX_DIM * TEX_DIM; i++) s_tex_atlas[i] = 0xFFFFFFFFu;
    s_use_gpu = (ov_gpu_available() > 0) ? 1 : 0;
}

// =============================================================================
//  КЛИППИНГ И НАКОПЛЕНИЕ ТРЕУГОЛЬНИКОВ
// =============================================================================

static clip_v_t lerp_cv(clip_v_t a, clip_v_t b, float t) {
    return (clip_v_t){
        a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t,
        a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t,
        a.u + (b.u - a.u) * t, a.v + (b.v - a.v) * t,
        a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t,
        a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t
    };
}

static void submit_tri(clip_v_t v0, clip_v_t v1, clip_v_t v2) {
    const float wnear = 0.08f;
    clip_v_t in_v[3] = { v0, v1, v2 };
    clip_v_t poly[4];
    int nout = 0;

    for (int i = 0; i < 3; i++) {
        clip_v_t a = in_v[i], b = in_v[(i + 1) % 3];
        int ina = (a.w >= wnear), inb = (b.w >= wnear);
        if (ina) poly[nout++] = a;
        if (ina != inb) {
            float t = (wnear - a.w) / (b.w - a.w);
            poly[nout++] = lerp_cv(a, b, t);
        }
    }
    if (nout < 3) return;

    int layer = (s_en_tex && s_bound_tex < TEX_SLOTS) ? (int)s_bound_tex : 0;
    float vx0 = (float)s_vp_x, vy0 = (float)s_vp_y;
    float vw  = (float)s_vp_w, vh  = (float)s_vp_h;

    for (int k = 1; k + 1 < nout; k++) {
        if ((s_tri_count + 1) * 3 >= MAX_VERTS) return;
        clip_v_t tv[3] = { poly[0], poly[k], poly[k + 1] };
        soft_v_t sv[3];

        for (int j = 0; j < 3; j++) {
            float iw = 1.0f / tv[j].w;
            float nx = tv[j].x * iw;
            float ny = tv[j].y * iw;
            sv[j].sx    = vx0 + (nx * 0.5f + 0.5f) * vw;
            sv[j].sy    = vy0 + (0.5f - ny * 0.5f) * vh;
            sv[j].iw    = iw;
            sv[j].sz    = iw * 0.03125f; // больше = ближе (как в ovgpu!)
            if (sv[j].sz > 0.99f) sv[j].sz = 0.99f;
            sv[j].uw    = tv[j].u * iw;
            sv[j].vw    = tv[j].v * iw;
            sv[j].r     = tv[j].r;
            sv[j].g     = tv[j].g;
            sv[j].b     = tv[j].b;
            sv[j].a     = tv[j].a;
            sv[j].layer = layer;
            sv[j].blend = s_en_blend;
        }

        if (s_en_cull) {
            float area = (sv[1].sx - sv[0].sx) * (sv[2].sy - sv[0].sy)
                       - (sv[1].sy - sv[0].sy) * (sv[2].sx - sv[0].sx);
            if (area >= 0.0f) continue;
        }

        int base = s_tri_count * 3;
        for (int j = 0; j < 3; j++) {
            s_soft_verts[base + j] = sv[j];
            if (s_use_gpu) {
                float shade = (sv[j].r * 0.30f + sv[j].g * 0.59f + sv[j].b * 0.11f);
                s_gpu_verts[base + j] = (ov_gpu_vert_t){
                    sv[j].sx, sv[j].sy, sv[j].sz, 1.0f,
                    sv[j].uw, sv[j].vw, sv[j].iw,
                    shade, (float)layer, 0.0f,
                    1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f
                };
            }
        }
        s_tri_count++;
    }
}

// --- Софтверный фоллбэк растеризатор (Z-буфер + текстуры + цвет + блендинг) ---
static void raster_soft_all(void) {
    if (!s_target || s_w <= 0 || s_h <= 0) return;
    int max_px = s_w * s_h;
    if (s_need_zclr && max_px <= MAX_ZBUF) {
        for (int i = 0; i < max_px; i++) s_zbuf[i] = 0.0f;
        s_need_zclr = 0;
    }

    for (int t = 0; t < s_tri_count; t++) {
        soft_v_t v0 = s_soft_verts[t * 3 + 0];
        soft_v_t v1 = s_soft_verts[t * 3 + 1];
        soft_v_t v2 = s_soft_verts[t * 3 + 2];

        float minx = v0.sx; if (v1.sx < minx) minx = v1.sx; if (v2.sx < minx) minx = v2.sx;
        float maxx = v0.sx; if (v1.sx > maxx) maxx = v1.sx; if (v2.sx > maxx) maxx = v2.sx;
        float miny = v0.sy; if (v1.sy < miny) miny = v1.sy; if (v2.sy < miny) miny = v2.sy;
        float maxy = v0.sy; if (v1.sy > maxy) maxy = v1.sy; if (v2.sy > maxy) maxy = v2.sy;

        int ix0 = (int)minx; if (ix0 < 0) ix0 = 0;
        int ix1 = (int)maxx + 1; if (ix1 >= s_w) ix1 = s_w - 1;
        int iy0 = (int)miny; if (iy0 < 0) iy0 = 0;
        int iy1 = (int)maxy + 1; if (iy1 >= s_h) iy1 = s_h - 1;
        if (ix0 > ix1 || iy0 > iy1) continue;

        float area = (v1.sx - v0.sx) * (v2.sy - v0.sy) - (v1.sy - v0.sy) * (v2.sx - v0.sx);
        if (g_fabs(area) < 0.5f) continue;
        float ia = 1.0f / area;

        const uint32_t* tex = s_tex_atlas + v0.layer * (TEX_DIM * TEX_DIM);
        int do_z = s_en_depth && (max_px <= MAX_ZBUF);

        for (int y = iy0; y <= iy1; y++) {
            float py = (float)y + 0.5f;
            uint32_t* fbr = s_target + y * s_w;
            float*    zbr = s_zbuf + y * s_w;
            for (int x = ix0; x <= ix1; x++) {
                float px = (float)x + 0.5f;
                float w0 = ((v1.sx - px) * (v2.sy - py) - (v1.sy - py) * (v2.sx - px)) * ia;
                float w1 = ((v2.sx - px) * (v0.sy - py) - (v2.sy - py) * (v0.sx - px)) * ia;
                float w2 = 1.0f - w0 - w1;
                if (w0 < 0.0f || w1 < 0.0f || w2 < 0.0f) continue;

                float iz = w0 * v0.iw + w1 * v1.iw + w2 * v2.iw;
                if (do_z && iz <= zbr[x]) continue;
                if (do_z && !v0.blend) zbr[x] = iz;

                float z = 1.0f / iz;
                int tx = (int)((w0 * v0.uw + w1 * v1.uw + w2 * v2.uw) * z * (float)TEX_DIM) & (TEX_DIM - 1);
                int ty = (int)((w0 * v0.vw + w1 * v1.vw + w2 * v2.vw) * z * (float)TEX_DIM) & (TEX_DIM - 1);
                uint32_t tc = tex[ty * TEX_DIM + tx];

                float cr = w0 * v0.r + w1 * v1.r + w2 * v2.r;
                float cg = w0 * v0.g + w1 * v1.g + w2 * v2.g;
                float cb = w0 * v0.b + w1 * v1.b + w2 * v2.b;
                uint32_t sr = (uint32_t)((float)((tc >> 16) & 0xFF) * cr);
                uint32_t sg = (uint32_t)((float)((tc >> 8)  & 0xFF) * cg);
                uint32_t sb = (uint32_t)((float)(tc & 0xFF) * cb);
                if (sr > 255) sr = 255;
                if (sg > 255) sg = 255;
                if (sb > 255) sb = 255;

                if (v0.blend) {
                    float ca = w0 * v0.a + w1 * v1.a + w2 * v2.a;
                    int al = (int)(ca * 255.0f);
                    if (al < 0) al = 0;
                    if (al > 255) al = 255;
                    int ia_b = 255 - al;
                    uint32_t dst = fbr[x];
                    sr = (sr * (uint32_t)al + ((dst >> 16) & 0xFF) * (uint32_t)ia_b) >> 8;
                    sg = (sg * (uint32_t)al + ((dst >> 8)  & 0xFF) * (uint32_t)ia_b) >> 8;
                    sb = (sb * (uint32_t)al + (dst & 0xFF)         * (uint32_t)ia_b) >> 8;
                }
                fbr[x] = (sr << 16) | (sg << 8) | sb;
            }
        }
    }
}

// =============================================================================
//  ПУБЛИЧНЫЙ API OPENGL 1.1 (ЭКСПОРТИРУЕТСЯ В /lib/opengl.ll)
// =============================================================================

GL_API void ovgl_make_current(uint32_t* target, int w, int h) {
    ensure_init();
    s_target = target;
    s_w = w; s_h = h;
    if (s_vp_w == 0 || s_vp_h == 0) {
        s_vp_x = 0; s_vp_y = 0; s_vp_w = w; s_vp_h = h;
    }
}

GL_API int ovgl_get_backend(void)   { ensure_init(); return s_use_gpu; }
GL_API int ovgl_get_tri_count(void) { return s_last_tris; }

GL_API void glViewport(GLint x, GLint y, GLsizei w, GLsizei h) {
    s_vp_x = x; s_vp_y = y; s_vp_w = w; s_vp_h = h;
}

GL_API void glClearColor(GLclampf r, GLclampf g, GLclampf b, GLclampf a) {
    (void)a;
    uint32_t rr = (uint32_t)(r * 255.0f); if (rr > 255) rr = 255;
    uint32_t gg = (uint32_t)(g * 255.0f); if (gg > 255) gg = 255;
    uint32_t bb = (uint32_t)(b * 255.0f); if (bb > 255) bb = 255;
    s_clear_col = (rr << 16) | (gg << 8) | bb;
}

GL_API void glClear(GLbitfield mask) {
    ensure_init();
    if ((mask & GL_COLOR_BUFFER_BIT) && s_target && s_w > 0 && s_h > 0) {
        int n = s_w * s_h;
        for (int i = 0; i < n; i++) s_target[i] = s_clear_col;
    }
    if (mask & GL_DEPTH_BUFFER_BIT) s_need_zclr = 1;
    s_tri_count = 0;
}

GL_API void glEnable(GLenum cap) {
    if (cap == GL_DEPTH_TEST) s_en_depth = 1;
    else if (cap == GL_TEXTURE_2D) s_en_tex = 1;
    else if (cap == GL_BLEND) s_en_blend = 1;
    else if (cap == GL_CULL_FACE) s_en_cull = 1;
}

GL_API void glDisable(GLenum cap) {
    if (cap == GL_DEPTH_TEST) s_en_depth = 0;
    else if (cap == GL_TEXTURE_2D) s_en_tex = 0;
    else if (cap == GL_BLEND) s_en_blend = 0;
    else if (cap == GL_CULL_FACE) s_en_cull = 0;
}

GL_API void glMatrixMode(GLenum mode) {
    if (mode == GL_MODELVIEW || mode == GL_PROJECTION) s_mat_mode = mode;
}

GL_API void glLoadIdentity(void) {
    ensure_init();
    mat_ident(cur_mat());
    s_mvp_dirty = 1;
}

GL_API void glLoadMatrixf(const GLfloat* m) {
    ensure_init();
    float* dst = cur_mat();
    for (int i = 0; i < 16; i++) dst[i] = m[i];
    s_mvp_dirty = 1;
}

GL_API void glMultMatrixf(const GLfloat* m) {
    ensure_init();
    float* dst = cur_mat();
    mat_mul(dst, dst, m);
    s_mvp_dirty = 1;
}

GL_API void glPushMatrix(void) {
    ensure_init();
    if (s_mat_mode == GL_MODELVIEW && s_mv_top + 1 < MAX_MV_STACK) {
        for (int i = 0; i < 16; i++) s_mv[s_mv_top + 1][i] = s_mv[s_mv_top][i];
        s_mv_top++;
    } else if (s_mat_mode == GL_PROJECTION && s_pr_top + 1 < MAX_PR_STACK) {
        for (int i = 0; i < 16; i++) s_pr[s_pr_top + 1][i] = s_pr[s_pr_top][i];
        s_pr_top++;
    }
}

GL_API void glPopMatrix(void) {
    if (s_mat_mode == GL_MODELVIEW && s_mv_top > 0) s_mv_top--;
    else if (s_mat_mode == GL_PROJECTION && s_pr_top > 0) s_pr_top--;
    s_mvp_dirty = 1;
}

GL_API void glTranslatef(GLfloat x, GLfloat y, GLfloat z) {
    float t[16]; mat_ident(t);
    t[12] = x; t[13] = y; t[14] = z;
    glMultMatrixf(t);
}

GL_API void glScalef(GLfloat x, GLfloat y, GLfloat z) {
    float s[16]; mat_ident(s);
    s[0] = x; s[5] = y; s[10] = z;
    glMultMatrixf(s);
}

GL_API void glRotatef(GLfloat angle, GLfloat x, GLfloat y, GLfloat z) {
    float len = g_sqrt(x*x + y*y + z*z);
    if (len < 1e-5f) return;
    x /= len; y /= len; z /= len;
    float rad = angle * (GL_PI / 180.0f);
    float c = g_cos(rad), s = g_sin(rad), ic = 1.0f - c;
    float r[16]; mat_ident(r);
    r[0]  = x*x*ic + c;     r[4] = x*y*ic - z*s; r[8]  = x*z*ic + y*s;
    r[1]  = y*x*ic + z*s;   r[5] = y*y*ic + c;   r[9]  = y*z*ic - x*s;
    r[2]  = z*x*ic - y*s;   r[6] = z*y*ic + x*s; r[10] = z*z*ic + c;
    glMultMatrixf(r);
}

GL_API void glFrustum(GLfloat l, GLfloat r, GLfloat b, GLfloat t, GLfloat n, GLfloat f) {
    float m[16]; for (int i = 0; i < 16; i++) m[i] = 0.0f;
    m[0]  = (2.0f * n) / (r - l);
    m[5]  = (2.0f * n) / (t - b);
    m[8]  = (r + l) / (r - l);
    m[9]  = (t + b) / (t - b);
    m[10] = -(f + n) / (f - n);
    m[11] = -1.0f;
    m[14] = -(2.0f * f * n) / (f - n);
    glMultMatrixf(m);
}

GL_API void glOrtho(GLfloat l, GLfloat r, GLfloat b, GLfloat t, GLfloat n, GLfloat f) {
    float m[16]; mat_ident(m);
    m[0]  = 2.0f / (r - l);
    m[5]  = 2.0f / (t - b);
    m[10] = -2.0f / (f - n);
    m[12] = -(r + l) / (r - l);
    m[13] = -(t + b) / (t - b);
    m[14] = -(f + n) / (f - n);
    glMultMatrixf(m);
}

GL_API void glPerspective(GLfloat fovy, GLfloat aspect, GLfloat znear, GLfloat zfar) {
    float top = znear * g_tan(fovy * 0.5f * (GL_PI / 180.0f));
    float right = top * aspect;
    glFrustum(-right, right, -top, top, znear, zfar);
}

GL_API void glGenTextures(GLsizei n, GLuint* textures) {
    ensure_init();
    for (GLsizei i = 0; i < n; i++) {
        textures[i] = (s_next_tex < TEX_SLOTS) ? s_next_tex++ : (TEX_SLOTS - 1);
    }
}

GL_API void glBindTexture(GLenum target, GLuint texture) {
    (void)target;
    s_bound_tex = (texture < TEX_SLOTS) ? texture : 0;
}

GL_API void glTexImage2D(GLenum target, GLint level, GLint internal,
                         GLsizei w, GLsizei h, GLint border,
                         GLenum format, GLenum type, const void* pixels) {
    (void)target; (void)level; (void)internal; (void)border; (void)type;
    if (!pixels || w <= 0 || h <= 0 || s_bound_tex == 0 || s_bound_tex >= TEX_SLOTS) return;
    uint32_t* dst = s_tex_atlas + s_bound_tex * (TEX_DIM * TEX_DIM);
    const uint8_t* src = (const uint8_t*)pixels;
    int bpp = (format == GL_RGB) ? 3 : 4;

    for (int y = 0; y < TEX_DIM; y++) {
        int sy = (y * h) / TEX_DIM;
        for (int x = 0; x < TEX_DIM; x++) {
            int sx = (x * w) / TEX_DIM;
            const uint8_t* p = src + (sy * w + sx) * bpp;
            uint32_t argb;
            if (format == GL_BGRA) {
                argb = ((uint32_t)p[3] << 24) | ((uint32_t)p[2] << 16) | ((uint32_t)p[1] << 8) | p[0];
            } else if (format == GL_RGBA) {
                argb = ((uint32_t)p[3] << 24) | ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];
            } else {
                argb = 0xFF000000u | ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];
            }
            dst[y * TEX_DIM + x] = argb;
        }
    }
}

GL_API void glBegin(GLenum mode) {
    ensure_init();
    update_mvp();
    s_in_begin  = 1;
    s_prim_mode = mode;
    s_prim_cnt  = 0;
}

GL_API void glEnd(void) {
    s_in_begin = 0;
    s_prim_cnt = 0;
}

GL_API void glColor3f(GLfloat r, GLfloat g, GLfloat b) {
    s_cur_r = r; s_cur_g = g; s_cur_b = b; s_cur_a = 1.0f;
}

GL_API void glColor4f(GLfloat r, GLfloat g, GLfloat b, GLfloat a) {
    s_cur_r = r; s_cur_g = g; s_cur_b = b; s_cur_a = a;
}

GL_API void glTexCoord2f(GLfloat u, GLfloat v) {
    s_cur_u = u; s_cur_v = v;
}

GL_API void glVertex3f(GLfloat x, GLfloat y, GLfloat z) {
    if (!s_in_begin) return;
    const float* m = s_mvp;
    clip_v_t v;
    v.x = m[0]*x + m[4]*y + m[8]*z  + m[12];
    v.y = m[1]*x + m[5]*y + m[9]*z  + m[13];
    v.z = m[2]*x + m[6]*y + m[10]*z + m[14];
    v.w = m[3]*x + m[7]*y + m[11]*z + m[15];
    v.u = s_cur_u; v.v = s_cur_v;
    v.r = s_cur_r; v.g = s_cur_g; v.b = s_cur_b; v.a = s_cur_a;

    if (s_prim_mode == GL_TRIANGLES) {
        s_prim_buf[s_prim_cnt++] = v;
        if (s_prim_cnt == 3) {
            submit_tri(s_prim_buf[0], s_prim_buf[1], s_prim_buf[2]);
            s_prim_cnt = 0;
        }
    } else if (s_prim_mode == GL_QUADS) {
        s_prim_buf[s_prim_cnt++] = v;
        if (s_prim_cnt == 4) {
            submit_tri(s_prim_buf[0], s_prim_buf[1], s_prim_buf[2]);
            submit_tri(s_prim_buf[0], s_prim_buf[2], s_prim_buf[3]);
            s_prim_cnt = 0;
        }
    } else if (s_prim_mode == GL_TRIANGLE_FAN) {
        if (s_prim_cnt < 2) s_prim_buf[s_prim_cnt++] = v;
        else {
            submit_tri(s_prim_buf[0], s_prim_buf[1], v);
            s_prim_buf[1] = v;
        }
    } else if (s_prim_mode == GL_TRIANGLE_STRIP) {
        if (s_prim_cnt < 2) s_prim_buf[s_prim_cnt++] = v;
        else {
            if (s_prim_cnt & 1) submit_tri(s_prim_buf[1], s_prim_buf[0], v);
            else                submit_tri(s_prim_buf[0], s_prim_buf[1], v);
            s_prim_buf[0] = s_prim_buf[1];
            s_prim_buf[1] = v;
            s_prim_cnt++;
        }
    }
}

GL_API void glVertex2f(GLfloat x, GLfloat y) {
    glVertex3f(x, y, 0.0f);
}

GL_API void glFlush(void) {
    s_last_tris = s_tri_count;
    if (s_tri_count == 0 || !s_target || s_w <= 0 || s_h <= 0) {
        s_tri_count = 0;
        return;
    }

    if (s_use_gpu) {
        ov_gpu_draw_t d;
        for (unsigned i = 0; i < sizeof(d); i++) ((uint8_t*)&d)[i] = 0;
        d.target       = s_target;
        d.verts        = s_gpu_verts;
        d.tex          = s_tex_atlas;
        d.target_pitch = (uint32_t)(s_w * 4);
        d.w            = (uint16_t)s_w;
        d.h            = (uint16_t)s_h;
        d.tw           = TEX_DIM;
        d.th           = TEX_DIM;
        d.layers       = TEX_SLOTS;
        d.mode         = s_en_blend ? OV_GPU_BLEND : OV_GPU_OPAQUE;
        d.ntri         = (uint32_t)s_tri_count;
        d.flags        = s_need_zclr ? OV_GPU_CLEAR_DEPTH : 0u;
        if (ov_gpu_draw(&d) < 0) {
            // Если iGPU отказал (например, не поддерживается модель) — фоллбэк на софт
            s_use_gpu = 0;
            raster_soft_all();
        } else {
            s_need_zclr = 0;
        }
    } else {
        raster_soft_all();
    }
    s_tri_count = 0;
}
