// =============================================================================
// overgram.c — настоящий Telegram-клиент (MTProto 2.0 + QR-вход + вход по
// номеру телефона + SOCKS5-прокси + чаты) на чистом POSIX ABI + Wayland.
// Один и тот же ELF-бинарник работает на CachyOS (Linux) и на overOS!
// =============================================================================

#include "mtproto.h"
#include "qr.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <pthread.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/mman.h>
#include <sys/syscall.h>

#define WIN_W 720
#define WIN_H 520

// Встроенный растровый шрифт 5x7 (ASCII 32..126) — работает без системных шрифтов
static const uint8_t k_font5x7[95][5] = {
    {0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x5F,0x00,0x00},{0x00,0x07,0x00,0x07,0x00},
    {0x14,0x7F,0x14,0x7F,0x14},{0x24,0x2A,0x7F,0x2A,0x12},{0x23,0x13,0x08,0x64,0x62},
    {0x36,0x49,0x55,0x22,0x50},{0x00,0x05,0x03,0x00,0x00},{0x00,0x1C,0x22,0x41,0x00},
    {0x00,0x41,0x22,0x1C,0x00},{0x14,0x08,0x3E,0x08,0x14},{0x08,0x08,0x3E,0x08,0x08},
    {0x00,0x50,0x30,0x00,0x00},{0x08,0x08,0x08,0x08,0x08},{0x00,0x60,0x60,0x00,0x00},
    {0x20,0x10,0x08,0x04,0x02},{0x3E,0x51,0x49,0x45,0x3E},{0x00,0x42,0x7F,0x40,0x00},
    {0x42,0x61,0x51,0x49,0x46},{0x21,0x41,0x45,0x4B,0x31},{0x18,0x14,0x12,0x7F,0x10},
    {0x27,0x45,0x45,0x45,0x39},{0x3C,0x4A,0x49,0x49,0x30},{0x01,0x71,0x09,0x05,0x03},
    {0x36,0x49,0x49,0x49,0x36},{0x06,0x49,0x49,0x29,0x1E},{0x00,0x36,0x36,0x00,0x00},
    {0x00,0x56,0x36,0x00,0x00},{0x08,0x14,0x22,0x41,0x00},{0x14,0x14,0x14,0x14,0x14},
    {0x00,0x41,0x22,0x14,0x08},{0x02,0x01,0x51,0x09,0x06},{0x32,0x49,0x79,0x41,0x3E},
    {0x7E,0x11,0x11,0x11,0x7E},{0x7F,0x49,0x49,0x49,0x36},{0x3E,0x41,0x41,0x41,0x22},
    {0x7F,0x41,0x41,0x22,0x1C},{0x7F,0x49,0x49,0x49,0x41},{0x7F,0x09,0x09,0x09,0x01},
    {0x3E,0x41,0x49,0x49,0x7A},{0x7F,0x08,0x08,0x08,0x7F},{0x00,0x41,0x7F,0x41,0x00},
    {0x20,0x40,0x41,0x3F,0x01},{0x7F,0x08,0x14,0x22,0x41},{0x7F,0x40,0x40,0x40,0x40},
    {0x7F,0x02,0x0C,0x02,0x7F},{0x7F,0x04,0x08,0x10,0x7F},{0x3E,0x41,0x41,0x41,0x3E},
    {0x7F,0x09,0x09,0x09,0x06},{0x3E,0x41,0x51,0x21,0x5E},{0x7F,0x09,0x19,0x29,0x46},
    {0x46,0x49,0x49,0x49,0x31},{0x01,0x01,0x7F,0x01,0x01},{0x3F,0x40,0x40,0x40,0x3F},
    {0x1F,0x20,0x40,0x20,0x1F},{0x3F,0x40,0x38,0x40,0x3F},{0x63,0x14,0x08,0x14,0x63},
    {0x07,0x08,0x70,0x08,0x07},{0x61,0x51,0x49,0x45,0x43},{0x00,0x7F,0x41,0x41,0x00},
    {0x02,0x04,0x08,0x10,0x20},{0x00,0x41,0x41,0x7F,0x00},{0x04,0x02,0x01,0x02,0x04},
    {0x40,0x40,0x40,0x40,0x40},{0x00,0x01,0x02,0x04,0x00},{0x20,0x54,0x54,0x54,0x78},
    {0x7F,0x48,0x44,0x44,0x38},{0x38,0x44,0x44,0x44,0x20},{0x38,0x44,0x44,0x48,0x7F},
    {0x38,0x54,0x54,0x54,0x18},{0x08,0x7E,0x09,0x01,0x02},{0x0C,0x52,0x52,0x52,0x3E},
    {0x7F,0x08,0x04,0x04,0x78},{0x00,0x44,0x7D,0x40,0x00},{0x20,0x40,0x44,0x3D,0x00},
    {0x7F,0x10,0x28,0x44,0x00},{0x00,0x41,0x7F,0x40,0x00},{0x7C,0x04,0x18,0x04,0x78},
    {0x7C,0x08,0x04,0x04,0x78},{0x38,0x44,0x44,0x44,0x38},{0x7C,0x14,0x14,0x14,0x08},
    {0x08,0x14,0x14,0x18,0x7C},{0x7C,0x08,0x04,0x04,0x08},{0x48,0x54,0x54,0x54,0x20},
    {0x04,0x3F,0x44,0x40,0x20},{0x3C,0x40,0x40,0x20,0x7C},{0x1C,0x20,0x40,0x20,0x1C},
    {0x3C,0x40,0x30,0x40,0x3C},{0x44,0x28,0x10,0x28,0x44},{0x0C,0x50,0x50,0x50,0x3C},
    {0x44,0x64,0x54,0x4C,0x44},{0x00,0x08,0x36,0x41,0x00},{0x00,0x00,0x7F,0x00,0x00},
    {0x00,0x41,0x36,0x08,0x00},{0x08,0x04,0x08,0x10,0x08}
};

