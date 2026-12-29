// =============================================================================
// overCraft — воксельная игра overOS на C++ и витрина движка ovengine.
//
// Процедурный мир чанками (world/), игрок с физикой и выживанием
// (game/player), мобы и выпавшие предметы (game/entity, модели .mdl в
// resources/models), инвентарь (game/inventory), рука от первого лица
// (game/hand), интерфейс (game/hud, game/icons), настройки (config.h),
// блоки, предметы и мобы (blocks.h, items.h, entities.h). Этот файл только
// связывает их: окно, ввод, шаг игры, кадр.
//
// Игра — папка /desprogs/overCraft: ovcraft.prg (этот код), ovengine.ll
// (движок, исходники в engine/) и resources/ с текстурами PNG. Всё тяжёлое —
// генерация чанков, сетки, растеризация — идёт на всех ядрах процессора:
// движок берёт себе рабочие ядра (ov_worker_start) и раздаёт им задачи.
// =============================================================================

#include "ovos.h"
#include "libui/ui.h"
#include "libui/libui_ll.h"
#include "cxxrt/cxxrt.h"
#include "engine/ovengine_ll.h"
#include "config.h"
#include "blocks.h"
#include "world/world.h"
#include "game/input.h"
#include "game/player.h"
#include "game/hud.h"
#include "game/entity.h"
#include "game/inventory.h"
#include "game/icons.h"
#include "game/shapes.h"
#include "game/hand.h"
#include "game/tools.h"
#include "game/furnace.h"
#include "game/save.h"
#include "game/mcexport.h"
#include "items.h"

using namespace ov;

// Окно с сообщением, если игра не может стартовать (нет движка, текстуры)
static int fail(ui_win_t* w, const char* what, const char* why) {
    while (w && ui_begin(w, UI_WAIT)) {
        ui_clear(w);
        ui_text(w, 20, 20, what, UI_DANGER);
        ui_text(w, 20, 44, why, UI_TEXT);
        ui_end(w);
    }
    return 1;
}

class FpsMeter {
public:
    void frame(uint64_t now_ms) {
        frames_++;
        if (start_ == 0) start_ = now_ms;
        if (now_ms - start_ >= 1000) {
            fps_ = (int)(frames_ * 1000 / (now_ms - start_));
            frames_ = 0;
            start_ = now_ms;
        }
    }
    int fps() const { return fps_; }
private:
    uint64_t start_ = 0, frames_ = 0;
    int fps_ = 0;
};

static World           g_world;
static Player          g_player;
static Input           g_input;
static const Input     g_no_input;          // пока открыт инвентарь или игрок мёртв: стоим
static Inventory       g_inv;
static InventoryScreen g_screen;
static Entities        g_ents;
static HandAnim        g_hand;
static Furnaces        g_furn;

// Куда смотрит перёд блока, поставленного игроком (печь), или с какой
// стороны клетки встанет дверь: к игроку. 0 -Z, 1 +X, 2 +Z, 3 -X
static int facing_to_player(const Vec3& fwd) {
    if (ov::fabs(fwd.x) > ov::fabs(fwd.z)) return fwd.x > 0 ? 3 : 1;
    return fwd.z > 0 ? 0 : 2;
}

// Факел: щёлкнули по верху блока — стоит на нём; по боку твёрдого блока —
// висит на этой стене (TORCH_WALL + сторона); снизу и на воздух — нельзя
static uint8_t torch_place(const RayHit& h) {
    const BlockInfo& wall = block_info(g_world.get(h.x, h.y, h.z));
    const bool solid_cube = wall.solid && wall.shape == SHAPE_CUBE && wall.opaque;
    if (h.py == h.y + 1 && h.px == h.x && h.pz == h.z)
        return block_info(g_world.get(h.px, h.py - 1, h.pz)).solid ? (uint8_t)TORCH : (uint8_t)AIR;
    if (h.py != h.y || !solid_cube) return AIR;
    if (h.x < h.px) return (uint8_t)(TORCH_WALL + 3);       // стена с -X
    if (h.x > h.px) return (uint8_t)(TORCH_WALL + 1);
    if (h.z < h.pz) return (uint8_t)(TORCH_WALL + 0);
    return (uint8_t)(TORCH_WALL + 2);
}

// ------------------------------------------------------------ сохранение
// ~/.overcraft/world.sav (game/save.h). Пишется дважды: сначала world.new,
// потом world.sav — оборвётся запись одного, второй цел. Читается первый,
// что разобрался целиком
static char g_save_dir[96], g_save_main[128], g_save_new[128];

static void save_paths() {
    ov_user_t u;
    const char* home = "/home";
    if (ov_getpwuid(ov_getuid(), &u) == 1 && u.home[0]) home = u.home;   // 1 — нашёлся
    Text t;
    t.add(home).add("/.overcraft");
    ov_strlcpy(g_save_dir, t.str(), sizeof(g_save_dir));
    Text a, b;
    a.add(g_save_dir).add("/world.sav");
    b.add(g_save_dir).add("/world.new");
    ov_strlcpy(g_save_main, a.str(), sizeof(g_save_main));
    ov_strlcpy(g_save_new, b.str(), sizeof(g_save_new));
}

static bool write_file(const char* path, const uint8_t* data, uint32_t n) {
    int fd = ov_open(path, OV_O_WRONLY | OV_O_CREAT);
    if (fd < 0) return false;
    int64_t w = ov_write(fd, data, n);                      // с нуля — файл заменяется целиком
    ov_close(fd);
    return w == (int64_t)n;
}

