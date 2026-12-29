// =============================================================================
// physics.cpp — столкновения коробки с миром (см. physics.h).
// =============================================================================

#include "physics.h"
#include "world/world.h"
#include "blocks.h"

using ov::Vec3;

namespace phys {

namespace { const float EPS = 0.001f; }

// Твёрдая коробка клетки в координатах мира; false — сквозь клетку можно пройти.
// Незагруженная клетка — твёрдая целиком (не провалиться, пока мир строится)
static bool cell_box(const World& w, int x, int y, int z, float b[6]) {
    if (!w.solid(x, y, z)) return false;
    uint8_t id = w.get(x, y, z);
    block_shape_box(id, b);
    if (y < 0 || block_info(id).shape == SHAPE_CUBE) { b[0] = 0; b[1] = 1; b[2] = 0; b[3] = 1; b[4] = 0; b[5] = 1; }
    b[0] += (float)x; b[1] += (float)x; b[2] += (float)y; b[3] += (float)y; b[4] += (float)z; b[5] += (float)z;
    return true;
}

// Коробка тела [pos - hw, pos + hw] x [pos.y, pos.y + h] против клеток вокруг.
// limit: если не ноль, по оси axis ищет ближайшую грань препятствия:
// dir > 0 — минимальную нижнюю, dir < 0 — максимальную верхнюю
static bool overlap(const World& w, const Vec3& pos, float hw, float h, int axis, int dir, float* limit) {
    const float lo[3] = { pos.x - hw + EPS, pos.y + EPS, pos.z - hw + EPS };
    const float hi[3] = { pos.x + hw - EPS, pos.y + h - EPS, pos.z + hw - EPS };
    bool any = false;
    for (int y = ifloor(lo[1]); y <= ifloor(hi[1]); y++)
        for (int z = ifloor(lo[2]); z <= ifloor(hi[2]); z++)
            for (int x = ifloor(lo[0]); x <= ifloor(hi[0]); x++) {
                float b[6];
                if (!cell_box(w, x, y, z, b)) continue;
                if (hi[0] <= b[0] || lo[0] >= b[1] || hi[1] <= b[2] || lo[1] >= b[3] || hi[2] <= b[4] || lo[2] >= b[5]) continue;
                if (!limit) return true;
                float v = dir > 0 ? b[axis * 2] : b[axis * 2 + 1];
                if (!any || (dir > 0 ? v < *limit : v > *limit)) *limit = v;
                any = true;
            }
    return any;
}

bool collides(const World& w, const Vec3& pos, float hw, float h) {
    return overlap(w, pos, hw, h, 0, 0, nullptr);
}

bool move_axis(const World& w, Body& b, int axis, float delta) {
    if (delta == 0.0f) return false;
    float* p = axis == 0 ? &b.pos.x : (axis == 1 ? &b.pos.y : &b.pos.z);
    float* v = axis == 0 ? &b.vel.x : (axis == 1 ? &b.vel.y : &b.vel.z);
    float old = *p;
    *p += delta;
    float edge = 0.0f;
    if (!overlap(w, b.pos, b.hw, b.h, axis, delta > 0 ? 1 : -1, &edge)) return false;
    // Встать вплотную к ближайшей грани препятствия (у двери — к пластине, не к клетке)
    if (axis == 1) *p = delta > 0 ? edge - b.h - EPS : edge + EPS;
    else *p = delta > 0 ? edge - b.hw - EPS : edge + b.hw + EPS;
    if ((delta > 0 && *p < old) || (delta < 0 && *p > old) || collides(w, b.pos, b.hw, b.h)) *p = old;   // крайний случай
    if (axis == 1 && delta < 0) b.on_ground = true;
    *v = 0.0f;
    return true;
}

void move(const World& w, Body& b, const Vec3& d) {
    b.on_ground = false;
    b.hit_wall = false;
    move_axis(w, b, 1, d.y);
    if (move_axis(w, b, 0, d.x)) b.hit_wall = true;
    if (move_axis(w, b, 2, d.z)) b.hit_wall = true;
}

bool ground_below(const World& w, const Vec3& pos, float hw) {
    return collides(w, Vec3(pos.x, pos.y - 0.6f, pos.z), hw, 0.55f);
}

} // namespace phys
