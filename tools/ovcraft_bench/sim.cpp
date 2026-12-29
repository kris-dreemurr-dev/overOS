// Имитация игры overCraft на основной машине (под AddressSanitizer): мир,
// игрок, свиньи, предметы, инвентарь и кадр движка — тот же код, что в
// main.cpp, только ввод скриптовый. Игрок бежит, крутит головой, прыгает,
// ломает и ставит блоки, бьёт свиней. Ловит порчу памяти и падения, которые
// в QEMU мышью не воспроизвести. tools/ovcraft_bench/run.sh sim [кадров]
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "engine/ovengine_ll.h"
#include "world/world.h"
#include "game/player.h"
#include "game/entity.h"
#include "game/inventory.h"
#include "game/shapes.h"
#include "game/hand.h"
#include "game/icons.h"
#include "game/hud.h"
#include "game/tools.h"
#include "game/furnace.h"
#include "game/save.h"
#include "game/mcexport.h"
#include <sys/stat.h>
#include "game/crafting.h"
#include "game/physics.h"
#include "config.h"
#include "items.h"
uint64_t bench_tsc_per_ms = 1000000;
using namespace ov;

static World g_world;
static Player g_player;
static Entities g_ents;
static Inventory g_inv;
static HandAnim g_hand;
static InventoryScreen g_scr;
static Furnaces g_furn;

