// =============================================================================
// save.cpp — сохранение мира (см. save.h).
// =============================================================================

#include "save.h"
#include "config.h"
#include "items.h"
#include "world/world.h"
#include "game/player.h"
#include "game/inventory.h"
#include "game/furnace.h"

namespace save {

namespace {

struct Writer {
    uint8_t* p; uint32_t n = 0, cap; bool ok = true;
    Writer(uint8_t* b, uint32_t c) : p(b), cap(c) {}
    void bytes(const void* v, uint32_t k) {
        if (n + k > cap) { ok = false; return; }
        const uint8_t* s = (const uint8_t*)v;
        for (uint32_t i = 0; i < k; i++) p[n + i] = s[i];
        n += k;
    }
    void u8(uint8_t v) { bytes(&v, 1); }
    void u16(uint16_t v) { bytes(&v, 2); }
    void u32(uint32_t v) { bytes(&v, 4); }
    void i32(int32_t v) { bytes(&v, 4); }
    void f32(float v) { bytes(&v, 4); }
    void stack(const Stack& s) { u16(s.empty() ? 0 : s.id); u16(s.wear); i32(s.empty() ? 0 : s.count); }
};

struct Reader {
    const uint8_t* p; uint32_t n, at = 0; bool ok = true;
    Reader(const uint8_t* b, uint32_t c) : p(b), n(c) {}
    void bytes(void* v, uint32_t k) {
        uint8_t* d = (uint8_t*)v;
        if (at + k > n) { ok = false; for (uint32_t i = 0; i < k; i++) d[i] = 0; return; }
        for (uint32_t i = 0; i < k; i++) d[i] = p[at + i];
        at += k;
    }
    uint8_t u8() { uint8_t v; bytes(&v, 1); return v; }
    uint16_t u16() { uint16_t v; bytes(&v, 2); return v; }
    uint32_t u32() { uint32_t v; bytes(&v, 4); return v; }
    int32_t i32() { int32_t v; bytes(&v, 4); return v; }
    float f32() { float v; bytes(&v, 4); return v; }
    Stack stack() {
        Stack s;
        s.id = u16(); s.wear = u16(); s.count = i32();
        if (!item_valid(s.id) || s.count <= 0 || s.count > 64) s.clear();   // мусор — пусто
        return s;
    }
};

const uint32_t EDIT_BYTES = 10;           // x (4), y (1), z (4), блок (1)

} // namespace

uint32_t size_bound(const World& w) {
    int ne = 0;
    w.edits(&ne);
    return 256 + (Inventory::SIZE + 4) * 8 + Furnaces::MAX * 48 + (uint32_t)ne * EDIT_BYTES;
}

uint32_t pack(uint8_t* buf, uint32_t cap, const World& w, const Player& p, const Inventory& inv, Furnaces& f, float day_t) {
    Writer o(buf, cap);
    o.bytes("OVCW", 4);
    o.u32(VERSION);
    o.u32(cfg::SEED);
    o.f32(day_t);
    o.f32(p.pos.x); o.f32(p.pos.y); o.f32(p.pos.z);
    o.f32(p.yaw); o.f32(p.pitch);
    o.i32(p.health); o.i32(p.food);
    o.f32(p.saturation); o.f32(p.exhaustion); o.f32(p.air);
    o.u8(p.spectator ? 2 : (p.creative ? 1 : 0)); o.u8(p.flying ? 1 : 0); o.u8((uint8_t)inv.selected); o.u8(p.dead ? 1 : 0);
    for (int i = 0; i < Inventory::SIZE; i++) o.stack(inv.slots[i]);
    for (int i = 0; i < 4; i++) o.stack(inv.armor[i]);
    uint32_t nf = 0;
    for (int i = 0; i < Furnaces::MAX; i++) if (f.slot(i).used) nf++;
    o.u32(nf);
    for (int i = 0; i < Furnaces::MAX; i++) {
        const Furnace& q = f.slot(i);
        if (!q.used) continue;
        o.i32(q.x); o.i32(q.y); o.i32(q.z);
        o.stack(q.in); o.stack(q.fuel); o.stack(q.out);
        o.f32(q.burn); o.f32(q.burn_max); o.f32(q.cook);
    }
    int ne = 0;
    const BlockEdit* e = w.edits(&ne);
    o.u32((uint32_t)ne);
    for (int i = 0; i < ne; i++) { o.i32(e[i].x); o.u8((uint8_t)e[i].y); o.i32(e[i].z); o.u8(e[i].block); }
    o.bytes("END.", 4);
    return o.ok ? o.n : 0;
}

bool unpack(const uint8_t* buf, uint32_t n, World& w, Player& p, Inventory& inv, Furnaces& f, float* day_t) {
    Reader in(buf, n);
    char magic[4];
    in.bytes(magic, 4);
    if (!in.ok || magic[0] != 'O' || magic[1] != 'V' || magic[2] != 'C' || magic[3] != 'W') return false;
    if (in.u32() != VERSION) return false;
    const bool same_world = in.u32() == cfg::SEED;
    // Сначала всё — во временные, и только целиком прочитанный файл меняет игру
    float dt = in.f32();
    float px = in.f32(), py = in.f32(), pz = in.f32(), yaw = in.f32(), pitch = in.f32();
    int health = in.i32(), food = in.i32();
    float sat = in.f32(), exh = in.f32(), air = in.f32();
    uint8_t creative = in.u8(), flying = in.u8(), sel = in.u8(), dead = in.u8();
    static Stack slots[Inventory::SIZE], armor[4];
    for (int i = 0; i < Inventory::SIZE; i++) slots[i] = in.stack();
    for (int i = 0; i < 4; i++) armor[i] = in.stack();
    const uint32_t nf = in.u32();
    if (!in.ok || nf > (uint32_t)Furnaces::MAX) return false;
    static Furnace furn[Furnaces::MAX];
    for (uint32_t i = 0; i < nf; i++) {
        Furnace& q = furn[i];
        q = Furnace();
        q.used = true;
        q.x = in.i32(); q.y = in.i32(); q.z = in.i32();
        q.in = in.stack(); q.fuel = in.stack(); q.out = in.stack();
        q.burn = in.f32(); q.burn_max = in.f32(); q.cook = in.f32();
    }
    const uint32_t ne = in.u32();
    if (!in.ok || (uint64_t)ne * EDIT_BYTES > (uint64_t)(n - in.at)) return false;
    BlockEdit* e = new BlockEdit[ne ? ne : 1];
    for (uint32_t i = 0; i < ne; i++) {
        e[i].x = in.i32(); e[i].y = in.u8(); e[i].z = in.i32(); e[i].block = in.u8();
        if (e[i].block >= BLOCK_COUNT) e[i].block = AIR;
    }
    char end[4];
    in.bytes(end, 4);
    if (!in.ok || end[0] != 'E' || end[3] != '.') { delete[] e; return false; }

    // Прочитано целиком — применить
    if (same_world) w.load_edits(e, (int)ne);
    delete[] e;
    *day_t = dt >= 0.0f && dt < 1.0f ? dt : 0.02f;
    p.pos = ov::Vec3(px, py, pz);
    p.vel = ov::Vec3();
    p.yaw = yaw; p.pitch = pitch; p.body_yaw = yaw;
    p.health = health > 0 && health <= cfg::MAX_HEALTH ? health : cfg::MAX_HEALTH;
    p.food = food >= 0 && food <= cfg::MAX_FOOD ? food : cfg::MAX_FOOD;
    p.saturation = sat; p.exhaustion = exh; p.air = air;
    p.set_creative(creative != 0);                      // 0 выживание, 1 творческий, 2 наблюдатель
    p.flying = flying != 0 && p.creative;
    if (creative == 2) p.set_spectator(true);
    (void)dead;                                          // умер и вышел — появится живым на месте
    for (int i = 0; i < Inventory::SIZE; i++) inv.slots[i] = slots[i];
    for (int i = 0; i < 4; i++) inv.armor[i] = armor[i];
    inv.selected = sel < Inventory::BAR ? sel : 0;
    for (int i = 0; i < Furnaces::MAX; i++) f.slot(i) = Furnace();
    for (uint32_t i = 0; i < nf; i++) f.slot((int)i) = furn[i];
    return true;
}

} // namespace save
