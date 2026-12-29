// =============================================================================
// mesher.cpp — построение сеток чанка (см. mesher.h).
// =============================================================================

#include "mesher.h"
#include "blocks.h"

using namespace cfg;
using ov::Vec2;
using ov::Vec3;

void SectionMesh::grow(int vcap, int fcap) {
    delete[] v;
    delete[] f;
    if (vcap > 65532) vcap = 65532;                 // номера вершин в Face — 16 бит
    v = new ov::Vertex[vcap];
    f = new ov::Face[fcap];
    cap_v = vcap;
    cap_f = fcap;
    nv = nf = 0;
    mesh = ov::Mesh();
    for (int d = 0; d < 6; d++) dir[d] = ov::Mesh();
}

void SectionMesh::release() {
    delete[] v;
    delete[] f;
    v = nullptr;
    f = nullptr;
    cap_v = cap_f = nv = nf = 0;
    mesh = ov::Mesh();
    for (int d = 0; d < 6; d++) dir[d] = ov::Mesh();
}

// Таблица яркости: f = уровень / 15, b = f / (3 - 2f) — середина темнее
// линейной, как у света Minecraft; ниже 4 % не бывает (совсем чёрное некрасиво)
float light_curve(int q4) {
    if (q4 < 0) q4 = 0;
    if (q4 > 60) q4 = 60;
    float f = (float)q4 / 60.0f;
    return 0.04f + 0.96f * f / (3.0f - 2.0f * f);
}

// Номера содержимого сеток (SectionMesh::gen); 0 не бывает
static uint32_t s_mesh_gen = 0;