static bool save_world(float day_t) {
    const uint32_t cap = save::size_bound(g_world);
    uint8_t* buf = new uint8_t[cap];
    const uint32_t n = save::pack(buf, cap, g_world, g_player, g_inv, g_furn, day_t);
    bool ok = false;
    if (n) {
        ov_mkdir(g_save_dir);                               // уже есть — не страшно
        ok = write_file(g_save_new, buf, n);
        ok = write_file(g_save_main, buf, n) || ok;
    }
    delete[] buf;
    return ok;
}

static bool load_one(const char* path, float* day_t) {
    int fd = ov_open(path, OV_O_RDONLY);
    if (fd < 0) return false;
    int64_t size = ov_fsize(fd);
    bool ok = false;
    if (size > 16 && size < (64 << 20)) {
        uint8_t* buf = new uint8_t[(size_t)size];
        int64_t got = 0;
        while (got < size) {
            int64_t k = ov_read(fd, buf + got, (uint64_t)(size - got));
            if (k <= 0) break;
            got += k;
        }
        if (got == size) ok = save::unpack(buf, (uint32_t)size, g_world, g_player, g_inv, g_furn, day_t);
        delete[] buf;
    }
    ov_close(fd);
    return ok;
}

// Экспорт в Minecraft 1.12.2 (F9): ~/overcraft_export/overCraft — эту папку
// положить в .minecraft/saves/
static bool sink_write(void*, const char* path, const uint8_t* d, uint32_t n) { return write_file(path, d, n); }
static void sink_mkdir(void*, const char* path) { ov_mkdir(path); }
static mcexport::Result export_world(float day_t) {
    ov_user_t u;
    const char* home = "/home";
    if (ov_getpwuid(ov_getuid(), &u) == 1 && u.home[0]) home = u.home;
    Text base, dir;
    base.add(home).add("/overcraft_export");
    dir.add(base.str()).add("/overCraft");
    ov_mkdir(base.str());
    mcexport::Sink s = { sink_write, sink_mkdir, nullptr };
    return mcexport::run(s, dir.str(), "overCraft", g_world, g_player, g_inv, g_furn, day_t);
}

static bool load_world(float* day_t) { return load_one(g_save_main, day_t) || load_one(g_save_new, day_t); }

// Настройки (~/.overcraft/options.txt, как options.txt у Minecraft): строки
// «имя=значение». Пока одна — дальность прорисовки в чанках
static void options_path(char* out, int n) {
    Text t;
    t.add(g_save_dir).add("/options.txt");
    ov_strlcpy(out, t.str(), (size_t)n);
}
static int load_render_distance() {
    char path[160];
    options_path(path, sizeof path);
    int fd = ov_open(path, OV_O_RDONLY);
    if (fd < 0) return cfg::VIEW_RADIUS;
    char buf[256];
    int64_t n = ov_read(fd, buf, sizeof buf - 1);
    ov_close(fd);
    if (n <= 0) return cfg::VIEW_RADIUS;
    buf[n] = 0;
    const char* key = "render_distance=";
    for (int i = 0; buf[i]; i++) {
        int k = 0;
        while (key[k] && buf[i + k] == key[k]) k++;
        if (key[k]) continue;
        int v = 0;
        for (const char* p = buf + i + k; *p >= '0' && *p <= '9'; p++) v = v * 10 + (*p - '0');
        return v;
    }
    return cfg::VIEW_RADIUS;
}
static void save_render_distance(int r) {
    char path[160];
    options_path(path, sizeof path);
    Text t;
    t.add("render_distance=").num(r).add("\n");
    ov_mkdir(g_save_dir);
    const char* s = t.str();
    uint32_t n = 0;
    while (s[n]) n++;
    write_file(path, (const uint8_t*)s, n);
}

// Игрок в инвентаре (Entities::preview_player) — с надетой бронёй
static void player_preview(void*, ui_win_t* w, int x, int y, int ww, int hh, int mx, int my, int s) {
    uint16_t worn[4];
    for (int i = 0; i < 4; i++) worn[i] = g_inv.armor[i].empty() ? 0 : g_inv.armor[i].id;
    g_ents.preview_player(w, x, y, ww, hh, mx, my, s, worn);
}

static void drop_at(int x, int y, int z, uint16_t id, int n, uint16_t wear = 0) {
    Vec3 c((float)x + 0.5f, (float)y + 0.3f, (float)z + 0.5f);
    float a = (float)((x * 7 + z * 13 + y) & 63) * 0.1f;
    g_ents.drop(c, Vec3(ov::sin(a) * 1.2f, 3.0f, ov::cos(a) * 1.2f), id, n, 0.3f, wear);
}

