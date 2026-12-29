// html_engine.c — Dynamic DOM Tree + Light Theme + Flexbox/Float/Fixed + Textarea + Rounded CSS Buttons
#include "html_engine.h"
#include "css_engine.h"
#include "net_tls.h"

#include <stdint.h>
#include <stddef.h>
#include <string.h>

extern void  web_ui_fill(ui_win_t* w, int x, int y, int bw, int bh, uint32_t col);
extern void  web_ui_text(ui_win_t* w, int x, int y, const char* s, uint32_t col);
extern int   web_ui_text_width(const char* s);
extern int   web_ui_textbox(ui_win_t* w, int x, int y, int bw, char* buf, int max);
extern int   web_ui_button(ui_win_t* w, int x, int y, int bw, int bh, const char* label);
extern int   web_img_load(const char* url, int* out_w, int* out_h);
extern void  web_img_draw(ui_win_t* w, int img_id, int x, int y, int draw_w, int draw_h, int vp_top, int vp_bot);

extern void* web_malloc(uint64_t sz);
extern void* web_calloc(uint64_t n, uint64_t sz);
extern void* web_realloc(void* p, uint64_t sz);
extern void  web_free(void* p);

enum {
    R_TEXT = 0,
    R_LINK,
    R_BOX,
    R_HR,
    R_INPUT,
    R_BUTTON,
    R_CHECKBOX,
    R_IMG,
    R_IMG_BADGE
};

typedef struct {
    uint8_t     type;
    uint8_t     heading;
    uint8_t     left_bar;
    uint8_t     no_underline;
    uint8_t     is_fixed_bottom;
    int16_t     fixed_bottom_off;
    int16_t     border_radius;
    int         x, y, w, h;
    uint32_t    color;
    uint32_t    bg_color;
    uint32_t    border_color;
    char*       text;
    uint8_t     own_text;
    const char* href;
    dom_node_t* node;
} render_item_t;

static dom_node_t*    s_doc       = NULL;
static render_item_t* s_items     = NULL;
static int            s_item_cnt  = 0;
static int            s_item_cap  = 0;

static char           s_base_url[512]   = "";
static char           s_page_title[128] = "overWeb Browser";
static char           s_nav_buf[1024];
static const char*    s_hover_url       = NULL;
static int            s_total_height    = 20;
static int            s_scroll_y        = 0;
static uint32_t       s_page_bg         = 0xFFFFFFFFU;

static char to_lo(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }

static void scpy(char* d, const char* s, int max) {
    if (!d || max <= 0) return;
    int i = 0;
    if (s) while (s[i] && i < max - 1) { d[i] = s[i]; i++; }
    d[i] = '\0';
}

static void scat(char* d, const char* s, int max) {
    if (!d || !s || max <= 0) return;
    int l = (int)strlen(d);
    int i = 0;
    while (s[i] && l < max - 1) d[l++] = s[i++];
    d[l] = '\0';
}

static int ci_eq(const char* a, const char* b) {
    if (!a || !b) return 0;
    int i = 0;
    while (a[i] && b[i]) {
        if (to_lo(a[i]) != to_lo(b[i])) return 0;
        i++;
    }
    return a[i] == '\0' && b[i] == '\0';
}

static int ci_eq_n(const char* a, const char* b, int n) {
    for (int i = 0; i < n; i++) {
        if (!a[i] || !b[i] || to_lo(a[i]) != to_lo(b[i])) return 0;
    }
    return 1;
}

static char* dup_str(const char* s) {
    if (!s || !s[0]) return NULL;
    size_t len = strlen(s);
    char* p = (char*)web_malloc(len + 1);
    if (!p) return NULL;
    memcpy(p, s, len + 1);
    return p;
}

static char* dup_str_n(const char* s, size_t n) {
    if (!s || n == 0) return NULL;
    char* p = (char*)web_malloc(n + 1);
    if (!p) return NULL;
    memcpy(p, s, n);
    p[n] = '\0';
    return p;
}

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int encode_utf8(uint32_t cp, char* out) {
    if (cp < 0x80)    { out[0] = (char)cp; return 1; }
    if (cp < 0x800)   { out[0] = (char)(0xC0|(cp>>6)); out[1] = (char)(0x80|(cp&0x3F)); return 2; }
    if (cp < 0x10000) { out[0] = (char)(0xE0|(cp>>12)); out[1] = (char)(0x80|((cp>>6)&0x3F)); out[2] = (char)(0x80|(cp&0x3F)); return 3; }
    out[0] = ' '; return 1;
}

static int decode_entity_utf8(const char* p, char* out, int* out_len) {
    if (memcmp(p, "&amp;", 5) == 0)    { out[0] = '&';  *out_len = 1; return 5; }
    if (memcmp(p, "&lt;", 4) == 0)     { out[0] = '<';  *out_len = 1; return 4; }
    if (memcmp(p, "&gt;", 4) == 0)     { out[0] = '>';  *out_len = 1; return 4; }
    if (memcmp(p, "&quot;", 6) == 0)   { out[0] = '"';  *out_len = 1; return 6; }
    if (memcmp(p, "&nbsp;", 6) == 0)   { out[0] = ' ';  *out_len = 1; return 6; }
    if (memcmp(p, "&#39;", 5) == 0)    { out[0] = '\''; *out_len = 1; return 5; }
    if (memcmp(p, "&apos;", 6) == 0)   { out[0] = '\''; *out_len = 1; return 6; }
    if (memcmp(p, "&copy;", 6) == 0)   { *out_len = encode_utf8(0x00A9, out); return 6; }
    if (memcmp(p, "&reg;", 5) == 0)    { *out_len = encode_utf8(0x00AE, out); return 5; }
    if (memcmp(p, "&mdash;", 7) == 0)  { *out_len = encode_utf8(0x2014, out); return 7; }
    if (memcmp(p, "&ndash;", 7) == 0)  { *out_len = encode_utf8(0x2013, out); return 7; }
    if (memcmp(p, "&laquo;", 7) == 0)  { *out_len = encode_utf8(0x00AB, out); return 7; }
    if (memcmp(p, "&raquo;", 7) == 0)  { *out_len = encode_utf8(0x00BB, out); return 7; }
    if (memcmp(p, "&bull;", 6) == 0)   { *out_len = encode_utf8(0x2022, out); return 6; }
    if (memcmp(p, "&hellip;", 8) == 0) { *out_len = encode_utf8(0x2026, out); return 8; }
    if (p[1] == '#') {
        uint32_t val = 0; int i = 2;
        if (p[2] == 'x' || p[2] == 'X') {
            i = 3;
            while (p[i] && p[i] != ';' && i < 10) { int v = hex_val(p[i++]); if (v >= 0) val = (val << 4) | (uint32_t)v; }
        } else {
            while (p[i] >= '0' && p[i] <= '9' && i < 10) val = val * 10 + (uint32_t)(p[i++] - '0');
        }
        if (p[i] == ';' && val >= 32) { *out_len = encode_utf8(val, out); return i + 1; }
    }
    out[0] = *p; *out_len = 1; return 1;
}

