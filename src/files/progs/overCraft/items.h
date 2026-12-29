#ifndef OVCRAFT_ITEMS_H
#define OVCRAFT_ITEMS_H
// =============================================================================
// items.h — что бывает в инвентаре.
//
// Один ряд номеров на всё: 1..BLOCK_COUNT-1 — блоки (номер из blocks.h, значок
// — кубик из его текстур), с ITEM_FIRST — предметы со своим плоским значком
// 16x16 из resources/items/. 0 — пусто.
//
// Инструменты — как в Minecraft: деревянные, каменные и железные кирка, топор,
// лопата и меч. Подходящий инструмент ломает быстрее (скорость 2 / 4 / 6), у
// каждого своя прочность (59 / 131 / 250: столько блоков или ударов), меч бьёт
// сильнее. Кирка нужна, чтобы с камня что-то выпало (blocks.h, needs_tool),
// а для железной руды — каменная или лучше (tier).
// Железная броня: шлем 2, нагрудник 6, поножи 5, ботинки 2 очка (из 20),
// кожаная — 1, 3, 2, 1.
//
// Новый предмет: строка в enum Item, PNG в ITEM_TEXTURES (в том же порядке)
// и строка в ITEMS; рецепт — в game/crafting.cpp.
// =============================================================================

#include <stdint.h>
#include "blocks.h"

enum Item : uint16_t {
    ITEM_NONE = 0,
    ITEM_FIRST = 64,
    PORKCHOP = ITEM_FIRST,  // падает со свиньи, утоляет голод
    STICK,
    WOOD_PICKAXE, WOOD_AXE, WOOD_SHOVEL, WOOD_SWORD,
    STONE_PICKAXE, STONE_AXE, STONE_SHOVEL, STONE_SWORD,
    COAL,                   // из угольной руды (номер — DROP_COAL в blocks.h)
    CHARCOAL,               // древесный уголь: бревно в печи
    DOOR_ITEM,              // дверь (DROP_DOOR в blocks.h): ставит два блока
    COOKED_PORKCHOP,
    ROTTEN_FLESH,           // падает с зомби
    IRON_INGOT,             // железная руда в печи
    IRON_PICKAXE, IRON_AXE, IRON_SHOVEL, IRON_SWORD,
    IRON_HELMET, IRON_CHESTPLATE, IRON_LEGGINGS, IRON_BOOTS,
    CLAY_BALL,              // с блока глины (DROP_CLAY в blocks.h)
    BRICK_ITEM,             // комок глины в печи; 2x2 — блок кирпичей
    PIG_EGG, ZOMBIE_EGG,    // яйца призыва: ПКМ по блоку — моб
    LEATHER, BEEF, COOKED_BEEF,       // с коровы; говядина жарится в печи
    LEATHER_HELMET, LEATHER_CHESTPLATE, LEATHER_LEGGINGS, LEATHER_BOOTS,
    COW_EGG,
    ITEM_END
};
static_assert((int)COAL == (int)DROP_COAL && (int)DOOR_ITEM == (int)DROP_DOOR && (int)CLAY_BALL == (int)DROP_CLAY,
              "номера DROP_* в blocks.h");
static const int ITEM_COUNT = ITEM_END - ITEM_FIRST;

