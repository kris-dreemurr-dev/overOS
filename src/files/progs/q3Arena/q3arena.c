// Quake 3 Arena (Q3DM17: The Longest Yard) — на аппаратном /lib/opengl.ll (Intel iGPU)!
// 4 пушки (Machinegun, Shotgun, Rocket Launcher + Rocket Jump, Railgun),
// 4 джамп-пада, 4 бота-гладиатора (Sarge, Visor, Anarki, Xaero), 60 FPS на iGPU.
#include <stdint.h>
#include <stddef.h>
#include "libui/ui.h"
#include "libui/libui_ll.h"
#include "opengl/opengl_ll.h"

#define WIN_W       640
#define WIN_H       400
#define Q3_PI       3.1415926535f
#define Q3_TWO_PI   6.2831853071f

#define MAX_PLATS   24
#define MAX_PADS    6
#define MAX_BOTS    4
#define MAX_ROCKETS 16
#define MAX_RAILS   6

static float q_fabs(float x) { return x < 0.0f ? -x : x; }
static float q_sin(float x) {
    while (x >  Q3_PI) x -= Q3_TWO_PI;
    while (x < -Q3_PI) x += Q3_TWO_PI;
    float y = (1.27323954f * x) + (-0.405284735f * x * q_fabs(x));
    return 0.225f * (y * q_fabs(y) - y) + y;
}
static float q_cos(float x) { return q_sin(x + Q3_PI * 0.5f); }
static float q_sqrt(float x) {
    if (x <= 0.0f) return 0.0f;
    union { float f; uint32_t i; } u = { x };
    u.i = 0x1FBD1DF5u + (u.i >> 1);
    float r = u.f;
    r = 0.5f * (r + x / r);
    r = 0.5f * (r + x / r);
    return 0.5f * (r + x / r);
}

static const uint16_t icon_q3[16] = {
    0b0000011111100000, 0b0001100000011000, 0b0010000000000100, 0b0100100000010010,
    0b0101100000011010, 0b1001100000011001, 0b1001100110011001, 0b1000111111110001,
    0b1000011111100001, 0b0100001111000010, 0b0100010110100010, 0b0010010110100100,
    0b0001100110011000, 0b0000010110100000, 0b0000000110000000, 0b0000000000000000,
};

typedef struct {
    float x0, y0, z0, x1, y1, z1;
    GLuint tex;
} plat_t;

typedef struct {
    float x, y, z;
    float vx, vy, vz;
} pad_t;

typedef struct {
    int   active;
    const char* name;
    float x, y, z, vx, vy, vz, yaw;
    int   hp;
    float shoot_cd, hurt_t, respawn_t;
    float r, g, b;
} bot_t;

typedef struct {
    int   active;
    int   from_player;
    float x, y, z, vx, vy, vz;
    float life;
} rocket_t;

typedef struct {
    int   active;
    float x0, y0, z0, x1, y1, z1;
    float life;
} rail_t;

static plat_t   s_plats[MAX_PLATS];
static int      s_nplats = 0;
static pad_t    s_pads[MAX_PADS];
static int      s_npads = 0;
static bot_t    s_bots[MAX_BOTS];
static rocket_t s_rockets[MAX_ROCKETS];
static rail_t   s_rails[MAX_RAILS];

static GLuint   s_tex_metal, s_tex_pad, s_tex_goth, s_tex_trim;
static uint32_t s_tbuf[32 * 32];
static uint8_t  s_held[128];

// Состояние игрока
static float    s_px = 0.0f, s_py = 2.5f, s_pz = -12.0f;
static float    s_vx = 0.0f, s_vy = 0.0f, s_vz = 0.0f;
static float    s_yaw = 0.0f, s_pitch = 0.0f;
static int      s_on_ground = 0;
static int      s_hp = 125, s_armor = 50, s_frags = 0, s_deaths = 0;
static int      s_wpn = 3; // стартуем с легендарного Rocket Launcher! (1=MG, 2=SG, 3=RL, 4=Rail)
static float    s_fire_cd = 0.0f, s_fire_anim = 0.0f, s_hurt_t = 0.0f;
static float    s_banner_t = 0.0f;
static char     s_banner[64] = "FIGHT!";

static void set_banner(const char* s) {
    ov_strlcpy(s_banner, s, sizeof(s_banner));
    s_banner_t = 2.0f;
}

