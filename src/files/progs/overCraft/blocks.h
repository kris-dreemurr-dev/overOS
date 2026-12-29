#ifndef OVCRAFT_BLOCKS_H
#define OVCRAFT_BLOCKS_H
// =============================================================================
// blocks.h — какие бывают блоки.
//
// Новый блок: строка в enum Block, строка в BLOCKS (в том же порядке) и, если
// нужно, новая текстура в TEXTURES и PNG 16x16 в resources/.
// Блок — это и предмет в инвентаре с тем же номером (см. items.h).
//
// Добыча — по правилам Minecraft (game/tools.h): у блока твёрдость, нужный
// инструмент и признак «без инструмента ничего не выпадет» (камень, булыжник,
// кирпич ломаются рукой долго и впустую), а у руды ещё и уровень: железную
// берёт только каменная кирка или лучше (tier). Время = твёрдость * 1.5 / скорость
// инструмента, если блок «добывается», иначе твёрдость * 5.
// =============================================================================

#include <stdint.h>

enum Block : uint8_t {
    AIR = 0,
    GRASS,
    DIRT,
    STONE,
    COBBLE,
    SAND,
    LOG,
    LEAVES,
    PLANKS,
    WATER,
    BEDROCK,
    SNOW,
    GLASS,
    BRICK,
    CRAFTING_TABLE,
    TORCH,                  // свет 14, не куб (фигура SHAPE_TORCH)
    COAL_ORE,
    FURNACE,                // + FURNACE + 1..3: перёд смотрит на -Z, +X, +Z, -X
    FURNACE_LIT = FURNACE + 4,        // горящая печь (светит), те же 4 стороны
    DOOR = FURNACE_LIT + 4,           // 16 состояний: DOOR + (верх << 3 | открыта << 2 | сторона)
    IRON_ORE = DOOR + 16,   // нужна каменная кирка или лучше (tier 1)
    CLAY,                   // глина: под водой у берега, с неё 4 комка
    WATER_FLOW,             // текущая вода: WATER_FLOW + (уровень - 1), уровни 1..7 (дальше от источника — ниже)
    WATER_FALL = WATER_FLOW + 7,      // падающая вода (столб под источником или течением)
    TORCH_WALL,             // факел на стене: + 0..3 — стена с -Z, +X, +Z, -X (как facing)
    BLOCK_COUNT = TORCH_WALL + 4
};
static_assert(BLOCK_COUNT <= 64, "номера блоков — до ITEM_FIRST");

inline bool is_water(uint8_t b) { return b == WATER || (b >= WATER_FLOW && b <= WATER_FALL); }
// Уровень воды как в Minecraft: 0 — источник, 1..7 — течение, 8 — падающая
inline int water_level(uint8_t b) { return b == WATER ? 0 : b == WATER_FALL ? 8 : b - WATER_FLOW + 1; }
inline bool is_torch(uint8_t b) { return b == TORCH || (b >= TORCH_WALL && b < TORCH_WALL + 4); }
inline bool is_furnace(uint8_t b) { return b >= FURNACE && b < FURNACE_LIT + 4; }
inline bool is_door(uint8_t b) { return b >= DOOR && b < DOOR + 16; }
inline int door_side(uint8_t b) { return (b - DOOR) & 3; }
inline bool door_open(uint8_t b) { return ((b - DOOR) >> 2) & 1; }
inline bool door_upper(uint8_t b) { return ((b - DOOR) >> 3) & 1; }
inline uint8_t door_id(int side, bool open, bool upper) { return (uint8_t)(DOOR + ((upper ? 8 : 0) | (open ? 4 : 0) | (side & 3))); }

// Текстуры: номер в этом списке = номер у движка (грузятся по порядку)
enum Tex : uint16_t {
    T_GRASS_TOP, T_GRASS_SIDE, T_DIRT, T_STONE, T_COBBLE, T_SAND, T_LOG_SIDE,
    T_LOG_TOP, T_LEAVES, T_PLANKS, T_WATER, T_BEDROCK, T_SNOW, T_GLASS, T_BRICK,
    T_TABLE_TOP, T_TABLE_SIDE, T_TORCH, T_COAL_ORE, T_FURNACE_FRONT, T_FURNACE_LIT,
    T_FURNACE_SIDE, T_FURNACE_TOP, T_DOOR_LOWER, T_DOOR_UPPER, T_IRON_ORE, T_CLAY,
    TEX_COUNT
};

