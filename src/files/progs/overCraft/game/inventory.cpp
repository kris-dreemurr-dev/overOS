// =============================================================================
// inventory.cpp — инвентарь и его экран (см. inventory.h).
// =============================================================================

#include "inventory.h"
#include "items.h"
#include "game/icons.h"
#include "game/crafting.h"
#include "game/furnace.h"
#include "libui/libui_ll.h"

// --------------------------------------------------------------- инвентарь
int Inventory::add(uint16_t id, int count, uint16_t wear) {
    if (!item_valid(id)) return count;
    const int max = item_max_stack(id);
    // Сначала доложить в начатые стопки, потом — в пустые слоты (панель первой).
    // Инструменты (стопка из одного) не складываются — и износ у каждого свой
    for (int pass = 0; pass < 2 && count > 0; pass++)
        for (int i = 0; i < SIZE && count > 0; i++) {
            Stack& s = slots[i];
            if (pass == 0 ? (s.empty() || s.id != id) : !s.empty()) continue;
            if (pass == 1) { s.id = id; s.count = 0; s.wear = wear; }
            int room = max - s.count;
            int put = count < room ? count : room;
            s.count += put;
            count -= put;
        }
    return count;
}

int Inventory::room(uint16_t id) const {
    if (!item_valid(id)) return 0;
    const int max = item_max_stack(id);
    int n = 0;
    for (int i = 0; i < SIZE; i++) {
        const Stack& s = slots[i];
        if (s.empty()) n += max;
        else if (s.id == id) n += max - s.count;
    }
    return n;
}

bool Inventory::wear_held(int n) {
    Stack& s = held();
    const int dur = item_durability(s.id);
    if (s.empty() || dur <= 0 || n <= 0) return false;
    const int w = s.wear + n;
    if (w >= dur) { s.clear(); return true; }
    s.wear = (uint16_t)w;
    return false;
}

int Inventory::armor_points() const {
    int a = 0;
    for (int i = 0; i < 4; i++)
        if (!armor[i].empty()) { const ItemInfo* ii = item_info(armor[i].id); if (ii) a += ii->armor; }
    return a;
}

int Inventory::wear_armor(int n) {
    int broke = 0;
    for (int i = 0; i < 4; i++) {
        Stack& s = armor[i];
        const int dur = item_durability(s.id);
        if (s.empty() || dur <= 0) continue;
        if (s.wear + n >= dur) { s.clear(); broke++; }
        else s.wear = (uint16_t)(s.wear + n);
    }
    return broke;
}

bool Inventory::equip(Stack& s) {
    const int slot = item_armor_slot(s.id);
    if (s.empty() || slot == 0 || !armor[slot - 1].empty()) return false;
    armor[slot - 1] = s;
    armor[slot - 1].count = 1;
    if (--s.count <= 0) s.clear();
    return true;
}

void Inventory::take_held(int n) {
    Stack& s = held();
    s.count -= n;
    if (s.count <= 0) s.clear();
}

void Inventory::fill_creative() {
    for (int i = 0; i < BAR; i++) { slots[i].id = HOTBAR[i]; slots[i].count = 1; }
}

// --------------------------------------------------------------- палитра
namespace gui {

int scale(int W, int H) {
    int s = W / 400 < H / 260 ? W / 400 : H / 260;
    return s < 2 ? 2 : (s > 4 ? 4 : s);
}

int palette_count() {
    int n = 0;
    for (int b = 1; b < BLOCK_COUNT; b++) if (BLOCKS[b].placeable) n++;
    return n + ITEM_COUNT;
}

uint16_t palette_item(int i) {
    for (int b = 1; b < BLOCK_COUNT; b++)
        if (BLOCKS[b].placeable && i-- == 0) return (uint16_t)b;
    return i < ITEM_COUNT ? (uint16_t)(ITEM_FIRST + i) : 0;
}

} // namespace gui

