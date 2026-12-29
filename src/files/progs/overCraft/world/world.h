#ifndef OVCRAFT_WORLD_H
#define OVCRAFT_WORLD_H
// =============================================================================
// world.h — мир вокруг игрока.
//
// Чанки лежат в квадрате (2L+1) x (2L+1) слотов, где L = VIEW_MAX + 1:
// слот выбирается по координатам чанка по модулю, поэтому при ходьбе далёкий
// чанк просто уступает свой слот новому, и ничего не двигается в памяти.
// Видны чанки в радиусе radius() (ползунок «дальность прорисовки»); кольцо за
// ним генерируется, но не рисуется: сетке нужны соседи (грани на границе и
// тени в углах). Дальше кольца чанки выбрасываются (память сеток).
//
// Каждый кадр update() берёт ближайшие к игроку недостающие чанки и
// раздаёт их движку на все ядра (oe_parallel): сначала генерацию, потом
// сетки. Всё, что эти задачи пишут, выделено заранее основным потоком.
//
// Правки игрока хранятся списком и накладываются при каждой генерации чанка,
// так что сломанный блок не возвращается, когда уходишь и приходишь обратно.
// =============================================================================

#include "chunk.h"
#include "generator.h"
#include "mesher.h"
#include "engine/ovengine_ll.h"

struct RayHit {
    bool hit = false;
    int x, y, z;            // блок, в который попали
    int px, py, pz;         // клетка перед ним (сюда ставится новый блок)
    float dist;
};

class World {
public:
    static const int L = cfg::VIEW_MAX + 1;
    static const int D = 2 * L + 1;

    bool init(ov::Renderer* r);

    // Подготовить чанки вокруг точки (генерация и сетки на всех ядрах)
    void update(const ov::Vec3& pos);
    bool ready_at(const ov::Vec3& pos) const;          // чанк под игроком построен
    int progress_percent(const ov::Vec3& pos) const;   // сколько видимых чанков готово

    uint8_t get(int x, int y, int z) const;            // незагруженное — AIR
    bool solid(int x, int y, int z) const;             // незагруженное — твёрдое (не провалиться)
    bool set(int x, int y, int z, uint8_t b);
    // Свет клетки: небо << 4 | факелы (0..15). Чанк без сетки — как под открытым небом
    uint8_t light(int x, int y, int z) const;
    // Яркость модели в клетке (моб, рука, предмет): как у вершин мира, max(небо * день, факелы)
    float brightness(const ov::Vec3& p, float daylight) const;
    int surface(int x, int z) const { return gen::surface_height(x, z); }

    void draw(ov::Renderer& r, const ov::Mat4& view_proj, const ov::Vec3& eye);
    // Вода течёт (шаг 0.25 с, как 5 тиков Minecraft) — звать каждый кадр
    void tick(float dt);
    int water_pending() const;                         // клеток ждут шага воды
    // Песок, потерявший опору в этом шаге: (x, y, z) — блок уже убран, игра
    // делает из него падающую сущность. Вернёт число, список очищается
    int take_falls(int out[][3], int max);

    // Правки мира — для сохранения (game/save.cpp)
    const BlockEdit* edits(int* n) const { *n = nedits_; return edits_; }
    // Построенные сейчас чанки (для экспорта в Minecraft)
    int loaded_chunks(int out[][2], int max) const;
    const Chunk* loaded_chunk(int cx, int cz) const;   // nullptr — не построен
    void load_edits(const BlockEdit* e, int n);        // заменить все правки (чанки строятся заново)
    RayHit raycast(const ov::Vec3& from, const ov::Vec3& dir, float max_dist) const;

    int chunks_loaded() const;
    // Дальность прорисовки (cfg::VIEW_MIN..VIEW_MAX), меняется на ходу
    void set_radius(int r);
    int radius() const { return radius_; }
    int sections_drawn() const { return drawn_; }

private:
    Chunk* slot(int cx, int cz);
    const Chunk* find(int cx, int cz) const;
    const Chunk* find_generated(int cx, int cz) const;
    void mark_dirty_around(int cx, int cz);

    static void gen_job(void* ctx, int i, int thread);
    static void mesh_job(void* ctx, int i, int thread);

    ov::Renderer* r_ = nullptr;
    Chunk* chunks_ = nullptr;                        // D * D слотов
    MeshScratch* scratch_ = nullptr;                 // по одной рамке на поток
    int threads_ = 1;
    BlockEdit* edits_ = nullptr;
    int nedits_ = 0, edits_cap_ = 0;
    int* eidx_ = nullptr;                            // хеш клетка -> номер правки
    int ehash_ = 0;
    void rehash_edits();
    void record_edit(int x, int y, int z, uint8_t b);
    // Вода: клетки, которые надо проверить на следующем шаге (без повторов)
    static const int WQ_MAX = 1 << 15, WQ_HASH = 1 << 16;
    uint64_t* wq_[2] = { nullptr, nullptr };
    uint64_t* wseen_ = nullptr;
    int nwq_ = 0;
    float water_t_ = 0.0f;
    void water_wake(int x, int y, int z);
    // Падающие блоки (песок): клетки, где мог потерять опору, — каждый тик 0.05 с
    static const int FQ_MAX = 1 << 12;
    uint64_t* fq_[2] = { nullptr, nullptr };
    int nfq_ = 0;
    float fall_t_ = 0.0f;
    static const int FALLS_MAX = 64;
    int falls_[FALLS_MAX][3];
    int nfalls_ = 0;
    uint8_t water_want(int x, int y, int z) const;
    void tick_falling();
    Chunk* batch_[64];
    int nbatch_ = 0;
    int drawn_ = 0;
    // Чанки видимого круга от ближних к дальним: так z-буфер сразу отбрасывает
    // то, что закрыто ближними холмами, и дальние пиксели не красятся зря
    int order_[(2 * cfg::VIEW_MAX + 1) * (2 * cfg::VIEW_MAX + 1)][2];
    int norder_ = 0;
    int radius_ = cfg::VIEW_RADIUS;
};

#endif