static void fill_rounded_rect(ui_win_t* w, int x, int y, int bw, int bh, int r, uint32_t col) {
    if (bw <= 0 || bh <= 0) return;
    if (r <= 1 || bw < 6 || bh < 6) { web_ui_fill(w, x, y, bw, bh, col); return; }
    if (r > bh / 2) r = bh / 2;
    if (r > bw / 2) r = bw / 2;
    if (r > 12) r = 12;

    web_ui_fill(w, x, y + r, bw, bh - 2 * r, col);
    for (int dy = 0; dy < r; dy++) {
        int inset = (r - dy) / 2;
        if (dy == 0 && r >= 4) inset = r - 1;
        else if (dy == 1 && r >= 6) inset = r / 2;
        web_ui_fill(w, x + inset, y + dy, bw - 2 * inset, 1, col);
        web_ui_fill(w, x + inset, y + bh - 1 - dy, bw - 2 * inset, 1, col);
    }
}

static void dom_free_tree(dom_node_t* n) {
    while (n) {
        dom_node_t* next = n->next_sibling;
        if (n->first_child) dom_free_tree(n->first_child);
        if (n->text)        web_free(n->text);
        if (n->id)          web_free(n->id);
        if (n->cls)         web_free(n->cls);
        if (n->href)        web_free(n->href);
        if (n->src)         web_free(n->src);
        if (n->alt)         web_free(n->alt);
        if (n->style_attr)  web_free(n->style_attr);
        if (n->input_type)  web_free(n->input_type);
        if (n->input_name)  web_free(n->input_name);
        if (n->form_action) web_free(n->form_action);
        if (n->input_buf)   web_free(n->input_buf);
        web_free(n);
        n = next;
    }
}

static void render_list_clear(void) {
    if (s_items) {
        for (int i = 0; i < s_item_cnt; i++) {
            if (s_items[i].own_text && s_items[i].text) web_free(s_items[i].text);
        }
        web_free(s_items);
        s_items = NULL;
    }
    s_item_cnt = 0;
    s_item_cap = 0;
}

static render_item_t* render_push(void) {
    if (s_item_cnt >= s_item_cap) {
        int ncap = s_item_cap ? s_item_cap * 2 : 256;
        render_item_t* ni = (render_item_t*)web_realloc(s_items, (uint64_t)ncap * sizeof(render_item_t));
        if (!ni) return NULL;
        s_items = ni;
        s_item_cap = ncap;
    }
    render_item_t* it = &s_items[s_item_cnt++];
    memset(it, 0, sizeof(*it));
    return it;
}

static dom_node_t* dom_new_node(int is_text, const char* tag) {
    dom_node_t* n = (dom_node_t*)web_calloc(1, sizeof(dom_node_t));
    if (!n) return NULL;
    n->is_text = (uint8_t)is_text;
    n->img_id  = -1;
    if (tag) scpy(n->tag, tag, sizeof(n->tag));
    return n;
}

static void dom_append(dom_node_t* parent, dom_node_t* child) {
    if (!parent || !child) return;
    child->parent = parent;
    if (!parent->first_child) parent->first_child = parent->last_child = child;
    else { parent->last_child->next_sibling = child; parent->last_child = child; }
}

// ============================================================================
// HTML Парсер -> DOM
// ============================================================================
static void extract_attr(const char* tag_full, const char* attr, char* out, int max) {
    out[0] = '\0';
    int alen = (int)strlen(attr);
    for (const char* p = tag_full; *p; p++) {
        if (ci_eq_n(p, attr, alen) && (p == tag_full || p[-1] == ' ' || p[-1] == '\t' || p[-1] == '\n' || p[-1] == '\r')) {
            const char* v = p + alen;
            while (*v == ' ' || *v == '\t') v++;
            if (*v != '=') continue;
            v++;
            while (*v == ' ' || *v == '\t') v++;
            char q = 0;
            if (*v == '"' || *v == '\'') q = *v++;
            int oi = 0;
            while (*v && oi < max - 4) {
                if (q ? (*v == q) : (*v == ' ' || *v == '>' || *v == '\t' || *v == '\n' || *v == '\r')) break;
                if (*v == '&') {
                    char u[4]; int ul = 0;
                    int adv = decode_entity_utf8(v, u, &ul);
                    for (int k = 0; k < ul && oi < max - 1; k++) out[oi++] = u[k];
                    v += adv;
                } else {
                    out[oi++] = *v++;
                }
            }
            out[oi] = '\0';
            return;
        }
    }
}