static void add_plat(float x0, float y0, float z0, float x1, float y1, float z1, GLuint tex) {
    if (s_nplats >= MAX_PLATS) return;
    s_plats[s_nplats++] = (plat_t){ x0, y0, z0, x1, y1, z1, tex };
}

static void add_pad(float x, float y, float z, float vx, float vy, float vz) {
    if (s_npads >= MAX_PADS) return;
    s_pads[s_npads++] = (pad_t){ x, y, z, vx, vy, vz };
}

static void init_textures(void) {
    glGenTextures(1, &s_tex_metal);
    glGenTextures(1, &s_tex_pad);
    glGenTextures(1, &s_tex_goth);
    glGenTextures(1, &s_tex_trim);

    // 1: Тёмный готический металл Q3DM17
    for (int y = 0; y < 32; y++) for (int x = 0; x < 32; x++) {
        int b = 68 + (((x * 19 + y * 37) ^ (x * y)) & 15);
        if (x < 2 || y < 2 || x > 29 || y > 29) b -= 22;
        if (x == 16 || y == 16) b -= 14;
        s_tbuf[y * 32 + x] = 0xFF000000u | ((uint32_t)(b + 6) << 16) | ((uint32_t)(b + 2) << 8) | (uint32_t)b;
    }
    glBindTexture(GL_TEXTURE_2D, s_tex_metal);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_BGRA, 32, 32, 0, GL_BGRA, GL_UNSIGNED_BYTE, s_tbuf);

    // 2: Светящийся Jump Pad (жёлто-оранжевый с кольцами)
    for (int y = 0; y < 32; y++) for (int x = 0; x < 32; x++) {
        int dx = x - 16, dy = y - 16;
        int d2 = dx * dx + dy * dy;
        uint32_t c = (d2 < 36) ? 0xFFFFF080u : (d2 < 110) ? 0xFFFF9810u : (d2 < 190) ? 0xFFD04810u : 0xFF282018u;
        s_tbuf[y * 32 + x] = c;
    }
    glBindTexture(GL_TEXTURE_2D, s_tex_pad);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_BGRA, 32, 32, 0, GL_BGRA, GL_UNSIGNED_BYTE, s_tbuf);

    // 3: Камень/кирпич башни
    for (int y = 0; y < 32; y++) for (int x = 0; x < 32; x++) {
        int seam = (y % 8 == 0) || ((x + (y / 8) * 8) % 16 == 0);
        int b = seam ? 42 : (92 + ((x * 7 + y * 13) & 15));
        s_tbuf[y * 32 + x] = 0xFF000000u | ((uint32_t)(b + 14) << 16) | ((uint32_t)(b + 4) << 8) | (uint32_t)(b - 6);
    }
    glBindTexture(GL_TEXTURE_2D, s_tex_goth);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_BGRA, 32, 32, 0, GL_BGRA, GL_UNSIGNED_BYTE, s_tbuf);

    // 4: Энерго-бордюр (неоново-оранжевый)
    for (int y = 0; y < 32; y++) for (int x = 0; x < 32; x++) {
        int glow = (y > 10 && y < 22);
        s_tbuf[y * 32 + x] = glow ? 0xFFE86A1Au : 0xFF2E2A28u;
    }
    glBindTexture(GL_TEXTURE_2D, s_tex_trim);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_BGRA, 32, 32, 0, GL_BGRA, GL_UNSIGNED_BYTE, s_tbuf);
}