// --- Состояние приложения (UI + сетевой поток) ---
enum {
    STATE_SETUP = 0,
    STATE_CONNECTING = 1,
    STATE_QR = 2,
    STATE_CODE = 3,
    STATE_CHATS = 4,
    STATE_ERROR = 5
};

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static int      g_state       = STATE_SETUP;
static int      g_dirty       = 1;
static int      g_closed      = 0;

static int      g_login_mode  = 0; // 0 = QR Code, 1 = Phone Number
static int      g_setup_field = 0; // 0=api_id, 1=api_hash, 2=proxy, 3=phone
static int      g_shift_down  = 0;

static char     g_api_id_str[24]   = "";
static char     g_api_hash_str[48] = "";
static char     g_proxy_str[64]    = "";
static char     g_phone_str[32]    = "";
static char     g_code_str[16]     = "";
static char     g_code_hash[64]    = "";
static int      g_code_submit      = 0;

static char     g_status[128]      = "Enter Telegram API keys (my.telegram.org) + optional SOCKS5 proxy";
static char     g_qr_url[128]      = "";
static qr_code_t g_qr;
static int      g_qr_ready         = 0;
static char     g_user_name[64]    = "";

static tg_dialog_t g_dialogs[16];
static int      g_dialog_count     = 0;
static int      g_sel_dialog       = 0;
static tg_msg_t g_msgs[12];
static int      g_msg_count        = 0;
static int      g_reload_hist      = 0;
static char     g_msg_input[128]   = "";
static char     g_send_pending[128]= "";
static int      g_start_net        = 0;

static char     g_conf_path[128]   = "";
static char     g_sess_path[128]   = "";

static void init_paths(void) {
    const char* home = getenv("HOME");
    if (!home || !home[0]) home = "/";
    if (strcmp(home, "/") == 0) {
        snprintf(g_conf_path, sizeof(g_conf_path), "/configs/overgram.conf");
        snprintf(g_sess_path, sizeof(g_sess_path), "/configs/overgram.sess");
    } else {
        snprintf(g_conf_path, sizeof(g_conf_path), "%s/.overgram.conf", home);
        snprintf(g_sess_path, sizeof(g_sess_path), "%s/.overgram.sess", home);
    }
}

static void load_config(void) {
    FILE* f = fopen(g_conf_path, "r");
    if (!f) f = fopen("/configs/telegram.conf", "r");
    if (!f) return;
    char line[128];
    while (fgets(line, sizeof(line), f)) {
        char* nl = strchr(line, '\n'); if (nl) *nl = '\0';
        nl = strchr(line, '\r'); if (nl) *nl = '\0';
        if (strncmp(line, "api_id=", 7) == 0)   snprintf(g_api_id_str, sizeof(g_api_id_str), "%s", line + 7);
        if (strncmp(line, "api_hash=", 9) == 0) snprintf(g_api_hash_str, sizeof(g_api_hash_str), "%s", line + 9);
        if (strncmp(line, "proxy=", 6) == 0)    snprintf(g_proxy_str, sizeof(g_proxy_str), "%s", line + 6);
        if (strncmp(line, "phone=", 6) == 0)    snprintf(g_phone_str, sizeof(g_phone_str), "%s", line + 6);
    }
    fclose(f);
}

static void save_config(void) {
    FILE* f = fopen(g_conf_path, "w");
    if (!f) return;
    fprintf(f, "api_id=%s\napi_hash=%s\nproxy=%s\nphone=%s\n",
            g_api_id_str, g_api_hash_str, g_proxy_str, g_phone_str);
    fclose(f);
}

