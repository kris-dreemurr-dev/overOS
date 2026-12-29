// overweb.c — Native HTTPS/HTTP Web Browser shell for overOS
#include "net_tls.h"
#include "html_engine.h"
#include "common/ovos.h"
#include "libui/ui.h"
#include "libgfx/png.h"
#include "libgfx/bmp.h"
#include "libgfx/libgfx_ll.h"
#include "libui/libui_ll.h"

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#include "libc/libc_ll.h"
static libc_t g_libc;
#include <stdarg.h>
static int (*web_format)(char*, size_t, const char*, va_list);
int vsnprintf(char *s, size_t n, const char *fmt, va_list args) {
    return web_format(s, n, fmt, args);
}
int snprintf(char *s, size_t n, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    int len = web_format(s, n, fmt, args);
    va_end(args);
    return len;
}
void web_init(void);
uint64_t web_ticks(void){return ov_ms();}
double web_epoch(void){
    ov_rtc_t t={0};
    if(ov_rtc(&t)<0||t.month<1||t.month>12)return ov_ms();
    int y=2000+t.year,days=0;
    for(int i=1970;i<y;i++)days+=365+(i%4==0);
    static const int months[]={31,28,31,30,31,30,31,31,30,31,30,31};
    for(int m=1;m<t.month;m++)days+=months[m-1]+(m==2&&y%4==0);
    return (((days+t.day-1)*24.0+t.hour)*60+t.min)*60000+t.sec*1000;
}
int js_ok(void);
int js_errors(void);
void web_abort(void) {
  ov_exit(1);
  for (;;) {
  }
}
long __isoc23_strtol(const char *s, char **end, int base) {
  return g_libc.strtol(s, end, base);
}
long web_strtol(const char *s, char **end, int base) __asm__("strtol");
long web_strtol(const char *s, char **end, int base) {
  return g_libc.strtol(s, end, base);
}
int strncmp(const char *a, const char *b, size_t n) {
  return g_libc.strncmp(a, b, n);
}
char *strcpy(char *a, const char *b) { return g_libc.strcpy(a, b); }

void* web_malloc(uint64_t sz)              { return g_libc.malloc(sz); }
void* web_calloc(uint64_t n, uint64_t sz)  { return g_libc.calloc(n, sz); }
void* web_realloc(void* p, uint64_t sz)    { return g_libc.realloc(p, sz); }
void  web_free(void* p)                    { g_libc.free(p); }


static const uint16_t icon_web_16[16] = {
    0x07E0, 0x1818, 0x25A4, 0x45A2, 0x45A2, 0xFFFF, 0x85A1, 0x85A1,
    0x85A1, 0x85A1, 0xFFFF, 0x45A2, 0x45A2, 0x25A4, 0x1818, 0x07E0
};

// ---- Minimal freestanding libc ----
void* memcpy(void* d, const void* s, size_t n) {
    uint8_t* dp = (uint8_t*)d;
    const uint8_t* sp = (const uint8_t*)s;
    for (size_t i = 0; i < n; i++) dp[i] = sp[i];
    return d;
}
void* memmove(void* d, const void* s, size_t n) {
    uint8_t* dp = (uint8_t*)d;
    const uint8_t* sp = (const uint8_t*)s;
    if (dp < sp) { for (size_t i = 0; i < n; i++) dp[i] = sp[i]; }
    else if (dp > sp) { for (size_t i = n; i > 0; i--) dp[i - 1] = sp[i - 1]; }
    return d;
}
void* memset(void* d, int c, size_t n) {
    uint8_t* dp = (uint8_t*)d;
    for (size_t i = 0; i < n; i++) dp[i] = (uint8_t)c;
    return d;
}
int memcmp(const void* a, const void* b, size_t n) {
    const uint8_t* pa = (const uint8_t*)a, *pb = (const uint8_t*)b;
    for (size_t i = 0; i < n; i++) if (pa[i] != pb[i]) return (int)pa[i] - (int)pb[i];
    return 0;
}
int strcmp(const char* a, const char* b) {
    while (*a && *a == *b) { a++; b++; }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}
