// Проверка крафта и инструментов overCraft на основной машине (под ASan):
//   * каждый рецепт в каждом месте сетки 3x3 и зеркально, в 2x2 — где влезает;
//     лишний предмет или не тот материал — ничего;
//   * экран инвентаря и верстака мышью, через тот же код, что в игре: курсор
//     водится смещениями Input к центрам слотов, щелчки — кнопками. Бревно ->
//     доски -> палки и верстак в 2x2, кирка в 3x3, Shift по результату, возврат
//     сетки в инвентарь при закрытии;
//   * правила добычи (время, что выпадает) и износ инструмента до поломки.
// tools/ovcraft_bench/run.sh craft
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "game/inventory.h"
#include "game/crafting.h"
#include "game/tools.h"
#include "game/furnace.h"
#include "items.h"
#include "game/player.h"
uint64_t bench_tsc_per_ms = 1000000;   // заглушка ovos.h стенда

static int s_fail, s_ok;
static void check(bool ok, const char* what) {
    if (ok) s_ok++;
    else { s_fail++; printf("НЕ ТО: %s\n", what); }
}

static const int W = 1024, H = 640;
static Inventory g_inv;
static InventoryScreen g_scr;
static Input g_in;

// Подвести курсор к слоту и щёлкнуть кнопкой b (0 — левая, 1 — правая)
static void click(int code, int b = 0, bool shift = false) {
    int x, y;
    if (!g_scr.slot_center(code, W, H, false, &x, &y)) { printf("нет слота %d\n", code); s_fail++; return; }
    Stack out;
    g_in.dx_ = x - g_scr.mouse_x();
    g_in.dy_ = y - g_scr.mouse_y();
    g_in.down_[key::SHIFT] = shift;
    g_in.prev_ = 0;
    g_in.buttons_ = 1 << b;
    g_scr.update(g_in, g_inv, false, W, H, out);
    check(out.empty(), "щелчок по слоту ничего не выбрасывает");
    g_in.dx_ = g_in.dy_ = 0;
    g_in.prev_ = g_in.buttons_;
    g_in.buttons_ = 0;
    g_scr.update(g_in, g_inv, false, W, H, out);
    g_in.down_[key::SHIFT] = false;
}

static int count_of(uint16_t id) {
    int n = 0;
    for (int i = 0; i < Inventory::SIZE; i++) if (g_inv.slots[i].id == id) n += g_inv.slots[i].count;
    return n;
}
static int slot_of(uint16_t id) {
    for (int i = 0; i < Inventory::SIZE; i++) if (!g_inv.slots[i].empty() && g_inv.slots[i].id == id) return i;
    return -1;
}