// --- Сетевой поток MTProto 2.0 ---
static void* net_thread_fn(void* arg) {
    (void)arg;
    mt_ctx_t mt;
    mt_init(&mt, 2);

    while (!g_closed) {
        pthread_mutex_lock(&g_lock);
        int do_start = g_start_net;
        g_start_net = 0;
        int mode = g_login_mode;
        int32_t api_id = atoi(g_api_id_str);
        char api_hash[48], proxy[64], phone[32];
        snprintf(api_hash, sizeof(api_hash), "%s", g_api_hash_str);
        snprintf(proxy, sizeof(proxy), "%s", g_proxy_str);
        snprintf(phone, sizeof(phone), "%s", g_phone_str);
        pthread_mutex_unlock(&g_lock);

        if (!do_start) { usleep(80000); continue; }

        mt_init(&mt, 2);
        mt_set_proxy(&mt, proxy);

        pthread_mutex_lock(&g_lock);
        g_state = STATE_CONNECTING;
        if (proxy[0])
            snprintf(g_status, sizeof(g_status), "Connecting via SOCKS5 %s -> Telegram DC2...", proxy);
        else
            snprintf(g_status, sizeof(g_status), "Connecting to Telegram DC2 (149.154.167.50:443)...");
        g_dirty = 1;
        pthread_mutex_unlock(&g_lock);

        // Пробуем загрузить сохранённую сессию
        char uname[64] = {0};
        if (mt_load_session(&mt, g_sess_path) == 0 && mt_get_me(&mt, api_id, uname, sizeof(uname)) == 0) {
            int nd = mt_get_dialogs(&mt, g_dialogs, 15);
            int nm = (nd > 0) ? mt_get_history(&mt, &g_dialogs[0], g_msgs, 10) : 0;
            pthread_mutex_lock(&g_lock);
            snprintf(g_user_name, sizeof(g_user_name), "%s", uname);
            g_dialog_count = nd;
            g_sel_dialog = 0;
            g_msg_count = nm;
            g_state = STATE_CHATS;
            snprintf(g_status, sizeof(g_status), "Logged in as %s (DC%d)", uname, mt.dc_id);
            g_dirty = 1;
            pthread_mutex_unlock(&g_lock);
        } else {
            mt_init(&mt, 2);
            mt_set_proxy(&mt, proxy);
            pthread_mutex_lock(&g_lock);
            snprintf(g_status, sizeof(g_status), "MTProto 2.0 RSA-2048 + DH-2048 handshake...");
            g_dirty = 1;
            pthread_mutex_unlock(&g_lock);

            if (mt_handshake(&mt) < 0) {
                pthread_mutex_lock(&g_lock);
                g_state = STATE_ERROR;
                snprintf(g_status, sizeof(g_status), "Handshake error: %s", mt.last_err);
                g_dirty = 1;
                pthread_mutex_unlock(&g_lock);
                continue;
            }

            if (mode == 1) {
                // Вход по номеру телефона: auth.sendCode -> auth.signIn
                char hash[64] = {0};
                if (mt_send_code(&mt, api_id, api_hash, phone, hash, sizeof(hash)) < 0) {
                    pthread_mutex_lock(&g_lock);
                    g_state = STATE_ERROR;
                    snprintf(g_status, sizeof(g_status), "Phone code error: %s", mt.last_err);
                    g_dirty = 1;
                    pthread_mutex_unlock(&g_lock);
                    continue;
                }
                pthread_mutex_lock(&g_lock);
                snprintf(g_code_hash, sizeof(g_code_hash), "%s", hash);
                g_code_str[0] = '\0';
                g_code_submit = 0;
                g_state = STATE_CODE;
                snprintf(g_status, sizeof(g_status), "Code sent to %s (DC%d). Enter code and press ENTER.", phone, mt.dc_id);
                g_dirty = 1;
                pthread_mutex_unlock(&g_lock);

                // Ждём ввода кода пользователем
                while (!g_closed && g_state == STATE_CODE) {
                    pthread_mutex_lock(&g_lock);
                    int sub = g_code_submit;
                    g_code_submit = 0;
                    char code[16];
                    snprintf(code, sizeof(code), "%s", g_code_str);
                    pthread_mutex_unlock(&g_lock);
                    if (sub && code[0]) {
                        int st = mt_sign_in(&mt, phone, hash, code, uname, sizeof(uname));
                        if (st == 2) {
                            mt_save_session(&mt, g_sess_path);
                            int nd = mt_get_dialogs(&mt, g_dialogs, 15);
                            int nm = (nd > 0) ? mt_get_history(&mt, &g_dialogs[0], g_msgs, 10) : 0;
                            pthread_mutex_lock(&g_lock);
                            snprintf(g_user_name, sizeof(g_user_name), "%s", uname);
                            g_dialog_count = nd;
                            g_sel_dialog = 0;
                            g_msg_count = nm;
                            g_state = STATE_CHATS;
                            snprintf(g_status, sizeof(g_status), "Logged in as %s (DC%d)", uname, mt.dc_id);
                            g_dirty = 1;
                            pthread_mutex_unlock(&g_lock);
                            break;
                        } else if (st == 3) {
                            pthread_mutex_lock(&g_lock);
                            g_state = STATE_ERROR;
                            snprintf(g_status, sizeof(g_status), "2FA password is enabled (SESSION_PASSWORD_NEEDED)");
                            g_dirty = 1;
                            pthread_mutex_unlock(&g_lock);
                            break;
                        } else {
                            pthread_mutex_lock(&g_lock);
                            snprintf(g_status, sizeof(g_status), "Sign in error: %s (try again)", mt.last_err);
                            g_code_str[0] = '\0';
                            g_dirty = 1;
                            pthread_mutex_unlock(&g_lock);
                        }
                    }
                    usleep(80000);
                }
            } else {
                // Цикл QR-авторизации
                while (!g_closed && g_state != STATE_SETUP) {
                    char url[128] = {0};
                    int st = mt_qr_step(&mt, api_id, api_hash, url, sizeof(url), uname, sizeof(uname));
                    if (st == 1) {
                        qr_code_t qr_tmp;
                        int qok = (qr_encode_v4l(url, &qr_tmp) == 0);
                        pthread_mutex_lock(&g_lock);
                        g_state = STATE_QR;
                        snprintf(g_qr_url, sizeof(g_qr_url), "%s", url);
                        if (qok) { g_qr = qr_tmp; g_qr_ready = 1; }
                        snprintf(g_status, sizeof(g_status), "Scan QR in Telegram -> Settings -> Devices -> Link Desktop");
                        g_dirty = 1;
                        pthread_mutex_unlock(&g_lock);
                        for (int w = 0; w < 25 && !g_closed && g_state == STATE_QR; w++) usleep(100000);
                    } else if (st == 2) {
                        mt_save_session(&mt, g_sess_path);
                        int nd = mt_get_dialogs(&mt, g_dialogs, 15);
                        int nm = (nd > 0) ? mt_get_history(&mt, &g_dialogs[0], g_msgs, 10) : 0;
                        pthread_mutex_lock(&g_lock);
                        snprintf(g_user_name, sizeof(g_user_name), "%s", uname);
                        g_dialog_count = nd;
                        g_sel_dialog = 0;
                        g_msg_count = nm;
                        g_state = STATE_CHATS;
                        snprintf(g_status, sizeof(g_status), "Logged in as %s (DC%d)", uname, mt.dc_id);
                        g_dirty = 1;
                        pthread_mutex_unlock(&g_lock);
                        break;
                    } else if (st == 3) {
                        pthread_mutex_lock(&g_lock);
                        g_state = STATE_ERROR;
                        snprintf(g_status, sizeof(g_status), "2FA password is enabled (SESSION_PASSWORD_NEEDED)");
                        g_dirty = 1;
                        pthread_mutex_unlock(&g_lock);
                        break;
                    } else {
                        pthread_mutex_lock(&g_lock);
                        g_state = STATE_ERROR;
                        snprintf(g_status, sizeof(g_status), "QR login error: %s", mt.last_err);
                        g_dirty = 1;
                        pthread_mutex_unlock(&g_lock);
                        break;
                    }
                }
            }
        }

        // Цикл отправки сообщений и обновления истории в авторизованной сессии
        while (!g_closed && g_state == STATE_CHATS) {
            char to_send[128] = {0};
            tg_dialog_t target;
            int has_target = 0, want_hist = 0;
            pthread_mutex_lock(&g_lock);
            if (g_send_pending[0] && g_sel_dialog >= 0 && g_sel_dialog < g_dialog_count) {
                snprintf(to_send, sizeof(to_send), "%s", g_send_pending);
                g_send_pending[0] = '\0';
                target = g_dialogs[g_sel_dialog];
                has_target = 1;
            } else if (g_reload_hist && g_sel_dialog >= 0 && g_sel_dialog < g_dialog_count) {
                g_reload_hist = 0;
                target = g_dialogs[g_sel_dialog];
                want_hist = 1;
            }
            pthread_mutex_unlock(&g_lock);

            if (has_target) {
                int ok = (mt_send_message(&mt, &target, to_send) == 0);
                tg_msg_t tmp[12];
                int nm = ok ? mt_get_history(&mt, &target, tmp, 10) : -1;
                pthread_mutex_lock(&g_lock);
                if (nm >= 0) { memcpy(g_msgs, tmp, sizeof(tmp)); g_msg_count = nm; }
                snprintf(g_status, sizeof(g_status), ok ? "Sent to %s: %s" : "Send failed", target.title, to_send);
                g_dirty = 1;
                pthread_mutex_unlock(&g_lock);
            } else if (want_hist) {
                tg_msg_t tmp[12];
                int nm = mt_get_history(&mt, &target, tmp, 10);
                pthread_mutex_lock(&g_lock);
                memcpy(g_msgs, tmp, sizeof(tmp));
                g_msg_count = nm;
                snprintf(g_status, sizeof(g_status), "Loaded %d messages in %s", nm, target.title);
                g_dirty = 1;
                pthread_mutex_unlock(&g_lock);
            }
            usleep(80000);
        }
    }
    mt_close(&mt);
    return NULL;
}

