// =============================================================================
// icons.cpp — значки блоков и предметов (см. icons.h).
// =============================================================================

#include "icons.h"
#include "items.h"
#include "libui/libui_ll.h"

namespace icons {

namespace {

ov::Renderer* g_r = nullptr;

struct Icon {
    uint16_t id = 0;
    int size = 0;
    uint32_t* px = nullptr;         // 0 — прозрачно (цвет никогда не равен нулю: см. ниже)
};
const int CACHE = 96;
Icon g_cache[CACHE];
int g_next = 0;

uint32_t shade(uint32_t c, int k) {           // k/256
    uint32_t r = (((c >> 16) & 255) * (uint32_t)k) >> 8;
    uint32_t g = (((c >> 8) & 255) * (uint32_t)k) >> 8;
    uint32_t b = ((c & 255) * (uint32_t)k) >> 8;
    return 0xFF000000u | (r << 16) | (g << 8) | b;
}

uint32_t texel(int tex, float u, float v) {
    int w = 0, h = 0;
    const uint32_t* px = g_r->texturePixels(tex, &w, &h);
    if (!px) return 0xFFFF00FFu;
    int x = (int)(u * (float)w), y = (int)(v * (float)h);
    if (x < 0) x = 0; else if (x >= w) x = w - 1;
    if (y < 0) y = 0; else if (y >= h) y = h - 1;
    return px[y * w + x];
}

// Кубик: углы проекции (ось Y вниз), грань — начало и два ребра
void build_block(Icon& ic, uint8_t b) {
    const int N = ic.size;
    const BlockInfo& bi = BLOCKS[b];
    // Куб с ребром 1: полуширина 0.707, полувысота ромба верха 0.354,
    // вертикальное ребро 0.866 — вписываем всё в 0.95 высоты значка
    const float k = 0.95f * (float)N / 1.573f;
    const float hw = 0.7071f * k, q = 0.3536f * k, e = 0.866f * k;
    const float cx = (float)N * 0.5f, top = ((float)N - (2.0f * q + e)) * 0.5f;
    struct V { float x, y; };
    const V T = { cx, top }, L = { cx - hw, top + q }, R = { cx + hw, top + q }, C = { cx, top + 2 * q };
    const V BL = { cx - hw, top + q + e }, B = { cx, top + 2 * q + e };
    struct Face { V o, a, b; int tex; int light; };
    const Face faces[3] = {
        { L, { T.x - L.x, T.y - L.y }, { C.x - L.x, C.y - L.y }, bi.top, 256 },        // верх
        { L, { C.x - L.x, C.y - L.y }, { BL.x - L.x, BL.y - L.y }, bi.facing < 4 ? bi.front : bi.side, 204 },   // левая (у печи — перёд)
        { C, { R.x - C.x, R.y - C.y }, { B.x - C.x, B.y - C.y }, bi.side, 150 },       // правая
    };
    // Стекло и листва — по альфе текстуры: прозрачные пиксели значка пусты
    for (int y = 0; y < N; y++)
        for (int x = 0; x < N; x++) {
            float px = (float)x + 0.5f, py = (float)y + 0.5f;
            uint32_t out = 0;
            for (int f = 0; f < 3 && !out; f++) {
                const Face& fc = faces[f];
                float det = fc.a.x * fc.b.y - fc.a.y * fc.b.x;
                float dx = px - fc.o.x, dy = py - fc.o.y;
                float u = (dx * fc.b.y - dy * fc.b.x) / det;
                float v = (fc.a.x * dy - fc.a.y * dx) / det;
                if (u < 0.0f || u >= 1.0f || v < 0.0f || v >= 1.0f) continue;
                uint32_t c = texel(fc.tex, u, v);
                uint32_t a = c >> 24;
                if (a < 40) { out = 1; break; }              // дырка в грани: дальше не ищем
                out = shade(c, fc.light);
            }
            ic.px[y * N + x] = out == 1 ? 0 : out;
        }
}

void build_item(Icon& ic, uint16_t id) {
    const int N = ic.size;
    // Не куб (факел) — плоская картинка его текстуры, как у предметов
    const int tex = item_is_block(id) ? BLOCKS[id].side : item_texture(id);
    for (int y = 0; y < N; y++)
        for (int x = 0; x < N; x++) {
            uint32_t c = texel(tex, ((float)x + 0.5f) / (float)N, ((float)y + 0.5f) / (float)N);
            ic.px[y * N + x] = (c >> 24) >= 128 ? (0xFF000000u | c) : 0;
        }
}

const Icon* get(uint16_t id, int size) {
    for (int i = 0; i < CACHE; i++)
        if (g_cache[i].id == id && g_cache[i].size == size) return &g_cache[i];
    Icon& ic = g_cache[g_next];
    g_next = (g_next + 1) % CACHE;
    if (ic.size != size) { delete[] ic.px; ic.px = new uint32_t[size * size]; }
    ic.id = id;
    ic.size = size;
    if (item_is_block(id) && BLOCKS[id].shape == SHAPE_CUBE) build_block(ic, (uint8_t)id);
    else build_item(ic, id);
    return &ic;
}

} // namespace

void init(ov::Renderer* r) { g_r = r; }

void draw(ui_win_t* w, int x, int y, int size, uint16_t id) {
    if (!g_r || !item_valid(id) || size <= 0) return;
    const Icon* ic = get(id, size);
    uint32_t* fb = ui_pixels(w);
    int W = ui_width(w), H = ui_height(w);
    for (int j = 0; j < size; j++) {
        int yy = y + j;
        if (yy < 0 || yy >= H) continue;
        const uint32_t* src = ic->px + j * size;
        uint32_t* dst = fb + yy * W;
        for (int i = 0; i < size; i++) {
            int xx = x + i;
            if (src[i] && xx >= 0 && xx < W) dst[xx] = src[i] & 0xFFFFFF;
        }
    }
}

void slot(ui_win_t* w, int x, int y, int size, uint16_t id, int count, int wear) {
    if (!item_valid(id) || count <= 0) return;
    draw(w, x, y, size, id);
    const int dur = item_durability(id);
    if (dur > 0 && wear > 0) {
        // 13 x 2 пикселя значка у нижнего края: чёрная подложка, сверху цветная
        // часть по остатку прочности — от зелёного к красному
        const int p = size / 16 > 0 ? size / 16 : 1;
        const float left = 1.0f - (float)wear / (float)dur;
        const int bw = 13 * p, filled = (int)(left * 13.0f + 0.5f) * p;
        const int bx = x + 2 * p, by = y + 13 * p;
        ui_fill(w, bx, by, bw, 2 * p, 0x000000);
        const uint32_t r = (uint32_t)((1.0f - left) * 255.0f), g = (uint32_t)(left * 255.0f);
        if (filled > 0) ui_fill(w, bx, by, filled, p, (r << 16) | (g << 8));
    }
    if (count > 1) {
        char t[8];
        ui_itoa(count, t);
        int tw = ui_text_width(t);
        int tx = x + size - tw + 1, ty = y + size - UI_FONT_H + 3;
        ui_text(w, tx + 1, ty + 1, t, 0x3A3A3A);
        ui_text(w, tx, ty, t, 0xFFFFFF);
    }
}

// ------------------------------------------------------------ предпросмотр
namespace {
ui_win_t* s_pw = nullptr;
int s_px = 0, s_py = 0, s_pww = 0, s_phh = 0, s_fx = 0, s_fy = 0;
float* s_pz = nullptr;
int s_pzcap = 0;
}

void preview_begin(ui_win_t* w, int x, int y, int ww, int hh, int foot_x, int foot_y) {
    s_pw = w; s_px = x; s_py = y; s_pww = ww; s_phh = hh; s_fx = foot_x; s_fy = foot_y;
    if (ww <= 0 || hh <= 0) { s_pw = nullptr; return; }
    if (ww * hh > s_pzcap) {
        delete[] s_pz;
        s_pzcap = ww * hh;
        s_pz = new float[s_pzcap];
    }
    for (int i = 0; i < ww * hh; i++) s_pz[i] = 1e30f;
}

// Треугольник модели: в ортографии барицентрика по экрану — она же по
// поверхности, так что u, v и яркость — без деления на w
void preview_model(const Model& m, const Model::Pose& pose, const ov::Mat4& base) {
    if (!s_pw || !g_r) return;
    uint32_t* px = ui_pixels(s_pw);
    const int W = ui_width(s_pw), H = ui_height(s_pw);
    for (int pi = 0; pi < m.parts(); pi++) {
        if (pose.hide[pi]) continue;
        const ov::Mesh& mesh = m.part(pi).mesh;
        const ov::Mat4 M = m.part_matrix(base, pose, pi);
        for (int fi = 0; fi < mesh.nf; fi++) {
            const ov::Face& f = mesh.f[fi];
            int tw = 0, th = 0;
            const uint32_t* tex = g_r->texturePixels(f.tex, &tw, &th);
            if (!tex) continue;
            const ov::Vertex* vv[3] = { &mesh.v[f.a], &mesh.v[f.b], &mesh.v[f.c] };
            float sx[3], sy[3], sz[3];
            for (int k = 0; k < 3; k++) {
                ov::Vec4 c = M * ov::Vec4(vv[k]->pos.x, vv[k]->pos.y, vv[k]->pos.z, 1.0f);
                sx[k] = (float)s_fx - c.x;               // смотрим на перёд модели (-Z): её +X — слева
                sy[k] = (float)s_fy - c.y;
                sz[k] = c.z;
            }
            const float area = (sx[1] - sx[0]) * (sy[2] - sy[0]) - (sx[2] - sx[0]) * (sy[1] - sy[0]);
            if (area > -1e-6f && area < 1e-6f) continue;
            const float ia = 1.0f / area;
            int x0 = (int)(sx[0] < sx[1] ? (sx[0] < sx[2] ? sx[0] : sx[2]) : (sx[1] < sx[2] ? sx[1] : sx[2]));
            int x1 = (int)(sx[0] > sx[1] ? (sx[0] > sx[2] ? sx[0] : sx[2]) : (sx[1] > sx[2] ? sx[1] : sx[2])) + 1;
            int y0 = (int)(sy[0] < sy[1] ? (sy[0] < sy[2] ? sy[0] : sy[2]) : (sy[1] < sy[2] ? sy[1] : sy[2]));
            int y1 = (int)(sy[0] > sy[1] ? (sy[0] > sy[2] ? sy[0] : sy[2]) : (sy[1] > sy[2] ? sy[1] : sy[2])) + 1;
            if (x0 < s_px) x0 = s_px;
            if (y0 < s_py) y0 = s_py;
            if (x1 > s_px + s_pww) x1 = s_px + s_pww;
            if (y1 > s_py + s_phh) y1 = s_py + s_phh;
            for (int y = y0; y < y1; y++) {
                if (y < 0 || y >= H) continue;
                for (int x = x0; x < x1; x++) {
                    if (x < 0 || x >= W) continue;
                    const float qx = (float)x + 0.5f, qy = (float)y + 0.5f;
                    float b1 = ((qx - sx[0]) * (sy[2] - sy[0]) - (sx[2] - sx[0]) * (qy - sy[0])) * ia;
                    float b2 = ((sx[1] - sx[0]) * (qy - sy[0]) - (qx - sx[0]) * (sy[1] - sy[0])) * ia;
                    float b0 = 1.0f - b1 - b2;
                    if (b0 < 0.0f || b1 < 0.0f || b2 < 0.0f) continue;
                    float z = b0 * sz[0] + b1 * sz[1] + b2 * sz[2];
                    float& zb = s_pz[(y - s_py) * s_pww + (x - s_px)];
                    if (z >= zb) continue;
                    float u = b0 * vv[0]->uv.x + b1 * vv[1]->uv.x + b2 * vv[2]->uv.x;
                    float v = b0 * vv[0]->uv.y + b1 * vv[1]->uv.y + b2 * vv[2]->uv.y;
                    int tx = (int)(u * (float)tw), ty = (int)(v * (float)th);
                    tx = tx < 0 ? 0 : (tx >= tw ? tw - 1 : tx);
                    ty = ty < 0 ? 0 : (ty >= th ? th - 1 : ty);
                    uint32_t c = tex[ty * tw + tx];
                    if ((c >> 24) < 128) continue;              // вырез (прорезь шлема)
                    float sh = b0 * vv[0]->shade + b1 * vv[1]->shade + b2 * vv[2]->shade;
                    int k = (int)(sh * 256.0f);
                    uint32_t r = ((c >> 16) & 255) * (uint32_t)k >> 8, g = ((c >> 8) & 255) * (uint32_t)k >> 8, b = (c & 255) * (uint32_t)k >> 8;
                    zb = z;
                    px[y * W + x] = (r > 255 ? 255 : r) << 16 | (g > 255 ? 255 : g) << 8 | (b > 255 ? 255 : b);
                }
            }
        }
    }
}

} // namespace icons
