// snd_null.c -> настоящий 8-канальный WAV-звук Quake 1 для overOS (HDA PCM)!
#include "quakedef.h"
#include "ovos.h"

#define ACTL_PCM_OPEN   7
#define ACTL_PCM_WRITE  8
#define ACTL_PCM_CLOSE  9

cvar_t bgmvolume = {"bgmvolume", "1", true};
cvar_t volume    = {"volume", "0.7", true};

#define Q_MAX_SFX   128
#define Q_MAX_CHANS 8

typedef struct {
    char           name[64];
    const uint8_t* data;
    uint32_t       len;
    int            bits; // 8 or 16
} qsfx_t;

typedef struct {
    int            active;
    const uint8_t* data;
    uint32_t       len;
    uint32_t       pos;
    int            bits;
    int            vol; // 0..128
} qchan_t;

static qsfx_t   s_sfx[Q_MAX_SFX];
static int      s_nsfx = 0;
static qchan_t  s_chans[Q_MAX_CHANS];
static int      s_audio_ok = 0;
static uint32_t s_last_ms = 0;

static uint32_t q_rd32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint16_t q_rd16(const uint8_t* p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

void S_Init(void) {
    s_nsfx = 0;
    for (int i = 0; i < Q_MAX_CHANS; i++) s_chans[i].active = 0;
    if (ov_audio(ACTL_PCM_OPEN, 11025, 2 | (16 << 8)) == 0) {
        s_audio_ok = 1;
        s_last_ms = (uint32_t)ov_ms();
    }
}

void S_Shutdown(void) {
    if (s_audio_ok) { ov_audio(ACTL_PCM_CLOSE, 0, 0); s_audio_ok = 0; }
}

void S_AmbientOff(void) {}
void S_AmbientOn(void)  {}
void S_TouchSound(char *sample) { (void)sample; }
void S_ClearBuffer(void) {}
void S_ClearPrecache(void) {}
void S_BeginPrecaching(void) {}
void S_EndPrecaching(void) {}
void S_ExtraUpdate(void) {}

void S_StopAllSounds(qboolean clear) {
    (void)clear;
    for (int i = 0; i < Q_MAX_CHANS; i++) s_chans[i].active = 0;
}

void S_StopSound(int entnum, int entchannel) { (void)entnum; (void)entchannel; }

sfx_t *S_PrecacheSound(char *sample) {
    if (!sample || !sample[0]) return NULL;
    for (int i = 0; i < s_nsfx; i++) {
        if (Q_strcmp(s_sfx[i].name, sample) == 0) return (sfx_t*)&s_sfx[i];
    }
    if (s_nsfx >= Q_MAX_SFX) return NULL;

    char path[128];
    Q_strcpy(path, "sound/");
    Q_strcat(path, sample);
    byte* raw = COM_LoadHunkFile(path);
    if (!raw) return NULL;
    int fsize = com_filesize;
    if (fsize < 44 || raw[0] != 'R' || raw[1] != 'I' || raw[2] != 'F' || raw[3] != 'F') return NULL;

    int bits = 8;
    const uint8_t* pcm = NULL;
    uint32_t plen = 0;
    int off = 12;
    while (off + 8 <= fsize) {
        uint32_t csz = q_rd32(raw + off + 4);
        if (raw[off] == 'f' && raw[off+1] == 'm' && raw[off+2] == 't' && raw[off+3] == ' ' && off + 24 <= fsize) {
            bits = (int)q_rd16(raw + off + 22);
        } else if (raw[off] == 'd' && raw[off+1] == 'a' && raw[off+2] == 't' && raw[off+3] == 'a') {
            pcm = raw + off + 8;
            plen = csz;
            if ((int)(off + 8 + plen) > fsize) plen = (uint32_t)(fsize - off - 8);
            break;
        }
        off += 8 + (int)((csz + 1) & ~1u);
    }
    if (!pcm || plen == 0) return NULL;

    // Копируем PCM в постоянную кучу (malloc), иначе Hunk_FreeToLowMark при смене карты
    // затрёт буфер и звук превратится в жужжание!
    uint8_t* copy = (uint8_t*)malloc(plen);
    if (!copy) return NULL;
    memcpy(copy, pcm, plen);

    qsfx_t* slot = &s_sfx[s_nsfx++];
    Q_strncpy(slot->name, sample, sizeof(slot->name) - 1);
    slot->data = copy;
    slot->len  = (bits == 16) ? (plen / 2) : plen;
    slot->bits = bits;
    return (sfx_t*)slot;
}

void S_StartSound(int entnum, int entchannel, sfx_t *sfx, vec3_t origin, float fvol, float attenuation) {
    (void)entnum; (void)entchannel; (void)origin; (void)attenuation;
    if (!s_audio_ok || !sfx) return;
    qsfx_t* q = (qsfx_t*)sfx;
    int ch = 0;
    for (int i = 0; i < Q_MAX_CHANS; i++) {
        if (!s_chans[i].active) { ch = i; break; }
    }
    int v = (int)(fvol * volume.value * 110.0f);
    if (v < 8) v = 8;
    if (v > 128) v = 128;
    s_chans[ch].active = 1;
    s_chans[ch].data   = q->data;
    s_chans[ch].len    = q->len;
    s_chans[ch].pos    = 0;
    s_chans[ch].bits   = q->bits;
    s_chans[ch].vol    = v;
}

void S_StaticSound(sfx_t *sfx, vec3_t origin, float vol, float attenuation) {
    (void)sfx; (void)origin; (void)vol; (void)attenuation;
}

void S_Update(vec3_t origin, vec3_t v_forward, vec3_t v_right, vec3_t v_up) {
    (void)origin; (void)v_forward; (void)v_right; (void)v_up;
    if (!s_audio_ok) return;
    uint32_t now = (uint32_t)ov_ms();
    if (s_last_ms == 0) { s_last_ms = now; return; }
    uint32_t el = now - s_last_ms;
    if (el < 12) return;
    if (el > 60) el = 60;
    s_last_ms = now;

    int frames = (int)((el * 11025u) / 1000u);
    if (frames > 700) frames = 700;
    if (frames < 64)  frames = 64;

    static int16_t mix[700 * 2];
    static int s_was_active = 0;
    int any_active = 0;
    for (int i = 0; i < frames; i++) {
        int32_t sum = 0;
        for (int c = 0; c < Q_MAX_CHANS; c++) {
            if (!s_chans[c].active) continue;
            if (s_chans[c].pos >= s_chans[c].len) { s_chans[c].active = 0; continue; }
            any_active = 1;
            int32_t sample;
            if (s_chans[c].bits == 16) {
                const int16_t* p16 = (const int16_t*)s_chans[c].data;
                sample = p16[s_chans[c].pos++];
            } else {
                sample = ((int32_t)s_chans[c].data[s_chans[c].pos++] - 128) << 8;
            }
            sum += (sample * s_chans[c].vol) >> 7;
        }
        if (sum >  32767) sum =  32767;
        if (sum < -32768) sum = -32768;
        mix[i * 2 + 0] = (int16_t)sum;
        mix[i * 2 + 1] = (int16_t)sum;
    }
    if (any_active || s_was_active) {
        ov_audio(ACTL_PCM_WRITE, (uint64_t)mix, (uint64_t)(frames * 4));
        s_was_active = any_active;
    }
}

void S_LocalSound(char *s) {
    sfx_t* sfx = S_PrecacheSound(s);
    if (sfx) S_StartSound(0, 0, sfx, vec3_origin, 1.0f, 1.0f);
}
