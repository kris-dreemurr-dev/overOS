// Over Hex Reader (ovhex.prg) — GUI-просмотрщик и патчер бинарных файлов overOS.
// Поддерживает режимы HEX (16 байт/стр) и BIN (01010101, 4 байта/стр),
// классическую ASCII-панель, подсветку заголовка DPRG и живую правку байтов (Ctrl+S).
#include <stdint.h>
#include <stddef.h>
#include "libui/ui.h"
#include "libui/libui_ll.h"

#define WIN_W       760
#define WIN_H       480
#define TOOLBAR_H   40
#define HEADER_H    24
#define STATUS_H    26
#define LINE_H      18
#define GUTTER_W    84
#define SCROLLBAR_W 12

#define VIEW_Y      (TOOLBAR_H + HEADER_H)
#define MAX_FILE    (512 * 1024)

// Дополнительные цвета подсветки в духе Breeze
#define COL_DPRG_BG     0x202D3A
#define COL_DPRG_TXT    0x7FCAF2
#define COL_ZERO_TXT    0x5A636B
#define COL_PRINT_TXT   0xFCFCFC
#define COL_BYTE_TXT    0xB8D8EE
#define COL_DIRTY_TXT   0x5BE38A
#define COL_CUR_BG      0x3DAEE9
#define COL_CUR_DIM     0x2B485C
#define COL_ROW_CUR     0x22282E
#define COL_SEP         0x32383E

static const uint16_t icon_ovhex[16] = {
    0b0000000000000000,
    0b0111111111111110,
    0b0100000000000010,
    0b0101111111111010,
    0b0100000000000010,
    0b0101100110011010,
    0b0101100110011010,
    0b0100000000000010,
    0b0101100110011010,
    0b0101100110011010,
    0b0100000000000010,
    0b0101111001111010,
    0b0101111001111010,
    0b0100000000000010,
    0b0111111111111110,
    0b0000000000000000,
};

static uint8_t s_buf[MAX_FILE];
static uint8_t s_dirty[MAX_FILE / 8];
static int     s_len        = 0;
static int     s_truncated  = 0;
static int     s_modified   = 0;

static int     s_cursor     = 0;      // индекс выбранного байта
static int     s_subpos     = 0;      // в HEX: 0..1 (ниббл), в BIN: 0..7 (бит)
static int     s_mode_bin   = 0;      // 0 = HEX (16 B/row), 1 = BIN (4 B/row)
static int     s_pane_ascii = 0;      // 0 = фокус в HEX/BIN, 1 = фокус в ASCII
static int     s_scroll     = 0;      // номер верхней видимой строки
static int     s_view_focus = 1;      // 1 = клавиатура идёт в дампер, 0 = в поле пути
static int     s_sb_drag    = 0;

// Модальное окно повышения прав (root / sudo)
static int     s_auth_open  = 0;      // 1 = показан диалог пароля
static int     s_auth_retry = 0;      // 1 = после успеха открыть файл, 2 = сохранить
static int     s_auth_focus = 0;      // 1 = отдать фокус полю пароля в этом кадре
static char    s_auth_pass[64] = "";
static char    s_auth_err[64]  = "";

static char    s_path[512]   = "/desprogs/ovhex.prg";
static char    s_status[96]  = "Готово";

// --- Вспомогательное форматирование (без libc) ---
static const char HEX_DIGITS[] = "0123456789ABCDEF";

static void set_status(const char* s) {
    ov_strlcpy(s_status, s, sizeof(s_status));
}

static void fmt_hex8(uint8_t v, char* out) {
    out[0] = HEX_DIGITS[(v >> 4) & 0xF];
    out[1] = HEX_DIGITS[v & 0xF];
    out[2] = '\0';
}

static void fmt_hex32(uint32_t v, char* out) {
    for (int i = 7; i >= 0; i--) {
        out[i] = HEX_DIGITS[v & 0xF];
        v >>= 4;
    }
    out[8] = '\0';
}