static const char* const TEXTURES[TEX_COUNT] = {
    "resources/grass_top.png", "resources/grass_side.png", "resources/dirt.png",
    "resources/stone.png", "resources/cobble.png", "resources/sand.png",
    "resources/log_side.png", "resources/log_top.png", "resources/leaves.png",
    "resources/planks.png", "resources/water.png", "resources/bedrock.png",
    "resources/snow.png", "resources/glass.png", "resources/brick.png",
    "resources/crafting_top.png", "resources/crafting_side.png", "resources/torch.png",
    "resources/coal_ore.png", "resources/furnace_front.png", "resources/furnace_front_lit.png",
    "resources/furnace_side.png", "resources/furnace_top.png", "resources/door_lower.png",
    "resources/door_upper.png", "resources/iron_ore.png", "resources/clay.png",
};

// Номера предметов из items.h, которые выпадают с блоков (items.h проверяет)
enum : uint16_t { DROP_COAL = 74, DROP_DOOR = 76, DROP_CLAY = 88 };

// Чем добывается блок (и что за инструмент — у предмета, items.h)
enum ToolKind : uint8_t { TOOL_NONE = 0, TOOL_PICKAXE, TOOL_AXE, TOOL_SHOVEL, TOOL_SWORD };
// Не куб: сборщик сеток рисует такие блоки своей фигурой (world/mesher.cpp)
enum Shape : uint8_t { SHAPE_CUBE = 0, SHAPE_TORCH, SHAPE_DOOR, SHAPE_WATER };

struct BlockInfo {
    const char* name;       // для панели внизу экрана
    bool solid;             // в нём нельзя стоять
    bool opaque;            // закрывает соседние грани (листва и стекло — нет)
    uint16_t top, side, bottom;
    bool placeable;         // есть в палитре творческого режима
    float hardness;         // твёрдость Minecraft (рукой — секунд * 1.5); < 0 — не ломается
    uint16_t drop;          // что выпадает (AIR — ничего; может быть и предмет из items.h)
    uint8_t tool;           // каким инструментом быстрее (ToolKind)
    bool needs_tool;        // без него ничего не выпадет
    uint8_t shape = SHAPE_CUBE;
    uint8_t light = 0;      // светит сам (0..15): факел 14, горящая печь 13
    uint16_t front = 0;     // текстура лицевой стороны (печь), если facing < 4
    uint8_t facing = 255;   // куда смотрит перёд: 0 -Z, 1 +X, 2 +Z, 3 -X; 255 — нет
    uint8_t tier = 0;       // какой инструмент нужен: 0 — любой, 1 — каменный и лучше, 2 — железный
    uint8_t drop_count = 1; // сколько выпадает (глина — 4 комка)
};