// --------------------------------------------------------------- экран
// Сверху вниз: заголовок, сетка крафта (n x n, стрелка, результат), рюкзак
// или палитра, панель. В творческом инвентаре сетки нет — там палитра
InventoryScreen::Layout InventoryScreen::layout(int W, int H, bool creative) const {
    Layout L;
    L.s = gui::scale(W, H);
    const int s = L.s;
    L.slot = 18 * s;
    L.palette = creative && mode == INVENTORY;
    L.n = (L.palette || mode == FURNACE) ? 0 : grid_n();
    L.rows = L.palette ? (gui::palette_count() + 8) / 9 : 3;
    if (L.rows < 1) L.rows = 1;
    L.armor = mode == INVENTORY && !L.palette;
    int craft_h = L.n ? L.n * L.slot + 10 * s : (mode == FURNACE ? 3 * L.slot + 10 * s : 0);
    if (L.armor) craft_h = 4 * L.slot + 10 * s;               // колонка брони выше сетки 2x2
    L.w = 9 * L.slot + 14 * s;
    L.h = (L.rows + 1) * L.slot + 34 * s + craft_h;
    L.x0 = (W - L.w) / 2;
    L.y0 = (H - L.h) / 2;
    if (L.y0 < 0) L.y0 = 0;
    // Сетка — стрелка — результат: у верстака по центру, в инвентаре справа
    L.rs = 26 * s;
    const int gw = L.n * L.slot + 30 * s + L.rs;
    L.cx = mode == TABLE ? L.x0 + (L.w - gw) / 2 : L.x0 + L.w - 7 * s - gw;
    L.cy = L.y0 + 17 * s + (L.armor ? L.slot : 0);
    L.arx = L.x0 + 7 * s;
    L.ary = L.y0 + 17 * s;
    L.ax = L.cx + L.n * L.slot + 6 * s;
    L.ay = L.cy + (L.n * L.slot - 15 * s) / 2;
    L.rx = L.ax + 24 * s;
    L.ry = L.cy + (L.n * L.slot - L.rs) / 2;
    // Печь: вход над огнём, топливо под ним, стрелка — к большому слоту результата
    if (mode == FURNACE) {
        L.fx = L.x0 + 48 * s;
        L.fin_y = L.cy;
        L.ffuel_y = L.cy + 2 * L.slot;
        L.ax = L.fx + L.slot + 18 * s;
        L.ay = L.cy + L.slot + (L.slot - 15 * s) / 2;
        L.rx = L.ax + 30 * s;
        L.ry = L.cy + L.slot - (L.rs - L.slot) / 2;
    }
    L.grid_y = L.y0 + 18 * s + craft_h;
    L.bar_y = L.grid_y + L.rows * L.slot + 6 * s;
    return L;
}

int InventoryScreen::hit(const Layout& L) const {
    int gx = L.x0 + 7 * L.s;
    if (mx_ < L.x0 || my_ < L.y0 || mx_ >= L.x0 + L.w || my_ >= L.y0 + L.h) return -2;
    if (mode == FURNACE) {
        if (mx_ >= L.rx && mx_ < L.rx + L.rs && my_ >= L.ry && my_ < L.ry + L.rs) return FUR_OUT;
        if (mx_ >= L.fx && mx_ < L.fx + L.slot) {
            if (my_ >= L.fin_y && my_ < L.fin_y + L.slot) return FUR_IN;
            if (my_ >= L.ffuel_y && my_ < L.ffuel_y + L.slot) return FUR_FUEL;
        }
    }
    if (L.armor && mx_ >= L.arx && mx_ < L.arx + L.slot && my_ >= L.ary && my_ < L.ary + 4 * L.slot)
        return ARMOR0 + (my_ - L.ary) / L.slot;
    if (L.n) {
        if (mx_ >= L.rx && mx_ < L.rx + L.rs && my_ >= L.ry && my_ < L.ry + L.rs) return RESULT;
        if (mx_ >= L.cx && mx_ < L.cx + L.n * L.slot && my_ >= L.cy && my_ < L.cy + L.n * L.slot)
            return GRID0 + (my_ - L.cy) / L.slot * L.n + (mx_ - L.cx) / L.slot;
    }
    if (mx_ < gx || mx_ >= gx + 9 * L.slot) return -1;
    int col = (mx_ - gx) / L.slot;
    if (my_ >= L.bar_y && my_ < L.bar_y + L.slot) return col;
    if (my_ >= L.grid_y && my_ < L.grid_y + L.rows * L.slot) {
        int row = (my_ - L.grid_y) / L.slot;
        if (L.palette) {
            int k = row * 9 + col;
            return k < gui::palette_count() ? 100 + k : -1;
        }
        return 9 + row * 9 + col;
    }
    return -1;
}

