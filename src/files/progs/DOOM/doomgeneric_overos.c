// doomgeneric_overos.c — оконный Desktop-порт DOOM на libui.ll + звук SFX через HDA PCM!
#include "doomgeneric/doomgeneric.h"
#include "doomgeneric/i_sound.h"
#include "doomgeneric/w_wad.h"
#include "doomgeneric/z_zone.h"
#include "libui/ui.h"
#include "libui/libui_ll.h"
#include <stdio.h>

#define WIN_W 640
#define WIN_H 480

#define ACTL_PCM_OPEN   7
#define ACTL_PCM_WRITE  8
#define ACTL_PCM_CLOSE  9

static uint32_t local_palette[256];
extern uint8_t* I_VideoBuffer;

static ui_win_t* s_win = NULL;
static int       s_fullscreen = 0;
static int       s_key_q[64];
static int       s_kq_head = 0, s_kq_tail = 0;

extern void *memset(void *s, int c, size_t n);
static const uint16_t icon_doom16[16];

static void dg_toggle_fullscreen(void) {
    if (!s_win) return;
    ui_end(s_win);
    ui_close(s_win);
    s_win = NULL;

    s_fullscreen = !s_fullscreen;
    int tw = WIN_W, th = WIN_H;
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
    ui_app_id("doom");
    s_win = ui_open("DOOM", tw, th, icon_doom16, WP_FLAG_RESIZABLE);
    if (!s_win) ov_exit(1);
    ui_redraw_all(s_win);
}

static const uint16_t icon_doom16[16] = {
    0b0000000000000000, 0b0111111111111110, 0b0100000000000010, 0b0101111111000010,
    0b0101100011100010, 0b0101100001110010, 0b0101100000110010, 0b0101100000110010,
    0b0101100000110010, 0b0101100001110010, 0b0101100011100010, 0b0101111111000010,
    0b0100000000000010, 0b0111111111111110, 0b0000000000000000, 0b0000000000000000,
};

// =============================================================================
//  8-КАНАЛЬНЫЙ МИКШЕР SFX DOOM (DMX 8-bit 11025 Гц -> HDA 16-bit Stereo PCM)
// =============================================================================
#define SFX_CHANS 8
typedef struct {
    int            active;
    const uint8_t* data;
    uint32_t       len;
    uint32_t       pos;
    int            vol_l;
    int            vol_r;
} sfx_chan_t;

static sfx_chan_t s_chans[SFX_CHANS];
static int        s_audio_ok = 0;
static uint32_t   s_audio_last_ms = 0;

static void sfx_pump_audio(void) {
    if (!s_audio_ok) return;
    uint32_t now = (uint32_t)ov_ms();
    if (s_audio_last_ms == 0) { s_audio_last_ms = now; return; }
    uint32_t elapsed = now - s_audio_last_ms;
    if (elapsed < 10) return;
    if (elapsed > 60) elapsed = 60;
    s_audio_last_ms = now;

    // 11025 Гц * elapsed мс / 1000
    int frames = (int)((elapsed * 11025u) / 1000u);
    if (frames > 700) frames = 700;
    if (frames < 64)  frames = 64;

    static int16_t mix_buf[700 * 2];
    for (int i = 0; i < frames; i++) {
        int32_t l = 0, r = 0;
        for (int c = 0; c < SFX_CHANS; c++) {
            if (!s_chans[c].active) continue;
            if (s_chans[c].pos >= s_chans[c].len) { s_chans[c].active = 0; continue; }
            int32_t s = ((int32_t)s_chans[c].data[s_chans[c].pos++] - 128) * 2;
            l += s * s_chans[c].vol_l;
            r += s * s_chans[c].vol_r;
        }
        if (l >  32767) l =  32767;
        if (l < -32768) l = -32768;
        if (r >  32767) r =  32767;
        if (r < -32768) r = -32768;
        mix_buf[i * 2 + 0] = (int16_t)l;
        mix_buf[i * 2 + 1] = (int16_t)r;
    }
    ov_audio(ACTL_PCM_WRITE, (uint64_t)mix_buf, (uint64_t)(frames * 4));
}

static snddevice_t s_ov_snd_devs[] = { SNDDEVICE_SB };

static boolean ov_snd_init(boolean use_sfx_prefix) {
    (void)use_sfx_prefix;
    for (int i = 0; i < SFX_CHANS; i++) s_chans[i].active = 0;
    if (ov_audio(ACTL_PCM_OPEN, 11025, 2 | (16 << 8)) == 0) {
        s_audio_ok = 1;
        s_audio_last_ms = (uint32_t)ov_ms();
    }
    return true;
}

static void ov_snd_shutdown(void) {
    if (s_audio_ok) { ov_audio(ACTL_PCM_CLOSE, 0, 0); s_audio_ok = 0; }
}

static int ov_snd_get_lump(sfxinfo_t *sfx) {
    char name[16];
    name[0] = 'd'; name[1] = 's';
    int i = 0;
    while (sfx->name[i] && i < 12) { name[2 + i] = sfx->name[i]; i++; }
    name[2 + i] = '\0';
    return W_CheckNumForName(name);
}

static void ov_snd_update_params(int ch, int vol, int sep) {
    if (ch < 0 || ch >= SFX_CHANS) return;
    if (vol < 0) vol = 0;
    if (vol > 127) vol = 127;
    if (sep < 0) sep = 0;
    if (sep > 255) sep = 255;
    s_chans[ch].vol_l = (vol * (255 - sep)) >> 8;
    s_chans[ch].vol_r = (vol * sep) >> 8;
}