// Самопроверки на настоящем мире: рецепты, печь, свет, двери
static int s_bad;
static void expect(bool ok, const char* what) { if (!ok) { s_bad++; fprintf(stderr, "НЕ ТО: %s\n", what); } }
static void settle() { for (int i = 0; i < 40; i++) g_world.update(g_player.pos); }
static void world_checks() {
    uint16_t g[9] = { COBBLE, COBBLE, COBBLE, COBBLE, 0, COBBLE, COBBLE, COBBLE, COBBLE };
    expect(craft::match(g, 3).id == FURNACE, "кольцо булыжника — печь");
    uint16_t t1[4] = { COAL, 0, STICK, 0 }, t2[4] = { 0, CHARCOAL, 0, STICK };
    expect(craft::match(t1, 2).id == TORCH && craft::match(t1, 2).count == 4, "уголь над палкой — 4 факела");
    expect(craft::match(t2, 2).id == TORCH, "древесный уголь — тоже факелы");
    uint16_t d[9] = { PLANKS, PLANKS, 0, PLANKS, PLANKS, 0, PLANKS, PLANKS, 0 };
    expect(craft::match(d, 3).id == DOOR_ITEM && craft::match(d, 3).count == 3, "2x3 досок — 3 двери");
    const int px = phys::ifloor(g_player.pos.x), pz = phys::ifloor(g_player.pos.z), top = g_world.surface(px, pz);
    // Печь: песок + уголь -> стекло; горит — блок «горящая печь»
    const int fx = px + 2, fy = top + 1, fz = pz;
    g_world.set(fx, fy, fz, FURNACE + 1);
    Furnace* f = g_furn.open(fx, fy, fz);
    expect(f != nullptr, "печь заводится");
    if (f) {
        f->in.id = SAND; f->in.count = 3; f->fuel.id = COAL; f->fuel.count = 1;
        for (int i = 0; i < 60 * 25; i++) g_furn.update(1.0f / 60.0f, g_world);
        expect(f->out.id == GLASS && f->out.count == 2, "за 25 с — 2 стекла");
        expect(g_world.get(fx, fy, fz) == FURNACE_LIT + 1, "горящая печь — свой блок той же стороной");
        Stack st[3];
        expect(g_furn.remove(fx, fy, fz, st) == 2, "сломанная печь отдаёт песок и стекло (уголь сгорел)");
        g_world.set(fx, fy, fz, AIR);
    }
    // Свет: пустота под землёй, факел посередине
    const int cy = top - 12;
    for (int y = cy - 3; y <= cy + 3; y++)
        for (int z = pz - 4; z <= pz + 4; z++)
            for (int x = px - 4; x <= px + 4; x++) g_world.set(x, y, z, AIR);
    g_world.set(px, cy - 1, pz, STONE);
    g_world.set(px, cy, pz, TORCH);
    settle();
    uint8_t l0 = g_world.light(px + 1, cy, pz), l3 = g_world.light(px + 3, cy, pz);
    fprintf(stderr, "свет у факела: рядом %d, через 3 — %d, небо %d; над землёй небо %d\n",
            l0 & 15, l3 & 15, l0 >> 4, g_world.light(px, top + 3, pz) >> 4);
    expect((l0 & 15) == 13 && (l3 & 15) == 11, "факел: 14 в клетке, -1 за шаг");
    expect((l0 >> 4) == 0, "под землёй неба нет");
    expect((g_world.light(px, top + 3, pz) >> 4) == 15, "над землёй — небо 15");
    expect(g_world.brightness(Vec3(px + 1.5f, cy + 0.5f, pz + 0.5f), 0.12f) > 0.5f, "у факела светло и ночью");
    // Дверь: пластина у стороны 0 (z от 0 до 3/16), открытая — у стороны 1
    const int dx = px - 3, dy = top + 1, dz = pz + 3;
    g_world.set(dx, dy - 1, dz, STONE);
    g_world.set(dx, dy, dz, door_id(0, false, false));
    g_world.set(dx, dy + 1, dz, door_id(0, false, true));
    expect(phys::collides(g_world, Vec3(dx + 0.5f, dy, dz + 0.1f), 0.3f, 1.8f), "в закрытую дверь не войти");
    expect(!phys::collides(g_world, Vec3(dx + 0.5f, dy, dz + 0.6f), 0.25f, 1.8f), "за пластиной двери — свободно");
    g_world.set(dx, dy, dz, door_id(0, true, false));
    g_world.set(dx, dy + 1, dz, door_id(0, true, true));
    expect(!phys::collides(g_world, Vec3(dx + 0.4f, dy, dz + 0.1f), 0.25f, 1.8f), "открытая дверь пропускает");
    for (int y = dy; y <= dy + 1; y++) g_world.set(dx, y, dz, AIR);
    // Луч — по коробке: мимо палочки факела проходит дальше, в неё — попадает
    {
        const int tx = px + 6, ty = top + 20, tz = pz;
        g_world.set(tx, ty - 1, tz, STONE);
        g_world.set(tx, ty, tz, TORCH);
        RayHit a = g_world.raycast(Vec3(tx + 0.1f, ty + 0.5f, tz + 3.0f), Vec3(0, 0, -1), 6.0f);
        RayHit b = g_world.raycast(Vec3(tx + 0.5f, ty + 0.3f, tz + 3.0f), Vec3(0, 0, -1), 6.0f);
        expect(!(a.hit && a.x == tx && a.y == ty && a.z == tz), "луч у края клетки мимо факела");
        expect(b.hit && b.x == tx && b.y == ty && b.z == tz && b.dist > 2.4f, "луч в палочку факела — попал в неё");
        float bx[6];
        block_shape_box(TORCH_WALL + 1, bx);
        expect(bx[1] == 1.0f && bx[0] > 0.6f && bx[2] > 0.1f, "факел на стене +X — у этой стены");
        g_world.set(tx, ty, tz, AIR);
        g_world.set(tx, ty - 1, tz, AIR);
    }
    // Песок падает на опору, столб — целиком; пустота убивает и в творческом
    {
        const int sx = px + 5, sz = pz + 5;
        g_world.set(sx, 215, sz, STONE);
        g_world.set(sx, 220, sz, SAND);
        g_world.set(sx, 221, sz, SAND);
        int first_y = -1;
        for (int i = 0; i < 120; i++) {
            g_world.tick(1.0f / 60.0f);
            int fl[64][3];
            int n = g_world.take_falls(fl, 64);
            for (int k = 0; k < n; k++) g_ents.spawn_falling(g_world, fl[k][0], fl[k][1], fl[k][2], SAND);
            g_ents.update(1.0f / 60.0f, g_world, g_player, g_inv);
            if (i == 20) first_y = g_world.get(sx, 216, sz) == SAND ? 1 : 0;
        }
        // Как в Minecraft: 4 блока — за ~0.7 с (за треть секунды ещё не долетел)
        expect(first_y == 0, "песок падает с ускорением, не мгновенно");
        expect(g_world.get(sx, 216, sz) == SAND && g_world.get(sx, 217, sz) == SAND && g_world.get(sx, 220, sz) == AIR &&
               g_world.get(sx, 221, sz) == AIR, "песок упал на камень столбом");
        for (int y = 215; y <= 217; y++) g_world.set(sx, y, sz, AIR);
        Player v;
        v.set_creative(true);
        v.pos = Vec3(px + 0.5f, -70.0f, pz + 0.5f);
        Input none;
        for (int i = 0; i < 132; i++) v.update(1.0f / 120.0f, none, g_world);   // 1.1 с
        expect(v.health == 12, "пустота: 4 урона за полсекунды, и в творческом");
        expect(!g_world.set(px, cfg::WORLD_H, pz, STONE) && !g_world.set(px, -1, pz, STONE), "выше 255 и ниже 0 не ставится");
    }
    // Падение по Minecraft: прыжок с двух блоков (3.25) — без урона, с трёх
    // блоков — без урона, с четырёх — 1
    {
        const int fy = 200;
        for (int z = pz - 1; z <= pz + 1; z++)
            for (int x = px - 1; x <= px + 1; x++) g_world.set(x, fy, z, STONE);
        settle();
        Input none;
        auto drop = [&](float h, float vy) {
            Player t;
            t.pos = Vec3(px + 0.5f, (float)fy + 1.0f + h, pz + 0.5f);
            t.vel = Vec3(0, vy, 0);
            for (int i = 0; i < 600 && !(t.on_ground && t.vel.y == 0.0f && i > 10); i++) t.update(1.0f / 120.0f, none, g_world);
            return t.health;
        };
        int a = drop(2.0f, cfg::JUMP_SPEED), b = drop(3.0f, 0.0f), c = drop(4.0f, 0.0f);
        fprintf(stderr, "падение: прыжок с 2 -> %d, с 3 -> %d, с 4 -> %d\n", a, b, c);
        expect(a == 20 && b == 20 && c == 19, "урон от падения как в Minecraft");
        for (int z = pz - 1; z <= pz + 1; z++)
            for (int x = px - 1; x <= px + 1; x++) g_world.set(x, fy, z, AIR);
    }
    // Вода: источник на каменной площадке 7x7 в воздухе. Течение — уровень +1
    // за клетку, с края падает столбом и вбок с падающей не течёт; источник
    // убрали — всё высыхает
    {
        const int wy = 210;
        for (int z = pz - 3; z <= pz + 3; z++)
            for (int x = px - 3; x <= px + 3; x++) g_world.set(x, wy - 1, z, STONE);
        g_world.set(px, wy, pz, WATER);
        for (int i = 0; i < 40; i++) g_world.tick(0.25f);
        int lv[4];
        for (int k = 0; k < 4; k++) lv[k] = is_water(g_world.get(px + k, wy, pz)) ? water_level(g_world.get(px + k, wy, pz)) : -1;
        fprintf(stderr, "вода: уровни 0..3 от источника: %d %d %d %d, с края: %d, ждут шага %d\n", lv[0], lv[1], lv[2], lv[3],
                g_world.get(px + 4, wy - 1, pz), g_world.water_pending());
        expect(lv[0] == 0 && lv[1] == 1 && lv[2] == 2 && lv[3] == 3, "течение: уровень +1 за клетку");
        expect(water_level(g_world.get(px + 2, wy, pz + 2)) == 4, "по диагонали — через две клетки");
        expect(g_world.get(px + 4, wy - 1, pz) == WATER_FALL && g_world.get(px + 4, wy - 2, pz) == WATER_FALL, "с края — падающая вода");
        expect(g_world.get(px + 5, wy, pz) == AIR, "течение над пустотой вбок не идёт");
        g_world.set(px, wy, pz, AIR);
        for (int i = 0; i < 200; i++) g_world.tick(0.25f);
        int left = 0;
        for (int y = 1; y <= wy; y++)
            for (int z = pz - 6; z <= pz + 6; z++)
                for (int x = px - 6; x <= px + 6; x++) {
                    uint8_t b = g_world.get(x, y, z);
                    if (b != WATER && is_water(b)) left++;
                }
        expect(left == 0, "без источника течение высохло");
        for (int z = pz - 3; z <= pz + 3; z++)
            for (int x = px - 3; x <= px + 3; x++) g_world.set(x, wy - 1, z, AIR);
    }
    // Перед камерой (она смотрит на -Z): печь лицом к нам, дверь (закрытая) и
    // открытая — для кадра SHOT=
    {
        int bx0 = px - 2, bz0 = pz - 4;
        int by0 = g_world.surface(bx0, bz0) + 1;
        g_world.set(bx0, by0, bz0, FURNACE + 2);
        g_world.set(bx0 + 2, by0 - 1, bz0, STONE);
        g_world.set(bx0 + 2, by0, bz0, door_id(2, false, false));
        g_world.set(bx0 + 2, by0 + 1, bz0, door_id(2, false, true));
        g_world.set(bx0 + 4, by0 - 1, bz0, STONE);
        g_world.set(bx0 + 4, by0, bz0, door_id(2, true, false));
        g_world.set(bx0 + 4, by0 + 1, bz0, door_id(2, true, true));
    }
    // Настенный факел на печи перед камерой (стена с -Z от факела: facing 0)
    {
        int bx0 = px - 2, bz0 = pz - 4, by0 = g_world.surface(bx0, bz0) + 1;
        g_world.set(bx0, by0 + 1, bz0, COBBLE);
        g_world.set(bx0, by0 + 1, bz0 + 1, TORCH_WALL + 0);
        g_world.set(bx0 - 1, by0, bz0 + 1, TORCH);
    }
    // Несколько факелов на поверхности вокруг — для ночного кадра (SHOT=)
    for (int k = 0; k < 8; k++) {
        int tx = px + (k % 4) * 4 - 6, tz = pz + (k / 4) * 6 - 3, ty = g_world.surface(tx, tz) + 1;
        if (g_world.get(tx, ty, tz) == AIR && block_info(g_world.get(tx, ty - 1, tz)).solid) g_world.set(tx, ty, tz, TORCH);
    }
    settle();
    fprintf(stderr, "самопроверки мира: %s\n", s_bad ? "ЕСТЬ ОШИБКИ" : "всё верно");
}


