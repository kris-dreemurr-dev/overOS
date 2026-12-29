// =============================================================================
// world.cpp — чанки вокруг игрока (см. world.h).
// =============================================================================

#include "world.h"
#include "blocks.h"

using namespace cfg;
using ov::Vec3;
using ov::Mat4;

namespace {
inline int fdiv(int a, int b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }
inline int fmod_i(int a, int b) { return a - fdiv(a, b) * b; }
inline int ifloor(float v) { int i = (int)v; return v < (float)i ? i - 1 : i; }
const int NO_CHUNK = 1 << 30;
}

bool World::init(ov::Renderer* r) {
    r_ = r;
    threads_ = r->threads();
    chunks_ = new Chunk[D * D];
    for (int i = 0; i < D * D; i++) { chunks_[i].cx = NO_CHUNK; chunks_[i].cz = NO_CHUNK; }
    scratch_ = new MeshScratch[threads_];
    edits_cap_ = 4096;
    edits_ = new BlockEdit[edits_cap_];
    rehash_edits();
    wq_[0] = new uint64_t[WQ_MAX];
    wq_[1] = new uint64_t[WQ_MAX];
    wseen_ = new uint64_t[WQ_HASH];
    fq_[0] = new uint64_t[FQ_MAX];
    fq_[1] = new uint64_t[FQ_MAX];
    for (int i = 0; i < WQ_HASH; i++) wseen_[i] = 0;
    set_radius(radius_);
    return chunks_ && scratch_ && edits_;
}

// Круг видимых чанков от ближних к дальним (order_) — под новую дальность.
// Лишние чанки выбросит update(), недостающие он же построит
void World::set_radius(int rad) {
    if (rad < VIEW_MIN) rad = VIEW_MIN;
    if (rad > VIEW_MAX) rad = VIEW_MAX;
    radius_ = rad;
    const float lim = ((float)rad + 0.5f) * ((float)rad + 0.5f);
    norder_ = 0;
    for (int dz = -rad; dz <= rad; dz++)
        for (int dx = -rad; dx <= rad; dx++)
            if ((float)(dx * dx + dz * dz) <= lim) { order_[norder_][0] = dx; order_[norder_][1] = dz; norder_++; }
    for (int i = 1; i < norder_; i++) {                 // по расстоянию
        int x = order_[i][0], z = order_[i][1], d = x * x + z * z, j = i - 1;
        while (j >= 0 && order_[j][0] * order_[j][0] + order_[j][1] * order_[j][1] > d) {
            order_[j + 1][0] = order_[j][0]; order_[j + 1][1] = order_[j][1]; j--;
        }
        order_[j + 1][0] = x; order_[j + 1][1] = z;
    }
}

Chunk* World::slot(int cx, int cz) { return &chunks_[fmod_i(cx, D) * D + fmod_i(cz, D)]; }

const Chunk* World::find(int cx, int cz) const {
    const Chunk* c = &chunks_[fmod_i(cx, D) * D + fmod_i(cz, D)];
    return (c->cx == cx && c->cz == cz && c->state != CHUNK_EMPTY) ? c : nullptr;
}
const Chunk* World::find_generated(int cx, int cz) const { return find(cx, cz); }

int World::loaded_chunks(int out[][2], int max) const {
    int n = 0;
    for (int i = 0; i < D * D && n < max; i++)
        if (chunks_[i].state != CHUNK_EMPTY && chunks_[i].cx != NO_CHUNK) { out[n][0] = chunks_[i].cx; out[n][1] = chunks_[i].cz; n++; }
    return n;
}

const Chunk* World::loaded_chunk(int cx, int cz) const {
    const Chunk* c = find(cx, cz);
    return c && c->state != CHUNK_EMPTY ? c : nullptr;
}

int World::chunks_loaded() const {
    int n = 0;
    for (int i = 0; i < D * D; i++) if (chunks_[i].state != CHUNK_EMPTY) n++;
    return n;
}

void World::mark_dirty_around(int cx, int cz) {
    for (int dz = -1; dz <= 1; dz++)
        for (int dx = -1; dx <= 1; dx++) {
            Chunk* c = const_cast<Chunk*>(find(cx + dx, cz + dz));
            if (!c) continue;
            for (int s = 0; s < SECTIONS; s++) c->sec[s].dirty = true;
            if (c->state == CHUNK_MESHED) c->state = CHUNK_GENERATED;
        }
}