// ---------------------------------------------------------------- рецепты
static void test_recipes() {
    struct Case { const char* rows[3]; uint16_t x; uint16_t out; int count; };
    const uint16_t P = PLANKS, S = STICK, C = COBBLE, L = LOG;
    const Case cases[] = {
        { { "L", 0, 0 }, 0, PLANKS, 4 },
        { { "P", "P", 0 }, 0, STICK, 4 },
        { { "PP", "PP", 0 }, 0, CRAFTING_TABLE, 1 },
        { { "XXX", ".S.", ".S." }, P, WOOD_PICKAXE, 1 },
        { { "XX", "XS", ".S" }, P, WOOD_AXE, 1 },
        { { "XX", "SX", "S." }, P, WOOD_AXE, 1 },          // зеркально
        { { "X", "S", "S" }, P, WOOD_SHOVEL, 1 },
        { { "X", "X", "S" }, P, WOOD_SWORD, 1 },
        { { "XXX", ".S.", ".S." }, C, STONE_PICKAXE, 1 },
        { { "XX", "XS", ".S" }, C, STONE_AXE, 1 },
        { { "X", "S", "S" }, C, STONE_SHOVEL, 1 },
        { { "X", "X", "S" }, C, STONE_SWORD, 1 },
    };
    for (const Case& c : cases) {
        int h = 0;
        while (h < 3 && c.rows[h]) h++;
        const int w = (int)strlen(c.rows[0]);
        for (int n = 2; n <= 3; n++)
            for (int oy = 0; oy + h <= n; oy++)
                for (int ox = 0; ox + w <= n; ox++) {
                    uint16_t g[9] = {};
                    for (int y = 0; y < h; y++)
                        for (int x = 0; x < w; x++) {
                            char ch = c.rows[y][x];
                            g[(oy + y) * n + ox + x] = ch == 'L' ? L : ch == 'P' ? P : ch == 'S' ? S : ch == 'X' ? c.x : 0;
                        }
                    craft::Result r = craft::match(g, n);
                    char what[96];
                    snprintf(what, sizeof what, "рецепт -> %s в %dx%d со сдвигом %d,%d", item_name(c.out), n, n, ox, oy);
                    check(r.id == c.out && r.count == c.count, what);
                    // Лишний предмет в свободной клетке — уже не рецепт
                    for (int k = 0; k < n * n; k++)
                        if (!g[k]) {
                            g[k] = DIRT;
                            check(craft::match(g, n).id == 0, "лишний предмет ломает рецепт");
                            g[k] = 0;
                            break;
                        }
                }
    }
    // Не тот материал и пустая сетка
    uint16_t g[9] = { DIRT, DIRT, DIRT, 0, STICK, 0, 0, STICK, 0 };
    check(craft::match(g, 3).id == 0, "кирка из земли не крафтится");
    uint16_t e[9] = {};
    check(craft::match(e, 3).id == 0, "пустая сетка — ничего");
    uint16_t mix[9] = { PLANKS, COBBLE, PLANKS, 0, STICK, 0, 0, STICK, 0 };
    check(craft::match(mix, 3).id == 0, "смешанные материалы — ничего");
}

