#ifndef OVCRAFT_SAVE_H
#define OVCRAFT_SAVE_H
// =============================================================================
// save.h — сохранение мира (~/.overcraft/world.sav).
//
// Мир — это сид плюс правки (World::edits): всё, что сломано, поставлено и
// куда утекла вода. Их и пишем, а не чанки: генератор по сиду построит
// остальное так же. Плюс игрок (место, взгляд, здоровье, голод, режим),
// инвентарь с бронёй и износом, печи с содержимым и время суток. Мобы и
// выпавшие предметы не сохраняются.
//
// Формат — байты по порядку (little-endian), в начале «OVCW» и версия.
// pack/unpack работают с памятью, файл пишет игра (main.cpp) одним write —
// запись с нуля у нас заменяет файл целиком. Сид другой (поменяли
// cfg::SEED) — правки не применяются: они про другой мир.
// =============================================================================

#include <stdint.h>

class World;
class Player;
class Inventory;
class Furnaces;

namespace save {

const uint32_t VERSION = 2;          // 2: мир 256 в высоту (правки версии 1 — про мир 96, не грузятся)

// Сколько байт займёт (верхняя оценка — под буфер)
uint32_t size_bound(const World& w);
// Записать в buf (cap байт); вернёт длину или 0, если не влезло
uint32_t pack(uint8_t* buf, uint32_t cap, const World& w, const Player& p, const Inventory& inv,
              Furnaces& f, float day_t);
// Прочитать; false — не наш файл, другая версия или обрезан (тогда ничего не тронуто)
bool unpack(const uint8_t* buf, uint32_t n, World& w, Player& p, Inventory& inv, Furnaces& f, float* day_t);

} // namespace save

#endif
