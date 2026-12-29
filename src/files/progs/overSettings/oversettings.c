// =============================================================================
// overSettings — параметры системы overOS.
//
// Разделы слева, содержимое справа — как в «Системных параметрах» Plasma:
//   «О системе»     — ядро, версия, пользователь, процессы и занятая память;
//   «Дата и время»  — текущее время и часовой пояс из таблицы ядра;
//   «Язык и ввод»   — язык системы и вторая раскладка клавиатуры;
//   «Экран»         — разрешение: что выбрал загрузчик, что умеет монитор,
//                     выбор пишется в /sys/display.cfg и действует со следующей загрузки;
//   «Пользователи»  — учётные записи из /etc/passwd и кто из них администратор.
//
// Системные настройки (пояс, язык, раскладка) пишет только root — это проверяет
// ядро (сисколл 96). Поэтому у окна есть «Разблокировать»: программа просит
// пароль и поднимает себе права через sys_sudo, ровно как это делает проводник.
// =============================================================================

#include "common/ovos.h"
#include "libui/ui.h"
#include "libui/libui_ll.h"

#define PAGE_ABOUT 0
#define PAGE_TIME  1
#define PAGE_LANG  2
#define PAGE_MOUSE 3
#define PAGE_SCREEN 4
#define PAGE_USERS 5
#define PAGE_COUNT 6

static const uint16_t icon_settings[16] = {
    0x0180, 0x0180, 0x0DB0, 0x1FF8, 0x3FFC, 0x3E7C, 0x7C3E, 0x783C,
    0x783C, 0x7C3E, 0x3E7C, 0x3FFC, 0x1FF8, 0x0DB0, 0x0180, 0x0180
};

static int  s_page;
static int  s_tz_sel, s_tz_scroll, s_tz_count;
static int  s_user_sel, s_user_scroll;
static char s_msg[96];
static uint64_t s_msg_until;
static int  s_ask_pass;
static int  s_mouse_speed = 100;
static int  s_mouse_accel = 1;
static char s_pass[64];

static ov_sys_settings_t s_sys;
static ov_kernel_info_t  s_kern;

#define TZ_MAX 64
static ov_tz_t s_tz[TZ_MAX];
static const char* s_tz_names[TZ_MAX];

#define USERS_MAX 32
static ov_user_t s_users[USERS_MAX];
static int       s_nusers;
static const char* s_user_names[USERS_MAX];
static char      s_user_rows[USERS_MAX][64];

static void msg(const char* t) {
    int i = 0;
    while (t[i] && i < (int)sizeof(s_msg) - 1) { s_msg[i] = t[i]; i++; }
    s_msg[i] = '\0';
    s_msg_until = ov_ms() + 5000;
}

static void append(char* d, int* p, const char* s, int cap) {
    while (*s && *p < cap - 1) d[(*p)++] = *s++;
    d[*p] = '\0';
}

static void append_int(char* d, int* p, int v, int cap) {
    char num[16];
    ui_itoa(v, num);
    append(d, p, num, cap);
}

static void load_tz(void) {
    s_tz_count = ov_tz_info(0, &s_tz[0]);
    if (s_tz_count > TZ_MAX) s_tz_count = TZ_MAX;
    for (int i = 0; i < s_tz_count; i++) {
        ov_tz_info(i, &s_tz[i]);
        s_tz_names[i] = s_tz[i].city[0] ? s_tz[i].city : s_tz[i].name;
    }
}

static void load_users(void) {
    s_nusers = 0;
    // root плюс обычные пользователи (uid с 1000, как в Linux)
    int ids[USERS_MAX];
    int n = 0;
    ids[n++] = 0;
    for (int uid = 1000; uid < 1000 + USERS_MAX - 1 && n < USERS_MAX; uid++) ids[n++] = uid;
    for (int i = 0; i < n && s_nusers < USERS_MAX; i++) {
        ov_user_t u;
        if (ov_getpwuid(ids[i], &u) <= 0 || !u.name[0]) continue;
        s_users[s_nusers] = u;
        int p = 0;
        s_user_rows[s_nusers][0] = '\0';
        append(s_user_rows[s_nusers], &p, u.name, 64);
        append(s_user_rows[s_nusers], &p, "  (uid ", 64);
        append_int(s_user_rows[s_nusers], &p, u.uid, 64);
        append(s_user_rows[s_nusers], &p, ")", 64);
        if (ov_is_admin(u.uid)) append(s_user_rows[s_nusers], &p, "  — администратор", 64);
        s_user_names[s_nusers] = s_user_rows[s_nusers];
        s_nusers++;
    }
}

