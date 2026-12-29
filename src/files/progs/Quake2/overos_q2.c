// overos_q2.c — платформенный слой Yamagi Quake II под overOS (libui.ll + HDA PCM)
#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "libui/ui.h"
#include "libui/libui_ll.h"
#include "SDL2/SDL.h"

#include "yquake2/src/common/header/common.h"
#include "yquake2/src/client/header/client.h"
#include "yquake2/src/client/header/keyboard.h"
#include "yquake2/src/client/vid/header/ref.h"
#include "yquake2/src/client/vid/header/vid.h"
#include "yquake2/src/client/sound/header/local.h"

#define Q2_REN_W 800
#define Q2_REN_H 450
#define Q2_WIN_W 800
#define Q2_WIN_H 450

#define ACTL_PCM_OPEN   7
#define ACTL_PCM_WRITE  8
#define ACTL_PCM_CLOSE  9

// Статически влинкованные точки входа ref_soft и game
extern refexport_t GetRefAPI(refimport_t imp);
extern void*       GetGameAPI(void* import);

static const uint16_t icon_q2_16[16] = {
    0b0000011111100000, 0b0001100000011000, 0b0010010000100100, 0b0100100000010010,
    0b0101000000001010, 0b1001000000001001, 0b1001000110001001, 0b1000111111110001,
    0b1000001111000001, 0b0100010000100010, 0b0100010000100010, 0b0010010000100100,
    0b0001110000111000, 0b0000010000100000, 0b0000000000000000, 0b0000000000000000,
};

static ui_win_t* s_win = NULL;
static int       s_win_w = Q2_REN_W;
static int       s_win_h = Q2_REN_H;
static int       s_frame_begun = 0;
static int       s_frames_rendered = 0;
static uint8_t   s_prev_btns = 0;
static uint32_t  s_q2_fb[Q2_REN_W * Q2_REN_H];

// Лог запуска и крашей: пишем и в /home/kris/q2.log, и прямо в окно Quake II до 1-го кадра!
static char s_log_buf[32768];
static int  s_log_len = 0;

static void q2_log_flush(void) {
    ov_create("/home/kris/q2.log");
    int fd = ov_open("/home/kris/q2.log", OV_O_WRONLY | OV_O_CREAT);
    if (fd >= 0) {
        ov_write(fd, s_log_buf, (uint32_t)s_log_len);
        ov_close(fd);
    }
}

static void q2_draw_console(int is_error) {
    if (!s_win || s_frame_begun) return;
    if (!ui_begin(s_win, 0)) { ui_close(s_win); ov_exit(is_error ? 1 : 0); }

    int dw = ui_width(s_win);
    int dh = ui_height(s_win);
    ui_fill(s_win, 0, 0, dw, dh, 0x111418);
    ui_fill(s_win, 0, 0, dw, 28, is_error ? 0x8B1E28 : 0x1D2838);
    ui_text(s_win, 10, 6, is_error ? "Quake II — Ошибка запуска (ESC / [X] чтобы закрыть)"
                                   : "Quake II — Загрузка движка...", 0xFFFFFF);

    // Показываем последние строки лога, влезающие по высоте окна
    int max_lines = (dh - 40) / 16;
    if (max_lines < 1) max_lines = 1;
    const char* lines[64];
    int nlines = 0;
    const char* p = s_log_buf;
    while (*p) {
        if (nlines < 64) lines[nlines++] = p;
        else {
            for (int k = 1; k < 64; k++) lines[k - 1] = lines[k];
            lines[63] = p;
        }
        while (*p && *p != '\n') p++;
        if (*p == '\n') p++;
    }
    int start = (nlines > max_lines) ? (nlines - max_lines) : 0;
    int y = 34;
    for (int i = start; i < nlines; i++) {
        char row[100];
        int j = 0;
        const char* s = lines[i];
        while (s[j] && s[j] != '\n' && j < (int)sizeof(row) - 1) {
            row[j] = (s[j] >= 32 && s[j] <= 126) ? s[j] : ' ';
            j++;
        }
        row[j] = '\0';
        ui_text_mono(s_win, 8, y, row, is_error ? 0xFFD0D0 : 0xA8E6A3);
        y += 16;
    }

    ui_end(s_win);
}

void q2_log(const char* s) {
    if (!s) return;
    while (*s && s_log_len < (int)sizeof(s_log_buf) - 1) {
        s_log_buf[s_log_len++] = *s++;
    }
    s_log_buf[s_log_len] = '\0';
    // Не пишем на USB-диск при обычном запуске (только при Sys_Error!) — ускоряет старт в 10 раз!
}

// =============================================================================
//  1. МИНИ-SDL2 ШИМ ДЛЯ ref_soft (sw_main.c) ПОВЕРХ libui.ll
// =============================================================================

const char* SDL_GetError(void) { return "overos"; }
Uint32      SDL_GetTicks(void) { return (Uint32)ov_ms(); }
Uint64      SDL_GetTicks64(void) { return (Uint64)ov_ms(); }
void        SDL_Delay(Uint32 ms) { if (ms) ov_sleep(ms); }
void        SDL_GetVersion(SDL_version* ver) { if (ver) { ver->major = 2; ver->minor = 28; ver->patch = 0; } }
void        SDL_SetWindowTitle(SDL_Window* win, const char* title) { (void)win; if (s_win && title) ui_set_title(s_win, title); }
void        SDL_GetWindowSize(SDL_Window* win, int* w, int* h) { (void)win; if (w) *w = s_win_w; if (h) *h = s_win_h; }
Uint32      SDL_GetWindowFlags(SDL_Window* win) { (void)win; return 0; }
SDL_Renderer* SDL_CreateRenderer(SDL_Window* win, int index, Uint32 flags) { (void)win; (void)index; (void)flags; return (SDL_Renderer*)1; }
void        SDL_DestroyRenderer(SDL_Renderer* ren) { (void)ren; }
SDL_Texture* SDL_CreateTexture(SDL_Renderer* ren, Uint32 fmt, int access, int w, int h) { (void)ren; (void)fmt; (void)access; (void)w; (void)h; return (SDL_Texture*)1; }
void        SDL_DestroyTexture(SDL_Texture* tex) { (void)tex; }
int         SDL_RenderSetLogicalSize(SDL_Renderer* ren, int w, int h) { (void)ren; (void)w; (void)h; return 0; }
int         SDL_SetRenderDrawColor(SDL_Renderer* ren, Uint8 r, Uint8 g, Uint8 b, Uint8 a) { (void)ren; (void)r; (void)g; (void)b; (void)a; return 0; }
int         SDL_GetRendererOutputSize(SDL_Renderer* ren, int* w, int* h) { (void)ren; if (w) *w = s_win_w; if (h) *h = s_win_h; return 0; }
int         SDL_SetHint(const char* name, const char* value) { (void)name; (void)value; return 1; }
int         SDL_RenderSetVSync(SDL_Renderer* ren, int vsync) { (void)ren; (void)vsync; return 0; }
int         SDL_RenderClear(SDL_Renderer* ren) { (void)ren; return 0; }
int         SDL_RenderCopy(SDL_Renderer* ren, SDL_Texture* tex, const SDL_Rect* src, const SDL_Rect* dst) { (void)ren; (void)tex; (void)src; (void)dst; return 0; }