static void fmt_bin8(uint8_t v, char* out) {
    for (int b = 0; b < 8; b++) {
        out[b] = (v & (1u << (7 - b))) ? '1' : '0';
    }
    out[8] = '\0';
}

static int str_append(char* dst, int pos, int cap, const char* src) {
    while (*src && pos < cap - 1) dst[pos++] = *src++;
    dst[pos] = '\0';
    return pos;
}

static int is_dirty(int idx) {
    if (idx < 0 || idx >= MAX_FILE) return 0;
    return (s_dirty[idx >> 3] & (1u << (idx & 7))) != 0;
}

static void mark_dirty(int idx) {
    if (idx < 0 || idx >= MAX_FILE) return;
    s_dirty[idx >> 3] |= (uint8_t)(1u << (idx & 7));
    s_modified = 1;
}

static void clear_dirty(void) {
    for (int i = 0; i < MAX_FILE / 8; i++) s_dirty[i] = 0;
    s_modified = 0;
}

static int bytes_per_row(void) {
    return s_mode_bin ? 4 : 16;
}

static int is_dprg(void) {
    return s_len >= 64 &&
           s_buf[0] == 'D' && s_buf[1] == 'P' &&
           s_buf[2] == 'R' && s_buf[3] == 'G';
}

static uint64_t read_u64_le(int off) {
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--) v = (v << 8) | s_buf[off + i];
    return v;
}

static uint32_t read_u32_le(int off) {
    return (uint32_t)s_buf[off]
         | ((uint32_t)s_buf[off + 1] << 8)
         | ((uint32_t)s_buf[off + 2] << 16)
         | ((uint32_t)s_buf[off + 3] << 24);
}

// --- Повышение прав (sudo / su root) ---
static void open_auth_dialog(int retry_action, const char* hint) {
    s_auth_open = 1;
    s_auth_retry = retry_action;
    s_auth_focus = 1;
    s_auth_pass[0] = '\0';
    ov_strlcpy(s_auth_err, hint ? hint : "", sizeof(s_auth_err));
}

// --- Работа с файлами ---
static void load_file(const char* path) {
    int fd = ov_open(path, OV_O_RDONLY);
    if (fd < 0) {
        if (ov_getuid() != 0) {
            set_status("Нет доступа — нужен root");
            open_auth_dialog(1, "Файл защищён (0600). Введите пароль:");
        } else {
            set_status("Файл не найден");
        }
        return;
    }
    int total = 0;
    s_truncated = 0;
    while (total < MAX_FILE) {
        int64_t rd = ov_read(fd, s_buf + total, (uint64_t)(MAX_FILE - total));
        if (rd <= 0) break;
        total += (int)rd;
    }
    // Проверим, остался ли хвост за пределами 512 КБ
    if (total == MAX_FILE) {
        uint8_t probe;
        if (ov_read(fd, &probe, 1) > 0) s_truncated = 1;
    }
    ov_close(fd);

    s_len = total;
    s_cursor = 0;
    s_subpos = 0;
    s_scroll = 0;
    clear_dirty();

    if (s_truncated) set_status("Открыт (первые 512 КБ)");
    else if (s_len == 0) set_status("Пустой файл");
    else set_status("Открыт");
}

static void save_file(void) {
    if (s_truncated) {
        set_status("Файл >512 КБ: запись отключена для защиты");
        return;
    }
    int fd = ov_open(s_path, OV_O_WRONLY | OV_O_CREAT);
    if (fd < 0) {
        if (ov_getuid() != 0) {
            set_status("Нет прав на запись — нужен root");
            open_auth_dialog(2, "Запись требует прав root. Введите пароль:");
        } else {
            set_status("Нет доступа на запись");
        }
        return;
    }
    int64_t wr = ov_write(fd, s_buf, (uint64_t)s_len);
    ov_close(fd);
    if (wr == s_len) {
        clear_dirty();
        set_status("Патч сохранён!");
    } else {
        set_status("Ошибка записи");
    }
}