namespace mesher {

namespace {

struct Dir {
    int n[3], u[3], r[3];
    float light;            // грани по сторонам света темнее верха: объём без источников
};
// +X, -X, +Y, -Y, +Z, -Z. r = u x n: обход bl, br, tr, tl — против часовой снаружи
const Dir DIRS[6] = {
    { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, -1 }, 0.80f },
    { { -1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 }, 0.80f },
    { { 0, 1, 0 }, { 0, 0, -1 }, { 1, 0, 0 }, 1.00f },
    { { 0, -1, 0 }, { 0, 0, 1 }, { 1, 0, 0 }, 0.50f },
    { { 0, 0, 1 }, { 0, 1, 0 }, { 1, 0, 0 }, 0.68f },
    { { 0, 0, -1 }, { 0, 1, 0 }, { -1, 0, 0 }, 0.68f },
};
// Сторона печи/двери (0 -Z, 1 +X, 2 +Z, 3 -X) -> номер в DIRS
const int SIDE_DIR[4] = { 5, 0, 4, 1 };
const int CORNER[4][2] = { { -1, -1 }, { 1, -1 }, { 1, 1 }, { -1, 1 } };   // (знак r, знак u)
const float CORNER_UV[4][2] = { { 0, 1 }, { 1, 1 }, { 1, 0 }, { 0, 0 } };
const float AO_LEVEL[4] = { 0.50f, 0.68f, 0.84f, 1.0f };

struct Tables {
    bool opaque[256];       // закрывает грань соседа
    bool occl[256];         // затеняет углы
    uint8_t op[256];        // сколько света гасит: 15 — не пропускает
    uint8_t em[256];        // светит сам
    uint8_t shape[256];
    float curve[61];
    Tables() {
        for (int i = 0; i < 256; i++) { opaque[i] = false; occl[i] = false; op[i] = 15; em[i] = 0; shape[i] = SHAPE_CUBE; }
        for (int i = 0; i < BLOCK_COUNT; i++) {
            const BlockInfo& b = BLOCKS[i];
            const bool cube = b.shape == SHAPE_CUBE;
            opaque[i] = b.opaque && cube && !is_water((uint8_t)i);
            occl[i] = b.solid && cube && i != GLASS;
            op[i] = opaque[i] ? 15 : (i == LEAVES ? 1 : (is_water((uint8_t)i) ? 2 : 0));
            em[i] = b.light;
            shape[i] = b.shape;
        }
        for (int q = 0; q <= 60; q++) curve[q] = light_curve(q);
    }
};
// Глобальный объект: строится в ovcxx_init при запуске, а не при первом
// вызове — первый вызов может прийти сразу с нескольких ядер, а статики
// внутри функций у нас без защиты (-fno-threadsafe-statics)
const Tables g_tables;
inline const Tables& tables() { return g_tables; }

inline bool face_visible(uint8_t b, uint8_t n, const Tables& t) {
    // Вода видна с воздуха и с прозрачных фигур (факел, дверь), а сбоку — и
    // над более низким течением
    if (b == WATER) return is_water(n) ? (n != WATER && n != WATER_FALL) : !t.opaque[n];
    if (n == b && !t.opaque[b]) return false;           // листва к листве, стекло к стеклу
    return !t.opaque[n];
}

// ------------------------------------------------------------ свет
// Область: x, z от -LP до CHUNK+LP-1, вся высота. Соседа нет — камень (темно)
void fill_region(const Chunk* const nb[3][3], MeshScratch& s) {
    const int LP = MeshScratch::LP;
    for (int z = -LP; z < CHUNK + LP; z++)
        for (int x = -LP; x < CHUNK + LP; x++) {
            int dx = x < 0 ? -1 : (x >= CHUNK ? 1 : 0);
            int dz = z < 0 ? -1 : (z >= CHUNK ? 1 : 0);
            const Chunk* ch = nb[dz + 1][dx + 1];
            uint8_t* dst = &s.lb[MeshScratch::li(x, 0, z)];
            const int step = MeshScratch::LX * MeshScratch::LX;
            if (!ch) {
                for (int y = 0; y < WORLD_H; y++) dst[y * step] = STONE;
                continue;
            }
            const uint8_t* src = &ch->blocks[Chunk::index(x - dx * CHUNK, 0, z - dz * CHUNK)];
            for (int y = 0; y < WORLD_H; y++) dst[y * step] = src[y * CHUNK * CHUNK];
        }
}

// Растекание из очереди: соседу — свет минус 1 минус его гашение. ch = 4 — небо
// (старшие 4 бита), 0 — факелы. Очередь — кольцо: переполнится — свет чуть беднее
void spread(MeshScratch& s, uint32_t head, uint32_t tail, int ch, const Tables& t) {
    const int LX = MeshScratch::LX, LY = MeshScratch::LY;
    const uint32_t QM = MeshScratch::QN - 1;
    while (head != tail) {
        uint32_t e = s.q[head & QM];
        head++;
        int x = (int)(e & 63), z = (int)((e >> 6) & 63), y = (int)(e >> 12);
        int i = (y * LX + z) * LX + x;
        int L = (s.lt[i] >> ch) & 15;
        if (L <= 1) continue;
        static const int D6[6][3] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };
        for (int k = 0; k < 6; k++) {
            int nx = x + D6[k][0], ny = y + D6[k][1], nz = z + D6[k][2];
            if (nx < 0 || nz < 0 || ny < 0 || nx >= LX || nz >= LX || ny >= LY) continue;
            int j = (ny * LX + nz) * LX + nx;
            int o = t.op[s.lb[j]];
            if (o >= 15) continue;
            int nl = L - 1 - o;
            if (nl <= ((s.lt[j] >> ch) & 15)) continue;
            s.lt[j] = (uint8_t)((s.lt[j] & ~(15 << ch)) | (nl << ch));
            if (nl > 1 && tail - head < MeshScratch::QN) s.q[(tail++) & QM] = (uint32_t)(nx | (nz << 6) | (ny << 12));
        }
    }
}

