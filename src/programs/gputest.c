// gputest.prg — проверка рисования на GPU из программы (syscall 148, ov_gpu_draw).
//
// Кадр 1024x640, вершины и массив текстур — память этой программы, пачку
// собирает ядро (r3d_world_batch). Сцена — всё, что нужно миру overCraft:
//   небо       — прямоугольник с туманом 1 и цветами неба в вершинах;
//   пол        — шахматка (слой 0) с сильной перспективой;
//   стена      — слой 1, яркость 0.6 и туман 0.5 к красному «небу»;
//   вырезы     — решётка (слой 2: синие клетки прозрачны) перед стеной;
//   смешивание — зелёное стекло (слой 3, альфа 0.5) перед полом.
// Три вызова, как у движка: непрозрачное (с очисткой глубины), вырезы,
// смешивание. Каждый результат сверяется с ожидаемым по формуле.
// Потом: отказы на чужой памяти и скорость. «gputest 1000» — 1000 кадров
// (выносливость: зависание вырезов было случайным). «gputest vs [N]» — путь с
// вершинным шейдером (ниже). Без Intel HD — «GPU нет».

#include "ovos.h"

#define W 1024
#define H 640
#define F 400.0f                 // фокус, пикселей
#define TS 16                    // слой 16x16
#define WHITE 0xFFFFFFu
#define BLUE  0x3060C0u

static uint32_t s_frame[W * H] __attribute__((aligned(64)));
static uint32_t s_saved[W * H];
static float s_z[W * H];                 // глубина, которую GPU отдаёт программе (1/w)
static uint32_t s_tex[4 * TS * TS] __attribute__((aligned(64)));
static ov_gpu_vert_t s_v[64];

static void put(const char* s) { ov_print(s); }
static void put_num(int64_t v) {
    char b[24];
    int i = 23;
    b[i] = 0;
    int neg = v < 0;
    uint64_t u = neg ? (uint64_t)(-v) : (uint64_t)v;
    if (!u) b[--i] = '0';
    while (u) { b[--i] = (char)('0' + u % 10); u /= 10; }
    if (neg) b[--i] = '-';
    ov_print(b + i);
}
static void put_hex(uint32_t v) {
    char b[11] = "0x";
    for (int i = 0; i < 8; i++) b[2 + i] = "0123456789abcdef"[(v >> (28 - i * 4)) & 0xF];
    b[10] = 0;
    ov_print(b);
}

static int near_rgb(uint32_t a, uint32_t b, int tol) {
    for (int s = 0; s < 24; s += 8) {
        int d = (int)((a >> s) & 0xFF) - (int)((b >> s) & 0xFF);
        if (d > tol || d < -tol) return 0;
    }
    return 1;
}
// a * ka + b * kb по каналам
static uint32_t mix(uint32_t a, float ka, uint32_t b, float kb) {
    uint32_t o = 0;
    for (int s = 0; s < 24; s += 8) {
        float v = (float)((a >> s) & 0xFF) * ka + (float)((b >> s) & 0xFF) * kb;
        uint32_t c = (uint32_t)(v + 0.5f);
        o |= (c > 255 ? 255 : c) << s;
    }
    return o;
}
static uint32_t checker(int tx, int ty) { return (((tx >> 3) ^ (ty >> 3)) & 1) ? BLUE : WHITE; }

// Вершина из точки мира (камера в 0, взгляд по +Z)
static void vert(ov_gpu_vert_t* o, float X, float Y, float Z, float u, float v, float layer,
                 float shade, float fog, uint32_t sky) {
    float iw = 1.0f / Z;
    o->x = W * 0.5f + F * X * iw;
    o->y = H * 0.5f - F * Y * iw;
    o->z = iw;
    o->w = 1;
    o->uw = u * iw;
    o->vw = v * iw;
    o->iw = iw;
    o->shade = shade;
    o->layer = layer;
    o->fogw = fog * iw;
    o->zk = 1; o->zb = 0; o->pad = 0;
    o->sr = (float)((sky >> 16) & 0xFF) / 255.0f;
    o->sg = (float)((sky >> 8) & 0xFF) / 255.0f;
    o->sb = (float)(sky & 0xFF) / 255.0f;
}
// Четырёхугольник X/Y/Z/u/v по кругу — два треугольника
static int quad(ov_gpu_vert_t* o, const float* q, float layer, float shade, float fog, uint32_t sky) {
    static const int idx[6] = { 0, 1, 2, 0, 2, 3 };
    for (int i = 0; i < 6; i++) {
        const float* p = q + idx[i] * 5;
        vert(&o[i], p[0], p[1], p[2], p[3], p[4], layer, shade, fog, sky);
    }
    return 2;
}
// Небо: на весь кадр, глубина почти 0 (дальше всего), туман 1
#define SKY_TOP 0x6699FFu
#define SKY_BOT 0xCCE6FFu
static int sky(ov_gpu_vert_t* o) {
    const float xs[4] = { 0, W, W, 0 }, ys[4] = { 0, 0, H, H };
    static const int idx[6] = { 0, 1, 2, 0, 2, 3 };
    for (int i = 0; i < 6; i++) {
        int k = idx[i];
        ov_gpu_vert_t* p = &o[i];
        p->x = xs[k]; p->y = ys[k]; p->z = 1e-6f; p->w = 1;
        p->uw = p->vw = 0; p->iw = 1; p->shade = 1; p->layer = 0; p->fogw = 1;
        p->zk = 0; p->zb = 0; p->pad = 0;                  // в глубину программы — 0 («бесконечность»)
        uint32_t c = k < 2 ? SKY_TOP : SKY_BOT;
        p->sr = (float)((c >> 16) & 0xFF) / 255.0f;
        p->sg = (float)((c >> 8) & 0xFF) / 255.0f;
        p->sb = (float)(c & 0xFF) / 255.0f;
    }
    return 2;
}

static int draw(const ov_gpu_vert_t* v, int ntri, int mode, uint32_t flags, uint32_t* us) {
    ov_gpu_draw_t d;
    d.target = s_frame; d.verts = v; d.tex = s_tex; d.zout = s_z; d.parts = 0; d.nparts = 0; d.fence = 0;
    d.target_pitch = W * 4; d.zout_pitch = W * 4; d.w = W; d.h = H;
    d.tw = TS; d.th = TS; d.layers = 4; d.mode = (uint16_t)mode;
    d.ntri = (uint32_t)ntri; d.flags = flags; d.gpu_us = 0;
    int r = ov_gpu_draw(&d);
    if (us) *us = d.gpu_us;
    return r;
}

static int s_fails;
static void verdict(const char* what, int ok) {
    put("  "); put(what); put(ok ? " — верно\n" : " — НЕ ТО\n");
    if (!ok) s_fails++;
}