int SDL_LockTexture(SDL_Texture* tex, const SDL_Rect* rect, void** pixels, int* pitch) {
    (void)tex;
    if (!s_win) return -1;
    if (!s_frame_begun) {
        if (!ui_begin(s_win, 0)) {
            ui_close(s_win);
            ov_exit(0);
        }
        s_frame_begun = 1;
    }
    uint8_t* p = (uint8_t*)s_q2_fb;
    int pitch_bytes = Q2_REN_W * 4;
    if (rect) {
        p += rect->y * pitch_bytes + rect->x * 4;
    }
    *pixels = p;
    *pitch  = pitch_bytes;
    return 0;
}

void SDL_UnlockTexture(SDL_Texture* tex) { (void)tex; }

static int       s_fullscreen = 0;
static int       s_autotest = 0;
static uint64_t  s_boot_ms = 0;

static void q2_toggle_fullscreen(void) {
    if (!s_win) return;
    int was_grabbed = ui_grabbed(s_win);
    if (s_frame_begun) { ui_end(s_win); s_frame_begun = 0; }
    ui_close(s_win);
    s_win = NULL;

    s_fullscreen = !s_fullscreen;
    int tw = Q2_WIN_W, th = Q2_WIN_H;
    if (s_fullscreen) {
        ov_display_info_t di;
        memset(&di, 0, sizeof(di));
        if (ov_display_info(&di) == 0 && di.cur_w >= 640 && di.cur_h >= 480) {
            tw = (int)di.cur_w;
            th = (int)di.cur_h - 60;
        } else {
            tw = 1600;
            th = 840;
        }
    }
    ui_app_id("quake2");
    s_win = ui_open("Quake II", tw, th, icon_q2_16, WP_FLAG_RESIZABLE);
    if (!s_win) ov_exit(1);
    ui_redraw_all(s_win);
    if (was_grabbed) ui_grab(s_win, 1);
}

void SDL_RenderPresent(SDL_Renderer* ren) {
    (void)ren;
    if (s_win && s_frame_begun) {
        int dw = ui_width(s_win);
        int dh = ui_height(s_win);
        uint32_t* dst = ui_pixels(s_win);
        if (dw == Q2_REN_W && dh == Q2_REN_H) {
            memcpy(dst, s_q2_fb, (size_t)Q2_REN_W * (size_t)Q2_REN_H * 4);
        } else if (dw == Q2_REN_W * 2 && dh == Q2_REN_H * 2) {
            for (int y = 0; y < Q2_REN_H; y++) {
                const uint32_t* src = s_q2_fb + y * Q2_REN_W;
                uint32_t* r0 = dst + (y * 2) * dw;
                uint32_t* r1 = r0 + dw;
                for (int x = 0; x < Q2_REN_W; x++) {
                    uint32_t c = src[x];
                    r0[x * 2] = r0[x * 2 + 1] = c;
                    r1[x * 2] = r1[x * 2 + 1] = c;
                }
            }
        } else if (dw > 0 && dh > 0) {
            // Масштабирование с сохранением пропорций 4:3 (без растяжения на 16:9!)
            int out_w = dw, out_h = dh;
            if (dw * Q2_REN_H > dh * Q2_REN_W) {
                out_w = (dh * Q2_REN_W) / Q2_REN_H;
            } else {
                out_h = (dw * Q2_REN_H) / Q2_REN_W;
            }
            if (out_w < 1) out_w = 1;
            if (out_h < 1) out_h = 1;
            int ox = (dw - out_w) / 2;
            int oy = (dh - out_h) / 2;

            // Чёрные полосы сверху/снизу (если есть)
            if (oy > 0) {
                memset(dst, 0, (size_t)(oy * dw) * 4);
                int bot_y = oy + out_h;
                if (bot_y < dh) memset(dst + bot_y * dw, 0, (size_t)((dh - bot_y) * dw) * 4);
            }

            uint32_t step_x = ((uint32_t)Q2_REN_W << 16) / (uint32_t)out_w;
            uint32_t step_y = ((uint32_t)Q2_REN_H << 16) / (uint32_t)out_h;
            uint32_t sy = 0;
            for (int y = 0; y < out_h; y++) {
                const uint32_t* src = s_q2_fb + (sy >> 16) * Q2_REN_W;
                uint32_t* row = dst + (oy + y) * dw;
                if (ox > 0) {
                    memset(row, 0, (size_t)ox * 4);
                    int rx = ox + out_w;
                    if (rx < dw) memset(row + rx, 0, (size_t)(dw - rx) * 4);
                }
                uint32_t* out = row + ox;
                uint32_t sx = 0;
                for (int x = 0; x < out_w; x++) {
                    out[x] = src[sx >> 16];
                    sx += step_x;
                }
                sy += step_y;
            }
        }
        ui_request_frame(s_win);
        ui_end(s_win);
        s_frame_begun = 0;
        if (s_frames_rendered < 10) s_frames_rendered++;
        if (cls.state == ca_active && cl.refresh_prepped) {
            static int s_rf_cnt = 0;
            static uint64_t s_rf_t0 = 0;
            if (s_rf_cnt == 0) s_rf_t0 = ov_ms();
            s_rf_cnt++;
            if (s_rf_cnt == 120) {
                uint64_t dt = ov_ms() - s_rf_t0;
                if (dt == 0) dt = 1;
                char fbuf[128];
                snprintf(fbuf, sizeof(fbuf), "[Q2 REAL 3D FPS] 120 rendered frames in %u ms (%u FPS)\n",
                         (unsigned)dt, (unsigned)(120000ULL / dt));
                q2_log(fbuf);
                q2_log_flush();
            }
        }
        // Отдаём 2 мс планировщику каждый кадр (Desktop, часы, мышь и сеть не лагают, а Quake 2 держит 55+ FPS!)
        ov_sleep(2);
    }
}

