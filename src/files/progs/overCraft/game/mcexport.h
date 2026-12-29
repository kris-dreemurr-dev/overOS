#ifndef OVCRAFT_MCEXPORT_H
#define OVCRAFT_MCEXPORT_H
// =============================================================================
// mcexport.h — мир overCraft как сохранение Minecraft Java 1.12.2.
//
// Пишется папка мира, которую можно положить в .minecraft/saves/:
//   level.dat              — NBT в gzip: имя мира, игрок (место, взгляд,
//                            здоровье, голод, режим, инвентарь с бронёй), время
//   region/r.X.Z.mca       — Anvil: заголовок 8 КБ (где лежит каждый из 32x32
//                            чанков), чанки — NBT в zlib, по секторам 4 КБ
// Блоки 1.12 — числовые id с метаданными (двери, факелы на стенах, печи по
// сторонам, вода по уровням), печи с содержимым — TileEntities. Свет неба
// считается по столбцам, но чанки помечены LightPopulated = 0: Minecraft при
// загрузке пересчитает свет сам (и от факелов). Мобы не переносятся.
//
// Что попадает: все построенные сейчас чанки (вокруг игрока) и все чанки,
// где есть правки (поставленное, сломанное, вода). Остальное Minecraft
// сгенерирует своим генератором — там будет уже его рельеф.
//
// Сжатие — свой deflate (LZ77 + фиксированные коды Хаффмана): в системе нет
// zlib. Стенд проверяет его распаковкой через Python (mcverify.py).
// =============================================================================

#include <stdint.h>

class World;
class Player;
class Inventory;
class Furnaces;

namespace mcexport {

// Куда писать: игра — через ov_open/ov_write, стенд — через POSIX
struct Sink {
    bool (*write)(void* ctx, const char* path, const uint8_t* data, uint32_t n);
    void (*mkdir)(void* ctx, const char* path);
    void* ctx;
};

struct Result {
    int chunks = 0, regions = 0;
    uint32_t bytes = 0;
    bool ok = false;
};

// dir — папка мира (создаётся), name — LevelName в level.dat
Result run(const Sink& out, const char* dir, const char* name, World& w, const Player& p,
           const Inventory& inv, Furnaces& f, float day_t);

// Для проверок: блок overCraft -> id и данные Minecraft 1.12
void block_to_mc(uint8_t b, uint8_t* id, uint8_t* data);

// deflate/zlib для проверок (вернёт длину или 0, если cap мал)
uint32_t zlib_compress(const uint8_t* in, uint32_t n, uint8_t* out, uint32_t cap);

} // namespace mcexport

#endif