// Сцена, три вызова; n_opaque/n_cut/n_blend — где начинаются части в s_v
static int s_ncut, s_nblend, s_ntri_opaque;
static int build(void) {
    int n = 0;
    n += sky(s_v + n * 3);
    const float floor_[20] = { -2, -1, 1, 0, 1,   2, -1, 1, 4, 1,   2, -1, 20, 4, 20,   -2, -1, 20, 0, 20 };
    n += quad(s_v + n * 3, floor_, 0, 1.0f, 0, 0);
    const float wall[20] = { -1, -1, 6, 0, 0,   1, -1, 6, 2, 0,   1, 1.5f, 6, 2, 2.5f,   -1, 1.5f, 6, 0, 2.5f };
    n += quad(s_v + n * 3, wall, 1, 0.6f, 0.5f, 0xFF0000);
    s_ntri_opaque = n;
    const float cut[20] = { -0.5f, 0, 4, 0, 0,   0.5f, 0, 4, 1, 0,   0.5f, 1, 4, 1, 1,   -0.5f, 1, 4, 0, 1 };
    s_ncut = quad(s_v + n * 3, cut, 2, 1.0f, 0, 0);
    n += s_ncut;
    const float glass[20] = { -0.3f, -1, 1.5f, 0, 0,   0.3f, -1, 1.5f, 1, 0,   0.3f, -0.7f, 1.5f, 1, 1,   -0.3f, -0.7f, 1.5f, 0, 1 };
    s_nblend = quad(s_v + n * 3, glass, 3, 1.0f, 0, 0);
    return n + s_nblend;
}

// ---------------------------------------------------------------- gputest vs
// Вершинный шейдер: вершины в координатах модели лежат в буферах GPU
// (ov_gpu_bo_create), GPU сам умножает их на матрицу, отсекает по ближней
// плоскости и переводит в пиксели. Сцена:
//   небо — треугольник на весь кадр прямо в координатах отсечения;
//   пол  — Y = -1 от Z = -2 (за камерой: его режет ближняя плоскость) до 30;
//   куб  — повёрнутый, с центром в (0, 0, 4), грани трёх слоёв и яркостей,
//          задние грани отбрасывает GPU.
// Ожидаемое считается лучами на процессоре (пересечение с кубом и полом),
// туман — по глубине, небо — по строке. Потом отказы, кадры без ожидания и скорость.
#define VS_NEAR 0.05f
#define VS_CZ   4.0f
#define VS_FS   3.0f             // туман: начало и 1/длина
#define VS_FI   0.125f

static float vs_sin(float x) {           // без libm: свести к [-pi, pi], ряд Тейлора
    const float pi = 3.14159265f;
    while (x > pi) x -= 2 * pi;
    while (x < -pi) x += 2 * pi;
    float x2 = x * x, t = x, r = x;
    for (int k = 1; k < 9; k++) { t *= -x2 / (float)((2 * k) * (2 * k + 1)); r += t; }
    return r;
}
static float vs_cos(float x) { return vs_sin(x + 1.57079633f); }

static float s_R[3][3];                  // поворот куба (модель -> вид)
static void vs_rot(float a, float b) {
    float ca = vs_cos(a), sa = vs_sin(a), cb = vs_cos(b), sb = vs_sin(b);
    // Ry(a) * Rx(b)
    s_R[0][0] = ca;  s_R[0][1] = sa * sb;  s_R[0][2] = sa * cb;
    s_R[1][0] = 0;   s_R[1][1] = cb;       s_R[1][2] = -sb;
    s_R[2][0] = -sa; s_R[2][1] = ca * sb;  s_R[2][2] = ca * cb;
}

// Грани куба: нормаль, «вправо» и «вверх» глазами смотрящего снаружи —
// вершины 0..3 = (-r-u, r-u, r+u, -r+u) идут против часовой на экране
static const float s_fn[6][3] = { {0,0,-1}, {0,0,1}, {1,0,0}, {-1,0,0}, {0,1,0}, {0,-1,0} };
static const float s_fr[6][3] = { {1,0,0}, {-1,0,0}, {0,0,1}, {0,0,-1}, {1,0,0}, {-1,0,0} };
static const float s_fu[6][3] = { {0,1,0}, {0,1,0}, {0,1,0}, {0,1,0}, {0,0,1}, {0,0,1} };
static const int   s_flayer[6] = { 0, 0, 1, 1, 2, 2 };
static const float s_fshade[6] = { 1.0f, 0.5f, 0.8f, 0.7f, 0.9f, 0.6f };
// Ночь и факелы (как в игре): у куба яркость max(shade * (1 - dark), glow);
// dark — из констант, glow — у граней слоя 1. Обычно оба 0
static float s_dark, s_glow1;
static float vs_shade(int f) {
    float sh = s_fshade[f] * (1.0f - s_dark), g = s_flayer[f] == 1 ? s_glow1 : 0.0f;
    return sh > g ? sh : g;
}
static const uint32_t s_vcol[3][2] = { { WHITE, BLUE }, { 0xE03020u, 0xF0D040u }, { 0x30A040u, 0x202020u } };
static uint32_t vs_texel(int layer, float u, float v, int* edge) {
    float fu = (u - (float)(int)u) * TS, fv = (v - (float)(int)v) * TS;
    if (fu < 0) fu += TS;
    if (fv < 0) fv += TS;
    int tx = (int)fu, ty = (int)fv;
    float eu = fu - (float)(tx & ~7), ev = fv - (float)(ty & ~7);
    *edge = eu < 0.5f || eu > 7.5f || ev < 0.5f || ev > 7.5f;      // у границы клетки — не сверяем
    return s_vcol[layer][((tx >> 3) ^ (ty >> 3)) & 1];
}

static ov_gpu_vsvert_t* s_vv;             // буфер вершин GPU
static ov_gpu_consts_t* s_vc;             // буфер констант GPU: [0] небо, [1] пол, [2..3] куб
static uint32_t* s_vt;                    // буфер текстур GPU
static uint32_t s_hvb, s_hcb, s_htx;
#define VS_SKY0  0
#define VS_FLOOR 3
#define VS_CUBE  9
#define VS_NV    51               // + треугольники замеров (VS_FULL)

static void vs_put(int i, float x, float y, float z, float u, float v, float shade, int layer) {
    ov_gpu_vsvert_t* o = &s_vv[i];
    o->x = x; o->y = y; o->z = z; o->glow = 0; o->u = u; o->v = v; o->shade = shade; o->layer = (float)layer;
}
static void vs_build(void) {
    vs_put(0, -1, -1, 1e-6f, 0, 0, 1, 0);                  // небо: уже в координатах отсечения
    vs_put(1,  3, -1, 1e-6f, 0, 0, 1, 0);
    vs_put(2, -1,  3, 1e-6f, 0, 0, 1, 0);
    // Пол: смотрим сверху, «вправо» = X, «вверх» = Z; u = X + 3, v = Z + 2
    const float fx[4] = { -3, 3, 3, -3 }, fz[4] = { -2, -2, 30, 30 };
    static const int idx[6] = { 0, 1, 2, 0, 2, 3 };
    for (int i = 0; i < 6; i++) {
        int k = idx[i];
        vs_put(VS_FLOOR + i, fx[k], -1, fz[k], fx[k] + 3, fz[k] + 2, 1.0f, 0);
    }
    // Куб: углы граней, u = 0..2, v = 2..0 (текстура повторяется дважды)
    const float sr[4] = { -1, 1, 1, -1 }, su[4] = { -1, -1, 1, 1 };
    for (int f = 0; f < 6; f++)
        for (int i = 0; i < 6; i++) {
            int k = idx[i];
            float p[3];
            for (int a = 0; a < 3; a++) p[a] = 0.5f * (s_fn[f][a] + sr[k] * s_fr[f][a] + su[k] * s_fu[f][a]);
            vs_put(VS_CUBE + f * 6 + i, p[0], p[1], p[2], sr[k] + 1, 1 - su[k], s_fshade[f], s_flayer[f]);
        }
}