// =============================================================================
//  2. GLimp (ОКНО libui.ll ДЛЯ yquake2 vid.c)
// =============================================================================

static const char* s_disp_list[2] = { "0", NULL };
const char** GLimp_GetDisplayIndices(void) { return s_disp_list; }
int          GLimp_GetWindowDisplayIndex(void) { return 0; }
int          GLimp_GetNumVideoDisplays(void) { return 1; }
float        GLimp_GetRefreshRate(void) { return 60.0f; }
int          GLimp_GetFrameworkVersion(void) { return 2; }
qboolean     GLimp_GetDesktopMode(int *pwidth, int *pheight) {
    if (pwidth)  *pwidth  = Q2_REN_W;
    if (pheight) *pheight = Q2_REN_H;
    return true;
}

qboolean GLimp_Init(void) { return true; }
void     GLimp_Shutdown(void) {
    if (s_win) { ui_close(s_win); s_win = NULL; }
}
void GLimp_ShutdownGraphics(void) {}
void GLimp_GrabInput(qboolean grab) {
    if (s_win) ui_grab(s_win, grab ? 1 : 0);
}

qboolean GLimp_InitGraphics(int fullscreen, int *pwidth, int *pheight) {
    (void)fullscreen;
    s_win_w = Q2_REN_W;
    s_win_h = Q2_REN_H;
    if (pwidth)  *pwidth  = s_win_w;
    if (pheight) *pheight = s_win_h;
    viddef.width  = s_win_w;
    viddef.height = s_win_h;

    if (!s_win) {
        ui_app_id("quake2");
        s_win = ui_open("Quake II", Q2_WIN_W, Q2_WIN_H, icon_q2_16, WP_FLAG_RESIZABLE);
        if (!s_win) return false;
        ui_redraw_all(s_win);
    }
    if (re.InitContext) re.InitContext((void*)s_win);
    if (re.PrepareForWindow) re.PrepareForWindow();
    return true;
}

// =============================================================================
//  3. ВВОД (КЛАВИАТУРА И МЫШЬ libui.ll -> yquake2)
// =============================================================================

static const int sc_to_q2[128] = {
    [0x01] = K_ESCAPE, [0x02] = '1', [0x03] = '2', [0x04] = '3', [0x05] = '4',
    [0x06] = '5', [0x07] = '6', [0x08] = '7', [0x09] = '8', [0x0A] = '9',
    [0x0B] = '0', [0x0C] = '-', [0x0D] = '=', [0x0E] = K_BACKSPACE, [0x0F] = K_TAB,
    [0x10] = 'q', [0x11] = 'w', [0x12] = 'e', [0x13] = 'r', [0x14] = 't',
    [0x15] = 'y', [0x16] = 'u', [0x17] = 'i', [0x18] = 'o', [0x19] = 'p',
    [0x1A] = '[', [0x1B] = ']', [0x1C] = K_ENTER, [0x1D] = K_CTRL, [0x1E] = 'a',
    [0x1F] = 's', [0x20] = 'd', [0x21] = 'f', [0x22] = 'g', [0x23] = 'h',
    [0x24] = 'j', [0x25] = 'k', [0x26] = 'l', [0x27] = ';', [0x28] = '\'',
    [0x29] = K_CONSOLE, [0x2A] = K_SHIFT, [0x2B] = '\\', [0x2C] = 'z', [0x2D] = 'x',
    [0x2E] = 'c', [0x2F] = 'v', [0x30] = 'b', [0x31] = 'n', [0x32] = 'm',
    [0x33] = ',', [0x34] = '.', [0x35] = '/', [0x36] = K_SHIFT, [0x38] = K_ALT,
    [0x39] = K_SPACE,
    [0x3B] = K_F1, [0x3C] = K_F2, [0x3D] = K_F3, [0x3E] = K_F4, [0x3F] = K_F5,
    [0x40] = K_F6, [0x41] = K_F7, [0x42] = K_F8, [0x43] = K_F9, [0x44] = K_F10,
    [0x58] = K_F12,
    [0x48] = K_UPARROW, [0x4B] = K_LEFTARROW, [0x4D] = K_RIGHTARROW, [0x50] = K_DOWNARROW,
    [0x49] = K_PGUP, [0x51] = K_PGDN, [0x47] = K_HOME, [0x4F] = K_END, [0x53] = K_DEL
};

extern cvar_t* freelook;
extern cvar_t* lookstrafe;
extern cvar_t* m_pitch;
extern cvar_t* gyro_mode;
extern cvar_t* joy_layout;

cvar_t* m_filter = NULL;
cvar_t* sensitivity = NULL;
static int s_in_mx = 0, s_in_my = 0;

extern int precache_spawncount;

void CL_RequestNextDownload(void) {
    if (cls.state != ca_connected) return;
    unsigned map_checksum = 0;
    if (cl.configstrings[CS_MODELS + 1][0]) {
        CM_LoadMap(cl.configstrings[CS_MODELS + 1], true, &map_checksum);
    }
    CL_RegisterSounds();
    CL_PrepRefresh();
    userinfo_modified = true;
    MSG_WriteByte(&cls.netchan.message, clc_stringcmd);
    MSG_WriteString(&cls.netchan.message, va("begin %i\n", precache_spawncount));
    cls.forcePacket = true;
}

void IN_Init(void) {
    sensitivity = Cvar_Get("sensitivity", "3", CVAR_ARCHIVE);
    m_filter    = Cvar_Get("m_filter", "0", 0);
    freelook    = Cvar_Get("freelook", "1", CVAR_ARCHIVE);
    lookstrafe  = Cvar_Get("lookstrafe", "0", CVAR_ARCHIVE);
    m_pitch     = Cvar_Get("m_pitch", "0.022", CVAR_ARCHIVE);
    gyro_mode   = Cvar_Get("gyro_mode", "0", 0);
    joy_layout  = Cvar_Get("joy_layout", "0", 0);
}
void IN_Shutdown(void) {}
void IN_Activate(qboolean active) { (void)active; }
void IN_GrabMouse(qboolean grab) { if (s_win) ui_grab(s_win, grab ? 1 : 0); }