bool InventoryScreen::slot_center(int code, int W, int H, bool creative, int* x, int* y) const {
    Layout L = layout(W, H, creative);
    const int gx = L.x0 + 7 * L.s, half = L.slot / 2;
    if (code == RESULT && L.n) { *x = L.rx + L.rs / 2; *y = L.ry + L.rs / 2; return true; }
    if (code >= ARMOR0 && code < ARMOR0 + 4 && L.armor) { *x = L.arx + half; *y = L.ary + (code - ARMOR0) * L.slot + half; return true; }
    if (mode == FURNACE) {
        if (code == FUR_OUT) { *x = L.rx + L.rs / 2; *y = L.ry + L.rs / 2; return true; }
        if (code == FUR_IN) { *x = L.fx + half; *y = L.fin_y + half; return true; }
        if (code == FUR_FUEL) { *x = L.fx + half; *y = L.ffuel_y + half; return true; }
    }
    if (code >= GRID0 && code < GRID0 + L.n * L.n) {
        int k = code - GRID0;
        *x = L.cx + (k % L.n) * L.slot + half; *y = L.cy + (k / L.n) * L.slot + half;
        return true;
    }
    if (code >= 0 && code < Inventory::BAR) { *x = gx + code * L.slot + half; *y = L.bar_y + half; return true; }
    if (code >= Inventory::BAR && code < Inventory::SIZE && !L.palette) {
        int k = code - Inventory::BAR;
        *x = gx + (k % 9) * L.slot + half; *y = L.grid_y + (k / 9) * L.slot + half;
        return true;
    }
    if (code >= 100 && code < 100 + gui::palette_count() && L.palette) {
        int k = code - 100;
        *x = gx + (k % 9) * L.slot + half; *y = L.grid_y + (k / 9) * L.slot + half;
        return true;
    }
    return false;
}

void InventoryScreen::show(int W, int H, Mode m) {
    open = true;
    mode = m;
    absolute_ = false;
    mx_ = W / 2;
    my_ = H / 2;
    cursor.clear();
    for (int i = 0; i < 9; i++) grid[i].clear();
    result_.clear();
}

int InventoryScreen::hide(Inventory& inv, Stack* out) {
    open = false;
    int n = 0;
    auto give = [&](Stack& s) {
        if (s.empty()) { s.clear(); return; }
        int left = inv.add(s.id, s.count, s.wear);
        if (left && n < MAX_OUT) { out[n] = s; out[n].count = left; n++; }
        s.clear();
    };
    give(cursor);
    for (int i = 0; i < 9; i++) give(grid[i]);
    result_.clear();
    mode = INVENTORY;
    return n;
}

void InventoryScreen::refresh() {
    uint16_t ids[9];
    const int n = grid_n();
    for (int i = 0; i < n * n; i++) ids[i] = grid[i].empty() ? 0 : grid[i].id;
    craft::Result r = craft::match(ids, n);
    result_.clear();
    if (r.id) { result_.id = r.id; result_.count = r.count; }
}

