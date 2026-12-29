// quakegeneric_overos.c — оконный Desktop-порт Quake 1 на libui.ll!
#include "quakegeneric/quakegeneric.h"
#include "libui/ui.h"
#include "libui/libui_ll.h"
#include <stddef.h>

#define SRC_W 800
#define SRC_H 450
#define WIN_W 800
#define WIN_H 450

static const unsigned char scancode_to_quake[128] = {
    [0x01] = 27,  [0x02] = '1', [0x03] = '2', [0x04] = '3', [0x05] = '4',
    [0x06] = '5', [0x07] = '6', [0x08] = '7', [0x09] = '8', [0x0A] = '9',
    [0x0B] = '0', [0x0C] = '-', [0x0D] = '=', [0x0E] = 127, [0x0F] = 9,
    [0x10] = 'q', [0x11] = 'w', [0x12] = 'e', [0x13] = 'r', [0x14] = 't',
    [0x15] = 'y', [0x16] = 'u', [0x17] = 'i', [0x18] = 'o', [0x19] = 'p',
    [0x1A] = '[', [0x1B] = ']', [0x1C] = 13,  [0x1D] = 133, [0x1E] = 'a',
    [0x1F] = 's', [0x20] = 'd', [0x21] = 'f', [0x22] = 'g', [0x23] = 'h',
    [0x24] = 'j', [0x25] = 'k', [0x26] = 'l', [0x27] = ';', [0x28] = '\'',
    [0x29] = '`', [0x2A] = 134, [0x2B] = '\\',[0x2C] = 'z', [0x2D] = 'x',
    [0x2E] = 'c', [0x2F] = 'v', [0x30] = 'b', [0x31] = 'n', [0x32] = 'm',
    [0x33] = ',', [0x34] = '.', [0x35] = '/', [0x36] = 134, [0x37] = '*',
    [0x38] = 132, [0x39] = ' ',
    [0x3B] = 135, [0x3C] = 136, [0x3D] = 137, [0x3E] = 138, [0x3F] = 139,
    [0x40] = 140, [0x41] = 141, [0x42] = 142, [0x43] = 143, [0x44] = 144,
    [0x47] = 151, [0x48] = 128, [0x49] = 150, [0x4B] = 130, [0x4D] = 131,
    [0x4F] = 152, [0x50] = 129, [0x51] = 149, [0x52] = 147, [0x53] = 148,
    [0x57] = 145, [0x58] = 146
};

static const uint16_t icon_q1[16] = {
    0b0000011111100000, 0b0001100000011000, 0b0010010000100100, 0b0100100000010010,
    0b0101000000001010, 0b1001000000001001, 0b1001000110001001, 0b1000111111110001,
    0b1000001111000001, 0b0100000110000010, 0b0100000110000010, 0b0010000110000100,
    0b0001100110011000, 0b0000011111100000, 0b0000000110000000, 0b0000000000000000,
};

static ui_win_t* s_win = NULL;
static int       s_fullscreen = 0;
static uint32_t  local_palette[256];
static int       s_key_q[64];
static int       s_kq_head = 0, s_kq_tail = 0;
static int       s_mdx = 0, s_mdy = 0;
static uint8_t   s_btn_now = 0, s_btn_sent = 0;

extern void Cbuf_AddText(char *text);
extern void S_Shutdown(void);
extern void *memset(void *s, int c, size_t n);

static void qg_toggle_fullscreen(void) {
    if (!s_win) return;
    int was_grabbed = ui_grabbed(s_win);
    ui_end(s_win);
    ui_close(s_win);
    s_win = NULL;

    s_fullscreen = !s_fullscreen;
    int tw = WIN_W, th = WIN_H;
    if (s_fullscreen) {
        ov_display_info_t di;
        memset(&di, 0, sizeof(di));
        if (ov_display_info(&di) == 0 && di.cur_w >= 800 && di.cur_h >= 450) {
            tw = (int)di.cur_w;
            th = (int)di.cur_h - 60;
        } else {
            tw = 1600;
            th = 840;
        }
    }
    ui_app_id("quake");
    s_win = ui_open("Quake", tw, th, icon_q1, WP_FLAG_RESIZABLE);
    if (!s_win) ov_exit(1);
    ui_redraw_all(s_win);
    if (was_grabbed) ui_grab(s_win, 1);
}

static void qg_apply_default_config(void) {
    static int done = 0;
    if (done) return;
    done = 1;
    static char cfg[] =
        "fov 90\n"
        "sensitivity 3\n"
        "lookspring 0\n"
        "+mlook\n"
        "bind w +forward\n"
        "bind s +back\n"
        "bind a +moveleft\n"
        "bind d +moveright\n"
        "bind space +jump\n"
        "bind shift +speed\n"
        "bind mouse1 +attack\n"
        "bind mouse2 +jump\n"
        "bind ctrl +attack\n";
    Cbuf_AddText(cfg);
}