// ------------------------------------------------------------ задачи
void World::gen_job(void* ctx, int i, int thread) {
    (void)thread;
    World* w = (World*)ctx;
    gen::fill(*w->batch_[i], w->edits_, w->nedits_);
}

void World::mesh_job(void* ctx, int i, int thread) {
    World* w = (World*)ctx;
    Chunk* c = w->batch_[i];
    const Chunk* nb[3][3];
    for (int dz = -1; dz <= 1; dz++)
        for (int dx = -1; dx <= 1; dx++) nb[dz + 1][dx + 1] = w->find(c->cx + dx, c->cz + dz);
    mesher::build(*c, nb, w->scratch_[thread]);
}

// Кандидаты по близости к игроку: квадрат небольшой, хватает вставками
struct Cand { int cx, cz, d2; };
static void sort_cands(Cand* a, int n) {
    for (int i = 1; i < n; i++) {
        Cand k = a[i];
        int j = i - 1;
        while (j >= 0 && a[j].d2 > k.d2) { a[j + 1] = a[j]; j--; }
        a[j + 1] = k;
    }
}

void World::update(const Vec3& pos) {
    const int pcx = fdiv(ifloor(pos.x), CHUNK), pcz = fdiv(ifloor(pos.z), CHUNK);
    static Cand cand[D * D];
    const int gl = radius_ + 1;                          // кольцо генерации: на чанк шире видимого

    // 0. Чанки дальше кольца генерации (дальность уменьшили, ушли далеко) —
    // выбросить: их сетки занимают память, а слот всё равно уступится
    for (int i = 0; i < D * D; i++) {
        Chunk& c = chunks_[i];
        if (c.cx == NO_CHUNK || c.state == CHUNK_EMPTY) continue;
        int ax = c.cx - pcx, az = c.cz - pcz;
        if (ax < 0) ax = -ax;
        if (az < 0) az = -az;
        if (ax <= gl && az <= gl) continue;
        c.state = CHUNK_EMPTY;
        c.lit = false;
        c.cx = c.cz = NO_CHUNK;
        for (int s = 0; s < SECTIONS; s++) { c.sec[s].release(); c.sec[s].dirty = true; }
    }

    // 1. Генерация: ближайшие недостающие чанки в радиусе gl
    int nc = 0;
    for (int dz = -gl; dz <= gl; dz++)
        for (int dx = -gl; dx <= gl; dx++)
            if (!find(pcx + dx, pcz + dz)) cand[nc++] = { pcx + dx, pcz + dz, dx * dx + dz * dz };
    sort_cands(cand, nc);
    nbatch_ = 0;
    for (int i = 0; i < nc && nbatch_ < GEN_PER_FRAME && nbatch_ < 64; i++) {
        Chunk* c = slot(cand[i].cx, cand[i].cz);       // далёкий чанк уступает слот
        c->cx = cand[i].cx;
        c->cz = cand[i].cz;
        c->state = CHUNK_EMPTY;
        c->lit = false;
        for (int s = 0; s < SECTIONS; s++) {
            c->sec[s].dirty = true;
            c->sec[s].nv = c->sec[s].nf = 0;
            c->sec[s].mesh = ov::Mesh();
            for (int d = 0; d < 6; d++) c->sec[s].dir[d] = ov::Mesh();
        }
        batch_[nbatch_++] = c;
    }
    if (nbatch_) {
        r_->parallel(nbatch_, gen_job, this);
        for (int i = 0; i < nbatch_; i++) batch_[i]->state = CHUNK_GENERATED;
        int n = nbatch_;
        Chunk* done[64];
        for (int i = 0; i < n; i++) done[i] = batch_[i];
        for (int i = 0; i < n; i++) mark_dirty_around(done[i]->cx, done[i]->cz);
    }

    // 2. Сетки: видимые чанки с грязными секциями, у которых есть все 8 соседей
    nc = 0;
    for (int dz = -radius_; dz <= radius_; dz++)
        for (int dx = -radius_; dx <= radius_; dx++) {
            const Chunk* c = find(pcx + dx, pcz + dz);
            if (!c || c->state == CHUNK_MESHED) continue;
            bool all = true;
            for (int nz = -1; nz <= 1 && all; nz++)
                for (int nx = -1; nx <= 1 && all; nx++)
                    if (!find(c->cx + nx, c->cz + nz)) all = false;
            if (all) cand[nc++] = { c->cx, c->cz, dx * dx + dz * dz };
        }
    sort_cands(cand, nc);
    nbatch_ = 0;
    for (int i = 0; i < nc && nbatch_ < MESH_PER_FRAME && nbatch_ < 64; i++)
        batch_[nbatch_++] = slot(cand[i].cx, cand[i].cz);
    // Два захода: в первом секции без буфера только считают, сколько им надо;
    // основной поток выделяет память, во втором они строятся
    for (int pass = 0; pass < 2 && nbatch_; pass++) {
        r_->parallel(nbatch_, mesh_job, this);
        int keep = 0;
        for (int i = 0; i < nbatch_; i++) {
            Chunk* c = batch_[i];
            bool clean = true;
            for (int s = 0; s < SECTIONS; s++) {
                SectionMesh& m = c->sec[s];
                if (!m.dirty) continue;
                clean = false;
                if (m.need_v > m.cap_v || m.need_f > m.cap_f)
                    m.grow(m.need_v + m.need_v / 4 + 64, m.need_f + m.need_f / 4 + 32);
            }
            if (clean) c->state = CHUNK_MESHED;
            else batch_[keep++] = c;
        }
        nbatch_ = keep;
    }
}