static void vs_consts(ov_gpu_consts_t* c, int kind) {
    float* z = (float*)c;
    for (int i = 0; i < 32; i++) z[i] = 0;
    const float kx = 2 * F / W, ky = 2 * F / H;
    if (kind == 0) {                                       // небо: тождественная матрица, туман 1
        c->m[0][0] = 1; c->m[1][1] = 1; c->m[2][2] = 1; c->m[3][3] = 1;
        c->fog_start = 0; c->fog_inv = 1e6f; c->zk = 0; c->zb = 0;
    } else if (kind == 1) {                                // пол: только проекция
        c->m[0][0] = kx; c->m[1][1] = ky; c->m[2][3] = VS_NEAR; c->m[3][2] = 1;
        c->fog_start = VS_FS; c->fog_inv = VS_FI; c->zk = 1; c->zb = 0;
    } else {                                               // куб: проекция * сдвиг * поворот
        for (int a = 0; a < 3; a++) {
            c->m[0][a] = kx * s_R[0][a];
            c->m[1][a] = ky * s_R[1][a];
            c->m[3][a] = s_R[2][a];
        }
        c->m[2][3] = VS_NEAR; c->m[3][3] = VS_CZ;
        c->fog_start = VS_FS; c->fog_inv = VS_FI; c->zk = 1; c->zb = 0;
        c->dark = s_dark;
    }
    c->sky0[0] = 0.40f; c->sky0[1] = 0.60f; c->sky0[2] = 1.00f;
    c->sky_dy[0] = 0.50f / H; c->sky_dy[1] = 0.30f / H; c->sky_dy[2] = -0.20f / H;
}
static float vs_sat(float x) { return x < 0 ? 0 : x > 1 ? 1 : x; }
static uint32_t vs_sky(int py) {
    float y = (float)py + 0.5f;
    uint32_t r = (uint32_t)(vs_sat(0.40f + 0.50f * y / H) * 255 + 0.5f);
    uint32_t g = (uint32_t)(vs_sat(0.60f + 0.30f * y / H) * 255 + 0.5f);
    uint32_t b = (uint32_t)(vs_sat(1.00f - 0.20f * y / H) * 255 + 0.5f);
    return (r << 16) | (g << 8) | b;
}
static uint32_t vs_fogged(uint32_t tex, float shade, float w, int py) {
    float fog = vs_sat((w - VS_FS) * VS_FI);
    uint32_t sky = vs_sky(py), o = 0;
    for (int s = 0; s < 24; s += 8) {
        float c = (float)((tex >> s) & 0xFF) * shade, k = (float)((sky >> s) & 0xFF);
        c += (k - c) * fog;
        uint32_t q = (uint32_t)(c + 0.5f);
        o |= (q > 255 ? 255 : q) << s;
    }
    return o;
}

// Что должно быть в пикселе: 1 — куб, 2 — пол, 0 — небо, -1 — у края (не сверяем).
// col — цвет, w — глубина точки (для zout = 1/w)
static int vs_expect(int px, int py, uint32_t* col, float* wout) {
    const float dx = ((float)px + 0.5f - W * 0.5f) / F, dy = (H * 0.5f - ((float)py + 0.5f)) / F;
    // Луч вида t * (dx, dy, 1): t — глубина. В координаты куба: R^T * (p - (0, 0, CZ))
    float o[3], d[3];
    for (int a = 0; a < 3; a++) {
        o[a] = s_R[2][a] * -VS_CZ;
        d[a] = s_R[0][a] * dx + s_R[1][a] * dy + s_R[2][a];
    }
    float tmin = -1e30f, tmax = 1e30f;
    int axis = -1;
    for (int a = 0; a < 3; a++) {
        if (d[a] > -1e-9f && d[a] < 1e-9f) { if (o[a] < -0.5f || o[a] > 0.5f) tmax = -1; continue; }
        float t1 = (-0.5f - o[a]) / d[a], t2 = (0.5f - o[a]) / d[a];
        if (t1 > t2) { float t = t1; t1 = t2; t2 = t; }
        if (t1 > tmin) { tmin = t1; axis = a; }
        if (t2 < tmax) tmax = t2;
    }
    float tf = dy < -1e-6f ? -1.0f / dy : 1e30f;          // пол Y = -1
    float fxw = dx * tf;
    int floor_hit = tf < 1e29f && fxw > -3 && fxw < 3 && tf < 30;
    if (axis >= 0 && tmin < tmax && tmin > 0 && (!floor_hit || tmin < tf)) {
        float p[3];
        for (int a = 0; a < 3; a++) p[a] = o[a] + d[a] * tmin;
        int f = axis == 0 ? (d[0] > 0 ? 3 : 2) : axis == 1 ? (d[1] > 0 ? 5 : 4) : (d[2] > 0 ? 0 : 1);
        float sr = 2 * (p[0] * s_fr[f][0] + p[1] * s_fr[f][1] + p[2] * s_fr[f][2]);
        float su = 2 * (p[0] * s_fu[f][0] + p[1] * s_fu[f][1] + p[2] * s_fu[f][2]);
        if (sr < -0.94f || sr > 0.94f || su < -0.94f || su > 0.94f) return -1;
        if (tmax - tmin < 0.02f) return -1;                // луч чиркнул по ребру
        int edge;
        uint32_t t = vs_texel(s_flayer[f], sr + 1, 1 - su, &edge);
        if (edge) return -1;
        *col = vs_fogged(t, vs_shade(f), tmin, py);
        *wout = tmin;
        return 1;
    }
    if (axis >= 0 && tmin < tmax + 0.02f && tmax > -0.02f && tmin > 0) return -1;   // у силуэта куба
    if (floor_hit) {
        if (fxw < -2.95f || fxw > 2.95f || tf > 29.5f) return -1;
        int edge;
        uint32_t t = vs_texel(0, fxw + 3, tf + 2, &edge);
        if (edge) return -1;
        *col = vs_fogged(t, 1.0f, tf, py);
        *wout = tf;
        return 2;
    }
    if (tf < 1e29f && tf < 31) return -1;                  // у края пола
    *col = vs_sky(py);
    *wout = 0;
    return 0;
}