// --- Раскладка колонок (в пикселях) ---
typedef struct {
    int hex_x;
    int ascii_x;
    int sb_x;
} layout_t;

static layout_t calc_layout(int ww) {
    layout_t L;
    L.hex_x = GUTTER_W + 12;
    if (!s_mode_bin) {
        // 16 байт * 3 символа * 8px = 384px + 10px разрыв по центру + 16px отступ
        L.ascii_x = L.hex_x + 16 * 3 * UI_MONO_W + 10 + 16;
    } else {
        // 4 байта * 9 символов * 8px = 288px + 20px отступ
        L.ascii_x = L.hex_x + 4 * 9 * UI_MONO_W + 20;
    }
    L.sb_x = ww - SCROLLBAR_W;
    return L;
}

static int hex_byte_x(const layout_t* L, int col) {
    if (!s_mode_bin) {
        int gap = (col >= 8) ? 10 : 0;
        return L->hex_x + col * 3 * UI_MONO_W + gap;
    }
    return L->hex_x + col * 9 * UI_MONO_W;
}

static int ascii_byte_x(const layout_t* L, int col) {
    return L->ascii_x + col * UI_MONO_W;
}

// --- Обработка клавиатуры ---
static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

static void clamp_cursor(int visible_rows) {
    if (s_len <= 0) {
        s_cursor = 0;
        s_scroll = 0;
        return;
    }
    if (s_cursor < 0) s_cursor = 0;
    if (s_cursor >= s_len) s_cursor = s_len - 1;

    int bpr = bytes_per_row();
    int cur_row = s_cursor / bpr;
    if (cur_row < s_scroll) s_scroll = cur_row;
    if (visible_rows > 0 && cur_row >= s_scroll + visible_rows) {
        s_scroll = cur_row - visible_rows + 1;
    }
}