// --- Примитивы рендера ---
static void fill_rect(uint32_t* px, int x, int y, int w, int h, uint32_t col) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > WIN_W) w = WIN_W - x;
    if (y + h > WIN_H) h = WIN_H - y;
    for (int r = y; r < y + h; r++)
        for (int c = x; c < x + w; c++)
            px[r * WIN_W + c] = col;
}

static void draw_char(uint32_t* px, int x, int y, char ch, uint32_t col, int scale) {
    unsigned char uc = (unsigned char)ch;
    if (uc < 32 || uc > 126) uc = '?';
    const uint8_t* glyph = k_font5x7[uc - 32];
    for (int gx = 0; gx < 5; gx++) {
        uint8_t colbits = glyph[gx];
        for (int gy = 0; gy < 7; gy++) {
            if (colbits & (1U << gy))
                fill_rect(px, x + gx * scale, y + gy * scale, scale, scale, col);
        }
    }
}

static void draw_str(uint32_t* px, int x, int y, const char* s, uint32_t col, int scale) {
    for (int i = 0; s[i]; i++) {
        if (x + (i + 1) * 6 * scale > WIN_W - 8) break;
        draw_char(px, x + i * 6 * scale, y, s[i], col, scale);
    }
}

static void draw_field(uint32_t* px, int x, int y, int w, const char* label,
                       const char* val, const char* placeholder, int active) {
    draw_str(px, x, y, label, 0xFF8A9BA8U, 1);
    fill_rect(px, x, y + 14, w, 30, active ? 0xFF243447U : 0xFF17212BU);
    fill_rect(px, x, y + 43, w, 2, active ? 0xFF5EB5F7U : 0xFF233040U);
    if (val[0])
        draw_str(px, x + 8, y + 25, val, 0xFFFFFFFFU, 1);
    else
        draw_str(px, x + 8, y + 25, placeholder, 0xFF5A6B7CU, 1);
}