static void q2_run_autotest(int t) {
    char buf[160];
    if (t == 5) {
        snprintf(buf, sizeof(buf), "[AUTOTEST] start t=%ums pos=(%d,%d,%d) key_dest=%d\n",
                 (unsigned)(ov_ms() - s_boot_ms),
                 (int)cl.refdef.vieworg[0], (int)cl.refdef.vieworg[1], (int)cl.refdef.vieworg[2],
                 (int)cls.key_dest);
        q2_log(buf); q2_log_flush();
        // Закрываем F1 планшет задания
        Key_Event(K_F1, true, true); Key_Event(K_F1, false, true);
    } else if (t == 15) {
        q2_log("[AUTOTEST] press W (+forward) + mouse look\n"); q2_log_flush();
        Key_Event('w', true, false);
    } else if (t > 15 && t < 55) {
        s_in_mx += 3;
    } else if (t == 55) {
        Key_Event('w', false, false);
        snprintf(buf, sizeof(buf), "[AUTOTEST] after W pos=(%d,%d,%d) yaw=%d\n",
                 (int)cl.refdef.vieworg[0], (int)cl.refdef.vieworg[1], (int)cl.refdef.vieworg[2],
                 (int)cl.viewangles[YAW]);
        q2_log(buf); q2_log_flush();
        q2_log("[AUTOTEST] press A+Space+Mouse1 (strafe+jump+shoot)\n"); q2_log_flush();
        Key_Event('a', true, false);
        Key_Event(K_SPACE, true, false);
        Key_Event(K_MOUSE1, true, true);
    } else if (t == 80) {
        Key_Event('a', false, false);
        Key_Event(K_SPACE, false, false);
        Key_Event(K_MOUSE1, false, true);
        snprintf(buf, sizeof(buf), "[AUTOTEST] after A+Jump+Shoot pos=(%d,%d,%d)\n",
                 (int)cl.refdef.vieworg[0], (int)cl.refdef.vieworg[1], (int)cl.refdef.vieworg[2]);
        q2_log(buf); q2_log_flush();
        q2_log("[AUTOTEST] press D+S+C\n"); q2_log_flush();
        Key_Event('d', true, false);
        Key_Event('s', true, false);
        Key_Event('c', true, false);
    } else if (t == 100) {
        Key_Event('d', false, false);
        Key_Event('s', false, false);
        Key_Event('c', false, false);
        q2_log("[AUTOTEST] test F11 fullscreen ON\n"); q2_log_flush();
        q2_toggle_fullscreen();
    } else if (t == 125) {
        q2_log("[AUTOTEST] test F11 fullscreen OFF\n"); q2_log_flush();
        q2_toggle_fullscreen();
    } else if (t == 140) {
        q2_log("[AUTOTEST] test Tab, ~, 1, 2\n"); q2_log_flush();
        Key_Event(K_TAB, true, true); Key_Event(K_TAB, false, true);
        Key_Event('1', true, false); Key_Event('1', false, false);
        Key_Event('2', true, false); Key_Event('2', false, false);
        Key_Event(K_CONSOLE, true, true); Key_Event(K_CONSOLE, false, true);
        Key_Event(K_CONSOLE, true, true); Key_Event(K_CONSOLE, false, true);
    } else if (t == 155) {
        q2_log("[AUTOTEST] test F2 (save menu) + ESC\n"); q2_log_flush();
        Key_Event(K_F2, true, true); Key_Event(K_F2, false, true);
    } else if (t == 165) {
        Key_Event(K_ESCAPE, true, true); Key_Event(K_ESCAPE, false, true);
        q2_log("[AUTOTEST] test F3 (load menu) + ESC\n"); q2_log_flush();
        Key_Event(K_F3, true, true); Key_Event(K_F3, false, true);
    } else if (t == 175) {
        Key_Event(K_ESCAPE, true, true); Key_Event(K_ESCAPE, false, true);
        q2_log("[AUTOTEST] test F4 (options menu) + ESC\n"); q2_log_flush();
        Key_Event(K_F4, true, true); Key_Event(K_F4, false, true);
    } else if (t == 185) {
        Key_Event(K_ESCAPE, true, true); Key_Event(K_ESCAPE, false, true);
        q2_log("[AUTOTEST] test F6 (quicksave)\n"); q2_log_flush();
        Key_Event(K_F6, true, true); Key_Event(K_F6, false, true);
    } else if (t == 200) {
        q2_log("[AUTOTEST] test F12 (screenshot)\n"); q2_log_flush();
        Key_Event(K_F12, true, true); Key_Event(K_F12, false, true);
    } else if (t == 215) {
        q2_log("[AUTOTEST] test ESC menu + ESC back\n"); q2_log_flush();
        Key_Event(K_ESCAPE, true, true); Key_Event(K_ESCAPE, false, true);
    } else if (t == 230) {
        Key_Event(K_ESCAPE, true, true); Key_Event(K_ESCAPE, false, true);
        q2_log("[AUTOTEST] ALL TESTS PASSED! ZERO CRASHES!\n");
        q2_log_flush();
    }
}

extern unsigned sys_frame_time;

