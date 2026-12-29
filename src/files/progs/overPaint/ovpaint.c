// OverPaint (ovpaint.prg) — редактор пиксель-арт текстур и SVG-иконок для overOS.
// Поддерживает холсты 16x16, 24x24, 32x32, 64x64, кисть (с линией Брезенхема),
// ластик, заливку (flood-fill), пипетку, Undo (Ctrl+Z), RGB-слайдеры, палитру,
// превью тайлинга 2x2, загрузку/сохранение BMP и оптимизированный экспорт в SVG.
#include <stdint.h>
#include <stddef.h>
#include "libui/ui.h"
#include "libui/libui_ll.h"

#define WIN_W       820
#define WIN_H       540
#define TOOLBAR_H   40
#define TOOL2_H     36
#define STATUS_H    24
#define RIGHT_W     224
#define WORK_Y      (TOOLBAR_H + TOOL2_H)

#define MAX_DIM     64
#define MAX_PX      (MAX_DIM * MAX_DIM)
#define MAX_UNDO    16

// Инструменты
#define TOOL_BRUSH  0
#define TOOL_ERASER 1
#define TOOL_FILL   2
#define TOOL_PICKER 3

static const uint16_t icon_ovpaint[16] = {
    0b0000011111000000,
    0b0001100000110000,
    0b0010011001101000,
    0b0100011001100100,
    0b0101100000000100,
    0b1001100000110010,
    0b1000000000110010,
    0b1000000000000010,
    0b1001100000111110,
    0b0101100001000000,
    0b0100000001000000,
    0b0010000000110000,
    0b0001100000010000,
    0b0000011111100000,
    0b0000000000000000,
    0b0000000000000000,
};

// 24 цвета (пиксель-арт / текстуры / Half-Life / Breeze)
static const uint32_t PALETTE[24] = {
    0xFF000000, 0xFF2B2E33, 0xFF5A626A, 0xFF9BA4AD, 0xFFD0D6DC, 0xFFFFFFFF,
    0xFF5C2018, 0xFFC0392B, 0xFFE67E22, 0xFFF1C40F, 0xFF8BC34A, 0xFF27AE60,
    0xFF16A085, 0xFF3DAEE9, 0xFF2980B9, 0xFF5B4BDB, 0xFF9B59B6, 0xFFE84393,
    0xFF4A3525, 0xFF795548, 0xFFA1887F, 0xFFD7B899, 0xFF3E5C3A, 0xFF455A64
};

// Холст: 0xAARRGGBB (AA=0x00 — прозрачный, AA=0xFF — непрозрачный)
static uint32_t s_px[MAX_PX];
static int      s_cw = 16;
static int      s_ch = 16;

// Стек отмены (Undo)
static uint32_t s_undo[MAX_UNDO][MAX_PX];
static int      s_undo_w[MAX_UNDO];
static int      s_undo_h[MAX_UNDO];
static int      s_undo_top = 0;

// Текущее состояние рисования
static int      s_tool   = TOOL_BRUSH;
static int      s_col_r  = 0x3D;
static int      s_col_g  = 0xAE;
static int      s_col_b  = 0xE9;
static int      s_grid   = 1;
static int      s_stroke = 0;
static int      s_last_x = -1;
static int      s_last_y = -1;

static char     s_path[256]   = "/home/texture.bmp";
static char     s_status[96]  = "ЛКМ — рисовать | ПКМ — стереть | Ctrl+Z — отмена";

static const char HEX_D[] = "0123456789ABCDEF";

static void set_status(const char* s) {
    ov_strlcpy(s_status, s, sizeof(s_status));
}

static uint32_t cur_color(void) {
    return 0xFF000000u | ((uint32_t)s_col_r << 16) | ((uint32_t)s_col_g << 8) | (uint32_t)s_col_b;
}

static void set_cur_color(uint32_t argb) {
    s_col_r = (int)((argb >> 16) & 0xFF);
    s_col_g = (int)((argb >> 8)  & 0xFF);
    s_col_b = (int)(argb & 0xFF);
}

static int str_app(char* dst, int pos, int cap, const char* src) {
    while (*src && pos < cap - 1) dst[pos++] = *src++;
    dst[pos] = '\0';
    return pos;
}