static void render_ui(uint32_t* px) {
    pthread_mutex_lock(&g_lock);
    fill_rect(px, 0, 0, WIN_W, WIN_H, 0xFF0E1621U);
    // Верхняя полоса Telegram
    fill_rect(px, 0, 0, WIN_W, 46, 0xFF17212BU);
    fill_rect(px, 0, 46, WIN_W, 1, 0xFF233040U);
    draw_str(px, 16, 15, "overGram", 0xFF5EB5F7U, 2);
    draw_str(px, 134, 20, "MTProto 2.0 Telegram Client (QR / Phone / SOCKS5)", 0xFF8A9BA8U, 1);

    if (g_state == STATE_SETUP) {
        // Вкладки режима входа: QR Code | Phone Number
        fill_rect(px, 40, 64, 190, 32, g_login_mode == 0 ? 0xFF2B5278U : 0xFF17212BU);
        draw_str(px, 68, 76, "1. QR Code Login", 0xFFFFFFFFU, 1);
        fill_rect(px, 240, 64, 190, 32, g_login_mode == 1 ? 0xFF2B5278U : 0xFF17212BU);
        draw_str(px, 266, 76, "2. Phone Login", 0xFFFFFFFFU, 1);

        draw_field(px, 40, 114, 340, "Telegram api_id (from my.telegram.org):",
                   g_api_id_str, "e.g. 12345678", g_setup_field == 0);
        draw_field(px, 40, 174, 520, "Telegram api_hash (32 hex chars):",
                   g_api_hash_str, "32-char hex string from my.telegram.org", g_setup_field == 1);
        draw_field(px, 40, 234, 520, "SOCKS5 Proxy (optional, e.g. 10.0.2.2:2080 for Throne VPN):",
                   g_proxy_str, "Leave empty for direct DC2, or host:port", g_setup_field == 2);

        if (g_login_mode == 1) {
            draw_field(px, 40, 294, 340, "Phone number (international format):",
                       g_phone_str, "e.g. +79991234567", g_setup_field == 3);
        }

        int by = g_login_mode == 1 ? 364 : 308;
        fill_rect(px, 40, by, 240, 36, 0xFF2B5278U);
        draw_str(px, 58, by + 14, g_login_mode == 0 ? "Connect & Show QR (ENTER)" : "Send Login Code (ENTER)",
                 0xFFFFFFFFU, 1);
        draw_str(px, 40, by + 50, "TAB: next field  |  Click tabs or fields  |  Config: ~/.overgram.conf", 0xFF6C7883U, 1);
    } else if (g_state == STATE_CONNECTING || g_state == STATE_ERROR) {
        draw_str(px, 40, 110, g_state == STATE_ERROR ? "Connection / Login Error:" : "Connecting to Telegram...",
                 g_state == STATE_ERROR ? 0xFFFF6B6BU : 0xFF5EB5F7U, 2);
        draw_str(px, 40, 152, g_status, 0xFFFFFFFFU, 1);
        if (g_state == STATE_ERROR) {
            draw_str(px, 40, 200, "Press R to retry, or S to edit API keys / SOCKS5 proxy", 0xFF8A9BA8U, 1);
        }
    } else if (g_state == STATE_QR) {
        draw_str(px, 40, 62, "Scan QR Code with Telegram on your phone:", 0xFFFFFFFFU, 2);
        if (g_qr_ready) {
            int scale = 7;
            int qpix = QR_SIZE * scale; // 231x231
            int qx = (WIN_W - qpix) / 2;
            int qy = 104;
            fill_rect(px, qx - 20, qy - 20, qpix + 40, qpix + 40, 0xFFFFFFFFU);
            for (int y = 0; y < QR_SIZE; y++) {
                for (int x = 0; x < QR_SIZE; x++) {
                    if (g_qr.mod[y][x])
                        fill_rect(px, qx + x * scale, qy + y * scale, scale, scale, 0xFF000000U);
                }
            }
        }
        draw_str(px, 40, 382, g_qr_url, 0xFF5EB5F7U, 1);
        draw_str(px, 40, 408, "Press S to go back to Setup / switch to Phone Login", 0xFF8A9BA8U, 1);
    } else if (g_state == STATE_CODE) {
        draw_str(px, 40, 90, "Enter Telegram Login Code", 0xFF5EB5F7U, 2);
        draw_str(px, 40, 128, "Check your Telegram app or SMS for the 5-digit code:", 0xFFFFFFFFU, 1);
        draw_field(px, 40, 160, 260, "Verification Code:", g_code_str, "12345", 1);
        fill_rect(px, 40, 230, 180, 36, 0xFF2B5278U);
        draw_str(px, 64, 244, "Sign In (ENTER)", 0xFFFFFFFFU, 1);
        draw_str(px, 40, 286, "Press S to cancel and return to Setup", 0xFF6C7883U, 1);
    } else if (g_state == STATE_CHATS) {
        // Левая колонка: список чатов
        fill_rect(px, 0, 47, 220, WIN_H - 69, 0xFF17212BU);
        fill_rect(px, 220, 47, 1, WIN_H - 69, 0xFF233040U);
        draw_str(px, 12, 56, g_user_name[0] ? g_user_name : "Logged in", 0xFF5EB5F7U, 1);
        for (int i = 0; i < g_dialog_count && i < 12; i++) {
            int cy = 78 + i * 32;
            if (i == g_sel_dialog) fill_rect(px, 4, cy - 4, 212, 28, 0xFF2B5278U);
            draw_str(px, 12, cy + 4, g_dialogs[i].title, 0xFFFFFFFFU, 1);
        }
        // Правая область: заголовок чата + история сообщений + ввод
        if (g_sel_dialog >= 0 && g_sel_dialog < g_dialog_count) {
            fill_rect(px, 221, 47, WIN_W - 221, 34, 0xFF17212BU);
            draw_str(px, 236, 56, g_dialogs[g_sel_dialog].title, 0xFFFFFFFFU, 2);
            fill_rect(px, WIN_W - 86, 52, 74, 24, 0xFF243447U);
            draw_str(px, WIN_W - 74, 60, "Refresh", 0xFF5EB5F7U, 1);
        }
        // Рендер истории сообщений (от старых к новым снизу вверх)
        int my = 394;
        for (int i = 0; i < g_msg_count && my > 92; i++) {
            int bw = 360;
            int bx = g_msgs[i].is_out ? (WIN_W - bw - 14) : 234;
            uint32_t bcol = g_msgs[i].is_out ? 0xFF2B5278U : 0xFF182533U;
            fill_rect(px, bx, my - 26, bw, 24, bcol);
            draw_str(px, bx + 8, my - 18, g_msgs[i].text, 0xFFFFFFFFU, 1);
            my -= 30;
        }
        if (g_msg_count == 0) {
            draw_str(px, 240, 120, "No recent text messages loaded. Type below to send!", 0xFF6C7883U, 1);
        }
        fill_rect(px, 230, 448, WIN_W - 242, 38, 0xFF17212BU);
        fill_rect(px, 230, 485, WIN_W - 242, 2, 0xFF5EB5F7U);
        draw_str(px, 240, 463, g_msg_input[0] ? g_msg_input : "Type message and press ENTER...",
                 g_msg_input[0] ? 0xFFFFFFFFU : 0xFF6C7883U, 1);
    }

    // Нижняя строка статуса
    fill_rect(px, 0, WIN_H - 22, WIN_W, 22, 0xFF101822U);
    draw_str(px, 10, WIN_H - 15, g_status, 0xFF8A9BA8U, 1);
    pthread_mutex_unlock(&g_lock);
}