void InventoryScreen::craft_once() {
    const int n = grid_n();
    for (int i = 0; i < n * n; i++)
        if (!grid[i].empty() && --grid[i].count <= 0) grid[i].clear();
}

// Забрать результат: к курсору (если там пусто или то же и влезает) или,
// с Shift, сколько получится — сразу в инвентарь
void InventoryScreen::take_result(Inventory& inv, bool shift) {
    if (result_.empty()) return;
    if (shift) {
        for (int guard = 0; guard < 64 && !result_.empty(); guard++) {
            if (inv.room(result_.id) < result_.count) break;
            inv.add(result_.id, result_.count);
            craft_once();
            refresh();
        }
        return;
    }
    if (cursor.empty()) {
        cursor = result_;
    } else if (cursor.id == result_.id && cursor.count + result_.count <= item_max_stack(cursor.id)) {
        cursor.count += result_.count;
    } else {
        return;                                                  // некуда: Minecraft тоже не даёт
    }
    craft_once();
    refresh();
}

// Щелчок по слоту с предметом у курсора или без
void InventoryScreen::click_slot(Stack& s, bool right) {
    if (!right) {
        if (cursor.empty() || s.empty() || cursor.id != s.id || item_max_stack(s.id) == 1) {
            Stack t = s; s = cursor; cursor = t;                 // взять, положить или поменять
        } else {
            int room = item_max_stack(s.id) - s.count;           // та же вещь — доложить
            int put = cursor.count < room ? cursor.count : room;
            s.count += put;
            cursor.count -= put;
            if (cursor.count <= 0) cursor.clear();
        }
    } else if (cursor.empty()) {
        if (s.empty()) return;
        cursor.id = s.id;                                        // половину, большую — в руку
        cursor.wear = s.wear;
        cursor.count = (s.count + 1) / 2;
        s.count -= cursor.count;
        if (s.count <= 0) s.clear();
    } else if (s.empty() || (s.id == cursor.id && s.count < item_max_stack(s.id))) {
        if (s.empty()) { s.id = cursor.id; s.count = 0; s.wear = cursor.wear; }   // по одному
        s.count++;
        if (--cursor.count <= 0) cursor.clear();
    }
}

// Shift+щелчок: панель <-> рюкзак, сначала в начатые стопки
void InventoryScreen::shift_move(Inventory& inv, int from) {
    Stack& s = inv.slots[from];
    if (s.empty()) return;
    int a = from < Inventory::BAR ? Inventory::BAR : 0, b = from < Inventory::BAR ? Inventory::SIZE : Inventory::BAR;
    const int max = item_max_stack(s.id);
    for (int pass = 0; pass < 2 && !s.empty(); pass++)
        for (int i = a; i < b && !s.empty(); i++) {
            Stack& d = inv.slots[i];
            if (pass == 0 ? (d.empty() || d.id != s.id) : !d.empty()) continue;
            if (pass == 1) { d.id = s.id; d.count = 0; d.wear = s.wear; }
            int put = s.count < max - d.count ? s.count : max - d.count;
            d.count += put;
            s.count -= put;
            if (s.count <= 0) s.clear();
        }
}