size_t strlen(const char* s) { size_t n = 0; while (s && s[n]) n++; return n; }
char* strchr(const char* s, int c) {
    if (!s) return NULL;
    while (*s) { if (*s == (char)c) return (char*)s; s++; }
    return (c == 0) ? (char*)s : NULL;
}
char* strrchr(const char* s, int c) {
    if (!s) return NULL;
    const char* last = NULL;
    while (*s) { if (*s == (char)c) last = s; s++; }
    return (c == 0) ? (char*)s : (char*)last;
}
char* strstr(const char* hay, const char* needle) {
    size_t nl = strlen(needle);
    if (!nl) return (char*)hay;
    for (; *hay; hay++) {
        if (*hay == *needle && strncmp(hay, needle, nl) == 0) return (char*)hay;
    }
    return NULL;
}

static void scpy(char* d, const char* s, int max) {
    int i = 0;
    if (s) while (s[i] && i < max - 1) { d[i] = s[i]; i++; }
    d[i] = '\0';
}

static int hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void url_decode_display(const char* src, char* dst, int max) {
    int j = 0;
    for (int i = 0; src[i] && j < max - 1; i++) {
        if (src[i] == '%' && src[i + 1] && src[i + 2]) {
            int hi = hex_nibble(src[i + 1]);
            int lo = hex_nibble(src[i + 2]);
            if (hi >= 0 && lo >= 0) {
                dst[j++] = (char)((hi << 4) | lo);
                i += 2;
                continue;
            }
        }
        dst[j++] = src[i];
    }
    dst[j] = '\0';
}

// Распаковывает обёртку DuckDuckGo (/l/?uddg=https%3A%2F%2F...&rut=...) в прямой URL
static void unwrap_ddg_redirect(char* url, int max) {
    char* u = strstr(url, "duckduckgo.com/l/");
    if (!u) return;
    char* p = strstr(u, "uddg=");
    if (!p) return;
    p += 5;
    char enc[512];
    int i = 0;
    while (p[i] && p[i] != '&' && i < (int)sizeof(enc) - 1) {
        enc[i] = p[i];
        i++;
    }
    enc[i] = '\0';
    if (i > 0) url_decode_display(enc, url, max);
}

// ---- Мостик к libui ----
void web_ui_fill(ui_win_t* w, int x, int y, int bw, int bh, uint32_t col) { ui_fill(w, x, y, bw, bh, col); }
void web_ui_text(ui_win_t* w, int x, int y, const char* s, uint32_t col) { ui_text(w, x, y, s, col); }
int  web_ui_text_width(const char* s) { return ui_text_width(s); }
int  web_ui_textbox(ui_win_t* w, int x, int y, int bw, char* buf, int max) { return ui_textbox(w, x, y, bw, buf, max); }
int  web_ui_button(ui_win_t* w, int x, int y, int bw, int bh, const char* label) { return ui_button(w, x, y, bw, bh, label); }
int  web_ui_button_accent(ui_win_t* w, int x, int y, int bw, int bh, const char* label) { return ui_button_accent(w, x, y, bw, bh, label); }

// ---- Кэш и отрисовка PNG/BMP ----
#define MAX_WEB_IMGS   8
#define IMG_PX_POOL    (1024 * 512)
#define IMG_RAW_MAX    262144
#define PNG_SCRATCH_SZ (512 * 512 * 5)

typedef struct {
    char     url[384];
    int      w, h;
    int      has_alpha;
    uint32_t px_off;
} web_img_t;

static web_img_t s_imgs[MAX_WEB_IMGS];
static int       s_img_count = 0;
static uint32_t  s_img_px_pool[IMG_PX_POOL];
static uint32_t  s_img_px_used = 0;
static uint8_t   s_img_raw[IMG_RAW_MAX];
static uint8_t   s_png_scratch[PNG_SCRATCH_SZ];
static uint64_t  s_img_budget_start = 0;

static void web_img_clear(void) {
    s_img_count        = 0;
    s_img_px_used      = 0;
    s_img_budget_start = ov_ms();
}