static void init_q3dm17(void) {
    s_nplats = 0; s_npads = 0;

    // Главная нижняя арена (парит в космосе!)
    add_plat(-8.0f, -1.0f, -15.0f,  8.0f, 0.0f,  8.0f, s_tex_metal);
    // Центральная возвышенность (где в Q3DM17 лежит Rocket Launcher)
    add_plat(-4.0f,  0.0f,  -5.0f,  4.0f, 1.0f,  3.0f, s_tex_goth);
    // Мостик вперёд к дальней платформе Quad Damage
    add_plat(-2.2f,  0.0f,   8.0f,  2.2f, 0.6f, 16.0f, s_tex_trim);
    add_plat(-5.5f,  0.0f,  16.0f,  5.5f, 1.0f, 24.0f, s_tex_goth);
    // Верхняя башня Railgun (прыгать с джамп-падов!)
    add_plat(-4.5f,  5.0f,   1.0f,  4.5f, 5.8f,  8.5f, s_tex_metal);
    // Боковые парящие острова слева и справа
    add_plat(-16.0f, 1.5f,  -8.0f, -10.5f, 2.3f,  2.0f, s_tex_goth);
    add_plat( 10.5f, 1.5f,  -8.0f,  16.0f, 2.3f,  2.0f, s_tex_goth);
    // Декоративные готические колонны на главной арене
    add_plat(-7.5f,  0.0f,  -14.5f, -6.5f, 4.5f, -13.5f, s_tex_trim);
    add_plat( 6.5f,  0.0f,  -14.5f,  7.5f, 4.5f, -13.5f, s_tex_trim);
    add_plat(-7.5f,  0.0f,    6.5f, -6.5f, 5.5f,   7.5f, s_tex_trim);
    add_plat( 6.5f,  0.0f,    6.5f,  7.5f, 5.5f,   7.5f, s_tex_trim);

    // 4 ДЖАМП-ПАДА (подбрасывают на верхнюю платформу и боковые острова!)
    add_pad(-6.2f, 0.02f, -1.0f,  2.5f, 14.5f,  3.2f); // слева -> на башню Railgun
    add_pad( 6.2f, 0.02f, -1.0f, -2.5f, 14.5f,  3.2f); // справа -> на башню Railgun
    add_pad(-13.0f, 2.32f, -3.0f, 7.5f, 11.5f,  1.0f); // с левого острова -> в центр
    add_pad( 13.0f, 2.32f, -3.0f,-7.5f, 11.5f,  1.0f); // с правого острова -> в центр

    // 4 бота-гладиатора
    static const char* const bnames[4] = { "SARGE", "VISOR", "ANARKI", "XAERO" };
    static const float bpos[4][3] = {
        { -5.0f, 1.5f,  4.0f }, {  5.0f, 1.5f,  4.0f },
        {  0.0f, 6.8f,  5.0f }, {  0.0f, 2.0f, 20.0f }
    };
    static const float bcol[4][3] = {
        { 0.90f, 0.30f, 0.25f }, { 0.25f, 0.85f, 0.45f },
        { 0.95f, 0.78f, 0.20f }, { 0.30f, 0.70f, 1.00f }
    };
    for (int i = 0; i < MAX_BOTS; i++) {
        s_bots[i] = (bot_t){
            1, bnames[i], bpos[i][0], bpos[i][1], bpos[i][2],
            0, 0, 0, (float)i * 1.5f, 100, 1.0f + (float)i * 0.4f, 0.0f, 0.0f,
            bcol[i][0], bcol[i][1], bcol[i][2]
        };
    }
    set_banner("Q3DM17: THE LONGEST YARD - FIGHT!");
}

static void respawn_player(void) {
    s_px = 0.0f; s_py = 2.5f; s_pz = -12.0f;
    s_vx = s_vy = s_vz = 0.0f;
    s_hp = 125; s_armor = 50;
}

static void spawn_rocket(int from_player, float x, float y, float z, float dx, float dy, float dz) {
    for (int i = 0; i < MAX_ROCKETS; i++) {
        if (!s_rockets[i].active) {
            s_rockets[i] = (rocket_t){ 1, from_player, x, y, z, dx * 22.0f, dy * 22.0f, dz * 22.0f, 3.0f };
            return;
        }
    }
}

static void spawn_rail(float x0, float y0, float z0, float x1, float y1, float z1) {
    for (int i = 0; i < MAX_RAILS; i++) {
        if (!s_rails[i].active) {
            s_rails[i] = (rail_t){ 1, x0, y0, z0, x1, y1, z1, 0.45f };
            return;
        }
    }
}

static void damage_bot(int bi, int dmg, int is_rail) {
    bot_t* b = &s_bots[bi];
    if (!b->active) return;
    b->hp -= dmg;
    b->hurt_t = 0.35f;
    if (b->hp <= 0) {
        b->active = 0;
        b->respawn_t = 3.0f;
        s_frags++;
        char msg[64]; int p = 0; msg[0] = 0;
        const char* pref = is_rail ? "IMPRESSIVE! FRAGGED " : "YOU FRAGGED ";
        while (*pref) msg[p++] = *pref++;
        const char* nm = b->name;
        while (*nm && p < 62) msg[p++] = *nm++;
        msg[p] = 0;
        set_banner(msg);
    }
}