static int am_root(void) { return ov_getuid() == 0; }

// ------------------------------------------------------------------ экран
static ov_hw_video_t s_vid;
static int  s_vid_ok;
static int  s_vid_sel, s_vid_scroll, s_vid_n;
static int  s_vid_saved;                         // 1 — записали, ждём перезагрузки
static int  s_vid_pending;                       // 1 — записать, как только дадут права
static char s_vid_rows[OV_VIDEO_MAX_MODES + 1][64];
static const char* s_vid_names[OV_VIDEO_MAX_MODES + 1];
static uint16_t s_vid_w[OV_VIDEO_MAX_MODES + 1], s_vid_h[OV_VIDEO_MAX_MODES + 1];
static char s_monitor[16];
static ov_display_info_t s_dinfo;                // кто умеет менять режим на лету
static int  s_live;                              // 1 — драйвер есть, режим меняется сразу
static int  s_confirm;                           // 1 — ждём «Оставить?»
static uint64_t s_confirm_until;
static uint16_t s_prev_w, s_prev_h;              // куда вернуться, если не подтвердят

static void add_mode_row(uint16_t mw, uint16_t mh) {
    if (mw < 640 || mh < 480) return;                // 320x200 и 640x400 — не для рабочего стола
    if (s_live && ((mw & 7) || (mh & 1))) return;    // такие драйвер не ставит
    for (int i = 1; i < s_vid_n; i++) if (s_vid_w[i] == mw && s_vid_h[i] == mh) return;
    if (s_vid_n >= OV_VIDEO_MAX_MODES + 1) return;
    s_vid_w[s_vid_n] = mw;
    s_vid_h[s_vid_n] = mh;
    s_vid_n++;
}

static void load_video(void) {
    s_vid_ok = ov_hwinfo(OV_HW_VIDEO, &s_vid, sizeof s_vid) > 0;
    s_live = ov_display_info(&s_dinfo) == 0 && s_dinfo.kind != 0;
    s_vid_n = 0;
    if (!s_vid_ok) return;
    // Имя монитора — дескриптор 0xFC в одном из четырёх блоков EDID
    if (s_vid.edid_ok)
        for (int d = 54; d <= 108; d += 18) {
            const uint8_t* b = s_vid.edid + d;
            if (b[0] || b[1] || b[3] != 0xFC) continue;
            int n = 0;
            for (int i = 5; i < 18 && b[i] != 0x0A && n < (int)sizeof s_monitor - 1; i++) s_monitor[n++] = (char)b[i];
            while (n > 0 && s_monitor[n - 1] == ' ') n--;
            s_monitor[n] = 0;
        }
    // Первый пункт — «как решит система», дальше режимы по убыванию площади.
    // С драйвером на лету годится любой размер не больше загрузочного, не
    // только то, что перечислил VBE (у ноутбука там четыре режима)
    s_vid_w[0] = s_vid_h[0] = 0;
    s_vid_n = 1;
    for (int i = 0; i < s_vid.count && i < OV_VIDEO_MAX_MODES; i++)
        if (!s_live || (s_vid.modes[i].w <= s_dinfo.max_w && s_vid.modes[i].h <= s_dinfo.max_h))
            add_mode_row(s_vid.modes[i].w, s_vid.modes[i].h);
    if (s_live) {
        static const uint16_t std[][2] = {
            { 1920, 1080 }, { 1680, 1050 }, { 1600, 900 }, { 1440, 900 }, { 1366, 768 }, { 1360, 768 },
            { 1280, 1024 }, { 1280, 800 }, { 1280, 720 }, { 1152, 864 }, { 1024, 768 }, { 800, 600 }, { 640, 480 }
        };
        for (unsigned i = 0; i < sizeof std / sizeof std[0]; i++)
            if (std[i][0] <= s_dinfo.max_w && std[i][1] <= s_dinfo.max_h) add_mode_row(std[i][0], std[i][1]);
        add_mode_row(s_dinfo.max_w, s_dinfo.max_h);
    }
    for (int i = 1; i < s_vid_n; i++)                // по убыванию площади
        for (int j = i + 1; j < s_vid_n; j++)
            if ((uint32_t)s_vid_w[j] * s_vid_h[j] > (uint32_t)s_vid_w[i] * s_vid_h[i]) {
                uint16_t t = s_vid_w[i]; s_vid_w[i] = s_vid_w[j]; s_vid_w[j] = t;
                t = s_vid_h[i]; s_vid_h[i] = s_vid_h[j]; s_vid_h[j] = t;
            }
    ov_strlcpy(s_vid_rows[0], "Автоматически (рекомендуется)", 64);
    for (int i = 1; i < s_vid_n; i++) {
        int p = 0;
        s_vid_rows[i][0] = 0;
        append_int(s_vid_rows[i], &p, s_vid_w[i], 64);
        append(s_vid_rows[i], &p, " x ", 64);
        append_int(s_vid_rows[i], &p, s_vid_h[i], 64);
        if (s_vid_w[i] == s_vid.edid_w && s_vid_h[i] == s_vid.edid_h) append(s_vid_rows[i], &p, "  — родное для монитора", 64);
    }
    for (int i = 0; i < s_vid_n; i++) s_vid_names[i] = s_vid_rows[i];
    s_vid_sel = 0;                               // выделен тот, что записан в display.cfg
    for (int i = 1; i < s_vid_n; i++)
        if (s_vid_w[i] == s_vid.cfg_w && s_vid_h[i] == s_vid.cfg_h) s_vid_sel = i;
}