void compute_light(MeshScratch& s, const Tables& t) {
    const int LX = MeshScratch::LX, LY = MeshScratch::LY;
    const uint32_t QM = MeshScratch::QN - 1;
    // 1. Столбы неба сверху вниз; заодно — где столб перестаёт быть полным (h)
    //    и где кончается хоть какой-то свет (lo): между ними — полоса для затравки
    int band_lo = LY, band_hi = 0;
    for (int z = 0; z < LX; z++)
        for (int x = 0; x < LX; x++) {
            int L = 15, h = LY, lo = LY;
            for (int y = LY - 1; y >= 0; y--) {
                int i = (y * LX + z) * LX + x;
                uint8_t b = s.lb[i];
                int o = t.op[b];
                if (o >= 15) L = 0;
                else { L -= o; if (L < 0) L = 0; }
                if (L == 15) h = y;
                if (L >= 2) lo = y;
                s.lt[i] = (uint8_t)((L << 4) | t.em[b]);
            }
            if (lo < band_lo) band_lo = lo;
            if (h > band_hi) band_hi = h;
        }
    if (band_lo > 0) band_lo--;
    if (band_hi < LY - 1) band_hi++;
    // 2. Затравка неба: светлая клетка рядом с прозрачной темнее неё больше
    //    чем на ступень. Факелы — все светящиеся клетки
    uint32_t head = 0, tail = 0;
    static const int D6[6][3] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };
    for (int y = band_lo; y <= band_hi; y++)
        for (int z = 0; z < LX; z++)
            for (int x = 0; x < LX; x++) {
                int i = (y * LX + z) * LX + x;
                int L = s.lt[i] >> 4;
                if (L < 2) continue;
                bool seed = false;
                for (int k = 0; k < 6 && !seed; k++) {
                    int nx = x + D6[k][0], ny = y + D6[k][1], nz = z + D6[k][2];
                    if (nx < 0 || nz < 0 || ny < 0 || nx >= LX || nz >= LX || ny >= LY) continue;
                    int j = (ny * LX + nz) * LX + nx;
                    if (t.op[s.lb[j]] < 15 && (s.lt[j] >> 4) < L - 1) seed = true;
                }
                if (seed && tail - head < MeshScratch::QN) s.q[(tail++) & QM] = (uint32_t)(x | (z << 6) | (y << 12));
            }
    spread(s, head, tail, 4, t);
    head = tail = 0;
    for (int y = 0; y < LY; y++)
        for (int z = 0; z < LX; z++)
            for (int x = 0; x < LX; x++) {
                int i = (y * LX + z) * LX + x;
                if ((s.lt[i] & 15) > 1 && tail - head < MeshScratch::QN) s.q[(tail++) & QM] = (uint32_t)(x | (z << 6) | (y << 12));
            }
    spread(s, head, tail, 0, t);
}

// Свет клетки рамки (x, z от -1 до CHUNK): небо и факелы
inline uint8_t light_at(const MeshScratch& s, int x, int y, int z) {
    if (y < 0) return 0;
    if (y >= WORLD_H) return 15 << 4;
    return s.lt[MeshScratch::li(x, y, z)];
}

} // namespace

// Выход одного прямоугольника грани: углы — по плоскости грани, порядок —
// как у одиночной грани (bl, br, tr, tl против часовой снаружи), UV — в
// блоках, чтобы текстура повторялась по каждому блоку прямоугольника.
struct Out {
    SectionMesh& m;
    int nv = 0, nf = 0, need_v = 0, need_f = 0;
    int base_v = 0;                     // начало группы текущего направления
    int start_v[7] = {}, start_f[7] = {};
    explicit Out(SectionMesh& mm) : m(mm) {}

    void begin_dir(int d) { base_v = nv; start_v[d] = nv; start_f[d] = nf; }
    void finish() { start_v[6] = nv; start_f[6] = nf; }