// ---------------------------------------------------------------- экран мышью
static void test_screen() {
    g_inv.clear();
    g_inv.add(LOG, 3);
    g_scr.show(W, H);                                     // инвентарь, сетка 2x2
    int x, y;
    check(g_scr.slot_center(InventoryScreen::GRID0 + 3, W, H, false, &x, &y), "в инвентаре 4 клетки сетки");
    check(!g_scr.slot_center(InventoryScreen::GRID0 + 4, W, H, false, &x, &y), "пятой клетки в 2x2 нет");
    // Бревно в сетку -> 4 доски, забрать в курсор
    check(slot_of(LOG) == 0, "брёвна — в первом слоте панели");
    click(0);
    check(g_scr.cursor.id == LOG && g_scr.cursor.count == 3, "взяли 3 бревна в курсор");
    click(InventoryScreen::GRID0 + 0, 1);                 // ПКМ — одно бревно в клетку
    check(g_scr.grid[0].id == LOG && g_scr.grid[0].count == 1 && g_scr.cursor.count == 2, "ПКМ кладёт одно");
    check(g_scr.result().id == PLANKS && g_scr.result().count == 4, "результат — 4 доски");
    click(InventoryScreen::RESULT);
    check(g_scr.cursor.id == LOG && g_scr.cursor.count == 2, "с брёвнами в курсоре результат не берётся");
    click(0);                                              // брёвна обратно в первый слот
    check(g_scr.cursor.empty() && g_inv.slots[0].id == LOG && g_inv.slots[0].count == 2, "брёвна вернулись");
    click(InventoryScreen::RESULT);
    check(g_scr.cursor.id == PLANKS && g_scr.cursor.count == 4, "забрали 4 доски");
    check(g_scr.grid[0].empty() && g_scr.result().empty(), "бревно ушло, результата больше нет");
    // Доски 2x2 -> верстак
    for (int k = 0; k < 4; k++) click(InventoryScreen::GRID0 + k, 1);
    check(g_scr.cursor.empty() && g_scr.result().id == CRAFTING_TABLE, "2x2 досок — верстак");
    click(InventoryScreen::RESULT, 0, true);              // Shift — сразу в инвентарь
    check(count_of(CRAFTING_TABLE) == 1, "верстак в инвентаре");
    for (int k = 0; k < 4; k++) check(g_scr.grid[k].empty(), "доски потрачены");
    // Ещё бревно -> доски -> палки (две доски столбиком), Shift по результату
    click(slot_of(LOG), 1);                               // одно бревно (половина от 2 — одно)
    click(InventoryScreen::GRID0 + 1);
    check(g_scr.result().id == PLANKS, "бревно в правой клетке — тоже доски");
    click(InventoryScreen::RESULT, 0, true);
    check(count_of(PLANKS) == 4, "4 доски в инвентаре");
    click(slot_of(PLANKS));                               // все 4 доски в курсор
    click(InventoryScreen::GRID0 + 0, 1);
    click(InventoryScreen::GRID0 + 2, 1);
    check(g_scr.result().id == STICK && g_scr.result().count == 4, "доска над доской — 4 палки");
    click(InventoryScreen::RESULT, 0, true);
    check(count_of(STICK) == 4, "палки в инвентаре");
    // Закрыть с вещами в сетке и в курсоре: всё вернётся
    click(InventoryScreen::GRID0 + 3, 1);
    Stack out[InventoryScreen::MAX_OUT];
    int nout = g_scr.hide(g_inv, out);
    check(nout == 0, "всё вернулось в инвентарь");
    check(count_of(PLANKS) == 2 && count_of(LOG) == 1, "доски и бревно на месте");

    // Верстак: 3x3, деревянная кирка
    g_inv.add(PLANKS, 1);                                  // 3 доски
    g_scr.show(W, H, InventoryScreen::TABLE);
    check(g_scr.slot_center(InventoryScreen::GRID0 + 8, W, H, false, &x, &y), "у верстака 9 клеток");
    click(slot_of(PLANKS));
    for (int k = 0; k < 3; k++) click(InventoryScreen::GRID0 + k, 1);
    click(slot_of(STICK));
    click(InventoryScreen::GRID0 + 4, 1);
    click(InventoryScreen::GRID0 + 7, 1);
    check(g_scr.result().id == WOOD_PICKAXE, "в 3x3 — деревянная кирка");
    // Курсор держит палки — результат не взять; положить палки в пустой слот
    check(g_scr.cursor.id == STICK && g_scr.cursor.count == 2, "в курсоре 2 палки");
    click(InventoryScreen::RESULT);
    check(g_scr.cursor.id == STICK, "с палками в курсоре кирку не взять");
    click(20);
    check(g_scr.cursor.empty(), "палки положены");
    click(InventoryScreen::RESULT);
    check(g_scr.cursor.id == WOOD_PICKAXE && g_scr.cursor.count == 1 && g_scr.cursor.wear == 0, "кирка в курсоре");
    click(21);                                             // в пустой слот рюкзака
    check(g_scr.cursor.empty() && g_inv.slots[21].id == WOOD_PICKAXE, "кирка в слоте 21");
    nout = g_scr.hide(g_inv, out);
    check(nout == 0 && count_of(WOOD_PICKAXE) == 1, "кирка в инвентаре после закрытия");

    // Инструменты не складываются, а щелчок кирка-по-кирке меняет их местами
    g_inv.add(WOOD_PICKAXE, 1, 30);
    int a = -1, b = -1;
    for (int i = 0; i < Inventory::SIZE; i++)
        if (g_inv.slots[i].id == WOOD_PICKAXE) { if (a < 0) a = i; else b = i; }
    check(a >= 0 && b >= 0 && g_inv.slots[a].count == 1 && g_inv.slots[b].count == 1, "две кирки в разных слотах");
    if (a >= 0 && b >= 0) {
        g_scr.show(W, H);
        click(a);
        uint16_t wa = g_scr.cursor.wear;
        click(b);
        check(g_scr.cursor.id == WOOD_PICKAXE && g_scr.cursor.wear != wa, "кирка по кирке — поменялись (износ другой)");
        g_scr.hide(g_inv, out);
    }
}