// /sys/display.cfg читает загрузчик (src/boot/vbe_menu.c): "1600x900" или "auto"
static void save_video(void) {
    char t[32];
    int p = 0;
    t[0] = 0;
    if (s_vid_sel <= 0) append(t, &p, "auto", (int)sizeof t);
    else {
        append_int(t, &p, s_vid_w[s_vid_sel], (int)sizeof t);
        append(t, &p, "x", (int)sizeof t);
        append_int(t, &p, s_vid_h[s_vid_sel], (int)sizeof t);
    }
    append(t, &p, "\n", (int)sizeof t);
    // С драйвером — сразу, а запись в display.cfg только после «Оставить»
    if (s_live && !s_confirm) {
        uint16_t nw = s_vid_w[s_vid_sel], nh = s_vid_h[s_vid_sel];
        if (s_vid_sel <= 0) {                        // «авто» — родное или самое большое
            nw = s_vid.edid_w && s_vid.edid_w <= s_dinfo.max_w && s_vid.edid_h <= s_dinfo.max_h ? s_vid.edid_w : s_dinfo.max_w;
            nh = s_vid.edid_w && s_vid.edid_w <= s_dinfo.max_w && s_vid.edid_h <= s_dinfo.max_h ? s_vid.edid_h : s_dinfo.max_h;
        }
        ov_display_info(&s_dinfo);
        if (nw == s_dinfo.cur_w && nh == s_dinfo.cur_h) { s_confirm = 0; }
        else {
            int r = ov_display_set(nw, nh);
            if (r == -4) { s_ask_pass = 1; s_vid_pending = 1; msg("Нужны права администратора."); return; }
            if (r != 0) { msg(r == -2 ? "Этот размер видеокарта не поставит." : "Видеокарта не приняла режим."); return; }
            s_prev_w = s_dinfo.cur_w;
            s_prev_h = s_dinfo.cur_h;
            s_confirm = 1;
            s_confirm_until = ov_ms() + 15000;
            return;                                  // display.cfg — после подтверждения
        }
    }
    int fd = ov_open("/sys/display.cfg", OV_O_WRONLY | OV_O_CREAT);
    if (fd < 0) { s_ask_pass = 1; s_vid_pending = 1; msg("Нужны права администратора."); return; }
    int64_t n = ov_write(fd, t, (uint64_t)p);
    ov_close(fd);
    if (n != p) { msg("Не удалось записать /sys/display.cfg."); return; }
    if (s_live) { msg("Разрешение сохранено."); return; }
    s_vid_saved = 1;
    msg("Сохранено. Разрешение сменится после перезагрузки.");
}

