#ifndef OVCRAFT_FURNACE_H
#define OVCRAFT_FURNACE_H
// =============================================================================
// furnace.h — печи: что в них плавится, чем топятся и сами плавки.
//
// Как в Minecraft: три слота — что плавить, топливо и результат. Пока горит
// топливо, предмет готовится COOK_TIME секунд; кончился огонь — берётся
// следующее топливо, если есть что плавить и результат влезает. Горящая печь
// в мире — другой блок (FURNACE_LIT, светит). Печи работают, даже когда их
// экран закрыт. Состояние — по координатам блока, в таблице на MAX печей.
// =============================================================================

#include "game/inventory.h"

class World;

namespace smelt {
const float COOK_TIME = 10.0f;
uint16_t result(uint16_t id);          // во что переплавится (0 — не плавится)
float fuel_time(uint16_t id);          // сколько секунд горит (0 — не топливо)
}

struct Furnace {
    bool used = false;
    int x = 0, y = 0, z = 0;
    Stack in, fuel, out;
    float burn = 0.0f, burn_max = 0.0f;   // сколько осталось гореть текущему топливу
    float cook = 0.0f;                    // готовность текущего предмета, секунды
};

class Furnaces {
public:
    static const int MAX = 64;
    Furnace* at(int x, int y, int z);
    Furnace* open(int x, int y, int z);              // найти или завести (нет места — nullptr)
    // Печь сломали: содержимое — в out[0..3), вернёт сколько стопок
    int remove(int x, int y, int z, Stack out[3]);
    void update(float dt, World& w);
    int count() const;
    Furnace& slot(int i) { return f_[i]; }           // для сохранения: i < MAX, used — занят

private:
    Furnace f_[MAX];
};

#endif