static uint32_t s_vs_cw;                  // OV_GPU_CW, если на этом GPU сторона граней обратная
static int vs_frame(uint32_t cube_slot, uint32_t flags, ov_gpu_frame_t* f) {
    flags |= s_vs_cw;
    // Как в игре: очистка глубины без пиксельного шейдера, сцена, потом небо —
    // только там, где глубина осталась от очистки (SKYLAST)
    static ov_gpu_cmd_t cmd[4];
    cmd[0].vb = s_hvb; cmd[0].first = VS_SKY0;  cmd[0].count = 3;  cmd[0].cb = s_hcb; cmd[0].cb_off = 0;
    cmd[0].mode = OV_GPU_ZCLEAR; cmd[0].cull = 0;
    cmd[3] = cmd[0];
    cmd[3].mode = OV_GPU_SKYLAST;
    cmd[1].vb = s_hvb; cmd[1].first = VS_FLOOR; cmd[1].count = 6;  cmd[1].cb = s_hcb; cmd[1].cb_off = 128;
    cmd[1].mode = OV_GPU_OPAQUE; cmd[1].cull = 1;
    cmd[2].vb = s_hvb; cmd[2].first = VS_CUBE;  cmd[2].count = 36; cmd[2].cb = s_hcb; cmd[2].cb_off = 128 * cube_slot;
    cmd[2].mode = OV_GPU_OPAQUE; cmd[2].cull = 1;
    f->target = s_frame; f->zout = s_z; f->cmds = cmd;
    f->target_pitch = W * 4; f->zout_pitch = W * 4;
    f->w = W; f->h = H; f->tw = TS; f->th = TS; f->layers = 3; f->pad0 = 0;
    f->tex = s_htx; f->tex_off = 0; f->ncmds = 4; f->flags = flags;
    f->gpu_us = f->map_us = f->gt_mhz = f->fence = 0; f->pad1 = 0;
    return ov_gpu_frame(f);
}

// Сверить кадр с лучами; что — куб, пол, небо и глубина
static void vs_check(const char* what) {
    int good[3] = { 0, 0, 0 }, bad[3] = { 0, 0, 0 }, zbad = 0, shown = 0;
    for (int py = 3; py < H - 3; py += 5)
        for (int px = 3; px < W - 3; px += 7) {
            uint32_t want;
            float w;
            int k = vs_expect(px, py, &want, &w);
            if (k < 0) continue;
            uint32_t got = s_frame[py * W + px] & 0xFFFFFF;
            if (near_rgb(got, want, 4)) good[k]++;
            else {
                bad[k]++;
                if (shown < 4) {
                    put("    ("); put_num(px); put(", "); put_num(py); put(") "); put(k == 1 ? "куб" : k == 2 ? "пол" : "небо");
                    put(": "); put_hex(got); put(", ждали "); put_hex(want); put("\n");
                    shown++;
                }
            }
            float z = s_z[py * W + px], zw = k ? 1.0f / w : 0.0f;
            float dz = z - zw;
            if (dz < 0) dz = -dz;
            if (dz > 1e-3f * (zw > 1 ? zw : 1)) zbad++;
        }
    put("  "); put(what); put(": куб "); put_num(good[1]); put("/"); put_num(good[1] + bad[1]);
    put(", пол "); put_num(good[2]); put("/"); put_num(good[2] + bad[2]);
    put(", небо "); put_num(good[0]); put("/"); put_num(good[0] + bad[0]);
    put(", глубина не та "); put_num(zbad); put("\n");
    verdict("куб: грани, текстуры, яркость, туман", bad[1] == 0 && good[1] > 200);
    verdict("пол: отсечение за камерой и перспектива", bad[2] == 0 && good[2] > 1000);
    verdict("небо по строкам пикселя", bad[0] == 0 && good[0] > 1000);
    verdict("глубина для программы = 1/w", zbad == 0);
}

// Сколько стоит проход по всему кадру разными способами (время самого GPU,
// среднее по 30 кадрам с ожиданием). По этим числам видно, что дорого в
// пиксельной работе: очистка, небо, текстура, вырезы, второй выход (глубина
// для программы) — и как это у старого пути (ov_gpu_draw)
static float s_zr[W * H];                // глубина, прочитанная ov_gpu_zread
#define VS_FULL 45                        // треугольник на весь экран, z = 0.5, клетка текстуры
static uint32_t vs_time(const ov_gpu_cmd_t* c, int n, uint32_t flags, int with_zout) {
    uint64_t sum = 0;
    for (int i = 0; i < 30; i++) {
        ov_gpu_frame_t f;
        vs_frame(2, 0, &f);
        f.cmds = c; f.ncmds = (uint32_t)n; f.flags = flags | s_vs_cw;
        if (!with_zout) f.zout = 0;
        if (ov_gpu_frame(&f) != 0) return 0;
        sum += f.gpu_us;
    }
    return (uint32_t)(sum / 30);
}
static uint32_t old_time(uint32_t mode) {
    static ov_gpu_vert_t v[6];
    sky(v);
    for (int i = 0; i < 6; i++)
        if (mode != OV_GPU_SKY) {
            v[i].z = 0.5f; v[i].fogw = 0; v[i].zk = 1;
            v[i].uw = v[i].x / 8.0f; v[i].vw = v[i].y / 8.0f;
        }
    uint64_t sum = 0;
    for (int i = 0; i < 30; i++) {
        ov_gpu_draw_t d;
        d.target = s_frame; d.verts = v; d.tex = s_vt; d.zout = s_z; d.parts = 0;
        d.target_pitch = W * 4; d.zout_pitch = W * 4;
        d.w = W; d.h = H; d.tw = TS; d.th = TS; d.layers = 3; d.mode = (uint16_t)mode;
        d.ntri = 2; d.flags = OV_GPU_CLEAR_DEPTH; d.gpu_us = 0; d.nparts = 0;
        d.map_us = 0; d.gt_mhz = 0; d.fence = 0;
        if (ov_gpu_draw(&d) != 0) return 0;
        sum += d.gpu_us;
    }
    return (uint32_t)(sum / 30);
}
static void vs_perf(void) {
    // Треугольник на весь экран в координатах отсечения, z = 0.5, клетка по экрану
    const float xs[3] = { -1, 3, -1 }, ys[3] = { -1, -1, 3 };
    for (int j = 0; j < 3; j++)
        vs_put(VS_FULL + j, xs[j], ys[j], 0.5f, (xs[j] + 1) * W / 16.0f, (1 - ys[j]) * H / 16.0f, 1.0f, 0);
    ov_gpu_consts_t* c = &s_vc[4];                         // как небо, но без тумана
    vs_consts(c, 0);
    c->fog_start = 0; c->fog_inv = 0; c->zk = 1; c->zb = 0;
    ov_gpu_cmd_t clr, skyc, full;
    clr.vb = s_hvb; clr.first = VS_SKY0; clr.count = 3; clr.cb = s_hcb; clr.cb_off = 0; clr.mode = OV_GPU_ZCLEAR; clr.cull = 0;
    skyc = clr; skyc.mode = OV_GPU_SKY;
    full = clr; full.first = VS_FULL; full.cb_off = 128 * 4; full.mode = OV_GPU_OPAQUE;
    ov_gpu_cmd_t l[2];
    put("Скорость проходов по кадру "); put_num(W); put("x"); put_num(H); put(", мкс GPU (новый путь / старый):\n");
    l[0] = clr;                                           put("  очистка глубины          "); put_num(vs_time(l, 1, 0, 1)); put("\n");
    l[0] = skyc;                                          put("  небо сразу (SKY)         "); put_num(vs_time(l, 1, 0, 1));
    put(" / "); put_num(old_time(OV_GPU_SKY)); put("\n");
    l[0] = clr; l[1] = clr; l[1].mode = OV_GPU_SKYLAST;   put("  очистка + небо в конце   "); put_num(vs_time(l, 2, 0, 1)); put("\n");
                                                          put("    то же без 2-го выхода  "); put_num(vs_time(l, 2, 0, 0)); put("\n");
    l[0] = full;                                          put("  текстура на весь кадр    "); put_num(vs_time(l, 1, OV_GPU_CLEAR_DEPTH, 1));
    put(" / "); put_num(old_time(OV_GPU_OPAQUE)); put("\n");
    l[0] = full;                                          put("    то же без 2-го выхода  "); put_num(vs_time(l, 1, OV_GPU_CLEAR_DEPTH, 0)); put("\n");
    l[0] = full; l[0].mode = OV_GPU_CUTOUT;               put("  вырезы на весь кадр      "); put_num(vs_time(l, 1, OV_GPU_CLEAR_DEPTH, 1));
    put(" / "); put_num(old_time(OV_GPU_CUTOUT)); put("\n");
    // Крошечный треугольник в углу: сколько стоит сама пачка без пиксельной работы
    for (int j = 0; j < 3; j++) {
        s_vv[VS_FULL + 3 + j] = s_vv[VS_FULL + j];
        s_vv[VS_FULL + 3 + j].x = s_vv[VS_FULL + j].x * 0.001f - 0.999f;
    }
    l[0] = full; l[0].first = VS_FULL + 3;               put("  пачка почти без пикселей "); put_num(vs_time(l, 1, 0, 1)); put("\n");
    // Чтение глубины процессором вместо второго выхода: квадрат 400x400 (рамка блока вблизи)
    {
        uint64_t t0 = ov_ms();
        int r = 0;
        for (int i = 0; i < 20; i++) {
            ov_gpu_zread_t z;
            z.out = s_zr; z.pitch = 400 * 4; z.x = 100; z.y = 100; z.w = 400; z.h = 400;
            z.swz = 0; z.pad = 0; z.used = 0; z.arb = 0; z.tilectl = 0; z.pad2 = 0;
            r |= ov_gpu_zread(&z);
        }
        put("  чтение глубины 400x400   "); put_num((int64_t)((ov_ms() - t0) * 50)); put(" мкс процессора (код "); put_num(r); put(")\n");
    }
}