// Убрать блок со всем, что к нему относится: вторая половина двери,
// содержимое печи, факел или дверь, стоявшие на нём. drops — что выпадет с
// самого блока (решают правила добычи)
static void remove_block(int x, int y, int z, bool drops) {
    uint8_t b = g_world.get(x, y, z);
    const BlockInfo& bi = block_info(b);
    if (is_door(b)) {                                       // дверь — обе половины, одна дверь
        int oy = door_upper(b) ? y - 1 : y + 1;
        if (is_door(g_world.get(x, oy, z))) g_world.set(x, oy, z, AIR);
    }
    if (is_furnace(b)) {
        Stack st[3];
        int n = g_furn.remove(x, y, z, st);
        for (int i = 0; i < n; i++) drop_at(x, y, z, st[i].id, st[i].count, st[i].wear);
    }
    g_world.set(x, y, z, AIR);
    if (drops && bi.drop) drop_at(x, y, z, bi.drop, bi.drop_count);
    // Без опоры: факел и дверь сверху падают предметом, факелы на этой стене — тоже
    uint8_t up = g_world.get(x, y + 1, z);
    if (up == TORCH || (is_door(up) && !door_upper(up))) remove_block(x, y + 1, z, !g_player.creative);
    static const int WALL[4][2] = { { 0, 1 }, { -1, 0 }, { 0, -1 }, { 1, 0 } };   // факел facing f — в этой клетке от стены
    for (int f = 0; f < 4; f++) {
        int tx = x + WALL[f][0], tz = z + WALL[f][1];
        if (g_world.get(tx, y, tz) == TORCH_WALL + f) remove_block(tx, y, tz, !g_player.creative);
    }
}

// Всё из инвентаря — на землю вокруг (смерть в выживании)
// Закрыть экран инвентаря/верстака: курсор и сетка — в инвентарь, не влезло — бросить
static bool g_regrab;                       // экран закрыт — снова захватить мышь
static void close_screen() {
    g_regrab = true;
    Stack out[InventoryScreen::MAX_OUT];
    int n = g_screen.hide(g_inv, out);
    for (int i = 0; i < n; i++) g_ents.throw_from(g_player, out[i].id, out[i].count, out[i].wear);
}

static void drop_everything() {
    for (int i = 0; i < Inventory::SIZE + 4; i++) {
        Stack& s = i < Inventory::SIZE ? g_inv.slots[i] : g_inv.armor[i - Inventory::SIZE];
        if (s.empty()) continue;
        float a = (float)i * 2.4f;
        g_ents.drop(g_player.pos + Vec3(0, 1.0f, 0), Vec3(ov::sin(a) * 2.5f, 3.0f, ov::cos(a) * 2.5f), s.id, s.count, 1.0f, s.wear);
        s.clear();
    }
}

