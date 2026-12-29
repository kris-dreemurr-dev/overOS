// overos_hl.c — Platform layer (libui.ll 800x450 32-bit XRGB, F11 fullscreen, input, timer, static libs) for Half-Life 1 (Xash3D FWGS) on overOS
#include "platform/platform.h"
#include "input.h"
#include "client.h"
#include "sound.h"
#include "filesystem.h"
#include "vid_common.h"
#include "library.h"
#include "libui/ui.h"
#include "libui/libui_ll.h"
#include "ovos.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HL_REN_W 800
#define HL_REN_H 450
#define HL_WIN_W 800
#define HL_WIN_H 450

// ---- Log hooks for mini_libc.c ----
static char s_hl_log[32768];
static int  s_hl_log_len = 0;
static int  s_hl_flushes = 0;
void hl_log_flush(void);

void q2_log(const char *s) {
    if (!s) return;
    int had_nl = 0;
    while (*s && s_hl_log_len < (int)sizeof(s_hl_log) - 1) {
        if (*s == '\n') had_nl = 1;
        s_hl_log[s_hl_log_len++] = *s++;
    }
    s_hl_log[s_hl_log_len] = '\0';
    if (had_nl && s_hl_flushes < 300) {
        s_hl_flushes++;
        hl_log_flush();
    }
}

void hl_log_flush(void) {
    if (s_hl_log_len <= 0) return;
    int fd = ov_open("/programs/HalfLife/hl.log", 1 | 0x40);
    if (fd >= 0) {
        ov_write(fd, s_hl_log, (size_t)s_hl_log_len);
        ov_close(fd);
    }
}

void q2_loading_progress(const char *base, int64_t done, int64_t total) {
    (void)base; (void)done; (void)total;
}

// ---- Icon (Lambda!) ----
static const uint16_t icon_hl_16[16] = {
    0x07E0, 0x1818, 0x2004, 0x4302, 0x4182, 0x8181, 0x81C1, 0x8361,
    0x8661, 0x8C31, 0x4832, 0x4012, 0x2004, 0x1818, 0x07E0, 0x0000
};

static ui_win_t *s_win = NULL;
static int       s_fullscreen = 0;
static uint32_t  s_sw_fb[HL_REN_W * HL_REN_H];

static void hl_toggle_fullscreen(void) {
    if (!s_win) return;
    int was_grabbed = ui_grabbed(s_win);
    ui_close(s_win);
    s_win = NULL;
    s_fullscreen = !s_fullscreen;
    int tw = HL_WIN_W, th = HL_WIN_H;
    if (s_fullscreen) {
        ov_display_info_t di;
        memset(&di, 0, sizeof(di));
        if (ov_display_info(&di) == 0 && di.cur_w >= 800 && di.cur_h >= 450) {
            tw = (int)di.cur_w;
            th = (int)di.cur_h - 60;
        } else {
            tw = 1600; th = 840;
        }
    }
    ui_app_id("halflife");
    s_win = ui_open("Half-Life (Xash3D)", tw, th, icon_hl_16, WP_FLAG_RESIZABLE);
    if (!s_win) ov_exit(1);
    ui_redraw_all(s_win);
    if (was_grabbed) ui_grab(s_win, 1);
}

// ---- Video (ref_soft -> libui.ll 32-bit XRGB) ----
void Platform_Minimize_f(void) {}
void GL_SwapBuffers(void) {}
int  GL_SetAttribute(int attr, int val) { (void)attr; (void)val; return 0; }
int  GL_GetAttribute(int attr, int *val) { (void)attr; if (val) *val = 0; return 0; }
void *GL_GetProcAddress(const char *name) { (void)name; return NULL; }
void GL_UpdateSwapInterval(void) {}
ref_window_type_t R_GetWindowHandle(void **handle, ref_window_type_t type) {
    (void)handle; (void)type; return REF_WINDOW_TYPE_NULL;
}

qboolean R_Init_Video(ref_graphic_apis_t type) {
    if (type != REF_SOFTWARE) return false;
    if (!s_win) {
        if (libui_bind() < 0) ov_exit(1);
        ui_app_id("halflife");
        s_win = ui_open("Half-Life (Xash3D)", HL_WIN_W, HL_WIN_H, icon_hl_16, WP_FLAG_RESIZABLE);
        if (!s_win) return false;
        ui_redraw_all(s_win);
    }
    if (!VID_SetMode()) return false;
    host.renderinfo_changed = false;
    return true;
}

void R_Free_Video(void) {
    if (s_win) {
        ui_close(s_win);
        s_win = NULL;
    }
}