// Глубина GPU в память программы (ov_gpu_zread): z-буфер в Y-тайлах ядро
// раскладывает само; перемешивание адресов (bit 6 ^= bit 9) включает или нет
// прошивка — проверяем оба и что выбрало ядро. Ожидаемое — z/w вершинного
// шейдера: у пола и куба VS_NEAR / w, у очищенного неба 1e-6
static void vs_zcheck(void) {
    static const uint16_t modes[3] = { 1, 2, 0 };
    static const char* names[3] = { "без перемешивания", "бит 9", "как решило ядро" };
    int ok_mode[3] = { 0, 0, 0 };
    for (int m = 0; m < 3; m++) {
        ov_gpu_zread_t z;
        z.out = s_zr; z.pitch = W * 4; z.x = 0; z.y = 0; z.w = W; z.h = H;
        z.swz = modes[m]; z.pad = 0; z.used = 0; z.arb = 0; z.tilectl = 0; z.pad2 = 0;
        for (int i = 0; i < W * H; i++) s_zr[i] = -1;
        int r = ov_gpu_zread(&z);
        int good = 0, bad = 0;
        if (r == 0)
            for (int py = 3; py < H - 3; py += 5)
                for (int px = 3; px < W - 3; px += 7) {
                    uint32_t want; float w;
                    int k = vs_expect(px, py, &want, &w);
                    if (k < 0) continue;
                    const float zw = k ? VS_NEAR / w : 1e-6f;
                    float d = s_zr[py * W + px] - zw;
                    if (d < 0) d = -d;
                    if (d <= 1e-3f * zw + 1e-9f) good++; else bad++;
                }
        put("  глубина GPU, "); put(names[m]); put(": код "); put_num(r); put(", верно "); put_num(good);
        put(" из "); put_num(good + bad);
        if (m == 2) { put(", взято "); put_num(z.used); put(", ARB_MODE "); put_hex(z.arb); put(", TILECTL "); put_hex(z.tilectl); }
        put("\n");
        ok_mode[m] = r == 0 && bad == 0 && good > 1000;
    }
    verdict("глубина GPU читается в память программы (как выбрало ядро)", ok_mode[2]);
    if (!ok_mode[2] && (ok_mode[0] || ok_mode[1]))
        put(ok_mode[0] ? "    -> подходит «без перемешивания»: ядро выбрало не то\n" : "    -> подходит «бит 9»: ядро выбрало не то\n");
}