void InventoryScreen::update(const Input& in, Inventory& inv, bool creative, int W, int H, Stack& out) {
    out.clear();
    if (!absolute_) {
        mx_ += in.dx();
        my_ += in.dy();
    }
    if (mx_ < 0) mx_ = 0;
    if (my_ < 0) my_ = 0;
    if (mx_ >= W) mx_ = W - 1;
    if (my_ >= H) my_ = H - 1;
    Layout L = layout(W, H, creative);
    hover_ = hit(L);
    const bool shift = in.down(key::SHIFT);
    for (int b = 0; b < 2; b++) {
        if (!in.clicked(b)) continue;
        bool right = b == 1;
        if (hover_ == -2) {                                      // за окном — выбросить
            if (cursor.empty()) continue;
            out = cursor;
            if (right) { out.count = 1; if (--cursor.count <= 0) cursor.clear(); }
            else cursor.clear();
        } else if (hover_ >= FUR_IN && hover_ <= FUR_OUT && fur_) {   // печь
            if (hover_ == FUR_OUT) {
                Stack& o = fur_->out;
                if (o.empty()) continue;
                if (shift) { int left = inv.add(o.id, o.count); if (left) o.count = left; else o.clear(); }
                else if (cursor.empty()) { cursor = o; o.clear(); }
                else if (cursor.id == o.id && cursor.count + o.count <= item_max_stack(o.id)) { cursor.count += o.count; o.clear(); }
            } else {
                click_slot(hover_ == FUR_IN ? fur_->in : fur_->fuel, right);
            }
        } else if (hover_ >= ARMOR0 && hover_ < ARMOR0 + 4) {    // броня: только своя вещь в свой слот
            Stack& a = inv.armor[hover_ - ARMOR0];
            if (shift) {
                if (!a.empty()) { int left = inv.add(a.id, a.count, a.wear); if (!left) a.clear(); }
            } else if (cursor.empty() || item_armor_slot(cursor.id) == hover_ - ARMOR0 + 1) {
                Stack t = a; a = cursor; cursor = t;
            }
        } else if (hover_ == RESULT) {                           // результат крафта
            take_result(inv, shift);
        } else if (hover_ >= GRID0) {                            // клетка сетки
            Stack& c = grid[hover_ - GRID0];
            if (shift && !right) {                               // Shift — обратно в инвентарь
                if (!c.empty()) { int left = inv.add(c.id, c.count, c.wear); if (left) c.count = left; else c.clear(); }
            } else {
                click_slot(c, right);
            }
            refresh();
        } else if (hover_ >= 100) {                              // палитра
            uint16_t id = gui::palette_item(hover_ - 100);
            if (!cursor.empty() && !right) { cursor.clear(); continue; }
            if (shift) { inv.add(id, item_max_stack(id)); continue; }
            if (!cursor.empty() && cursor.id == id) {
                if (cursor.count < item_max_stack(id)) cursor.count++;
            } else {
                cursor.id = id;
                cursor.wear = 0;                                 // из палитры — новый
                cursor.count = right ? 1 : item_max_stack(id);
            }
        } else if (hover_ >= 0) {
            Stack& from = inv.slots[hover_];
            if (shift && !right && mode == FURNACE && fur_ && !from.empty() &&
                (smelt::result(from.id) || smelt::fuel_time(from.id) > 0.0f)) {
                // Shift в печи: что плавится — во вход, топливо — в топливо (уголь — в топливо)
                const bool fuel = smelt::fuel_time(from.id) > 0.0f && (!smelt::result(from.id) || from.id == COAL);
                Stack& to = fuel ? fur_->fuel : fur_->in;
                if (to.empty()) { to = from; from.clear(); }
                else if (to.id == from.id) {
                    int put = item_max_stack(to.id) - to.count;
                    if (put > from.count) put = from.count;
                    to.count += put;
                    from.count -= put;
                    if (from.count <= 0) from.clear();
                }
            } else if (shift && !right && L.armor && inv.equip(from)) {
                // Shift по броне — надеть, если её слот свободен
            } else if (shift && !right && !L.palette) shift_move(inv, hover_);
            else click_slot(inv.slots[hover_], right);
        }
    }
    refresh();
}