// «Оставить это разрешение?» — как в Windows и Plasma: не ответили за 15 с
// (например, экран погас) — возвращаем прежний режим
static void confirm_video(int keep) {
    if (keep) {
        save_video();                                // s_confirm ещё 1 — пишет только файл
        s_confirm = 0;
    } else {
        s_confirm = 0;
        ov_display_set(s_prev_w, s_prev_h);
        msg("Возвращено прежнее разрешение.");
    }
    ov_display_info(&s_dinfo);
}

static void draw_screen(ui_win_t* w, int x, int y, int ww, int hh) {
    char row[128];
    int p = 0;
    ui_text(w, x, y, "Экран", UI_ACCENT);
    y += 28;
    if (!s_vid_ok) {
        ui_label_muted(w, x, y, "Загрузчик не оставил сведений о режимах (старый stage2).");
        return;
    }
    row[0] = 0;
    int changed = s_live && (s_dinfo.cur_w != s_vid.cur_w || s_dinfo.cur_h != s_vid.cur_h);
    append(row, &p, "Сейчас: ", (int)sizeof row);
    append_int(row, &p, s_live ? s_dinfo.cur_w : s_vid.cur_w, (int)sizeof row);
    append(row, &p, " x ", (int)sizeof row);
    append_int(row, &p, s_live ? s_dinfo.cur_h : s_vid.cur_h, (int)sizeof row);
    append(row, &p, changed ? "  (выбрано здесь)" :
                    s_vid.source == 1 ? "  (выбрано здесь)" :
                    s_vid.source == 2 ? "  (родное разрешение монитора)" :
                    s_vid.source == 4 ? "  (выбрано в меню загрузчика)" : "  (подобрано автоматически)", (int)sizeof row);
    ui_label(w, x, y, row);
    y += 24;
    p = 0; row[0] = 0;
    append(row, &p, "Монитор: ", (int)sizeof row);
    if (!s_vid.edid_ok) append(row, &p, "не сообщил о себе (нет EDID)", (int)sizeof row);
    else {
        append(row, &p, s_monitor[0] ? s_monitor : "без имени", (int)sizeof row);
        if (s_vid.edid_w) {
            append(row, &p, ", родное ", (int)sizeof row);
            append_int(row, &p, s_vid.edid_w, (int)sizeof row);
            append(row, &p, " x ", (int)sizeof row);
            append_int(row, &p, s_vid.edid_h, (int)sizeof row);
        }
    }
    ui_label_muted(w, x, y, row);
    y += 30;
    int list_h = hh - y - 130;
    if (list_h < 80) list_h = 80;
    ui_list(w, x, y, ww - 20, list_h, s_vid_names, s_vid_n, &s_vid_sel, &s_vid_scroll);
    y += list_h + 10;
    if (ui_button_accent(w, x, y, 180, 28, "Применить")) save_video();
    if (s_vid_saved && ui_button(w, x + 190, y, 180, 28, "Перезагрузить")) ov_reboot();
    y += 40;
    if (s_live) {
        char d[96];
        int p = 0;
        d[0] = 0;
        append(d, &p, s_dinfo.kind == 2 ? "Драйвер Intel: режим меняется сразу, панель " : "Драйвер Bochs/QEMU: режим меняется сразу, до ", (int)sizeof d);
        append_int(d, &p, s_dinfo.kind == 2 ? s_dinfo.panel_w : s_dinfo.max_w, (int)sizeof d);
        append(d, &p, " x ", (int)sizeof d);
        append_int(d, &p, s_dinfo.kind == 2 ? s_dinfo.panel_h : s_dinfo.max_h, (int)sizeof d);
        ui_label_muted(w, x, y, d);
        y += 20;
        ui_label_muted(w, x, y, s_dinfo.kind == 2 ? "меньшие режимы растягивает видеокарта, сохраняя пропорции."
                                                  : "больше загрузочного — со следующей загрузки.");
    } else {
        ui_label_muted(w, x, y, "Режим ставит загрузчик через VBE, поэтому новый действует");
        y += 20;
        ui_label_muted(w, x, y, "со следующей загрузки. Меню режимов — любая клавиша при старте.");
    }
}

