// =============================================================================
// mcexport.cpp — сохранение Minecraft 1.12.2 (см. mcexport.h).
// =============================================================================

#include "mcexport.h"
#include "config.h"
#include "blocks.h"
#include "items.h"
#include "world/world.h"
#include "world/generator.h"
#include "game/player.h"
#include "game/inventory.h"
#include "game/furnace.h"

namespace mcexport {

namespace {

// ------------------------------------------------------------ буфер
struct Buf {
    uint8_t* p = nullptr;
    uint32_t n = 0, cap = 0;
    ~Buf() { delete[] p; }
    void reserve(uint32_t want) {
        if (want <= cap) return;
        uint32_t c = cap ? cap : 4096;
        while (c < want) c *= 2;
        uint8_t* q = new uint8_t[c];
        for (uint32_t i = 0; i < n; i++) q[i] = p[i];
        delete[] p;
        p = q;
        cap = c;
    }
    void u8(uint8_t v) { reserve(n + 1); p[n++] = v; }
    void bytes(const uint8_t* s, uint32_t k) { reserve(n + k); for (uint32_t i = 0; i < k; i++) p[n + i] = s[i]; n += k; }
    void be16(uint16_t v) { u8((uint8_t)(v >> 8)); u8((uint8_t)v); }
    void be32(uint32_t v) { be16((uint16_t)(v >> 16)); be16((uint16_t)v); }
    void be64(uint64_t v) { be32((uint32_t)(v >> 32)); be32((uint32_t)v); }
    void le32(uint32_t v) { u8((uint8_t)v); u8((uint8_t)(v >> 8)); u8((uint8_t)(v >> 16)); u8((uint8_t)(v >> 24)); }
};

// ------------------------------------------------------------ NBT (big-endian)
enum : uint8_t { T_END = 0, T_BYTE, T_SHORT, T_INT, T_LONG, T_FLOAT, T_DOUBLE, T_BYTES, T_STRING, T_LIST, T_COMPOUND, T_INTS };

struct Nbt {
    Buf b;
    static int len(const char* s) { int n = 0; while (s[n]) n++; return n; }
    void str(const char* s) { int n = len(s); b.be16((uint16_t)n); b.bytes((const uint8_t*)s, (uint32_t)n); }
    void head(uint8_t t, const char* name) { b.u8(t); str(name); }
    void compound(const char* name) { head(T_COMPOUND, name); }
    void end() { b.u8(T_END); }
    void byte(const char* name, int v) { head(T_BYTE, name); b.u8((uint8_t)v); }
    void shrt(const char* name, int v) { head(T_SHORT, name); b.be16((uint16_t)v); }
    void i32(const char* name, int32_t v) { head(T_INT, name); b.be32((uint32_t)v); }
    void i64(const char* name, int64_t v) { head(T_LONG, name); b.be64((uint64_t)v); }
    void f32(const char* name, float v) { head(T_FLOAT, name); uint32_t u; __builtin_memcpy(&u, &v, 4); b.be32(u); }
    void string(const char* name, const char* s) { head(T_STRING, name); str(s); }
    void bytes(const char* name, const uint8_t* d, uint32_t n) { head(T_BYTES, name); b.be32(n); b.bytes(d, n); }
    void ints(const char* name, const int32_t* d, uint32_t n) { head(T_INTS, name); b.be32(n); for (uint32_t i = 0; i < n; i++) b.be32((uint32_t)d[i]); }
    void list(const char* name, uint8_t elem, int count) { head(T_LIST, name); b.u8(elem); b.be32((uint32_t)count); }
    // Элементы списков — без имени
    void el_double(double v) { uint64_t u; __builtin_memcpy(&u, &v, 8); b.be64(u); }
    void el_float(float v) { uint32_t u; __builtin_memcpy(&u, &v, 4); b.be32(u); }
};

// ------------------------------------------------------------ deflate
struct Bits {
    Buf* out;
    uint32_t acc = 0;
    int nb = 0;
    void put(uint32_t v, int n) {                      // младшими битами вперёд
        acc |= v << nb;
        nb += n;
        while (nb >= 8) { out->u8((uint8_t)acc); acc >>= 8; nb -= 8; }
    }
    void huff(uint32_t code, int len) {                 // коды Хаффмана — старшим битом вперёд
        uint32_t r = 0;
        for (int i = 0; i < len; i++) r |= ((code >> i) & 1u) << (len - 1 - i);
        put(r, len);
    }
    void flush() { if (nb) { out->u8((uint8_t)acc); acc = 0; nb = 0; } }
};

const uint16_t LEN_BASE[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
const uint8_t LEN_EXTRA[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
const uint16_t DIST_BASE[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769,
                                 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
const uint8_t DIST_EXTRA[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };

void sym(Bits& w, int s) {                             // фиксированная таблица литер/длин
    if (s < 144) w.huff(0x30 + (uint32_t)s, 8);
    else if (s < 256) w.huff(0x190 + (uint32_t)(s - 144), 9);
    else if (s < 280) w.huff((uint32_t)(s - 256), 7);
    else w.huff(0xC0 + (uint32_t)(s - 280), 8);
}

// Один блок с фиксированными кодами; совпадения — по хешу трёх байт,
// цепочка до 32 шагов в окне 32 КБ
void deflate(const uint8_t* in, uint32_t n, Buf& out) {
    static int32_t head[1 << 15];
    static int32_t prev[1 << 15];
    for (int i = 0; i < (1 << 15); i++) head[i] = -1;
    Bits w;
    w.out = &out;
    w.put(1, 1);                                        // последний блок
    w.put(1, 2);                                        // фиксированные коды
    auto hash = [&](uint32_t i) { return ((uint32_t)in[i] << 10 ^ (uint32_t)in[i + 1] << 5 ^ in[i + 2]) & 0x7FFF; };
    auto insert = [&](uint32_t i) {
        if (i + 2 >= n) return;
        uint32_t h = hash(i);
        prev[i & 0x7FFF] = head[h];
        head[h] = (int32_t)i;
    };
    uint32_t i = 0;
    while (i < n) {
        int best = 0;
        uint32_t bdist = 0;
        if (i + 2 < n) {
            int32_t c = head[hash(i)];
            for (int step = 0; step < 32 && c >= 0 && i - (uint32_t)c <= 32768; step++) {
                uint32_t max = n - i < 258 ? n - i : 258;
                uint32_t l = 0;
                while (l < max && in[(uint32_t)c + l] == in[i + l]) l++;
                if ((int)l > best) { best = (int)l; bdist = i - (uint32_t)c; if (l == max) break; }
                int32_t nx = prev[c & 0x7FFF];
                if (nx >= c) break;                     // кольцо перезаписано — старше окна
                c = nx;
            }
        }
        if (best >= 3) {
            int lc = 28;
            while (LEN_BASE[lc] > best) lc--;
            sym(w, 257 + lc);
            w.put((uint32_t)(best - LEN_BASE[lc]), LEN_EXTRA[lc]);
            int dc = 29;
            while (DIST_BASE[dc] > bdist) dc--;
            w.huff((uint32_t)dc, 5);
            w.put(bdist - DIST_BASE[dc], DIST_EXTRA[dc]);
            for (int k = 0; k < best; k++) insert(i + (uint32_t)k);
            i += (uint32_t)best;
        } else {
            sym(w, in[i]);
            insert(i);
            i++;
        }
    }
    sym(w, 256);
    w.flush();
}

uint32_t adler32(const uint8_t* d, uint32_t n) {
    uint32_t a = 1, b = 0;
    for (uint32_t i = 0; i < n; i++) { a = (a + d[i]) % 65521u; b = (b + a) % 65521u; }
    return (b << 16) | a;
}

uint32_t crc32(const uint8_t* d, uint32_t n) {
    static uint32_t t[256];
    static bool ready = false;
    if (!ready) {
        for (uint32_t k = 0; k < 256; k++) {
            uint32_t c = k;
            for (int j = 0; j < 8; j++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[k] = c;
        }
        ready = true;
    }
    uint32_t c = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < n; i++) c = t[(c ^ d[i]) & 255] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

void zlib(const uint8_t* in, uint32_t n, Buf& out) {
    out.u8(0x78); out.u8(0x01);                         // окно 32 КБ, «быстрое» сжатие
    deflate(in, n, out);
    out.be32(adler32(in, n));
}

void gzip(const uint8_t* in, uint32_t n, Buf& out) {
    const uint8_t hdr[10] = { 0x1F, 0x8B, 8, 0, 0, 0, 0, 0, 0, 3 };
    out.bytes(hdr, 10);
    deflate(in, n, out);
    out.le32(crc32(in, n));
    out.le32(n);
}

// ------------------------------------------------------------ блоки и предметы 1.12
// Свет через блок (как lightOpacity у Minecraft): 15 — не пропускает
int opacity(uint8_t b) {
    if (b == AIR || b == GLASS || is_torch(b) || is_door(b)) return 0;
    if (b == LEAVES) return 1;
    if (is_water(b)) return 3;
    return 15;
}

struct Named { const char* id; int damage; const char* egg; };

Named mc_item(uint16_t id, uint16_t wear) {
    Named r = { nullptr, 0, nullptr };
    switch (id) {
        case GRASS: r.id = "minecraft:grass"; break;
        case DIRT: r.id = "minecraft:dirt"; break;
        case STONE: r.id = "minecraft:stone"; break;
        case COBBLE: r.id = "minecraft:cobblestone"; break;
        case SAND: r.id = "minecraft:sand"; break;
        case LOG: r.id = "minecraft:log"; break;
        case LEAVES: r.id = "minecraft:leaves"; break;
        case PLANKS: r.id = "minecraft:planks"; break;
        case BEDROCK: r.id = "minecraft:bedrock"; break;
        case SNOW: r.id = "minecraft:snow"; break;
        case GLASS: r.id = "minecraft:glass"; break;
        case BRICK: r.id = "minecraft:brick_block"; break;
        case CRAFTING_TABLE: r.id = "minecraft:crafting_table"; break;
        case TORCH: r.id = "minecraft:torch"; break;
        case COAL_ORE: r.id = "minecraft:coal_ore"; break;
        case FURNACE: r.id = "minecraft:furnace"; break;
        case IRON_ORE: r.id = "minecraft:iron_ore"; break;
        case CLAY: r.id = "minecraft:clay"; break;
        case PORKCHOP: r.id = "minecraft:porkchop"; break;
        case STICK: r.id = "minecraft:stick"; break;
        case WOOD_PICKAXE: r.id = "minecraft:wooden_pickaxe"; break;
        case WOOD_AXE: r.id = "minecraft:wooden_axe"; break;
        case WOOD_SHOVEL: r.id = "minecraft:wooden_shovel"; break;
        case WOOD_SWORD: r.id = "minecraft:wooden_sword"; break;
        case STONE_PICKAXE: r.id = "minecraft:stone_pickaxe"; break;
        case STONE_AXE: r.id = "minecraft:stone_axe"; break;
        case STONE_SHOVEL: r.id = "minecraft:stone_shovel"; break;
        case STONE_SWORD: r.id = "minecraft:stone_sword"; break;
        case COAL: r.id = "minecraft:coal"; break;
        case CHARCOAL: r.id = "minecraft:coal"; r.damage = 1; break;
        case DOOR_ITEM: r.id = "minecraft:wooden_door"; break;
        case COOKED_PORKCHOP: r.id = "minecraft:cooked_porkchop"; break;
        case ROTTEN_FLESH: r.id = "minecraft:rotten_flesh"; break;
        case IRON_INGOT: r.id = "minecraft:iron_ingot"; break;
        case IRON_PICKAXE: r.id = "minecraft:iron_pickaxe"; break;
        case IRON_AXE: r.id = "minecraft:iron_axe"; break;
        case IRON_SHOVEL: r.id = "minecraft:iron_shovel"; break;
        case IRON_SWORD: r.id = "minecraft:iron_sword"; break;
        case IRON_HELMET: r.id = "minecraft:iron_helmet"; break;
        case IRON_CHESTPLATE: r.id = "minecraft:iron_chestplate"; break;
        case IRON_LEGGINGS: r.id = "minecraft:iron_leggings"; break;
        case IRON_BOOTS: r.id = "minecraft:iron_boots"; break;
        case CLAY_BALL: r.id = "minecraft:clay_ball"; break;
        case BRICK_ITEM: r.id = "minecraft:brick"; break;
        case PIG_EGG: r.id = "minecraft:spawn_egg"; r.egg = "minecraft:pig"; break;
        case ZOMBIE_EGG: r.id = "minecraft:spawn_egg"; r.egg = "minecraft:zombie"; break;
        case COW_EGG: r.id = "minecraft:spawn_egg"; r.egg = "minecraft:cow"; break;
        case LEATHER: r.id = "minecraft:leather"; break;
        case BEEF: r.id = "minecraft:beef"; break;
        case COOKED_BEEF: r.id = "minecraft:cooked_beef"; break;
        case LEATHER_HELMET: r.id = "minecraft:leather_helmet"; break;
        case LEATHER_CHESTPLATE: r.id = "minecraft:leather_chestplate"; break;
        case LEATHER_LEGGINGS: r.id = "minecraft:leather_leggings"; break;
        case LEATHER_BOOTS: r.id = "minecraft:leather_boots"; break;
        default: break;
    }
    if (item_durability(id) > 0) r.damage = wear;          // износ = Damage у инструментов и брони
    return r;
}

void item(Nbt& t, int slot, const Stack& s) {
    Named m = mc_item(s.id, s.wear);
    t.byte("Slot", slot);
    t.string("id", m.id);
    t.byte("Count", s.count);
    t.shrt("Damage", m.damage);
    if (m.egg) {
        t.compound("tag");
        t.compound("EntityTag");
        t.string("id", m.egg);
        t.end();
        t.end();
    }
}

int count_items(const Stack* s, int n) {
    int k = 0;
    for (int i = 0; i < n; i++) if (!s[i].empty() && mc_item(s[i].id, 0).id) k++;
    return k;
}

// ------------------------------------------------------------ чанк
void nibble(uint8_t* a, int i, int v) {
    uint8_t& c = a[i >> 1];
    if (i & 1) c = (uint8_t)((c & 0x0F) | (v << 4));
    else c = (uint8_t)((c & 0xF0) | (v & 15));
}

void chunk_nbt(Nbt& t, int cx, int cz, const uint8_t* blocks, const uint8_t* light, Furnaces& fur) {
    using namespace cfg;
    // Небо по столбцам (если у чанка нет готового света) и карта высот
    static uint8_t sky[WORLD_H * CHUNK * CHUNK];
    int32_t hmap[256];
    for (int z = 0; z < CHUNK; z++)
        for (int x = 0; x < CHUNK; x++) {
            int l = 15, h = 0;
            for (int y = WORLD_H - 1; y >= 0; y--) {
                const uint8_t b = blocks[Chunk::index(x, y, z)];
                const int o = opacity(b);
                if (o && !h) h = y + 1;
                l = l - o < 0 ? 0 : l - o;
                sky[Chunk::index(x, y, z)] = (uint8_t)l;
            }
            hmap[z * 16 + x] = h;
        }
    t.compound("");
    t.i32("DataVersion", 1343);                          // 1.12.2
    t.compound("Level");
    t.i32("xPos", cx);
    t.i32("zPos", cz);
    t.i64("LastUpdate", 0);
    t.byte("LightPopulated", 0);                         // Minecraft пересчитает свет сам
    t.byte("TerrainPopulated", 1);                       // своих деревьев и руды сверху не добавит
    t.byte("V", 1);
    t.i64("InhabitedTime", 0);
    uint8_t biomes[256];
    for (int i = 0; i < 256; i++) biomes[i] = hmap[i] <= SEA_LEVEL ? 0 : (hmap[i] >= SNOW_Y ? 3 : 1);   // океан, горы, равнины
    t.bytes("Biomes", biomes, 256);
    t.ints("HeightMap", hmap, 256);
    int nsec = 0;
    bool has[SECTIONS] = {};
    for (int s = 0; s < SECTIONS; s++)
        for (int i = 0; i < 4096 && !has[s]; i++) if (blocks[s * 4096 + i] != AIR) has[s] = true;
    for (int s = 0; s < SECTIONS; s++) if (has[s]) nsec++;
    t.list("Sections", T_COMPOUND, nsec);
    static uint8_t ids[4096], data[2048], bl[2048], sl[2048];
    for (int s = 0; s < SECTIONS; s++) {
        if (!has[s]) continue;
        for (int i = 0; i < 2048; i++) data[i] = bl[i] = sl[i] = 0;
        for (int i = 0; i < 4096; i++) {
            const int gi = s * 4096 + i;                // порядок Minecraft — y, z, x, как у нас
            uint8_t id, dv;
            block_to_mc(blocks[gi], &id, &dv);
            ids[i] = id;
            nibble(data, i, dv);
            nibble(bl, i, light ? light[gi] & 15 : 0);
            nibble(sl, i, light ? light[gi] >> 4 : sky[gi]);
        }
        t.byte("Y", s);
        t.bytes("Blocks", ids, 4096);
        t.bytes("Data", data, 2048);
        t.bytes("BlockLight", bl, 2048);
        t.bytes("SkyLight", sl, 2048);
        t.end();
    }
    t.list("Entities", T_COMPOUND, 0);
    // Печи — с содержимым
    int nf = 0;
    for (int i = 0; i < Furnaces::MAX; i++) {
        const Furnace& q = fur.slot(i);
        if (q.used && (q.x >> 4) == cx && (q.z >> 4) == cz) nf++;
    }
    t.list("TileEntities", T_COMPOUND, nf);
    for (int i = 0; i < Furnaces::MAX; i++) {
        const Furnace& q = fur.slot(i);
        if (!q.used || (q.x >> 4) != cx || (q.z >> 4) != cz) continue;
        t.string("id", "minecraft:furnace");
        t.i32("x", q.x); t.i32("y", q.y); t.i32("z", q.z);
        t.shrt("BurnTime", (int)(q.burn * 20.0f));
        t.shrt("CookTime", (int)(q.cook * 20.0f));
        t.shrt("CookTimeTotal", 200);
        const Stack st[3] = { q.in, q.fuel, q.out };
        t.list("Items", T_COMPOUND, count_items(st, 3));
        for (int k = 0; k < 3; k++) {
            if (st[k].empty() || !mc_item(st[k].id, 0).id) continue;
            item(t, k, st[k]);
            t.end();
        }
        t.end();
    }
    t.end();                                            // Level
    t.end();                                            // корень
}

} // namespace

void block_to_mc(uint8_t b, uint8_t* id, uint8_t* data) {
    uint8_t i = 0, d = 0;
    switch (b) {
        case AIR: i = 0; break;
        case GRASS: i = 2; break;
        case DIRT: i = 3; break;
        case STONE: i = 1; break;
        case COBBLE: i = 4; break;
        case SAND: i = 12; break;
        case LOG: i = 17; break;
        case LEAVES: i = 18; d = 4; break;               // «не опадает» (как поставленная)
        case PLANKS: i = 5; break;
        case WATER: i = 9; break;
        case BEDROCK: i = 7; break;
        case SNOW: i = 80; break;
        case GLASS: i = 20; break;
        case BRICK: i = 45; break;
        case CRAFTING_TABLE: i = 58; break;
        case TORCH: i = 50; d = 5; break;
        case COAL_ORE: i = 16; break;
        case IRON_ORE: i = 15; break;
        case CLAY: i = 82; break;
        default: break;
    }
    if (b >= WATER_FLOW && b <= WATER_FALL) { i = 8; d = (uint8_t)(b == WATER_FALL ? 8 : water_level(b)); }
    if (b >= TORCH_WALL && b < TORCH_WALL + 4) {
        // Стена с -Z, +X, +Z, -X -> факел смотрит на юг, запад, север, восток
        static const uint8_t T[4] = { 3, 2, 4, 1 };
        i = 50; d = T[b - TORCH_WALL];
    }
    if (is_furnace(b)) {
        // Перёд на -Z, +X, +Z, -X -> север 2, восток 5, юг 3, запад 4
        static const uint8_t F[4] = { 2, 5, 3, 4 };
        const bool lit = b >= FURNACE_LIT;
        i = lit ? 62 : 61;
        d = F[(b - (lit ? FURNACE_LIT : FURNACE)) & 3];
    }
    if (is_door(b)) {
        // Нижняя половина: сторона (Minecraft: 0 восток .. 3 север — пластина у
        // противоположной стены) и «открыта»; верхняя — бит 8 (петля слева)
        i = 64;
        if (door_upper(b)) d = 8;
        else d = (uint8_t)(((door_side(b) + 1) & 3) | (door_open(b) ? 4 : 0));
    }
    *id = i;
    *data = d;
}

uint32_t zlib_compress(const uint8_t* in, uint32_t n, uint8_t* out, uint32_t cap) {
    Buf b;
    zlib(in, n, b);
    if (b.n > cap) return 0;
    for (uint32_t i = 0; i < b.n; i++) out[i] = b.p[i];
    return b.n;
}

Result run(const Sink& out, const char* dir, const char* name, World& w, const Player& p,
           const Inventory& inv, Furnaces& f, float day_t) {
    using namespace cfg;
    Result res;
    // Какие чанки: построенные сейчас и все, где есть правки
    const int MAXC = 4096;
    int (*list)[2] = new int[MAXC][2];
    int nc = w.loaded_chunks(list, MAXC);
    int ne = 0;
    const BlockEdit* e = w.edits(&ne);
    for (int i = 0; i < ne && nc < MAXC; i++) {
        const int cx = e[i].x >> 4, cz = e[i].z >> 4;
        bool seen = false;
        for (int k = nc - 1; k >= 0 && !seen; k--) if (list[k][0] == cx && list[k][1] == cz) seen = true;
        if (!seen) { list[nc][0] = cx; list[nc][1] = cz; nc++; }
    }
    // По регионам 32x32: отсортировать по (rx, rz)
    for (int i = 1; i < nc; i++) {
        int a = list[i][0], b = list[i][1], j = i - 1;
        auto less = [](int ax, int az, int bx, int bz) {
            int ra = ax >> 5, rb = bx >> 5;
            return ra != rb ? ra < rb : (az >> 5) < (bz >> 5);
        };
        while (j >= 0 && less(a, b, list[j][0], list[j][1])) { list[j + 1][0] = list[j][0]; list[j + 1][1] = list[j][1]; j--; }
        list[j + 1][0] = a; list[j + 1][1] = b;
    }
    char path[256];
    auto join = [&](const char* a, const char* b) {
        int n = 0;
        while (a[n] && n < 200) { path[n] = a[n]; n++; }
        path[n++] = '/';
        for (int k = 0; b[k] && n < 254; k++) path[n++] = b[k];
        path[n] = 0;
        return path;
    };
    out.mkdir(out.ctx, dir);
    char region_dir[220];
    {
        const char* r = join(dir, "region");
        int k = 0;
        while (r[k] && k < 219) { region_dir[k] = r[k]; k++; }
        region_dir[k] = 0;
    }
    out.mkdir(out.ctx, region_dir);
    Chunk* tmp = new Chunk();
    bool ok = true;
    int i = 0;
    while (i < nc) {
        const int rx = list[i][0] >> 5, rz = list[i][1] >> 5;
        Buf reg;
        reg.reserve(8192);
        for (int k = 0; k < 8192; k++) reg.u8(0);
        while (i < nc && (list[i][0] >> 5) == rx && (list[i][1] >> 5) == rz) {
            const int cx = list[i][0], cz = list[i][1];
            i++;
            const Chunk* c = w.loaded_chunk(cx, cz);
            const uint8_t* light = c && c->lit ? c->light : nullptr;
            if (!c) {
                tmp->cx = cx; tmp->cz = cz;
                gen::fill(*tmp, e, ne);
                c = tmp;
            }
            Nbt t;
            chunk_nbt(t, cx, cz, c->blocks, light, f);
            Buf z;
            zlib(t.b.p, t.b.n, z);
            // Сектор 4 КБ: длина (с байтом сжатия), 2 = zlib, данные, добить нулями
            const uint32_t off = reg.n / 4096;
            reg.be32(z.n + 1);
            reg.u8(2);
            reg.bytes(z.p, z.n);
            while (reg.n % 4096) reg.u8(0);
            const uint32_t secs = reg.n / 4096 - off;
            const int idx = ((cx & 31) + (cz & 31) * 32) * 4;
            reg.p[idx] = (uint8_t)(off >> 16); reg.p[idx + 1] = (uint8_t)(off >> 8); reg.p[idx + 2] = (uint8_t)off;
            reg.p[idx + 3] = (uint8_t)(secs > 255 ? 255 : secs);
            res.chunks++;
        }
        char fname[48];
        {
            // r.X.Z.mca
            int n = 0;
            auto num = [&](int v) {
                char tmpn[12]; int k = 0;
                bool neg = v < 0; unsigned u = neg ? (unsigned)(-v) : (unsigned)v;
                do { tmpn[k++] = (char)('0' + u % 10); u /= 10; } while (u);
                if (neg) fname[n++] = '-';
                while (k) fname[n++] = tmpn[--k];
            };
            fname[n++] = 'r'; fname[n++] = '.'; num(rx); fname[n++] = '.'; num(rz);
            fname[n++] = '.'; fname[n++] = 'm'; fname[n++] = 'c'; fname[n++] = 'a'; fname[n] = 0;
        }
        if (!out.write(out.ctx, join(region_dir, fname), reg.p, reg.n)) ok = false;
        res.bytes += reg.n;
        res.regions++;
    }
    delete tmp;
    delete[] list;

    // level.dat
    Nbt t;
    t.compound("");
    t.compound("Data");
    t.i32("version", 19133);
    t.i32("DataVersion", 1343);
    t.string("LevelName", name);
    t.string("generatorName", "default");
    t.i32("generatorVersion", 1);
    t.string("generatorOptions", "");
    t.i64("RandomSeed", (int64_t)cfg::SEED);
    t.byte("MapFeatures", 1);
    t.byte("allowCommands", 1);
    t.byte("hardcore", 0);
    t.byte("Difficulty", 2);
    t.byte("DifficultyLocked", 0);
    t.byte("initialized", 1);
    t.byte("raining", 0); t.i32("rainTime", 100000);
    t.byte("thundering", 0); t.i32("thunderTime", 100000);
    t.i32("clearWeatherTime", 0);
    const int64_t daytime = (int64_t)(day_t * 24000.0f);       // 0 — рассвет и у нас, и у Minecraft
    t.i64("Time", daytime);
    t.i64("DayTime", daytime);
    t.i64("LastPlayed", 0);
    t.i64("SizeOnDisk", 0);
    const int gametype = p.spectator ? 3 : (p.creative ? 1 : 0);
    t.i32("GameType", gametype);
    t.i32("SpawnX", 8);
    t.i32("SpawnY", w.surface(8, 8) + 1);
    t.i32("SpawnZ", 8);
    t.compound("Version");
    t.i32("Id", 1343);
    t.string("Name", "1.12.2");
    t.byte("Snapshot", 0);
    t.end();
    t.compound("Player");
    t.list("Pos", T_DOUBLE, 3);
    t.el_double(p.pos.x); t.el_double(p.pos.y); t.el_double(p.pos.z);
    t.list("Motion", T_DOUBLE, 3);
    t.el_double(0); t.el_double(0); t.el_double(0);
    // Взгляд: у нас yaw 0 — на -Z, по часовой — к +X; у Minecraft 0 — на +Z
    // (юг), 90 — на запад; pitch у Minecraft положителен вниз
    const float deg = 57.29578f;
    t.list("Rotation", T_FLOAT, 2);
    t.el_float(p.yaw * deg + 180.0f); t.el_float(-p.pitch * deg);
    t.f32("FallDistance", 0.0f);
    t.shrt("Fire", -20);
    t.shrt("Air", 300);
    t.byte("OnGround", p.on_ground ? 1 : 0);
    t.i32("Dimension", 0);
    t.f32("Health", (float)(p.health > 0 ? p.health : cfg::MAX_HEALTH));
    t.i32("foodLevel", p.food);
    t.f32("foodSaturationLevel", p.saturation);
    t.f32("foodExhaustionLevel", p.exhaustion);
    t.i32("foodTickTimer", 0);
    t.i32("playerGameType", gametype);
    t.i32("SelectedItemSlot", inv.selected);
    t.i32("XpLevel", 0); t.f32("XpP", 0.0f); t.i32("XpTotal", 0); t.i32("Score", 0);
    // Инвентарь: 0..8 панель, 9..35 рюкзак (как у нас), броня — 100 ботинки .. 103 шлем
    t.list("Inventory", T_COMPOUND, count_items(inv.slots, Inventory::SIZE) + count_items(inv.armor, 4));
    for (int k = 0; k < Inventory::SIZE; k++) {
        if (inv.slots[k].empty() || !mc_item(inv.slots[k].id, 0).id) continue;
        item(t, k, inv.slots[k]);
        t.end();
    }
    for (int k = 0; k < 4; k++) {
        if (inv.armor[k].empty() || !mc_item(inv.armor[k].id, 0).id) continue;
        item(t, 103 - k, inv.armor[k]);
        t.end();
    }
    t.list("EnderItems", T_COMPOUND, 0);
    t.compound("abilities");
    t.byte("flying", p.flying ? 1 : 0);
    t.byte("mayfly", p.creative ? 1 : 0);
    t.byte("instabuild", p.creative && !p.spectator ? 1 : 0);
    t.byte("invulnerable", p.creative ? 1 : 0);
    t.byte("mayBuild", p.spectator ? 0 : 1);
    t.f32("flySpeed", 0.05f);
    t.f32("walkSpeed", 0.1f);
    t.end();
    t.end();                                            // Player
    t.end();                                            // Data
    t.end();                                            // корень
    Buf g;
    gzip(t.b.p, t.b.n, g);
    if (!out.write(out.ctx, join(dir, "level.dat"), g.p, g.n)) ok = false;
    res.bytes += g.n;
    res.ok = ok;
    return res;
}

} // namespace mcexport
