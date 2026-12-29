// =============================================================================
// crafting.cpp — рецепты и их поиск (см. crafting.h).
// =============================================================================

#include "crafting.h"
#include "items.h"

namespace craft {

namespace {

// Узор до 3x3: строки одинаковой длины, '.' — пусто, буквы — ключи
struct Recipe {
    const char* rows[3];
    char k1; uint16_t v1;
    char k2; uint16_t v2;
    uint16_t out;
    int count;
};

const Recipe RECIPES[] = {
    { { "L", 0, 0 },             'L', LOG,    0,   0,     PLANKS,         4 },
    { { "P", "P", 0 },           'P', PLANKS, 0,   0,     STICK,          4 },
    { { "PP", "PP", 0 },         'P', PLANKS, 0,   0,     CRAFTING_TABLE, 1 },
    { { "XXX", ".S.", ".S." },   'X', PLANKS, 'S', STICK, WOOD_PICKAXE,   1 },
    { { "XX", "XS", ".S" },      'X', PLANKS, 'S', STICK, WOOD_AXE,       1 },
    { { "X", "S", "S" },         'X', PLANKS, 'S', STICK, WOOD_SHOVEL,    1 },
    { { "X", "X", "S" },         'X', PLANKS, 'S', STICK, WOOD_SWORD,     1 },
    { { "XXX", ".S.", ".S." },   'X', COBBLE, 'S', STICK, STONE_PICKAXE,  1 },
    { { "XX", "XS", ".S" },      'X', COBBLE, 'S', STICK, STONE_AXE,      1 },
    { { "X", "S", "S" },         'X', COBBLE, 'S', STICK, STONE_SHOVEL,   1 },
    { { "X", "X", "S" },         'X', COBBLE, 'S', STICK, STONE_SWORD,    1 },
    { { "CCC", "C.C", "CCC" },   'C', COBBLE, 0,   0,     FURNACE,        1 },
    { { "U", "S", 0 },           'U', COAL,   'S', STICK, TORCH,          4 },
    { { "U", "S", 0 },           'U', CHARCOAL, 'S', STICK, TORCH,        4 },
    { { "PP", "PP", "PP" },      'P', PLANKS, 0,   0,     DOOR_ITEM,      3 },
    { { "XXX", ".S.", ".S." },   'X', IRON_INGOT, 'S', STICK, IRON_PICKAXE, 1 },
    { { "XX", "XS", ".S" },      'X', IRON_INGOT, 'S', STICK, IRON_AXE,     1 },
    { { "X", "S", "S" },         'X', IRON_INGOT, 'S', STICK, IRON_SHOVEL,  1 },
    { { "X", "X", "S" },         'X', IRON_INGOT, 'S', STICK, IRON_SWORD,   1 },
    { { "XXX", "X.X", 0 },       'X', IRON_INGOT, 0, 0,     IRON_HELMET,     1 },
    { { "X.X", "XXX", "XXX" },   'X', IRON_INGOT, 0, 0,     IRON_CHESTPLATE, 1 },
    { { "XXX", "X.X", "X.X" },   'X', IRON_INGOT, 0, 0,     IRON_LEGGINGS,   1 },
    { { "X.X", "X.X", 0 },       'X', IRON_INGOT, 0, 0,     IRON_BOOTS,      1 },
    { { "XXX", "X.X", 0 },       'X', LEATHER,    0, 0,     LEATHER_HELMET,     1 },
    { { "X.X", "XXX", "XXX" },   'X', LEATHER,    0, 0,     LEATHER_CHESTPLATE, 1 },
    { { "XXX", "X.X", "X.X" },   'X', LEATHER,    0, 0,     LEATHER_LEGGINGS,   1 },
    { { "X.X", "X.X", 0 },       'X', LEATHER,    0, 0,     LEATHER_BOOTS,      1 },
    { { "BB", "BB", 0 },         'B', BRICK_ITEM, 0, 0,     BRICK,           1 },
    { { "CC", "CC", 0 },         'C', CLAY_BALL,  0, 0,     CLAY,            1 },
};
const int N_RECIPES = (int)(sizeof RECIPES / sizeof RECIPES[0]);

int len(const char* s) { int n = 0; while (s && s[n]) n++; return n; }

// Клетка узора: какой предмет нужен (0 — пусто)
uint16_t want(const Recipe& r, int x, int y, int w, bool mirror) {
    char c = r.rows[y][mirror ? w - 1 - x : x];
    if (c == '.') return 0;
    if (c == r.k1) return r.v1;
    if (c == r.k2) return r.v2;
    return 0xFFFF;                                    // опечатка в узоре: не совпадёт ни с чем
}

} // namespace

Result match(const uint16_t* ids, int n) {
    Result none;
    if (n < 1 || n > 3) return none;
    // Рамка вокруг непустых клеток
    int x0 = n, y0 = n, x1 = -1, y1 = -1;
    for (int y = 0; y < n; y++)
        for (int x = 0; x < n; x++)
            if (ids[y * n + x]) {
                if (x < x0) x0 = x;
                if (y < y0) y0 = y;
                if (x > x1) x1 = x;
                if (y > y1) y1 = y;
            }
    if (x1 < 0) return none;
    const int bw = x1 - x0 + 1, bh = y1 - y0 + 1;
    for (int i = 0; i < N_RECIPES; i++) {
        const Recipe& r = RECIPES[i];
        int h = 0;
        while (h < 3 && r.rows[h]) h++;
        const int w = len(r.rows[0]);
        if (w != bw || h != bh) continue;
        for (int m = 0; m < 2; m++) {
            bool ok = true;
            for (int y = 0; y < h && ok; y++)
                for (int x = 0; x < w && ok; x++)
                    ok = ids[(y0 + y) * n + x0 + x] == want(r, x, y, w, m == 1);
            if (ok) { Result res; res.id = r.out; res.count = r.count; return res; }
        }
    }
    return none;
}

int recipe_count() { return N_RECIPES; }
Result recipe_result(int i) {
    Result r;
    if (i >= 0 && i < N_RECIPES) { r.id = RECIPES[i].out; r.count = RECIPES[i].count; }
    return r;
}

} // namespace craft