static void explode_at(float ex, float ey, float ez) {
    // Сплеш-урон по ботам
    for (int i = 0; i < MAX_BOTS; i++) {
        if (!s_bots[i].active) continue;
        float dx = s_bots[i].x - ex, dy = (s_bots[i].y + 0.9f) - ey, dz = s_bots[i].z - ez;
        float d = q_sqrt(dx*dx + dy*dy + dz*dz);
        if (d < 4.0f) {
            int dmg = (int)((1.0f - d / 4.0f) * 95.0f);
            if (dmg > 0) damage_bot(i, dmg, 0);
        }
    }
    // ROCKET JUMP + сплеш для игрока!
    float pdx = s_px - ex, pdy = (s_py - 0.6f) - ey, pdz = s_pz - ez;
    float pd = q_sqrt(pdx*pdx + pdy*pdy + pdz*pdz);
    if (pd < 4.0f && pd > 0.05f) {
        float k = (1.0f - pd / 4.0f);
        s_vx += (pdx / pd) * k * 10.0f;
        s_vy += ((pdy / pd) + 0.8f) * k * 11.0f;
        s_vz += (pdz / pd) * k * 10.0f;
        s_on_ground = 0;
        s_hp -= (int)(k * 20.0f);
        s_hurt_t = 0.3f;
        if (s_hp <= 0) { s_deaths++; respawn_player(); set_banner("YOU BLEW YOURSELF UP!"); }
    }
}

static void player_fire(void) {
    if (s_fire_cd > 0.0f) return;
    float dx = q_sin(s_yaw) * q_cos(s_pitch);
    float dy = -q_sin(s_pitch);
    float dz = q_cos(s_yaw) * q_cos(s_pitch);
    s_fire_anim = 1.0f;

    if (s_wpn == 3) {
        // Rocket Launcher
        s_fire_cd = 0.55f;
        spawn_rocket(1, s_px + dx * 0.6f, s_py - 0.15f + dy * 0.6f, s_pz + dz * 0.6f, dx, dy, dz);
        return;
    }

    int dmg = (s_wpn == 1) ? 14 : (s_wpn == 2) ? 55 : 110;
    s_fire_cd = (s_wpn == 1) ? 0.11f : (s_wpn == 2) ? 0.65f : 0.95f;
    float range = (s_wpn == 2) ? 14.0f : 50.0f;

    if (s_wpn == 4) {
        spawn_rail(s_px + q_cos(s_yaw)*0.25f, s_py - 0.15f, s_pz - q_sin(s_yaw)*0.25f,
                   s_px + dx * 36.0f, s_py + dy * 36.0f, s_pz + dz * 36.0f);
    }

    for (int i = 0; i < MAX_BOTS; i++) {
        if (!s_bots[i].active) continue;
        float vx = s_bots[i].x - s_px, vy = (s_bots[i].y + 0.9f) - s_py, vz = s_bots[i].z - s_pz;
        float proj = vx*dx + vy*dy + vz*dz;
        if (proj <= 0.3f || proj > range) continue;
        float ex = vx - dx*proj, ey = vy - dy*proj, ez = vz - dz*proj;
        float d = q_sqrt(ex*ex + ey*ey + ez*ez);
        if (d < (s_wpn == 2 ? 1.4f : 0.95f)) {
            damage_bot(i, dmg, s_wpn == 4);
            break;
        }
    }
}