qboolean VID_SetMode(void) {
    return R_ChangeDisplaySettings(HL_REN_W, HL_REN_H, WINDOW_MODE_WINDOWED) == rserr_ok;
}

rserr_t R_ChangeDisplaySettings(int width, int height, window_mode_t window_mode) {
    (void)width; (void)height; (void)window_mode;
    R_SaveVideoMode(HL_REN_W, HL_REN_H, HL_REN_W, HL_REN_H, false);
    return rserr_ok;
}

qboolean SW_CreateBuffer(int width, int height, uint *stride, uint *bpp, uint *r, uint *g, uint *b) {
    (void)width; (void)height;
    *stride = HL_REN_W;
    *bpp = 4;
    *r = 0x00FF0000;
    *g = 0x0000FF00;
    *b = 0x000000FF;
    return true;
}

void *SW_LockBuffer(void) {
    return s_sw_fb;
}

static void overos_poll_input(void);

void SW_UnlockBuffer(void) {
    if (!s_win) return;
    overos_poll_input();
    if (!ui_begin(s_win, 0)) {
        hl_log_flush();
        ui_close(s_win);
        ov_exit(0);
    }
    int dw = ui_width(s_win);
    int dh = ui_height(s_win);
    uint32_t *dst = ui_pixels(s_win);
    if (dw == HL_REN_W && dh == HL_REN_H) {
        memcpy(dst, s_sw_fb, (size_t)HL_REN_W * (size_t)HL_REN_H * 4);
    } else if (dw > 0 && dh > 0) {
        int out_w = dw, out_h = dh;
        if (dw * HL_REN_H > dh * HL_REN_W) out_w = (dh * HL_REN_W) / HL_REN_H;
        else out_h = (dw * HL_REN_H) / HL_REN_W;
        if (out_w < 1) out_w = 1;
        if (out_h < 1) out_h = 1;
        int ox = (dw - out_w) / 2, oy = (dh - out_h) / 2;
        if (ox > 0 || oy > 0) memset(dst, 0, (size_t)dw * (size_t)dh * 4);
        uint32_t sx_step = ((uint32_t)HL_REN_W << 16) / (uint32_t)out_w;
        uint32_t sy_step = ((uint32_t)HL_REN_H << 16) / (uint32_t)out_h;
        uint32_t sy = 0;
        for (int y = 0; y < out_h; y++) {
            const uint32_t *src = s_sw_fb + (sy >> 16) * HL_REN_W;
            uint32_t *row = dst + (oy + y) * dw + ox;
            uint32_t sx = 0;
            for (int x = 0; x < out_w; x++) {
                row[x] = src[sx >> 16];
                sx += sx_step;
            }
            sy += sy_step;
        }
    }
    ui_request_frame(s_win);
    ui_end(s_win);
    ov_sleep(2);
}

// ---- Timer / System / Events ----
static uint64_t s_base_ms = 0;

double Platform_DoubleTime(void) {
    uint64_t now = ov_ms();
    if (s_base_ms == 0) s_base_ms = now;
    return (double)(now - s_base_ms) / 1000.0;
}

void Platform_Sleep(int msec) {
    if (msec <= 0) msec = 1;
    ov_sleep((uint32_t)msec);
}

void Platform_ShellExecute(const char *path, const char *parms) { (void)path; (void)parms; }
void Platform_SetStatus(const char *status) { (void)status; }
qboolean Platform_DebuggerPresent(void) { return false; }
platform_orientation_t Platform_GetDisplayOrientation(void) { return ORIENTATION_LANDSCAPE; }