static int ext_is_unsupported(const char* url) {
    const char* end = url;
    while (*end && *end != '?' && *end != '#') end++;
    const char* dot = end;
    while (dot > url && dot[-1] != '.' && dot[-1] != '/') dot--;
    if (dot <= url || dot[-1] != '.') return 0;
    int len = (int)(end - dot);
    char ext[8];
    if (len <= 0 || len >= 8) return 0;
    for (int i = 0; i < len; i++) {
        char c = dot[i];
        ext[i] = (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
    }
    ext[len] = '\0';
    return (strcmp(ext, "svg") == 0 || strcmp(ext, "jpg") == 0 ||
    strcmp(ext, "jpeg") == 0 || strcmp(ext, "webp") == 0 ||
    strcmp(ext, "gif") == 0 || strcmp(ext, "ico") == 0);
}

int web_img_load(const char* url, int* out_w, int* out_h) {
    if (!url || !url[0]) return -1;

    for (int i = 0; i < s_img_count; i++) {
        if (strcmp(s_imgs[i].url, url) == 0) {
            if (out_w) *out_w = s_imgs[i].w;
            if (out_h) *out_h = s_imgs[i].h;
            return i;
        }
    }

    // Мгновенно пропускаем форматы, которые libgfx не декодирует, и следим за бюджетом времени (4 сек)
    if (ext_is_unsupported(url)) return -1;
    if (s_img_count >= MAX_WEB_IMGS) return -1;
    if (s_img_budget_start && (ov_ms() - s_img_budget_start) > 4000) return -1;

    uint32_t avail_px = IMG_PX_POOL - s_img_px_used;
    if (avail_px < 1024) return -1;

    http_resp_t resp;
    if (http_fetch(url, (char*)s_img_raw, IMG_RAW_MAX, &resp, NULL) != 0) return -1;
    if (resp.body_len < 16) return -1;

    uint32_t* dst = &s_img_px_pool[s_img_px_used];
    int iw = 0, ih = 0, has_alpha = 0;

    if (s_img_raw[0] == 0x89 && s_img_raw[1] == 'P' &&
        s_img_raw[2] == 'N'  && s_img_raw[3] == 'G') {
        png_info_t info;
    if (png_decode(s_img_raw, (uint32_t)resp.body_len, dst, avail_px,
        s_png_scratch, sizeof(s_png_scratch), &info) != PNG_OK) {
        return -1;
        }
        iw = info.w; ih = info.h; has_alpha = info.has_alpha;
        } else if (s_img_raw[0] == 'B' && s_img_raw[1] == 'M') {
            bmp_info_t bi;
            if (bmp_decode(s_img_raw, (uint32_t)resp.body_len, dst, avail_px, &bi) != BMP_OK) {
                return -1;
            }
            iw = bi.w; ih = bi.h; has_alpha = 0;
        } else {
            return -1;
        }

        if (iw <= 0 || ih <= 0 || (uint32_t)iw * (uint32_t)ih > avail_px) return -1;

        int id = s_img_count++;
    scpy(s_imgs[id].url, url, sizeof(s_imgs[id].url));
    s_imgs[id].w         = iw;
    s_imgs[id].h         = ih;
    s_imgs[id].has_alpha = has_alpha;
    s_imgs[id].px_off    = s_img_px_used;
    s_img_px_used += (uint32_t)iw * (uint32_t)ih;

    if (out_w) *out_w = iw;
    if (out_h) *out_h = ih;
    return id;
}

void web_img_draw(ui_win_t* w, int img_id, int x, int y, int draw_w, int draw_h, int vp_top, int vp_bot) {
    if (img_id < 0 || img_id >= s_img_count || draw_w <= 0 || draw_h <= 0) return;
    web_img_t* im = &s_imgs[img_id];
    uint32_t* fb = ui_pixels(w);
    if (!fb) return;

    int ww = ui_width(w);
    const uint32_t* src = &s_img_px_pool[im->px_off];

    for (int dy = 0; dy < draw_h; dy++) {
        int py = y + dy;
        if (py < vp_top || py >= vp_bot) continue;
        int sy = (dy * im->h) / draw_h;
        if (sy >= im->h) sy = im->h - 1;

        const uint32_t* srow = &src[(uint32_t)sy * (uint32_t)im->w];
        uint32_t* drow = &fb[py * ww];

        for (int dx = 0; dx < draw_w; dx++) {
            int px = x + dx;
            if (px < 0 || px >= ww - 10) continue;
            int sx = (dx * im->w) / draw_w;
            if (sx >= im->w) sx = im->w - 1;

            uint32_t c = srow[sx];
            if (!im->has_alpha) { drow[px] = 0xFF000000U | (c & 0x00FFFFFFU); continue; }
            uint32_t a = c >> 24;
            if (a == 255) { drow[px] = 0xFF000000U | (c & 0x00FFFFFFU); continue; }
            if (a == 0) continue;

            uint32_t bg = drow[px];
            uint32_t r = (((c >> 16) & 0xFF) * a + ((bg >> 16) & 0xFF) * (255 - a)) / 255;
            uint32_t g = (((c >> 8)  & 0xFF) * a + ((bg >> 8)  & 0xFF) * (255 - a)) / 255;
            uint32_t b = ((c & 0xFF)         * a + (bg & 0xFF)         * (255 - a)) / 255;
            drow[px] = 0xFF000000U | (r << 16) | (g << 8) | b;
        }
    }
}

// ---- Browser state ----
static char s_html_buf[524288];
static int  s_html_len        = 0;
static int  s_page_errors;
static int  s_last_ww         = 0;
static char s_url_bar[512]    = "https://www.google.com";
static char s_search_box[256] = "";
static char s_cur_url[512]    = "";
static char s_status[160]     = "Ready (DNS + TCP + BearSSL TLS 1.2)";
static int  s_is_https = 1;
static int  s_on_home  = 1;

#define HIST_MAX 32
static char s_hist[HIST_MAX][512];
static int  s_hist_len = 0;
static int  s_hist_pos = -1;

static ui_win_t* s_win = NULL;

// Реальная запись файла в ФС overOS через сисколлы ядра (18=create, 10=open, 13=write, 12=close)
static int ov_save_file_impl(const char* path, const char* data, int len) {
    ov_sc(18, (uint64_t)path, 0, 0); // создаём файл, если его ещё нет
    int fd = ov_open(path, OV_O_WRONLY);
    if (fd < 0) return -1;
    int off = 0;
    while (off < len) {
        int64_t wr = ov_write(fd, data + off, (size_t)(len - off));
        if (wr <= 0) break;
        off += (int)wr;
    }
    ov_close(fd);
    return (off > 0) ? 0 : -1;
}

static void save_current_page(void) {
    if (s_on_home || s_html_len <= 0) {
        scpy(s_status, "Save: nothing loaded yet", sizeof(s_status));
        return;
    }

    char path[256];
    scpy(path, "/home/kris/", sizeof(path));
    int pi = (int)strlen(path);

    const char* p = s_cur_url;
    if (memcmp(p, "https://", 8) == 0) p += 8;
        else if (memcmp(p, "http://", 7) == 0) p += 7;

            int start_pi = pi;
    while (*p && *p != '/' && *p != '?' && *p != ':' && pi < 230) {
        char c = *p++;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-')
            path[pi++] = c;
        else
            path[pi++] = '_';
    }
    if (pi == start_pi) {
        const char* def = "page";
        while (*def) path[pi++] = *def++;
    }
    const char* ext = ".html";
    while (*ext && pi < 255) path[pi++] = *ext++;
    path[pi] = '\0';

    if (ov_save_file_impl(path, s_html_buf, s_html_len) >= 0) {
        scpy(s_status, "Saved: ", sizeof(s_status));
        int l = (int)strlen(s_status);
        scpy(s_status + l, path, (int)sizeof(s_status) - l);
    } else {
        // Запасной путь в корень /, если нет папки /home/kris
        const char* fname = strrchr(path, '/');
        char root_path[128];
        scpy(root_path, fname ? fname : "/page.html", sizeof(root_path));
        if (ov_save_file_impl(root_path, s_html_buf, s_html_len) >= 0) {
            scpy(s_status, "Saved: ", sizeof(s_status));
            int l = (int)strlen(s_status);
            scpy(s_status + l, root_path, (int)sizeof(s_status) - l);
        } else {
            scpy(s_status, "Save failed (check FS permissions)", sizeof(s_status));
        }
    }
}

static void set_status_live(const char* msg) {
    scpy(s_status, msg, sizeof(s_status));
    if (!s_win) return;
    if (ui_begin(s_win, 0)) {
        int ww = ui_width(s_win), wh = ui_height(s_win);
        ui_fill(s_win, 0, wh - 24, ww, 24, 0xFF181B22);
        ui_text(s_win, 10, wh - 19, s_status, 0xFF66CCFF);
        ui_end(s_win);
    }
}

static const char demo_page[] =
    "<!doctype html><title>Welcome to overWeb</title>"
    "<style>body{margin:0;background:#f3f6fa;color:#192f45}"
    "header{background:#173651;color:white;padding:28px}"
    "main{margin:24px}.row{display:flex}section{flex:1;background:white;"
    "padding:20px;margin:6px;border-top:4px solid #14857e}"
    "a{color:#145ac4}p{line-height:24px}"
    "@media(max-width:620px){.row{display:block}}</style>"
    "<header><h1>overWeb / litehtml</h1>Локальная страница браузера</header>"
    "<main><div class=row><section><h2>Проверка вёрстки</h2>"
    "<p>Сузьте окно до 620 пикселей. Блоки встанут друг под другом.</p>"
    "</section><section><h2>Сеть</h2><p>Для перехода по ссылке нужен интернет.</p>"
    "<a href='https://example.com/'>Открыть example.com</a></section></div>"
    "<p>Для страниц с формами нажмите litehtml на панели. Повторное нажатие вернёт новый движок.</p>"
    "<p>Сертификаты HTTPS не проверяются. Не вводите пароли и платёжные данные.</p><p id=js>JavaScript inactive</p></main>"
    "<script>document.addEventListener('DOMContentLoaded',function(){"
    "document.getElementById('js').textContent='Duktape JS: 6 x 7 = '+(6*7);"
    "document.title='overWeb + Duktape';});</script>";

static void navigate_to(const char* raw_input, int push_hist) {
    char target[512];
    while (*raw_input == ' ') raw_input++;
    if (!*raw_input) return;

    int has_space = (strchr(raw_input, ' ') != NULL);
    int has_dot   = (strchr(raw_input, '.') != NULL);
    int has_proto = (!strncmp(raw_input, "http://", 7) || !strncmp(raw_input, "https://", 8));
    int demo = !strcmp(raw_input, "about:demo");

    if (demo) {
        scpy(target, "about:demo", sizeof(target));
    } else if (has_space || (!has_dot && !has_proto)) {
        char enc[256];
        url_encode(raw_input, enc, sizeof(enc));
        scpy(target, "https://lite.duckduckgo.com/lite/?q=", sizeof(target));
        int l = (int)strlen(target);
        scpy(target + l, enc, (int)sizeof(target) - l);
    } else if (!has_proto) {
        scpy(target, "https://", sizeof(target));
        int l = (int)strlen(target);
        scpy(target + l, raw_input, (int)sizeof(target) - l);
    } else {
        scpy(target, raw_input, sizeof(target));
    }

    unwrap_ddg_redirect(target, sizeof(target));

    s_on_home = 0;
    web_img_clear();
    url_decode_display(target, s_url_bar, sizeof(s_url_bar));
    scpy(s_cur_url, target, sizeof(s_cur_url));

    http_resp_t resp = {0};
    int r = 0;
    if (demo) {
        scpy(s_html_buf, demo_page, sizeof(s_html_buf));
        scpy(resp.final_url, target, sizeof(resp.final_url));
        resp.body_len = sizeof(demo_page) - 1;
        resp.status_code = 200;
    } else {
        r = http_fetch(target, s_html_buf, (int)sizeof(s_html_buf), &resp, set_status_live);
    }
    s_is_https = resp.is_https;
    scpy(s_cur_url, resp.final_url, sizeof(s_cur_url));
    url_decode_display(resp.final_url, s_url_bar, sizeof(s_url_bar));

    if (r == 0) {
        s_html_len = resp.body_len;
        int ww = s_win ? ui_width(s_win) : 1000;
        s_last_ww = ww;
        set_status_live("Parsing HTML & loading images...");
        s_img_budget_start = ov_ms();
        browser_parse(s_html_buf, s_cur_url, ww);

        scpy(s_status, demo ? "Local " : resp.is_https ? "HTTPS (unverified) " : "HTTP ", sizeof(s_status));
        int l = (int)strlen(s_status);
        int code = resp.status_code;
        s_status[l++] = (char)('0' + (code / 100) % 10);
        s_status[l++] = (char)('0' + (code / 10) % 10);
        s_status[l++] = (char)('0' + (code % 10));
        scpy(s_status + l, " | Loaded ", (int)sizeof(s_status) - l);
        l = (int)strlen(s_status);
        int kb = (resp.body_len + 1023) / 1024;
        if (kb >= 100) s_status[l++] = (char)('0' + (kb / 100) % 10);
        if (kb >= 10)  s_status[l++] = (char)('0' + (kb / 10) % 10);
        s_status[l++] = (char)('0' + (kb % 10));
        scpy(s_status + l, " KB — ", (int)sizeof(s_status) - l);
        l = (int)strlen(s_status);
        if (!legacy_mode) {
            snprintf(s_status+l, sizeof(s_status)-l, "JS %d ok, %d failed | ",js_ok(),js_errors());
            l = (int)strlen(s_status);
        }
        s_page_errors = js_errors();
        scpy(s_status + l, browser_title(), (int)sizeof(s_status) - l);

        if (push_hist && s_hist_pos + 1 < HIST_MAX) {
            s_hist_pos++;
            scpy(s_hist[s_hist_pos], s_cur_url, 512);
            s_hist_len = s_hist_pos + 1;
        }
    } else {
        s_html_len = 0;
        browser_reset();
        html_set_error(
            "Failed to load page",
            resp.error,
            "Tip: make sure overOS has internet access via gateway 192.168.0.1 and latest net.drv (TCP)."
        );
        scpy(s_status, resp.error, sizeof(s_status));
    }
}

int main(void) {
    if (libc_load(&g_libc) < 0 || libgfx_bind() < 0 || libui_bind() < 0) ov_exit(1);
    OV_BIND(g_libc.lib, web_format, "vsnprintf");
    if (!web_format) ov_exit(1);
    web_init();
    ui_app_id("overweb");
    s_win = ui_open("overWeb — Internet Browser (HTTPS/TLS 1.2)", 1040, 680, icon_web_16, WP_FLAG_RESIZABLE);
    if (!s_win) ov_exit(1);

    browser_reset();

    while (ui_begin(s_win, 30)) {
        int ww      = ui_width(s_win);
        int wh      = ui_height(s_win);
        int mx      = ui_mouse_x(s_win);
        int my      = ui_mouse_y(s_win);
        int clicked = ui_mouse_clicked(s_win);
        int wheel   = ui_scroll(s_win);

        if (!s_on_home && s_html_len > 0 && s_last_ww != 0 && ww != s_last_ww) {
            s_last_ww = ww;
            browser_relayout(ww);
        }

        ui_fill(s_win, 0, 0, ww, wh, 0xFF1E222A);

        // Top toolbar
        ui_fill(s_win, 0, 0, ww, 44, 0xFF252A34);
        if (ui_button(s_win, 8, 8, 32, 28, "<")) {
            if (s_hist_pos > 0) { s_hist_pos--; navigate_to(s_hist[s_hist_pos], 0); }
        }
        if (ui_button(s_win, 44, 8, 32, 28, ">")) {
            if (s_hist_pos + 1 < s_hist_len) { s_hist_pos++; navigate_to(s_hist[s_hist_pos], 0); }
        }
        if (ui_button(s_win, 80, 8, 32, 28, "R")) {
            if (!s_on_home && s_cur_url[0]) navigate_to(s_cur_url, 0);
        }
        if (ui_button(s_win, 116, 8, 48, 28, "Home")) {
            s_on_home = 1;
            scpy(s_status, "overWeb Start Page — DNS + TCP + BearSSL TLS 1.2", sizeof(s_status));
        }

        int url_x = 172;
        int url_w = ww - url_x - 144;
        if (url_w < 120) url_w = 120;
        if (ui_textbox(s_win, url_x, 8, url_w, s_url_bar, sizeof(s_url_bar))) {
            navigate_to(s_url_bar, 1);
        }
        if (ui_button_accent(s_win, url_x + url_w + 6, 8, 56, 28, "Go")) {
            navigate_to(s_url_bar, 1);
        }
        if (ui_button(s_win, url_x + url_w + 68, 8, 66, 28, "Save")) {
            save_current_page();
        }

        // Bookmarks bar
        ui_fill(s_win, 0, 44, ww, 30, 0xFF1F232C);
        ui_fill(s_win, 0, 73, ww, 1, 0xFF333946);
        if (ui_button(s_win, 10, 47, 84, 22, "Google"))
            navigate_to("https://www.google.com", 1);
        if (ui_button(s_win, 100, 47, 118, 22, "DuckDuckGo"))
            navigate_to("https://lite.duckduckgo.com/lite/", 1);
        if (ui_button(s_win, 224, 47, 110, 22, "Wikipedia"))
            navigate_to("https://ru.wikipedia.org/wiki/Half-Life", 1);
        if (ui_button(s_win, 340, 47, 96, 22, "Example"))
            navigate_to("https://example.com", 1);

        if (ui_button(s_win, 442, 47, 130, 22, legacy_mode ? "Forms (classic)" : "litehtml")) {
            legacy_mode = !legacy_mode;
            if (!s_on_home && s_html_len > 0) browser_parse(s_html_buf, s_cur_url, ww);
        }
        if (ui_button(s_win, 578, 47, 86, 22, "Demo"))
            navigate_to("about:demo", 1);

        int vp_top = 74;
        int vp_bot = wh - 24;

        if (s_on_home) {
            int cx = ww / 2;
            int cy = vp_top + 90;
            ui_text(s_win, cx - 80, cy, "overWeb", 0xFF66B3FF);
            ui_text(s_win, cx - 195, cy + 28, "litehtml  |  HTTPS certificates are not verified", 0xFF9AA4B2);
            int sbx = cx - 220;
            if (sbx < 20) sbx = 20;
            if (ui_textbox(s_win, sbx, cy + 64, 360, s_search_box, sizeof(s_search_box))) {
                navigate_to(s_search_box, 1);
            }
            if (ui_button_accent(s_win, sbx + 368, cy + 64, 80, 28, "Search")) {
                if (s_search_box[0]) navigate_to(s_search_box, 1);
            }
            ui_text(s_win, sbx, cy + 112, "Quick launch:", 0xFF8892A0);
            if (ui_button(s_win, sbx, cy + 136, 130, 30, "Google.com"))
                navigate_to("https://www.google.com", 1);
            if (ui_button(s_win, sbx + 140, cy + 136, 150, 30, "Search: overOS"))
                navigate_to("overOS operating system", 1);
            if (ui_button(s_win, sbx + 300, cy + 136, 148, 30, "Wikipedia RU"))
                navigate_to("https://ru.wikipedia.org/wiki/Linux", 1);
        } else {
            const char* clicked_href = browser_render(s_win, vp_top, vp_bot, ww, mx, my, clicked, wheel);
            if (clicked_href) navigate_to(clicked_href, 1);
            else if (!legacy_mode && s_html_len>0 && js_errors()!=s_page_errors) {
                s_page_errors=js_errors();
                snprintf(s_status,sizeof s_status,"%s | JS %d ok, %d failed | %s",
                         s_is_https?"HTTPS (unverified)":"Page",js_ok(),s_page_errors,browser_title());
            }
        }

        // Bottom status bar
        ui_fill(s_win, 0, vp_bot, ww, 24, 0xFF181B22);
        const char* hover_url = s_on_home ? NULL : browser_hover();
        if (hover_url && hover_url[0]) {
            ui_text(s_win, 10, vp_bot + 5, hover_url, 0xFFA3D5FF);
        } else {
            ui_text(s_win, 10, vp_bot + 5, s_status, 0xFFEBCB8B);
        }

        ui_end(s_win);
    }

    ui_close(s_win);
    browser_reset(); libc_unload(&g_libc);
    ov_exit(0);
    return 0;
}
