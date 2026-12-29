#ifndef OVCRAFT_ENTITY_H
#define OVCRAFT_ENTITY_H
// =============================================================================
// entity.h — всё, что ходит по миру, кроме самого игрока: мобы (entities.h)
// и выпавшие предметы. Здесь же рисуется тело игрока (с третьего лица).
//
// Мобы — фиксированный массив слотов: никто не выделяет память на ходу.
// Физика — та же коробка, что у игрока (game/physics), поведение свиньи —
// бродить, иногда стоять, смотреть на игрока, после удара убегать.
// =============================================================================

#include "engine/ovengine_ll.h"
#include "entities.h"
#include "game/model.h"
#include "game/physics.h"
#include "libui/ui.h"

class World;
class Player;
class Inventory;

struct Entity {
    uint8_t type = 0;
    bool alive = false;
    phys::Body body;
    float yaw = 0.0f, head_yaw = 0.0f, head_pitch = 0.0f;
    int health = 0;
    float hurt = 0.0f, invuln = 0.0f;   // красная вспышка и неуязвимость после удара
    float death = 0.0f;                 // > 0 — падает на бок (секунды)
    float walk_dist = 0.0f, walk_amount = 0.0f;
    // Поведение
    float ai_t = 0.0f, target_yaw = 0.0f, panic = 0.0f;
    bool walking = false;
    // Выпавший предмет
    uint16_t item = 0;
    uint16_t wear = 0;                  // износ, если это инструмент
    int count = 0;
    float age = 0.0f, pickup = 0.0f;
    float attack_t = 0.0f, burn_t = 0.0f;   // зомби: перезарядка удара, горение на солнце
    bool chasing = false;                   // зомби идёт к игроку
};

class Entities {
public:
    static const int MAX = 160;

    // Модели и развёртки всех типов (и красные копии для вспышки урона)
    bool init(ov::Renderer& r);
    const char* error() const { return err_; }

    // Сила дня 0..1 (ночь — меньше): ночью свиньи не появляются, появляются зомби
    float daylight = 1.0f;
    void update(float dt, World& w, Player& p, Inventory& inv);
    // Яркость каждой модели — по свету в её клетке (World::brightness)
    void draw(ov::Renderer& r, const ov::Vec3& eye, const World& w) const;
    // Тело игрока: в руке held, swing — взмах 0..1
    // armor — надетое (4 номера: шлем, нагрудник, поножи, ботинки) или nullptr
    void draw_player(ov::Renderer& r, const Player& p, uint16_t held, float swing, float light = -1.0f,
                     const uint16_t* armor = nullptr) const;
    // Броня поверх модели body в позе pose: каждая надетая вещь — своя часть
    // armor.mdl с позой части тела. sink — вместо движка (предпросмотр в
    // инвентаре рисует сам): получает модель брони, её позу и base
    // Игрок в инвентаре (рамка окна; смотрит на курсор mx, my; s — масштаб интерфейса)
    void preview_player(ui_win_t* w, int x, int y, int ww, int hh, int mx, int my, int s, const uint16_t* worn) const;
    typedef void (*ArmorSink)(void* ctx, const Model& m, const Model::Pose& pose, const ov::Mat4& base);
    void draw_armor(ov::Renderer* r, const Model& body, const Model::Pose& pose, const ov::Mat4& base,
                    const uint16_t* armor, float light, ArmorSink sink, void* ctx) const;

    // Ближайший моб на луче (не предметы): номер или -1
    int raycast(const ov::Vec3& from, const ov::Vec3& dir, float max_dist, float* dist) const;
    void attack(int i, int damage, const ov::Vec3& from);
    void drop(const ov::Vec3& pos, const ov::Vec3& vel, uint16_t id, int count, float pickup_delay, uint16_t wear = 0);
    // Выбросить из руки игрока вперёд
    void throw_from(const Player& p, uint16_t id, int count, uint16_t wear = 0);
    int spawn(uint8_t type, const ov::Vec3& pos);
    void spawn_falling(World& w, int x, int y, int z, uint8_t block);   // песок без опоры (World::take_falls)
    int spawn_near(World& w, const ov::Vec3& at, float rmin, float rmax, int n);   // сколько появилось

    int count(uint8_t type) const;
    const Entity& at(int i) const { return ents_[i]; }
    const Model& model(uint8_t type) const { return models_[type]; }

private:
    void update_mob(Entity& e, float dt, World& w, Player& p);
    void update_item(Entity& e, float dt, World& w, Player& p, Inventory& inv);
    void draw_mob(ov::Renderer& r, const Entity& e, float light) const;
    bool try_spawn(World& w, float x, float z);
    bool try_spawn_zombie(World& w, float x, float z);
    void update_zombie(Entity& e, float dt, World& w, Player& p);
    void update_falling(Entity& e, float dt, World& w);
    float rnd();

    Entity ents_[MAX];
    uint8_t spawn_animal_ = ENT_PIG;                // кого ставит try_spawn / spawn_near
    Model models_[ENT_TYPE_COUNT];
    Model armor_[2];                                // броня: железная, кожаная (та же модель)
    bool has_armor_ = false;
    bool has_model_[ENT_TYPE_COUNT] = {};
    uint32_t seed_ = 0x9E3779B9u;
    float spawn_t_ = 0.0f;
    const char* err_ = nullptr;
};

#endif