// --- Wayland клиент ---
static int g_wsock = -1;
static uint32_t g_next_id = 2, g_reg_id = 0, g_comp_n = 0, g_comp_v = 0, g_comp_id = 0;
static uint32_t g_shm_n = 0, g_shm_id = 0, g_xdg_n = 0, g_xdg_v = 0, g_xdg_id = 0;
static uint32_t g_seat_n = 0, g_seat_v = 0, g_seat_id = 0, g_ptr_id = 0, g_kbd_id = 0;
static uint32_t g_surf_id = 0, g_xs_id = 0, g_tl_id = 0, g_pool_id = 0, g_buf_id = 0, g_sync_id = 0;
static int g_sync_done = 0, g_configured = 0, g_px_x = 0, g_px_y = 0;
static uint32_t* g_pixels = NULL;

static void wl_send(const void* data, size_t len, int pass_fd) {
    struct iovec iov = { (void*)data, len };
    struct msghdr m;
    memset(&m, 0, sizeof(m));
    m.msg_iov = &iov; m.msg_iovlen = 1;
    uint8_t cbuf[32];
    if (pass_fd >= 0) {
        memset(cbuf, 0, sizeof(cbuf));
        struct cmsghdr* cm = (struct cmsghdr*)cbuf;
        cm->cmsg_len = CMSG_LEN(sizeof(int));
        cm->cmsg_level = SOL_SOCKET; cm->cmsg_type = SCM_RIGHTS;
        memcpy(CMSG_DATA(cm), &pass_fd, sizeof(int));
        m.msg_control = cbuf; m.msg_controllen = CMSG_SPACE(sizeof(int));
    }
    sendmsg(g_wsock, &m, 0);
}

static void wl_bind(uint32_t name, const char* iface, uint32_t ver, uint32_t nid) {
    uint32_t sl = (uint32_t)strlen(iface) + 1, sp = (sl + 3U) & ~3U;
    uint32_t tot = 24 + sp;
    uint8_t buf[128] = {0};
    uint32_t* w = (uint32_t*)buf;
    w[0] = g_reg_id; w[1] = (tot << 16) | 0; w[2] = name; w[3] = sl;
    memcpy(buf + 16, iface, sl);
    *(uint32_t*)(buf + 16 + sp) = ver;
    *(uint32_t*)(buf + 20 + sp) = nid;
    wl_send(buf, tot, -1);
}

static void wl_set_title(const char* title) {
    uint32_t sl = (uint32_t)strlen(title) + 1, sp = (sl + 3U) & ~3U, tot = 12 + sp;
    uint8_t buf[128] = {0};
    uint32_t* w = (uint32_t*)buf;
    w[0] = g_tl_id; w[1] = (tot << 16) | 2; w[2] = sl;
    memcpy(buf + 12, title, sl);
    wl_send(buf, tot, -1);
}

static void wl_commit_frame(void) {
    if (!g_pixels || !g_buf_id) return;
    render_ui(g_pixels);
    uint32_t ma[5] = { g_surf_id, (20U << 16) | 1U, g_buf_id, 0, 0 };
    uint32_t md[6] = { g_surf_id, (24U << 16) | 2U, 0, 0, WIN_W, WIN_H };
    uint32_t mc[2] = { g_surf_id, (8U << 16) | 6U };
    wl_send(ma, sizeof(ma), -1);
    wl_send(md, sizeof(md), -1);
    wl_send(mc, sizeof(mc), -1);
    g_dirty = 0;
}

static char evdev_to_ascii(uint32_t k, int sh) {
    static const char lo[59] =
        "\0\0""1234567890-=\b\tqwertyuiop[]\n\0asdfghjkl;'`\0\\zxcvbnm,./\0*\0 ";
    static const char hi[59] =
        "\0\0!@#$%^&*()_+\b\tQWERTYUIOP{}\n\0ASDFGHJKL:\"~\0|ZXCVBNM<>?\0*\0 ";
    if (k >= 58) return 0;
    return sh ? hi[k] : lo[k];
}

static void try_start_login(void) {
    if (!g_api_id_str[0] || !g_api_hash_str[0]) {
        snprintf(g_status, sizeof(g_status), "Please enter api_id and api_hash first!");
        return;
    }
    if (g_login_mode == 1 && !g_phone_str[0]) {
        snprintf(g_status, sizeof(g_status), "Please enter your phone number (e.g. +7...)");
        return;
    }
    save_config();
    g_start_net = 1;
    g_state = STATE_CONNECTING;
}