// --- OpenGL 1.1 примитивы ---
static void gl_draw_box(float x0, float y0, float z0, float x1, float y1, float z1,
                        float r, float g, float b, float uv_scale) {
    float ux = (x1 - x0) * uv_scale; if (ux < 1.0f) ux = 1.0f;
    float uy = (y1 - y0) * uv_scale; if (uy < 1.0f) uy = 1.0f;
    float uz = (z1 - z0) * uv_scale; if (uz < 1.0f) uz = 1.0f;

    glBegin(GL_QUADS);
    // Top +Y
    glColor3f(r, g, b);
    glTexCoord2f(0, uz);  glVertex3f(x0, y1, z1);
    glTexCoord2f(ux, uz); glVertex3f(x1, y1, z1);
    glTexCoord2f(ux, 0);  glVertex3f(x1, y1, z0);
    glTexCoord2f(0, 0);   glVertex3f(x0, y1, z0);
    // Bottom -Y
    glColor3f(r*0.5f, g*0.5f, b*0.5f);
    glTexCoord2f(0, uz);  glVertex3f(x0, y0, z0);
    glTexCoord2f(ux, uz); glVertex3f(x1, y0, z0);
    glTexCoord2f(ux, 0);  glVertex3f(x1, y0, z1);
    glTexCoord2f(0, 0);   glVertex3f(x0, y0, z1);
    // Front +Z
    glColor3f(r*0.85f, g*0.85f, b*0.85f);
    glTexCoord2f(0, uy);  glVertex3f(x0, y0, z1);
    glTexCoord2f(ux, uy); glVertex3f(x1, y0, z1);
    glTexCoord2f(ux, 0);  glVertex3f(x1, y1, z1);
    glTexCoord2f(0, 0);   glVertex3f(x0, y1, z1);
    // Back -Z
    glColor3f(r*0.7f, g*0.7f, b*0.7f);
    glTexCoord2f(0, uy);  glVertex3f(x1, y0, z0);
    glTexCoord2f(ux, uy); glVertex3f(x0, y0, z0);
    glTexCoord2f(ux, 0);  glVertex3f(x0, y1, z0);
    glTexCoord2f(0, 0);   glVertex3f(x1, y1, z0);
    // Right +X
    glColor3f(r*0.8f, g*0.8f, b*0.8f);
    glTexCoord2f(0, uy);  glVertex3f(x1, y0, z1);
    glTexCoord2f(uz, uy); glVertex3f(x1, y0, z0);
    glTexCoord2f(uz, 0);  glVertex3f(x1, y1, z0);
    glTexCoord2f(0, 0);   glVertex3f(x1, y1, z1);
    // Left -X
    glColor3f(r*0.65f, g*0.65f, b*0.65f);
    glTexCoord2f(0, uy);  glVertex3f(x0, y0, z0);
    glTexCoord2f(uz, uy); glVertex3f(x0, y0, z1);
    glTexCoord2f(uz, 0);  glVertex3f(x0, y1, z1);
    glTexCoord2f(0, 0);   glVertex3f(x0, y1, z0);
    glEnd();
}