static const int sc_to_hl[128] = {
    [0x01] = K_ESCAPE, [0x02] = '1', [0x03] = '2', [0x04] = '3', [0x05] = '4',
    [0x06] = '5', [0x07] = '6', [0x08] = '7', [0x09] = '8', [0x0A] = '9',
    [0x0B] = '0', [0x0C] = '-', [0x0D] = '=', [0x0E] = K_BACKSPACE, [0x0F] = K_TAB,
    [0x10] = 'q', [0x11] = 'w', [0x12] = 'e', [0x13] = 'r', [0x14] = 't',
    [0x15] = 'y', [0x16] = 'u', [0x17] = 'i', [0x18] = 'o', [0x19] = 'p',
    [0x1A] = '[', [0x1B] = ']', [0x1C] = K_ENTER, [0x1D] = K_CTRL, [0x1E] = 'a',
    [0x1F] = 's', [0x20] = 'd', [0x21] = 'f', [0x22] = 'g', [0x23] = 'h',
    [0x24] = 'j', [0x25] = 'k', [0x26] = 'l', [0x27] = ';', [0x28] = '\'',
    [0x29] = '`', [0x2A] = K_SHIFT, [0x2B] = '\\', [0x2C] = 'z', [0x2D] = 'x',
    [0x2E] = 'c', [0x2F] = 'v', [0x30] = 'b', [0x31] = 'n', [0x32] = 'm',
    [0x33] = ',', [0x34] = '.', [0x35] = '/', [0x36] = K_SHIFT, [0x38] = K_ALT,
    [0x39] = K_SPACE,
    [0x3B] = K_F1, [0x3C] = K_F2, [0x3D] = K_F3, [0x3E] = K_F4, [0x3F] = K_F5,
    [0x40] = K_F6, [0x41] = K_F7, [0x42] = K_F8, [0x43] = K_F9, [0x44] = K_F10,
    [0x47] = K_HOME, [0x48] = K_UPARROW, [0x49] = K_PGUP, [0x4B] = K_LEFTARROW,
    [0x4D] = K_RIGHTARROW, [0x4F] = K_END, [0x50] = K_DOWNARROW, [0x51] = K_PGDN,
    [0x52] = K_INS, [0x53] = K_DEL, [0x57] = K_F11, [0x58] = K_F12
};

static int s_last_btns = 0;
static float s_mouse_dx = 0.0f, s_mouse_dy = 0.0f;

void IN_EvdevMove(float *yaw, float *pitch) {
    if (yaw)   *yaw   -= s_mouse_dx * 0.066f;
    if (pitch) *pitch += s_mouse_dy * 0.066f;
    s_mouse_dx = 0.0f;
    s_mouse_dy = 0.0f;
}

// ---- overOS HDA PCM Audio (22050 Hz, 16-bit stereo) ----
#define ACTL_PCM_OPEN  7
#define ACTL_PCM_WRITE 8
#define ACTL_PCM_CLOSE 9
#define HL_SND_RATE    22050
#define HL_SND_SAMPLES 32768   // total mono 16-bit samples in ring (64 KB)
static uint8_t  s_snd_buf[HL_SND_SAMPLES * 2];
static int      s_snd_ok = 0;
static uint64_t s_snd_start_ms = 0;
static int      s_snd_submitted = 0; // in stereo frames (pairs of samples)

void S_Activate(qboolean active) { (void)active; }

qboolean SNDDMA_Init(void) {
    memset(s_snd_buf, 0, sizeof(s_snd_buf));
    if (ov_audio(ACTL_PCM_OPEN, HL_SND_RATE, 2 | (16 << 8)) != 0) {
        q2_log("[SND] HDA open failed\n");
        return false;
    }
    s_snd_ok = 1;
    s_snd_start_ms = ov_ms();
    s_snd_submitted = 0;
    snd.format.speed = HL_SND_RATE;
    snd.format.channels = 2;
    snd.format.width = 2;
    snd.samples = HL_SND_SAMPLES;
    snd.samplepos = 0;
    snd.buffer = s_snd_buf;
    snd.initialized = true;
    snd.backend_name = "overOS HDA";
    q2_log("[SND] overOS HDA 22050Hz 16-bit stereo initialized!\n");
    return true;
}

void SNDDMA_BeginPainting(void) {
    if (!s_snd_ok) return;
    uint64_t elapsed_ms = ov_ms() - s_snd_start_ms;
    uint64_t total_mono = (elapsed_ms * (uint64_t)HL_SND_RATE * 2ULL) / 1000ULL;
    snd.samplepos = (int)(total_mono & (HL_SND_SAMPLES - 1));
}

void SNDDMA_Submit(void) {
    if (!s_snd_ok || !snd.initialized) return;
    int painted = snd.paintedtime; // in stereo frames
    int diff = painted - s_snd_submitted;
    if (diff <= 0) return;
    int max_frames = HL_SND_SAMPLES / 2;
    if (diff > max_frames) {
        s_snd_submitted = painted - max_frames;
        diff = max_frames;
    }
    if (diff > 4096) diff = 4096; // cap per-frame submit
    int start_frame = s_snd_submitted & (max_frames - 1);
    int first = max_frames - start_frame;
    if (first > diff) first = diff;
    ov_audio(ACTL_PCM_WRITE, (uint64_t)(s_snd_buf + start_frame * 4), (uint64_t)(first * 4));
    int rem = diff - first;
    if (rem > 0) {
        ov_audio(ACTL_PCM_WRITE, (uint64_t)s_snd_buf, (uint64_t)(rem * 4));
    }
    s_snd_submitted += diff;
}