    // sky/blk — свет углов в четвертях уровня (0..60)
    void quad(const Dir& D, const float P[4][3], const float uv[4][2], const float shade[4], const float glow[4],
              bool flip, uint16_t tex) {
        need_v += 4;
        need_f += 2;
        if (nv + 4 > m.cap_v || nf + 2 > m.cap_f) return;      // не влезло — посчитали и хватит
        for (int k = 0; k < 4; k++) {
            ov::Vertex& v = m.v[nv + k];
            v.pos = Vec3(P[k][0], P[k][1], P[k][2]);
            v.uv = Vec2(uv[k][0], uv[k][1]);
            v.shade = shade[k];
            v.glow = glow[k];
        }
        Vec3 normal((float)D.n[0], (float)D.n[1], (float)D.n[2]);
        uint16_t b0 = (uint16_t)(nv - base_v);   // номера — от начала группы направления
        static const int A[2][6] = { { 0, 1, 2, 0, 2, 3 }, { 1, 2, 3, 1, 3, 0 } };
        const int* q = A[flip ? 1 : 0];
        for (int k = 0; k < 2; k++) {
            ov::Face& f = m.f[nf + k];
            f.a = (uint16_t)(b0 + q[k * 3 + 0]);
            f.b = (uint16_t)(b0 + q[k * 3 + 1]);
            f.c = (uint16_t)(b0 + q[k * 3 + 2]);
            f.tex = tex;
            f.normal = normal;
        }
        nv += 4;
        nf += 2;
    }
};

// Ячейка маски слоя: какая грань здесь видна
struct Cell {
    uint16_t tex;           // 0xFFFF — грани нет
    uint8_t ao[4];          // затенение углов в порядке bl, br, tr, tl
    uint8_t sky[4], blk[4]; // свет углов, четверти уровня
    bool uniform;           // все углы одинаковые — можно сливать с соседями
    bool used;
};

// Фигура (факел, дверь) в клетке секции — для прохода по направлениям
struct ShapeCell { int x, y, z; uint8_t b; };

static void shape_box(uint8_t b, float bx[6]) { block_shape_box(b, bx); }