static int has_bool_attr(const char* tag_full, const char* attr) {
    int alen = (int)strlen(attr);
    for (const char* p = tag_full; *p; p++) {
        if (ci_eq_n(p, attr, alen) && (p == tag_full || p[-1] == ' ' || p[-1] == '\t' || p[-1] == '\n')) {
            char next = p[alen];
            if (next == '\0' || next == ' ' || next == '>' || next == '/' || next == '=') return 1;
        }
    }
    return 0;
}

static int is_void_tag(const char* t) {
    return ci_eq(t, "br") || ci_eq(t, "hr") || ci_eq(t, "img") || ci_eq(t, "input") ||
           ci_eq(t, "meta") || ci_eq(t, "link") || ci_eq(t, "area") || ci_eq(t, "base") ||
           ci_eq(t, "col") || ci_eq(t, "embed") || ci_eq(t, "source") || ci_eq(t, "wbr") ||
           t[0] == '!';
}

static void flush_text_node(dom_node_t* cur, char* buf, int* len) {
    if (*len <= 0) return;
    buf[*len] = '\0';
    dom_node_t* tn = dom_new_node(1, NULL);
    if (tn) {
        tn->text = dup_str_n(buf, (size_t)*len);
        dom_append(cur, tn);
    }
    *len = 0;
}

static void dom_build_from_html(const char* html, const char* base_url) {
    s_doc = dom_new_node(0, "document");
    if (!s_doc) return;

    dom_node_t* cur = s_doc;
    char tbuf[1024];
    int tlen = 0;
    int in_script = 0, in_style = 0, in_title = 0;
    const char* style_start = NULL;
    char title_buf[128]; int title_len = 0;

    const char* p = html;
    while (*p) {
        if (*p == '<') {
            if (!in_script && !in_style && !in_title) flush_text_node(cur, tbuf, &tlen);

            if (p[1] == '!' && p[2] == '-' && p[3] == '-') {
                const char* end = strstr(p + 4, "-->");
                p = end ? (end + 3) : (p + 4);
                continue;
            }
            const char* gt = strchr(p + 1, '>');
            if (!gt) break;

            const char* tp = p + 1;
            int closing = 0;
            if (*tp == '/') { closing = 1; tp++; }
            while (*tp == ' ') tp++;
            char tname[20]; int ti = 0;
            while (tp < gt && *tp != ' ' && *tp != '\t' && *tp != '\n' && *tp != '\r' && *tp != '/' && ti < 19) {
                tname[ti++] = to_lo(*tp++);
            }
            tname[ti] = '\0';

            if (ci_eq(tname, "script")) { in_script = !closing; p = gt + 1; continue; }
            if (ci_eq(tname, "style")) {
                if (!closing) { in_style = 1; style_start = gt + 1; }
                else {
                    if (in_style && style_start && p > style_start) {
                        css_parse_stylesheet(style_start, (int)(p - style_start));
                    }
                    in_style = 0; style_start = NULL;
                }
                p = gt + 1; continue;
            }
            if (ci_eq(tname, "title")) {
                in_title = !closing;
                if (closing && title_len > 0) {
                    title_buf[title_len] = '\0';
                    scpy(s_page_title, title_buf, sizeof(s_page_title));
                }
                p = gt + 1; continue;
            }
            if (in_script || in_style || !tname[0] || tname[0] == '!') { p = gt + 1; continue; }

            if (!closing) {
                if (ci_eq(tname, "li") && ci_eq(cur->tag, "li") && cur->parent) cur = cur->parent;
                if (ci_eq(tname, "p") && ci_eq(cur->tag, "p") && cur->parent) cur = cur->parent;

                char tag_copy[768];
                int tl = (int)(gt - p);
                if (tl >= (int)sizeof(tag_copy)) tl = (int)sizeof(tag_copy) - 1;
                memcpy(tag_copy, p, (size_t)tl); tag_copy[tl] = '\0';

                dom_node_t* el = dom_new_node(0, tname);
                if (el) {
                    char attr[384];
                    extract_attr(tag_copy, "id", attr, sizeof(attr));
                    if (attr[0]) el->id = dup_str(attr);
                    extract_attr(tag_copy, "class", attr, sizeof(attr));
                    if (attr[0]) el->cls = dup_str(attr);
                    extract_attr(tag_copy, "style", attr, sizeof(attr));
                    if (attr[0]) el->style_attr = dup_str(attr);

                    if (has_bool_attr(tag_copy, "hidden") && !el->style_attr) {
                        el->style_attr = dup_str("display:none");
                    }

                    extract_attr(tag_copy, "align", attr, sizeof(attr));
                    if (attr[0] && !el->style_attr) {
                        if (ci_eq(attr, "center")) el->style_attr = dup_str("text-align:center");
                        else if (ci_eq(attr, "right")) el->style_attr = dup_str("text-align:right");
                    }

                    if (ci_eq(tname, "a")) {
                        extract_attr(tag_copy, "href", attr, sizeof(attr));
                        if (attr[0] && attr[0] != '#' && !ci_eq_n(attr, "javascript:", 11)) {
                            char res[512];
                            url_resolve(base_url, attr, res, sizeof(res));
                            el->href = dup_str(res);
                        }
                    } else if (ci_eq(tname, "img")) {
                        extract_attr(tag_copy, "src", attr, sizeof(attr));
                        if (attr[0] && !ci_eq_n(attr, "data:", 5)) {
                            char res[512];
                            url_resolve(base_url, attr, res, sizeof(res));
                            el->src = dup_str(res);
                            int iw = 0, ih = 0;
                            el->img_id = (int16_t)web_img_load(res, &iw, &ih);
                            el->img_w  = (int16_t)iw;
                            el->img_h  = (int16_t)ih;
                        }
                        extract_attr(tag_copy, "alt", attr, sizeof(attr));
                        if (attr[0]) el->alt = dup_str(attr);
                    } else if (ci_eq(tname, "form")) {
                        extract_attr(tag_copy, "action", attr, sizeof(attr));
                        char res[512];
                        if (attr[0]) url_resolve(base_url, attr, res, sizeof(res));
                        else scpy(res, base_url ? base_url : "", sizeof(res));
                        el->form_action = dup_str(res);
                    } else if (ci_eq(tname, "input")) {
                        extract_attr(tag_copy, "type", attr, sizeof(attr));
                        el->input_type = dup_str(attr[0] ? attr : "text");
                        extract_attr(tag_copy, "name", attr, sizeof(attr));
                        if (attr[0]) el->input_name = dup_str(attr);
                        extract_attr(tag_copy, "value", attr, sizeof(attr));
                        if (attr[0]) el->text = dup_str(attr);
                        el->checked = (uint8_t)has_bool_attr(tag_copy, "checked");
                        if (!ci_eq(el->input_type, "hidden") && !ci_eq(el->input_type, "submit") &&
                            !ci_eq(el->input_type, "button") && !ci_eq(el->input_type, "checkbox") &&
                            !ci_eq(el->input_type, "radio")) {
                            el->input_buf = (char*)web_calloc(1, 256);
                            if (el->input_buf && el->text) scpy(el->input_buf, el->text, 256);
                        }
                    } else if (ci_eq(tname, "textarea")) {
                        extract_attr(tag_copy, "name", attr, sizeof(attr));
                        if (attr[0]) el->input_name = dup_str(attr);
                        el->input_type = dup_str("text");
                        el->input_buf  = (char*)web_calloc(1, 256);
                    }

                    dom_append(cur, el);
                    int self_close = (gt > p + 1 && gt[-1] == '/') || is_void_tag(tname);
                    if (!self_close) cur = el;
                }
            } else {
                dom_node_t* anc = cur;
                while (anc && anc != s_doc) {
                    if (ci_eq(anc->tag, tname)) { cur = anc->parent ? anc->parent : s_doc; break; }
                    anc = anc->parent;
                }
            }
            p = gt + 1;
            continue;
        }

        if (in_script || in_style) { p++; continue; }

        char u[4]; int ul = 0;
        if (*p == '&') p += decode_entity_utf8(p, u, &ul);
        else { u[0] = *p++; ul = 1; }

        if (in_title) {
            for (int k = 0; k < ul && title_len < 126; k++) {
                char c = u[k];
                if (c == '\r' || c == '\n' || c == '\t') c = ' ';
                title_buf[title_len++] = c;
            }
            continue;
        }

        int is_pre = ci_eq(cur->tag, "pre");
        for (int k = 0; k < ul; k++) {
            char c = u[k];
            if (!is_pre) {
                if (c == '\r' || c == '\n' || c == '\t') c = ' ';
                if (c == ' ' && (tlen == 0 || tbuf[tlen - 1] == ' ')) continue;
            } else if (c == '\r') continue;
            if (tlen < (int)sizeof(tbuf) - 2) tbuf[tlen++] = c;
        }
        if (tlen >= (int)sizeof(tbuf) - 8) flush_text_node(cur, tbuf, &tlen);
    }
    if (!in_script && !in_style && !in_title) flush_text_node(cur, tbuf, &tlen);
}