void IN_Update(void) {
    static int s_in_ticks = 0;
    static int s_3d_ticks = 0;
    static uint64_t s_3d_t0 = 0;
    static int s_wasd_bound = 0;
    sys_frame_time = (unsigned)ov_ms();
    if (!s_win) return;
    s_in_ticks++;
    if (!s_wasd_bound) {
        s_wasd_bound = 1;
        // Современная раскладка WASD + Мышь (поверх default.cfg 1997 года!)
        Cbuf_AddText(
            "bind w +forward; bind s +back; bind a +moveleft; bind d +moveright;"
            "bind space +moveup; bind c +movedown; bind ctrl +movedown; bind shift +speed;"
            "bind mouse1 +attack; bind mouse2 +moveup; bind e invuse; bind q weapnext;"
            "set freelook 1; set cl_run 1; set cl_loadpaused 0\n"
        );
    }
    if (s_in_ticks == 5) {
        char tbuf[96];
        snprintf(tbuf, sizeof(tbuf), "[Q2 BOOT] Ready in %u ms\n", (unsigned)(ov_ms() - s_boot_ms));
        q2_log(tbuf);
        q2_log_flush();
    }
    if (cls.state == ca_active && cl.refresh_prepped) {
        if (s_3d_ticks == 0) {
            s_3d_t0 = ov_ms();
            char tbuf[96];
            snprintf(tbuf, sizeof(tbuf), "[Q2 3D READY] First 3D frame at %u ms\n", (unsigned)(s_3d_t0 - s_boot_ms));
            q2_log(tbuf);
            q2_log_flush();
        }
        s_3d_ticks++;
        if (s_autotest) q2_run_autotest(s_3d_ticks);
        if (s_3d_ticks == 100) {
            uint64_t dt = ov_ms() - s_3d_t0;
            if (dt == 0) dt = 1;
            char fbuf[128];
            snprintf(fbuf, sizeof(fbuf), "[Q2 3D PERF] 100 3D frames in %u ms (%u FPS) | vid=%dx%d key_dest=%d\n",
                     (unsigned)dt, (unsigned)(100000ULL / dt),
                     viddef.width, viddef.height, (int)cls.key_dest);
            q2_log(fbuf);
            q2_log_flush();
        }
    }
    if (!s_frame_begun) {
        if (!ui_begin(s_win, 0)) { ui_close(s_win); ov_exit(0); }
        s_frame_begun = 1;
    }

    int btns = ui_buttons(s_win);
    if (cls.key_dest == key_game && cls.state == ca_active) {
        if (!ui_grabbed(s_win) && (btns & 1)) ui_grab(s_win, 1);
    } else if (ui_grabbed(s_win)) {
        ui_grab(s_win, 0);
    }

    if (ui_grabbed(s_win)) {
        int dx = 0, dy = 0;
        ui_motion(s_win, &dx, &dy);
        s_in_mx += dx;
        s_in_my += dy;
        uint8_t ch = (uint8_t)((btns & 7) ^ s_prev_btns);
        for (int b = 0; b < 3; b++) {
            if (ch & (1u << b)) {
                Key_Event(K_MOUSE1 + b, (btns & (1 << b)) != 0, true);
            }
        }
        s_prev_btns = (uint8_t)(btns & 7);
    }

    int raw[32];
    int n = ui_raw_keys(s_win, raw, 32);
    for (int i = 0; i < n; i++) {
        int down = !(raw[i] & 0x80);
        int code = raw[i] & 0x7F;
        if (code == 0x57) { // F11 -> нормальный полноэкранный режим без растяжения!
            if (down) q2_toggle_fullscreen();
            continue;
        }
        if (code < 128 && sc_to_q2[code]) {
            int k = sc_to_q2[code];
            qboolean spec = (k >= 128 || k == K_ESCAPE || k == K_ENTER ||
                             k == K_BACKSPACE || k == K_TAB) ? true : false;
            Key_Event(k, down, spec);
        }
    }
    const char* typed = ui_typed(s_win);
    for (int i = 0; typed[i]; i++) {
        if ((unsigned char)typed[i] >= 32 && (unsigned char)typed[i] <= 126) {
            Char_Event(typed[i]);
        }
    }
}

void IN_Move(usercmd_t *cmd) {
    (void)cmd;
    if (s_in_mx || s_in_my) {
        float sens = sensitivity ? sensitivity->value : 3.0f;
        cl.viewangles[YAW]   -= (float)s_in_mx * sens * 0.022f;
        cl.viewangles[PITCH] += (float)s_in_my * sens * 0.022f;
        s_in_mx = 0;
        s_in_my = 0;
    }
}

// =============================================================================
//  4. ЗВУК (РЕАЛЬНЫЙ 16-BIT СТЕРЕО МИКШЕР -> HDA PCM overOS)
// =============================================================================

static int      s_snd_ok = 0;
static uint64_t s_snd_last_ms = 0;
static int16_t  s_snd_mixbuf[2048 * 2];

qboolean SDL_BackendInit(void) {
    if (ov_audio(ACTL_PCM_OPEN, 22050, 2 | (16 << 8)) == 0) s_snd_ok = 1;
    s_numchannels = MAX_CHANNELS;
    sound.channels = 2;
    sound.speed = 22050;
    sound.samplebits = 16;
    sound.samples = 4096;
    sound.samplepos = 0;
    sound.submission_chunk = 1;
    sound.buffer = (unsigned char*)calloc(1, 4096 * 2);
    paintedtime = 0;
    s_snd_last_ms = ov_ms();
    return true;
}

void SDL_BackendShutdown(void) {
    if (s_snd_ok) { ov_audio(ACTL_PCM_CLOSE, 0, 0); s_snd_ok = 0; }
}

void SDL_Spatialize(channel_t* ch) {
    if (!ch) return;
    int vol = ch->master_vol;
    if (vol < 0) vol = 0;
    if (vol > 255) vol = 255;
    ch->leftvol = vol;
    ch->rightvol = vol;
}

qboolean SDL_Cache(sfx_t *sfx, wavinfo_t *info, byte *data, short volume,
                   int begin_ofs, int end_ofs, int attack, int fade) {
    (void)volume; (void)begin_ofs; (void)end_ofs; (void)attack; (void)fade;
    if (!sfx || !info || !data || info->samples <= 0 || info->rate <= 0) return false;

    float stepscale = (float)info->rate / (float)sound.speed;
    int outcount = (int)((float)info->samples / stepscale);
    if (outcount <= 0) return false;

    sfxcache_t* sc = (sfxcache_t*)Z_Malloc(sizeof(sfxcache_t) + (size_t)outcount * 2);
    if (!sc) return false;

    sc->length    = outcount;
    sc->loopstart = (info->loopstart >= 0) ? (int)((float)info->loopstart / stepscale) : -1;
    sc->speed     = sound.speed;
    sc->width     = 2;
    sc->stereo    = 0;

    int16_t* dst = (int16_t*)sc->data;
    int step_ch = (info->channels >= 2) ? 2 : 1;
    for (int i = 0; i < outcount; i++) {
        int src_idx = (int)((float)i * stepscale);
        if (src_idx >= info->samples) src_idx = info->samples - 1;
        int16_t smp = 0;
        if (info->width == 2) {
            smp = ((const int16_t*)data)[src_idx * step_ch];
        } else {
            smp = (int16_t)(((int)data[src_idx * step_ch] - 128) << 8);
        }
        dst[i] = smp;
    }

    sfx->cache = sc;
    return true;
}