static void handle_keys(ui_win_t* w, int visible_rows) {
    int ctrl = ui_mods(w) & WP_MOD_CTRL;
    if (ctrl && ui_key_pressed(w, 0x1F)) { // Ctrl+S
        save_file();
        return;
    }
    if (s_len <= 0) return;

    int bpr = bytes_per_row();
    int moved = 0;

    if (ui_key_pressed(w, WP_KEY_TAB)) {
        s_pane_ascii = !s_pane_ascii;
        s_subpos = 0;
    }
    if (ui_key_pressed(w, WP_KEY_LEFT))  { s_cursor--; s_subpos = 0; moved = 1; }
    if (ui_key_pressed(w, WP_KEY_RIGHT)) { s_cursor++; s_subpos = 0; moved = 1; }
    if (ui_key_pressed(w, WP_KEY_UP))    { s_cursor -= bpr; s_subpos = 0; moved = 1; }
    if (ui_key_pressed(w, WP_KEY_DOWN))  { s_cursor += bpr; s_subpos = 0; moved = 1; }
    if (ui_key_pressed(w, WP_KEY_PGUP))  { s_cursor -= bpr * visible_rows; s_subpos = 0; moved = 1; }
    if (ui_key_pressed(w, WP_KEY_PGDN))  { s_cursor += bpr * visible_rows; s_subpos = 0; moved = 1; }
    if (ui_key_pressed(w, WP_KEY_HOME))  { s_cursor = (ctrl ? 0 : (s_cursor / bpr) * bpr); s_subpos = 0; moved = 1; }
    if (ui_key_pressed(w, WP_KEY_END))   { s_cursor = (ctrl ? s_len - 1 : (s_cursor / bpr) * bpr + bpr - 1); s_subpos = 0; moved = 1; }

    if (moved) {
        clamp_cursor(visible_rows);
        return;
    }

    // Ввод новых значений (self-patch!)
    const char* typed = ui_typed(w);
    if (!typed[0] || ctrl) return;

    char ch = typed[0];
    if (s_pane_ascii) {
        // Правка прямо в ASCII-колонке
        if ((uint8_t)ch >= 0x20 && (uint8_t)ch <= 0x7E) {
            s_buf[s_cursor] = (uint8_t)ch;
            mark_dirty(s_cursor);
            if (s_cursor + 1 < s_len) s_cursor++;
            clamp_cursor(visible_rows);
            set_status("* Изменён (Ctrl+S — сохранить)");
        }
    } else if (!s_mode_bin) {
        // Правка в HEX: 2 ниббла на байт
        int hv = hex_val(ch);
        if (hv >= 0) {
            if (s_subpos == 0) {
                s_buf[s_cursor] = (uint8_t)((s_buf[s_cursor] & 0x0F) | (hv << 4));
                s_subpos = 1;
            } else {
                s_buf[s_cursor] = (uint8_t)((s_buf[s_cursor] & 0xF0) | hv);
                s_subpos = 0;
                if (s_cursor + 1 < s_len) s_cursor++;
            }
            mark_dirty(s_cursor);
            clamp_cursor(visible_rows);
            set_status("* Изменён (Ctrl+S — сохранить)");
        }
    } else {
        // Правка в BIN: 8 бит (0 или 1) на байт
        if (ch == '0' || ch == '1') {
            uint8_t mask = (uint8_t)(1u << (7 - s_subpos));
            if (ch == '1') s_buf[s_cursor] |= mask;
            else           s_buf[s_cursor] &= (uint8_t)~mask;
            mark_dirty(s_cursor);
            s_subpos++;
            if (s_subpos >= 8) {
                s_subpos = 0;
                if (s_cursor + 1 < s_len) s_cursor++;
            }
            clamp_cursor(visible_rows);
            set_status("* Изменён (Ctrl+S — сохранить)");
        }
    }
}