namespace {

// Рамка в духе Minecraft: светлый верх-лево, тёмный низ-право
void bevel(ui_win_t* w, int x, int y, int ww, int hh, int s, uint32_t face, uint32_t light, uint32_t dark) {
    ui_fill(w, x, y, ww, hh, face);
    ui_fill(w, x, y, ww - s, s, light);
    ui_fill(w, x, y, s, hh - s, light);
    ui_fill(w, x + s, y + hh - s, ww - s, s, dark);
    ui_fill(w, x + ww - s, y + s, s, hh - s, dark);
}

void slot_box(ui_win_t* w, int x, int y, int slot, int s) {
    // Слот вдавлен: тёмный верх-лево, светлый низ-право
    bevel(w, x, y, slot, slot, s > 1 ? s / 2 : 1, 0x8B8B8B, 0x373737, 0xFFFFFF);
}

// Курсор — стрелка 1-битной картинкой, как и в композиторе
const char* const ARROW[12] = {
    "#.........", "##........", "#o#.......", "#oo#......", "#ooo#.....", "#oooo#....",
    "#ooooo#...", "#oooooo#..", "#ooo####..", "#o#o#.....", "##.#o#....", "....##....",
};

void arrow(ui_win_t* w, int x, int y, int s) {
    for (int j = 0; j < 12; j++)
        for (int i = 0; i < 10; i++) {
            char c = ARROW[j][i];
            if (c == '#') ui_fill(w, x + i * s, y + j * s, s, s, 0x101010);
            else if (c == 'o') ui_fill(w, x + i * s, y + j * s, s, s, 0xFFFFFF);
        }
}

} // namespace

// Стрелка «сетка -> результат», как в Minecraft: древко и наконечник
static void craft_arrow(ui_win_t* w, int x, int y, int s, uint32_t c) {
    ui_fill(w, x, y + 6 * s, 15 * s, 3 * s, c);
    for (int i = 0; i < 8; i++) ui_fill(w, x + 14 * s + i * s, y + i * s, s, 15 * s - 2 * i * s, c);
}