void build(Chunk& c, const Chunk* const nb[3][3], MeshScratch& s) {
    const Tables& t = tables();

    // Свет области вокруг чанка — и в сам чанк (по нему светятся мобы и рука)
    fill_region(nb, s);
    compute_light(s, t);
    for (int y = 0; y < WORLD_H; y++)
        for (int z = 0; z < CHUNK; z++)
            for (int x = 0; x < CHUNK; x++) c.light[Chunk::index(x, y, z)] = s.lt[MeshScratch::li(x, y, z)];
    c.lit = true;

    // Рамка: свой чанк + по клетке соседей; ниже мира и выше — пустота (дно
    // мира видно из пустоты, если пробить бедрок)
    for (int y = -1; y <= WORLD_H; y++)
        for (int z = -1; z <= CHUNK; z++)
            for (int x = -1; x <= CHUNK; x++) {
                uint8_t b;
                if (y < 0) b = AIR;
                else if (y >= WORLD_H) b = AIR;
                else b = s.lb[MeshScratch::li(x, y, z)];
                s.pad[MeshScratch::at(x, y, z)] = b;
            }

    for (int si = 0; si < SECTIONS; si++) {
        SectionMesh& m = c.sec[si];
        if (!m.dirty) continue;
        Out out(m);
        const int lo[3] = { 0, si * SECTION_H, 0 };
        const int dim[3] = { CHUNK, SECTION_H, CHUNK };
        // Фигуры этой секции — один раз, для всех направлений
        uint32_t* shapes = s.shapes;
        int nshapes = 0;
        bool any = false;                               // в секции есть хоть один блок
        for (int y = lo[1]; y < lo[1] + SECTION_H; y++)
            for (int z = 0; z < CHUNK; z++)
                for (int x = 0; x < CHUNK; x++) {
                    uint8_t b = s.pad[MeshScratch::at(x, y, z)];
                    if (b != AIR) any = true;
                    if (t.shape[b] != SHAPE_CUBE) shapes[nshapes++] = (uint32_t)x | (uint32_t)z << 4 | (uint32_t)y << 8 | (uint32_t)b << 16;
                }

        for (int d = 0; d < 6; d++) {
            const Dir& D = DIRS[d];
            out.begin_dir(d);
            if (!any) continue;                         // воздух (мир 256 в высоту — таких большинство)
            // Оси: A — вдоль нормали, B и C — в плоскости грани
            const int A = D.n[0] ? 0 : (D.n[1] ? 1 : 2);
            const int B = (A + 1) % 3, C = (A + 2) % 3;
            const int nb_ = dim[B], nc = dim[C];
            for (int sl = 0; sl < dim[A]; sl++) {
                // 1. Маска слоя: видимые грани, их углы и свет
                Cell mask[CHUNK * CHUNK];
                for (int cc = 0; cc < nc; cc++)
                    for (int bb = 0; bb < nb_; bb++) {
                        Cell& cell = mask[cc * nb_ + bb];
                        cell.tex = 0xFFFF;
                        cell.used = false;
                        int p[3];
                        p[A] = lo[A] + sl; p[B] = lo[B] + bb; p[C] = lo[C] + cc;
                        uint8_t b = s.pad[MeshScratch::at(p[0], p[1], p[2])];
                        if (b == AIR || t.shape[b] != SHAPE_CUBE) continue;
                        int ox = p[0] + D.n[0], oy = p[1] + D.n[1], oz = p[2] + D.n[2];
                        if (!face_visible(b, s.pad[MeshScratch::at(ox, oy, oz)], t)) continue;
                        const BlockInfo& bi = block_info(b);
                        cell.tex = d == 2 ? bi.top : (d == 3 ? bi.bottom : bi.side);
                        if (bi.facing < 4 && SIDE_DIR[bi.facing] == d) cell.tex = bi.front;
                        const uint8_t l0 = light_at(s, ox, oy, oz);
                        for (int k = 0; k < 4; k++) {
                            int sr = CORNER[k][0], su = CORNER[k][1];
                            int ax = ox + D.r[0] * sr, ay = oy + D.r[1] * sr, az = oz + D.r[2] * sr;
                            int bx = ox + D.u[0] * su, by = oy + D.u[1] * su, bz = oz + D.u[2] * su;
                            int cx = ax + D.u[0] * su, cy = ay + D.u[1] * su, cz = az + D.u[2] * su;
                            uint8_t pa = s.pad[MeshScratch::at(ax, ay, az)], pb = s.pad[MeshScratch::at(bx, by, bz)];
                            uint8_t pc = s.pad[MeshScratch::at(cx, cy, cz)];
                            int s1 = t.occl[pa], s2 = t.occl[pb], c3 = t.occl[pc];
                            cell.ao[k] = (uint8_t)((s1 && s2) ? 0 : 3 - (s1 + s2 + c3));
                            // Плавный свет: среднее по прозрачным клеткам угла (через
                            // угол, закрытый с двух сторон, свет не идёт)
                            int sky = l0 >> 4, blk = l0 & 15, n = 1;
                            if (t.op[pa] < 15) { uint8_t l = light_at(s, ax, ay, az); sky += l >> 4; blk += l & 15; n++; }
                            if (t.op[pb] < 15) { uint8_t l = light_at(s, bx, by, bz); sky += l >> 4; blk += l & 15; n++; }
                            if (t.op[pc] < 15 && !(s1 && s2)) { uint8_t l = light_at(s, cx, cy, cz); sky += l >> 4; blk += l & 15; n++; }
                            cell.sky[k] = (uint8_t)((sky * 4 + n / 2) / n);
                            cell.blk[k] = (uint8_t)((blk * 4 + n / 2) / n);
                        }
                        cell.uniform = true;
                        for (int k = 1; k < 4; k++)
                            if (cell.ao[k] != cell.ao[0] || cell.sky[k] != cell.sky[0] || cell.blk[k] != cell.blk[0]) cell.uniform = false;
                    }

                // 2. Жадное слияние: прямоугольник растёт по B, затем по C,
                // пока ячейки той же текстуры с тем же ровным затенением и светом
                const int pa = lo[A] + sl + (D.n[A] > 0 ? 1 : 0);   // плоскость грани
                for (int cc = 0; cc < nc; cc++)
                    for (int bb = 0; bb < nb_; bb++) {
                        Cell& c0 = mask[cc * nb_ + bb];
                        if (c0.tex == 0xFFFF || c0.used) continue;
                        int w = 1, h = 1;
                        if (c0.uniform) {
                            auto same = [&](const Cell& o) {
                                return !o.used && o.tex == c0.tex && o.uniform && o.ao[0] == c0.ao[0] &&
                                       o.sky[0] == c0.sky[0] && o.blk[0] == c0.blk[0];
                            };
                            while (bb + w < nb_ && same(mask[cc * nb_ + bb + w])) w++;
                            bool grow = true;
                            while (grow && cc + h < nc) {
                                for (int k = 0; k < w; k++)
                                    if (!same(mask[(cc + h) * nb_ + bb + k])) { grow = false; break; }
                                if (grow) h++;
                            }
                        }
                        for (int j = 0; j < h; j++)
                            for (int k = 0; k < w; k++) mask[(cc + j) * nb_ + bb + k].used = true;

                        // Углы прямоугольника и их место (bl, br, tr, tl) по осям r и u
                        float Pq[4][3], uv[4][2], sh[4], gl[4];
                        const int b0 = lo[B] + bb, b1 = b0 + w, c0i = lo[C] + cc, c1 = c0i + h;
                        const int ext[3] = { A == 0 ? 0 : (B == 0 ? w : h), A == 1 ? 0 : (B == 1 ? w : h),
                                             A == 2 ? 0 : (B == 2 ? w : h) };
                        const int lr = ext[0] * (D.r[0] != 0) + ext[1] * (D.r[1] != 0) + ext[2] * (D.r[2] != 0);
                        const int lu = ext[0] * (D.u[0] != 0) + ext[1] * (D.u[1] != 0) + ext[2] * (D.u[2] != 0);
                        const int corners[4][2] = { { b0, c0i }, { b1, c0i }, { b1, c1 }, { b0, c1 } };
                        // Середина (удвоенная), чтобы сравнивать без дробей
                        int mid2[3];
                        mid2[A] = 2 * pa; mid2[B] = b0 + b1; mid2[C] = c0i + c1;
                        for (int q = 0; q < 4; q++) {
                            int P[3];
                            P[A] = pa; P[B] = corners[q][0]; P[C] = corners[q][1];
                            int dr = 0, du = 0;
                            for (int ax = 0; ax < 3; ax++) {
                                dr += (2 * P[ax] - mid2[ax]) * D.r[ax];
                                du += (2 * P[ax] - mid2[ax]) * D.u[ax];
                            }
                            int sr = dr > 0 ? 1 : -1, su = du > 0 ? 1 : -1;
                            int k = 0;
                            while (CORNER[k][0] != sr || CORNER[k][1] != su) k++;
                            Pq[k][0] = (float)P[0]; Pq[k][1] = (float)P[1]; Pq[k][2] = (float)P[2];
                            uv[k][0] = CORNER_UV[k][0] * (float)lr;
                            uv[k][1] = CORNER_UV[k][1] * (float)lu;
                            const float a = AO_LEVEL[c0.ao[k]] * D.light;
                            sh[k] = a * t.curve[c0.sky[k]];
                            gl[k] = a * t.curve[c0.blk[k]];
                            if (c0.blk[k] == 0) gl[k] = 0.0f;
                        }
                        // Диагональ — между более светлыми углами, иначе тень «ломается»
                        float br[4];
                        for (int k = 0; k < 4; k++) br[k] = sh[k] > gl[k] ? sh[k] : gl[k];
                        bool flip = br[0] + br[2] < br[1] + br[3];
                        out.quad(D, Pq, uv, sh, gl, flip, c0.tex);
                    }
            }

            // 3. Фигуры: грань коробки этого направления. Текстура — «по месту»
            // (координаты в блоке), как у Minecraft: пластина двери берёт всю
            // картинку, её ребро — полоску, палка факела — середину
            for (int i = 0; i < nshapes; i++) {
                const ShapeCell sc = { (int)(shapes[i] & 15), (int)((shapes[i] >> 8) & 255), (int)((shapes[i] >> 4) & 15),
                                       (uint8_t)(shapes[i] >> 16) };
                float bx[6];
                shape_box(sc.b, bx);
                if (t.shape[sc.b] == SHAPE_WATER) {
                    // Течение: грань не нужна, если за ней вода не ниже (или
                    // непрозрачный блок); верх — если сверху вода
                    const uint8_t n = s.pad[MeshScratch::at(sc.x + D.n[0], sc.y + D.n[1], sc.z + D.n[2])];
                    if (t.opaque[n]) continue;
                    if (is_water(n)) {
                        if (d == 2 || d == 3) continue;
                        float nbx[6];
                        shape_box(n, nbx);
                        if (n == WATER || nbx[3] >= bx[3]) continue;
                    }
                }
                const float lo3[3] = { bx[0], bx[2], bx[4] }, hi3[3] = { bx[1], bx[3], bx[5] };
                float P[4][3], uv[4][2], sh[4], gl[4];
                const float base[3] = { (float)sc.x, (float)sc.y, (float)sc.z };
                const BlockInfo& sbi = block_info(sc.b);
                const bool wall_torch = sc.b >= TORCH_WALL && sc.b < TORCH_WALL + 4;
                // Факел на стене — модель Minecraft «torch_wall»: та же палочка
                // 2x10, основание у стены на высоте 3.5 пикселя, наклон 22.5° от
                // стены. Строится в своих координатах (стена — x = 0, от неё —
                // +x), потом наклоняется и поворачивается к своей стене
                float ax = 1, az = 0;                       // «от стены» в мире
                const Dir* Db = &D;                         // направление грани до поворота
                float blo[3] = { lo3[0], lo3[1], lo3[2] }, bhi[3] = { hi3[0], hi3[1], hi3[2] };
                if (wall_torch) {
                    static const float AWAY[4][2] = { { 0, 1 }, { -1, 0 }, { 0, -1 }, { 1, 0 } };
                    ax = AWAY[sbi.facing][0]; az = AWAY[sbi.facing][1];
                    const int bn[3] = { (int)((float)D.n[0] * ax + (float)D.n[2] * az), D.n[1], (int)((float)D.n[0] * -az + (float)D.n[2] * ax) };
                    for (int k = 0; k < 6; k++)
                        if (DIRS[k].n[0] == bn[0] && DIRS[k].n[1] == bn[1] && DIRS[k].n[2] == bn[2]) Db = &DIRS[k];
                    blo[0] = -1.0f / 16; blo[1] = 3.5f / 16; blo[2] = 7.0f / 16;
                    bhi[0] = 1.0f / 16;  bhi[1] = 13.5f / 16; bhi[2] = 9.0f / 16;
                }
                for (int k = 0; k < 4; k++) {
                    float p[3];
                    for (int ax3 = 0; ax3 < 3; ax3++) {
                        float v;
                        if (Db->n[ax3]) v = Db->n[ax3] > 0 ? bhi[ax3] : blo[ax3];
                        else {
                            int sgn = Db->r[ax3] ? CORNER[k][0] * Db->r[ax3] : CORNER[k][1] * Db->u[ax3];
                            v = sgn > 0 ? bhi[ax3] : blo[ax3];
                        }
                        p[ax3] = v;
                    }
                    // Развёртка «по месту»: у настенного — как у стоячего (палочка с 7..9, 6..16)
                    float q[3] = { p[0], p[1], p[2] };
                    if (wall_torch) { q[0] += 0.5f; q[1] -= 3.5f / 16; }
                    float ur = 0, uu = 0;
                    for (int ax3 = 0; ax3 < 3; ax3++) {
                        if (Db->r[ax3]) ur = Db->r[ax3] > 0 ? q[ax3] : 1.0f - q[ax3];
                        if (Db->u[ax3]) uu = Db->u[ax3] > 0 ? q[ax3] : 1.0f - q[ax3];
                    }
                    uv[k][0] = ur;
                    uv[k][1] = 1.0f - uu;
                    if (sbi.shape == SHAPE_TORCH && Db->n[1] != 0) {
                        // Верх и низ палочки — как у Minecraft: пламя (строки 6..8) и низ палки
                        uv[k][0] = q[0];
                        uv[k][1] = (Db->n[1] > 0 ? 6.0f / 16 : 13.0f / 16) + (q[2] - 7.0f / 16);
                    }
                    if (wall_torch) {
                        const float c = 0.92388f, sn = 0.38268f;    // 22.5°
                        const float rx = p[0], ry = p[1] - 3.5f / 16;
                        const float xt = rx * c + ry * sn, yt = -rx * sn + ry * c + 3.5f / 16;
                        p[0] = 0.5f + (xt - 0.5f) * ax + (p[2] - 0.5f) * -az;
                        p[2] = 0.5f + (xt - 0.5f) * az + (p[2] - 0.5f) * ax;
                        p[1] = yt;
                    }
                    for (int ax3 = 0; ax3 < 3; ax3++) P[k][ax3] = base[ax3] + p[ax3];
                }
                // Чуть внутрь своих текселей: на самой границе (у факела — 7/16)
                // выборка «ближайший» прыгала на соседний столбец, и картинка «плыла»
                {
                    float cu = 0, cv = 0;
                    for (int k = 0; k < 4; k++) { cu += uv[k][0] * 0.25f; cv += uv[k][1] * 0.25f; }
                    const float e = 0.02f / 16.0f;
                    for (int k = 0; k < 4; k++) {
                        uv[k][0] += uv[k][0] < cu ? e : (uv[k][0] > cu ? -e : 0.0f);
                        uv[k][1] += uv[k][1] < cv ? e : (uv[k][1] > cv ? -e : 0.0f);
                    }
                }
                const uint8_t l = light_at(s, sc.x, sc.y, sc.z);
                const BlockInfo& bi = block_info(sc.b);
                const bool torch = bi.shape == SHAPE_TORCH;
                for (int k = 0; k < 4; k++) {
                    sh[k] = torch ? 1.0f : D.light * t.curve[(l >> 4) * 4];
                    gl[k] = torch ? 1.0f : ((l & 15) ? D.light * t.curve[(l & 15) * 4] : 0.0f);
                }
                uint16_t tex = d == 2 ? bi.top : (d == 3 ? bi.bottom : bi.side);
                out.quad(D, P, uv, sh, gl, false, tex);
            }
        }

        out.finish();
        // Не влезло — пусть основной поток расширит буфер (выше 65532 вершин
        // расти некуда: тогда берём, сколько влезло)
        if ((out.need_v > m.cap_v || out.need_f > m.cap_f) && m.cap_v < 65532) {
            m.need_v = out.need_v;
            m.need_f = out.need_f;
            m.nv = m.nf = 0;
            m.mesh = ov::Mesh();
            for (int d = 0; d < 6; d++) m.dir[d] = ov::Mesh();
            continue;                                   // останется грязной до расширения
        }
        m.nv = out.nv;
        m.nf = out.nf;
        m.need_v = m.need_f = 0;
        m.mesh.v = m.v;
        m.mesh.nv = out.nv;
        m.mesh.f = m.f;
        m.mesh.nf = out.nf;
        m.gen = __atomic_add_fetch(&s_mesh_gen, 1u, __ATOMIC_RELAXED);   // сборка идёт на всех ядрах
        if (!m.gen) m.gen = __atomic_add_fetch(&s_mesh_gen, 1u, __ATOMIC_RELAXED);
        for (int d = 0; d < 6; d++) {
            ov::Mesh& g = m.dir[d];
            g.v = m.v + out.start_v[d];
            g.nv = out.start_v[d + 1] - out.start_v[d];
            g.f = m.f + out.start_f[d];
            g.nf = out.start_f[d + 1] - out.start_f[d];
        }
        m.dirty = false;
    }
}

} // namespace mesher