static const BlockInfo BLOCKS[BLOCK_COUNT] = {
    { "Воздух",     false, false, 0,           0,            0,           false, 0.0f,  AIR,    TOOL_NONE,    false },
    { "Трава",      true,  true,  T_GRASS_TOP, T_GRASS_SIDE, T_DIRT,      true,  0.6f,  DIRT,   TOOL_SHOVEL,  false },
    { "Земля",      true,  true,  T_DIRT,      T_DIRT,       T_DIRT,      true,  0.5f,  DIRT,   TOOL_SHOVEL,  false },
    { "Камень",     true,  true,  T_STONE,     T_STONE,      T_STONE,     true,  1.5f,  COBBLE, TOOL_PICKAXE, true  },
    { "Булыжник",   true,  true,  T_COBBLE,    T_COBBLE,     T_COBBLE,    true,  2.0f,  COBBLE, TOOL_PICKAXE, true  },
    { "Песок",      true,  true,  T_SAND,      T_SAND,       T_SAND,      true,  0.5f,  SAND,   TOOL_SHOVEL,  false },
    { "Бревно",     true,  true,  T_LOG_TOP,   T_LOG_SIDE,   T_LOG_TOP,   true,  2.0f,  LOG,    TOOL_AXE,     false },
    { "Листва",     true,  false, T_LEAVES,    T_LEAVES,     T_LEAVES,    true,  0.2f,  AIR,    TOOL_NONE,    false },
    { "Доски",      true,  true,  T_PLANKS,    T_PLANKS,     T_PLANKS,    true,  2.0f,  PLANKS, TOOL_AXE,     false },
    { "Вода",       false, true,  T_WATER,     T_WATER,      T_WATER,     false, -1.0f, AIR,    TOOL_NONE,    false },
    { "Коренная порода", true, true, T_BEDROCK, T_BEDROCK,   T_BEDROCK,   false, -1.0f, AIR,    TOOL_NONE,    false },
    { "Снег",       true,  true,  T_SNOW,      T_SNOW,       T_SNOW,      true,  0.2f,  SNOW,   TOOL_SHOVEL,  false },
    { "Стекло",     true,  false, T_GLASS,     T_GLASS,      T_GLASS,     true,  0.3f,  AIR,    TOOL_NONE,    false },
    { "Кирпичи",    true,  true,  T_BRICK,     T_BRICK,      T_BRICK,     true,  2.0f,  BRICK,  TOOL_PICKAXE, true  },
    { "Верстак",    true,  true,  T_TABLE_TOP, T_TABLE_SIDE, T_PLANKS,    true,  2.5f,  CRAFTING_TABLE, TOOL_AXE, false },
    { "Факел",      false, false, T_TORCH,     T_TORCH,      T_TORCH,     true,  0.0f,  TORCH,  TOOL_NONE,    false, SHAPE_TORCH, 14 },
    { "Угольная руда", true, true, T_COAL_ORE, T_COAL_ORE,   T_COAL_ORE,  true,  3.0f,  DROP_COAL, TOOL_PICKAXE, true },
#define OV_FURNACE(f) { "Печь", true, true, T_FURNACE_TOP, T_FURNACE_SIDE, T_FURNACE_TOP, f == 0, 3.5f, FURNACE, TOOL_PICKAXE, true, SHAPE_CUBE, 0, T_FURNACE_FRONT, f }
    OV_FURNACE(0), OV_FURNACE(1), OV_FURNACE(2), OV_FURNACE(3),
#define OV_FURNACE_LIT(f) { "Печь", true, true, T_FURNACE_TOP, T_FURNACE_SIDE, T_FURNACE_TOP, false, 3.5f, FURNACE, TOOL_PICKAXE, true, SHAPE_CUBE, 13, T_FURNACE_LIT, f }
    OV_FURNACE_LIT(0), OV_FURNACE_LIT(1), OV_FURNACE_LIT(2), OV_FURNACE_LIT(3),
#define OV_DOOR(up) { "Дверь", true, false, up ? T_DOOR_UPPER : T_DOOR_LOWER, up ? T_DOOR_UPPER : T_DOOR_LOWER, \
                      up ? T_DOOR_UPPER : T_DOOR_LOWER, false, 3.0f, DROP_DOOR, TOOL_AXE, false, SHAPE_DOOR }
    OV_DOOR(0), OV_DOOR(0), OV_DOOR(0), OV_DOOR(0), OV_DOOR(0), OV_DOOR(0), OV_DOOR(0), OV_DOOR(0),
    OV_DOOR(1), OV_DOOR(1), OV_DOOR(1), OV_DOOR(1), OV_DOOR(1), OV_DOOR(1), OV_DOOR(1), OV_DOOR(1),
    { "Железная руда", true, true, T_IRON_ORE, T_IRON_ORE,   T_IRON_ORE,  true,  3.0f,  IRON_ORE, TOOL_PICKAXE, true, SHAPE_CUBE, 0, 0, 255, 1 },
    { "Глина",      true,  true,  T_CLAY,      T_CLAY,       T_CLAY,      true,  0.6f,  DROP_CLAY, TOOL_SHOVEL, false, SHAPE_CUBE, 0, 0, 255, 0, 4 },