void InventoryScreen::draw(ui_win_t* w, const Inventory& inv, bool creative) const {
    const int W = ui_width(w), H = ui_height(w);
    Layout L = layout(W, H, creative);
    const int s = L.s, icon = 16 * s, pad = s;
    // Затемнение мира за окном
    uint32_t* px = ui_pixels(w);
    for (int i = 0; i < W * H; i++) px[i] = (px[i] >> 1) & 0x7F7F7F;
    bevel(w, L.x0, L.y0, L.w, L.h, 2 * s, 0xC6C6C6, 0xFFFFFF, 0x555555);
    const char* title = mode == TABLE ? "Верстак" : mode == FURNACE ? "Печь" : creative ? "Творческий режим" : "Инвентарь";
    ui_text(w, L.x0 + 8 * s, L.y0 + 5 * s, title, 0x404040);
    if (L.armor) {
        // Пустой слот — силуэт вещи (тёмный значок), как в Minecraft
        static const uint16_t SIL[4] = { IRON_HELMET, IRON_CHESTPLATE, IRON_LEGGINGS, IRON_BOOTS };
        for (int k = 0; k < 4; k++) {
            int x = L.arx, y = L.ary + k * L.slot;
            slot_box(w, x, y, L.slot, s);
            const Stack& a = inv.armor[k];
            if (!a.empty()) icons::slot(w, x + pad, y + pad, icon, a.id, a.count, a.wear);
            else {
                icons::draw(w, x + pad, y + pad, icon, SIL[k]);
                uint32_t* p = ui_pixels(w);
                for (int j = 0; j < icon; j++)
                    for (int i = 0; i < icon; i++) {
                        int xx = x + pad + i, yy = y + pad + j;
                        if (xx < 0 || yy < 0 || xx >= W || yy >= H) continue;
                        uint32_t& c = p[yy * W + xx];
                        if ((c & 0xFFFFFF) != 0x8B8B8B) c = 0x7A7A7A;
                    }
            }
        }
        // Игрок между бронёй и сеткой — на чёрном, как в Minecraft
        const int bx0 = L.arx + L.slot + 2 * s, bw = L.cx - 6 * s - bx0, bh = 4 * L.slot;
        if (bw > 8 * s) {
            ui_fill(w, bx0, L.ary, bw, bh, 0x000000);
            if (preview_) preview_(preview_ctx_, w, bx0 + s, L.ary + s, bw - 2 * s, bh - 2 * s, mx_, my_, s);
        }
        int ap = inv.armor_points();
        if (ap > 0) {
            char buf[24];
            int n = 0;
            const char* t = "Броня ";
            while (t[n]) { buf[n] = t[n]; n++; }
            if (ap >= 10) buf[n++] = (char)('0' + ap / 10);
            buf[n++] = (char)('0' + ap % 10);
            buf[n] = 0;
            ui_text(w, L.arx, L.ary + 4 * L.slot + s, buf, 0x404040);
        }
    }
    if (L.n) {
        if (mode == INVENTORY) ui_text(w, L.cx, L.y0 + 5 * s, "Создание", 0x404040);
        for (int k = 0; k < L.n * L.n; k++) {
            int x = L.cx + (k % L.n) * L.slot, y = L.cy + (k / L.n) * L.slot;
            slot_box(w, x, y, L.slot, s);
            icons::slot(w, x + pad, y + pad, icon, grid[k].id, grid[k].count, grid[k].wear);
        }
        craft_arrow(w, L.ax, L.ay, s, 0x8B8B8B);
        slot_box(w, L.rx, L.ry, L.rs, s);
        icons::slot(w, L.rx + (L.rs - icon) / 2, L.ry + (L.rs - icon) / 2, icon, result_.id, result_.count);
    }
    if (mode == FURNACE && fur_) {
        slot_box(w, L.fx, L.fin_y, L.slot, s);
        icons::slot(w, L.fx + pad, L.fin_y + pad, icon, fur_->in.id, fur_->in.count);
        slot_box(w, L.fx, L.ffuel_y, L.slot, s);
        icons::slot(w, L.fx + pad, L.ffuel_y + pad, icon, fur_->fuel.id, fur_->fuel.count);
        // Огонь: убывает вместе с топливом (тёмный — не горит)
        const int fw = 14 * s, fh = 14 * s, fxx = L.fx + (L.slot - fw) / 2, fyy = L.fin_y + L.slot + (L.slot - fh) / 2;
        ui_fill(w, fxx, fyy, fw, fh, 0x8B8B8B);
        if (fur_->burn > 0.0f && fur_->burn_max > 0.0f) {
            int hh = (int)((float)fh * fur_->burn / fur_->burn_max + 0.5f);
            ui_fill(w, fxx + 2 * s, fyy + fh - hh, fw - 4 * s, hh, 0xF08020);
            ui_fill(w, fxx + 4 * s, fyy + fh - hh + hh / 3, fw - 8 * s, hh - hh / 3, 0xF8D040);
        }
        // Стрелка: серая, сверху — белая по готовности
        craft_arrow(w, L.ax, L.ay, s, 0x8B8B8B);
        int cw = (int)(22.0f * (float)s * fur_->cook / smelt::COOK_TIME);
        if (cw > 0) {
            uint32_t* p = ui_pixels(w);
            for (int j = 0; j < 15 * s; j++)
                for (int i = 0; i < cw; i++) {
                    int xx = L.ax + i, yy = L.ay + j;
                    if (xx >= 0 && yy >= 0 && xx < W && yy < H && (p[yy * W + xx] & 0xFFFFFF) == 0x8B8B8B) p[yy * W + xx] = 0xFFFFFF;
                }
        }
        slot_box(w, L.rx, L.ry, L.rs, s);
        icons::slot(w, L.rx + (L.rs - icon) / 2, L.ry + (L.rs - icon) / 2, icon, fur_->out.id, fur_->out.count);
    }
    const int gx = L.x0 + 7 * s;
    for (int row = 0; row < L.rows; row++)
        for (int col = 0; col < 9; col++) {
            int x = gx + col * L.slot, y = L.grid_y + row * L.slot;
            slot_box(w, x, y, L.slot, s);
            if (L.palette) {
                int k = row * 9 + col;
                if (k < gui::palette_count()) icons::draw(w, x + pad, y + pad, icon, gui::palette_item(k));
            } else {
                const Stack& st = inv.slots[9 + row * 9 + col];
                icons::slot(w, x + pad, y + pad, icon, st.id, st.count, st.wear);
            }
        }
    for (int col = 0; col < 9; col++) {
        int x = gx + col * L.slot;
        slot_box(w, x, L.bar_y, L.slot, s);
        const Stack& st = inv.slots[col];
        icons::slot(w, x + pad, L.bar_y + pad, icon, st.id, creative ? 0 : st.count, st.wear);
        if (creative) icons::draw(w, x + pad, L.bar_y + pad, icon, st.id);
    }
    // Подсветка слота под курсором и подпись предмета
    int hx = -1, hy = -1, hs = L.slot;
    uint16_t hid = 0;
    if (hover_ >= ARMOR0 && hover_ < ARMOR0 + 4) {
        hx = L.arx; hy = L.ary + (hover_ - ARMOR0) * L.slot;
        hid = inv.armor[hover_ - ARMOR0].empty() ? 0 : inv.armor[hover_ - ARMOR0].id;
    } else if (hover_ >= FUR_IN && hover_ <= FUR_OUT && fur_) {
        const Stack& st = hover_ == FUR_IN ? fur_->in : hover_ == FUR_FUEL ? fur_->fuel : fur_->out;
        if (hover_ == FUR_OUT) { hx = L.rx; hy = L.ry; hs = L.rs; }
        else { hx = L.fx; hy = hover_ == FUR_IN ? L.fin_y : L.ffuel_y; }
        hid = st.empty() ? 0 : st.id;
    } else if (hover_ == RESULT) {
        hx = L.rx; hy = L.ry; hs = L.rs;
        hid = result_.empty() ? 0 : result_.id;
    } else if (hover_ >= GRID0) {
        int k = hover_ - GRID0;
        hx = L.cx + (k % L.n) * L.slot; hy = L.cy + (k / L.n) * L.slot;
        hid = grid[k].empty() ? 0 : grid[k].id;
    } else if (hover_ >= 100) {
        int k = hover_ - 100;
        hx = gx + (k % 9) * L.slot; hy = L.grid_y + (k / 9) * L.slot;
        hid = gui::palette_item(k);
    } else if (hover_ >= 0) {
        hx = gx + (hover_ % 9) * L.slot;
        hy = hover_ < 9 ? L.bar_y : L.grid_y + (hover_ / 9 - 1) * L.slot;
        hid = inv.slots[hover_].empty() ? 0 : inv.slots[hover_].id;
    }
    if (hx >= 0) {
        for (int j = pad; j < hs - pad; j++) {
            if (hy + j < 0 || hy + j >= H) continue;
            uint32_t* row = px + (hy + j) * W;
            for (int i = pad; i < hs - pad; i++)
                if (hx + i >= 0 && hx + i < W) {
                    uint32_t c = row[hx + i];
                    row[hx + i] = ((c >> 1) & 0x7F7F7F) + 0x606060;
                }
        }
    }
    if (!cursor.empty()) {
        icons::slot(w, mx_ - icon / 2, my_ - icon / 2, icon, cursor.id, cursor.count, cursor.wear);
    } else if (hid) {
        const char* name = item_name(hid);
        int tw = ui_text_width(name);
        int tx = mx_ + 12 * s / 2, ty = my_ - 12 * s / 2 - UI_FONT_H;
        ui_fill(w, tx - 4, ty - 3, tw + 8, UI_FONT_H + 6, 0x100010);
        ui_frame(w, tx - 4, ty - 3, tw + 8, UI_FONT_H + 6, 0x2A0A5A);
        ui_text(w, tx, ty, name, 0xFFFFFF);
    }
    if (!absolute_) arrow(w, mx_, my_, s > 2 ? 2 : 1);      // курсор рабочего стола рисует композитор
}