static void fmt_hex_rgb(uint32_t c, char* out) {
    out[0] = '#';
    out[1] = HEX_D[(c >> 20) & 0xF];
    out[2] = HEX_D[(c >> 16) & 0xF];
    out[3] = HEX_D[(c >> 12) & 0xF];
    out[4] = HEX_D[(c >> 8)  & 0xF];
    out[5] = HEX_D[(c >> 4)  & 0xF];
    out[6] = HEX_D[c & 0xF];
    out[7] = '\0';
}

// --- Undo ---
static void push_undo(void) {
    if (s_undo_top >= MAX_UNDO) {
        for (int k = 1; k < MAX_UNDO; k++) {
            for (int i = 0; i < MAX_PX; i++) s_undo[k - 1][i] = s_undo[k][i];
            s_undo_w[k - 1] = s_undo_w[k];
            s_undo_h[k - 1] = s_undo_h[k];
        }
        s_undo_top = MAX_UNDO - 1;
    }
    for (int i = 0; i < MAX_PX; i++) s_undo[s_undo_top][i] = s_px[i];
    s_undo_w[s_undo_top] = s_cw;
    s_undo_h[s_undo_top] = s_ch;
    s_undo_top++;
}

static void pop_undo(void) {
    if (s_undo_top <= 0) {
        set_status("Отменять больше нечего");
        return;
    }
    s_undo_top--;
    for (int i = 0; i < MAX_PX; i++) s_px[i] = s_undo[s_undo_top][i];
    s_cw = s_undo_w[s_undo_top];
    s_ch = s_undo_h[s_undo_top];
    set_status("Отменено (Undo)");
}

// --- Операции рисования ---
static void put_px(int x, int y, uint32_t c) {
    if (x < 0 || y < 0 || x >= s_cw || y >= s_ch) return;
    s_px[y * MAX_DIM + x] = c;
}

static uint32_t get_px(int x, int y) {
    if (x < 0 || y < 0 || x >= s_cw || y >= s_ch) return 0;
    return s_px[y * MAX_DIM + x];
}

static void draw_line(int x0, int y0, int x1, int y1, uint32_t c) {
    int dx = x1 - x0; if (dx < 0) dx = -dx;
    int dy = y1 - y0; if (dy < 0) dy = -dy;
    int sx = (x0 < x1) ? 1 : -1;
    int sy = (y0 < y1) ? 1 : -1;
    int err = dx - dy;
    for (;;) {
        put_px(x0, y0, c);
        if (x0 == x1 && y0 == y1) break;
        int e2 = err * 2;
        if (e2 > -dy) { err -= dy; x0 += sx; }
        if (e2 <  dx) { err += dx; y0 += sy; }
    }
}

static void flood_fill(int sx, int sy, uint32_t repl) {
    if (sx < 0 || sy < 0 || sx >= s_cw || sy >= s_ch) return;
    uint32_t target = get_px(sx, sy);
    if (target == repl) return;

    static int16_t qx[MAX_PX];
    static int16_t qy[MAX_PX];
    int head = 0, tail = 0;
    qx[tail] = (int16_t)sx;
    qy[tail] = (int16_t)sy;
    tail++;
    put_px(sx, sy, repl);

    while (head < tail) {
        int x = qx[head];
        int y = qy[head];
        head++;
        const int nx[4] = { x + 1, x - 1, x, x };
        const int ny[4] = { y, y, y + 1, y - 1 };
        for (int k = 0; k < 4; k++) {
            int cx = nx[k], cy = ny[k];
            if (cx >= 0 && cy >= 0 && cx < s_cw && cy < s_ch && get_px(cx, cy) == target) {
                put_px(cx, cy, repl);
                if (tail < MAX_PX) {
                    qx[tail] = (int16_t)cx;
                    qy[tail] = (int16_t)cy;
                    tail++;
                }
            }
        }
    }
}

static void init_demo_texture(void) {
    for (int i = 0; i < MAX_PX; i++) s_px[i] = 0;
    s_cw = 16; s_ch = 16;
    // Стартовая 16x16 текстура в стиле блока травы/земли
    for (int y = 0; y < 16; y++) {
        for (int x = 0; x < 16; x++) {
            int h = ((x * 37 + y * 17) ^ (x * y * 13)) & 7;
            uint32_t c;
            if (y < 4 || (y == 4 && (h & 1))) {
                c = (h < 3) ? 0xFF3E8E41 : (h < 6) ? 0xFF4CAF50 : 0xFF2E7D32;
            } else {
                c = (h < 2) ? 0xFF5D4037 : (h < 5) ? 0xFF795548 : (h == 6) ? 0xFF8D6E63 : 0xFF4E342E;
            }
            put_px(x, y, c);
        }
    }
}