int main(int argc, char** argv) {
    ov_strlcpy(g_oe_dir, OVCRAFT_DIR, sizeof g_oe_dir);
    int frames = argc > 1 ? atoi(argv[1]) : 3000;
    // Окно то обычное, то развёрнутое (W x H), как при «развернуть» в игре
    const int BW = getenv("W") ? atoi(getenv("W")) : 640, BH = getenv("H") ? atoi(getenv("H")) : 400;
    int W = BW, H = BH;
    Renderer r;
    uint32_t* fb = new uint32_t[BW * BH];
    for (int i = 0; i < TEX_COUNT; i++) r.loadTexture(TEXTURES[i]);
    for (int i = 0; i < ITEM_COUNT; i++) r.loadTexture(ITEM_TEXTURES[i]);
    int crack0 = TEX_COUNT + ITEM_COUNT;
    for (int k = 0; k < 10; k++) { char p[64]; snprintf(p, sizeof p, "resources/destroy/destroy_%d.png", k); r.loadTexture(p); }
    if (!shapes::init(r, crack0) || !g_ents.init(r)) { printf("init failed: %s\n", g_ents.error()); return 1; }
    icons::init(&r);
    if (!g_world.init(&r)) return 1;
    g_player.spawn(g_world, 8, 8);
    for (int i = 0; i < 400 && !g_world.ready_at(g_player.pos); i++) g_world.update(g_player.pos);
    g_player.spawn(g_world, 8, 8);
    settle();
    world_checks();
    uint32_t seed = 12345;
    auto rnd = [&]() { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return (seed & 0xFFFF) / 65536.0f; };
    Input in;
    int broken = 0, placed = 0, hits = 0, dropped = 0, maxtri = 0, pigs_max = 0;
    int zombies_max = 0;
    int screens = 0, crafted = 0, tools_broken = 0, harvested = 0;
    // С чего крафтить: брёвна, доски, булыжник, палки
    g_inv.add(STONE_SWORD, 1); g_inv.add(WOOD_PICKAXE, 1, 40);   // в слотах 0 и 1: износ до поломки
    g_inv.add(LOG, 16); g_inv.add(PLANKS, 32); g_inv.add(COBBLE, 32); g_inv.add(STICK, 16);
    g_inv.add(IRON_INGOT, 12); g_inv.add(CLAY_BALL, 8); g_inv.add(PIG_EGG, 4); g_inv.add(IRON_LEGGINGS, 1);
    g_inv.armor[0].id = IRON_HELMET; g_inv.armor[0].count = 1;       // надето: шлем и нагрудник
    g_inv.armor[1].id = IRON_CHESTPLATE; g_inv.armor[1].count = 1; g_inv.armor[1].wear = 200;
    g_inv.armor[2].id = LEATHER_LEGGINGS; g_inv.armor[2].count = 1;
    g_scr.set_preview([](void*, ui_win_t* w, int x, int y, int ww, int hh, int mx, int my, int sc) {
        uint16_t worn[4];
        for (int i = 0; i < 4; i++) worn[i] = g_inv.armor[i].empty() ? 0 : g_inv.armor[i].id;
        g_ents.preview_player(w, x, y, ww, hh, mx, my, sc, worn);
    }, nullptr);
    float breaking = 0; int bx = 0, by = -1000, bz = 0;
    long total_holes = 0; int worst = 0, worst_f = -1;
    long outline_px = 0, outline_frames = 0;
    long gpu_frames = 0;
    int armor_broken = 0;
    for (int f = 0; f < frames; f++) {
        const float dt = 1.0f / 60.0f;
        // Сценарий: бежим вперёд, крутимся, прыгаем, жмём кнопки
        memset(in.pressed_, 0, sizeof in.pressed_);
        in.prev_ = in.buttons_;
        in.down_[key::W] = (f / 200) % 4 != 3;
        in.down_[key::CTRL] = (f / 300) % 2 == 0;
        in.down_[key::SPACE] = rnd() < 0.08f;
        in.down_[key::SHIFT] = (f / 500) % 5 == 4;
        in.dx_ = (int)((rnd() - 0.5f) * 40.0f) + ((f / 120) % 2 ? 6 : -6);
        in.dy_ = (int)((rnd() - 0.5f) * 20.0f);
        if (g_player.pitch > 0.6f) in.dy_ += 8;
        if (g_player.pitch < -0.9f) in.dy_ -= 8;
        in.buttons_ = (rnd() < 0.5f ? 1 : 0) | (rnd() < 0.08f ? 2 : 0);
        if (f % 700 == 350 && !getenv("PIG")) { g_player.set_creative(!g_player.creative); }
        if (rnd() < 0.01f) g_inv.selected = (int)(rnd() * 9);
        // Раз в 400 кадров — 60 кадров на экране инвентаря или верстака:
        // щелчки куда попало (слоты, сетка, результат), иногда с Shift и ПКМ
        if (f % 400 == 100) { g_scr.show(W, H, (f / 400) % 2 ? InventoryScreen::TABLE : InventoryScreen::INVENTORY); screens++; }
        if (g_scr.open) {
            int code;
            int r9 = (int)(rnd() * 10.0f);
            if (r9 < 3) code = InventoryScreen::RESULT;
            else if (r9 < 6) code = InventoryScreen::GRID0 + (int)(rnd() * 9.0f);
            else code = (int)(rnd() * Inventory::SIZE);
            int tx, ty;
            Input ci;
            if (g_scr.slot_center(code, W, H, g_player.creative, &tx, &ty)) { ci.dx_ = tx - g_scr.mouse_x(); ci.dy_ = ty - g_scr.mouse_y(); }
            else { ci.dx_ = (int)((rnd() - 0.5f) * 400.0f); ci.dy_ = (int)((rnd() - 0.5f) * 300.0f); }
            ci.buttons_ = (f & 1) ? (rnd() < 0.7f ? 1 : 2) : 0;
            ci.prev_ = 0;
            ci.down_[key::SHIFT] = rnd() < 0.25f;
            uint16_t before = g_scr.result().id;
            Stack out;
            g_scr.update(ci, g_inv, g_player.creative, W, H, out);
            if (before && !g_scr.result().id) crafted++;
            if (!out.empty()) { g_ents.throw_from(g_player, out.id, out.count, out.wear); dropped++; }
            if (f % 400 == 160) {
                Stack outs[InventoryScreen::MAX_OUT];
                int n = g_scr.hide(g_inv, outs);
                for (int i = 0; i < n; i++) g_ents.throw_from(g_player, outs[i].id, outs[i].count, outs[i].wear);
            }
        }
        g_player.look(in);
        // PIG=1 — охота: прицел на ближайшую живую свинью, бежим к ней и бьём,
        // как в жалобе «бил свинью в полноэкранном режиме — игра пропала»
        if (getenv("PIG")) {
            int best = -1; float bd = 1e9f;
            for (int i = 0; i < Entities::MAX; i++) {
                const Entity& e = g_ents.at(i);
                if (!e.alive || e.type != ENT_PIG || e.death > 0) continue;
                float d = ov::length(e.body.pos - g_player.pos);
                if (d < bd) { bd = d; best = i; }
            }
            in.buttons_ = 0;
            if (best >= 0) {
                Vec3 t = g_ents.at(best).body.pos + Vec3(0, 0.45f, 0) - g_player.eye();
                g_player.yaw = ov::atan2(t.x, -t.z) + (rnd() - 0.5f) * 0.1f;
                g_player.pitch = ov::atan2(t.y, ov::sqrt(t.x * t.x + t.z * t.z));
                in.down_[key::W] = bd > 1.8f;
                in.buttons_ = (f % 8) < 2 ? 1 : 0;
            }
            if (g_ents.count(ENT_PIG) < 6) g_ents.spawn_near(g_world, g_player.pos, 3.0f, 8.0f, 2);
            if (g_player.creative) g_player.set_creative(false);
        }
        g_player.armor = g_inv.armor_points();
        g_player.update(dt, in, g_world);
        if (g_player.dead) { g_player.respawn(g_world); }

        Vec3 eye = g_player.eye(), fwd = g_player.forward();
        RayHit hit = g_world.raycast(eye, fwd, cfg::REACH);
        float md = 0;
        int mob = g_ents.raycast(eye, fwd, hit.hit ? ov::fmin(hit.dist, cfg::ATTACK_REACH) : cfg::ATTACK_REACH, &md);
        if (in.clicked(0)) g_hand.start_swing();
        const uint16_t held_id = g_inv.held().empty() ? 0 : g_inv.held().id;
        if (mob >= 0 && in.clicked(0)) {
            g_ents.attack(mob, tools::attack_damage(held_id), g_player.pos); hits++;
            if (!g_player.creative && g_inv.wear_held(tools::wear_hit(held_id))) tools_broken++;
        } else if (hit.hit && in.button(0) && !g_scr.open) {
            uint8_t b = g_world.get(hit.x, hit.y, hit.z);
            const BlockInfo& bi = block_info(b);
            if (hit.x != bx || hit.y != by || hit.z != bz) { breaking = 0; bx = hit.x; by = hit.y; bz = hit.z; }
            const float t = tools::break_time(b, held_id);
            if (t >= 0) breaking += g_player.creative ? 1.0f : dt / (t > 0 ? t : 0.01f);
            if (breaking >= 1.0f && bi.hardness >= 0) {
                g_world.set(hit.x, hit.y, hit.z, AIR);
                if (bi.drop && tools::harvests(b, held_id)) {
                    g_ents.drop(Vec3(hit.x + 0.5f, hit.y + 0.3f, hit.z + 0.5f), Vec3(0, 3, 0), bi.drop, bi.drop_count, 0.3f);
                    harvested++;
                }
                if (!g_player.creative && g_inv.wear_held(tools::wear_block(held_id))) tools_broken++;
                broken++; breaking = 0; by = -1000;
            }
        }
        if (!in.button(0)) { breaking = 0; by = -1000; }
        if (in.clicked(1) && hit.hit && !g_inv.held().empty() && item_is_block(g_inv.held().id) &&
            !g_player.intersects_block(hit.px, hit.py, hit.pz) && g_world.get(hit.px, hit.py, hit.pz) == AIR) {
            g_world.set(hit.px, hit.py, hit.pz, (uint8_t)g_inv.held().id);
            if (!g_player.creative) g_inv.take_held(1);
            placed++;
        }
        if (rnd() < 0.01f && !g_inv.held().empty()) { g_ents.throw_from(g_player, g_inv.held().id, 1, g_inv.held().wear); g_inv.take_held(1); dropped++; }
        uint16_t held = g_inv.held().empty() ? 0 : g_inv.held().id;
        g_hand.update(dt, held);
        // Сутки ускорены: ночь и зомби наступают по ходу сценария
        const float daylight = getenv("NIGHT") || (f / 500) % 2 ? 0.12f : 1.0f;
        g_ents.daylight = daylight;
        g_furn.update(dt, g_world);
        g_ents.update(dt, g_world, g_player, g_inv);
        if (g_player.armor_wear) { armor_broken += g_inv.wear_armor(g_player.armor_wear); g_player.armor_wear = 0; }
        if (f < 300) g_ents.spawn_near(g_world, g_player.pos, 3.0f, 8.0f, 1);   // свиней — побольше и поближе
        g_world.tick(dt);
        {
            int fl[64][3];
            int n = g_world.take_falls(fl, 64);
            for (int k = 0; k < n; k++) g_ents.spawn_falling(g_world, fl[k][0], fl[k][1], fl[k][2], SAND);
        }
        // Дальность прорисовки на ходу (ползунок меню): меньше, больше, обратно
        if (f == 350 || f == 650 || f == 950) {
            const int to = f == 350 ? 3 : f == 650 ? 12 : cfg::VIEW_RADIUS;
            fprintf(stderr, "radius %d -> %d at frame %d: chunks %d\n", g_world.radius(), to, f, g_world.chunks_loaded());
            g_world.set_radius(to);
        }
        if (f == 640 || f == 940) fprintf(stderr, "radius %d: chunks %d\n", g_world.radius(), g_world.chunks_loaded());
        g_world.update(g_player.pos);
        int pigs = g_ents.count(ENT_PIG);
        if (g_ents.count(ENT_ZOMBIE) > zombies_max) zombies_max = g_ents.count(ENT_ZOMBIE);
        if (pigs > pigs_max) pigs_max = pigs;

        if (f % 1000 == 0) { bool big = (f / 1000) % 2 == 0; W = big ? BW : BW * 2 / 3; H = big ? BH : BH * 2 / 3; }
        r.setTarget(fb, W, H, 70 + (f % 31));
        Camera cam;
        cam.proj = Mat4::perspective(radians(70.0f * (g_player.sprinting ? 1.15f : 1.0f)), (float)W / H, cfg::NEAR_Z, 400.0f);
        cam.overlay_proj = Mat4::perspective(radians(70.0f), (float)W / H, 0.05f, 10.0f);
        cam.view = Mat4::lookAt(eye, eye + fwd, Vec3(0, 1, 0));
        cam.light.ambient = 1.0f;
        cam.daylight = daylight;
        // Небо — пурпурное и без тумана: дыра в геометрии сразу видна по цвету
        cam.sky_top = cam.sky_bottom = 0xFF00FF;
        const bool shot = getenv("SHOT") && f == atoi(getenv("SHOT"));
        if (shot) { cam.sky_top = daylight < 0.5f ? 0x05070F : 0x6FA8E8; cam.sky_bottom = daylight < 0.5f ? 0x0E1424 : 0xC8DCF0; }
        r.begin(cam);
        g_world.draw(r, cam.proj * cam.view, eye);
        g_ents.draw(r, eye, g_world);
        if (f % 3 == 0) {
            uint16_t worn[4];
            for (int k = 0; k < 4; k++) worn[k] = g_inv.armor[k].empty() ? 0 : g_inv.armor[k].id;
            g_ents.draw_player(r, g_player, held, g_hand.swing_value(), -1.0f, worn);
        }
        if (breaking > 0 && by > -1000) r.draw(shapes::crack((int)(breaking * 10)), Mat4::translate(Vec3(bx + 0.5f, by + 0.5f, bz + 0.5f)));
        hand::draw(r, g_ents.model(ENT_PLAYER), g_player, g_hand, g_world.brightness(eye, daylight));
        if (hit.hit && mob < 0) {                          // как main.cpp: z-буфер нужен только под рамкой
            int oa[4];
            if (hud::outline_area(W, H, cam.proj * cam.view, hit.x, hit.y, hit.z, nullptr, oa)) r.depthArea(oa[0], oa[1], oa[2], oa[3]);
        }
        r.end();
        FrameStats st = r.stats();
        if (st.simd == 3) gpu_frames++;
        if (shot) {
            FILE* o = fopen(getenv("SHOTFILE") ? getenv("SHOTFILE") : "shot.ppm", "wb");
            if (o) { fprintf(o, "P6 %d %d 255\n", W, H); for (int i = 0; i < W * H; i++) { unsigned char q[3] = { (unsigned char)(fb[i] >> 16), (unsigned char)(fb[i] >> 8), (unsigned char)fb[i] }; fwrite(q, 1, 3, o); } fclose(o); }
        }
        // Дыры: пиксель неба, у которого и слева, и справа (или сверху и снизу) — мир
        int holes = 0;
        for (int y = 1; y < H - 1; y++)
            for (int x = 1; x < W - 1; x++) {
                const uint32_t* p = fb + y * W + x;
                if ((*p & 0xFFFFFF) != 0xFF00FF) continue;
                bool h1 = (p[-1] & 0xFFFFFF) != 0xFF00FF && (p[1] & 0xFFFFFF) != 0xFF00FF;
                bool v1 = (p[-W] & 0xFFFFFF) != 0xFF00FF && (p[W] & 0xFFFFFF) != 0xFF00FF;
                if (h1 || v1) holes++;
            }
        total_holes += holes;
        if (getenv("DBGF") && f == atoi(getenv("DBGF"))) {
            int dx = atoi(getenv("DBGX")), dy = atoi(getenv("DBGY"));
            int pct = 70 + (f % 31), iw = W * pct / 100, ih = H * pct / 100;
            fprintf(stdout, "pixel %d,%d = %06X (internal %d,%d)\n", dx, dy, fb[dy * W + dx] & 0xFFFFFF, dx * iw / W, dy * ih / H);
            r.debugPixel(dx * iw / W, dy * ih / H);
            fflush(stdout);
        }
        if (holes > worst) {
            worst = holes; worst_f = f;
            FILE* o = fopen(getenv("HOLES") ? getenv("HOLES") : "/dev/null", "wb");
            if (o) { fprintf(o, "P6 %d %d 255\n", W, H); for (int i = 0; i < W * H; i++) { unsigned char q[3] = { (unsigned char)(fb[i] >> 16), (unsigned char)(fb[i] >> 8), (unsigned char)fb[i] }; fwrite(q, 1, 3, o); } fclose(o); }
        }
        if (st.submitted > maxtri) maxtri = st.submitted;
        if (st.dropped) fprintf(stderr, "frame %d: dropped %d triangles\n", f, st.dropped);
        // Интерфейс: значки в слотах (кеш значков, разные размеры)
        ui_win_t win = { fb, W, H };
        if (hit.hit && mob < 0) {
            // Сколько пикселей рамки нарисовано (не закрыто ближним): у GPU с
            // чтением глубины (ov_gpu_zread) должно быть как у процессора
            long before = 0, after = 0;
            for (int i = 0; i < W * H; i++) before += (fb[i] & 0xFFFFFF) == 0x141414;
            hud::outline(&win, r, cam.proj * cam.view, eye, hit.x, hit.y, hit.z);
            for (int i = 0; i < W * H; i++) after += (fb[i] & 0xFFFFFF) == 0x141414;
            outline_px += after - before;
            outline_frames++;
        }
        HudInfo hi = {};
        hi.fps = 60; hi.res = 80; hi.st = st; hi.pos = g_player.pos; hi.player = &g_player; hi.inv = &g_inv;
        hi.grabbed = true; hi.debug = (f / 250) % 2; hi.name_time = (f % 200) / 100.0f; hi.progress = -1;
        hi.target = hit.hit ? block_info(g_world.get(hit.x, hit.y, hit.z)).name : nullptr;
        hud::draw(&win, r, hi);
        if (g_player.dead) hud::death(&win);
        for (int k = 0; k < 9; k++) icons::slot(&win, 10 + k * 40, H - 40, 32 + (f % 3) * 8, g_inv.slots[k].id, g_inv.slots[k].count, g_inv.slots[k].wear);
        if (g_scr.open) g_scr.draw(&win, g_inv, g_player.creative);
        if (f == 2 && getenv("PREVIEWSHOT")) {
            // Игрок в инвентаре: курсор справа, слева и выше головы (знаки поворотов)
            static uint32_t pb[600 * 300];
            for (int i = 0; i < 600 * 300; i++) pb[i] = 0x303030;
            ui_win_t pw = { pb, 600, 300 };
            uint16_t worn[4] = { IRON_HELMET, 0, 0, 0 };
            const int mxs[3] = { 190 + 300, 200 - 300, 500 }, mys[3] = { 100, 100, -400 };
            for (int k = 0; k < 3; k++) g_ents.preview_player(&pw, k * 200 + 10, 10, 180, 280, mxs[k], mys[k], 2, worn);
            FILE* o = fopen(getenv("PREVIEWSHOT"), "wb");
            if (o) { fprintf(o, "P6 600 300 255\n"); for (int i = 0; i < 600 * 300; i++) { unsigned char q[3] = { (unsigned char)(pb[i] >> 16), (unsigned char)(pb[i] >> 8), (unsigned char)pb[i] }; fwrite(q, 1, 3, o); } fclose(o); }
        }
        static bool ui_shot = false;
        if (g_scr.open && !ui_shot && getenv("UISHOT")) {
            ui_shot = true;
            FILE* o = fopen(getenv("UISHOT"), "wb");
            if (o) { fprintf(o, "P6 %d %d 255\n", W, H); for (int i = 0; i < W * H; i++) { unsigned char q[3] = { (unsigned char)(fb[i] >> 16), (unsigned char)(fb[i] >> 8), (unsigned char)fb[i] }; fwrite(q, 1, 3, o); } fclose(o); }
        }
    }
    int n = 0;
    for (int i = 0; i < Inventory::SIZE; i++) n += g_inv.slots[i].count;
    fprintf(stderr, "%d frames: broken %d, placed %d, pig hits %d, thrown %d, items in inventory %d, pigs max %d, submitted max %d, pos %.1f %.1f %.1f\n",
           frames, broken, placed, hits, dropped, n, pigs_max, maxtri, g_player.pos.x, g_player.pos.y, g_player.pos.z);
    // Сохранение: туда и обратно — инвентарь, броня, игрок, правки, печи
    {
        const int sx = phys::ifloor(g_player.pos.x) + 3, sz = phys::ifloor(g_player.pos.z), sy = 230;
        g_world.set(sx, sy, sz, BRICK);
        g_inv.slots[5].id = IRON_PICKAXE; g_inv.slots[5].count = 1; g_inv.slots[5].wear = 77;
        Furnace* fu = g_furn.open(sx, sy + 1, sz);
        if (fu) { fu->in.id = BEEF; fu->in.count = 5; fu->cook = 3.5f; }
        int ne0 = 0;
        g_world.edits(&ne0);
        const uint32_t cap = save::size_bound(g_world);
        uint8_t* buf = new uint8_t[cap];
        const uint32_t n = save::pack(buf, cap, g_world, g_player, g_inv, g_furn, 0.6f);
        const Vec3 pos0 = g_player.pos;
        const uint16_t helm = g_inv.armor[0].id;
        g_inv.clear(); g_player.pos = Vec3(0, 200, 0);
        for (int i = 0; i < Furnaces::MAX; i++) g_furn.slot(i) = Furnace();
        float dt2 = 0.0f;
        bool ok = n && save::unpack(buf, n, g_world, g_player, g_inv, g_furn, &dt2);
        int ne1 = 0;
        g_world.edits(&ne1);
        for (int i = 0; i < 400 && !g_world.ready_at(g_player.pos); i++) g_world.update(g_player.pos);
        settle();
        Furnace* f2 = g_furn.at(sx, sy + 1, sz);
        bool good = ok && ne1 == ne0 && g_world.get(sx, sy, sz) == BRICK && g_inv.slots[5].id == IRON_PICKAXE &&
                    g_inv.slots[5].wear == 77 && g_inv.armor[0].id == helm && dt2 > 0.59f && dt2 < 0.61f &&
                    g_player.pos.x == pos0.x && f2 && f2->in.id == BEEF && f2->in.count == 5;
        fprintf(stderr, "save: %u bytes, %d edits -> %d, %s\n", n, ne0, ne1, good ? "round trip ok" : "НЕ ТО");
        buf[n / 2] ^= 0xFF;
        Inventory junk;
        float d3;
        // испорченный посередине файл может и разобраться (байт в правке), но обрезанный — нет
        bool cut = save::unpack(buf, n / 2, g_world, g_player, junk, g_furn, &d3);
        fprintf(stderr, "save: truncated file %s\n", cut ? "ACCEPTED (bad)" : "refused");
        // Экспорт в Minecraft 1.12.2: проверяет tools/ovcraft_bench/mcverify.py
        if (getenv("MCEXPORT")) {
            mcexport::Sink sk;
            sk.write = [](void*, const char* path, const uint8_t* dd, uint32_t nn) {
                FILE* o = fopen(path, "wb");
                if (!o) return false;
                bool w = fwrite(dd, 1, nn, o) == nn;
                fclose(o);
                return w;
            };
            sk.mkdir = [](void*, const char* path) { mkdir(path, 0755); };
            sk.ctx = nullptr;
            mcexport::Result er = mcexport::run(sk, getenv("MCEXPORT"), "overCraft", g_world, g_player, g_inv, g_furn, 0.3f);
            fprintf(stderr, "mcexport: %s, %d chunks, %d regions, %u bytes; brick at %d %d %d\n", er.ok ? "ok" : "FAILED",
                    er.chunks, er.regions, er.bytes, sx, sy, sz);
        }
        delete[] buf;
    }
    fprintf(stderr, "gpu frames: %ld of %d\n", gpu_frames, frames);
    fprintf(stderr, "armor: %d points left, %d pieces broke\n", g_inv.armor_points(), armor_broken);
    fprintf(stderr, "holes: total %ld, worst frame %d with %d pixels\n", total_holes, worst_f, worst);
    fprintf(stderr, "outline: %ld pixels in %ld frames\n", outline_px, outline_frames);
    fprintf(stderr, "zombies now %d, max %d, self-checks bad %d\n", g_ents.count(ENT_ZOMBIE), zombies_max, s_bad);
    fprintf(stderr, "crafting: screens %d, results taken %d, tools broken %d, blocks harvested %d\n", screens, crafted, tools_broken, harvested);
    delete[] fb;
    return 0;
}