// Применить системные настройки; при отказе предложить разблокировку
static void apply_system(void) {
    if (ov_set_system(s_sys.lang, s_sys.tz_index, s_sys.layout2) == 0) {
        msg("Сохранено.");
        ov_get_system(&s_sys);
    } else {
        s_ask_pass = 1;
        msg("Нужны права администратора.");
    }
}

static void draw_about(ui_win_t* w, int x, int y, int ww) {
    char row[128];
    int p;

    ui_text(w, x, y, "Система", UI_ACCENT);
    y += 26;

    p = 0; row[0] = '\0';
    append(row, &p, s_kern.name[0] ? s_kern.name : "overOS", (int)sizeof(row));
    append(row, &p, " ", (int)sizeof(row));
    append(row, &p, s_kern.version, (int)sizeof(row));
    append(row, &p, " (", (int)sizeof(row));
    append(row, &p, s_kern.arch, (int)sizeof(row));
    append(row, &p, ")", (int)sizeof(row));
    ui_label(w, x, y, row); y += 24;

    ov_user_t me;
    int uid = ov_getuid();
    p = 0; row[0] = '\0';
    append(row, &p, "Пользователь: ", (int)sizeof(row));
    if (ov_getpwuid(uid, &me) > 0 && me.name[0]) append(row, &p, me.name, (int)sizeof(row));
    else append(row, &p, uid == 0 ? "root" : "?", (int)sizeof(row));
    if (ov_is_admin(uid)) append(row, &p, " (администратор)", (int)sizeof(row));
    ui_label(w, x, y, row); y += 24;

    static ov_proc_t pr[128];
    int n = ov_ps(pr, 128);
    p = 0; row[0] = '\0';
    append(row, &p, "Процессов: ", (int)sizeof(row));
    append_int(row, &p, n, (int)sizeof(row));
    ui_label(w, x, y, row); y += 24;

    // Процессор: модель, ядра и НАСТОЯЩАЯ частота (ядро меряет её по APERF/MPERF)
    ov_cpuinfo_t ci;
    if (ov_cpuinfo(&ci) == 0) {
        ui_label(w, x, y, ci.brand); y += 22;
        p = 0; row[0] = '\0';
        append(row, &p, "Ядер: ", (int)sizeof(row));
        append_int(row, &p, ci.cores, (int)sizeof(row));
        append(row, &p, ", потоков: ", (int)sizeof(row));
        append_int(row, &p, ci.threads, (int)sizeof(row));
        append(row, &p, " (используется 1), ", (int)sizeof(row));
        // Текущая частота измеряется по APERF/MPERF; под гипервизором их нет,
        // и тогда показываем паспортную, а не ноль.
        append_int(row, &p, ci.cur_mhz ? ci.cur_mhz : ci.base_mhz, (int)sizeof(row));
        append(row, &p, " МГц", (int)sizeof(row));
        if (ci.max_mhz > 0) {
            append(row, &p, " из ", (int)sizeof(row));
            append_int(row, &p, ci.max_mhz, (int)sizeof(row));
        }
        ui_label(w, x, y, row); y += 22;
        p = 0; row[0] = '\0';
        append(row, &p, ci.turbo_on ? "Турбо включено, " : "Турбо выключено, ", (int)sizeof(row));
        append(row, &p, ci.governor == OV_CPU_GOV_HWP    ? "аппаратный регулятор на максимуме" :
                        ci.governor == OV_CPU_GOV_PSTATE ? "запрошен максимальный P-state" :
                                                           "частотой управляет прошивка", (int)sizeof(row));
        ui_label_muted(w, x, y, row); y += 26;
    }

    // Память берём у ядра, а не суммой по процессам: там своя учётная запись
    // (таблицы страниц, буферы TTY, образы библиотек), и сумма её не покрывает.
    ov_meminfo_t mi;
    if (ov_meminfo(&mi) == 0) {
        p = 0; row[0] = '\0';
        append(row, &p, "Оперативная память: ", (int)sizeof(row));
        append_int(row, &p, (int)(mi.used / (1024 * 1024)), (int)sizeof(row));
        append(row, &p, " МБ занято из ", (int)sizeof(row));
        append_int(row, &p, (int)(mi.total / (1024 * 1024)), (int)sizeof(row));
        append(row, &p, " МБ", (int)sizeof(row));
        ui_label(w, x, y, row); y += 24;
    }

    p = 0; row[0] = '\0';
    append(row, &p, "Система работает: ", (int)sizeof(row));
    append_int(row, &p, (int)(ov_ms() / 60000), (int)sizeof(row));
    append(row, &p, " мин", (int)sizeof(row));
    ui_label(w, x, y, row); y += 34;

    ui_label_muted(w, x, y, "Графическая оболочка overDesktop, оконный протокол overOS.");
    y += 22;
    ui_label_muted(w, x, y, "Звук и видео — /lib/ffmpeg.ll (FFmpeg, собранный под overOS).");
    (void)ww;
}

