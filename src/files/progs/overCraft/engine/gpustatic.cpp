// =============================================================================
// gpustatic.cpp — сетки мира в памяти GPU (шаг 2 «рендера как в Linux»).
//
// Раньше каждую вершину мира каждый кадр переводил в экран процессор (проход
// геометрии на всех ядрах), а GPU получал готовые экранные треугольники.
// Теперь сетка секции копируется в буфер GPU один раз — когда игра её
// построила (новый gen), — а дальше кадр отдаёт только список вызовов:
// какой кусок буфера и 128 байт констант (матрица, туман, небо, ночь). Каждую
// вершину переводит в экран вершинный шейдер ядра (ov_gpu_frame, vs.asm).
//
// Кадр с сетками GPU складывается из двух вызовов в одну очередь GPU и в один
// z-буфер ядра:
//   1. ov_gpu_frame: очистка глубины (без пиксельного шейдера), непрозрачное
//      и вырезы мира от ближних секций к дальним, потом небо — только там,
//      где глубина осталась от очистки (SKYLAST, дешёвый шейдер);
//   2. ov_gpu_draw (как раньше, волнами): то, что процессор всё ещё считает
//      сам, — мобы, предметы, трещины, полупрозрачное мира (вода и стекло:
//      им нужен порядок от дальних к ближним и они должны лечь поверх мобов)
//      и рука. Ни очистки глубины, ни неба там уже нет.
// Глубина у обоих одна: мир z = (1/w) / 32 (у вершинного шейдера строка z
// матрицы = (0, 0, 0, 1/32)), рука 0.5 + (1/w) / 64.
//
// Память: буферы GPU по 16 МБ (S_BO_VERTS вершин по 32 байта), до S_BOS
// штук, внутри — свободные куски (первый подходящий, соседние сливаются).
// Не хватило — вытесняются сетки, дольше всех не рисовавшиеся (не в этом
// кадре). GPU читает буферы только внутри кадра, а кадр ждёт свой GPU до
// конца oe_end — поэтому место, освобождённое в следующем кадре, можно сразу
// переписывать.
//
// Если что-то не вышло (ядро отказало, GPU занят, вызовов больше, чем влезет
// в пачку) — эти сетки рисуются по-старому, через процессор: у игры их
// вершины всё ещё лежат в её памяти.
// =============================================================================

#include "renderer.h"
#include "cxxrt/cxxrt.h"
#include "ovos.h"