static void handle_key(uint32_t key, uint32_t state) {
    if (key == 42 || key == 54) { g_shift_down = (state != 0); return; }
    if (state != 1) return;
    if (key == 1) { g_closed = 1; return; } // ESC

    pthread_mutex_lock(&g_lock);
    char ch = evdev_to_ascii(key, g_shift_down);
    if (g_state == STATE_SETUP) {
        int max_fields = g_login_mode == 1 ? 4 : 3;
        char* dst = g_api_id_str;
        size_t cap = sizeof(g_api_id_str);
        if (g_setup_field == 1)      { dst = g_api_hash_str; cap = sizeof(g_api_hash_str); }
        else if (g_setup_field == 2) { dst = g_proxy_str;    cap = sizeof(g_proxy_str); }
        else if (g_setup_field == 3) { dst = g_phone_str;    cap = sizeof(g_phone_str); }
        size_t l = strlen(dst);

        if (key == 15) { g_setup_field = (g_setup_field + 1) % max_fields; } // TAB
        else if (key == 14) { if (l > 0) dst[l - 1] = '\0'; }                // Backspace
        else if (key == 28) { try_start_login(); }                           // Enter
        else if (ch >= 32 && ch <= 126 && l + 1 < cap) {
            dst[l] = ch; dst[l + 1] = '\0';
        }
        g_dirty = 1;
    } else if (g_state == STATE_QR) {
        if (key == 31) { g_state = STATE_SETUP; g_dirty = 1; } // S
    } else if (g_state == STATE_CODE) {
        size_t l = strlen(g_code_str);
        if (key == 31) { g_state = STATE_SETUP; }
        else if (key == 14) { if (l > 0) g_code_str[l - 1] = '\0'; }
        else if (key == 28 && l > 0) { g_code_submit = 1; }
        else if (ch >= '0' && ch <= '9' && l + 1 < sizeof(g_code_str)) {
            g_code_str[l] = ch; g_code_str[l + 1] = '\0';
        }
        g_dirty = 1;
    } else if (g_state == STATE_ERROR) {
        if (key == 19) { g_start_net = 1; g_state = STATE_CONNECTING; g_dirty = 1; } // R
        if (key == 31) { g_state = STATE_SETUP; g_dirty = 1; }                       // S
    } else if (g_state == STATE_CHATS) {
        size_t l = strlen(g_msg_input);
        if (key == 14) { if (l > 0) g_msg_input[l - 1] = '\0'; }
        else if (key == 28 && l > 0) {
            snprintf(g_send_pending, sizeof(g_send_pending), "%s", g_msg_input);
            g_msg_input[0] = '\0';
        } else if (ch >= 32 && ch <= 126 && l + 1 < sizeof(g_msg_input)) {
            g_msg_input[l] = ch; g_msg_input[l + 1] = '\0';
        }
        g_dirty = 1;
    }
    pthread_mutex_unlock(&g_lock);
}

static void handle_click(int x, int y) {
    pthread_mutex_lock(&g_lock);
    if (g_state == STATE_SETUP) {
        int by = g_login_mode == 1 ? 364 : 308;
        if (y >= 64 && y <= 96) {
            if (x >= 40 && x <= 230) { g_login_mode = 0; if (g_setup_field == 3) g_setup_field = 0; }
            else if (x >= 240 && x <= 430) { g_login_mode = 1; }
        } else if (y >= 120 && y <= 162) g_setup_field = 0;
        else if (y >= 180 && y <= 222)   g_setup_field = 1;
        else if (y >= 240 && y <= 282)   g_setup_field = 2;
        else if (g_login_mode == 1 && y >= 300 && y <= 342) g_setup_field = 3;
        else if (y >= by && y <= by + 36 && x >= 40 && x <= 280) try_start_login();
        g_dirty = 1;
    } else if (g_state == STATE_CODE) {
        if (y >= 230 && y <= 266 && x >= 40 && x <= 220 && g_code_str[0]) {
            g_code_submit = 1; g_dirty = 1;
        }
    } else if (g_state == STATE_CHATS) {
        if (x < 220 && y >= 74) {
            int idx = (y - 74) / 32;
            if (idx >= 0 && idx < g_dialog_count) {
                g_sel_dialog = idx;
                g_reload_hist = 1;
                g_dirty = 1;
            }
        } else if (x >= WIN_W - 86 && y >= 50 && y <= 78) {
            g_reload_hist = 1;
            g_dirty = 1;
        }
    }
    pthread_mutex_unlock(&g_lock);
}

static void wl_on_event(uint32_t obj, uint16_t op, const uint8_t* pay, uint32_t len) {
    const uint32_t* w = (const uint32_t*)pay;
    if (obj == g_reg_id && op == 0 && len >= 12) {
        uint32_t name = w[0], sl = w[1], sp = (sl + 3U) & ~3U;
        if (8 + sp + 4 <= len) {
            const char* iface = (const char*)(pay + 8);
            uint32_t ver = *(const uint32_t*)(pay + 8 + sp);
            if (!strcmp(iface, "wl_compositor")) { g_comp_n = name; g_comp_v = ver < 4 ? ver : 4; }
            else if (!strcmp(iface, "wl_shm"))   { g_shm_n  = name; }
            else if (!strcmp(iface, "xdg_wm_base")) { g_xdg_n = name; g_xdg_v = ver < 2 ? ver : 2; }
            else if (!strcmp(iface, "wl_seat"))  { g_seat_n = name; g_seat_v = ver < 5 ? ver : 5; }
        }
    } else if (obj == g_sync_id && op == 0) { g_sync_done = 1; }
    else if (obj == g_xdg_id && op == 0 && len >= 4) {
        uint32_t m[3] = { g_xdg_id, (12U << 16) | 3U, w[0] }; wl_send(m, sizeof(m), -1);
    } else if (obj == g_xs_id && op == 0 && len >= 4) {
        uint32_t m[3] = { g_xs_id, (12U << 16) | 4U, w[0] }; wl_send(m, sizeof(m), -1);
        g_configured = 1;
    } else if (obj == g_tl_id && op == 1) { g_closed = 1; }
    else if (obj == g_seat_id && op == 0 && len >= 4) {
        if ((w[0] & 1) && !g_ptr_id) { g_ptr_id = g_next_id++; uint32_t m[3] = { g_seat_id, (12U << 16) | 0, g_ptr_id }; wl_send(m, sizeof(m), -1); }
        if ((w[0] & 2) && !g_kbd_id) { g_kbd_id = g_next_id++; uint32_t m[3] = { g_seat_id, (12U << 16) | 1, g_kbd_id }; wl_send(m, sizeof(m), -1); }
    } else if (obj == g_ptr_id) {
        if (op == 0 && len >= 16) { g_px_x = (int32_t)w[2] >> 8; g_px_y = (int32_t)w[3] >> 8; }
        else if (op == 2 && len >= 12) { g_px_x = (int32_t)w[1] >> 8; g_px_y = (int32_t)w[2] >> 8; }
        else if (op == 3 && len >= 16 && w[2] == 272 && w[3] == 1) handle_click(g_px_x, g_px_y);
    } else if (obj == g_kbd_id && op == 3 && len >= 16) {
        handle_key(w[2], w[3]);
    }
}