static void draw_time(ui_win_t* w, int x, int y, int ww, int hh) {
    char row[128];
    int p = 0;

    ui_text(w, x, y, "Дата и время", UI_ACCENT);
    y += 26;

    ov_rtc_t t;
    if (ov_rtc(&t) > 0) {
        row[0] = '\0';
        if (t.day < 10) append(row, &p, "0", (int)sizeof(row));
        append_int(row, &p, t.day, (int)sizeof(row));
        append(row, &p, ".", (int)sizeof(row));
        if (t.month < 10) append(row, &p, "0", (int)sizeof(row));
        append_int(row, &p, t.month, (int)sizeof(row));
        append(row, &p, ".", (int)sizeof(row));
        append_int(row, &p, 2000 + t.year, (int)sizeof(row));
        append(row, &p, "  ", (int)sizeof(row));
        if (t.hour < 10) append(row, &p, "0", (int)sizeof(row));
        append_int(row, &p, t.hour, (int)sizeof(row));
        append(row, &p, ":", (int)sizeof(row));
        if (t.min < 10) append(row, &p, "0", (int)sizeof(row));
        append_int(row, &p, t.min, (int)sizeof(row));
        ui_label(w, x, y, row);
    }
    y += 28;

    ui_label_muted(w, x, y, "Часовой пояс (из таблицы ядра, как tzdata):");
    y += 22;
    int list_h = hh - y - 60;
    if (list_h < 80) list_h = 80;
    ui_list(w, x, y, ww - 20, list_h, s_tz_names, s_tz_count, &s_tz_sel, &s_tz_scroll);
    y += list_h + 10;
    if (ui_button_accent(w, x, y, 180, 28, "Применить пояс")) {
        s_sys.tz_index = s_tz_sel;
        apply_system();
    }
}

static void draw_lang(ui_win_t* w, int x, int y, int ww) {
    ui_text(w, x, y, "Язык и ввод", UI_ACCENT);
    y += 30;

    ui_label(w, x, y, "Язык системы:");
    y += 26;
    int ru = (s_sys.lang == 0);
    if (ui_button(w, x, y, 140, 28, ru ? "> Русский" : "  Русский")) { s_sys.lang = 0; apply_system(); }
    if (ui_button(w, x + 150, y, 140, 28, !ru ? "> English" : "  English")) { s_sys.lang = 1; apply_system(); }
    y += 46;

    ui_label(w, x, y, "Раскладки клавиатуры:");
    y += 26;
    int two = s_sys.layout2;
    if (ui_button(w, x, y, 290, 28, two ? "Английская и русская (Alt — переключение)"
                                        : "Только английская")) {
        s_sys.layout2 = !s_sys.layout2;
        apply_system();
    }
    y += 40;
    ui_label_muted(w, x, y, "В текстовых консолях раскладка всегда английская,");
    y += 20;
    ui_label_muted(w, x, y, "как в консоли Linux: вторая раскладка работает в графике.");
    (void)ww;
}

