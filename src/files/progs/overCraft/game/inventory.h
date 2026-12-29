#ifndef OVCRAFT_INVENTORY_H
#define OVCRAFT_INVENTORY_H
// =============================================================================
// inventory.h — инвентарь игрока и его экран (E), он же экран верстака.
//
// 36 слотов: 0..8 — панель внизу экрана, 9..35 — рюкзак. Предметы
// складываются в стопки до item_max_stack; инструменты — по одному и с
// износом (Stack::wear). Экран работает как в Minecraft:
//   ЛКМ        — взять стопку / положить / поменять местами
//   ПКМ        — взять половину / положить по одному
//   Shift+ЛКМ  — перебросить между панелью и рюкзаком (из сетки — в инвентарь)
// Сверху — сетка крафта: 2x2 в инвентаре, 3x3 у верстака (ПКМ по нему); в
// инвентаре слева от неё — четыре слота брони (только своя вещь в свой слот).
// Щелчок по результату забирает его (по одному из каждой клетки сетки),
// Shift+щелчок — крафтит сколько получится прямо в инвентарь. Закрыл экран —
// всё из сетки и у курсора возвращается в инвентарь (не влезло — на землю).
// В творческом режиме вместо рюкзака — палитра всех блоков и предметов:
// щелчок даёт полную стопку, щелчок с предметом в руке его выбрасывает.
//
// Пока экран открыт, мышь отпущена и курсор — рабочего стола, как в
// Minecraft (pointer()); правая кнопка приходит событием WP_MOUSE_BTN.
// =============================================================================

#include <stdint.h>
#include "game/input.h"
#include "libui/ui.h"

struct Furnace;

struct Stack {
    uint16_t id = 0;
    uint16_t wear = 0;                              // износ инструмента (из item_durability)
    int count = 0;
    bool empty() const { return id == 0 || count <= 0; }
    void clear() { id = 0; count = 0; wear = 0; }
};

class Inventory {
public:
    static const int SIZE = 36;
    static const int BAR = 9;
    Stack slots[SIZE];
    Stack armor[4];                                 // надетая броня: шлем, нагрудник, поножи, ботинки
    int selected = 0;

    int add(uint16_t id, int count, uint16_t wear = 0);   // сколько не влезло
    int room(uint16_t id) const;                    // сколько таких ещё влезет
    Stack& held() { return slots[selected]; }
    const Stack& held() const { return slots[selected]; }
    void take_held(int n);                          // потратить из руки (поставили, съели)
    // Износ того, что в руке: 1 — инструмент сломался (и пропал)
    bool wear_held(int n);
    void clear() { for (int i = 0; i < SIZE; i++) slots[i].clear(); for (int i = 0; i < 4; i++) armor[i].clear(); }
    int armor_points() const;                       // сумма очков надетой брони (0..20)
    // Удар по игроку изнашивает каждую надетую вещь на n; вернёт, сколько сломалось
    int wear_armor(int n);
    // Надеть stack, если его слот брони пуст (ПКМ с бронёй в руке, Shift в экране)
    bool equip(Stack& s);
    void fill_creative();                           // панель — как HOTBAR из blocks.h
};

class InventoryScreen {
public:
    enum Mode { INVENTORY, TABLE, FURNACE };
    static const int MAX_OUT = 11;                  // курсор + 9 клеток сетки + запас
    // Коды слотов (hit/slot_center): 0..35 — инвентарь, 100+k — палитра,
    // 200+k — клетка сетки крафта, 300 — результат
    static const int GRID0 = 200, RESULT = 300;
    static const int FUR_IN = 400, FUR_FUEL = 401, FUR_OUT = 402;   // слоты печи
    static const int ARMOR0 = 500;                  // 500..503 — броня (шлем .. ботинки)

    bool open = false;
    Mode mode = INVENTORY;
    Stack cursor;                                   // что «в руке» у курсора
    Stack grid[9];                                  // сетка крафта построчно (2x2 — первые 4)

    void show(int W, int H, Mode m = INVENTORY);
    void set_furnace(Furnace* f) { fur_ = f; }      // для экрана печи (FURNACE)
    // Кто рисует игрока в инвентаре (рамка x, y, ww, hh; курсор mx, my — он
    // смотрит на курсор, как в Minecraft); без этого рамка пустая
    typedef void (*PreviewFn)(void* ctx, ui_win_t* w, int x, int y, int ww, int hh, int mx, int my, int scale);
    void set_preview(PreviewFn fn, void* ctx) { preview_ = fn; preview_ctx_ = ctx; }
    Furnace* furnace() const { return fur_; }
    // Закрыть: курсор и сетка — обратно в инвентарь; что не влезло — в out
    // (до MAX_OUT стопок), вернёт их число
    int hide(Inventory& inv, Stack* out);
    // Кадр экрана: out — что выбросили за край окна (иначе пусто)
    void update(const Input& in, Inventory& inv, bool creative, int W, int H, Stack& out);
    void draw(ui_win_t* w, const Inventory& inv, bool creative) const;
    const Stack& result() const { return result_; }
    // Центр слота с кодом code на экране W x H (для проверок на стенде)
    bool slot_center(int code, int W, int H, bool creative, int* x, int* y) const;
    int mouse_x() const { return mx_; }
    // Курсор рабочего стола: мышь отпущена, положение — от композитора
    // (как в Minecraft). Без вызова — курсор свой, по смещениям захваченной мыши
    void pointer(int x, int y) { mx_ = x; my_ = y; absolute_ = true; }
    int mouse_y() const { return my_; }

private:
    struct Layout {
        int s, slot, x0, y0, w, h;
        int grid_y, bar_y;                          // верх рюкзака/палитры и панели
        int rows;                                   // строк рюкзака/палитры
        int n;                                      // сетка крафта n x n (0 — нет)
        int cx, cy;                                 // её левый верхний угол
        int ax, ay;                                 // стрелка
        int rx, ry, rs;                             // слот результата и его сторона
        bool palette;
        int fx, fin_y, ffuel_y;                     // печь: колонка входа и топлива
        bool armor;                                 // слоты брони (инвентарь в выживании)
        int arx, ary;                               // их колонка
    };
    Layout layout(int W, int H, bool creative) const;
    int hit(const Layout& L) const;
    void click_slot(Stack& s, bool right);
    void shift_move(Inventory& inv, int from);
    void take_result(Inventory& inv, bool shift);
    void craft_once();                              // по одному из каждой непустой клетки
    void refresh();                                 // пересчитать результат
    int grid_n() const { return mode == TABLE ? 3 : 2; }

    Stack result_;
    int mx_ = 0, my_ = 0;
    int hover_ = -1;
    bool absolute_ = false;
    Furnace* fur_ = nullptr;
    PreviewFn preview_ = nullptr;
    void* preview_ctx_ = nullptr;
};

namespace gui {
// Масштаб интерфейса, как «GUI scale» в Minecraft: 2 на небольшом окне, 3 на большом
int scale(int W, int H);
// Предметы палитры творческого режима
int palette_count();
uint16_t palette_item(int i);
}

#endif
