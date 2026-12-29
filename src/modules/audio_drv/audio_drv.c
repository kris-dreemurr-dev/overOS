// audio_drv.c — Перезагружаемый драйвер звука overOS (/drivers/audio.drv)
// Управляет Intel HD Audio: фоновый авто-детект наушников (jack poll), статус и горячий reload!
#include "../../drivers/api.h"
#include <stdint.h>

int driver_entry(const devos_api_t* api, const char* args);

__attribute__((section(".header"), used))
const sys_header_t drv_header = {
    { SYS_MAGIC_0, SYS_MAGIC_1, SYS_MAGIC_2, SYS_MAGIC_3 },
    (driver_entry_t)driver_entry,
    1,
    "audio",
    SYS_FLAG_RESIDENT
};

static const devos_api_t* g_api = 0;
static uint32_t s_last_poll_tick = 0;
static uint32_t s_poll_cnt = 0;

static void k_append(char* out, int max, int* pos, const char* s) {
    while (*s && *pos < max - 1) out[(*pos)++] = *s++;
    out[*pos] = 0;
}

static void k_append_u32(char* out, int max, int* pos, uint32_t v) {
    char tmp[16]; int n = 0;
    if (v == 0) tmp[n++] = '0';
    else while (v > 0 && n < 15) { tmp[n++] = (char)('0' + (v % 10)); v /= 10; }
    while (n > 0 && *pos < max - 1) out[(*pos)++] = tmp[--n];
    out[*pos] = 0;
}

static void audio_poll(void) {
    if (!g_api || !g_api->timer_ticks_ptr || !g_api->hda_jack_poll) return;
    uint32_t now = *g_api->timer_ticks_ptr;
    if ((now - s_last_poll_tick) >= 250) {
        s_last_poll_tick = now;
        g_api->hda_jack_poll();
        s_poll_cnt++;
    }
}

static void audio_stop(void) {
    if (g_api && g_api->hda_stop) {
        g_api->hda_stop();
    }
}

static int audio_status(char* out, int max) {
    int p = 0;
    int st  = (g_api && g_api->hda_get_status) ? g_api->hda_get_status() : 0;
    int tgt = (g_api && g_api->hda_get_target) ? g_api->hda_get_target() : 0;
    int vol = (g_api && g_api->hda_get_volume) ? g_api->hda_get_volume() : 0;
    int hp  = (g_api && g_api->hda_headphones_plugged) ? g_api->hda_headphones_plugged() : 0;

    k_append(out, max, &p, st ? "UP out=" : "DOWN out=");
    if (tgt == 2) k_append(out, max, &p, "HDMI");
    else if (tgt == 1) k_append(out, max, &p, hp ? "Headphones" : "Speakers");
    else k_append(out, max, &p, "None");

    k_append(out, max, &p, " vol=");
    k_append_u32(out, max, &p, (uint32_t)(vol < 0 ? 0 : vol));
    k_append(out, max, &p, "% jack=");
    k_append(out, max, &p, hp ? "PLUGGED" : "unplugged");
    return p;
}

int driver_entry(const devos_api_t* api, const char* args) {
    (void)args;
    g_api = api;
    if (!g_api || !g_api->hda_init) return -1;
    // Если уже инициализирован загрузчиком — не ломаем, иначе поднимаем (при reload hda_stop сбросил!)
    if (!g_api->hda_get_status || g_api->hda_get_status() == 0) {
        if (g_api->hda_init() != 0) return -2;
    }
    s_last_poll_tick = g_api->timer_ticks_ptr ? *g_api->timer_ticks_ptr : 0;
    g_api->drv_register_hooks("audio", audio_poll, audio_stop, audio_status);
    return 0;
}