// --- Сохранение и загрузка BMP (32-bit BGRA / 24-bit BGR) ---
static void wr_u16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void wr_u32(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static uint16_t rd_u16(const uint8_t* p) { return (uint16_t)p[0] | ((uint16_t)p[1] << 8); }
static uint32_t rd_u32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void save_bmp(const char* path) {
    static uint8_t bmp[54 + MAX_PX * 4];
    int img_sz = s_cw * s_ch * 4;
    int total  = 54 + img_sz;
    for (int i = 0; i < 54; i++) bmp[i] = 0;
    bmp[0] = 'B'; bmp[1] = 'M';
    wr_u32(bmp + 2,  (uint32_t)total);
    wr_u32(bmp + 10, 54);
    wr_u32(bmp + 14, 40);
    wr_u32(bmp + 18, (uint32_t)s_cw);
    wr_u32(bmp + 22, (uint32_t)s_ch);
    wr_u16(bmp + 26, 1);
    wr_u16(bmp + 28, 32); // 32 bpp BGRA
    wr_u32(bmp + 34, (uint32_t)img_sz);

    uint8_t* dst = bmp + 54;
    for (int y = s_ch - 1; y >= 0; y--) {
        for (int x = 0; x < s_cw; x++) {
            uint32_t c = get_px(x, y);
            *dst++ = (uint8_t)(c & 0xFF);         // B
            *dst++ = (uint8_t)((c >> 8)  & 0xFF); // G
            *dst++ = (uint8_t)((c >> 16) & 0xFF); // R
            *dst++ = (uint8_t)((c >> 24) & 0xFF); // A
        }
    }

    int fd = ov_open(path, OV_O_WRONLY | OV_O_CREAT);
    if (fd < 0) { set_status("Ошибка: не удалось открыть BMP на запись"); return; }
    int64_t wr = ov_write(fd, bmp, (uint64_t)total);
    ov_close(fd);
    if (wr == total) set_status("BMP сохранён!");
    else set_status("Ошибка записи BMP");
}

static void load_bmp(const char* path) {
    static uint8_t bmp[54 + MAX_PX * 4 + 4096];
    int fd = ov_open(path, OV_O_RDONLY);
    if (fd < 0) { set_status("Не удалось открыть файл"); return; }
    int64_t rd = ov_read(fd, bmp, sizeof(bmp));
    ov_close(fd);
    if (rd < 54 || bmp[0] != 'B' || bmp[1] != 'M') {
        set_status("Это не BMP-файл (или файл повреждён)");
        return;
    }
    uint32_t off = rd_u32(bmp + 10);
    int w = (int)(int32_t)rd_u32(bmp + 18);
    int h = (int)(int32_t)rd_u32(bmp + 22);
    int bpp = (int)rd_u16(bmp + 28);
    int top_down = 0;
    if (h < 0) { h = -h; top_down = 1; }
    if (w <= 0 || h <= 0 || (bpp != 24 && bpp != 32)) {
        set_status("Поддерживаются только 24/32-бит BMP");
        return;
    }

    push_undo();
    for (int i = 0; i < MAX_PX; i++) s_px[i] = 0;
    s_cw = (w <= 16) ? 16 : (w <= 24) ? 24 : (w <= 32) ? 32 : 64;
    s_ch = (h <= 16) ? 16 : (h <= 24) ? 24 : (h <= 32) ? 32 : 64;
    if (s_cw != s_ch) { int m = (s_cw > s_ch) ? s_cw : s_ch; s_cw = s_ch = m; }

    int bpp_bytes = bpp / 8;
    int stride = ((w * bpp_bytes) + 3) & ~3;
    int copy_w = (w < MAX_DIM) ? w : MAX_DIM;
    int copy_h = (h < MAX_DIM) ? h : MAX_DIM;

    for (int y = 0; y < copy_h; y++) {
        int src_y = top_down ? y : (h - 1 - y);
        int64_t row_off = (int64_t)off + (int64_t)src_y * stride;
        if (row_off + copy_w * bpp_bytes > rd) continue;
        for (int x = 0; x < copy_w; x++) {
            const uint8_t* p = bmp + row_off + x * bpp_bytes;
            uint8_t b = p[0], g = p[1], r = p[2];
            uint8_t a = (bpp == 32) ? p[3] : 0xFF;
            if (bpp == 32 && a == 0 && (r || g || b)) a = 0xFF;
            put_px(x, y, ((uint32_t)a << 24) | ((uint32_t)r << 16) | ((uint32_t)g << 8) | b);
        }
    }
    set_status("BMP загружен!");
}

// --- Оптимизированный экспорт в SVG (склеиваем соседние пиксели в <rect>) ---
static void make_svg_path(const char* in, char* out, int cap) {
    ov_strlcpy(out, in, cap);
    int n = ov_strlen(out);
    int dot = -1;
    for (int i = n - 1; i >= 0; i--) {
        if (out[i] == '/') break;
        if (out[i] == '.') { dot = i; break; }
    }
    if (dot >= 0 && dot + 4 < cap) {
        out[dot] = '.'; out[dot + 1] = 's'; out[dot + 2] = 'v'; out[dot + 3] = 'g'; out[dot + 4] = '\0';
    } else {
        str_app(out, n, cap, ".svg");
    }
}

static void save_svg(void) {
    static char svg[128 * 1024];
    char svg_path[256];
    make_svg_path(s_path, svg_path, sizeof(svg_path));

    char nw[12], nh[12];
    ui_itoa(s_cw, nw);
    ui_itoa(s_ch, nh);

    int p = 0;
    svg[0] = '\0';
    p = str_app(svg, p, sizeof(svg), "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 ");
    p = str_app(svg, p, sizeof(svg), nw);
    p = str_app(svg, p, sizeof(svg), " ");
    p = str_app(svg, p, sizeof(svg), nh);
    p = str_app(svg, p, sizeof(svg), "\">\n");

    for (int y = 0; y < s_ch; y++) {
        int x = 0;
        while (x < s_cw) {
            uint32_t c = get_px(x, y);
            if ((c >> 24) == 0) { x++; continue; } // прозрачный пиксель пропускаем
            int run = 1;
            while (x + run < s_cw && get_px(x + run, y) == c) run++;

            char sx[8], sy[8], sw[8], col[8];
            ui_itoa(x, sx);
            ui_itoa(y, sy);
            ui_itoa(run, sw);
            fmt_hex_rgb(c, col);

            p = str_app(svg, p, sizeof(svg), "  <rect x=\"");
            p = str_app(svg, p, sizeof(svg), sx);
            p = str_app(svg, p, sizeof(svg), "\" y=\"");
            p = str_app(svg, p, sizeof(svg), sy);
            p = str_app(svg, p, sizeof(svg), "\" width=\"");
            p = str_app(svg, p, sizeof(svg), sw);
            p = str_app(svg, p, sizeof(svg), "\" height=\"1\" fill=\"");
            p = str_app(svg, p, sizeof(svg), col);
            p = str_app(svg, p, sizeof(svg), "\"/>\n");
            x += run;
        }
    }
    p = str_app(svg, p, sizeof(svg), "</svg>\n");

    int fd = ov_open(svg_path, OV_O_WRONLY | OV_O_CREAT);
    if (fd < 0) { set_status("Ошибка: не удалось создать SVG"); return; }
    int64_t wr = ov_write(fd, svg, (uint64_t)p);
    ov_close(fd);
    if (wr == p) {
        char msg[96]; int mp = 0; msg[0] = '\0';
        mp = str_app(msg, mp, sizeof(msg), "SVG экспортирован: ");
        str_app(msg, mp, sizeof(msg), svg_path);
        set_status(msg);
    } else {
        set_status("Ошибка записи SVG");
    }
}

static void cycle_size(void) {
    push_undo();
    int next = (s_cw == 16) ? 24 : (s_cw == 24) ? 32 : (s_cw == 32) ? 64 : 16;
    s_cw = next;
    s_ch = next;
    char msg[64], n[8]; ui_itoa(next, n);
    int p = 0; msg[0] = '\0';
    p = str_app(msg, p, sizeof(msg), "Размер холста: ");
    p = str_app(msg, p, sizeof(msg), n);
    p = str_app(msg, p, sizeof(msg), "x");
    str_app(msg, p, sizeof(msg), n);
    set_status(msg);
}

int main(void) {
    if (libui_bind() < 0) ov_exit(1);

    init_demo_texture();
    char arg[256];
    if (ov_get_arg(arg, sizeof(arg)) > 0 && arg[0]) {
        ov_strlcpy(s_path, arg, sizeof(s_path));
        load_bmp(s_path);
    }

    ui_app_id("ovpaint");
    ui_win_t* w = ui_open("OverPaint — Текстуры и SVG", WIN_W, WIN_H, icon_ovpaint, WP_FLAG_RESIZABLE);
    if (!w) ov_exit(1);

    while (ui_begin(w, UI_WAIT)) {
        int ww = ui_width(w);
        int wh = ui_height(w);

        const char* req = ui_open_request(w);
        if (req[0]) {
            ov_strlcpy(s_path, req, sizeof(s_path));
            load_bmp(s_path);
        }

        // Ctrl+Z — отмена
        int ctrl = ui_mods(w) & WP_MOD_CTRL;
        if (ctrl && ui_key_pressed(w, 0x2C)) pop_undo();

        // === 1. ВЕРХНИЙ ТУЛБАР (ФАЙЛЫ + ЭКСПОРТ BMP / SVG) ===
        ui_fill(w, 0, 0, ww, TOOLBAR_H, UI_PANEL);
        ui_hline(w, 0, TOOLBAR_H - 1, ww, UI_BORDER);

        int do_open = ui_button(w,        8,   7, 78, 26, "Открыть");
        int do_bmp  = ui_button_accent(w, 92,  7, 94, 26, "Сохр. BMP");
        int do_svg  = ui_button_accent(w, 192, 7, 94, 26, "Сохр. SVG");
        int tb_x = 294;
        int tb_w = ww - tb_x - 8;
        if (tb_w < 80) tb_w = 80;
        if (ui_textbox(w, tb_x, 7, tb_w, s_path, sizeof(s_path))) do_open = 1;

        if (do_open) load_bmp(s_path);
        if (do_bmp)  save_bmp(s_path);
        if (do_svg)  save_svg();

        // === 2. ПАНЕЛЬ ИНСТРУМЕНТОВ ===
        ui_fill(w, 0, TOOLBAR_H, ww, TOOL2_H, UI_BG);
        ui_hline(w, 0, WORK_Y - 1, ww, UI_BORDER);

        int ty = TOOLBAR_H + 5;
        if ((s_tool == TOOL_BRUSH  ? ui_button_accent : ui_button)(w, 8,   ty, 74, 26, "Кисть"))   s_tool = TOOL_BRUSH;
        if ((s_tool == TOOL_ERASER ? ui_button_accent : ui_button)(w, 88,  ty, 74, 26, "Ластик"))  s_tool = TOOL_ERASER;
        if ((s_tool == TOOL_FILL   ? ui_button_accent : ui_button)(w, 168, ty, 78, 26, "Заливка")) s_tool = TOOL_FILL;
        if ((s_tool == TOOL_PICKER ? ui_button_accent : ui_button)(w, 252, ty, 78, 26, "Пипетка")) s_tool = TOOL_PICKER;

        char sz_lbl[20], sn[8];
        ui_itoa(s_cw, sn);
        int sp = 0; sz_lbl[0] = '\0';
        sp = str_app(sz_lbl, sp, sizeof(sz_lbl), sn);
        sp = str_app(sz_lbl, sp, sizeof(sz_lbl), "x");
        str_app(sz_lbl, sp, sizeof(sz_lbl), sn);
        if (ui_button(w, 344, ty, 64, 26, sz_lbl)) cycle_size();
        if (ui_button(w, 414, ty, 74, 26, s_grid ? "Сетка: да" : "Сетка: нет")) s_grid = !s_grid;
        if (ui_button(w, 494, ty, 76, 26, "Отмена")) pop_undo();
        if (ui_button(w, 576, ty, 84, 26, "Очистить")) {
            push_undo();
            for (int i = 0; i < MAX_PX; i++) s_px[i] = 0;
            set_status("Холст очищен");
        }

        // === 3. РАБОЧАЯ ОБЛАСТЬ ХОЛСТА ===
        int area_w = ww - RIGHT_W;
        int area_h = wh - WORK_Y - STATUS_H;
        if (area_w < 128) area_w = 128;
        if (area_h < 128) area_h = 128;

        ui_fill(w, 0, WORK_Y, area_w, area_h, UI_BG_DARK);

        int max_box = ((area_w - 28) < (area_h - 28)) ? (area_w - 28) : (area_h - 28);
        int cell = max_box / s_cw;
        if (cell < 3) cell = 3;
        int cv_w = cell * s_cw;
        int cv_h = cell * s_ch;
        int cv_x = (area_w - cv_w) / 2;
        int cv_y = WORK_Y + (area_h - cv_h) / 2;

        // Ввод мыши на холсте
        int mx = ui_mouse_x(w);
        int my = ui_mouse_y(w);
        int btns = ui_buttons(w);
        int lmb = (btns & 1) != 0;
        int rmb = (btns & 2) != 0;
        int in_canvas = ui_hit(w, cv_x, cv_y, cv_w, cv_h);

        int gx = (mx - cv_x) / cell;
        int gy = (my - cv_y) / cell;

        if ((lmb || rmb) && in_canvas) {
            if (!s_stroke) {
                s_stroke = 1;
                s_last_x = gx;
                s_last_y = gy;
                if (s_tool != TOOL_PICKER || rmb) push_undo();
                if (rmb) {
                    put_px(gx, gy, 0);
                } else if (s_tool == TOOL_FILL) {
                    flood_fill(gx, gy, cur_color());
                } else if (s_tool == TOOL_PICKER) {
                    uint32_t c = get_px(gx, gy);
                    if (c >> 24) { set_cur_color(c); s_tool = TOOL_BRUSH; set_status("Цвет взят пипеткой"); }
                } else {
                    put_px(gx, gy, (s_tool == TOOL_ERASER) ? 0 : cur_color());
                }
            } else if (s_tool == TOOL_BRUSH || s_tool == TOOL_ERASER || rmb) {
                uint32_t c = (rmb || s_tool == TOOL_ERASER) ? 0 : cur_color();
                draw_line(s_last_x, s_last_y, gx, gy, c);
                s_last_x = gx;
                s_last_y = gy;
            }
        } else if (!lmb && !rmb) {
            s_stroke = 0;
            s_last_x = -1;
            s_last_y = -1;
        }

        // Отрисовка холста (шахматка для прозрачности + пиксели + сетка)
        ui_frame(w, cv_x - 1, cv_y - 1, cv_w + 2, cv_h + 2, UI_BORDER);
        for (int y = 0; y < s_ch; y++) {
            for (int x = 0; x < s_cw; x++) {
                int px = cv_x + x * cell;
                int py = cv_y + y * cell;
                uint32_t c = get_px(x, y);
                if (c >> 24) {
                    ui_fill(w, px, py, cell, cell, c & 0x00FFFFFF);
                } else {
                    uint32_t chk = ((x + y) & 1) ? 0x24282D : 0x2F353C;
                    ui_fill(w, px, py, cell, cell, chk);
                }
            }
        }
        if (s_grid && cell >= 6) {
            for (int x = 1; x < s_cw; x++) ui_fill(w, cv_x + x * cell, cv_y, 1, cv_h, 0x282E34);
            for (int y = 1; y < s_ch; y++) ui_fill(w, cv_x, cv_y + y * cell, cv_w, 1, 0x282E34);
        }
        if (in_canvas) {
            ui_frame(w, cv_x + gx * cell, cv_y + gy * cell, cell, cell, UI_ACCENT);
        }

        // === 4. ПРАВАЯ ПАНЕЛЬ: ЦВЕТ, RGB, ПАЛИТРА, ПРЕВЬЮ ТАЙЛИНГА 2x2 ===
        int rx = area_w;
        ui_fill(w, rx, WORK_Y, RIGHT_W, area_h, UI_PANEL);
        ui_fill(w, rx, WORK_Y, 1, area_h, UI_BORDER);

        // Текущий цвет + HEX
        int y0 = WORK_Y + 10;
        ui_fill(w, rx + 12, y0, 44, 34, cur_color() & 0x00FFFFFF);
        ui_frame(w, rx + 12, y0, 44, 34, UI_BORDER);
        char hex_c[10];
        fmt_hex_rgb(cur_color(), hex_c);
        ui_text_mono(w, rx + 66, y0 + 2, hex_c, UI_TEXT);
        ui_label_muted(w, rx + 66, y0 + 20, "Текущий цвет");

        // RGB-слайдеры
        int sy0 = y0 + 46;
        ui_text_mono(w, rx + 12, sy0,      "R", 0xE05252);
        ui_slider(w,    rx + 28, sy0 + 4,  RIGHT_W - 42, &s_col_r, 0, 255);
        ui_text_mono(w, rx + 12, sy0 + 24, "G", 0x4EC978);
        ui_slider(w,    rx + 28, sy0 + 28, RIGHT_W - 42, &s_col_g, 0, 255);
        ui_text_mono(w, rx + 12, sy0 + 48, "B", 0x3DAEE9);
        ui_slider(w,    rx + 28, sy0 + 52, RIGHT_W - 42, &s_col_b, 0, 255);

        // Палитра 6x4
        int py0 = sy0 + 78;
        ui_label_muted(w, rx + 12, py0, "Палитра");
        py0 += 20;
        for (int i = 0; i < 24; i++) {
            int col = i % 6;
            int row = i / 6;
            int bx = rx + 12 + col * 33;
            int by = py0 + row * 28;
            ui_fill(w, bx, by, 28, 22, PALETTE[i] & 0x00FFFFFF);
            int sel = (PALETTE[i] == cur_color());
            ui_frame(w, bx, by, 28, 22, sel ? UI_TEXT : UI_BORDER);
            if (ui_mouse_clicked(w) && ui_hit(w, bx, by, 28, 22)) {
                set_cur_color(PALETTE[i]);
                if (s_tool == TOOL_ERASER || s_tool == TOOL_PICKER) s_tool = TOOL_BRUSH;
            }
        }

        // Живое превью: 1:1 и тайлинг 2x2
        int prv_y = py0 + 4 * 28 + 12;
        if (prv_y + 84 < wh - STATUS_H) {
            ui_label_muted(w, rx + 12, prv_y, "Превью (тайлинг 2x2)");
            prv_y += 20;
            int pscale = (s_cw <= 16) ? 2 : 1;
            int tile_px = s_cw * pscale;
            int max_tiles = (s_cw <= 32) ? 2 : 1;
            int px0 = rx + 12;
            ui_fill(w, px0, prv_y, tile_px * max_tiles, tile_px * max_tiles, UI_BG_DARK);
            ui_frame(w, px0 - 1, prv_y - 1, tile_px * max_tiles + 2, tile_px * max_tiles + 2, UI_BORDER);
            for (int tyi = 0; tyi < max_tiles; tyi++) {
                for (int txi = 0; txi < max_tiles; txi++) {
                    for (int y = 0; y < s_ch; y++) {
                        for (int x = 0; x < s_cw; x++) {
                            uint32_t c = get_px(x, y);
                            if (c >> 24) {
                                ui_fill(w, px0 + txi * tile_px + x * pscale,
                                           prv_y + tyi * tile_px + y * pscale,
                                           pscale, pscale, c & 0x00FFFFFF);
                            }
                        }
                    }
                }
            }
        }

        // === 5. СТАТУС-БАР ===
        int st_y = wh - STATUS_H;
        ui_fill(w, 0, st_y, ww, STATUS_H, UI_PANEL);
        ui_hline(w, 0, st_y, ww, UI_BORDER);
        ui_label_muted(w, 10, st_y + 4, s_status);

        if (in_canvas) {
            char xy[32], sx[8], sy[8];
            ui_itoa(gx, sx); ui_itoa(gy, sy);
            int q = 0; xy[0] = '\0';
            q = str_app(xy, q, sizeof(xy), "X: ");
            q = str_app(xy, q, sizeof(xy), sx);
            q = str_app(xy, q, sizeof(xy), "  Y: ");
            str_app(xy, q, sizeof(xy), sy);
            ui_text(w, ww - 10 - ui_text_width(xy), st_y + 4, xy, UI_TEXT);
        }

        ui_end(w);
    }

    ui_close(w);
    ov_exit(0);
    return 0;
}