bool World::ready_at(const Vec3& pos) const {
    const Chunk* c = find(fdiv(ifloor(pos.x), CHUNK), fdiv(ifloor(pos.z), CHUNK));
    return c && c->state == CHUNK_MESHED;
}

int World::progress_percent(const Vec3& pos) const {
    const int pcx = fdiv(ifloor(pos.x), CHUNK), pcz = fdiv(ifloor(pos.z), CHUNK);
    int done = 0, total = 0;
    for (int dz = -radius_; dz <= radius_; dz++)
        for (int dx = -radius_; dx <= radius_; dx++) {
            total++;
            const Chunk* c = find(pcx + dx, pcz + dz);
            if (c && c->state == CHUNK_MESHED) done++;
        }
    return total ? done * 100 / total : 100;
}

// ------------------------------------------------------------ блоки
uint8_t World::get(int x, int y, int z) const {
    if (y < 0) return AIR;                     // пустота под миром
    if (y >= WORLD_H) return AIR;
    const Chunk* c = find(fdiv(x, CHUNK), fdiv(z, CHUNK));
    if (!c) return AIR;
    return c->get(fmod_i(x, CHUNK), y, fmod_i(z, CHUNK));
}

bool World::solid(int x, int y, int z) const {
    if (y < 0) return false;                   // под бедроком — пустота: туда падают
    if (y >= WORLD_H) return false;
    const Chunk* c = find(fdiv(x, CHUNK), fdiv(z, CHUNK));
    if (!c) return true;                       // ещё не построено: стена, а не пропасть
    return block_info(c->get(fmod_i(x, CHUNK), y, fmod_i(z, CHUNK))).solid;
}

bool World::set(int x, int y, int z, uint8_t b) {
    if (y < 0 || y >= WORLD_H) return false;  // ниже 0 и выше 255 блоков нет (предел постройки)
    int cx = fdiv(x, CHUNK), cz = fdiv(z, CHUNK);
    Chunk* c = const_cast<Chunk*>(find(cx, cz));
    if (!c) return false;
    int lx = fmod_i(x, CHUNK), lz = fmod_i(z, CHUNK);
    c->set(lx, y, lz, b);

    record_edit(x, y, z, b);
    // Вода вокруг узнает о перемене на следующем шаге (tick)
    water_wake(x, y, z);

    // Перестроить: правка меняет свет на 15 блоков вокруг (факел, проём в
    // стене) и небо по столбу вниз — секции соседей от дна до y + 15
    int top = (y + 15) / SECTION_H;
    for (int dz = -1; dz <= 1; dz++)
        for (int dx = -1; dx <= 1; dx++) {
            int ex = dx < 0 ? lx : (dx > 0 ? CHUNK - 1 - lx : 0), ez = dz < 0 ? lz : (dz > 0 ? CHUNK - 1 - lz : 0);
            if (ex > 15 || ez > 15) continue;
            Chunk* n = const_cast<Chunk*>(find(cx + dx, cz + dz));
            if (!n) continue;
            for (int s = 0; s <= top && s < SECTIONS; s++) n->sec[s].dirty = true;
            if (n->state == CHUNK_MESHED) n->state = CHUNK_GENERATED;
        }
    return true;
}