void SNDDMA_Shutdown(void) {
    snd.initialized = false;
    snd.buffer = NULL;
    if (s_snd_ok) {
        ov_audio(ACTL_PCM_CLOSE, 0, 0);
        s_snd_ok = 0;
    }
}

static void overos_poll_input(void) {
    if (!s_win) return;
    if (ui_grabbed(s_win)) {
        int dx = 0, dy = 0;
        ui_motion(s_win, &dx, &dy);
        s_mouse_dx += (float)dx;
        s_mouse_dy += (float)dy;
    }
    int raw[32];
    int n = ui_raw_keys(s_win, raw, 32);
    for (int i = 0; i < n; i++) {
        int down = !(raw[i] & 0x80);
        int sc = raw[i] & 0x7F;
        if (sc == 0x57 && down) { hl_toggle_fullscreen(); continue; }
        int k = sc_to_hl[sc];
        if (k) {
            Key_Event(k, down);
            if (down && k >= 32 && k < 127) CL_CharEvent(k);
        }
    }
    int btns = ui_buttons(s_win);
    if (!ui_grabbed(s_win) && (btns & 1)) ui_grab(s_win, 1);
    int diff = btns ^ s_last_btns;
    for (int b = 0; b < 3; b++) {
        if (diff & (1 << b)) {
            Key_Event(K_MOUSE1 + b, (btns >> b) & 1);
        }
    }
    s_last_btns = btns;
}

// ---- Static Library Dispatch (filesystem_stdio + ref_soft) ----
extern int GetFSAPI(int version, void *api, void *engfuncs, void *memfuncs);
extern int GetRefAPI(int version, void *funcs, void *engfuncs, void *globals);

typedef struct {
    const char *name;
    void *ptr;
} hl_sym_t;

static void *hl_create_interface(const char *name, int *ret) {
    (void)name;
    if (ret) *ret = 1;
    return NULL;
}

static hl_sym_t s_fs_syms[]  = {
    { "GetFSAPI", (void *)GetFSAPI },
    { "CreateInterface", (void *)hl_create_interface },
    { NULL, NULL }
};
static hl_sym_t s_ref_syms[] = {
    { "GetRefAPI", (void *)GetRefAPI },
    { "CreateInterface", (void *)hl_create_interface },
    { NULL, NULL }
};

extern hl_sym_t g_hl_server_syms[];
extern hl_sym_t g_hl_client_syms[];

void *COM_LoadLibrary(const char *dllname, int build_ordinals_table, qboolean directpath) {
    (void)build_ordinals_table; (void)directpath;
    if (!dllname) return NULL;
    q2_log("[LIB] load: "); q2_log(dllname); q2_log("\n");
    if (strstr(dllname, "filesystem")) return s_fs_syms;
    if (strstr(dllname, "soft") || strstr(dllname, "ref")) return s_ref_syms;
    if (strstr(dllname, "server") || strstr(dllname, "hl.")) return g_hl_server_syms;
    if (strstr(dllname, "client")) return g_hl_client_syms;
    return NULL;
}

void COM_FreeLibrary(void *hInstance) { (void)hInstance; }

void *COM_GetProcAddress(void *hInstance, const char *name) {
    if (!hInstance || !name) return NULL;
    hl_sym_t *tbl = (hl_sym_t *)hInstance;
    while (tbl->name) {
        if (strcmp(tbl->name, name) == 0) return tbl->ptr;
        tbl++;
    }
    return NULL;
}

void *COM_GetProcAddressFromDependency(void *hInstance, const char *depname, const char *name) {
    (void)hInstance; (void)depname; (void)name; return NULL;
}
void *COM_FunctionFromName(void *hInstance, const char *pName) {
    return COM_GetProcAddress(hInstance, pName);
}
const char *COM_NameForFunction(void *hInstance, void *function) {
    (void)hInstance; (void)function; return NULL;
}

// ---- Entry Point ----
extern void (*__init_array_start[])(void);
extern void (*__init_array_end[])(void);

int main(void) {
    for (void (**fn)(void) = __init_array_start; fn < __init_array_end; fn++) {
        if (*fn) (*fn)();
    }
    ov_chdir("/programs/HalfLife");
    ov_mkdir("/programs/HalfLife/valve/save");
    ov_mkdir("/programs/HalfLife/valve/media");
    static char *argv[] = {
        "halflife", "-ref", "soft", "-windowed", "-console",
        "+con_oldfont", "1", "+map", "c0a0", NULL
    };
    Host_Main(9, argv, "valve", 0, NULL);
    hl_log_flush();
    ov_exit(0);
    return 0;
}
