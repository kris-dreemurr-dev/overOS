// =============================================================================
// generator.cpp — процедурный мир (см. generator.h).
// =============================================================================

#include "generator.h"
#include "noise.h"
#include "blocks.h"

namespace gen {

using namespace cfg;

int surface_height(int wx, int wz) {
    float x = (float)wx, z = (float)wz;
    // Холмы: несколько октав шума значений
    float hills = noise::fbm2(x * TERRAIN_SCALE, z * TERRAIN_SCALE, 5, SEED);
    float h = TERRAIN_BASE + (hills - 0.5f) * 2.0f * TERRAIN_AMP;
    // Горы: редкие широкие пятна, поднимающие рельеф квадратично
    float m = noise::fbm2(x * TERRAIN_SCALE * 0.45f + 311.0f, z * TERRAIN_SCALE * 0.45f - 97.0f, 4, SEED + 7u);
    if (m > 0.55f) {
        float k = (m - 0.55f) / 0.45f;
        h += k * k * MOUNTAIN_AMP * 2.2f;
    }
    int hi = (int)h;
    if (hi < 4) hi = 4;
    if (hi > WORLD_H - 40) hi = WORLD_H - 40;
    return hi;
}

// Пещеры, как в Minecraft: туннели и залы. Туннель — там, где два
// независимых трёхмерных шума оба близки к середине (пересечение двух
// «поверхностей» — извилистая линия, «червь»); зал — где третий шум велик,
// глубже чаще. Выше поверхности и у воды не роем
static bool is_cave(int wx, int y, int wz, int top) {
    if (y < CAVE_MIN_Y || y > top - 1) return false;
    // У воды пещеры не роем: иначе океан провалится в дыру
    if (top <= SEA_LEVEL + 1 && y >= SEA_LEVEL - 6) return false;
    const float fx = (float)wx, fy = (float)y, fz = (float)wz;
    float a = noise::value3(fx * 0.021f, fy * 0.034f, fz * 0.021f, SEED + 31u);
    float b = noise::value3(fx * 0.021f + 71.0f, fy * 0.034f, fz * 0.021f - 13.0f, SEED + 37u);
    // ближе к поверхности туннели реже выходят наружу: полоса сужается
    float wdt = CAVE_WORM * (y > top - 6 ? 0.5f : 1.0f);
    if ((a - 0.5f) * (a - 0.5f) + (b - 0.5f) * (b - 0.5f) < wdt * wdt) return true;
    if (y > top - 10) return false;
    float c = noise::value3(fx * 0.03f, fy * 0.05f, fz * 0.03f, SEED + 41u) * 0.7f +
              noise::value3(fx * 0.08f, fy * 0.1f, fz * 0.08f, SEED + 43u) * 0.3f;
    float deep = y < 40 ? (float)(40 - y) * 0.002f : 0.0f;   // глубже — залы чаще
    return c + deep > CAVE_THRESHOLD;
}

// Есть ли в столбе (wx, wz) дерево: решает хеш, а не случайность —
// соседний чанк получит тот же ответ
static bool tree_at(int wx, int wz, int top, int* height) {
    if (top <= SEA_LEVEL + 1 || top >= TREE_MAX_Y) return false;  // ни на пляже, ни в горах
    uint32_t r = noise::hash(wx, 0, wz, SEED + 501u);
    if ((int)(r % 10000u) >= TREE_CHANCE) return false;
    // Не вплотную к другому дереву: соседний столб с деревом «главнее», если левее/ниже
    for (int dz = -2; dz <= 2; dz++)
        for (int dx = -2; dx <= 2; dx++) {
            if (!dx && !dz) continue;
            if (dz < 0 || (dz == 0 && dx < 0)) {
                uint32_t o = noise::hash(wx + dx, 0, wz + dz, SEED + 501u);
                if ((int)(o % 10000u) < TREE_CHANCE) return false;
            }
        }
    *height = 4 + (int)((r >> 16) % 3u);
    return true;
}

// mode 0 — только в воздух (листва), 1 — и поверх листвы (ствол), 2 — всегда
static void put(Chunk& c, int wx, int y, int wz, uint8_t b, int mode) {
    int lx = wx - c.cx * CHUNK, lz = wz - c.cz * CHUNK;
    if (lx < 0 || lx >= CHUNK || lz < 0 || lz >= CHUNK || y < 0 || y >= WORLD_H) return;
    uint8_t cur = c.get(lx, y, lz);
    if (mode == 0 && cur != AIR) return;
    if (mode == 1 && cur != AIR && cur != LEAVES) return;
    c.set(lx, y, lz, b);
}

void fill(Chunk& c, const BlockEdit* edits, int nedits) {
    const int bx = c.cx * CHUNK, bz = c.cz * CHUNK;
    for (int i = 0; i < WORLD_H * CHUNK * CHUNK; i++) c.blocks[i] = AIR;

    for (int z = 0; z < CHUNK; z++)
        for (int x = 0; x < CHUNK; x++) {
            int wx = bx + x, wz = bz + z;
            int top = surface_height(wx, wz);
            bool beach = top <= SEA_LEVEL + 1;
            bool peak = top >= SNOW_Y;
            for (int y = 0; y <= top; y++) {
                uint8_t b;
                // Бедрок как в Minecraft: y = 0 сплошной, до 4 — всё реже
                if (y == 0 || (y < 5 && (int)(noise::hash(wx, y, wz, SEED + 77u) % 5u) >= y)) b = BEDROCK;
                else if (y < top - 3) {
                    // Угольная руда: жилы из трёхмерного шума в камне, как в Minecraft
                    // (чаще ближе к поверхности; видна в пещерах и на склонах)
                    b = STONE;
                    if (y < cfg::COAL_MAX_Y && noise::value3((float)wx * 0.29f, (float)y * 0.29f, (float)wz * 0.29f, SEED + 900u) > cfg::COAL_THRESHOLD)
                        b = COAL_ORE;
                    // Железная — реже, жилы мельче и только глубже (y < IRON_MAX_Y)
                    else if (y < cfg::IRON_MAX_Y &&
                             noise::value3((float)wx * 0.37f, (float)y * 0.37f, (float)wz * 0.37f, SEED + 1300u) > cfg::IRON_THRESHOLD)
                        b = IRON_ORE;
                }
                else if (y < top) b = beach ? SAND : (peak ? STONE : DIRT);
                else b = beach ? SAND : (peak ? SNOW : GRASS);
                // Глина — пятнами в дне под водой (верхние два слоя), как в Minecraft
                if (top < SEA_LEVEL && y >= top - 1 && y <= top &&
                    noise::value3((float)wx * 0.11f, 0.0f, (float)wz * 0.11f, SEED + 1700u) > cfg::CLAY_THRESHOLD)
                    b = CLAY;
                if (b != BEDROCK && is_cave(wx, y, wz, top)) b = AIR;
                c.set(x, y, z, b);
            }
            for (int y = top + 1; y <= SEA_LEVEL; y++) c.set(x, y, z, WATER);
        }

    // Деревья: столбы на 2 блока за краем тоже смотрим — их крона может
    // заходить к нам
    for (int wz = bz - 2; wz < bz + CHUNK + 2; wz++)
        for (int wx = bx - 2; wx < bx + CHUNK + 2; wx++) {
            int top = surface_height(wx, wz), th;
            if (!tree_at(wx, wz, top, &th)) continue;
            int crown = top + th;
            for (int y = crown - 2; y <= crown + 1; y++) {
                int r = (y >= crown) ? 1 : 2;
                for (int dz = -r; dz <= r; dz++)
                    for (int dx = -r; dx <= r; dx++) {
                        // Углы кроны срезаем через раз — чтобы не была кубом
                        if (r == 2 && (dx == -2 || dx == 2) && (dz == -2 || dz == 2) &&
                            (noise::hash(wx + dx, y, wz + dz, SEED + 77u) & 1)) continue;
                        put(c, wx + dx, y, wz + dz, LEAVES, 0);
                    }
            }
            for (int y = top + 1; y <= crown; y++) put(c, wx, y, wz, LOG, 1);
            put(c, wx, top, wz, DIRT, 2);              // под деревом трава не растёт
        }

    // Правки игрока поверх
    for (int i = 0; i < nedits; i++) {
        const BlockEdit& e = edits[i];
        int lx = e.x - bx, lz = e.z - bz;
        if (lx < 0 || lx >= CHUNK || lz < 0 || lz >= CHUNK || e.y < 0 || e.y >= WORLD_H) continue;
        c.set(lx, e.y, lz, e.block);
    }
}

} // namespace gen
