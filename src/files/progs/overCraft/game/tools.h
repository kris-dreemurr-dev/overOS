#ifndef OVCRAFT_TOOLS_H
#define OVCRAFT_TOOLS_H
// =============================================================================
// tools.h — правила добычи и боя (как в Minecraft), общие для игры и стенда.
//
// Ломать блок: если инструмент подходит (кирка — камень, топор — дерево,
// лопата — земля и песок), скорость — его (2 дерево, 4 камень), иначе 1.
// Блок «добывается», если инструмент ему не нужен или подходит; тогда время =
// твёрдость * 1.5 / скорость, иначе твёрдость * 5 и ничего не выпадает:
// камень рукой — 7.5 с впустую, деревянной киркой — 1.1 с с булыжником;
// железная руда деревянной киркой — 7.5 с впустую, каменной — 1.1 с.
// Износ: сломанный блок — 1 прочности (меч — 2), удар по мобу — 1 (меч), 2
// (остальные инструменты). Прочность кончилась — инструмент ломается.
// =============================================================================

#include "items.h"
#include "config.h"

namespace tools {

inline bool right_tool(uint8_t block, uint16_t held) {
    const ItemInfo* ii = item_info(held);
    const BlockInfo& bi = block_info(block);
    return ii && ii->tool != TOOL_NONE && ii->tool == bi.tool;
}

// Выпадет ли что-нибудь с блока, если сломать его тем, что в руке
// (железная руда — только каменной киркой и лучше: уровень инструмента)
inline bool harvests(uint8_t block, uint16_t held) {
    const BlockInfo& bi = block_info(block);
    return !bi.needs_tool || (right_tool(block, held) && item_info(held)->tier >= bi.tier);
}

// Сколько секунд ломать в выживании; < 0 — не ломается, 0 — сразу
inline float break_time(uint8_t block, uint16_t held) {
    const BlockInfo& bi = block_info(block);
    if (bi.hardness < 0.0f) return -1.0f;
    if (bi.hardness == 0.0f) return 0.0f;
    float speed = 1.0f;
    if (right_tool(block, held)) speed = item_info(held)->speed;
    else if (block == LEAVES && item_info(held) && item_info(held)->tool == TOOL_SWORD) speed = 1.5f;
    return bi.hardness * (harvests(block, held) ? 1.5f : 5.0f) / speed;
}

inline int attack_damage(uint16_t held) {
    const ItemInfo* ii = item_info(held);
    return ii && ii->tool != TOOL_NONE ? ii->damage : cfg::HAND_DAMAGE;
}

// Износ инструмента в руке: за сломанный блок и за удар по мобу
inline int wear_block(uint16_t held) {
    const ItemInfo* ii = item_info(held);
    if (!ii || ii->tool == TOOL_NONE) return 0;
    return ii->tool == TOOL_SWORD ? 2 : 1;
}
inline int wear_hit(uint16_t held) {
    const ItemInfo* ii = item_info(held);
    if (!ii || ii->tool == TOOL_NONE) return 0;
    return ii->tool == TOOL_SWORD ? 1 : 2;
}

} // namespace tools

#endif