static int ov_snd_start(sfxinfo_t *sfx, int ch, int vol, int sep) {
    if (!s_audio_ok || ch < 0 || ch >= SFX_CHANS) return -1;
    int lump = sfx->lumpnum;
    if (lump < 0) return -1;
    int lsize = W_LumpLength(lump);
    if (lsize <= 8) return -1;
    const uint8_t* raw = (const uint8_t*)W_CacheLumpNum(lump, PU_STATIC);
    if (!raw) return -1;
    uint32_t nsamples = (uint32_t)raw[4] | ((uint32_t)raw[5] << 8)
                      | ((uint32_t)raw[6] << 16) | ((uint32_t)raw[7] << 24);
    if (nsamples > (uint32_t)(lsize - 8)) nsamples = (uint32_t)(lsize - 8);
    if (nsamples > 32) { raw += 24; nsamples -= 32; } // пропускаем 16-байтный DMX padding
    else raw += 8;

    s_chans[ch].data   = raw;
    s_chans[ch].len    = nsamples;
    s_chans[ch].pos    = 0;
    s_chans[ch].active = 1;
    ov_snd_update_params(ch, vol, sep);
    return ch;
}

static void ov_snd_stop(int ch) {
    if (ch >= 0 && ch < SFX_CHANS) s_chans[ch].active = 0;
}

static boolean ov_snd_playing(int ch) {
    return (ch >= 0 && ch < SFX_CHANS && s_chans[ch].active) ? true : false;
}

static void ov_snd_cache(sfxinfo_t *sounds, int num_sounds) {
    (void)sounds; (void)num_sounds;
}

sound_module_t overos_sound_module = {
    s_ov_snd_devs, 1,
    ov_snd_init, ov_snd_shutdown, ov_snd_get_lump,
    sfx_pump_audio, ov_snd_update_params, ov_snd_start,
    ov_snd_stop, ov_snd_playing, ov_snd_cache
};

// =============================================================================
//  ВИДЕО И ВВОД ЧЕРЕЗ ОКНО РАБОЧЕГО СТОЛА (libui.ll)
// =============================================================================

void DG_Init(void) {
    // Гарантируем, что DOOM найдёт DOOM1.WAD, даже если запущен из меню Пуск!
    ov_chdir("/programs/DOOM");
    if (libui_bind() < 0) ov_exit(1);
    ui_app_id("doom");
    s_win = ui_open("DOOM", WIN_W, WIN_H, icon_doom16, WP_FLAG_RESIZABLE);
    if (!s_win) ov_exit(1);
    ui_redraw_all(s_win);
}

void DG_DrawFrame(void) {
    if (!s_win) return;
    if (!ui_begin(s_win, 0)) {
        ov_snd_shutdown();
        ui_close(s_win);
        ov_exit(0);
    }

    // Собираем сырые сканкоды из окна в очередь + F11 фуллскрин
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
        dg_toggle_fullscreen();
        return;
    }

    // Масштабирование 320x200 с сохранением классических пропорций 4:3 (без растяжения!)
    if (I_VideoBuffer) {
        int dw = ui_width(s_win);
        int dh = ui_height(s_win);
        uint32_t* dst = ui_pixels(s_win);
        if (dw > 0 && dh > 0) {
            int out_w = dw, out_h = dh;
            if (dw * 3 > dh * 4) {
                out_w = (dh * 4) / 3;
            } else {
                out_h = (dw * 3) / 4;
            }
            if (out_w < 1) out_w = 1;
            if (out_h < 1) out_h = 1;
            int ox = (dw - out_w) / 2;
            int oy = (dh - out_h) / 2;

            if (ox > 0 || oy > 0) {
                memset(dst, 0, (size_t)dw * (size_t)dh * 4);
            }

            uint32_t step_x = (320u << 16) / (uint32_t)out_w;
            uint32_t step_y = (200u << 16) / (uint32_t)out_h;
            uint32_t sy = 0;
            for (int y = 0; y < out_h; y++) {
                const uint8_t* src = I_VideoBuffer + (sy >> 16) * 320;
                uint32_t* row = dst + (oy + y) * dw + ox;
                uint32_t sx = 0;
                for (int x = 0; x < out_w; x++) {
                    row[x] = local_palette[src[sx >> 16]];
                    sx += step_x;
                }
                sy += step_y;
            }
        }
    }

    sfx_pump_audio();
    ui_request_frame(s_win);
    ui_end(s_win);
}

void DG_SleepMs(uint32_t ms) {
    if (ms > 0) ov_sleep(ms);
}

uint32_t DG_GetTicksMs(void) {
    return (uint32_t)ov_ms();
}

int DG_GetKey(int* pressed, unsigned char* doomKey) {
    if (s_kq_head == s_kq_tail) return 0;
    int sc = s_key_q[s_kq_head];
    s_kq_head = (s_kq_head + 1) & 63;
    *pressed = !(sc & 0x80);
    *doomKey = (unsigned char)(sc & 0x7F);
    return 1;
}

void devos_set_palette(const uint8_t* raw_rgb) {
    for (int i = 0; i < 256; i++) {
        uint32_t r = raw_rgb[i * 3 + 0];
        uint32_t g = raw_rgb[i * 3 + 1];
        uint32_t b = raw_rgb[i * 3 + 2];
        local_palette[i] = (r << 16) | (g << 8) | b;
    }
}

void DG_SetWindowTitle(const char *title) {
    if (s_win && title) ui_set_title(s_win, title);
}