int main(void) {
    if (libui_bind() < 0) ov_exit(1);

    char arg[512];
    if (ov_get_arg(arg, sizeof(arg)) > 0 && arg[0]) {
        ov_strlcpy(s_path, arg, sizeof(s_path));
    }
    load_file(s_path);

    ui_app_id("ovhex");
    ui_win_t* w = ui_open("Over Hex Reader", WIN_W, WIN_H, icon_ovhex, WP_FLAG_RESIZABLE);
    if (!w) ov_exit(1);

    while (ui_begin(w, UI_WAIT)) {
        int ww = ui_width(w);
        int wh = ui_height(w);
        int view_h = wh - VIEW_Y - STATUS_H;
        if (view_h < LINE_H) view_h = LINE_H;
        int visible_rows = view_h / LINE_H;

        const char* req = ui_open_request(w);
        if (req[0]) {
            ov_strlcpy(s_path, req, sizeof(s_path));
            load_file(s_path);
        }

        // === 1. ВЕРХНЯЯ ПАНЕЛЬ (TOOLBAR) ===
        ui_fill(w, 0, 0, ww, TOOLBAR_H, UI_PANEL);
        ui_hline(w, 0, TOOLBAR_H - 1, ww, UI_BORDER);

        int is_root = (ov_getuid() == 0);
        int do_open = 0, do_save = 0, do_mode = 0, do_root = 0;
        int tb_x = 344;
        int tb_w = ww - tb_x - 8;
        if (tb_w < 80) tb_w = 80;

        if (!s_auth_open) {
            do_open = ui_button(w, 8, 7, 76, 26, "Открыть");
            do_save = s_modified
                ? ui_button_accent(w, 90, 7, 88, 26, "Сохранить")
                : ui_button(w, 90, 7, 88, 26, "Сохранить");
            do_mode = ui_button(w, 184, 7, 94, 26, s_mode_bin ? "Режим: BIN" : "Режим: HEX");
            do_root = is_root
                ? ui_button_accent(w, 284, 7, 52, 26, "ROOT")
                : ui_button(w, 284, 7, 52, 26, "root");
            if (ui_textbox(w, tb_x, 7, tb_w, s_path, sizeof(s_path))) {
                do_open = 1;
            }
        } else {
            // Пока открыт диалог пароля — рисуем пассивную заглушку тулбара
            ui_fill(w, tb_x, 7, tb_w, 26, UI_BG_DARK);
            ui_frame(w, tb_x, 7, tb_w, 26, UI_BORDER);
            ui_text(w, tb_x + 8, 12, s_path, UI_TEXT_MUTED);
        }

        if (do_root) {
            if (is_root) set_status("Уже с правами root (uid=0)");
            else open_auth_dialog(0, "Введите пароль root или sudo:");
        }
        if (do_mode) {
            int old_cursor = s_cursor;
            s_mode_bin = !s_mode_bin;
            s_subpos = 0;
            s_scroll = old_cursor / bytes_per_row();
        }
        if (do_save) save_file();
        if (do_open) load_file(s_path);

        // === 2. ЗАГОЛОВОК КОЛОНОК (HEADER BAR) ===
        layout_t L = calc_layout(ww);
        ui_fill(w, 0, TOOLBAR_H, ww, HEADER_H, UI_BG);
        ui_hline(w, 0, VIEW_Y - 1, ww, UI_BORDER);

        ui_text_mono(w, 10, TOOLBAR_H + 4, "OFFSET", UI_TEXT_MUTED);
        if (!s_mode_bin) {
            for (int c = 0; c < 16; c++) {
                char h[3];
                fmt_hex8((uint8_t)c, h);
                ui_text_mono(w, hex_byte_x(&L, c), TOOLBAR_H + 4, h, UI_TEXT_MUTED);
            }
        } else {
            for (int c = 0; c < 4; c++) {
                char hdr[9] = "BYTE +0 ";
                hdr[6] = (char)('0' + c);
                ui_text_mono(w, hex_byte_x(&L, c), TOOLBAR_H + 4, hdr, UI_TEXT_MUTED);
            }
        }
        ui_text_mono(w, L.ascii_x, TOOLBAR_H + 4, "ASCII", UI_TEXT_MUTED);

        // Бейдж DPRG справа в шапке, если открыт бинарник overOS
        if (is_dprg()) {
            char badge[48], n_ver[12], n_sz[16];
            ui_itoa((int)read_u32_le(4), n_ver);
            ui_itoa((int)read_u64_le(24), n_sz);
            int p = 0;
            badge[0] = '\0';
            p = str_append(badge, p, sizeof(badge), "DPRG v");
            p = str_append(badge, p, sizeof(badge), n_ver);
            p = str_append(badge, p, sizeof(badge), " | ");
            p = str_append(badge, p, sizeof(badge), n_sz);
            p = str_append(badge, p, sizeof(badge), " B");
            int bw = ui_text_width(badge);
            int bx = ww - SCROLLBAR_W - bw - 12;
            if (bx > L.ascii_x + 44) {
                ui_fill(w, bx - 6, TOOLBAR_H + 2, bw + 12, HEADER_H - 5, COL_DPRG_BG);
                ui_text(w, bx, TOOLBAR_H + 4, badge, COL_DPRG_TXT);
            }
        }

        // === 3. ВВОД МЫШИ И КЛАВИАТУРЫ В ОБЛАСТИ ДАМПА ===
        int bpr = bytes_per_row();
        int total_rows = (s_len + bpr - 1) / bpr;
        if (total_rows < 1) total_rows = 1;
        int max_scroll = total_rows - visible_rows;
        if (max_scroll < 0) max_scroll = 0;

        int mx = ui_mouse_x(w);
        int my = ui_mouse_y(w);
        int in_view = ui_hit(w, 0, VIEW_Y, L.sb_x, view_h);
        int in_sb   = ui_hit(w, L.sb_x, VIEW_Y, SCROLLBAR_W, view_h);

        if (!s_auth_open && ui_mouse_clicked(w)) {
            if (in_sb && max_scroll > 0) {
                s_sb_drag = 1;
                s_view_focus = 1;
            } else if (in_view) {
                s_view_focus = 1;
                int row = s_scroll + (my - VIEW_Y) / LINE_H;
                if (row >= 0 && row < total_rows && s_len > 0) {
                    int clicked_col = -1;
                    int clicked_ascii = 0;
                    // Проверяем клик по HEX/BIN-колонке
                    int cell_w = s_mode_bin ? (8 * UI_MONO_W) : (2 * UI_MONO_W);
                    for (int c = 0; c < bpr; c++) {
                        int bx = hex_byte_x(&L, c);
                        if (mx >= bx - 3 && mx < bx + cell_w + 5) {
                            clicked_col = c;
                            clicked_ascii = 0;
                            break;
                        }
                    }
                    // Проверяем клик по ASCII-колонке
                    if (clicked_col < 0) {
                        for (int c = 0; c < bpr; c++) {
                            int ax = ascii_byte_x(&L, c);
                            if (mx >= ax && mx < ax + UI_MONO_W) {
                                clicked_col = c;
                                clicked_ascii = 1;
                                break;
                            }
                        }
                    }
                    if (clicked_col >= 0) {
                        int idx = row * bpr + clicked_col;
                        if (idx >= s_len) idx = s_len - 1;
                        s_cursor = idx;
                        s_subpos = 0;
                        s_pane_ascii = clicked_ascii;
                    }
                }
            } else if (ui_hit(w, tb_x, 0, tb_w, TOOLBAR_H)) {
                s_view_focus = 0;
            }
        }

        if (!ui_mouse_down(w)) s_sb_drag = 0;
        if (s_sb_drag && max_scroll > 0) {
            int rel = my - VIEW_Y;
            if (rel < 0) rel = 0;
            if (rel > view_h) rel = view_h;
            s_scroll = (rel * max_scroll) / view_h;
        }

        // Колесо мыши и клавиатура (только когда диалог пароля закрыт)
        if (!s_auth_open) {
            int sc = ui_scroll(w);
            if (sc != 0) {
                s_scroll += sc * 3;
                if (s_scroll < 0) s_scroll = 0;
                if (s_scroll > max_scroll) s_scroll = max_scroll;
            }
            if (s_view_focus) handle_keys(w, visible_rows);
        }
        if (s_scroll < 0) s_scroll = 0;
        if (s_scroll > max_scroll) s_scroll = max_scroll;

        // === 4. ОТРИСОВКА ОБЛАСТИ ДАМПА ===
        ui_fill(w, 0, VIEW_Y, ww, view_h, UI_BG_DARK);
        ui_fill(w, 0, VIEW_Y, GUTTER_W, view_h, UI_BG);
        // Вертикальные разделители (через 1px fill)
        ui_fill(w, GUTTER_W, VIEW_Y, 1, view_h, COL_SEP);
        ui_fill(w, L.ascii_x - 10, VIEW_Y, 1, view_h, COL_SEP);

        int dprg_file = is_dprg();
        int cur_row = (s_len > 0) ? (s_cursor / bpr) : -1;

        for (int r = 0; r < visible_rows; r++) {
            int row = s_scroll + r;
            int base = row * bpr;
            if (base >= s_len && row > 0) break;

            int y = VIEW_Y + r * LINE_H;
            if (row == cur_row) {
                ui_fill(w, GUTTER_W + 1, y, L.sb_x - GUTTER_W - 1, LINE_H, COL_ROW_CUR);
            }

            // Левая колонка: смещение (адрес)
            char off_s[10];
            fmt_hex32((uint32_t)base, off_s);
            ui_text_mono(w, 10, y + 1, off_s, (row == cur_row) ? UI_ACCENT : UI_TEXT_MUTED);

            // Средняя (HEX/BIN) и правая (ASCII) колонки
            for (int c = 0; c < bpr; c++) {
                int idx = base + c;
                if (idx >= s_len) break;

                uint8_t v = s_buf[idx];
                int is_cur = (idx == s_cursor);
                int dirty = is_dirty(idx);
                int in_hdr = (dprg_file && idx < 64);

                int bx = hex_byte_x(&L, c);
                int ax = ascii_byte_x(&L, c);
                int cell_w = s_mode_bin ? (8 * UI_MONO_W) : (2 * UI_MONO_W);

                // Подсветка заголовка DPRG (первые 64 байта)
                if (in_hdr && !is_cur) {
                    ui_fill(w, bx - 2, y + 1, cell_w + 4, LINE_H - 2, COL_DPRG_BG);
                }

                // Подсветка выбранного байта в обеих панелях
                if (is_cur) {
                    uint32_t hex_bg = (!s_pane_ascii && s_view_focus) ? COL_CUR_BG : COL_CUR_DIM;
                    uint32_t asc_bg = ( s_pane_ascii && s_view_focus) ? COL_CUR_BG : COL_CUR_DIM;
                    ui_fill(w, bx - 2, y + 1, cell_w + 4, LINE_H - 2, hex_bg);
                    ui_fill(w, ax,     y + 1, UI_MONO_W,  LINE_H - 2, asc_bg);
                    // Подчёркивание активного ниббла/бита при редактировании
                    if (!s_pane_ascii && s_view_focus) {
                        ui_fill(w, bx + s_subpos * UI_MONO_W, y + LINE_H - 3, UI_MONO_W, 2, UI_TEXT);
                    }
                }

                // Цвет байта
                uint32_t col;
                if (is_cur && !s_pane_ascii && s_view_focus) col = 0x101418;
                else if (dirty)                              col = COL_DIRTY_TXT;
                else if (in_hdr)                             col = COL_DPRG_TXT;
                else if (v == 0)                             col = COL_ZERO_TXT;
                else if (v >= 0x20 && v <= 0x7E)             col = COL_PRINT_TXT;
                else                                         col = COL_BYTE_TXT;

                if (!s_mode_bin) {
                    char hs[3];
                    fmt_hex8(v, hs);
                    ui_text_mono(w, bx, y + 1, hs, col);
                } else {
                    char bs[9];
                    fmt_bin8(v, bs);
                    ui_text_mono(w, bx, y + 1, bs, col);
                }

                // ASCII-символ (классические точки для непечатных байт)
                char as[2];
                int printable = (v >= 0x20 && v <= 0x7E);
                as[0] = printable ? (char)v : '.';
                as[1] = '\0';

                uint32_t acol;
                if (is_cur && s_pane_ascii && s_view_focus) acol = 0x101418;
                else if (dirty)                             acol = COL_DIRTY_TXT;
                else if (printable)                         acol = COL_PRINT_TXT;
                else                                        acol = COL_ZERO_TXT;

                if (ax + UI_MONO_W < L.sb_x) {
                    ui_text_mono(w, ax, y + 1, as, acol);
                }
            }
        }

        // Полоса прокрутки справа
        ui_fill(w, L.sb_x, VIEW_Y, SCROLLBAR_W, view_h, UI_BG);
        if (max_scroll > 0) {
            int thumb_h = (visible_rows * view_h) / total_rows;
            if (thumb_h < 22) thumb_h = 22;
            if (thumb_h > view_h) thumb_h = view_h;
            int thumb_y = VIEW_Y + (s_scroll * (view_h - thumb_h)) / max_scroll;
            ui_fill(w, L.sb_x + 2, thumb_y, SCROLLBAR_W - 4, thumb_h,
                    s_sb_drag ? UI_ACCENT : UI_BORDER);
        }

        // === 5. НИЖНЯЯ ПАНЕЛЬ (СТАТУС + ИНСПЕКТОР БАЙТА) ===
        int sy = wh - STATUS_H;
        ui_fill(w, 0, sy, ww, STATUS_H, UI_PANEL);
        ui_hline(w, 0, sy, ww, UI_BORDER);

        ui_text(w, 10, sy + 5, s_status, s_modified ? COL_DIRTY_TXT : UI_TEXT_MUTED);

        if (s_len > 0) {
            uint8_t cv = s_buf[s_cursor];
            char info[128], off_s[10], hx[3], dc[8], bn[9], sz[16];
            fmt_hex32((uint32_t)s_cursor, off_s);
            fmt_hex8(cv, hx);
            ui_itoa((int)cv, dc);
            fmt_bin8(cv, bn);
            ui_itoa(s_len, sz);

            int p = 0;
            info[0] = '\0';
            p = str_append(info, p, sizeof(info), "0x");
            p = str_append(info, p, sizeof(info), off_s);
            p = str_append(info, p, sizeof(info), " | Hex: ");
            p = str_append(info, p, sizeof(info), hx);
            p = str_append(info, p, sizeof(info), " | Dec: ");
            p = str_append(info, p, sizeof(info), dc);
            p = str_append(info, p, sizeof(info), " | Bin: ");
            p = str_append(info, p, sizeof(info), bn);
            p = str_append(info, p, sizeof(info), " | ");
            p = str_append(info, p, sizeof(info), sz);
            p = str_append(info, p, sizeof(info), " B");

            int iw = ui_text_width(info);
            ui_text(w, ww - 10 - iw, sy + 5, info, UI_TEXT);
        }

        // === 6. МОДАЛЬНОЕ ОКНО ПОВЫШЕНИЯ ПРАВ (ROOT / SUDO) ===
        if (s_auth_open) {
            int dw = 360, dh = 148;
            int dx = (ww - dw) / 2;
            int dy = (wh - dh) / 2;
            ui_fill(w, dx - 2, dy - 2, dw + 4, dh + 4, 0x111417);
            ui_fill(w, dx, dy, dw, dh, UI_PANEL);
            ui_frame(w, dx, dy, dw, dh, UI_ACCENT);

            ui_text(w, dx + 16, dy + 14, "Доступ администратора (root)", UI_TEXT);
            ui_text(w, dx + 16, dy + 36, s_auth_err, UI_TEXT_MUTED);

            if (s_auth_focus) {
                ui_focus_next_textbox(w);
                s_auth_focus = 0;
            }
            int submit = ui_password(w, dx + 16, dy + 62, dw - 32, s_auth_pass, sizeof(s_auth_pass));
            int ok = ui_button_accent(w, dx + dw - 188, dy + 104, 84, 28, "Войти");
            int cancel = ui_button(w, dx + dw - 96, dy + 104, 80, 28, "Отмена");
            if (ui_key_pressed(w, WP_KEY_ESC)) cancel = 1;

            if (cancel) {
                s_auth_open = 0;
                s_auth_pass[0] = '\0';
            } else if (submit || ok) {
                int res = ov_sudo(s_auth_pass);
                if (res != 0) res = ov_su("root", s_auth_pass);
                s_auth_pass[0] = '\0';
                if (res == 0) {
                    int retry = s_auth_retry;
                    s_auth_open = 0;
                    s_auth_retry = 0;
                    set_status("Права root получены!");
                    if (retry == 1) load_file(s_path);
                    else if (retry == 2) save_file();
                } else {
                    ov_strlcpy(s_auth_err, "Неверный пароль. Попробуйте снова:", sizeof(s_auth_err));
                    s_auth_focus = 1;
                }
            }
        }

        ui_end(w);
    }

    ui_close(w);
    ov_exit(0);
    return 0;
}