// ------------------------------------------------------------ правки
// Список правок — то, что отличает мир от сгенерированного (его же пишет
// сохранение). Поиск клетки — по хешу: вода меняет тысячи клеток, и проход
// по всему списку на каждую стоил бы квадрат
static inline uint64_t pos_key(int x, int y, int z) {
    return ((uint64_t)(uint32_t)(x + (1 << 23)) << 32) | ((uint64_t)(uint32_t)(z + (1 << 23)) << 8) | (uint64_t)(uint32_t)y;
}
static inline uint32_t key_hash(uint64_t k) { k *= 0x9E3779B97F4A7C15ull; return (uint32_t)(k >> 32); }

void World::rehash_edits() {
    delete[] eidx_;
    ehash_ = 1;
    while (ehash_ < edits_cap_ * 2) ehash_ <<= 1;
    eidx_ = new int[ehash_];
    for (int i = 0; i < ehash_; i++) eidx_[i] = -1;
    for (int i = 0; i < nedits_; i++) {
        uint32_t h = key_hash(pos_key(edits_[i].x, edits_[i].y, edits_[i].z)) & (uint32_t)(ehash_ - 1);
        while (eidx_[h] >= 0) h = (h + 1) & (uint32_t)(ehash_ - 1);
        eidx_[h] = i;
    }
}

void World::record_edit(int x, int y, int z, uint8_t b) {
    uint32_t h = key_hash(pos_key(x, y, z)) & (uint32_t)(ehash_ - 1);
    while (eidx_[h] >= 0) {
        BlockEdit& e = edits_[eidx_[h]];
        if (e.x == x && e.y == y && e.z == z) { e.block = b; return; }   // та же клетка — заменить
        h = (h + 1) & (uint32_t)(ehash_ - 1);
    }
    if (nedits_ == edits_cap_) {
        BlockEdit* ne = new BlockEdit[edits_cap_ * 2];
        for (int k = 0; k < nedits_; k++) ne[k] = edits_[k];
        delete[] edits_;
        edits_ = ne;
        edits_cap_ *= 2;
        edits_[nedits_++] = { x, y, z, b };
        rehash_edits();
        return;
    }
    eidx_[h] = nedits_;
    edits_[nedits_++] = { x, y, z, b };
}

void World::load_edits(const BlockEdit* e, int n) {
    nedits_ = 0;
    while (edits_cap_ < n) edits_cap_ *= 2;
    delete[] edits_;
    edits_ = new BlockEdit[edits_cap_];
    for (int i = 0; i < n; i++) edits_[i] = e[i];
    nedits_ = n;
    rehash_edits();
    // Построенное — заново, с этими правками
    for (int i = 0; i < D * D; i++) { chunks_[i].cx = NO_CHUNK; chunks_[i].cz = NO_CHUNK; chunks_[i].state = CHUNK_EMPTY; }
}