// Значки предметов: грузятся у движка сразу после текстур блоков,
// номер у движка = TEX_COUNT + номер здесь
static const char* const ITEM_TEXTURES[ITEM_COUNT] = {
    "resources/items/porkchop.png",
    "resources/items/stick.png",
    "resources/items/wood_pickaxe.png", "resources/items/wood_axe.png",
    "resources/items/wood_shovel.png", "resources/items/wood_sword.png",
    "resources/items/stone_pickaxe.png", "resources/items/stone_axe.png",
    "resources/items/stone_shovel.png", "resources/items/stone_sword.png",
    "resources/items/coal.png", "resources/items/charcoal.png", "resources/items/door.png",
    "resources/items/cooked_porkchop.png", "resources/items/rotten_flesh.png",
    "resources/items/iron_ingot.png",
    "resources/items/iron_pickaxe.png", "resources/items/iron_axe.png",
    "resources/items/iron_shovel.png", "resources/items/iron_sword.png",
    "resources/items/iron_helmet.png", "resources/items/iron_chestplate.png",
    "resources/items/iron_leggings.png", "resources/items/iron_boots.png",
    "resources/items/clay_ball.png", "resources/items/brick.png",
    "resources/items/pig_egg.png", "resources/items/zombie_egg.png",
    "resources/items/leather.png", "resources/items/beef.png", "resources/items/cooked_beef.png",
    "resources/items/leather_helmet.png", "resources/items/leather_chestplate.png",
    "resources/items/leather_leggings.png", "resources/items/leather_boots.png",
    "resources/items/cow_egg.png",
};

// Куда надевается броня (ItemInfo::armor_slot); в инвентаре — Inventory::armor[slot - 1]
enum ArmorSlot : uint8_t { ARMOR_NONE = 0, ARMOR_HEAD, ARMOR_CHEST, ARMOR_LEGS, ARMOR_FEET };

struct ItemInfo {
    const char* name;
    int max_stack;
    int food;               // сколько очков голода вернёт (0 — несъедобно)
    float saturation;       // насыщение: пока оно есть, голод не тратится
    uint8_t tool;           // ToolKind из blocks.h
    float speed;            // во сколько раз быстрее ломает «свои» блоки
    int damage;             // урон по мобам (кулак — cfg::HAND_DAMAGE)
    int durability;         // сколько блоков/ударов выдержит; 0 — не изнашивается
    uint8_t tier = 0;       // уровень инструмента: 0 дерево, 1 камень, 2 железо (blocks.h, tier)
    uint8_t armor_slot = 0; // ArmorSlot: броня
    int armor = 0;          // очки брони (20 — полная защита, как в Minecraft)
};