#define OV_FLOW(n) { "Вода", false, true, T_WATER, T_WATER, T_WATER, false, -1.0f, AIR, TOOL_NONE, false, SHAPE_WATER }
    OV_FLOW(1), OV_FLOW(2), OV_FLOW(3), OV_FLOW(4), OV_FLOW(5), OV_FLOW(6), OV_FLOW(7), OV_FLOW(8),
#define OV_WTORCH(f) { "Факел", false, false, T_TORCH, T_TORCH, T_TORCH, false, 0.0f, TORCH, TOOL_NONE, false, SHAPE_TORCH, 14, 0, f }
    OV_WTORCH(0), OV_WTORCH(1), OV_WTORCH(2), OV_WTORCH(3),
#undef OV_FLOW
#undef OV_WTORCH
#undef OV_FURNACE
#undef OV_FURNACE_LIT
#undef OV_DOOR
};

inline const BlockInfo& block_info(uint8_t b) { return BLOCKS[b < BLOCK_COUNT ? b : 0]; }

// Коробка блока в долях клетки: x0, x1, y0, y1, z0, z1. Куб — вся клетка,
// факел — палочка 2x10x2 пикселя, дверь — пластина 3/16 у своей стороны
// (открытая — у следующей по кругу: повернулась на петле). По ней рисует
// сборщик сеток и сталкивается физика
inline void block_shape_box(uint8_t b, float bx[6]) {
    bx[0] = 0; bx[1] = 1; bx[2] = 0; bx[3] = 1; bx[4] = 0; bx[5] = 1;
    const BlockInfo& bi = block_info(b);
    if (bi.shape == SHAPE_TORCH && bi.facing < 4) {
        // На стене (Minecraft: 5 пикселей от стены, 3..13 по высоте, 5.5..10.5
        // вдоль неё); сама палочка наклонена — её рисует сборщик сеток
        const float d0 = 0.0f, d1 = 5.0f / 16, w0 = 5.5f / 16, w1 = 10.5f / 16;
        bx[2] = 3.0f / 16; bx[3] = 13.0f / 16;
        if (bi.facing == 0)      { bx[4] = d0; bx[5] = d1; bx[0] = w0; bx[1] = w1; }
        else if (bi.facing == 1) { bx[0] = 1 - d1; bx[1] = 1 - d0; bx[4] = w0; bx[5] = w1; }
        else if (bi.facing == 2) { bx[4] = 1 - d1; bx[5] = 1 - d0; bx[0] = w0; bx[1] = w1; }
        else                     { bx[0] = d0; bx[1] = d1; bx[4] = w0; bx[5] = w1; }
    } else if (bi.shape == SHAPE_TORCH) {
        bx[0] = bx[4] = 7.0f / 16; bx[1] = bx[5] = 9.0f / 16; bx[3] = 10.0f / 16;
    } else if (bi.shape == SHAPE_WATER) {
        // Течение ниже источника: уровень 1 — 7/8 блока, 7 — 1/8; падающая — целая
        int l = water_level(b);
        bx[3] = l >= 8 ? 1.0f : (float)(8 - l) / 9.0f;
    } else if (bi.shape == SHAPE_DOOR) {
        int side = door_side(b);
        if (door_open(b)) side = (side + 1) & 3;
        const float t = 3.0f / 16;
        if (side == 0) bx[5] = t;
        else if (side == 1) bx[0] = 1 - t;
        else if (side == 2) bx[4] = 1 - t;
        else bx[1] = t;
    }
}

// Панель выбора в творческом режиме с самого начала (клавиши 1..9 и колесо)
static const uint8_t HOTBAR[9] = { GRASS, DIRT, STONE, COBBLE, PLANKS, LOG, GLASS, BRICK, CRAFTING_TABLE };

#endif