// ------------------------------------------------------------ вода
// Как в Minecraft: шаг — 5 тиков (0.25 с). Клетка, рядом с которой что-то
// поменялось, смотрит на соседей: сверху вода — падающая; сбоку источник,
// падающая или течение уровня k — течение k + 1 (до 7), но течение,
// которому есть куда падать, вбок не растекается (источник — растекается);
// два источника рядом над опорой — новый источник. Подпитки нет — течение
// уходит. Меняет клетки через set(), так что всё попадает в правки
void World::water_wake(int x, int y, int z) {
    static const int N[7][3] = { { 0, 0, 0 }, { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };
    for (int k = 0; k < 7; k++) {
        int nx = x + N[k][0], ny = y + N[k][1], nz = z + N[k][2];
        if (ny < 0 || ny >= WORLD_H) continue;
        // Будить стоит только воду и пустоту рядом с водой — остальное не течёт
        uint64_t key = pos_key(nx, ny, nz);
        // Песок, у которого что-то поменялось рядом (снизу убрали блок), — на
        // проверку падения. Без проверки повторов: та же клетка будится снова,
        // когда песок в неё упал, а повтор только лишний раз проверит её
        if (get(nx, ny, nz) == SAND && nfq_ < FQ_MAX) fq_[0][nfq_++] = key;
        uint32_t h = key_hash(key) & (WQ_HASH - 1);
        bool dup = false;
        for (int probe = 0; probe < 8; probe++) {
            uint32_t j = (h + probe) & (WQ_HASH - 1);
            if (wseen_[j] == key + 1) { dup = true; break; }
            if (wseen_[j] == 0) { wseen_[j] = key + 1; break; }
        }
        if (dup || nwq_ >= WQ_MAX) continue;
        wq_[0][nwq_++] = key;
    }
}

static inline bool water_replaceable(uint8_t b) { return b == AIR || (is_water(b) && b != WATER); }

uint8_t World::water_want(int x, int y, int z) const {
    const uint8_t cur = get(x, y, z);
    if (cur == WATER) return WATER;                          // источник остаётся
    if (is_water(get(x, y + 1, z))) return WATER_FALL;
    static const int H4[4][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };
    int best = 8, sources = 0;
    for (int k = 0; k < 4; k++) {
        int nx = x + H4[k][0], nz = z + H4[k][1];
        uint8_t n = get(nx, y, nz);
        if (!is_water(n)) continue;
        if (n == WATER) sources++;
        // Течение, под которым пусто (или течение), падает, а не растекается
        if (n != WATER) {
            uint8_t below = get(nx, y - 1, nz);
            if (below == AIR || (is_water(below) && below != WATER)) continue;
        }
        int src = (n == WATER || n == WATER_FALL) ? 0 : water_level(n);
        if (src + 1 < best) best = src + 1;
    }
    if (sources >= 2) {
        uint8_t below = get(x, y - 1, z);
        if (below == WATER || (block_info(below).solid && !is_water(below))) return WATER;
    }
    if (best <= 7) return (uint8_t)(WATER_FLOW + best - 1);
    return AIR;
}

// Песок падает, как в Minecraft, если под ним пусто (или вода): блок
// исчезает из мира и становится падающей сущностью (take_falls забирает
// их для Entities); set() будит соседей, так что столб падает весь
void World::tick_falling() {
    if (!nfq_) return;
    uint64_t* cur = fq_[0];
    const int n = nfq_;
    fq_[0] = fq_[1];
    fq_[1] = cur;
    nfq_ = 0;
    for (int i = 0; i < n; i++) {
        const uint64_t k = cur[i];
        const int x = (int)(uint32_t)(k >> 32) - (1 << 23);
        const int z = (int)((uint32_t)(k >> 8) & 0xFFFFFF) - (1 << 23);
        const int y = (int)(k & 255);
        if (get(x, y, z) != SAND || y < 1) continue;
        const uint8_t below = get(x, y - 1, z);
        if (below != AIR && !is_water(below)) continue;
        if (!find(fdiv(x, CHUNK), fdiv(z, CHUNK))) continue;
        if (nfalls_ >= FALLS_MAX) continue;                 // игра заберёт — проверим снова
        // Блок уходит из мира и падает сущностью (Entities::spawn_falling)
        falls_[nfalls_][0] = x; falls_[nfalls_][1] = y; falls_[nfalls_][2] = z;
        nfalls_++;
        set(x, y, z, AIR);
    }
}

void World::tick(float dt) {
    fall_t_ += dt;
    if (fall_t_ >= 0.05f) { fall_t_ = 0.0f; tick_falling(); }
    water_t_ += dt;
    if (water_t_ < 0.25f) return;
    water_t_ = 0.0f;
    if (!nwq_) return;
    // Снимок очереди: что разбудит этот шаг, пойдёт уже в следующий
    uint64_t* cur = wq_[0];
    const int n = nwq_;
    wq_[0] = wq_[1];
    wq_[1] = cur;
    nwq_ = 0;
    for (int i = 0; i < WQ_HASH; i++) wseen_[i] = 0;
    for (int i = 0; i < n; i++) {
        const uint64_t k = cur[i];
        const int x = (int)(uint32_t)(k >> 32) - (1 << 23);
        const int z = (int)((uint32_t)(k >> 8) & 0xFFFFFF) - (1 << 23);
        const int y = (int)(k & 255);
        const uint8_t b = get(x, y, z);
        if (!water_replaceable(b)) continue;
        if (!find(fdiv(x, CHUNK), fdiv(z, CHUNK))) continue;   // чанк не загружен — не трогать
        const uint8_t want = water_want(x, y, z);
        if (want != b) set(x, y, z, want);
    }
}

int World::water_pending() const { return nwq_; }

int World::take_falls(int out[][3], int max) {
    int n = nfalls_ < max ? nfalls_ : max;
    for (int i = 0; i < n; i++) { out[i][0] = falls_[i][0]; out[i][1] = falls_[i][1]; out[i][2] = falls_[i][2]; }
    // что не забрали — сдвинуть
    for (int i = n; i < nfalls_; i++) { falls_[i - n][0] = falls_[i][0]; falls_[i - n][1] = falls_[i][1]; falls_[i - n][2] = falls_[i][2]; }
    nfalls_ -= n;
    return n;
}

uint8_t World::light(int x, int y, int z) const {
    if (y >= WORLD_H) return 15 << 4;
    if (y < 0) return 0;
    const Chunk* c = find(fdiv(x, CHUNK), fdiv(z, CHUNK));
    if (!c || !c->lit) return 15 << 4;
    return c->light[Chunk::index(fmod_i(x, CHUNK), y, fmod_i(z, CHUNK))];
}

float World::brightness(const Vec3& p, float daylight) const {
    uint8_t l = light(ifloor(p.x), ifloor(p.y), ifloor(p.z));
    float s = light_curve((l >> 4) * 4) * daylight, g = (l & 15) ? light_curve((l & 15) * 4) : 0.0f;
    return s > g ? s : g;
}

// ------------------------------------------------------------ отрисовка
namespace {
struct Plane { float a, b, c, d; };

// Плоскости пирамиды видимости из матрицы вид*проекция (Gribb–Hartmann)
void frustum(const Mat4& m, Plane p[5]) {
    const float* r = m.m;
    for (int i = 0; i < 4; i++) {
        int axis = i / 2;
        float s = (i & 1) ? -1.0f : 1.0f;
        p[i] = { r[12] + s * r[axis * 4 + 0], r[13] + s * r[axis * 4 + 1],
                 r[14] + s * r[axis * 4 + 2], r[15] + s * r[axis * 4 + 3] };
    }
    p[4] = { r[12] + r[8], r[13] + r[9], r[14] + r[10], r[15] + r[11] };   // ближняя
}

bool box_visible(const Plane p[5], float x0, float y0, float z0, float x1, float y1, float z1) {
    for (int i = 0; i < 5; i++) {
        float x = p[i].a >= 0 ? x1 : x0, y = p[i].b >= 0 ? y1 : y0, z = p[i].c >= 0 ? z1 : z0;
        if (p[i].a * x + p[i].b * y + p[i].c * z + p[i].d < 0) return false;
    }
    return true;
}
}

void World::draw(ov::Renderer& r, const Mat4& vp, const Vec3& eye) {
    Plane pl[5];
    frustum(vp, pl);
    const int pcx = fdiv(ifloor(eye.x), CHUNK), pcz = fdiv(ifloor(eye.z), CHUNK);
    drawn_ = 0;
    const bool gpu_static = r.staticGpu();
    // Круг, а не квадрат (углы всё равно в тумане), от ближних к дальним
    for (int k = 0; k < norder_; k++) {
        int dx = order_[k][0], dz = order_[k][1];
        const Chunk* c = find(pcx + dx, pcz + dz);
        if (!c) continue;
        float x0 = (float)(c->cx * CHUNK), z0 = (float)(c->cz * CHUNK);
        Mat4 model = Mat4::translate(Vec3(x0, 0.0f, z0));
        for (int s = 0; s < SECTIONS; s++) {
            const SectionMesh& m = c->sec[s];
            if (m.mesh.nf <= 0) continue;
            float y0 = (float)(s * SECTION_H);
            float y1 = y0 + SECTION_H, x1 = x0 + CHUNK, z1 = z0 + CHUNK;
            if (!box_visible(pl, x0, y0, z0, x1, y1, z1)) continue;
            // Сетки в памяти GPU: секция целиком, её копию у GPU движок
            // обновляет сам по номеру содержимого; задние грани отбросит GPU
            if (gpu_static) {
                r.drawStatic(m.dir, 6, model, (uint64_t)(uintptr_t)&m, m.gen);
                drawn_++;
                continue;
            }
            // Группа граней видна, только если глаз с её лицевой стороны хотя бы
            // от одной плоскости секции: верх не виден снизу, восток — с запада
            const bool vis[6] = { eye.x > x0, eye.x < x1, eye.y > y0, eye.y < y1, eye.z > z0, eye.z < z1 };
            for (int d = 0; d < 6; d++)
                if (vis[d] && m.dir[d].nf > 0) r.draw(m.dir[d], model);
            drawn_++;
        }
    }
}

// ------------------------------------------------------------ луч
// По клеткам сетки (Amanatides–Woo): от клетки к клетке, всегда через
// ближайшую грань — ни одного блока на пути не пропустить
RayHit World::raycast(const Vec3& o, const Vec3& d, float max_dist) const {
    RayHit h;
    int x = ifloor(o.x), y = ifloor(o.y), z = ifloor(o.z);
    int sx = d.x > 0 ? 1 : -1, sy = d.y > 0 ? 1 : -1, sz = d.z > 0 ? 1 : -1;
    const float big = 1e30f;
    float tdx = d.x != 0.0f ? ov::fabs(1.0f / d.x) : big;
    float tdy = d.y != 0.0f ? ov::fabs(1.0f / d.y) : big;
    float tdz = d.z != 0.0f ? ov::fabs(1.0f / d.z) : big;
    float tx = d.x != 0.0f ? ((sx > 0 ? (float)(x + 1) - o.x : o.x - (float)x) * tdx) : big;
    float ty = d.y != 0.0f ? ((sy > 0 ? (float)(y + 1) - o.y : o.y - (float)y) * tdy) : big;
    float tz = d.z != 0.0f ? ((sz > 0 ? (float)(z + 1) - o.z : o.z - (float)z) * tdz) : big;
    int px = x, py = y, pz = z;
    float t = 0.0f;
    while (t <= max_dist) {
        uint8_t b = get(x, y, z);
        bool take = b != AIR && !is_water(b);
        float th = t;
        if (take && block_info(b).shape != SHAPE_CUBE) {
            // Факел, дверь: попасть надо в саму коробку, а не в клетку — иначе
            // факел ломается «за краем», а дверь задевается мимо пластины
            float bx[6];
            block_shape_box(b, bx);
            float t0 = 0.0f, t1 = max_dist;
            const float oo[3] = { o.x - (float)x, o.y - (float)y, o.z - (float)z }, dd[3] = { d.x, d.y, d.z };
            for (int a = 0; a < 3 && take; a++) {
                if (dd[a] == 0.0f) { if (oo[a] < bx[2 * a] || oo[a] > bx[2 * a + 1]) take = false; continue; }
                float ta = (bx[2 * a] - oo[a]) / dd[a], tb = (bx[2 * a + 1] - oo[a]) / dd[a];
                if (ta > tb) { float q = ta; ta = tb; tb = q; }
                if (ta > t0) t0 = ta;
                if (tb < t1) t1 = tb;
                if (t0 > t1) take = false;
            }
            th = t0;
            if (th > max_dist) take = false;
        }
        if (take) {
            h.hit = true;
            h.x = x; h.y = y; h.z = z;
            h.px = px; h.py = py; h.pz = pz;
            h.dist = th;
            return h;
        }
        px = x; py = y; pz = z;
        if (tx < ty && tx < tz) { x += sx; t = tx; tx += tdx; }
        else if (ty < tz)       { y += sy; t = ty; ty += tdy; }
        else                    { z += sz; t = tz; tz += tdz; }
    }
    return h;
}
