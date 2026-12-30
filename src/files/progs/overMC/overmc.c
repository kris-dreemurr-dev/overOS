// overMC — минимальный нативный лаунчер Minecraft 26.3 для overOS
#include "ovos.h"
#include "libui/ui.h"
#include "libui/libui_ll.h"

static char s_nick[32] = "kris";
static int  s_ram_idx  = 0; // 0=1024M, 1=2048M, 2=3072M
static int  s_offline  = 1;
static char s_status[160] = "Готов к запуску Minecraft 26.3 (OpenJDK 27 + OpenGL 4.6)";
static int  s_launched = 0;

static const int   RAM_MB[3]  = { 1024, 2048, 3072 };
static const char* RAM_LBL[3] = { "1 ГБ", "2 ГБ", "3 ГБ" };

static void write_cfg(void) {
    char buf[128];
    int n = 0;
    const char* s = "nick=";
    while (*s) buf[n++] = *s++;
    for (int i = 0; s_nick[i] && n < 80; i++) buf[n++] = s_nick[i];
    buf[n++] = '\n';
    s = "ram=";
    while (*s) buf[n++] = *s++;
    int v = RAM_MB[s_ram_idx];
    char d[8]; int dn = 0;
    while (v > 0) { d[dn++] = (char)('0' + (v % 10)); v /= 10; }
    while (dn--) buf[n++] = d[dn];
    buf[n++] = '\n';
    s = s_offline ? "offline=1\n" : "offline=0\n";
    while (*s) buf[n++] = *s++;
    buf[n] = 0;
    int fd = ov_open("/mc/launcher.cfg", OV_O_WRONLY | OV_O_CREAT);
    if (fd >= 0) {
        ov_write(fd, buf, (uint64_t)n);
        ov_close(fd);
    }
}

static void launch_game(void) {
    int fd = ov_open("/programs/mc26.elf", OV_O_RDONLY);
    if (fd < 0) {
        ov_strlcpy(s_status, "Не найден /programs/mc26.elf (скопируйте пакет Minecraft в /mc и /jvm)", sizeof s_status);
        return;
    }
    ov_close(fd);
    write_cfg();
    uint64_t ug = ((uint64_t)ov_getuid() << 32) | (uint64_t)ov_getgid();
    int pid = ov_spawn("/programs/mc26.elf", "", ug);
    if (pid > 0) {
        s_launched = 1;
        ov_strlcpy(s_status, "Запускаю Minecraft 26.3... Окно откроется через ~40-60 с.", sizeof s_status);
    } else {
        ov_strlcpy(s_status, "Ошибка запуска /programs/mc26.elf", sizeof s_status);
    }
}

int main(void) {
    libui_bind();
    ui_app_id("overmc");

    ov_user_t u;
    if (ov_getpwuid(ov_getuid(), &u) == 1 && u.name[0]) {
        ov_strlcpy(s_nick, u.name, sizeof s_nick);
    }

    ui_win_t* w = ui_open("Minecraft 26.3 — overMC", 520, 340, 0, 0);
    if (!w) return 1;
    ui_redraw_all(w);

    while (ui_begin(w, 200)) {
        const int W = ui_width(w), H = ui_height(w);
        if (ui_key_pressed(w, WP_KEY_ENTER) && !s_launched) launch_game();

        ui_fill(w, 0, 0, W, H, 0x161B22);

        // Шапка с пиксельным блоком травы Minecraft
        ui_fill(w, 0, 0, W, 76, 0x1F2933);
        ui_hline(w, 0, 75, W, 0x30363D);
        ui_fill(w, 20, 20, 36, 36, 0x6B4C35);
        ui_fill(w, 20, 20, 36, 12, 0x5EA832);
        ui_fill(w, 24, 32, 6, 4, 0x5EA832);
        ui_fill(w, 38, 32, 8, 5, 0x5EA832);
        ui_fill(w, 26, 42, 6, 6, 0x553B28);
        ui_fill(w, 42, 40, 8, 6, 0x7A593E);

        ui_text(w, 72, 20, "MINECRAFT 26.3  (overMC)", 0xFFFFFF);
        ui_text(w, 72, 42, "OpenJDK 27 + LWJGL 3.4.3 + SDL3 Wayland + Mesa GL 4.6", 0x8B949E);

        // Игрок
        ui_text(w, 24, 96, "Игрок:", 0xC9D1D9);
        ui_fill(w, 140, 90, 356, 30, 0x0D1117);
        ui_hline(w, 140, 90, 356, 0x30363D);
        ui_hline(w, 140, 119, 356, 0x30363D);
        ui_text(w, 150, 97, s_nick, 0xFFFFFF);

        // Выбор памяти
        ui_text(w, 24, 142, "Память JVM:", 0xC9D1D9);
        for (int i = 0; i < 3; i++) {
            int bx = 140 + i * 122;
            if (i == s_ram_idx) ui_fill(w, bx - 2, 134, 112, 34, 0x2EA043);
            if (ui_button(w, bx, 136, 108, 30, RAM_LBL[i])) s_ram_idx = i;
        }

        // Выбор режима
        ui_text(w, 24, 188, "Режим входа:", 0xC9D1D9);
        if (s_offline) ui_fill(w, 138, 180, 174, 34, 0x2EA043);
        if (ui_button(w, 140, 182, 170, 30, "Офлайн (быстро)")) s_offline = 1;
        if (!s_offline) ui_fill(w, 324, 180, 174, 34, 0x2EA043);
        if (ui_button(w, 326, 182, 170, 30, "Онлайн (Mojang)")) s_offline = 0;

        // Главная зелёная кнопка ИГРАТЬ
        ui_fill(w, 24, 234, W - 48, 44, s_launched ? 0x30363D : 0x238636);
        if (ui_button(w, 26, 236, W - 52, 40, s_launched ? "ЗАПУСКАЕТСЯ..." : "ИГРАТЬ  —  MINECRAFT 26.3")) {
            if (!s_launched) launch_game();
        }

        // Статус снизу
        ui_text(w, 24, 296, s_status, 0x8B949E);
        ui_end(w);
    }
    ui_close(w);
    return 0;
}