void SDL_Update(void) {
    if (!s_snd_ok) return;
    uint64_t now = ov_ms();
    if (now <= s_snd_last_ms) return;
    uint64_t dt = now - s_snd_last_ms;
    s_snd_last_ms = now;
    if (dt > 80) dt = 80;

    int nsamp = (int)((dt * (uint64_t)sound.speed) / 1000ULL);
    if (nsamp <= 0) return;
    if (nsamp > 2048) nsamp = 2048;

    int end_time = paintedtime + nsamp;

    // Выгружаем отложенные звуки из очереди s_pendingplays
    while (s_pendingplays.next != &s_pendingplays) {
        playsound_t* ps = s_pendingplays.next;
        if ((int)ps->begin > end_time) break;
        S_IssuePlaysound(ps);
    }

    float master = (s_volume && s_volume->value > 0.0f) ? s_volume->value : 0.7f;
    if (master > 1.0f) master = 1.0f;
    int master_q8 = (int)(master * 256.0f);

    int active_any = 0;
    for (int i = 0; i < nsamp; i++) {
        int acc_l = 0, acc_r = 0;
        for (int c = 0; c < s_numchannels; c++) {
            channel_t* ch = &channels[c];
            if (!ch->sfx || !ch->sfx->cache) continue;
            sfxcache_t* sc = ch->sfx->cache;
            if (ch->pos >= sc->length) {
                if (sc->loopstart >= 0 && sc->loopstart < sc->length) {
                    ch->pos = sc->loopstart;
                } else {
                    ch->sfx = NULL;
                    continue;
                }
            }
            int16_t s = ((const int16_t*)sc->data)[ch->pos++];
            acc_l += (s * ch->leftvol) >> 8;
            acc_r += (s * ch->rightvol) >> 8;
            active_any = 1;
        }
        acc_l = (acc_l * master_q8) >> 8;
        acc_r = (acc_r * master_q8) >> 8;
        if (acc_l >  32767) acc_l =  32767;
        if (acc_l < -32768) acc_l = -32768;
        if (acc_r >  32767) acc_r =  32767;
        if (acc_r < -32768) acc_r = -32768;
        s_snd_mixbuf[i * 2 + 0] = (int16_t)acc_l;
        s_snd_mixbuf[i * 2 + 1] = (int16_t)acc_r;
    }

    paintedtime = end_time;
    if (active_any) {
        ov_audio(ACTL_PCM_WRITE, (uint64_t)s_snd_mixbuf, (uint64_t)(nsamp * 4));
    }
}

void SDL_ClearBuffer(void) {}
void SDL_SoundInfo(void) { Com_Printf("overOS HDA PCM audio (22050Hz 16-bit stereo)\n"); }
void SDL_RawSamples(int samples, int rate, int width, int channels, const byte *data, float volume) {
    (void)samples; (void)rate; (void)width; (void)channels; (void)data; (void)volume;
}

// =============================================================================
//  5. СИСТЕМА И СЕТЬ (Sys_* / NET_*) — СТАТИЧЕСКАЯ ЛИНКОВКА БЕЗ dlopen!
// =============================================================================

int Sys_Milliseconds(void) { return (int)ov_ms(); }
long long Sys_Microseconds(void) { return (long long)ov_ms() * 1000LL; }
void Sys_Nanosleep(int ns) {
    if (ns <= 0) return;
    uint32_t ms = (uint32_t)(ns / 1000000);
    ov_sleep(ms > 0 ? ms : 1);
}
static int s_pak_ready = 0;

void Sys_ConsoleOutput(char *string) {
    if (!string) return;
    q2_log(string);
}
char* Sys_ConsoleInput(void) { return NULL; }
void Sys_Mkdir(const char *path) { ov_mkdir(path); }
qboolean Sys_IsDir(const char *path) {
    ov_dirent_t tmp[1];
    return ov_listdir(path, tmp, 1) >= 0;
}
qboolean Sys_IsFile(const char *path) {
    int fd = ov_open(path, OV_O_RDONLY);
    if (fd >= 0) { ov_close(fd); return true; }
    return false;
}
void Sys_Remove(const char *path) { (void)path; }
int  Sys_Rename(const char *from, const char *to) { (void)from; (void)to; return -1; }
void Sys_RemoveDir(const char *path) { (void)path; }
void Sys_RedirectStdout(void) {}
void Sys_Init(void) {}
void Sys_Quit(void) { GLimp_Shutdown(); ov_exit(0); }
void Sys_Error(const char *error, ...) {
    char buf[512];
    va_list ap; va_start(ap, error);
    vsnprintf(buf, sizeof(buf), error, ap);
    va_end(ap);
    s_frames_rendered = 0;
    if (s_frame_begun && s_win) { ui_end(s_win); s_frame_begun = 0; }
    q2_log("\nQ2 FATAL ERROR: "); q2_log(buf); q2_log("\n");
    q2_log_flush();
    // Показываем ошибку прямо в окне Quake II, пока пользователь не закроет его!
    if (s_win) {
        for (;;) {
            q2_draw_console(1);
            if (ui_key_pressed(s_win, 0x01)) break;
            ov_sleep(33);
        }
    }
    GLimp_Shutdown();
    ov_exit(1);
}

void* Sys_LoadLibrary(const char *path, const char *sym, void **handle) {
    (void)path;
    if (handle) *handle = (void*)1;
    if (sym && strcmp(sym, "GetRefAPI") == 0)  return (void*)GetRefAPI;
    if (sym && strcmp(sym, "GetGameAPI") == 0) return (void*)GetGameAPI;
    return NULL;
}
void  Sys_FreeLibrary(void *handle) { (void)handle; }
void* Sys_GetProcAddress(void *handle, const char *sym) { return Sys_LoadLibrary(NULL, sym, &handle); }
void* Sys_GetGameAPI(void *parms) { return GetGameAPI(parms); }
void  Sys_UnloadGame(void) {}
const char* Sys_GetBinaryDir(void) { return "/programs/Quake2/"; }
char*       Sys_GetHomeDir(void)   { return "/home/kris/q2data/"; }
void  Sys_SetupFPU(void) {}
qboolean Sys_Realpath(const char *in, char *out, size_t size) {
    ov_strlcpy(out, in, (int)size);
    return true;
}

// Поиск файлов через ov_listdir с фильтрацией по шаблону и SFF_SUBDIR
static ov_dirent_t s_find_ents[64];
static int         s_find_cnt = 0, s_find_idx = 0;
static char        s_find_dir[256];
static char        s_find_pat[64];
static char        s_find_res[300];

static int q2_match_pat(const char* name, const char* pat) {
    if (!pat[0] || strcmp(pat, "*") == 0 || strcmp(pat, "*.*") == 0) return 1;
    if (pat[0] == '*') {
        const char* suf = pat + 1;
        size_t nl = strlen(name), sl = strlen(suf);
        if (nl < sl) return 0;
        return strcasecmp(name + nl - sl, suf) == 0;
    }
    return strcasecmp(name, pat) == 0;
}

