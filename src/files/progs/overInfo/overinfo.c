// =============================================================================
// overInfo — сведения о железе в духе AIDA64 / HWiNFO.
//
// Слева разделы (сводка, процессор, датчики, плата, память, видео,
// накопители, шина PCI, система), справа — строки «параметр: значение».
// Данные собирает probe.c; датчики и загрузка обновляются раз в секунду,
// остальное снято при запуске. «Сохранить отчёт» пишет все разделы текстом
// в домашнюю папку — его можно отправить, как отчёт AIDA.
//
// Раньше то же самое делали модули ядра cpu.sys, gpu.sys и hwinfo.sys:
// печатали в консоль строки, написанные под один ноутбук. Их больше нет.
// =============================================================================

#include "ovos.h"
#include "libui/ui.h"
#include "libui/libui_ll.h"
#include "probe.h"

#define SIDE_W   210
#define HEAD_H   52
#define LINE_H   20
#define KEY_W    250
#define MAX_ROWS 400

static row_t s_row_buf[MAX_ROWS];
static rows_t s_rows = { s_row_buf, 0, MAX_ROWS };

// ------------------------------------------------------- перенос по словам
// Рисует (draw = 1) или только считает строки текста шириной не больше maxw
static int wrap(ui_win_t* w, int x, int y, int maxw, const char* t, uint32_t col, int draw) {
    char line[256];
    int ln = 0, lines = 0;
    const char* p = t;
    while (*p) {
        const char* q = p;
        while (*q && *q != ' ') q++;
        while (*q == ' ') q++;
        int wl = (int)(q - p);
        if (ln + wl >= (int)sizeof line - 1) wl = (int)sizeof line - 1 - ln;
        char tmp[256];
        ov_memcpy(tmp, line, (size_t)ln);
        ov_memcpy(tmp + ln, p, (size_t)wl);
        int tl = ln + wl;
        while (tl > 0 && tmp[tl - 1] == ' ') tl--;
        tmp[tl] = 0;
        if (ln && ui_text_width(tmp) > maxw) {           // слово — на новую строку
            while (ln > 0 && line[ln - 1] == ' ') ln--;
            line[ln] = 0;
            if (draw) ui_text(w, x, y + lines * LINE_H, line, col);
            lines++;
            ln = 0;
            continue;
        }
        ov_memcpy(line + ln, p, (size_t)wl);
        ln += wl;
        p = q;
        if (wl == 0) break;
    }
    if (ln) {
        while (ln > 0 && line[ln - 1] == ' ') ln--;
        line[ln] = 0;
        if (draw) ui_text(w, x, y + lines * LINE_H, line, col);
        lines++;
    }
    return lines ? lines : 1;
}

static int row_height(const row_t* r, int vw) {
    if (r->kind == ROW_HEAD) return 38;
    if (r->kind == ROW_NOTE) return wrap(0, 0, 0, vw, r->val, 0, 0) * LINE_H + 6;
    return wrap(0, 0, 0, vw - KEY_W, r->val, 0, 0) * LINE_H + 4;
}

// ------------------------------------------------------------------- отчёт
static char s_report[256 * 1024];
static char s_status[160];
static uint64_t s_status_until = 0;

static void status(const char* a, const char* b) {
    ov_strlcpy(s_status, a, sizeof s_status);
    if (b) {
        int n = ov_strlen(s_status);
        ov_strlcpy(s_status + n, b, (int)sizeof s_status - n);
    }
    s_status_until = ov_ms() + 6000;
}

static int rep_put(int n, const char* s) {
    while (*s && n < (int)sizeof s_report - 1) s_report[n++] = *s++;
    return n;
}

static void save_report(void) {
    int n = 0;
    n = rep_put(n, "overInfo — отчёт о компьютере\n");
    for (int pg = 0; pg < PG_COUNT; pg++) {
        page_build(pg, &s_rows);
        n = rep_put(n, "\n==================== ");
        n = rep_put(n, PAGE_NAMES[pg]);
        n = rep_put(n, " ====================\n");
        for (int i = 0; i < s_rows.n; i++) {
            const row_t* r = &s_rows.r[i];
            if (r->kind == ROW_HEAD) { n = rep_put(n, "\n["); n = rep_put(n, r->key); n = rep_put(n, "]\n"); }
            else if (r->kind == ROW_NOTE) { n = rep_put(n, "  * "); n = rep_put(n, r->val); n = rep_put(n, "\n"); }
            else { n = rep_put(n, "  "); n = rep_put(n, r->key); n = rep_put(n, ": "); n = rep_put(n, r->val); n = rep_put(n, "\n"); }
        }
    }
    s_report[n] = 0;
    ov_user_t u;
    char path[96];
    if (ov_getpwuid(ov_getuid(), &u) == 1 && u.home[0]) ov_strlcpy(path, u.home, sizeof path);
    else ov_strlcpy(path, "/root", sizeof path);
    int pl = ov_strlen(path);
    ov_strlcpy(path + pl, "/overinfo.txt", (int)sizeof path - pl);
    int fd = ov_open(path, OV_O_WRONLY | OV_O_CREAT);
    if (fd < 0) { status("Не удалось создать ", path); return; }
    int64_t w = ov_write(fd, s_report, (uint64_t)n);
    ov_close(fd);
    if (w != n) status("Ошибка записи ", path);
    else status("Отчёт сохранён: ", path);
}