void QG_Init(void) {
    if (s_win) return;
    ov_chdir("/programs/Quake");
    if (libui_bind() < 0) ov_exit(1);
    ui_app_id("quake");
    s_win = ui_open("Quake", WIN_W, WIN_H, icon_q1, WP_FLAG_RESIZABLE);
    if (!s_win) ov_exit(1);
    ui_redraw_all(s_win);
}

void QG_SetPalette(unsigned char palette[768]) {
    for (int i = 0; i < 256; i++) {
        uint32_t r = palette[i * 3 + 0];
        uint32_t g = palette[i * 3 + 1];
        uint32_t b = palette[i * 3 + 2];
        local_palette[i] = (r << 16) | (g << 8) | b;
    }
}

void QG_DrawFrame(void *pixels) {
    if (!s_win) return;
    qg_apply_default_config();

    if (!ui_begin(s_win, 0)) {
        S_Shutdown();
        ui_close(s_win);
        ov_exit(0);
    }

    int btns = ui_buttons(s_win);
    if (!ui_grabbed(s_win) && (btns & 1)) {
        ui_grab(s_win, 1);
    }
    if (ui_grabbed(s_win)) {
        int dx = 0, dy = 0;
        ui_motion(s_win, &dx, &dy);
        s_mdx += dx * 2;
        s_mdy += dy * 2;
        s_btn_now = (uint8_t)(btns & 7);
    } else {
        s_btn_now = 0;
    }

    int raw[32];
    int n = ui_raw_keys(s_win, raw, 32);
    int do_fs_toggle = 0;
    for (int i = 0; i < n; i++) {
        if (raw[i] == 0x57) { // F11 make -> toggle fullscreen
            do_fs_toggle = 1;
            continue;
        }
        int next = (s_kq_tail + 1) & 63;
        if (next != s_kq_head) {
            s_key_q[s_kq_tail] = raw[i];
            s_kq_tail = next;
        }
    }
    if (do_fs_toggle) {
        qg_toggle_fullscreen();
        return;
    }

    // Масштабирование SRC_W x SRC_H (800x450, 16:9) с сохранением пропорций!
    uint8_t* p8 = (uint8_t*)pixels;
    int dw = ui_width(s_win);
    int dh = ui_height(s_win);
    uint32_t* dst = ui_pixels(s_win);
    if (dw == SRC_W && dh == SRC_H) {
        for (int i = 0; i < SRC_W * SRC_H; i++) {
            dst[i] = local_palette[p8[i]];
        }
    } else if (dw > 0 && dh > 0) {
        int out_w = dw, out_h = dh;
        if (dw * SRC_H > dh * SRC_W) {
            out_w = (dh * SRC_W) / SRC_H;
        } else {
            out_h = (dw * SRC_H) / SRC_W;
        }
        if (out_w < 1) out_w = 1;
        if (out_h < 1) out_h = 1;
        int ox = (dw - out_w) / 2;
        int oy = (dh - out_h) / 2;

        // Чёрные поля только если есть letterbox/pillarbox
        if (ox > 0 || oy > 0) {
            memset(dst, 0, (size_t)dw * (size_t)dh * 4);
        }

        uint32_t step_x = ((uint32_t)SRC_W << 16) / (uint32_t)out_w;
        uint32_t step_y = ((uint32_t)SRC_H << 16) / (uint32_t)out_h;
        uint32_t sy = 0;
        for (int y = 0; y < out_h; y++) {
            const uint8_t* src = p8 + (sy >> 16) * SRC_W;
            uint32_t* row = dst + (oy + y) * dw + ox;
            uint32_t sx = 0;
            for (int x = 0; x < out_w; x++) {
                row[x] = local_palette[src[sx >> 16]];
                sx += step_x;
            }
            sy += step_y;
        }
    }

    ui_request_frame(s_win);
    ui_end(s_win);
}

int QG_GetKey(int *down, int *key) {
    uint8_t changed = s_btn_now ^ s_btn_sent;
    if (changed) {
        for (int i = 0; i < 3; i++) {
            if (changed & (1u << i)) {
                s_btn_sent ^= (1u << i);
                *down = (s_btn_now >> i) & 1;
                *key  = 200 + i;
                return 1;
            }
        }
    }

    if (s_kq_head == s_kq_tail) return 0;
    int sc = s_key_q[s_kq_head];
    s_kq_head = (s_kq_head + 1) & 63;

    *down = !(sc & 0x80);
    uint8_t make = (uint8_t)(sc & 0x7F);
    if (make >= sizeof(scancode_to_quake)) return 0;
    uint8_t qkey = scancode_to_quake[make];
    if (qkey == 0) return 0;
    *key = (int)qkey;
    return 1;
}

void QG_GetMouseMove(int *x, int *y) {
    *x = s_mdx; *y = s_mdy;
    s_mdx = 0;  s_mdy = 0;
}

void QG_GetJoyAxes(float *axes) { (void)axes; }

void QG_Quit(void) {
    S_Shutdown();
    if (s_win) ui_close(s_win);
    ov_exit(0);
}