// ---------------------------------------------------------------- экран печи
static void test_furnace_screen() {
    Furnace f;
    f.used = true;
    g_inv.clear();
    g_inv.add(SAND, 10);
    g_inv.add(COAL, 3);
    g_inv.add(LOG, 2);
    g_scr.show(W, H, InventoryScreen::FURNACE);
    g_scr.set_furnace(&f);
    click(slot_of(SAND), 0, true);                        // Shift — песок во вход
    check(f.in.id == SAND && f.in.count == 10, "Shift: песок — во вход печи");
    click(slot_of(COAL), 0, true);                        // Shift — уголь в топливо
    check(f.fuel.id == COAL && f.fuel.count == 3, "Shift: уголь — в топливо");
    click(slot_of(LOG));                                  // бревно в курсор
    click(InventoryScreen::FUR_FUEL);                     // в занятое топливо — поменяются местами
    check(f.fuel.id == LOG && g_scr.cursor.id == COAL, "щелчок по топливу меняет предметы местами");
    click(InventoryScreen::FUR_FUEL);
    check(f.fuel.id == COAL && g_scr.cursor.id == LOG, "и обратно");
    click(9);
    f.out.id = GLASS; f.out.count = 5;
    click(InventoryScreen::FUR_OUT);
    check(g_scr.cursor.id == GLASS && g_scr.cursor.count == 5 && f.out.empty(), "результат печи — в курсор");
    click(0);
    f.out.id = GLASS; f.out.count = 2;
    click(InventoryScreen::FUR_OUT, 0, true);
    check(count_of(GLASS) == 7 && f.out.empty(), "Shift по результату — в инвентарь");
    Stack out[InventoryScreen::MAX_OUT];
    check(g_scr.hide(g_inv, out) == 0 && f.in.count == 10, "закрыли — содержимое осталось в печи");
    check(smelt::result(PORKCHOP) == COOKED_PORKCHOP && smelt::result(LOG) == CHARCOAL && smelt::result(SAND) == GLASS &&
          smelt::fuel_time(COAL) == 80.0f && smelt::fuel_time(DIRT) == 0.0f, "таблицы плавки и топлива");
}

// ---------------------------------------------------------------- добыча и износ
static bool near(float a, float b) { return a > b - 1e-3f && a < b + 1e-3f; }
static void test_tools() {
    check(near(tools::break_time(STONE, 0), 7.5f) && !tools::harvests(STONE, 0), "камень рукой: 7.5 с, ничего не выпадает");
    check(near(tools::break_time(STONE, WOOD_PICKAXE), 1.125f) && tools::harvests(STONE, WOOD_PICKAXE), "камень деревянной киркой: 1.125 с");
    check(near(tools::break_time(STONE, STONE_PICKAXE), 0.5625f), "камень каменной киркой: 0.56 с");
    check(near(tools::break_time(COBBLE, 0), 10.0f) && !tools::harvests(COBBLE, WOOD_AXE), "булыжник топором не добыть");
    check(near(tools::break_time(LOG, 0), 3.0f) && near(tools::break_time(LOG, WOOD_AXE), 1.5f) &&
          near(tools::break_time(LOG, STONE_AXE), 0.75f), "бревно: рукой 3 с, топором 1.5 / 0.75");
    check(near(tools::break_time(DIRT, 0), 0.75f) && near(tools::break_time(DIRT, WOOD_SHOVEL), 0.375f), "земля: лопата вдвое быстрее");
    check(near(tools::break_time(DIRT, WOOD_PICKAXE), 0.75f), "кирка землю быстрее не копает");
    check(tools::break_time(BEDROCK, STONE_PICKAXE) < 0, "коренная порода не ломается");
    check(tools::harvests(LOG, 0) && tools::harvests(CRAFTING_TABLE, 0), "дерево и верстак добываются рукой");
    check(tools::attack_damage(0) == cfg::HAND_DAMAGE && tools::attack_damage(WOOD_SWORD) == 4 &&
          tools::attack_damage(STONE_SWORD) == 5 && tools::attack_damage(PORKCHOP) == cfg::HAND_DAMAGE, "урон: кулак, мечи, свинина");
    // Износ: 59 блоков деревянной киркой — на последнем ломается
    g_inv.clear();
    g_inv.selected = 0;
    g_inv.slots[0].id = WOOD_PICKAXE; g_inv.slots[0].count = 1; g_inv.slots[0].wear = 0;
    int broke_at = -1;
    for (int i = 1; i <= 100 && broke_at < 0; i++)
        if (g_inv.wear_held(tools::wear_block(WOOD_PICKAXE))) broke_at = i;
    check(broke_at == 59 && g_inv.held().empty(), "деревянная кирка — 59 блоков");
    g_inv.slots[0].id = STONE_SWORD; g_inv.slots[0].count = 1; g_inv.slots[0].wear = 0;
    broke_at = -1;
    for (int i = 1; i <= 300 && broke_at < 0; i++)
        if (g_inv.wear_held(tools::wear_hit(STONE_SWORD))) broke_at = i;
    check(broke_at == 131, "каменный меч — 131 удар");
    g_inv.slots[0].id = DIRT; g_inv.slots[0].count = 5;
    check(!g_inv.wear_held(1) && g_inv.slots[0].count == 5, "земля не изнашивается");
}