static int vs_test(int frames) {
    put("Вершинный шейдер на GPU: буферы GPU, отсечение, перевод в экран, отбраковка\n");
    ov_gpu_bo_t bv, bc, bt;
    bv.size = 4096; bc.size = 4096; bt.size = 3 * TS * TS * 4;
    int r1 = ov_gpu_bo_create(&bv), r2 = ov_gpu_bo_create(&bc), r3 = ov_gpu_bo_create(&bt);
    put("  буферы GPU: "); put_num(r1); put(" "); put_num(r2); put(" "); put_num(r3);
    put(", вершины по "); put_hex((uint32_t)(bv.va >> 32)); put_hex((uint32_t)bv.va); put("\n");
    if (r1 || r2 || r3) { put("  не создались\n"); return 1; }
    s_vv = (ov_gpu_vsvert_t*)(uintptr_t)bv.va; s_hvb = bv.handle;
    s_vc = (ov_gpu_consts_t*)(uintptr_t)bc.va; s_hcb = bc.handle;
    s_vt = (uint32_t*)(uintptr_t)bt.va; s_htx = bt.handle;
    int zero = 1;
    for (int i = 0; i < 1024; i++) if (((uint32_t*)s_vv)[i]) zero = 0;
    verdict("новый буфер обнулён", zero);
    for (int l = 0; l < 3; l++)
        for (int y = 0; y < TS; y++)
            for (int x = 0; x < TS; x++)
                s_vt[l * TS * TS + y * TS + x] = 0xFF000000u | s_vcol[l][((x >> 3) ^ (y >> 3)) & 1];
    vs_build();
    vs_consts(&s_vc[0], 0);
    vs_consts(&s_vc[1], 1);

    // Диагностика по стадиям, от простой к сложной; каждая заливает экран
    // пурпуром, если дошла до пикселей:
    //   1. VS из номера вершины, без отсечения: нет буфера вершин и констант
    //   2. то же с отсечением (CLIP)
    //   3. позиция из буфера вершин, без констант (VF)
    //   4. обычный VS с константами — дальше, кадрами куба и пола
    // Первая не прошедшая стадия и есть место поломки
    // Стадии 0a/0b — та же пачка с выключенным VS: вершину в URB кладёт VF
    // (как в пути мира, который работает). Рисуют они, а 1 нет — виноват сам
    // VS (поток, запись в URB); не рисуют и они — перевод в экран (SF) или
    // пиксельный шейдер этой пачки
    static const struct { uint32_t flags; int vid; const char* name; const char* what; } diag[4] = {
        { OV_GPU_NOVS | OV_GPU_NOCLIP,   0, "0a", "без VS и без отсечения рисует (пурпур)" },
        { OV_GPU_NOVS,                   0, "0b", "без VS с отсечением рисует (пурпур)" },
        { OV_GPU_VID_VS | OV_GPU_NOCLIP, 1, "1",  "VS из номера вершины без отсечения рисует (пурпур)" },
        { OV_GPU_VID_VS,                 1, "2",  "VS из номера вершины с отсечением рисует (пурпур)" },
    };
    for (int k = 0; k < 4; k++) {
        static ov_gpu_cmd_t one;
        one.vb = s_hvb; one.first = diag[k].vid ? 0 : VS_SKY0; one.count = 3; one.cb = s_hcb; one.cb_off = 0;
        one.mode = OV_GPU_SKY; one.cull = 0;
        ov_gpu_frame_t pf;
        vs_frame(2, 0, &pf);
        for (int i = 0; i < W * H; i++) s_frame[i] = 0;
        pf.cmds = &one; pf.ncmds = 1; pf.flags = diag[k].flags;
        int r = ov_gpu_frame(&pf);
        uint32_t c = s_frame[(H / 2) * W + W / 2] & 0xFFFFFF, c0 = s_frame[W + 1] & 0xFFFFFF;
        put("  стадия "); put(diag[k].name); put(": код "); put_num(r); put(", центр "); put_hex(c);
        put(", угол "); put_hex(c0); put("\n");
        verdict(diag[k].what, r == 0 && near_rgb(c, 0xFF00FF, 4) && near_rgb(c0, 0xFF00FF, 4));
    }
    // 3. Без констант (позиция из буфера как есть, небо пурпурное)
    {
        static ov_gpu_cmd_t one;
        one.vb = s_hvb; one.first = VS_SKY0; one.count = 3; one.cb = s_hcb; one.cb_off = 0;
        one.mode = OV_GPU_SKY; one.cull = 0;
        ov_gpu_frame_t pf;
        vs_frame(2, 0, &pf);
        for (int i = 0; i < W * H; i++) s_frame[i] = 0;
        pf.cmds = &one; pf.ncmds = 1; pf.flags = OV_GPU_PASS_VS;
        int r = ov_gpu_frame(&pf);
        uint32_t c = s_frame[(H / 2) * W + W / 2] & 0xFFFFFF;
        put("  без констант: код "); put_num(r); put(", центр "); put_hex(c); put("\n");
        verdict("VS без констант рисует (пурпур)", r == 0 && near_rgb(c, 0xFF00FF, 4));
    }

    // 0. Сторона граней: кадр с отбраковкой; если в центре куба оказалась не
    // ближняя грань, а пол исчез — железо понимает сторону наоборот: повторить
    // с OV_GPU_CW и сказать об этом (тогда в ядре надо поменять FrontWinding)
    static const float ang[2][2] = { { 0.5f, 0.35f }, { 2.2f, -0.8f } };
    ov_gpu_frame_t f;
    {
        vs_rot(ang[0][0], ang[0][1]);
        vs_consts(&s_vc[2], 2);
        uint32_t want; float w;
        const int px = W / 2 + 3, py = H / 2 - 2, fy = H - 40;
        vs_expect(px, py, &want, &w);
        for (int i = 0; i < W * H; i++) s_frame[i] = 0;
        int r = vs_frame(2, 0, &f);
        if (r) { put("Кадр: код "); put_num(r); put("\n"); return 1; }
        int ok_c = near_rgb(s_frame[py * W + px], want, 4);
        int floor_gone = near_rgb(s_frame[fy * W + W / 2], vs_sky(fy), 4);
        if (!ok_c && floor_gone) {
            s_vs_cw = OV_GPU_CW;
            for (int i = 0; i < W * H; i++) s_frame[i] = 0;
            r = vs_frame(2, 0, &f);
            int ok2 = !r && near_rgb(s_frame[py * W + px], want, 4);
            put(ok2 ? "  ВНИМАНИЕ: этот GPU понимает сторону граней наоборот — дальше с OV_GPU_CW (поменять FrontWinding в igpu_vs.h)\n"
                    : "  отбраковка не сходится ни с одной стороной граней\n");
            if (!ok2) s_vs_cw = 0;
            s_fails++;
        }
    }

    // 1. Кадр: небо, пол, куб под двумя углами
    for (int a = 0; a < 2; a++) {
        vs_rot(ang[a][0], ang[a][1]);
        vs_consts(&s_vc[2], 2);
        for (int i = 0; i < W * H; i++) { s_frame[i] = 0; s_z[i] = -1; }
        int r = vs_frame(2, 0, &f);
        put("Кадр "); put_num(a + 1); put(": код "); put_num(r); put(", GPU "); put_num(f.gpu_us);
        put(" мкс, ядро "); put_num(f.map_us); put(" мкс, "); put_num(f.gt_mhz); put(" МГц\n");
        if (r) return 1;
        vs_check(a ? "угол 2" : "угол 1");
    }
    vs_zcheck();
    // Отбраковка: в центре куба — ближняя грань. Перевёрнутая отбраковка
    // показала бы изнутри дальнюю грань, а без неё всё равно победила бы ближняя (z)
    {
        uint32_t want; float w;
        int k = vs_expect(W / 2 + 3, H / 2 - 2, &want, &w);
        put("    центр куба: "); put_hex(s_frame[(H / 2 - 2) * W + W / 2 + 3] & 0xFFFFFF); put(", ждали "); put_hex(want); put("\n");
        if (k == 1 && !near_rgb(s_frame[(H / 2 - 2) * W + W / 2 + 3], want, 4))
            put("    (если там цвет дальней грани — отбрасываются не те грани: FrontWinding)\n");
    }

    // Ночь и факелы: вершина несёт свет факелов (glow, четвёртое слово), а
    // константы — насколько погасить небо (dark); яркость = max(shade * (1 -
    // dark), glow). Так игра рисует ночь, не перестраивая сетки мира
    {
        s_dark = 0.5f; s_glow1 = 0.75f;
        for (int f = 0; f < 6; f++)
            for (int i = 0; i < 6; i++) s_vv[VS_CUBE + f * 6 + i].glow = s_flayer[f] == 1 ? s_glow1 : 0.0f;
        vs_rot(ang[1][0], ang[1][1]);
        vs_consts(&s_vc[2], 2);
        for (int i = 0; i < W * H; i++) { s_frame[i] = 0; s_z[i] = -1; }
        int r = vs_frame(2, 0, &f);
        put("Ночь и факелы: код "); put_num(r); put("\n");
        if (r) return 1;
        vs_check("ночь");
        s_dark = 0.0f; s_glow1 = 0.0f;
        for (int k = 0; k < 36; k++) s_vv[VS_CUBE + k].glow = 0.0f;
        vs_consts(&s_vc[2], 2);
    }
    // 2. Отказы: чужой номер, вершины за концом буфера, константы не по 32,
    // неизвестный режим, текстуры за концом, уничтоженный буфер
    ov_gpu_cmd_t bad;
    bad.vb = s_hvb; bad.first = 0; bad.count = 3; bad.cb = s_hcb; bad.cb_off = 0; bad.mode = OV_GPU_OPAQUE; bad.cull = 0;
    ov_gpu_frame_t e;
    vs_frame(2, 0, &e);
    e.cmds = &bad; e.ncmds = 1;
    int q[6];
    bad.vb = 999;                   q[0] = ov_gpu_frame(&e); bad.vb = s_hvb;
    bad.first = 126; bad.count = 6; q[1] = ov_gpu_frame(&e); bad.first = 0; bad.count = 3;
    bad.cb_off = 16;                q[2] = ov_gpu_frame(&e); bad.cb_off = 0;
    bad.mode = 6;                   q[3] = ov_gpu_frame(&e); bad.mode = OV_GPU_OPAQUE;
    e.tex_off = 4096;               q[4] = ov_gpu_frame(&e); e.tex_off = 0;
    ov_gpu_bo_t tmp; tmp.size = 8192;
    int rt = ov_gpu_bo_create(&tmp), rd = rt ? -9 : ov_gpu_bo_destroy(tmp.handle);
    bad.cb = tmp.handle;            q[5] = ov_gpu_frame(&e); bad.cb = s_hcb;
    put("  отказы: "); for (int i = 0; i < 6; i++) { put_num(q[i]); put(" "); }
    put("(создать/убрать "); put_num(rt); put("/"); put_num(rd); put(")\n");
    verdict("чужой буфер, вершины и константы мимо, режим, текстуры, убранный буфер — всё -2",
            q[0] == -2 && q[1] == -2 && q[2] == -2 && q[3] == -2 && q[4] == -2 && q[5] == -2 && rd == 0);

    // 3. Вращение: кадры без ожидания, константы куба — в двух слотах по
    // очереди (слот переписывается, только когда его кадр пройден)
    uint64_t t0 = ov_ms(), gpu = 0, kern = 0;
    uint32_t fence[2] = { 0, 0 };
    for (int i = 0; i < frames; i++) {
        const int slot = 2 + (i & 1);
        if (fence[i & 1]) {
            int64_t us = ov_gpu_wait(fence[i & 1], 1000);
            if (us < 0) { put("кадр "); put_num(i); put(": ожидание "); put_num(us); put("\n"); return 1; }
            gpu += (uint64_t)us;
        }
        vs_rot(0.02f * (float)i, 0.013f * (float)i);
        vs_consts(&s_vc[slot], 2);
        int r = vs_frame((uint32_t)slot, OV_GPU_ASYNC, &f);
        if (r) { put("кадр "); put_num(i); put(" не нарисован: код "); put_num(r); put("\n"); return 1; }
        fence[i & 1] = f.fence;
        kern += f.map_us;
    }
    for (int k = 0; k < 2; k++) if (fence[k]) { int64_t us = ov_gpu_wait(fence[k], 1000); if (us > 0) gpu += (uint64_t)us; }
    put("  "); put_num(frames); put(" кадров вращения без ожидания: "); put_num((int64_t)(ov_ms() - t0));
    put(" мс, GPU в среднем "); put_num((int64_t)(gpu / (uint64_t)frames)); put(" мкс, ядро "); put_num((int64_t)(kern / (uint64_t)frames));
    put(" мкс на кадр\n");
    // Последний кадр ещё раз сверить: после сотен пачек всё на месте
    vs_rot(0.02f * (float)(frames - 1), 0.013f * (float)(frames - 1));
    vs_check("последний кадр");
    vs_perf();
    ov_gpu_bo_destroy(s_hvb); ov_gpu_bo_destroy(s_hcb); ov_gpu_bo_destroy(s_htx);
    put(s_fails ? "ЕСТЬ ОШИБКИ\n" : "Всё верно\n");
    return s_fails != 0;
}