// --------------------------------------------------------------------- окно
int main(void) {
    libui_bind();
    ui_app_id("overinfo");
    ui_win_t* w = ui_open("overInfo — сведения о компьютере", 980, 660, 0, WP_FLAG_RESIZABLE);
    if (!w) return 1;
    ui_redraw_all(w);
    probe_init();

    int page = PG_SUMMARY, scroll = 0;
    int save_pending = 0;            // 1 — показать «Сохраняю», 2 — записать
    uint64_t last_tick = ov_ms();

    while (ui_begin(w, 1000)) {
        const int W = ui_width(w), H = ui_height(w);
        uint64_t now = ov_ms();
        if (now - last_tick >= 1000) { probe_tick(); last_tick = now; }
        if (save_pending == 2) { save_report(); save_pending = 0; }
        else if (save_pending == 1) { save_pending = 2; ui_request_frame(w); }

        // --- ввод: разделы слева, прокрутка колесом и клавишами
        int mx = ui_mouse_x(w), my = ui_mouse_y(w);
        for (int i = 0; i < PG_COUNT; i++) {
            int y = 60 + i * 36;
            if (ui_mouse_clicked(w) && mx < SIDE_W && my >= y && my < y + 34 && page != i) { page = i; scroll = 0; }
        }
        if (ui_key_pressed(w, WP_KEY_TAB)) { page = (page + 1) % PG_COUNT; scroll = 0; }
        int step = 0;
        if (mx >= SIDE_W) step += ui_scroll(w) * 60;
        if (ui_key_pressed(w, WP_KEY_DOWN)) step += 40;
        if (ui_key_pressed(w, WP_KEY_UP)) step -= 40;
        if (ui_key_pressed(w, WP_KEY_PGDN)) step += H - HEAD_H - 40;
        if (ui_key_pressed(w, WP_KEY_PGUP)) step -= H - HEAD_H - 40;
        if (ui_key_pressed(w, WP_KEY_HOME)) scroll = 0;
        scroll += step;

        page_build(page, &s_rows);
        const int x0 = SIDE_W + 24, vw = W - x0 - 28;
        int total = 12;
        for (int i = 0; i < s_rows.n; i++) total += row_height(&s_rows.r[i], vw);
        int view = H - HEAD_H;
        int maxs = total > view ? total - view : 0;
        if (ui_key_pressed(w, WP_KEY_END)) scroll = maxs;
        if (scroll > maxs) scroll = maxs;
        if (scroll < 0) scroll = 0;

        // --- содержимое
        ui_fill(w, SIDE_W, 0, W - SIDE_W, H, UI_BG);
        int y = HEAD_H + 6 - scroll;
        for (int i = 0; i < s_rows.n; i++) {
            const row_t* r = &s_rows.r[i];
            int rh = row_height(r, vw);
            if (y + rh >= HEAD_H && y < H) {
                if (r->kind == ROW_HEAD) {
                    ui_text(w, x0, y + 12, r->key, UI_ACCENT);
                    ui_hline(w, x0, y + 33, vw, UI_BORDER);
                } else if (r->kind == ROW_NOTE) {
                    wrap(w, x0, y + 2, vw, r->val, UI_TEXT_MUTED, 1);
                } else {
                    ui_text(w, x0, y + 2, r->key, UI_TEXT_MUTED);
                    wrap(w, x0 + KEY_W, y + 2, vw - KEY_W, r->val, r->color ? r->color : UI_TEXT, 1);
                }
            }
            y += rh;
        }
        if (maxs > 0) {                                   // полоса прокрутки
            int th = view * view / total;
            if (th < 30) th = 30;
            int ty = HEAD_H + (view - th) * scroll / maxs;
            ui_fill(w, W - 8, HEAD_H, 4, view, UI_PANEL);
            ui_fill(w, W - 8, ty, 4, th, UI_BORDER);
        }
        // Заголовок раздела — поверх уехавших строк
        ui_fill(w, SIDE_W, 0, W - SIDE_W, HEAD_H, UI_BG);
        ui_text(w, x0, 18, PAGE_NAMES[page], UI_TEXT);
        if (page == PG_SENSORS) ui_text(w, x0 + ui_text_width(PAGE_NAMES[page]) + 14, 18, "обновляется раз в секунду", UI_TEXT_MUTED);
        ui_hline(w, SIDE_W, HEAD_H - 1, W - SIDE_W, UI_BORDER);

        // --- боковая панель
        ui_fill(w, 0, 0, SIDE_W, H, UI_BG_DARK);
        ui_text(w, 20, 20, "overInfo", UI_ACCENT);
        for (int i = 0; i < PG_COUNT; i++) {
            int yy = 60 + i * 36;
            int hot = mx < SIDE_W && my >= yy && my < yy + 34;
            if (i == page) {
                ui_fill(w, 8, yy, SIDE_W - 16, 32, UI_HOVER);
                ui_fill(w, 8, yy + 6, 3, 20, UI_ACCENT);
            } else if (hot) {
                ui_fill(w, 8, yy, SIDE_W - 16, 32, UI_PANEL);
            }
            ui_text(w, 24, yy + 8, PAGE_NAMES[i], i == page ? UI_TEXT : 0xC8CDD2);
        }
        // Запись идёт в сисколле и на флешке занимает заметное время: сначала
        // кадр с «Сохраняю...», сама запись — в начале следующего
        if (ui_button(w, 14, H - 48, SIDE_W - 28, 32, "Сохранить отчёт") && !save_pending) {
            save_pending = 1;
            status("Сохраняю отчёт...", 0);
            ui_request_frame(w);
        }
        if (s_status[0] && now < s_status_until) wrap(w, 16, H - 100, SIDE_W - 28, s_status, UI_TEXT_MUTED, 1);
        ui_end(w);
    }
    ui_close(w);
    return 0;
}