// --- Мышь: скорость указателя и ускорение (общие для системы, /etc/mouse.conf) ---
static void draw_mouse(ui_win_t* w, int x, int y, int ww) {
    char row[96];
    int p = 0;

    ui_text(w, x, y, "Мышь и указатель", UI_ACCENT);
    y += 30;

    ui_label(w, x, y, "Скорость указателя:");
    y += 26;

    int v = s_mouse_speed;
    if (ui_slider(w, x, y, ww - 60, &v, 25, 400)) {
        s_mouse_speed = v;
        if (ov_mouse_set(s_mouse_speed, s_mouse_accel) != 0)
            msg("Нужны права администратора: нажмите «Разблокировать».");
    }
    y += 32;

    row[0] = '\0';
    append(row, &p, "Текущее значение: ", (int)sizeof(row));
    append_int(row, &p, s_mouse_speed, (int)sizeof(row));
    append(row, &p, "%  (100% — как отдаёт контроллер)", (int)sizeof(row));
    ui_label_muted(w, x, y, row);
    y += 34;

    if (ui_button(w, x, y, 290, 28, s_mouse_accel ? "Ускорение включено"
                                                  : "Ускорение выключено")) {
        s_mouse_accel = !s_mouse_accel;
        if (ov_mouse_set(s_mouse_speed, s_mouse_accel) != 0) {
            s_mouse_accel = !s_mouse_accel;
            msg("Нужны права администратора: нажмите «Разблокировать».");
        }
    }
    y += 40;

    ui_label_muted(w, x, y, "При ускорении быстрое движение проходит больше точек,");
    y += 20;
    ui_label_muted(w, x, y, "медленное — меньше: так проще и попасть, и пройти экран.");
    y += 28;
    ui_label_muted(w, x, y, "Настройка общая для системы: /etc/mouse.conf.");
}

static void draw_users(ui_win_t* w, int x, int y, int ww, int hh) {
    ui_text(w, x, y, "Пользователи", UI_ACCENT);
    y += 26;
    ui_label_muted(w, x, y, "Учётные записи системы (/etc/passwd):");
    y += 24;
    int list_h = hh - y - 40;
    if (list_h < 80) list_h = 80;
    ui_list(w, x, y, ww - 20, list_h, s_user_names, s_nusers, &s_user_sel, &s_user_scroll);
    y += list_h + 8;
    ui_label_muted(w, x, y, "Новых пользователей заводит команда useradd в терминале.");
}