namespace ov {

static inline uint64_t stsc() {
    uint32_t lo, hi;
    __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

static const uint32_t kMiscConsts = 4096;     // в служебном буфере: вершины неба, с 4 КБ — константы
static const float kSkyZ = 1.0f / 1048576.0f; // глубина неба: меньше любой глубины мира

namespace {
void upload_fn(void* c, int i, int t) { ((Rasterizer*)c)->uploadJob(i, t); }
}

int Rasterizer::sFind(uint64_t key, bool add) {
    if (!sidx_) return -1;
    uint64_t h = key * 0x9E3779B97F4A7C15ull;
    uint32_t i = (uint32_t)(h >> 40) & (S_HASH - 1);
    for (int k = 0; k < S_HASH; k++, i = (i + 1) & (S_HASH - 1)) {
        int e = sidx_[i];
        if (e < 0) {
            if (!add || nsent_ >= S_MAX) return -1;
            e = nsent_++;
            sent_[e] = SEntry();
            sent_[e].key = key;
            sidx_[i] = e;
            return e;
        }
        if (sent_[e].key == key) return e;
    }
    return -1;
}

// Свободные куски буфера: по возрастанию начала, соседние слиты
void Rasterizer::sFree(int b, uint32_t first, uint32_t n) {
    if (b < 0 || b >= nsbo_ || !n) return;
    SBo& o = sbo_[b];
    int i = 0;
    while (i < o.nfr && o.fr[i].start < first) i++;
    const bool left = i > 0 && o.fr[i - 1].start + o.fr[i - 1].len == first;
    const bool right = i < o.nfr && first + n == o.fr[i].start;
    if (left && right) {
        o.fr[i - 1].len += n + o.fr[i].len;
        for (int k = i; k + 1 < o.nfr; k++) o.fr[k] = o.fr[k + 1];
        o.nfr--;
        return;
    }
    if (left) { o.fr[i - 1].len += n; return; }
    if (right) { o.fr[i].start = first; o.fr[i].len += n; return; }
    if (o.nfr >= o.frcap) {
        int nc = o.frcap ? o.frcap * 2 : 256;
        SRange* nr = new SRange[nc];
        for (int k = 0; k < o.nfr; k++) nr[k] = o.fr[k];
        delete[] o.fr;
        o.fr = nr;
        o.frcap = nc;
    }
    for (int k = o.nfr; k > i; k--) o.fr[k] = o.fr[k - 1];
    o.fr[i].start = first;
    o.fr[i].len = n;
    o.nfr++;
}

bool Rasterizer::sAlloc(uint32_t n, int* bo, uint32_t* first) {
    if (n > S_BO_VERTS) return false;
    for (int pass = 0; pass < 64; pass++) {
        for (int b = 0; b < nsbo_; b++) {
            SBo& o = sbo_[b];
            for (int i = 0; i < o.nfr; i++) {
                if (o.fr[i].len < n) continue;
                *bo = b;
                *first = o.fr[i].start;
                o.fr[i].start += n;
                o.fr[i].len -= n;
                if (!o.fr[i].len) {
                    for (int k = i; k + 1 < o.nfr; k++) o.fr[k] = o.fr[k + 1];
                    o.nfr--;
                }
                return true;
            }
        }
        // Новый буфер, пока можно; потом — вытеснить самые давние сетки
        if (nsbo_ < S_BOS) {
            ov_gpu_bo_t b;
            b.size = (uint64_t)S_BO_VERTS * sizeof(ov_gpu_vsvert_t);
            b.va = 0; b.handle = 0; b.pad = 0;
            if (ov_gpu_bo_create(&b) == 0 && b.va) {
                SBo& o = sbo_[nsbo_++];
                o.handle = b.handle;
                o.va = (ov_gpu_vsvert_t*)(uintptr_t)b.va;
                o.nverts = S_BO_VERTS;
                o.nfr = 0;
                sFree(nsbo_ - 1, 0, S_BO_VERTS);
                continue;
            }
        }
        int old = -1;
        for (int e = 0; e < nsent_; e++)
            if (sent_[e].bo >= 0 && sent_[e].last != sframe_ && (old < 0 || sent_[e].last < sent_[old].last)) old = e;
        if (old < 0) return false;
        // Вытесняем пачкой: одна запись часто меньше нужного куска
        uint32_t freed = 0;
        while (old >= 0 && freed < n * 2) {
            freed += sent_[old].n_op + sent_[old].n_cut;
            sRelease(sent_[old]);
            sent_[old].gen = 0;
            old = -1;
            for (int e = 0; e < nsent_; e++)
                if (sent_[e].bo >= 0 && sent_[e].last != sframe_ && (old < 0 || sent_[e].last < sent_[old].last)) old = e;
        }
    }
    return false;
}

void Rasterizer::sRelease(SEntry& e) {
    if (e.bo >= 0) sFree(e.bo, e.first, e.n_op + e.n_cut);
    e.bo = -1;
    e.n_op = e.n_cut = 0;
    delete[] e.bv;
    delete[] e.bf;
    e.bv = nullptr;
    e.bf = nullptr;
    e.blend = Mesh();
    e.src = nullptr;
    e.nsrc = 0;
}

// Текстуры поменялись (доли слоя, номера) — все сетки копировать заново
void Rasterizer::sInvalidate() {
    for (int e = 0; e < nsent_; e++) {
        sRelease(sent_[e]);
        sent_[e].gen = 0;
    }
}

// В начале кадра: можно ли рисовать сетки на GPU — есть служебный буфер,
// массив текстур скопирован в буфер GPU, свет только из вершин
bool Rasterizer::staticPrepare() {
    nsdraw_ = 0;
    nsup_ = 0;
    if (!(gpu_on_ && gpu_ok_ > 0) || vs_ok_ == 0 || cam_.light.ambient < 1.0f) return false;
    if (!sent_) {
        sent_ = new SEntry[S_MAX];
        sidx_ = new int[S_HASH];
        for (int i = 0; i < S_HASH; i++) sidx_[i] = -1;
        sup_ = new int[S_MAX];
        scmd_ = new ov_gpu_cmd_t[OV_GPU_MAX_CMDS];
    }
    if (!smisc_h_) {
        ov_gpu_bo_t b;
        b.size = kMiscConsts + (uint64_t)OV_GPU_MAX_CMDS * sizeof(ov_gpu_consts_t);
        b.va = 0; b.handle = 0; b.pad = 0;
        if (ov_gpu_bo_create(&b) != 0 || !b.va) { vs_ok_ = 0; return false; }
        smisc_h_ = b.handle;
        smisc_ = (uint8_t*)(uintptr_t)b.va;
        // Небо: один треугольник на весь кадр прямо в координатах отсечения
        ov_gpu_vsvert_t* v = (ov_gpu_vsvert_t*)smisc_;
        const float xs[3] = { -1.0f, 3.0f, -1.0f }, ys[3] = { -1.0f, -1.0f, 3.0f };
        for (int j = 0; j < 3; j++) {
            v[j].x = xs[j]; v[j].y = ys[j]; v[j].z = kSkyZ; v[j].glow = 0.0f;
            v[j].u = v[j].v = 0.0f; v[j].shade = 1.0f; v[j].layer = 0.0f;
        }
    }
    if (!gpuTextures()) return false;
    if (!stex_h_ || stex_n_ != gtex_n_) {
        if (stex_h_) { ov_gpu_bo_destroy(stex_h_); stex_h_ = 0; stex_ = nullptr; }
        ov_gpu_bo_t b;
        b.size = (uint64_t)gl_ * gl_ * gtex_n_ * 4;
        b.va = 0; b.handle = 0; b.pad = 0;
        if (ov_gpu_bo_create(&b) != 0 || !b.va) { vs_ok_ = 0; return false; }
        stex_h_ = b.handle;
        stex_ = (uint32_t*)(uintptr_t)b.va;
        const size_t n = (size_t)gl_ * gl_ * gtex_n_;
        for (size_t i = 0; i < n; i++) stex_[i] = garr_[i];
        stex_n_ = gtex_n_;
        sInvalidate();
    }
    return true;
}

void Rasterizer::drawStatic(const Mesh* parts, int np, const Mat4& model, uint64_t key, uint32_t gen) {
    if (!in_frame_ || !parts || np <= 0) return;
    int nf_all = 0;
    for (int p = 0; p < np; p++) if (parts[p].nf > 0 && parts[p].nv > 0) nf_all += parts[p].nf;
    if (!nf_all) return;
    if (!static_on_) { for (int p = 0; p < np; p++) draw(&parts[p], model); return; }
    for (int p = 0; p < np; p++)                      // вдруг кадр всё же достанется процессору
        if (parts[p].nv > max_nv_) max_nv_ = parts[p].nv;
    int e = sFind(key, true);
    if (e < 0) { for (int p = 0; p < np; p++) draw(&parts[p], model); return; }
    SEntry& s = sent_[e];
    if (s.gen != gen || !gen) {
        // Новое содержимое: старое место — свободно, грани — по видам текстур
        sRelease(s);
        s.gen = 0;
        uint32_t nop = 0, ncut = 0, nbl = 0;
        for (int p = 0; p < np; p++)
            for (int i = 0; i < parts[p].nf; i++) {
                const int t = parts[p].f[i].tex < ntex_ ? parts[p].f[i].tex : 0;
                const int m = tex_[t].mode;
                if (m == TEX_BLEND) nbl++;
                else if (m == TEX_CUTOUT) ncut++;
                else nop++;
            }
        if (nbl > 21845) nbl = 21845;                 // номера вершин — 16 бит
        if (nop + ncut) {
            int b;
            uint32_t first;
            if (!sAlloc((nop + ncut) * 3, &b, &first)) { for (int p = 0; p < np; p++) draw(&parts[p], model); return; }
            s.bo = b;
            s.first = first;
            s.n_op = nop * 3;
            s.n_cut = ncut * 3;
            sup_[nsup_++] = e;
        }
        if (nbl) {                                    // вода и стекло — своей маленькой сеткой процессору
            s.bv = new Vertex[nbl * 3];
            s.bf = new Face[nbl];
            uint32_t k = 0;
            for (int p = 0; p < np; p++)
                for (int i = 0; i < parts[p].nf && k < nbl; i++) {
                    const Face& f = parts[p].f[i];
                    const int t = f.tex < ntex_ ? f.tex : 0;
                    if (tex_[t].mode != TEX_BLEND) continue;
                    s.bv[k * 3 + 0] = parts[p].v[f.a];
                    s.bv[k * 3 + 1] = parts[p].v[f.b];
                    s.bv[k * 3 + 2] = parts[p].v[f.c];
                    s.bf[k] = f;
                    s.bf[k].a = (uint16_t)(k * 3);
                    s.bf[k].b = (uint16_t)(k * 3 + 1);
                    s.bf[k].c = (uint16_t)(k * 3 + 2);
                    k++;
                }
            s.blend.v = s.bv;
            s.blend.nv = (int)(k * 3);
            s.blend.f = s.bf;
            s.blend.nf = (int)k;
        }
        s.gen = gen;
    }
    s.last = sframe_;
    s.src = parts;                                    // сетка этого кадра: копировать или отдать процессору
    s.nsrc = np;
    if (s.n_op + s.n_cut) {
        if (nsdraw_ >= sdraw_cap_) {
            int nc = sdraw_cap_ ? sdraw_cap_ * 2 : 512;
            SDraw* nd = new SDraw[nc];
            for (int i = 0; i < nsdraw_; i++) nd[i] = sdraw_[i];
            delete[] sdraw_;
            sdraw_ = nd;
            sdraw_cap_ = nc;
        }
        sdraw_[nsdraw_].e = e;
        sdraw_[nsdraw_].model = model;
        nsdraw_++;
    }
    if (s.blend.nf) draw(&s.blend, model);
}

// Копия граней записи в её место буфера GPU (на рабочих ядрах: только
// запись в уже отображённую память). Вершины — по три на треугольник:
// непрозрачные, затем вырезы
void Rasterizer::uploadJob(int i, int thread) {
    (void)thread;
    SEntry& s = sent_[sup_[i]];
    ov_gpu_vsvert_t* base = sbo_[s.bo].va + s.first;
    ov_gpu_vsvert_t* op = base;
    ov_gpu_vsvert_t* cut = base + s.n_op;
    ov_gpu_vsvert_t* const op_end = base + s.n_op;
    ov_gpu_vsvert_t* const cut_end = cut + s.n_cut;
    for (int p = 0; p < s.nsrc; p++)
    for (int k = 0; k < s.src[p].nf; k++) {
        const Mesh& m = s.src[p];
        const Face& f = m.f[k];
        const int t = f.tex < ntex_ ? f.tex : 0;
        const int mode = tex_[t].mode;
        if (mode == TEX_BLEND) continue;
        ov_gpu_vsvert_t* o;
        if (mode == TEX_CUTOUT) { if (cut >= cut_end) continue; o = cut; cut += 3; }
        else { if (op >= op_end) continue; o = op; op += 3; }
        const float su = gsu_[t], sv = gsv_[t], layer = (float)t;
        const uint16_t idx[3] = { f.a, f.b, f.c };
        for (int j = 0; j < 3; j++) {
            const Vertex& v = m.v[idx[j]];
            o[j].x = v.pos.x; o[j].y = v.pos.y; o[j].z = v.pos.z;
            o[j].glow = v.glow;
            o[j].u = v.uv.x * su; o[j].v = v.uv.y * sv;
            o[j].shade = v.shade;
            o[j].layer = layer;
        }
    }
}

// Сетки, которые не пошли на GPU (с номера from), — обычными вызовами процессору
void Rasterizer::staticToCpu(int from) {
    for (int i = from; i < nsdraw_; i++) {
        const SEntry& s = sent_[sdraw_[i].e];
        for (int p = 0; p < s.nsrc; p++) draw(&s.src[p], sdraw_[i].model);   // у игры вершины всё ещё её
    }
    nsdraw_ = from;
}

// Константы вызова: строки матрицы (x, y, w — от проекции, z = 1/32, см.
// начало файла), туман, небо, ночь
static void put_consts(ov_gpu_consts_t* c, const Mat4& mvp, float fs, float fi, float dark, const float sky[6]) {
    for (int r = 0; r < 4; r++)
        for (int k = 0; k < 4; k++) c->m[r][k] = mvp.m[r * 4 + k];
    c->m[2][0] = c->m[2][1] = c->m[2][2] = 0.0f;
    c->m[2][3] = 1.0f / 32.0f;
    c->fog_start = fs;
    c->fog_inv = fi;
    c->zk = 1.0f;
    c->zb = 0.0f;
    for (int k = 0; k < 3; k++) {
        c->sky0[k] = sky[k] - 0.5f * sky[3 + k];  // у шейдера небо в пикселе y — sky0 + dy * (y + 0.5)
        c->sky_dy[k] = sky[3 + k];
    }
    c->sky0[3] = c->sky_dy[3] = 0.0f;
    c->dark = dark;
    c->pad[0] = c->pad[1] = c->pad[2] = 0.0f;
}

// Небо и мир (непрозрачное, вырезы) — одним ov_gpu_frame без ожидания.
// 0 — отправлено (метка в gfence_), иначе сетки уже отданы процессору
int Rasterizer::staticFrame() {
    svs_tris_ = svs_cmds_ = 0;
    sms_upload_ = 0.0f;
    if (!static_on_ || !nsdraw_) { staticToCpu(0); return -1; }
    uint64_t t0 = stsc();
    if (nsup_) jobs_.run(nsup_, upload_fn, this);
    if (tsc_per_ms_) sms_upload_ = (float)(stsc() - t0) / (float)tsc_per_ms_;

    // Цвета неба и туман — как у процессорного пути
    float sky[6];
    const float hk = h_ > 1 ? 1.0f / (float)(h_ - 1) : 1.0f;
    for (int c = 0; c < 3; c++) {
        int sh = 16 - c * 8;
        float ca = (float)((cam_.sky_top >> sh) & 255) / 255.0f, cb = (float)((cam_.sky_bottom >> sh) & 255) / 255.0f;
        sky[c] = ca;
        sky[3 + c] = (cb - ca) * hk;
    }
    const float fs = cam_.fog_start;
    const float fi = cam_.fog_end > cam_.fog_start ? 1.0f / (cam_.fog_end - cam_.fog_start) : 0.0f;
    const float dark = 1.0f - cam_.daylight;
    ov_gpu_consts_t* cb = (ov_gpu_consts_t*)(smisc_ + kMiscConsts);

    // Небо: матрица — единичная, туман 1 (начало 0, длина 1e-6), zout 0
    {
        Mat4 id = Mat4::identity();
        put_consts(&cb[0], id, 0.0f, 1e6f, 0.0f, sky);
        cb[0].m[2][2] = 1.0f;
        cb[0].m[2][3] = 0.0f;
        cb[0].zk = 0.0f;
    }
    int nc = 0;
    ov_gpu_cmd_t* c = scmd_;
    c[nc].vb = smisc_h_; c[nc].first = 0; c[nc].count = 3; c[nc].cb = smisc_h_; c[nc].cb_off = kMiscConsts;
    c[nc].mode = OV_GPU_ZCLEAR; c[nc].cull = 0;      // глубина — без пиксельного шейдера; небо — в конце
    nc++;
    // Сколько сеток влезет в пачку ядра (igpu_vs.h: 60 КБ команд). Вызов —
    // 14 слов (константы + 3DPRIMITIVE), смена буфера вершин — ещё 5, смена
    // режима — до 60; ядро оставляет запас 80 слов. Непрозрачные идут
    // подряд, потом вырезы — у каждой цепочки своя «прошлая» смена буфера
    int fit = 0, ncmd = 2;                            // очистка и небо
    int words = 1500;                                 // общее состояние пачки и небо, с запасом
    uint32_t pvb_op = 0, pvb_cut = 0;
    for (; fit < nsdraw_; fit++) {
        const SEntry& s = sent_[sdraw_[fit].e];
        const uint32_t vb = sbo_[s.bo].handle;
        int need_w = 0, need_c = 0;
        if (s.n_op) { need_w += 14 + (vb != pvb_op ? 5 : 0); need_c++; }
        if (s.n_cut) { need_w += 14 + (vb != pvb_cut ? 5 : 0); need_c++; }
        if (words + need_w + 120 > (int)((65536 - 4096) / 4) - 80 || ncmd + need_c > S_CMDS) break;
        words += need_w;
        ncmd += need_c;
        if (s.n_op) pvb_op = vb;
        if (s.n_cut) pvb_cut = vb;
    }
    for (int i = 0; i < fit; i++) put_consts(&cb[1 + i], vp_ * sdraw_[i].model, fs, fi, dark, sky);
    int tris = 0;
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < fit; i++) {
            const SEntry& s = sent_[sdraw_[i].e];
            const uint32_t n = pass ? s.n_cut : s.n_op;
            if (!n) continue;
            c[nc].vb = sbo_[s.bo].handle;
            c[nc].first = s.first + (pass ? s.n_op : 0);
            c[nc].count = n;
            c[nc].cb = smisc_h_;
            c[nc].cb_off = kMiscConsts + (uint32_t)(1 + i) * (uint32_t)sizeof(ov_gpu_consts_t);
            c[nc].mode = pass ? OV_GPU_CUTOUT : OV_GPU_OPAQUE;
            c[nc].cull = 1;
            nc++;
            tris += (int)(n / 3);
        }
    // Небо — после мира, только где глубина осталась от очистки (z неба в
    // вершинах тот же, kSkyZ): дешёвый шейдер, и только по пустым пикселям
    c[nc] = c[0];
    c[nc].mode = OV_GPU_SKYLAST;
    nc++;
    ov_gpu_frame_t f;
    f.target = color_; f.zout = gpuZout(); f.cmds = c;
    f.target_pitch = (uint32_t)w_ * 4; f.zout_pitch = (uint32_t)w_ * 4;
    f.w = (uint16_t)w_; f.h = (uint16_t)h_; f.tw = (uint16_t)gl_; f.th = (uint16_t)gl_;
    f.layers = (uint16_t)gtex_n_; f.pad0 = 0;
    f.tex = stex_h_; f.tex_off = 0;
    f.ncmds = (uint32_t)nc; f.flags = OV_GPU_ASYNC;
    f.gpu_us = f.map_us = f.gt_mhz = f.fence = 0; f.pad1 = 0;
    int r = ov_gpu_frame(&f);
    if (r != 0) {
        // -16 — GPU занят другой программой: в следующем кадре ещё раз; иначе
        // ядро не умеет этого кадра (старое ядро, ошибка) — до F6 без него
        // -3 — не хватило места (пачка, память ядра): тоже в следующем кадре
        if (r != -16 && r != -3) vs_ok_ = 0;
        staticToCpu(0);
        return -1;
    }
    gfence_[gnf_++] = f.fence;
    gmap_us_ += f.map_us;
    staticToCpu(fit);                                 // не влезшие в пачку — процессору
    svs_tris_ = tris;
    svs_cmds_ = nc;
    return 0;
}

void Rasterizer::staticStats() {
    FrameStats& s = stats_;
    s.vs_tris = svs_tris_;
    s.vs_cmds = svs_cmds_;
    s.vs_mb = (float)nsbo_ * (float)S_BO_VERTS * (float)sizeof(ov_gpu_vsvert_t) / (1024.0f * 1024.0f);
    s.ms_upload = sms_upload_;
    s.submitted += svs_tris_;
    s.drawn += svs_tris_;
}

} // namespace ov
