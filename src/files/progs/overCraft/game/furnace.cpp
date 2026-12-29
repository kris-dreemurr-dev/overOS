// =============================================================================
// furnace.cpp — печи (см. furnace.h).
// =============================================================================

#include "furnace.h"
#include "items.h"
#include "world/world.h"

namespace smelt {

uint16_t result(uint16_t id) {
    switch (id) {
        case PORKCHOP: return COOKED_PORKCHOP;
        case BEEF:     return COOKED_BEEF;
        case SAND:     return GLASS;
        case LOG:      return CHARCOAL;
        case COBBLE:   return STONE;
        case COAL_ORE: return COAL;
        case IRON_ORE: return IRON_INGOT;
        case CLAY_BALL: return BRICK_ITEM;
        default:       return 0;
    }
}

// Секунды горения (Minecraft: уголь — 8 плавок, бревно и доски — 1.5, палка — половина)
float fuel_time(uint16_t id) {
    switch (id) {
        case COAL: case CHARCOAL:              return 80.0f;
        case LOG: case PLANKS: case CRAFTING_TABLE: return 15.0f;
        case WOOD_PICKAXE: case WOOD_AXE: case WOOD_SHOVEL: case WOOD_SWORD: case DOOR_ITEM: return 10.0f;
        case STICK:                            return 5.0f;
        default:                               return 0.0f;
    }
}

} // namespace smelt

Furnace* Furnaces::at(int x, int y, int z) {
    for (int i = 0; i < MAX; i++)
        if (f_[i].used && f_[i].x == x && f_[i].y == y && f_[i].z == z) return &f_[i];
    return nullptr;
}

Furnace* Furnaces::open(int x, int y, int z) {
    if (Furnace* f = at(x, y, z)) return f;
    for (int i = 0; i < MAX; i++)
        if (!f_[i].used) {
            f_[i] = Furnace();
            f_[i].used = true;
            f_[i].x = x; f_[i].y = y; f_[i].z = z;
            return &f_[i];
        }
    return nullptr;
}

int Furnaces::remove(int x, int y, int z, Stack out[3]) {
    Furnace* f = at(x, y, z);
    if (!f) return 0;
    int n = 0;
    if (!f->in.empty()) out[n++] = f->in;
    if (!f->fuel.empty()) out[n++] = f->fuel;
    if (!f->out.empty()) out[n++] = f->out;
    f->used = false;
    return n;
}

int Furnaces::count() const {
    int n = 0;
    for (int i = 0; i < MAX; i++) n += f_[i].used;
    return n;
}

void Furnaces::update(float dt, World& w) {
    for (int i = 0; i < MAX; i++) {
        Furnace& f = f_[i];
        if (!f.used) continue;
        uint8_t b = w.get(f.x, f.y, f.z);
        if (!is_furnace(b)) {
            // Чанк ещё не загружен (AIR) — ждём; иначе печи больше нет
            continue;
        }
        const uint16_t res = f.in.empty() ? 0 : smelt::result(f.in.id);
        const bool fits = res && (f.out.empty() || (f.out.id == res && f.out.count < item_max_stack(res)));
        if (f.burn > 0.0f) f.burn -= dt;
        if (f.burn <= 0.0f && fits && !f.fuel.empty() && smelt::fuel_time(f.fuel.id) > 0.0f) {
            f.burn = f.burn_max = smelt::fuel_time(f.fuel.id);   // подбросить топливо
            if (--f.fuel.count <= 0) f.fuel.clear();
        }
        if (f.burn > 0.0f && fits) {
            f.cook += dt;
            if (f.cook >= smelt::COOK_TIME) {
                f.cook = 0.0f;
                if (f.out.empty()) { f.out.id = res; f.out.count = 0; f.out.wear = 0; }
                f.out.count++;
                if (--f.in.count <= 0) f.in.clear();
            }
        } else if (f.cook > 0.0f) {
            f.cook -= dt * 2.0f;                                   // огонь погас — остывает
            if (f.cook < 0.0f) f.cook = 0.0f;
        }
        if (f.burn < 0.0f) f.burn = 0.0f;
        // Горящая печь — свой блок (светит), той же стороной
        const bool lit = f.burn > 0.0f;
        const int side = (b - FURNACE) & 3;
        const uint8_t want = (uint8_t)((lit ? FURNACE_LIT : FURNACE) + side);
        if (want != b) w.set(f.x, f.y, f.z, want);
    }
}