// ============================================================================
// Layout Engine (Flow + Box Model + Flexbox + Float + Fixed)
// ============================================================================
typedef struct {
    int left, right;
    int cur_x, cur_y;
    int line_h;
    int line_start;
    int align;
} flow_t;

static int approx_w(const char* s) {
    int w = web_ui_text_width(s);
    if (w > 0) return w;
    int chars = 0;
    for (const unsigned char* p = (const unsigned char*)s; *p; p++) {
        if ((*p & 0xC0) != 0x80) chars++;
    }
    return chars * 8;
}

static void flow_finish_line(flow_t* fl, int extra_gap) {
    if (s_item_cnt > fl->line_start) {
        int min_x = 100000, max_x = 0;
        for (int i = fl->line_start; i < s_item_cnt; i++) {
            if (s_items[i].type == R_BOX) continue;
            if (s_items[i].x < min_x) min_x = s_items[i].x;
            if (s_items[i].x + s_items[i].w > max_x) max_x = s_items[i].x + s_items[i].w;
        }
        if (max_x > min_x) {
            int line_w = max_x - min_x;
            int avail  = fl->right - fl->left;
            int shift  = 0;
            if (fl->align == ALIGN_CENTER && line_w < avail) shift = (avail - line_w) / 2 - (min_x - fl->left);
            else if (fl->align == ALIGN_RIGHT && line_w < avail) shift = (avail - line_w) - (min_x - fl->left);
            if (shift > 0) {
                for (int i = fl->line_start; i < s_item_cnt; i++) {
                    if (s_items[i].type != R_BOX) s_items[i].x += shift;
                }
            }
            fl->cur_y += (fl->line_h > 0 ? fl->line_h : 20);
        }
    }
    fl->cur_y += extra_gap;
    fl->cur_x = fl->left;
    fl->line_h = 0;
    fl->line_start = s_item_cnt;
}