static const ItemInfo ITEMS[ITEM_COUNT] = {
    { "Сырая свинина",     64, 3, 1.8f, TOOL_NONE,    1.0f, 1, 0   },
    { "Палка",             64, 0, 0.0f, TOOL_NONE,    1.0f, 1, 0   },
    { "Деревянная кирка",  1,  0, 0.0f, TOOL_PICKAXE, 2.0f, 2, 59  },
    { "Деревянный топор",  1,  0, 0.0f, TOOL_AXE,     2.0f, 3, 59  },
    { "Деревянная лопата", 1,  0, 0.0f, TOOL_SHOVEL,  2.0f, 2, 59  },
    { "Деревянный меч",    1,  0, 0.0f, TOOL_SWORD,   1.0f, 4, 59  },
    { "Каменная кирка",    1,  0, 0.0f, TOOL_PICKAXE, 4.0f, 3, 131, 1 },
    { "Каменный топор",    1,  0, 0.0f, TOOL_AXE,     4.0f, 4, 131, 1 },
    { "Каменная лопата",   1,  0, 0.0f, TOOL_SHOVEL,  4.0f, 3, 131, 1 },
    { "Каменный меч",      1,  0, 0.0f, TOOL_SWORD,   1.0f, 5, 131, 1 },
    { "Уголь",             64, 0, 0.0f, TOOL_NONE,    1.0f, 1, 0   },
    { "Древесный уголь",   64, 0, 0.0f, TOOL_NONE,    1.0f, 1, 0   },
    { "Дверь",             64, 0, 0.0f, TOOL_NONE,    1.0f, 1, 0   },
    { "Жареная свинина",   64, 8, 12.8f, TOOL_NONE,   1.0f, 1, 0   },
    { "Гнилая плоть",      64, 4, 0.8f, TOOL_NONE,    1.0f, 1, 0   },
    { "Железный слиток",   64, 0, 0.0f, TOOL_NONE,    1.0f, 1, 0   },
    { "Железная кирка",    1,  0, 0.0f, TOOL_PICKAXE, 6.0f, 4, 250, 2 },
    { "Железный топор",    1,  0, 0.0f, TOOL_AXE,     6.0f, 5, 250, 2 },
    { "Железная лопата",   1,  0, 0.0f, TOOL_SHOVEL,  6.0f, 4, 250, 2 },
    { "Железный меч",      1,  0, 0.0f, TOOL_SWORD,   1.0f, 6, 250, 2 },
    { "Железный шлем",     1,  0, 0.0f, TOOL_NONE,    1.0f, 1, 165, 0, ARMOR_HEAD,  2 },
    { "Железный нагрудник", 1, 0, 0.0f, TOOL_NONE,    1.0f, 1, 240, 0, ARMOR_CHEST, 6 },
    { "Железные поножи",   1,  0, 0.0f, TOOL_NONE,    1.0f, 1, 225, 0, ARMOR_LEGS,  5 },
    { "Железные ботинки",  1,  0, 0.0f, TOOL_NONE,    1.0f, 1, 195, 0, ARMOR_FEET,  2 },
    { "Комок глины",       64, 0, 0.0f, TOOL_NONE,    1.0f, 1, 0   },
    { "Кирпич",            64, 0, 0.0f, TOOL_NONE,    1.0f, 1, 0   },
    { "Яйцо призыва свиньи", 64, 0, 0.0f, TOOL_NONE,  1.0f, 1, 0   },
    { "Яйцо призыва зомби", 64, 0, 0.0f, TOOL_NONE,   1.0f, 1, 0   },
    { "Кожа",              64, 0, 0.0f, TOOL_NONE,    1.0f, 1, 0   },
    { "Сырая говядина",    64, 3, 1.8f, TOOL_NONE,    1.0f, 1, 0   },
    { "Стейк",             64, 8, 12.8f, TOOL_NONE,   1.0f, 1, 0   },
    { "Кожаная шапка",     1,  0, 0.0f, TOOL_NONE,    1.0f, 1, 55,  0, ARMOR_HEAD,  1 },
    { "Кожаная куртка",    1,  0, 0.0f, TOOL_NONE,    1.0f, 1, 80,  0, ARMOR_CHEST, 3 },
    { "Кожаные штаны",     1,  0, 0.0f, TOOL_NONE,    1.0f, 1, 75,  0, ARMOR_LEGS,  2 },
    { "Кожаные ботинки",   1,  0, 0.0f, TOOL_NONE,    1.0f, 1, 65,  0, ARMOR_FEET,  1 },
    { "Яйцо призыва коровы", 64, 0, 0.0f, TOOL_NONE,  1.0f, 1, 0   },
};

inline bool item_is_block(uint16_t id) { return id > 0 && id < BLOCK_COUNT; }
inline bool item_is_item(uint16_t id) { return id >= ITEM_FIRST && id < ITEM_END; }
inline bool item_valid(uint16_t id) { return item_is_block(id) || item_is_item(id); }
inline const ItemInfo* item_info(uint16_t id) { return item_is_item(id) ? &ITEMS[id - ITEM_FIRST] : nullptr; }
inline const char* item_name(uint16_t id) {
    if (item_is_block(id)) return BLOCKS[id].name;
    if (item_is_item(id)) return ITEMS[id - ITEM_FIRST].name;
    return "";
}
inline int item_max_stack(uint16_t id) { return item_is_item(id) ? ITEMS[id - ITEM_FIRST].max_stack : 64; }
inline int item_texture(uint16_t id) { return TEX_COUNT + (id - ITEM_FIRST); }   // только для предметов
inline int item_durability(uint16_t id) { return item_is_item(id) ? ITEMS[id - ITEM_FIRST].durability : 0; }
inline bool item_is_tool(uint16_t id) { return item_is_item(id) && ITEMS[id - ITEM_FIRST].tool != TOOL_NONE; }
inline int item_armor_slot(uint16_t id) { return item_is_item(id) ? ITEMS[id - ITEM_FIRST].armor_slot : 0; }

#endif