int main(void) {
    char arg[32];
    ov_get_arg(arg, sizeof arg);
    int frames = 0, vs = arg[0] == 'v' && arg[1] == 's';
    const char* num = arg + (vs ? 2 : 0);
    while (*num == ' ') num++;
    for (int i = 0; num[i] >= '0' && num[i] <= '9'; i++) frames = frames * 10 + (num[i] - '0');
    if (frames <= 0) frames = vs ? 600 : 100;
    if (!ov_gpu_available()) { put("GPU для рисования нет (нужна Intel HD Haswell)\n"); return 0; }
    if (vs) return vs_test(frames);
    // Слои: 0 шахматка, 1 шахматка (стена), 2 решётка (синие клетки прозрачны), 3 зелёное стекло
    for (int y = 0; y < TS; y++)
        for (int x = 0; x < TS; x++) {
            uint32_t c = checker(x, y);
            s_tex[0 * TS * TS + y * TS + x] = 0xFF000000u | c;
            s_tex[1 * TS * TS + y * TS + x] = 0xFF000000u | c;
            s_tex[2 * TS * TS + y * TS + x] = c == BLUE ? 0x00000000u : 0xFF000000u | WHITE;
            s_tex[3 * TS * TS + y * TS + x] = 0x8000FF00u;
        }
    build();
    for (int i = 0; i < W * H; i++) { s_frame[i] = 0; s_z[i] = -1.0f; }
    const int cx = W / 2, cy = H / 2;

    // 1. Непрозрачное: небо, пол, стена
    uint32_t us1, us2, us3;
    int r = draw(s_v, s_ntri_opaque, OV_GPU_OPAQUE, OV_GPU_CLEAR_DEPTH, &us1);
    put("Непрозрачное: код "); put_num(r); put(", GPU "); put_num(us1); put(" мкс\n");
    if (r) return 1;
    uint32_t sky_top = s_frame[2 * W + 5] & 0xFFFFFF;
    verdict("небо вверху (туман 1, цвет вершин)", near_rgb(sky_top, SKY_TOP, 4));
    uint32_t wl = s_frame[(cy - 20) * W + cx] & 0xFFFFFF;
    int fog_ok = near_rgb(wl, mix(mix(WHITE, 0.6f, 0, 0), 0.5f, 0xFF0000, 0.5f), 4) ||
                 near_rgb(wl, mix(mix(BLUE, 0.6f, 0, 0), 0.5f, 0xFF0000, 0.5f), 4);
    put("    стена "); put_hex(wl); put("\n");
    verdict("туман на стене (яркость 0.6, туман 0.5 к красному)", fog_ok);
    uint32_t zp = s_frame[(cy + 40) * W + cx] & 0xFFFFFF;
    verdict("z-буфер (стена за полом)", near_rgb(zp, mix(mix(WHITE, 0.6f, 0, 0), 0.5f, 0xFF0000, 0.5f), 4) ||
                                        near_rgb(zp, mix(mix(BLUE, 0.6f, 0, 0), 0.5f, 0xFF0000, 0.5f), 4));
    int good = 0, bad = 0;
    for (int py = cy + 30; py < H - 4; py += 7)
        for (int px = 8; px < W - 8; px += 23) {
            float Z = F / ((float)py + 0.5f - (float)cy), X = ((float)px + 0.5f - (float)cx) * Z / F;
            if (X < -1.95f || X > 1.95f || Z < 1.05f) continue;
            float sxo = (float)px + 0.5f - (float)cx;            // закрыто стеной на экране
            if (Z > 5.9f && sxo > -F * 1.1f / 6.0f && sxo < F * 1.1f / 6.0f) continue;
            float u = X + 2, v = Z;
            float fu = (u - (float)(int)u) * TS, fv = (v - (float)(int)v) * TS;
            int tx = (int)fu, ty = (int)fv;
            float eu = fu - (float)(tx & ~7), ev = fv - (float)(ty & ~7);
            if (eu < 0.5f || eu > 7.5f || ev < 0.5f || ev > 7.5f) continue;
            if (near_rgb(s_frame[py * W + px], checker(tx, ty), 3)) good++; else bad++;
        }
    put("    пол: верно "); put_num(good); put(", не то "); put_num(bad); put("\n");
    verdict("текстура пола (слой 0, перспектива)", bad == 0 && good > 100);
    // Глубина для программы: небо 0, стена 1/6, пол 1/Z
    float zs = s_z[2 * W + 5], zw = s_z[(cy - 20) * W + cx];
    int fy = cy + 200;
    float zf = s_z[fy * W + cx + 100], zf_want = ((float)fy + 0.5f - (float)cy) / F;
    int zok = zs == 0.0f && zw > 1.0f / 6.0f - 1e-4f && zw < 1.0f / 6.0f + 1e-4f &&
              zf > zf_want - 1e-3f && zf < zf_want + 1e-3f;
    put("    глубина: небо "); put_num((int64_t)(zs * 10000)); put(", стена "); put_num((int64_t)(zw * 10000));
    put(" (ждали 1667), пол "); put_num((int64_t)(zf * 10000)); put(" (ждали "); put_num((int64_t)(zf_want * 10000)); put(") x 1/10000\n");
    verdict("глубина для программы (второй выход шейдера)", zok);

    // 2. Вырезы: решётка перед стеной; в прозрачных клетках — то, что было
    for (int i = 0; i < W * H; i++) s_saved[i] = s_frame[i];
    r = draw(s_v + s_ntri_opaque * 3, s_ncut, OV_GPU_CUTOUT, 0, &us2);
    put("Вырезы: код "); put_num(r); put(", GPU "); put_num(us2); put(" мкс\n");
    if (r) return 1;
    int ax = cx - 25, ay = cy - 25, bx = cx + 25;          // белая клетка и дырка
    verdict("решётка: непрозрачная клетка белая", near_rgb(s_frame[ay * W + ax], WHITE, 3));
    verdict("решётка: в дырке видна стена", (s_frame[ay * W + bx] & 0xFFFFFF) == (s_saved[ay * W + bx] & 0xFFFFFF));

    // 3. Смешивание: зелёное стекло с альфой 0.5 перед полом
    for (int i = 0; i < W * H; i++) s_saved[i] = s_frame[i];
    r = draw(s_v + (s_ntri_opaque + s_ncut) * 3, s_nblend, OV_GPU_BLEND, 0, &us3);
    put("Смешивание: код "); put_num(r); put(", GPU "); put_num(us3); put(" мкс\n");
    if (r) return 1;
    int gy = cy + 227;
    uint32_t want = mix(0x00FF00, 128.0f / 255.0f, s_saved[gy * W + cx], 1.0f - 128.0f / 255.0f);
    put("    стекло "); put_hex(s_frame[gy * W + cx] & 0xFFFFFF); put(", ждали "); put_hex(want); put("\n");
    verdict("стекло: половина зелёного и половина пола", near_rgb(s_frame[gy * W + cx], want, 4));
    float zg = s_z[gy * W + cx], zg_want = ((float)gy + 0.5f - (float)cy) / F;
    verdict("стекло не пишет глубину (под ним — пол)", zg > zg_want - 1e-3f && zg < zg_want + 1e-3f);

    // 4. Чужая память — ядро должно отказать
    ov_gpu_draw_t e;
    e.target = (uint32_t*)0xFFFF800000100000ULL; e.verts = s_v; e.tex = s_tex; e.zout = 0;
    e.parts = 0; e.nparts = 0; e.fence = 0;
    e.target_pitch = W * 4; e.zout_pitch = 0; e.w = W; e.h = H; e.tw = TS; e.th = TS; e.layers = 4; e.mode = 0;
    e.ntri = 2; e.flags = 0; e.gpu_us = 0;
    int r1 = ov_gpu_draw(&e);
    e.target = s_frame; e.verts = (const ov_gpu_vert_t*)0x1000;
    int r2 = ov_gpu_draw(&e);
    e.verts = s_v; e.layers = 5000;
    int r3 = ov_gpu_draw(&e);
    put("  отказы: "); put_num(r1); put(" "); put_num(r2); put(" "); put_num(r3); put("\n");
    verdict("кадр в ядре, вершины по пустому адресу, 5000 слоёв — всё -2", r1 == -2 && r2 == -2 && r3 == -2);

    // 5. Скорость и выносливость: три вызова кадра, frames раз (аргумент,
    // по умолчанию 100): зависание вырезов было случайным, его ловят долго
    uint64_t t0 = ov_ms(), gpu = 0;
    for (int i = 0; i < frames; i++) {
        int ra = draw(s_v, s_ntri_opaque, OV_GPU_OPAQUE, OV_GPU_CLEAR_DEPTH, &us1);
        int rb = ra ? ra : draw(s_v + s_ntri_opaque * 3, s_ncut, OV_GPU_CUTOUT, 0, &us2);
        int rc = rb ? rb : draw(s_v + (s_ntri_opaque + s_ncut) * 3, s_nblend, OV_GPU_BLEND, 0, &us3);
        if (ra || rb || rc) {
            put("кадр "); put_num(i); put(" не нарисован: ");
            put(ra ? "непрозрачное" : rb ? "вырезы" : "смешивание"); put(", код "); put_num(ra ? ra : rb ? rb : rc); put("\n");
            return 1;
        }
        gpu += us1 + us2 + us3;
    }
    put("  "); put_num(frames); put(" кадров "); put_num(W); put("x"); put_num(H); put(" (3 вызова): "); put_num((int64_t)(ov_ms() - t0));
    put(" мс всего, GPU в среднем "); put_num((int64_t)(gpu / (uint64_t)frames)); put(" мкс на кадр\n");
    put(s_fails ? "ЕСТЬ ОШИБКИ\n" : "Всё верно\n");
    return s_fails != 0;
}