int main(void) {
    if (libui_bind() < 0) ov_exit(1);
    if (opengl_bind() < 0) ov_exit(2);

    ui_app_id("q3arena");
    ui_win_t* w = ui_open("Quake III Arena — Q3DM17 (OpenGL 1.1)", WIN_W, WIN_H, icon_q3, 0);
    if (!w) ov_exit(1);
    ui_redraw_all(w);

    ovgl_make_current(ui_pixels(w), WIN_W, WIN_H);
    glViewport(0, 0, WIN_W, WIN_H);
    glClearColor(0.03f, 0.04f, 0.09f, 1.0f); // открытый космос Q3DM17
    glEnable(GL_DEPTH_TEST);

    init_textures();
    init_q3dm17();

    uint32_t prev = (uint32_t)ov_ms(), fps_t = prev;
    int fps = 0, frames = 0;

    while (ui_begin(w, 16)) {
        uint32_t now = (uint32_t)ov_ms();
        float dt = (float)(now - prev) * 0.001f;
        if (dt > 0.06f) dt = 0.06f;
        if (dt < 0.001f) dt = 0.001f;
        prev = now;

        frames++;
        if (now - fps_t >= 500) {
            fps = (int)((frames * 1000) / (now - fps_t + 1));
            frames = 0; fps_t = now;
        }

        // --- Ввод ---
        int btns = ui_buttons(w);
        if (!ui_grabbed(w) && (btns & 1)) ui_grab(w, 1);
        if (ui_key_pressed(w, WP_KEY_ESC) && ui_grabbed(w)) ui_grab(w, 0);

        if (ui_grabbed(w)) {
            int mdx = 0, mdy = 0;
            ui_motion(w, &mdx, &mdy);
            s_yaw   += (float)mdx * 0.0030f;
            s_pitch += (float)mdy * 0.0030f;
            if (btns & 1) player_fire();
        }

        int raw[32]; int nr = ui_raw_keys(w, raw, 32);
        for (int i = 0; i < nr; i++) {
            int c = raw[i] & 0x7F;
            if (c < 128) s_held[c] = (raw[i] & 0x80) ? 0 : 1;
        }
        if (ui_key_pressed(w, 0x02)) s_wpn = 1;
        if (ui_key_pressed(w, 0x03)) s_wpn = 2;
        if (ui_key_pressed(w, 0x04)) s_wpn = 3;
        if (ui_key_pressed(w, 0x05)) s_wpn = 4;

        if (s_held[0x4B]) s_yaw   -= 2.2f * dt;
        if (s_held[0x4D]) s_yaw   += 2.2f * dt;
        if (s_held[0x48]) s_pitch -= 1.5f * dt;
        if (s_held[0x50]) s_pitch += 1.5f * dt;
        if (s_pitch >  1.3f) s_pitch =  1.3f;
        if (s_pitch < -1.3f) s_pitch = -1.3f;

        if (s_fire_cd > 0.0f)   s_fire_cd   -= dt;
        if (s_fire_anim > 0.0f) s_fire_anim -= dt * 4.0f;
        if (s_hurt_t > 0.0f)    s_hurt_t    -= dt * 2.5f;
        if (s_banner_t > 0.0f)  s_banner_t  -= dt;

        // --- Ураганная физика Quake 3 ---
        float fx = q_sin(s_yaw), fz = q_cos(s_yaw);
        float rx = q_cos(s_yaw), rz = -q_sin(s_yaw);
        float mx = 0.0f, mz = 0.0f;
        if (s_held[0x11]) { mx += fx; mz += fz; }
        if (s_held[0x1F]) { mx -= fx; mz -= fz; }
        if (s_held[0x20]) { mx += rx; mz += rz; }
        if (s_held[0x1E]) { mx -= rx; mz -= rz; }

        float wish_spd = 9.0f;
        if (s_on_ground) {
            s_vx = mx * wish_spd;
            s_vz = mz * wish_spd;
            if (s_held[0x39]) { s_vy = 8.2f; s_on_ground = 0; }
        } else {
            s_vx += mx * 14.0f * dt;
            s_vz += mz * 14.0f * dt;
        }
        s_vy -= 21.0f * dt;
        s_px += s_vx * dt;
        s_py += s_vy * dt;
        s_pz += s_vz * dt;

        // Приземление на платформы
        s_on_ground = 0;
        for (int i = 0; i < s_nplats; i++) {
            plat_t* p = &s_plats[i];
            if (s_px > p->x0 - 0.35f && s_px < p->x1 + 0.35f &&
                s_pz > p->z0 - 0.35f && s_pz < p->z1 + 0.35f) {
                float feet = s_py - 1.65f;
                if (s_vy <= 0.0f && feet <= p->y1 && feet >= p->y1 - 0.7f) {
                    s_py = p->y1 + 1.65f;
                    s_vy = 0.0f;
                    s_on_ground = 1;
                }
            }
        }
        // Джамп-пады!
        for (int i = 0; i < s_npads; i++) {
            pad_t* pd = &s_pads[i];
            float d2 = (s_px - pd->x)*(s_px - pd->x) + (s_pz - pd->z)*(s_pz - pd->z);
            if (d2 < 2.2f && q_fabs((s_py - 1.65f) - pd->y) < 0.8f) {
                s_vx = pd->vx; s_vy = pd->vy; s_vz = pd->vz;
                s_on_ground = 0;
            }
        }
        // Падение в космос
        if (s_py < -10.0f) { s_deaths++; respawn_player(); set_banner("FELL INTO THE VOID!"); }

        // --- Боты ---
        for (int i = 0; i < MAX_BOTS; i++) {
            bot_t* b = &s_bots[i];
            if (!b->active) {
                b->respawn_t -= dt;
                if (b->respawn_t <= 0.0f) {
                    b->active = 1; b->hp = 100;
                    b->x = (i & 1) ? 5.0f : -5.0f; b->y = 1.5f; b->z = (i < 2) ? 4.0f : 19.0f;
                }
                continue;
            }
            if (b->hurt_t > 0.0f) b->hurt_t -= dt;
            b->yaw += dt * (0.9f + (float)i * 0.2f);
            b->x += q_cos(b->yaw) * 2.2f * dt;
            // Ограничиваем в пределах платформ
            if (b->x < -6.5f) b->x = -6.5f;
            if (b->x >  6.5f) b->x =  6.5f;
            b->shoot_cd -= dt;
            if (b->shoot_cd <= 0.0f) {
                b->shoot_cd = 2.4f + (float)i * 0.5f;
                float dx = s_px - b->x, dy = (s_py - 0.3f) - (b->y + 1.0f), dz = s_pz - b->z;
                float len = q_sqrt(dx*dx + dy*dy + dz*dz);
                if (len > 1.0f && len < 26.0f) {
                    spawn_rocket(0, b->x, b->y + 1.1f, b->z, dx/len, dy/len, dz/len);
                }
            }
        }

        // --- Ракеты и лучи Railgun ---
        for (int i = 0; i < MAX_ROCKETS; i++) {
            rocket_t* rk = &s_rockets[i];
            if (!rk->active) continue;
            rk->life -= dt;
            rk->x += rk->vx * dt; rk->y += rk->vy * dt; rk->z += rk->vz * dt;
            int hit = (rk->life <= 0.0f);
            for (int p = 0; p < s_nplats && !hit; p++) {
                plat_t* pl = &s_plats[p];
                if (rk->x > pl->x0 && rk->x < pl->x1 && rk->y > pl->y0 && rk->y < pl->y1 && rk->z > pl->z0 && rk->z < pl->z1)
                    hit = 1;
            }
            if (!hit && rk->from_player) {
                for (int bi = 0; bi < MAX_BOTS; bi++) {
                    if (!s_bots[bi].active) continue;
                    float dx = rk->x - s_bots[bi].x, dy = rk->y - (s_bots[bi].y + 0.9f), dz = rk->z - s_bots[bi].z;
                    if (dx*dx + dy*dy + dz*dz < 1.3f) { hit = 1; break; }
                }
            }
            if (!hit && !rk->from_player) {
                float dx = rk->x - s_px, dy = rk->y - (s_py - 0.6f), dz = rk->z - s_pz;
                if (dx*dx + dy*dy + dz*dz < 1.2f) hit = 1;
            }
            if (hit) { rk->active = 0; explode_at(rk->x, rk->y, rk->z); }
        }
        for (int i = 0; i < MAX_RAILS; i++) {
            if (s_rails[i].active) { s_rails[i].life -= dt; if (s_rails[i].life <= 0.0f) s_rails[i].active = 0; }
        }

        // === РЕНДЕР ЧЕРЕЗ НАСТОЯЩИЙ /lib/opengl.ll (Intel iGPU!) ===
        ovgl_make_current(ui_pixels(w), WIN_W, WIN_H);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

        glMatrixMode(GL_PROJECTION);
        glLoadIdentity();
        glPerspective(78.0f, (float)WIN_W / (float)WIN_H, 0.15f, 120.0f);

        glMatrixMode(GL_MODELVIEW);
        glLoadIdentity();
        glRotatef(s_pitch * (180.0f / Q3_PI), 1.0f, 0.0f, 0.0f);
        glRotatef(s_yaw   * (180.0f / Q3_PI), 0.0f, 1.0f, 0.0f);
        // В OpenGL камера смотрит вдоль -Z, а наш мир вдоль +Z -> разворот на 180 по Y
        glRotatef(180.0f, 0.0f, 1.0f, 0.0f);
        glTranslatef(-s_px, -s_py, -s_pz);

        // 1. Платформы Q3DM17
        glEnable(GL_TEXTURE_2D);
        for (int i = 0; i < s_nplats; i++) {
            plat_t* p = &s_plats[i];
            glBindTexture(GL_TEXTURE_2D, p->tex);
            gl_draw_box(p->x0, p->y0, p->z0, p->x1, p->y1, p->z1, 1.0f, 1.0f, 1.0f, 0.35f);
        }

        // 2. Джамп-пады
        glBindTexture(GL_TEXTURE_2D, s_tex_pad);
        for (int i = 0; i < s_npads; i++) {
            pad_t* pd = &s_pads[i];
            gl_draw_box(pd->x - 1.0f, pd->y, pd->z - 1.0f, pd->x + 1.0f, pd->y + 0.15f, pd->z + 1.0f, 1.0f, 1.0f, 1.0f, 0.5f);
        }

        // 3. Боты-гладиаторы + Ракеты + Лучи Railgun
        glDisable(GL_TEXTURE_2D);
        for (int i = 0; i < MAX_BOTS; i++) {
            bot_t* b = &s_bots[i];
            if (!b->active) continue;
            float cr = b->hurt_t > 0.0f ? 1.0f : b->r;
            float cg = b->hurt_t > 0.0f ? 0.1f : b->g;
            float cb = b->hurt_t > 0.0f ? 0.1f : b->b;
            // Ноги, торс, голова
            gl_draw_box(b->x - 0.35f, b->y,         b->z - 0.25f, b->x + 0.35f, b->y + 0.75f, b->z + 0.25f, cr*0.6f, cg*0.6f, cb*0.6f, 1.0f);
            gl_draw_box(b->x - 0.45f, b->y + 0.75f, b->z - 0.30f, b->x + 0.45f, b->y + 1.45f, b->z + 0.30f, cr, cg, cb, 1.0f);
            gl_draw_box(b->x - 0.28f, b->y + 1.45f, b->z - 0.28f, b->x + 0.28f, b->y + 1.95f, b->z + 0.28f, 0.9f, 0.8f, 0.7f, 1.0f);
        }
        for (int i = 0; i < MAX_ROCKETS; i++) {
            rocket_t* rk = &s_rockets[i];
            if (!rk->active) continue;
            gl_draw_box(rk->x - 0.2f, rk->y - 0.2f, rk->z - 0.2f, rk->x + 0.2f, rk->y + 0.2f, rk->z + 0.2f, 1.0f, 0.65f, 0.1f, 1.0f);
        }
        for (int i = 0; i < MAX_RAILS; i++) {
            rail_t* rl = &s_rails[i];
            if (!rl->active) continue;
            glBegin(GL_QUADS);
            glColor3f(0.2f, 0.95f, 1.0f);
            glVertex3f(rl->x0, rl->y0 - 0.08f, rl->z0);
            glVertex3f(rl->x1, rl->y1 - 0.08f, rl->z1);
            glVertex3f(rl->x1, rl->y1 + 0.08f, rl->z1);
            glVertex3f(rl->x0, rl->y0 + 0.08f, rl->z0);
            glEnd();
        }

        glFlush();

        // === QUAKE 3 HUD (поверх аппаратного OpenGL кадра) ===
        // Прицел
        ui_fill(w, WIN_W/2 - 6, WIN_H/2, 13, 1, 0xFF8C2A);
        ui_fill(w, WIN_W/2, WIN_H/2 - 6, 1, 13, 0xFF8C2A);

        // Оружие внизу справа
        int kick = (int)(s_fire_anim * 18.0f);
        uint32_t wc = (s_wpn == 1) ? 0x7A8490 : (s_wpn == 2) ? 0xB87333 : (s_wpn == 3) ? 0xC83A22 : 0x22C8E8;
        ui_fill(w, WIN_W - 140 - kick, WIN_H - 76 + kick/2, 46, 56, wc);
        ui_fill(w, WIN_W - 134 - kick, WIN_H - 72 + kick/2, 34, 18, 0x1E2228);

        // Верхняя полоса
        ui_fill(w, 0, 0, WIN_W, 22, 0x120E14);
        char nf[12], nt[12], nfr[12], nhp[12];
        ui_itoa(fps, nf); ui_itoa(ovgl_get_tri_count(), nt);
        ui_itoa(s_frags, nfr); ui_itoa(s_hp, nhp);
        ui_text(w, 8, 3, ovgl_get_backend() ? "QUAKE 3 ARENA (Q3DM17)  [Intel iGPU]" : "QUAKE 3 ARENA (Q3DM17)  [Software]", 0xFF8C2A);
        ui_text(w, WIN_W - 150, 3, "FPS:", UI_TEXT_MUTED); ui_text(w, WIN_W - 118, 3, nf, UI_SUCCESS);
        ui_text(w, WIN_W - 84,  3, "FRAGS:", UI_TEXT_MUTED); ui_text(w, WIN_W - 30, 3, nfr, 0xFFCC33);

        // Нижний HUD
        static const char* const wnames[5] = { "", "1:MACHINEGUN", "2:SHOTGUN", "3:ROCKET LAUNCHER", "4:RAILGUN" };
        ui_fill(w, 0, WIN_H - 26, WIN_W, 26, 0x120E14);
        ui_text(w, 12,  WIN_H - 21, "HP:", 0xFF8C2A); ui_text(w, 38, WIN_H - 21, nhp, s_hp < 35 ? UI_DANGER : 0xFFFFFF);
        ui_text(w, 110, WIN_H - 21, wnames[s_wpn], 0xFFCC33);
        ui_text(w, WIN_W - 220, WIN_H - 21, "1-4:Weapons  LMB:Fire  Esc:Cursor", UI_TEXT_MUTED);

        // Баннер фрага / объявление по центру
        if (s_banner_t > 0.0f) {
            int bw = ui_text_width(s_banner) + 24;
            ui_fill(w, (WIN_W - bw)/2, 42, bw, 24, 0x201010);
            ui_frame(w, (WIN_W - bw)/2, 42, bw, 24, 0xFF8C2A);
            ui_text(w, (WIN_W - bw)/2 + 12, 46, s_banner, 0xFFCC33);
        }

        ui_request_frame(w);
        ui_end(w);
    }

    ui_close(w);
    ov_exit(0);
    return 0;
}