static void flow_emit_text(flow_t* fl, const char* txt, const computed_style_t* st, dom_node_t* node) {
    if (!txt || !txt[0]) return;
    fl->align = st->align;
    int lh = st->heading ? 26 : 20;
    uint32_t fg = css_ensure_contrast(st->color, st->bg_color ? st->bg_color : s_page_bg);

    const char* p = txt;
    while (*p) {
        int avail = fl->right - fl->cur_x;
        if (avail < 48) { flow_finish_line(fl, 0); avail = fl->right - fl->cur_x; }

        char chunk[256];
        int clen = 0;
        const char* last_sp_src = NULL;
        int last_sp_len = 0;

        while (*p && clen < 248) {
            if (*p == '\n') { p++; break; }
            unsigned char lead = (unsigned char)*p;
            int seq = 1;
            if ((lead & 0xE0) == 0xC0) seq = 2;
            else if ((lead & 0xF0) == 0xE0) seq = 3;
            else if ((lead & 0xF8) == 0xF0) seq = 4;

            for (int k = 0; k < seq && *p && clen < 250; k++) chunk[clen++] = *p++;
            chunk[clen] = '\0';

            if (seq == 1 && chunk[clen - 1] == ' ') { last_sp_src = p; last_sp_len = clen; }
            if (approx_w(chunk) > avail) {
                if (last_sp_len > 0) { chunk[last_sp_len] = '\0'; p = last_sp_src; clen = last_sp_len; }
                else if (clen > seq) { clen -= seq; p -= seq; chunk[clen] = '\0'; }
                break;
            }
        }

        if (clen > 0) {
            render_item_t* it = render_push();
            if (it) {
                it->type         = st->is_link ? R_LINK : R_TEXT;
                it->heading      = st->heading;
                it->no_underline = st->no_underline;
                it->x            = fl->cur_x;
                it->y            = fl->cur_y;
                it->w            = approx_w(chunk);
                it->h            = lh;
                it->color        = fg;
                it->bg_color     = st->bg_color;
                it->text         = dup_str(chunk);
                it->own_text     = 1;
                it->href         = st->link_href;
                it->node         = node;
                fl->cur_x += it->w;
                if (lh > fl->line_h) fl->line_h = lh;
            }
        }
        if (*p) flow_finish_line(fl, 0);
    }
}

static void collect_button_text(dom_node_t* n, char* out, int max) {
    for (dom_node_t* c = n->first_child; c; c = c->next_sibling) {
        if (c->is_text && c->text) scat(out, c->text, max);
        else collect_button_text(c, out, max);
    }
}