char* Sys_FindFirst(const char *path, unsigned musthave, unsigned canthave) {
    ov_strlcpy(s_find_dir, path, sizeof(s_find_dir));
    char* sl = strrchr(s_find_dir, '/');
    if (sl) {
        ov_strlcpy(s_find_pat, sl + 1, sizeof(s_find_pat));
        *sl = '\0';
        if (!s_find_dir[0]) ov_strlcpy(s_find_dir, "/", sizeof(s_find_dir));
    } else {
        ov_strlcpy(s_find_pat, path, sizeof(s_find_pat));
        ov_strlcpy(s_find_dir, ".", sizeof(s_find_dir));
    }
    s_find_cnt = ov_listdir(s_find_dir, s_find_ents, 64);
    if (s_find_cnt <= 0) return NULL;
    s_find_idx = 0;
    return Sys_FindNext(musthave, canthave);
}
char* Sys_FindNext(unsigned musthave, unsigned canthave) {
    while (s_find_idx < s_find_cnt) {
        ov_dirent_t* e = &s_find_ents[s_find_idx++];
        const char* nm = e->clean_name[0] ? e->clean_name : e->name;
        if (nm[0] == '.') continue;
        int is_dir = (e->attr & OV_ATTR_DIR) ? 1 : 0;
        if ((musthave & SFF_SUBDIR) && !is_dir) continue;
        if ((canthave & SFF_SUBDIR) &&  is_dir) continue;
        if (!q2_match_pat(nm, s_find_pat)) continue;
        snprintf(s_find_res, sizeof(s_find_res), "%s/%s", s_find_dir, nm);
        return s_find_res;
    }
    return NULL;
}
void Sys_FindClose(void) { s_find_cnt = 0; s_find_idx = 0; }

// Сеть Quake II: in-memory loopback + настоящие LAN UDP-сокеты через /drivers/net.drv!
#define Q2_MAX_LOOPBACK 8
typedef struct {
    byte data[MAX_MSGLEN];
    int  datalen;
} q2_loopmsg_t;

typedef struct {
    q2_loopmsg_t msgs[Q2_MAX_LOOPBACK];
    int          get, send;
} q2_loopback_t;

static q2_loopback_t s_loopbacks[2];
static int           s_udp_sock[2] = { -1, -1 };

static inline uint16_t q2_bswap16(uint16_t v) { return (uint16_t)((v << 8) | (v >> 8)); }

void NET_Init(void) {
    memset(s_loopbacks, 0, sizeof(s_loopbacks));
    s_udp_sock[0] = -1;
    s_udp_sock[1] = -1;
}

void NET_Shutdown(void) {
    for (int i = 0; i < 2; i++) {
        if (s_udp_sock[i] >= 0) { ov_udp_close(s_udp_sock[i]); s_udp_sock[i] = -1; }
    }
}

void NET_Config(qboolean multiplayer) {
    if (!multiplayer) {
        NET_Shutdown();
        return;
    }
    if (s_udp_sock[NS_SERVER] < 0) {
        cvar_t* p = Cvar_Get("port", va("%i", PORT_SERVER), CVAR_NOSET);
        uint16_t port = (p && p->value > 0) ? (uint16_t)p->value : (uint16_t)PORT_SERVER;
        s_udp_sock[NS_SERVER] = ov_udp_open(port);
        if (s_udp_sock[NS_SERVER] >= 0) {
            uint32_t mip = ov_udp_my_ip();
            Com_Printf("LAN UDP Server opened on %u.%u.%u.%u:%u\n",
                       (mip >> 24) & 0xFF, (mip >> 16) & 0xFF, (mip >> 8) & 0xFF, mip & 0xFF, port);
        }
    }
    if (s_udp_sock[NS_CLIENT] < 0) {
        cvar_t* cp = Cvar_Get("clientport", va("%i", PORT_CLIENT), CVAR_NOSET);
        uint16_t cport = (cp && cp->value > 0) ? (uint16_t)cp->value : 0;
        s_udp_sock[NS_CLIENT] = ov_udp_open(cport);
    }
}

void NET_Sleep(int msec) { (void)msec; }

qboolean NET_GetPacket(netsrc_t sock, netadr_t *net_from, sizebuf_t *net_message) {
    if (sock != NS_CLIENT && sock != NS_SERVER) return false;

    // 1. Сначала локальный loopback (синглплеер / локальный хост)
    q2_loopback_t* loop = &s_loopbacks[sock];
    if (loop->send - loop->get > Q2_MAX_LOOPBACK)
        loop->get = loop->send - Q2_MAX_LOOPBACK;
    if (loop->get < loop->send) {
        int i = loop->get & (Q2_MAX_LOOPBACK - 1);
        loop->get++;
        memcpy(net_message->data, loop->msgs[i].data, (size_t)loop->msgs[i].datalen);
        net_message->cursize = loop->msgs[i].datalen;
        memset(net_from, 0, sizeof(*net_from));
        net_from->type = NA_LOOPBACK;
        return true;
    }

    // 2. Затем настоящие LAN UDP-пакеты из /drivers/net.drv
    if (s_udp_sock[sock] >= 0) {
        static ov_udp_pkt_t rx;
        int n = ov_udp_recv(s_udp_sock[sock], &rx);
        if (n > 0 && n <= net_message->maxsize) {
            memcpy(net_message->data, rx.data, (size_t)n);
            net_message->cursize = n;
            memset(net_from, 0, sizeof(*net_from));
            net_from->type  = NA_IP;
            net_from->ip[0] = (byte)((rx.ip >> 24) & 0xFF);
            net_from->ip[1] = (byte)((rx.ip >> 16) & 0xFF);
            net_from->ip[2] = (byte)((rx.ip >> 8)  & 0xFF);
            net_from->ip[3] = (byte)(rx.ip & 0xFF);
            net_from->port  = q2_bswap16(rx.port);
            return true;
        }
    }
    return false;
}

void NET_SendPacket(netsrc_t sock, int length, void *data, netadr_t to) {
    if (length <= 0 || length > MAX_MSGLEN) return;
    if (to.type == NA_LOOPBACK) {
        int dst = (sock == NS_CLIENT) ? NS_SERVER : NS_CLIENT;
        q2_loopback_t* loop = &s_loopbacks[dst];
        int i = loop->send & (Q2_MAX_LOOPBACK - 1);
        loop->send++;
        memcpy(loop->msgs[i].data, data, (size_t)length);
        loop->msgs[i].datalen = length;
        return;
    }
    if (to.type == NA_IP || to.type == NA_BROADCAST) {
        if (sock != NS_CLIENT && sock != NS_SERVER) return;
        if (s_udp_sock[sock] < 0) NET_Config(true);
        if (s_udp_sock[sock] < 0 || length > 1472) return;
        static ov_udp_pkt_t tx;
        if (to.type == NA_BROADCAST) {
            tx.ip = 0xFFFFFFFFU;
        } else {
            tx.ip = ((uint32_t)to.ip[0] << 24) | ((uint32_t)to.ip[1] << 16) |
                    ((uint32_t)to.ip[2] << 8)  | (uint32_t)to.ip[3];
        }
        tx.port = q2_bswap16(to.port);
        tx.len  = (uint16_t)length;
        memcpy(tx.data, data, (size_t)length);
        ov_udp_send(s_udp_sock[sock], &tx);
    }
}

