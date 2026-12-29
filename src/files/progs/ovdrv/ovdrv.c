// ovdrv.c — GUI «Диспетчер драйверов» для overOS (/desprogs/ovdrv.prg)
// Показывает загруженные .drv драйверы (сисколл 155) и файлы в /drivers/,
// позволяет одним кликом загружать, перезагружать и выгружать драйверы!
#include "libui/ui.h"
#include "libui/libui_ll.h"
#include <stdint.h>

static inline int ov_drvman(const char* cmd, char* out, uint64_t out_max) {
    return (int)(int64_t)ov_sc(155, (uint64_t)cmd, (uint64_t)out, out_max);
}

static const uint16_t icon_drv16[16] = {
    0b0001001001001000, 0b0001001001001000, 0b0011111111111100, 0b1110000000000111,
    0b0010011111100100, 0b0010010000100100, 0b1110010110100111, 0b0010010110100100,
    0b0010010000100100, 0b1110011111100111, 0b0010000000000100, 0b0011111111111100,
    0b0001001001001000, 0b0001001001001000, 0b0000000000000000, 0b0000000000000000,
};

static char s_status_txt[1024];
static char s_last_msg[256];
static ov_dirent_t s_files[16];
static int s_nfiles = 0;
static int s_sel = 0;

static void refresh_all(void) {
    s_status_txt[0] = '\0';
    ov_drvman("list", s_status_txt, sizeof(s_status_txt));
    s_nfiles = ov_listdir("/drivers", s_files, 16);
    if (s_nfiles < 0) s_nfiles = 0;
    if (s_sel >= s_nfiles) s_sel = s_nfiles > 0 ? s_nfiles - 1 : 0;
}

static void str_cat(char* dst, int cap, const char* src) {
    int n = 0;
    while (dst[n] && n < cap - 1) n++;
    while (*src && n < cap - 1) dst[n++] = *src++;
    dst[n] = '\0';
}

static void get_sel_name(char* out, int cap) {
    out[0] = '\0';
    if (s_sel < 0 || s_sel >= s_nfiles) return;
    const char* nm = s_files[s_sel].clean_name[0] ? s_files[s_sel].clean_name : s_files[s_sel].name;
    ov_strlcpy(out, nm, cap);
}

static void get_sel_short(char* out, int cap) {
    get_sel_name(out, cap);
    // Убираем расширение .drv для unload/reload
    int n = 0; while (out[n]) n++;
    if (n > 4 && out[n-4] == '.' && (out[n-3] == 'd' || out[n-3] == 'D')) {
        out[n-4] = '\0';
    }
}

int main(void) {
    if (libui_bind() < 0) ov_exit(1);
    ui_app_id("ovdrv");
    ui_win_t* w = ui_open("Диспетчер драйверов", 560, 380, icon_drv16, WP_FLAG_RESIZABLE);
    if (!w) ov_exit(1);

    ov_strlcpy(s_last_msg, "Готов. Выберите драйвер из /drivers/", sizeof(s_last_msg));
    refresh_all();
    uint64_t last_refresh = ov_ms();

    while (ui_begin(w, 250)) {
        uint64_t now = ov_ms();
        if (now - last_refresh >= 1000) {
            refresh_all();
            last_refresh = now;
        }

        int ww = ui_width(w);
        int hh = ui_height(w);
        ui_clear(w);

        // Заголовок
        ui_fill(w, 0, 0, ww, 36, UI_PANEL);
        ui_text(w, 12, 10, "overOS Driver Manager (.drv)", UI_ACCENT);
        if (ui_button(w, ww - 102, 5, 92, 26, "Обновить")) {
            refresh_all();
            ov_strlcpy(s_last_msg, "Список обновлён", sizeof(s_last_msg));
        }

        // Верхняя панель: активные драйверы в ядре
        ui_label_muted(w, 12, 44, "Активные драйверы в ядре:");
        int box_h = 128;
        ui_fill(w, 12, 64, ww - 24, box_h, UI_BG_DARK);
        ui_frame(w, 12, 64, ww - 24, box_h, UI_BORDER);

        const char* p = s_status_txt;
        int y = 70;
        while (*p && y < 64 + box_h - 14) {
            char line[96];
            int k = 0;
            while (*p && *p != '\n' && k < (int)sizeof(line) - 1) line[k++] = *p++;
            if (*p == '\n') p++;
            line[k] = '\0';
            ui_text_mono(w, 18, y, line, 0xA8E6A3);
            y += 16;
        }

        // Нижняя панель: файлы в /drivers/
        int fy = 64 + box_h + 12;
        ui_label_muted(w, 12, fy, "Файлы в /drivers/:");
        int list_y = fy + 20;
        int list_h = hh - list_y - 74;
        if (list_h < 60) list_h = 60;
        ui_fill(w, 12, list_y, ww - 24, list_h, UI_BG_DARK);
        ui_frame(w, 12, list_y, ww - 24, list_h, UI_BORDER);

        for (int i = 0; i < s_nfiles && (list_y + 6 + i * 24) < (list_y + list_h - 20); i++) {
            const char* nm = s_files[i].clean_name[0] ? s_files[i].clean_name : s_files[i].name;
            int ry = list_y + 4 + i * 24;
            int hovered = (ui_mouse_x(w) >= 14 && ui_mouse_x(w) < ww - 14 &&
                           ui_mouse_y(w) >= ry && ui_mouse_y(w) < ry + 22);
            if (hovered && ui_mouse_clicked(w)) s_sel = i;
            if (i == s_sel) ui_fill(w, 14, ry, ww - 28, 22, UI_ACCENT);
            else if (hovered) ui_fill(w, 14, ry, ww - 28, 22, UI_HOVER);
            ui_text_mono(w, 22, ry + 3, nm, UI_TEXT);
        }

        // Кнопки управления
        int by = hh - 62;
        if (ui_button_accent(w, 12, by, 140, 28, "Перезагрузить")) {
            char sn[64], cmd[128];
            get_sel_short(sn, sizeof(sn));
            if (sn[0]) {
                ov_strlcpy(cmd, "reload ", sizeof(cmd));
                str_cat(cmd, sizeof(cmd), sn);
                ov_drvman(cmd, s_last_msg, sizeof(s_last_msg));
                refresh_all();
            }
        }
        if (ui_button(w, 162, by, 120, 28, "Загрузить")) {
            char fn[64], cmd[128];
            get_sel_name(fn, sizeof(fn));
            if (fn[0]) {
                ov_strlcpy(cmd, "load /drivers/", sizeof(cmd));
                str_cat(cmd, sizeof(cmd), fn);
                ov_drvman(cmd, s_last_msg, sizeof(s_last_msg));
                refresh_all();
            }
        }
        if (ui_button(w, 292, by, 120, 28, "Выгрузить")) {
            char sn[64], cmd[128];
            get_sel_short(sn, sizeof(sn));
            if (sn[0]) {
                ov_strlcpy(cmd, "unload ", sizeof(cmd));
                str_cat(cmd, sizeof(cmd), sn);
                ov_drvman(cmd, s_last_msg, sizeof(s_last_msg));
                refresh_all();
            }
        }

        // Строка статуса внизу
        ui_fill(w, 0, hh - 26, ww, 26, UI_PANEL);
        // Убираем перевод строки из s_last_msg
        for (int i = 0; s_last_msg[i]; i++) if (s_last_msg[i] == '\n') s_last_msg[i] = ' ';
        ui_text(w, 12, hh - 21, s_last_msg, UI_TEXT_MUTED);

        ui_end(w);
    }

    ui_close(w);
    ov_exit(0);
    return 0;
}