static uint8_t g_rx[8192];
static uint32_t g_rx_len = 0;

static void wl_pump(int timeout_ms) {
    struct pollfd pfd = { g_wsock, POLLIN, 0 };
    if (poll(&pfd, 1, timeout_ms) <= 0) return;
    struct iovec iov = { g_rx + g_rx_len, sizeof(g_rx) - g_rx_len };
    struct msghdr m; memset(&m, 0, sizeof(m));
    m.msg_iov = &iov; m.msg_iovlen = 1;
    ssize_t n = recvmsg(g_wsock, &m, 0);
    if (n <= 0) { g_closed = 1; return; }
    g_rx_len += (uint32_t)n;
    uint32_t pos = 0;
    while (pos + 8 <= g_rx_len) {
        uint32_t obj = *(const uint32_t*)(g_rx + pos);
        uint32_t hdr = *(const uint32_t*)(g_rx + pos + 4);
        uint16_t op = (uint16_t)(hdr & 0xFFFFU), sz = (uint16_t)(hdr >> 16);
        if (sz < 8 || pos + sz > g_rx_len) break;
        wl_on_event(obj, op, g_rx + pos + 8, (uint32_t)(sz - 8));
        pos += sz;
    }
    if (pos > 0) { memmove(g_rx, g_rx + pos, g_rx_len - pos); g_rx_len -= pos; }
}

int main(void) {
    init_paths();
    load_config();

    const char* rt = getenv("XDG_RUNTIME_DIR"); if (!rt) rt = "/run/user/0";
    const char* wd = getenv("WAYLAND_DISPLAY"); if (!wd) wd = "wayland-0";
    struct sockaddr_un sa; memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    snprintf(sa.sun_path, sizeof(sa.sun_path), "%s/%s", rt, wd);

    g_wsock = socket(AF_UNIX, SOCK_STREAM, 0);
    if (g_wsock < 0 || connect(g_wsock, (struct sockaddr*)&sa, sizeof(sa)) < 0) {
        fprintf(stderr, "overGram: failed to connect to Wayland (%s)\n", sa.sun_path);
        return 1;
    }

    g_reg_id  = g_next_id++; uint32_t mr[3] = { 1, (12U << 16) | 1U, g_reg_id };  wl_send(mr, sizeof(mr), -1);
    g_sync_id = g_next_id++; uint32_t ms[3] = { 1, (12U << 16) | 0U, g_sync_id }; wl_send(ms, sizeof(ms), -1);
    while (!g_sync_done && !g_closed) wl_pump(200);

    g_comp_id = g_next_id++; wl_bind(g_comp_n, "wl_compositor", g_comp_v, g_comp_id);
    g_shm_id  = g_next_id++; wl_bind(g_shm_n,  "wl_shm",        1,        g_shm_id);
    g_xdg_id  = g_next_id++; wl_bind(g_xdg_n,  "xdg_wm_base",   g_xdg_v,  g_xdg_id);
    if (g_seat_n) { g_seat_id = g_next_id++; wl_bind(g_seat_n, "wl_seat", g_seat_v, g_seat_id); }

    g_surf_id = g_next_id++; uint32_t m1[3] = { g_comp_id, (12U << 16) | 0U, g_surf_id }; wl_send(m1, sizeof(m1), -1);
    g_xs_id   = g_next_id++; uint32_t m2[4] = { g_xdg_id,  (16U << 16) | 2U, g_xs_id, g_surf_id }; wl_send(m2, sizeof(m2), -1);
    g_tl_id   = g_next_id++; uint32_t m3[3] = { g_xs_id,   (12U << 16) | 1U, g_tl_id }; wl_send(m3, sizeof(m3), -1);
    wl_set_title("overGram - Telegram MTProto 2.0");
    uint32_t mc[2] = { g_surf_id, (8U << 16) | 6U }; wl_send(mc, sizeof(mc), -1);
    while (!g_configured && !g_closed) wl_pump(200);

    uint32_t stride = WIN_W * 4, bsz = stride * WIN_H;
    int mfd = (int)syscall(SYS_memfd_create, "overgram", 0);
    if (mfd < 0 || ftruncate(mfd, bsz) < 0) {
        fprintf(stderr, "overGram: memfd/ftruncate failed\n");
        return 1;
    }
    g_pixels = (uint32_t*)mmap(NULL, bsz, PROT_READ | PROT_WRITE, MAP_SHARED, mfd, 0);
    if (g_pixels == MAP_FAILED) {
        fprintf(stderr, "overGram: mmap failed\n");
        return 1;
    }

    g_pool_id = g_next_id++; uint32_t mp[4] = { g_shm_id, (16U << 16) | 0U, g_pool_id, bsz }; wl_send(mp, sizeof(mp), mfd);
    g_buf_id  = g_next_id++; uint32_t mb[8] = { g_pool_id, (32U << 16) | 0U, g_buf_id, 0, WIN_W, WIN_H, stride, 1 }; wl_send(mb, sizeof(mb), -1);

    wl_commit_frame();

    pthread_t nth;
    pthread_create(&nth, NULL, net_thread_fn, NULL);

    while (!g_closed) {
        wl_pump(60);
        if (g_dirty) wl_commit_frame();
    }

    close(mfd);
    close(g_wsock);
    return 0;
}