static void layout_dom_node(dom_node_t* n, flow_t* fl) {
    if (!n || n->style.display == DISP_NONE) return;

    if (n->is_text) {
        flow_emit_text(fl, n->text, &n->style, n);
        return;
    }

    if (ci_eq(n->tag, "br")) { flow_finish_line(fl, 0); return; }

    if (ci_eq(n->tag, "hr")) {
        flow_finish_line(fl, 6);
        render_item_t* it = render_push();
        if (it) {
            it->type = R_HR; it->x = fl->left; it->y = fl->cur_y;
            it->w = fl->right - fl->left; it->h = 10; it->color = 0xFFDADCE0U;
        }
        fl->cur_y += 12;
        fl->line_start = s_item_cnt;
        return;
    }

    if (ci_eq(n->tag, "img")) {
        fl->align = n->style.align;
        if (n->img_id >= 0 && n->img_w > 0 && n->img_h > 0) {
            int max_w = fl->right - fl->left;
            int dw = n->img_w, dh = n->img_h;
            if (dw > max_w && max_w > 32) { dh = (dh * max_w) / dw; dw = max_w; }
            if (fl->cur_x > fl->left && fl->cur_x + dw > fl->right) flow_finish_line(fl, 0);
            render_item_t* it = render_push();
            if (it) {
                it->type = R_IMG; it->x = fl->cur_x; it->y = fl->cur_y;
                it->w = dw; it->h = dh + 6; it->href = n->style.link_href; it->node = n;
                fl->cur_x += dw + 6;
                if (it->h > fl->line_h) fl->line_h = it->h;
            }
        } else if (n->alt && n->alt[0]) {
            char badge[112];
            scpy(badge, "[IMG: ", sizeof(badge)); scat(badge, n->alt, sizeof(badge)); scat(badge, "]", sizeof(badge));
            int bw = approx_w(badge) + 12;
            if (fl->cur_x > fl->left && fl->cur_x + bw > fl->right) flow_finish_line(fl, 0);
            render_item_t* it = render_push();
            if (it) {
                it->type = R_IMG_BADGE; it->x = fl->cur_x; it->y = fl->cur_y;
                it->w = bw; it->h = 22; it->color = n->style.is_link ? 0xFF1A73E8U : 0xFF5F6368U;
                it->bg_color = 0xFFF1F3F4U; it->text = dup_str(badge); it->own_text = 1;
                it->href = n->style.link_href; it->node = n;
                fl->cur_x += bw + 6;
                if (22 > fl->line_h) fl->line_h = 22;
            }
        }
        return;
    }

    if (ci_eq(n->tag, "input") || ci_eq(n->tag, "textarea")) {
        if (!n->input_type || ci_eq(n->input_type, "hidden")) return;
        fl->align = n->style.align;
        if (ci_eq(n->input_type, "submit") || ci_eq(n->input_type, "button")) {
            const char* lbl = (n->text && n->text[0]) ? n->text : "Submit";
            int bw = approx_w(lbl) + 28; if (bw < 90) bw = 90;
            if (fl->cur_x > fl->left && fl->cur_x + bw > fl->right) flow_finish_line(fl, 4);
            render_item_t* it = render_push();
            if (it) {
                it->type          = R_BUTTON;
                it->x             = fl->cur_x;
                it->y             = fl->cur_y + 2;
                it->w             = bw;
                it->h             = 34;
                it->bg_color      = n->style.bg_color ? n->style.bg_color : 0xFFF8F9FAU;
                it->color         = css_ensure_contrast(n->style.color ? n->style.color : 0xFF3C4043U, it->bg_color);
                it->border_color  = n->style.border_color ? n->style.border_color : 0xFFDADCE0U;
                it->border_radius = n->style.border_radius > 0 ? n->style.border_radius : 4;
                it->text          = dup_str(lbl);
                it->own_text      = 1;
                it->node          = n;
                fl->cur_x += bw + 12;
                if (38 > fl->line_h) fl->line_h = 38;
            }
        } else if (ci_eq(n->input_type, "checkbox") || ci_eq(n->input_type, "radio")) {
            if (fl->cur_x > fl->left && fl->cur_x + 26 > fl->right) flow_finish_line(fl, 0);
            render_item_t* it = render_push();
            if (it) {
                it->type = R_CHECKBOX; it->x = fl->cur_x; it->y = fl->cur_y;
                it->w = 24; it->h = 22; it->node = n;
                fl->cur_x += 28;
                if (22 > fl->line_h) fl->line_h = 22;
            }
        } else if (n->input_buf) {
            int bw = 420, avail = fl->right - fl->left - 20;
            if (bw > avail) bw = avail;
            if (fl->cur_x > fl->left && fl->cur_x + bw > fl->right) flow_finish_line(fl, 4);
            render_item_t* it = render_push();
            if (it) {
                it->type = R_INPUT; it->x = fl->cur_x; it->y = fl->cur_y + 2;
                it->w = bw; it->h = 36; it->node = n;
                fl->cur_x += bw + 10;
                if (40 > fl->line_h) fl->line_h = 40;
            }
        }
        return;
    }

    if (ci_eq(n->tag, "button")) {
        char lbl[64]; lbl[0] = '\0';
        collect_button_text(n, lbl, sizeof(lbl));
        if (!lbl[0]) scpy(lbl, "Button", sizeof(lbl));
        int bw = approx_w(lbl) + 28; if (bw < 90) bw = 90;
        fl->align = n->style.align;
        if (fl->cur_x > fl->left && fl->cur_x + bw > fl->right) flow_finish_line(fl, 4);
        render_item_t* it = render_push();
        if (it) {
            it->type          = R_BUTTON;
            it->x             = fl->cur_x;
            it->y             = fl->cur_y + 2;
            it->w             = bw;
            it->h             = 34;
            it->bg_color      = n->style.bg_color ? n->style.bg_color : 0xFFF8F9FAU;
            it->color         = css_ensure_contrast(n->style.color ? n->style.color : 0xFF3C4043U, it->bg_color);
            it->border_color  = n->style.border_color ? n->style.border_color : 0xFFDADCE0U;
            it->border_radius = n->style.border_radius > 0 ? n->style.border_radius : 4;
            it->text          = dup_str(lbl);
            it->own_text      = 1;
            it->node          = n;
            fl->cur_x += bw + 12;
            if (38 > fl->line_h) fl->line_h = 38;
        }
        return;
    }

    int is_inline_block = (n->style.display == DISP_INLINE_BLOCK);
    int is_block = (n->style.display == DISP_BLOCK || n->style.display == DISP_FLEX);
    int is_flex_row = (n->style.display == DISP_FLEX && n->style.flex_dir == FLEX_ROW);
    int saved_left = fl->left, saved_right = fl->right;
    int box_idx = -1;
    int items_before_box = s_item_cnt;

    if (is_block) {
        flow_finish_line(fl, n->style.margin_top);
        fl->left += n->style.margin_left;

        int avail = fl->right - fl->left;
        int box_w = avail;
        if (n->style.width > 0 && n->style.width < box_w) box_w = n->style.width;
        if (n->style.max_width > 0 && n->style.max_width < box_w) box_w = n->style.max_width;
        if (n->style.margin_auto && box_w < avail) {
            fl->left += (avail - box_w) / 2;
        }
        fl->right = fl->left + box_w;
        fl->align = n->style.align;

        if (n->style.float_mode == FLOAT_RIGHT) fl->align = ALIGN_RIGHT;

        if (is_flex_row) {
            if (n->style.justify == JUSTIFY_CENTER) fl->align = ALIGN_CENTER;
            else if (n->style.justify == JUSTIFY_END) fl->align = ALIGN_RIGHT;
        }

        if (n->style.bg_color || n->style.border_color) {
            render_item_t* bx = render_push();
            if (bx) {
                box_idx = s_item_cnt - 1;
                bx->type          = R_BOX;
                bx->x             = fl->left;
                bx->y             = fl->cur_y;
                bx->w             = fl->right - fl->left;
                bx->h             = 0;
                bx->bg_color      = n->style.bg_color;
                bx->border_color  = n->style.border_color;
                bx->border_radius = n->style.border_radius;
                bx->left_bar      = n->style.left_bar;
            }
        }
        fl->left  += n->style.pad_left;
        fl->right -= n->style.pad_right;
        if (fl->right - fl->left < 120) {
            fl->left  = saved_left;
            fl->right = saved_right;
        }
        fl->cur_x  = fl->left;
        fl->cur_y += n->style.pad_top;
        fl->line_start = s_item_cnt;
    }

    if (ci_eq(n->tag, "li")) {
        char bul[5] = { (char)0xE2, (char)0x80, (char)0xA2, ' ', '\0' };
        flow_emit_text(fl, bul, &n->style, n);
    }
    if (ci_eq(n->tag, "td") || ci_eq(n->tag, "th")) {
        if (fl->cur_x > fl->left) fl->cur_x += 10;
        if (fl->cur_x > fl->right - 120) flow_finish_line(fl, 0);
    }

    int gap = is_flex_row ? (n->style.gap > 0 ? n->style.gap : 10) : 0;
    for (dom_node_t* ch = n->first_child; ch; ch = ch->next_sibling) {
        if (is_flex_row && !ch->is_text && ch->style.display == DISP_BLOCK) {
            ch->style.display = DISP_INLINE;
        }
        layout_dom_node(ch, fl);
        if (is_flex_row && fl->cur_x > fl->left) fl->cur_x += gap;
    }

    if (is_block) {
        flow_finish_line(fl, n->style.pad_bot);
        int block_end_y = fl->cur_y;
        if (box_idx >= 0) {
            int bh = block_end_y - s_items[box_idx].y;
            int has_content = (s_item_cnt > items_before_box + 1);
            s_items[box_idx].h = (has_content && bh > 4) ? bh : 0;
        }

        if (n->style.position == POS_FIXED && n->style.has_bottom) {
            int block_h = block_end_y - (box_idx >= 0 ? s_items[box_idx].y : fl->cur_y);
            if (block_h < 28) block_h = 28;
            for (int k = items_before_box; k < s_item_cnt; k++) {
                s_items[k].is_fixed_bottom  = 1;
                s_items[k].fixed_bottom_off = (int16_t)(n->style.bottom_val + (block_end_y - s_items[k].y));
            }
        }

        fl->cur_y += n->style.margin_bot;
        fl->left  = saved_left;
        fl->right = saved_right;
        fl->cur_x = fl->left;
    } else if (is_inline_block || ci_eq(n->tag, "a") || ci_eq(n->tag, "span")) {
        if (fl->cur_x > fl->left) fl->cur_x += 10;
    }
}