int main() {
    libui_bind();
    ovcxx_init();
    ui_app_id("ovcraft");

    ui_win_t* w = ui_open("overCraft", 1024, 640, nullptr, WP_FLAG_RESIZABLE);
    if (!w) return 1;
    ui_redraw_all(w);                         // каждый кадр закрашивается целиком

    char dir[96];
    if (oe_game_dir(dir, sizeof(dir)) != 0) return fail(w, "Не нашлась папка игры", "ov_proc_exe не ответил");
    int rc = oe_bind(dir);
    if (rc < 0) {
        Text why;
        why.add(dir).add(rc == -1 ? "/ovengine.ll: нет файла" : rc == -3 ? "/ovengine.ll: не та версия движка"
                                                              : "/ovengine.ll: не все функции");
        return fail(w, "Не загрузился движок", why.str());
    }

    Renderer r(cfg::MAX_THREADS);
    if (!r.ok()) return fail(w, "Движок не создался", "не хватило памяти");
    bool gpu_on = true;                                         // F6: GPU, если есть, или процессор
    r.setGpu(gpu_on);
    // Текстуры по порядку: номер у движка = номер в blocks.h, затем предметы
    // (items.h), затем трещины; развёртки мобов грузит Entities
    const int total = TEX_COUNT + ITEM_COUNT + 10;
    for (int i = 0; i < total; i++) {
        char crack[40];
        const char* path;
        if (i < TEX_COUNT) path = TEXTURES[i];
        else if (i < TEX_COUNT + ITEM_COUNT) path = ITEM_TEXTURES[i - TEX_COUNT];
        else {
            Text t;
            t.add("resources/destroy/destroy_").num(i - TEX_COUNT - ITEM_COUNT).add(".png");
            ov_strlcpy(crack, t.str(), sizeof(crack));
            path = crack;
        }
        int t = r.loadTexture(path);
        if (t != i) {
            Text why;
            why.add(path).add(": ").add(t < 0 ? Renderer::errorText(t) : "не тот номер");
            return fail(w, "Не загрузилась текстура", why.str());
        }
    }
    const int crack_tex0 = TEX_COUNT + ITEM_COUNT;
    if (!shapes::init(r, crack_tex0)) return fail(w, "Не построились предметы", "нет картинки предмета");
    if (!g_ents.init(r)) {
        Text why;
        why.add(g_ents.error()).add(": не загрузилось (модель или развёртка)");
        return fail(w, "Не загрузились мобы", why.str());
    }
    icons::init(&r);
    g_screen.set_preview(player_preview, nullptr);
    if (!g_world.init(&r)) return fail(w, "Мир не создался", "не хватило памяти");

    // Сохранённый мир — правки до первой генерации, игрок на своём месте
    save_paths();
    g_world.set_radius(load_render_distance());
    int menu_radius = g_world.radius();       // ползунок меню игры
    float day_t = 0.02f;                      // время суток 0..1: 0 — рассвет, 0.25 — полдень, 0.75 — полночь
    g_player.set_creative(cfg::START_CREATIVE);
    const bool loaded = load_world(&day_t);
    // Мир строится вокруг точки появления, пока под ногами не будет земли
    if (!loaded) g_player.spawn(g_world, 8, 8);
    while (!g_world.ready_at(g_player.pos)) {
        if (!ui_begin(w, 0)) { ui_close(w); return 0; }
        g_world.update(g_player.pos);
        hud::loading(w, g_world.progress_percent(g_player.pos));
        ui_end(w);
    }
    if (!loaded) {
        g_player.spawn(g_world, 8, 8);        // высоту — уже по готовому миру
        if (g_player.creative) g_inv.fill_creative();
    }
    float autosave_t = 0.0f;

    FpsMeter meter;
    uint64_t prev = ov_ms();
    const uint64_t tsc_ms = ov_tsc_per_ms();
    float frame_ms = 0.0f, break_timer = 0.0f, wall_ms = 0.0f;
    bool debug = false, was_grabbed = false, was_dead = false;
    int res = cfg::RES_MAX;                   // разрешение мира, % от окна
    float avg_ms = 0.0f;
    float fov_k = 1.0f;                       // множитель FOV (бег), сглажен
    int view = 0;                             // 0 — глаза, 1 — сзади, 2 — спереди (F5)
    float breaking = 0.0f;                    // 0..1 — сколько сломан блок под прицелом
    float mine_delay = 0.0f;                  // пауза после сломанного блока (Minecraft: 5 тиков)
    int bx = 0, by = -1000, bz = 0;           // какой именно
    float eat_t = 0.0f, name_time = 0.0f, msg_time = 0.0f;
    const char* msg = nullptr;
    uint16_t last_held = 0;
    int table_x = 0, table_y = -1000, table_z = 0;   // верстак или печь, у которых открыт экран
    if (loaded) { msg = "Мир загружен"; msg_time = 2.0f; }
    int start_pigs = loaded ? 0 : cfg::START_PIGS;         // свиньи у точки появления — по мере загрузки чанков
    float start_pigs_t = 10.0f;

    while (ui_begin(w, 0)) {
        uint64_t now = ov_ms();
        float dt = (float)(now - prev) / 1000.0f;
        if (dt > 0.1f) dt = 0.1f;
        prev = now;
        uint64_t t0 = ov_rdtsc();
        int W = ui_width(w), H = ui_height(w);

        // --- ввод
        g_input.frame(w);
        bool grabbed = ui_grabbed(w);
        if (was_grabbed && !grabbed) g_input.release_all();      // мышь отняли (Meta, другое окно)
        was_grabbed = grabbed;
        // Мышь отпущена — меню игры (Esc); после смерти щелчок просто возвращает в окно
        const bool menu = !grabbed && !g_screen.open && !g_player.dead;
        if (!grabbed && !g_screen.open && g_player.dead && ui_mouse_clicked(w)) ui_grab(w, 1);
        Stack thrown;                                            // что выбросить в мир в этом кадре
        // Экран инвентаря — с курсором рабочего стола, как в Minecraft: мышь
        // отпущена, положение и кнопки приходят от композитора
        if ((grabbed || g_screen.open) && g_input.pressed(key::ESC)) {
            if (g_screen.open) close_screen();
            else ui_grab(w, 0);
        } else if (menu && g_input.pressed(key::ESC)) {
            g_regrab = true;                                      // Esc в меню — обратно в игру
        }
        if ((grabbed || g_screen.open) && g_input.pressed(key::E) && !g_player.dead && !g_player.spectator) {
            if (g_screen.open) close_screen();
            else { g_screen.show(W, H); ui_grab(w, 0); }
        }
        // Верстак и печь закрываются сами, если отошли или их сломали (как в оригинале)
        if (g_screen.open && g_screen.mode != InventoryScreen::INVENTORY) {
            Vec3 d = Vec3((float)table_x + 0.5f, (float)table_y + 0.5f, (float)table_z + 0.5f) - g_player.eye();
            uint8_t b = g_world.get(table_x, table_y, table_z);
            bool gone = g_screen.mode == InventoryScreen::TABLE ? b != CRAFTING_TABLE : !is_furnace(b);
            if (gone || ov::length(d) > cfg::REACH + 2.0f) close_screen();
        }
        if (g_input.pressed(key::F3)) debug = !debug;
        if (g_input.pressed(key::F5)) view = (view + 1) % 3;
        if (g_input.pressed(key::F6)) {                         // GPU (Intel HD) или процессор
            gpu_on = !gpu_on;
            int got = r.setGpu(gpu_on);
            msg = got ? "Рисует: GPU (Intel HD)" : gpu_on ? "GPU нет — рисует процессор" : "Рисует: процессор";
            msg_time = 2.0f;
        }
        if (g_input.pressed(key::F9) && !g_screen.open) {
            // Сначала своё сохранение, потом — копия для Minecraft
            save_world(day_t);
            mcexport::Result er = export_world(day_t);
            static char em[160];
            Text t;
            if (er.ok) t.add("Для Minecraft 1.12.2: ~/overcraft_export/overCraft (").num(er.chunks).add(" чанков)");
            else t.add("Не удалось записать мир для Minecraft");
            ov_strlcpy(em, t.str(), sizeof(em));
            msg = em;
            msg_time = 5.0f;
        }
        if (g_input.pressed(key::F4)) {
            // Выживание -> творческий -> наблюдатель -> выживание
            if (g_player.spectator) { g_player.set_spectator(false); g_player.set_creative(false); msg = "Режим игры: выживание"; }
            else if (g_player.creative) { g_player.set_spectator(true); msg = "Режим игры: наблюдатель"; }
            else { g_player.set_creative(true); msg = "Режим игры: творческий"; }
            msg_time = 2.0f;
        }
        const bool playing = grabbed && !g_screen.open && !g_player.dead;
        const bool acting = playing && !g_player.spectator;   // наблюдатель ни с чем не взаимодействует
        if (acting) {
            for (int k = 0; k < 9; k++) if (g_input.pressed(key::N1 + k)) g_inv.selected = k;
            if (g_input.scroll()) g_inv.selected = ((g_inv.selected + g_input.scroll()) % 9 + 9) % 9;
            // Q — выбросить один, Ctrl+Q — всю стопку
            if (g_input.pressed(key::Q) && !g_inv.held().empty()) {
                Stack& h = g_inv.held();
                int n = g_input.down(key::CTRL) ? h.count : 1;
                g_ents.throw_from(g_player, h.id, n, h.wear);
                if (!g_player.creative) g_inv.take_held(n);
            }
        }
        if (g_regrab) { g_regrab = false; if (!g_player.dead) ui_grab(w, 1); }
        if (g_screen.open) {
            if (ui_mouse_x(w) >= 0) g_screen.pointer(ui_mouse_x(w), ui_mouse_y(w));
            Stack out;
            g_screen.update(g_input, g_inv, g_player.creative, W, H, out);
            if (!out.empty()) thrown = out;
        }
        if (!thrown.empty()) g_ents.throw_from(g_player, thrown.id, thrown.count);

        // --- игра
        if (playing) g_player.look(g_input);
        g_player.armor = g_player.creative ? 0 : g_inv.armor_points();
        g_player.update(dt, playing ? g_input : g_no_input, g_world);
        if (g_player.dead && !was_dead) {
            if (g_screen.open) close_screen();
            if (!g_player.creative) drop_everything();
        }
        was_dead = g_player.dead;
        if (g_player.dead && grabbed && (g_input.clicked(0) || g_input.pressed(key::SPACE))) g_player.respawn(g_world);

        Vec3 eye = g_player.eye(), fwd = g_player.forward();
        RayHit hit = g_world.raycast(eye, fwd, cfg::REACH);
        float mob_dist = 0.0f;
        int mob = g_ents.raycast(eye, fwd, hit.hit ? ov::fmin(hit.dist, cfg::ATTACK_REACH) : cfg::ATTACK_REACH, &mob_dist);
        const Stack& held = g_inv.held();
        const ItemInfo* food = item_info(held.id);
        bool can_eat = food && food->food > 0 && (g_player.food < cfg::MAX_FOOD || g_player.creative);

        if (acting) {
            // ЛКМ: моба — ударить, блок — ломать (в выживании — со временем и трещинами)
            if (g_input.clicked(0)) g_hand.start_swing();
            if (mob >= 0 && g_input.clicked(0)) {
                // Урон — от того, что в руке (меч сильнее всего), и износ инструмента
                g_ents.attack(mob, tools::attack_damage(held.id), g_player.pos);
                g_player.add_exhaustion(0.1f);
                if (!g_player.creative && g_inv.wear_held(tools::wear_hit(held.id))) { msg = "Инструмент сломался"; msg_time = 2.0f; }
            } else if (hit.hit && g_input.button(0) && mob < 0) {
                uint8_t b = g_world.get(hit.x, hit.y, hit.z);
                const BlockInfo& bi = block_info(b);
                if (hit.x != bx || hit.y != by || hit.z != bz) { breaking = 0.0f; bx = hit.x; by = hit.y; bz = hit.z; }
                bool done = false;
                const float t_break = tools::break_time(b, held.id);   // по правилам Minecraft, с инструментом
                if (g_player.creative) {
                    break_timer -= dt;
                    if (g_input.clicked(0) || break_timer <= 0.0f) { done = true; break_timer = cfg::BREAK_CREATIVE; }
                } else if (mine_delay > 0.0f) {
                    mine_delay -= dt;                                  // следующий блок — после паузы
                } else if (t_break >= 0.0f) {
                    breaking += t_break > 0.0f ? dt / t_break : 1.0f;
                    g_hand.start_swing();
                    if (breaking >= 1.0f) done = true;
                }
                // Бедрок (твёрдость -1) ломается только в творческом, как в Minecraft
                if (done && (bi.hardness >= 0.0f || g_player.creative)) {
                    const uint16_t tool = held.id;
                    // Без нужного инструмента камень ничего не даёт (кирка!)
                    remove_block(hit.x, hit.y, hit.z, !g_player.creative && tools::harvests(b, tool));
                    if (!g_player.creative && bi.hardness > 0.0f && g_inv.wear_held(tools::wear_block(tool))) {
                        msg = "Инструмент сломался";
                        msg_time = 2.0f;
                    }
                    g_player.add_exhaustion(0.005f);
                    breaking = 0.0f;
                    by = -1000;
                    // Как в Minecraft: после блока 0.25 с пауза (мгновенные — земля
                    // лопатой — иначе «сбривались» бы десятками за секунду)
                    if (!g_player.creative) mine_delay = cfg::MINE_DELAY;
                }
            }
            if (!g_input.button(0)) { breaking = 0.0f; break_timer = 0.0f; by = -1000; mine_delay = 0.0f; }

            // ПКМ: верстак и печь — открыть, дверь — открыть/закрыть (с Shift —
            // поставить блок рядом, как в оригинале); еда — держать; блок — поставить
            const uint8_t tb = hit.hit ? g_world.get(hit.x, hit.y, hit.z) : (uint8_t)AIR;
            const bool use = g_input.clicked(1) && hit.hit && !g_input.down(key::SHIFT);
            if (use && (tb == CRAFTING_TABLE || is_furnace(tb))) {
                eat_t = 0.0f;
                table_x = hit.x; table_y = hit.y; table_z = hit.z;
                if (tb == CRAFTING_TABLE) g_screen.show(W, H, InventoryScreen::TABLE);
                else if (Furnace* f = g_furn.open(hit.x, hit.y, hit.z)) {
                    g_screen.show(W, H, InventoryScreen::FURNACE);
                    g_screen.set_furnace(f);
                }
                if (g_screen.open) ui_grab(w, 0);
            } else if (use && is_door(tb)) {
                eat_t = 0.0f;
                int ly = door_upper(tb) ? hit.y - 1 : hit.y;     // нижняя половина
                uint8_t lo = g_world.get(hit.x, ly, hit.z);
                if (is_door(lo)) {
                    bool open = !door_open(lo);
                    g_world.set(hit.x, ly, hit.z, door_id(door_side(lo), open, false));
                    if (is_door(g_world.get(hit.x, ly + 1, hit.z))) g_world.set(hit.x, ly + 1, hit.z, door_id(door_side(lo), open, true));
                }
                g_hand.start_swing();
            } else if (g_input.clicked(1) && hit.hit && held.id == DOOR_ITEM && !held.empty()) {
                // Дверь: две клетки, нижняя на твёрдом блоке, пластина — к игроку
                eat_t = 0.0f;
                int x = hit.px, y = hit.py, z = hit.pz;
                if (g_world.get(x, y, z) == AIR && g_world.get(x, y + 1, z) == AIR &&
                    block_info(g_world.get(x, y - 1, z)).solid && !is_door(g_world.get(x, y - 1, z)) &&
                    !g_player.intersects_block(x, y, z) && !g_player.intersects_block(x, y + 1, z)) {
                    int side = facing_to_player(fwd);
                    g_world.set(x, y, z, door_id(side, false, false));
                    g_world.set(x, y + 1, z, door_id(side, false, true));
                    if (!g_player.creative) g_inv.take_held(1);
                    g_hand.start_swing();
                }
            } else if (g_input.clicked(1) && item_armor_slot(held.id) && !held.empty()) {
                // Броня в руке: ПКМ — надеть (надетое такое же — меняются местами)
                eat_t = 0.0f;
                Stack& hs = g_inv.held();
                Stack& a = g_inv.armor[item_armor_slot(hs.id) - 1];
                Stack t = a; a = hs; hs = t;
                g_hand.start_swing();
            } else if (g_input.clicked(1) && hit.hit && (held.id == PIG_EGG || held.id == ZOMBIE_EGG || held.id == COW_EGG) && !held.empty()) {
                // Яйцо призыва: моб встаёт в клетку перед гранью, по которой щёлкнули
                eat_t = 0.0f;
                int x = hit.px, y = hit.py, z = hit.pz;
                if (!block_info(g_world.get(x, y, z)).solid &&
                    g_ents.spawn(held.id == PIG_EGG ? ENT_PIG : held.id == COW_EGG ? ENT_COW : ENT_ZOMBIE, Vec3((float)x + 0.5f, (float)y + 0.01f, (float)z + 0.5f)) >= 0) {
                    if (!g_player.creative) g_inv.take_held(1);
                    g_hand.start_swing();
                }
            } else if (can_eat && g_input.button(1)) {
                eat_t += dt;
                if (eat_t >= cfg::EAT_TIME) {
                    g_player.eat(food->food, food->saturation);
                    if (!g_player.creative) g_inv.take_held(1);
                    eat_t = 0.0f;
                }
            } else {
                // Предел постройки, как в Minecraft: блоки — только на 0..255
                if (g_input.clicked(1) && hit.hit && !held.empty() && item_is_block(held.id) &&
                    (hit.py >= cfg::WORLD_H || hit.py < 0)) {
                    msg = hit.py < 0 ? "Ниже бедрока строить нельзя" : "Предел высоты постройки — 256 блоков";
                    msg_time = 2.0f;
                }
                eat_t = 0.0f;
                const bool solid_new = item_is_block(held.id) && block_info((uint8_t)held.id).solid;
                if (g_input.clicked(1) && hit.hit && item_is_block(held.id) && !held.empty() &&
                    block_info((uint8_t)held.id).placeable && !(solid_new && g_player.intersects_block(hit.px, hit.py, hit.pz)) &&
                    (g_world.get(hit.px, hit.py, hit.pz) == AIR || is_water(g_world.get(hit.px, hit.py, hit.pz))) &&
                    (held.id != TORCH || torch_place(hit) != AIR)) {
                    uint8_t place = (uint8_t)held.id;
                    if (place == TORCH) place = torch_place(hit);
                    if (place == FURNACE) place = (uint8_t)(FURNACE + facing_to_player(fwd));   // лицом к игроку
                    g_world.set(hit.px, hit.py, hit.pz, place);
                    if (!g_player.creative) g_inv.take_held(1);
                    g_hand.start_swing();
                }
            }
            // СКМ: взять блок — выбрать в панели, а в творческом и положить в руку
            if (g_input.clicked(2) && hit.hit) {
                uint8_t b = g_world.get(hit.x, hit.y, hit.z);
                bool found = false;
                for (int k = 0; k < 9; k++)
                    if (g_inv.slots[k].id == b && !g_inv.slots[k].empty()) { g_inv.selected = k; found = true; break; }
                if (!found && g_player.creative && block_info(b).placeable) { g_inv.held().id = b; g_inv.held().count = 1; }
            }
        } else {
            breaking = 0.0f;
            eat_t = 0.0f;
        }

        uint16_t held_id = g_inv.held().empty() ? 0 : g_inv.held().id;
        if (held_id != last_held) { name_time = 2.0f; last_held = held_id; }
        if (name_time > 0.0f) name_time -= dt;
        if (msg_time > 0.0f) msg_time -= dt; else msg = nullptr;
        g_hand.update(dt, held_id);
        g_hand.eat = eat_t / cfg::EAT_TIME;

        // Сутки: сила света неба — по высоте солнца, ночью остаётся NIGHT_LIGHT
        // Автосохранение, как в Minecraft — раз в несколько минут (кадр на нём дольше)
        autosave_t += dt;
        if (autosave_t >= cfg::AUTOSAVE_SECONDS) {
            autosave_t = 0.0f;
            if (!save_world(day_t)) { msg = "Не удалось сохранить мир"; msg_time = 3.0f; }
        }
        day_t += dt / cfg::DAY_SECONDS;
        if (day_t >= 1.0f) day_t -= 1.0f;
        const float sun = ov::sin(day_t * 2.0f * ov::PI);
        float dk = sun * 2.5f + 0.35f;
        dk = dk < 0.0f ? 0.0f : (dk > 1.0f ? 1.0f : dk);
        dk = dk * dk * (3.0f - 2.0f * dk);
        const float daylight = cfg::NIGHT_LIGHT + (1.0f - cfg::NIGHT_LIGHT) * dk;
        g_ents.daylight = daylight;
        g_furn.update(dt, g_world);
        g_ents.update(dt, g_world, g_player, g_inv);
        if (g_player.armor_wear) {                          // удары мобов износили броню
            if (g_inv.wear_armor(g_player.armor_wear)) { msg = "Броня сломалась"; msg_time = 2.0f; }
            g_player.armor_wear = 0;
        }
        if (start_pigs > 0 && start_pigs_t > 0.0f) {
            start_pigs_t -= dt;
            start_pigs -= g_ents.spawn_near(g_world, g_player.pos, 6.0f, 14.0f, start_pigs);
        }
        g_world.tick(dt);                                   // вода течёт, песок теряет опору
        {
            int fl[64][3];
            int n = g_world.take_falls(fl, 64);
            for (int i = 0; i < n; i++) g_ents.spawn_falling(g_world, fl[i][0], fl[i][1], fl[i][2], SAND);
        }
        g_world.update(g_player.pos);

        // --- кадр
        r.setTarget(ui_pixels(w), W, H, res);
        // Бег — FOV шире, плавно, как эффект скорости в оригинале
        float want_k = (g_player.sprinting ? cfg::FOV_SPRINT : 1.0f) * (g_player.flying ? cfg::FOV_FLY : 1.0f);
        fov_k += (want_k - fov_k) * (dt * 10.0f > 1.0f ? 1.0f : dt * 10.0f);
        Camera cam;
        float aspect = (float)W / (float)H;
        cam.proj = Mat4::perspective(radians(cfg::FOV_DEG * fov_k), aspect, cfg::NEAR_Z, 400.0f);
        cam.overlay_proj = Mat4::perspective(radians(cfg::HAND_FOV_DEG), aspect, 0.05f, 10.0f);
        // Камера: глаза, сзади или спереди (не сквозь стену)
        Vec3 cam_pos = eye, look_at = eye + fwd;
        if (view != 0) {
            Vec3 dir = view == 1 ? -fwd : fwd;
            RayHit back = g_world.raycast(eye, dir, cfg::THIRD_PERSON_DIST);
            float d = back.hit ? ov::fmax(back.dist - 0.25f, 0.3f) : cfg::THIRD_PERSON_DIST;
            cam_pos = eye + dir * d;
            look_at = eye;
        }
        // Удар — камера на миг наклоняется вбок
        Vec3 up(0, 1, 0);
        if (g_player.hurt_time > 0.0f) {
            float roll = ov::sin(g_player.hurt_time / 0.5f * ov::PI) * 0.18f;
            Vec3 right = normalize(cross(look_at - cam_pos, up));
            up = up * ov::cos(roll) + right * ov::sin(roll);
        }
        if (g_player.dead) cam_pos.y -= 1.2f;                    // лежим
        cam.view = Mat4::lookAt(cam_pos, look_at, up);
        cam.light.ambient = 1.0f;             // свет уже в вершинах (стороны и углы)
        // Небо темнеет к ночи, на закате и рассвете низ неба — оранжевый
        auto mix = [](uint32_t a, uint32_t b, float k) {
            uint32_t o = 0;
            for (int sh = 0; sh < 24; sh += 8) {
                float ca = (float)((a >> sh) & 255), cb = (float)((b >> sh) & 255);
                o |= (uint32_t)(ca + (cb - ca) * k + 0.5f) << sh;
            }
            return o;
        };
        cam.sky_top = mix(cfg::SKY_TOP_NIGHT, cfg::SKY_TOP, dk);
        cam.sky_bottom = mix(cfg::SKY_BOTTOM_NIGHT, cfg::SKY_BOTTOM, dk);
        float dusk = 1.0f - ov::fabs(sun) * 4.0f;
        if (dusk > 0.0f) cam.sky_bottom = mix(cam.sky_bottom, cfg::SKY_DUSK, dusk * 0.6f);
        cam.daylight = daylight;
        cam.fog_start = cfg::fog_start(g_world.radius());
        cam.fog_end = cfg::fog_end(g_world.radius());
        Mat4 vp = cam.proj * cam.view;
        r.begin(cam);
        g_world.draw(r, vp, cam_pos);
        g_ents.draw(r, cam_pos, g_world);
        const float me_light = g_world.brightness(g_player.eye(), daylight);
        if (view != 0 && !g_player.dead && !g_player.spectator) {
            uint16_t worn[4];
            for (int k = 0; k < 4; k++) worn[k] = g_inv.armor[k].empty() ? 0 : g_inv.armor[k].id;
            g_ents.draw_player(r, g_player, held_id, g_hand.swing_value(), me_light, worn);
        }
        if (breaking > 0.0f && by > -1000)
            r.draw(shapes::crack((int)(breaking * 10.0f)), Mat4::translate(Vec3((float)bx + 0.5f, (float)by + 0.5f, (float)bz + 0.5f)));
        if (view == 0 && !g_player.dead && !g_player.spectator) hand::draw(r, g_ents.model(ENT_PLAYER), g_player, g_hand, me_light);
        // Рамке блока нужен z-буфер кадра — движку сказать, где (на GPU он
        // забирает из видеокарты только этот кусок)
        const bool outline_on = hit.hit && mob < 0 && !g_player.dead && !g_player.spectator;
        float obox[6];
        if (outline_on) {
            block_shape_box(g_world.get(hit.x, hit.y, hit.z), obox);
            int oa[4];
            if (hud::outline_area(ui_width(w), ui_height(w), vp, hit.x, hit.y, hit.z, obox, oa)) r.depthArea(oa[0], oa[1], oa[2], oa[3]);
        }
        r.end();
        if (outline_on) hud::outline(w, r, vp, cam_pos, hit.x, hit.y, hit.z, obox);

        meter.frame(now);
        if (tsc_ms) frame_ms = (float)(ov_rdtsc() - t0) / (float)tsc_ms;
        // Не успеваем — мир рисуется чуть мельче; есть запас — обратно. Время
        // сглажено, чтобы разовый всплеск (новые чанки) не дёргал картинку.
        avg_ms = avg_ms <= 0.0f ? frame_ms : avg_ms * 0.9f + frame_ms * 0.1f;
        if (cfg::DYNAMIC_RES) {
            // На GPU порог роста выше: регулятор частоты в ядре нарочно держит
            // видеокарту занятой на ~55 % (кадр ~10 мс), и с порогом 0.72 от
            // бюджета разрешение, упавшее раз (на процессоре или при загрузке),
            // так и оставалось 55–58 % при видеокарте на 800 МГц из 1000. Вырастет
            // кадр — регулятор поднимет частоту; не хватит и максимума — снова вниз
            const float grow = r.stats().simd == 3 ? 0.9f : 0.72f;
            if (avg_ms > cfg::FRAME_BUDGET && res > cfg::RES_MIN) res -= 1;
            else if (avg_ms < cfg::FRAME_BUDGET * grow && res < cfg::RES_MAX) res += 1;
        }
        HudInfo h;
        h.fps = meter.fps();
        h.frame_ms = frame_ms;
        // Интервал кадров (сглажен): от него — доля занятости видеокарты в F3
        wall_ms = wall_ms <= 0.0f ? dt * 1000.0f : wall_ms * 0.9f + dt * 100.0f;
        h.wall_ms = wall_ms;
        h.res = res;
        Renderer::memory(&h.eng_used, &h.eng_total, &h.eng_free);
        h.game_used = ov_heap_used();
        h.st = r.stats();
        h.chunks = g_world.chunks_loaded();
        h.sections = g_world.sections_drawn();
        h.pos = g_player.pos;
        h.yaw = g_player.yaw;
        h.flying = g_player.flying;
        h.in_water = g_player.head_in_water;
        h.grabbed = grabbed || g_screen.open || menu;  // экран инвентаря отпускает мышь сам; у меню своя подсказка
        h.debug = debug;
        h.player = &g_player;
        h.inv = &g_inv;
        h.name_time = name_time;
        h.message = msg;
        h.target = hit.hit ? block_info(g_world.get(hit.x, hit.y, hit.z)).name : nullptr;
        h.progress = -1;
        hud::draw(w, r, h);
        if (g_screen.open) g_screen.draw(w, g_inv, g_player.creative);
        if (g_player.dead) hud::death(w);
        if (menu) {
            const int act = hud::pause_menu(w, &menu_radius);
            if (act == hud::PAUSE_RESUME) g_regrab = true;
            if (act == hud::PAUSE_RADIUS && menu_radius != g_world.radius()) {
                g_world.set_radius(menu_radius);                 // лишнее выбросит, недостающее построит update
                save_render_distance(g_world.radius());
            }
        } else {
            menu_radius = g_world.radius();
        }
        ui_end(w);
    }

    if (g_screen.open) close_screen();                   // сетка и курсор — обратно в инвентарь
    save_world(day_t);
    ui_close(w);
    return 0;
}