int main(void) {
    if (libui_bind() < 0) ov_exit(1);
    ui_app_id("ovsettings");

    ui_win_t* w = ui_open("Параметры системы", 700, 480, icon_settings, WP_FLAG_RESIZABLE);
    if (!w) ov_exit(1);

    ov_kernel_info(&s_kern);
    ov_get_system(&s_sys);
    load_tz();
    load_users();
    load_video();
    s_tz_sel = s_sys.tz_index;

    static const char* const pages[PAGE_COUNT] = {
        "О системе", "Дата и время", "Язык и ввод", "Мышь", "Экран", "Пользователи"
    };

    s_mouse_speed = ov_mouse_get_speed();
    s_mouse_accel = ov_mouse_get_accel();
    if (s_mouse_speed < 25 || s_mouse_speed > 400) s_mouse_speed = 100;

    while (ui_begin(w, s_confirm ? 250 : UI_WAIT)) {
        int win_w = ui_width(w), win_h = ui_height(w);
        int side_w = 180;

        ui_clear(w);
        ui_fill(w, 0, 0, side_w, win_h, UI_PANEL);
        ui_fill(w, side_w, 0, win_w - side_w, 40, UI_PANEL);
        ui_hline(w, side_w, 40, win_w - side_w, UI_BORDER);
        ui_icon16(w, side_w + 14, 12, icon_settings, UI_ACCENT);
        ui_label(w, side_w + 40, 12, pages[s_page]);

        int cx = side_w + 20, cy = 60;
        int cw = win_w - side_w - 20;
        // Диалог пароля модальный: пока он открыт, страница под ним не рисуется
        // вовсе — иначе её список и кнопки ловят те же щелчки и клавиши, что
        // и поле пароля (виджеты немедленного режима не знают, что их закрыли)
        if (s_confirm && ov_ms() >= s_confirm_until) confirm_video(0);
        if (!s_ask_pass && !s_confirm) {
            for (int i = 0; i < PAGE_COUNT; i++) {           // разделы
                int y = 14 + i * 36;
                if (i == s_page) ui_fill(w, 0, y - 4, side_w, 32, UI_HOVER);
                if (ui_button(w, 8, y, side_w - 16, 26, pages[i])) s_page = i;
            }
            // Замок внизу боковой панели
            if (!am_root()) {
                if (ui_button(w, 8, win_h - 40, side_w - 16, 28, "Разблокировать")) s_ask_pass = 1;
            } else {
                ui_label_muted(w, 12, win_h - 34, "Права администратора");
            }
            switch (s_page) {
                case PAGE_ABOUT: draw_about(w, cx, cy, cw); break;
                case PAGE_TIME:  draw_time(w, cx, cy, cw, win_h); break;
                case PAGE_LANG:  draw_lang(w, cx, cy, cw); break;
                case PAGE_MOUSE: draw_mouse(w, cx, cy, cw); break;
                case PAGE_SCREEN: draw_screen(w, cx, cy, cw, win_h); break;
                default:         draw_users(w, cx, cy, cw, win_h); break;
            }
        }

        if (s_msg_until > ov_ms()) ui_text(w, cx, win_h - 26, s_msg, UI_TEXT_MUTED);

        // «Оставить это разрешение?»
        if (s_confirm) {
            int dw = 400, dh = 150;
            int dx = (win_w - dw) / 2, dy = (win_h - dh) / 2;
            if (dx < 0) dx = 0;
            if (dy < 0) dy = 0;
            ui_fill(w, dx, dy, dw, dh, UI_BG_DARK);
            ui_frame(w, dx, dy, dw, dh, UI_BORDER);
            ui_text(w, dx + 16, dy + 14, "Оставить это разрешение?", UI_ACCENT);
            char t[96];
            int p = 0;
            t[0] = 0;
            uint64_t left = s_confirm_until > ov_ms() ? (s_confirm_until - ov_ms() + 999) / 1000 : 0;
            append(t, &p, "Прежнее вернётся через ", (int)sizeof t);
            append_int(t, &p, (int)left, (int)sizeof t);
            append(t, &p, " с.", (int)sizeof t);
            ui_label_muted(w, dx + 16, dy + 46, t);
            if (ui_button_accent(w, dx + dw - 250, dy + dh - 44, 110, 30, "Оставить") || ui_key_pressed(w, WP_KEY_ENTER))
                confirm_video(1);
            else if (ui_button(w, dx + dw - 130, dy + dh - 44, 110, 30, "Вернуть") || ui_key_pressed(w, WP_KEY_ESC))
                confirm_video(0);
        }

        // Диалог пароля (как «Разблокировать» в проводнике)
        if (s_ask_pass) {
            int dw = 360, dh = 150;
            int dx = (win_w - dw) / 2, dy = (win_h - dh) / 2;
            ui_fill(w, dx, dy, dw, dh, UI_BG_DARK);
            ui_frame(w, dx, dy, dw, dh, UI_BORDER);
            ui_text(w, dx + 16, dy + 14, "Права администратора", UI_ACCENT);
            ui_label_muted(w, dx + 16, dy + 40, "Введите свой пароль:");
            ui_focus_next_textbox(w);                         // единственное поле — ввод сразу в него
            int entered = ui_password(w, dx + 16, dy + 64, dw - 32, s_pass, sizeof(s_pass));
            int ok = ui_button_accent(w, dx + dw - 180, dy + dh - 40, 80, 28, "ОК");
            if (ui_button(w, dx + dw - 90, dy + dh - 40, 80, 28, "Отмена") || ui_key_pressed(w, WP_KEY_ESC)) {
                s_ask_pass = 0;
                s_vid_pending = 0;
                s_pass[0] = '\0';
            } else if (entered || ok) {
                if (ov_sudo(s_pass) == 0) {
                    s_ask_pass = 0;
                    msg("Права получены.");
                    if (s_vid_pending) { s_vid_pending = 0; save_video(); }
                }
                else msg("Пароль не подошёл.");
                s_pass[0] = '\0';
            }
        }

        ui_end(w);
    }

    ui_close(w);
    ov_exit(0);
    return 0;
}