// ============================================================================
// Отправка HTML-формы по DOM
// ============================================================================
static void collect_form_fields(dom_node_t* n, int* has_q) {
    if (!n) return;
    if (!n->is_text && (ci_eq(n->tag, "input") || ci_eq(n->tag, "textarea")) && n->input_name && n->input_name[0]) {
        const char* val = NULL;
        if (ci_eq(n->input_type, "hidden")) val = n->text ? n->text : "";
        else if (ci_eq(n->input_type, "checkbox") || ci_eq(n->input_type, "radio")) {
            if (n->checked) val = (n->text && n->text[0]) ? n->text : "on";
        } else if (n->input_buf) {
            val = n->input_buf;
        }
        if (val) {
            scat(s_nav_buf, *has_q ? "&" : "?", sizeof(s_nav_buf));
            *has_q = 1;
            char enc[256];
            url_encode(n->input_name, enc, sizeof(enc));
            scat(s_nav_buf, enc, sizeof(s_nav_buf));
            scat(s_nav_buf, "=", sizeof(s_nav_buf));
            url_encode(val, enc, sizeof(enc));
            scat(s_nav_buf, enc, sizeof(s_nav_buf));
        }
    }
    for (dom_node_t* ch = n->first_child; ch; ch = ch->next_sibling) {
        collect_form_fields(ch, has_q);
    }
}

static const char* submit_dom_form(dom_node_t* trigger) {
    dom_node_t* form = trigger;
    while (form && !ci_eq(form->tag, "form")) form = form->parent;
    if (!form) return NULL;
    scpy(s_nav_buf, form->form_action ? form->form_action : s_base_url, sizeof(s_nav_buf));
    int has_q = (strchr(s_nav_buf, '?') != NULL);
    collect_form_fields(form, &has_q);
    return s_nav_buf;
}

// ============================================================================
// Публичный API
// ============================================================================
void html_reset(void) {
    render_list_clear();
    if (s_doc) { dom_free_tree(s_doc); s_doc = NULL; }
    css_reset();
    s_total_height = 20;
    s_scroll_y     = 0;
    s_hover_url    = NULL;
    s_page_bg      = 0xFFFFFFFFU;
    scpy(s_page_title, "overWeb Browser", sizeof(s_page_title));
}

const char* html_get_title(void)     { return s_page_title; }
const char* html_get_hover_url(void) { return s_hover_url; }

void html_relayout(int viewport_w) {
    render_list_clear();
    if (!s_doc) return;

    s_page_bg = css_get_body_bg();
    int right = viewport_w - 28;
    if (right < 320) right = 320;
    flow_t fl = { 20, right, 20, 14, 0, 0, ALIGN_LEFT };

    layout_dom_node(s_doc, &fl);
    flow_finish_line(&fl, 16);

    if (s_item_cnt == 0) {
        computed_style_t st;
        memset(&st, 0, sizeof(st));
        st.color = 0xFF202124U; st.heading = 1;
        flow_emit_text(&fl, "Страница не содержит статического HTML (требуется JavaScript)", &st, NULL);
        flow_finish_line(&fl, 10);
        st.color = 0xFF5F6368U; st.heading = 0;
        flow_emit_text(&fl, "Для поиска используйте DuckDuckGo Lite или нажмите Save, чтобы посмотреть исходный HTML.", &st, NULL);
        flow_finish_line(&fl, 12);
    }
    s_total_height = fl.cur_y + 24;
}

void html_parse(const char* html, const char* base_url, int viewport_w) {
    html_reset();
    scpy(s_base_url, base_url ? base_url : "", sizeof(s_base_url));
    scpy(s_page_title, s_base_url, sizeof(s_page_title));

    dom_build_from_html(html, s_base_url);
    if (s_doc) css_compute_tree(s_doc);
    html_relayout(viewport_w);
}

void html_set_error(const char* title, const char* msg, const char* tip) {
    html_reset();
    s_page_bg = 0xFFFFFFFFU;
    scpy(s_page_title, "Error", sizeof(s_page_title));
    flow_t fl = { 20, 900, 20, 24, 0, 0, ALIGN_LEFT };
    computed_style_t st;
    memset(&st, 0, sizeof(st));

    st.color = 0xFFD93025U; st.heading = 1;
    flow_emit_text(&fl, title ? title : "Failed to load page", &st, NULL);
    flow_finish_line(&fl, 8);

    st.color = 0xFF202124U; st.heading = 0;
    flow_emit_text(&fl, (msg && msg[0]) ? msg : "Network error", &st, NULL);
    flow_finish_line(&fl, 14);

    if (tip && tip[0]) {
        st.color = 0xFF5F6368U;
        flow_emit_text(&fl, tip, &st, NULL);
        flow_finish_line(&fl, 8);
    }
    s_total_height = fl.cur_y + 20;
}