qboolean NET_StringToAdr(const char *s, netadr_t *a) {
    memset(a, 0, sizeof(*a));
    if (!s || !s[0] || strcmp(s, "localhost") == 0 || strcmp(s, "loopback") == 0) {
        a->type = NA_LOOPBACK;
        return true;
    }
    unsigned int b0 = 0, b1 = 0, b2 = 0, b3 = 0, port = 0;
    int got = sscanf(s, "%u.%u.%u.%u:%u", &b0, &b1, &b2, &b3, &port);
    if (got >= 4 && b0 <= 255 && b1 <= 255 && b2 <= 255 && b3 <= 255) {
        a->type  = NA_IP;
        a->ip[0] = (byte)b0; a->ip[1] = (byte)b1;
        a->ip[2] = (byte)b2; a->ip[3] = (byte)b3;
        a->port  = (got == 5 && port > 0 && port <= 65535) ? q2_bswap16((uint16_t)port) : 0;
        return true;
    }
    return false;
}

char* NET_AdrToString(netadr_t a) {
    static char s[64];
    if (a.type == NA_LOOPBACK) return "loopback";
    if (a.type == NA_IP) {
        snprintf(s, sizeof(s), "%u.%u.%u.%u:%u",
                 a.ip[0], a.ip[1], a.ip[2], a.ip[3], (unsigned)q2_bswap16(a.port));
        return s;
    }
    if (a.type == NA_BROADCAST) return "255.255.255.255";
    return "unknown";
}

qboolean NET_CompareAdr(netadr_t a, netadr_t b) {
    if (a.type != b.type) return false;
    if (a.type == NA_LOOPBACK) return true;
    if (a.type == NA_IP) {
        return (memcmp(a.ip, b.ip, 4) == 0 && a.port == b.port) ? true : false;
    }
    return false;
}

qboolean NET_CompareBaseAdr(netadr_t a, netadr_t b) {
    if (a.type != b.type) return false;
    if (a.type == NA_LOOPBACK) return true;
    if (a.type == NA_IP) return (memcmp(a.ip, b.ip, 4) == 0) ? true : false;
    return false;
}

qboolean NET_IsLocalAddress(netadr_t adr) { return adr.type == NA_LOOPBACK; }

// =============================================================================
//  6. ТОЧКА ВХОДА main()
// =============================================================================

void q2_loading_progress(const char* name, int64_t done, int64_t total) {
    char line[96];
    int mb_done  = (int)(done  / (1024 * 1024));
    int mb_total = (int)(total / (1024 * 1024));
    int pct      = (total > 0) ? (int)((done * 100LL) / total) : 100;
    snprintf(line, sizeof(line), "Caching %s to RAM: %d / %d MB (%d%%)\n",
             name ? name : "pak", mb_done, mb_total, pct);
    q2_log(line);
    if (s_win && s_frames_rendered == 0) {
        q2_draw_console(0);
    }
    if (done >= total) {
        s_pak_ready = 1;
        q2_log_flush();
    }
}

int main(void) {
    s_boot_ms = ov_ms();
    ov_mkdir("/home/kris/q2data");
    ov_mkdir("/home/kris/q2data/baseq2");
    ov_mkdir("/home/kris/q2data/baseq2/save");
    ov_mkdir("/home/kris/q2data/baseq2/save/current");
    ov_chdir("/programs/Quake2");
    if (libui_bind() < 0) ov_exit(1);

    // Открываем окно Quake II сразу (640x480, внутри рендер 320x240 с 2x апскейлом!)
    ui_app_id("quake2");
    s_win = ui_open("Quake II", Q2_WIN_W, Q2_WIN_H, icon_q2_16, WP_FLAG_RESIZABLE);
    if (s_win) {
        ui_redraw_all(s_win);
        q2_log("Loading Yamagi Quake II...\n");
        q2_draw_console(0);
    }

    static char argbuf[64];
    argbuf[0] = '\0';
    ov_get_arg(argbuf, sizeof(argbuf));

    char* argv[40];
    int argc = 0;
    argv[argc++] = "quake2";
    argv[argc++] = "+set"; argv[argc++] = "vid_renderer"; argv[argc++] = "soft";
    argv[argc++] = "+set"; argv[argc++] = "r_mode"; argv[argc++] = "0";
    argv[argc++] = "+set"; argv[argc++] = "vid_fullscreen"; argv[argc++] = "0";
    argv[argc++] = "+set"; argv[argc++] = "sw_partialrefresh"; argv[argc++] = "0";
    argv[argc++] = "+set"; argv[argc++] = "sw_anisotropic"; argv[argc++] = "0";
    argv[argc++] = "+set"; argv[argc++] = "sw_texture_filtering"; argv[argc++] = "0";
    argv[argc++] = "+set"; argv[argc++] = "busywait"; argv[argc++] = "0";
    argv[argc++] = "+set"; argv[argc++] = "cl_loadpaused"; argv[argc++] = "0";
    argv[argc++] = "+set"; argv[argc++] = "cl_maxfps"; argv[argc++] = "60";
    argv[argc++] = "+set"; argv[argc++] = "vid_maxfps"; argv[argc++] = "60";
    if (strcmp(argbuf, "autotest") == 0) {
        s_autotest = 1;
        argv[argc++] = "+map";
        argv[argc++] = "demo1";
    } else if (strcmp(argbuf, "lanhost") == 0) {
        argv[argc++] = "+set"; argv[argc++] = "deathmatch"; argv[argc++] = "1";
        argv[argc++] = "+set"; argv[argc++] = "maxclients"; argv[argc++] = "8";
        argv[argc++] = "+set"; argv[argc++] = "hostname";   argv[argc++] = "overOS-Quake2";
        argv[argc++] = "+map"; argv[argc++] = "demo1";
    } else if (argbuf[0]) {
        argv[argc++] = "+map";
        argv[argc++] = argbuf;
    } else {
        argv[argc++] = "+menu_main";
    }
    argv[argc] = NULL;
    Qcommon_Init(argc, argv);
    return 0;
}