// ---------------------------------------------------------------- железо, броня, глина
static void test_iron() {
    // Уровень кирки: железная руда — каменной и лучше
    check(!tools::harvests(IRON_ORE, WOOD_PICKAXE) && near(tools::break_time(IRON_ORE, WOOD_PICKAXE), 7.5f),
          "железная руда деревянной киркой: 7.5 с впустую");
    check(tools::harvests(IRON_ORE, STONE_PICKAXE) && near(tools::break_time(IRON_ORE, STONE_PICKAXE), 1.125f),
          "железная руда каменной киркой: 1.125 с");
    check(tools::harvests(IRON_ORE, IRON_PICKAXE) && near(tools::break_time(IRON_ORE, IRON_PICKAXE), 0.75f),
          "железной киркой: 0.75 с");
    check(tools::harvests(COAL_ORE, WOOD_PICKAXE), "угольная руда — и деревянной");
    check(tools::attack_damage(IRON_SWORD) == 6 && item_durability(IRON_PICKAXE) == 250, "железный меч 6, прочность 250");
    check(block_info(CLAY).drop == CLAY_BALL && block_info(CLAY).drop_count == 4 && tools::harvests(CLAY, 0), "глина — 4 комка, рукой");
    check(smelt::result(IRON_ORE) == IRON_INGOT && smelt::result(CLAY_BALL) == BRICK_ITEM, "плавка: руда — слиток, глина — кирпич");
    // Рецепты брони и кирпичей
    const uint16_t I = IRON_INGOT, B = BRICK_ITEM, K = CLAY_BALL;
    uint16_t helm[9] = { I, I, I, I, 0, I, 0, 0, 0 };
    uint16_t helm_low[9] = { 0, 0, 0, I, I, I, I, 0, I };
    uint16_t chest[9] = { I, 0, I, I, I, I, I, I, I };
    uint16_t legs[9] = { I, I, I, I, 0, I, I, 0, I };
    uint16_t boots[9] = { 0, 0, 0, I, 0, I, I, 0, I };
    uint16_t bricks[4] = { B, B, B, B }, clay[4] = { K, K, K, K };
    check(craft::match(helm, 3).id == IRON_HELMET && craft::match(helm_low, 3).id == IRON_HELMET, "шлем (и ниже в сетке)");
    check(craft::match(chest, 3).id == IRON_CHESTPLATE && craft::match(legs, 3).id == IRON_LEGGINGS &&
          craft::match(boots, 3).id == IRON_BOOTS, "нагрудник, поножи, ботинки");
    check(craft::match(bricks, 2).id == BRICK && craft::match(clay, 2).id == CLAY, "2x2 кирпичей — блок, 2x2 глины — блок");
    const uint16_t Lt = LEATHER;
    uint16_t lhelm[9] = { Lt, Lt, Lt, Lt, 0, Lt, 0, 0, 0 }, lboots[4] = { Lt, 0, Lt, 0 };
    uint16_t lboots2[4] = { Lt, 0, Lt, 0 };
    (void)lboots2;
    uint16_t lb3[9] = { Lt, 0, Lt, Lt, 0, Lt, 0, 0, 0 };
    check(craft::match(lhelm, 3).id == LEATHER_HELMET && craft::match(lb3, 3).id == LEATHER_BOOTS, "кожаные шапка и ботинки");
    check(craft::match(lboots, 2).id == 0, "X.X в одну строку — не ботинки");
    check(smelt::result(BEEF) == COOKED_BEEF, "говядина жарится в стейк");
    uint16_t pick[9] = { I, I, I, 0, STICK, 0, 0, STICK, 0 };
    check(craft::match(pick, 3).id == IRON_PICKAXE, "железная кирка");
    // Слоты брони в экране: чужое не ложится, Shift надевает, очки складываются
    g_inv.clear();
    g_inv.add(IRON_HELMET, 1);
    g_inv.add(IRON_CHESTPLATE, 1);
    g_inv.add(DIRT, 5);
    g_scr.show(W, H, InventoryScreen::INVENTORY);
    int x, y;
    check(g_scr.slot_center(InventoryScreen::ARMOR0 + 3, W, H, false, &x, &y), "в инвентаре 4 слота брони");
    click(slot_of(DIRT));
    click(InventoryScreen::ARMOR0);
    check(g_inv.armor[0].empty() && g_scr.cursor.id == DIRT, "земля в шлем не надевается");
    click(slot_of(DIRT) >= 0 ? slot_of(DIRT) : 20);
    click(slot_of(IRON_HELMET));
    click(InventoryScreen::ARMOR0 + 1);
    check(g_inv.armor[1].empty() && g_scr.cursor.id == IRON_HELMET, "шлем не в слот нагрудника");
    click(InventoryScreen::ARMOR0);
    check(g_inv.armor[0].id == IRON_HELMET && g_scr.cursor.empty(), "шлем надет");
    click(slot_of(IRON_CHESTPLATE), 0, true);
    check(g_inv.armor[1].id == IRON_CHESTPLATE && count_of(IRON_CHESTPLATE) == 0, "Shift — нагрудник надет");
    check(g_inv.armor_points() == 8, "броня 2 + 6");
    click(InventoryScreen::ARMOR0, 0, true);
    check(g_inv.armor[0].empty() && count_of(IRON_HELMET) == 1, "Shift по шлему — снят в инвентарь");
    Stack out[InventoryScreen::MAX_OUT];
    g_scr.hide(g_inv, out);
    // Урон с бронёй (Minecraft): без брони зомби снимает 3; полная железная
    // (15) оставляет 1.38 — целое 1, остаток копится; 20 очков — 0.78, удар
    // засчитан, здоровье то же. Каждый удар изнашивает броню на 1
    Player a, b, c;
    a.attacked(3);
    b.armor = 15; b.attacked(3);
    c.armor = 20; bool hit = c.attacked(3);
    check(a.health == 17 && b.health == 19 && b.armor_wear == 1, "броня 15: удар 3 снимает 1");
    check(hit && c.health == 20 && c.hurt_time > 0.0f, "броня 20: удар засчитан, здоровье то же");
    g_inv.clear();
    g_inv.armor[3].id = IRON_BOOTS; g_inv.armor[3].count = 1;
    int broke = 0, at = -1;
    for (int i = 1; i <= 300 && at < 0; i++) if ((broke = g_inv.wear_armor(1)) != 0) at = i;
    check(at == 195 && g_inv.armor[3].empty(), "железные ботинки — 195 ударов");
}

int main() {
    test_recipes();
    test_screen();
    test_furnace_screen();
    test_tools();
    test_iron();
    printf("крафт и инструменты: верно %d, не то %d\n", s_ok, s_fail);
    return s_fail != 0;
}