const char* html_render(ui_win_t* win, int vp_top, int vp_bot, int ww,
                        int mx, int my, int clicked, int wheel) {
    int vp_h = vp_bot - vp_top;
    s_hover_url = NULL;
    web_ui_fill(win, 0, vp_top, ww, vp_h, s_page_bg);

    if (wheel != 0) {
        s_scroll_y += wheel * 48;
        int max_s = s_total_height - vp_h + 40;
        if (max_s < 0) max_s = 0;
        if (s_scroll_y < 0) s_scroll_y = 0;
        if (s_scroll_y > max_s) s_scroll_y = max_s;
    }

    const char* nav_target = NULL;
    for (int i = 0; i < s_item_cnt; i++) {
        render_item_t* it = &s_items[i];
        int sy = it->is_fixed_bottom
               ? (vp_bot - it->fixed_bottom_off)
               : (vp_top + it->y - s_scroll_y);

        if (sy + it->h < vp_top || sy > vp_bot) continue;

        if (it->type == R_BOX) {
            if (it->h <= 0) continue;
            int bh = it->h;
            if (sy < vp_top) { bh -= (vp_top - sy); sy = vp_top; }
            if (sy + bh > vp_bot) bh = vp_bot - sy;
            if (bh <= 0) continue;
            if (it->bg_color) fill_rounded_rect(win, it->x, sy, it->w, bh, it->border_radius, it->bg_color);
            if (it->left_bar) web_ui_fill(win, it->x, sy, 3, bh, it->border_color);
            else if (it->border_color) {
                web_ui_fill(win, it->x, sy, it->w, 1, it->border_color);
                web_ui_fill(win, it->x, sy + bh - 1, it->w, 1, it->border_color);
            }
            continue;
        }
        if (sy + it->h < vp_top + 2 || sy > vp_bot - 6) continue;

        if (it->type == R_HR) {
            web_ui_fill(win, it->x, sy + 4, it->w, 1, it->color);
        } else if (it->type == R_IMG && it->node) {
            int dh = it->h - 6; if (dh < 1) dh = 1;
            web_img_draw(win, it->node->img_id, it->x, sy, it->w, dh, vp_top, vp_bot);
            if (it->href && it->href[0] && mx >= it->x && mx <= it->x + it->w && my >= sy && my <= sy + dh) {
                s_hover_url = it->href;
                if (clicked) nav_target = it->href;
            }
        } else if (it->type == R_IMG_BADGE && it->text) {
            int hover = (it->href && it->href[0] && mx >= it->x && mx <= it->x + it->w && my >= sy && my <= sy + it->h);
            fill_rounded_rect(win, it->x, sy, it->w, it->h, 4, hover ? 0xFFE8EAEDU : it->bg_color);
            web_ui_text(win, it->x + 6, sy + 3, it->text, hover ? 0xFF1A73E8U : it->color);
            if (hover) { s_hover_url = it->href; if (clicked) nav_target = it->href; }
        } else if (it->type == R_INPUT && it->node && it->node->input_buf) {
            fill_rounded_rect(win, it->x - 2, sy - 2, it->w + 4, 34, 8, 0xFFDADCE0U);
            if (web_ui_textbox(win, it->x, sy, it->w, it->node->input_buf, 256)) {
                nav_target = submit_dom_form(it->node);
            }
        } else if (it->type == R_BUTTON && it->text) {
            int bh = 30;
            int hover = (mx >= it->x && mx <= it->x + it->w && my >= sy && my <= sy + bh);
            uint32_t bcol = hover ? 0xFFE8EAEDU : it->bg_color;
            uint32_t brd  = hover ? 0xFFBDC1C6U : it->border_color;
            fill_rounded_rect(win, it->x - 1, sy - 1, it->w + 2, bh + 2, it->border_radius + 1, brd);
            fill_rounded_rect(win, it->x, sy, it->w, bh, it->border_radius, bcol);
            int tw = approx_w(it->text);
            int tx = it->x + (it->w - tw) / 2;
            web_ui_text(win, tx, sy + 6, it->text, it->color);
            if (hover && clicked) {
                nav_target = submit_dom_form(it->node);
            }
        } else if (it->type == R_CHECKBOX && it->node) {
            if (web_ui_button(win, it->x, sy, 22, 20, it->node->checked ? "x" : " ")) {
                it->node->checked = !it->node->checked;
            }
        } else if (it->type == R_LINK && it->text) {
            int hover = (mx >= it->x && mx <= it->x + it->w && my >= sy && my <= sy + 18);
            web_ui_text(win, it->x, sy, it->text, hover ? 0xFF1A73E8U : it->color);
            if (!it->no_underline || hover) {
                web_ui_fill(win, it->x, sy + 16, it->w, 1, hover ? 0xFF1A73E8U : it->color);
            }
            if (hover) {
                s_hover_url = it->href;
                if (clicked && it->href && it->href[0]) nav_target = it->href;
            }
        } else if (it->type == R_TEXT && it->text) {
            if (it->bg_color && it->bg_color != s_page_bg) {
                web_ui_fill(win, it->x - 2, sy - 1, it->w + 4, 18, it->bg_color);
            }
            web_ui_text(win, it->x, sy, it->text, it->color);
            if (it->heading == 1 || it->heading == 2) {
                web_ui_fill(win, it->x, sy + 20, it->w, 1, 0xFFDADCE0U);
            }
        }
    }

    if (s_total_height > vp_h) {
        int bar_h = (vp_h * vp_h) / s_total_height;
        if (bar_h < 24) bar_h = 24;
        int bar_y = vp_top + (s_scroll_y * (vp_h - bar_h)) / (s_total_height - vp_h + 1);
        web_ui_fill(win, ww - 8, vp_top, 6, vp_h, 0xFFF1F3F4U);
        web_ui_fill(win, ww - 8, bar_y, 6, bar_h, 0xFFBDC1C6U);
    }

    return nav_target;
}
