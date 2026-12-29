// css_engine.c — CSS3 Parser: :root vars + var() + [attr] + .a.b + > + Flexbox + Float + Fixed
#include "css_engine.h"

#include <string.h>

extern void* web_malloc(uint64_t sz);
extern void* web_realloc(void* p, uint64_t sz);
extern void  web_free(void* p);

typedef struct {
    char name[48];
    char val[64];
} css_var_t;

typedef struct {
    char     sel_parent[40];
    char     sel_target[48];
    uint8_t  direct_child;   // 1 если комбинатор '>'
    int      specificity;

    int8_t   display;        // -1 = unset
    int8_t   align;          // -1 = unset
    int8_t   bold;           // -1 = unset
    int8_t   no_underline;   // -1 = unset
    int8_t   flex_dir;       // -1 = unset
    int8_t   justify;        // -1 = unset
    int8_t   margin_auto;    // -1 = unset
    int8_t   float_mode;     // -1 = unset
    int8_t   position;       // -1 = unset
    int8_t   has_bottom;
    int16_t  bottom_val;
    int16_t  border_radius;  // -1 = unset
    int16_t  gap;            // -1 = unset
    int16_t  width;          // -1 = unset
    int16_t  max_width;      // -1 = unset

    uint8_t  has_color;
    uint8_t  has_bg;
    uint8_t  has_border;
    uint32_t color;
    uint32_t bg_color;
    uint32_t border_color;
    int16_t  margin_v;       // -1 = unset
    int16_t  padding;        // -1 = unset
} css_rule_t;

static css_rule_t* s_css     = NULL;
static int         s_css_cnt = 0;
static int         s_css_cap = 0;

static css_var_t*  s_vars    = NULL;
static int         s_var_cnt = 0;
static int         s_var_cap = 0;

static uint32_t    s_body_bg = 0xFFFFFFFFU;

static char to_lo(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }

static void scpy(char* d, const char* s, int max) {
    if (!d || max <= 0) return;
    int i = 0;
    if (s) while (s[i] && i < max - 1) { d[i] = s[i]; i++; }
    d[i] = '\0';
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

static int ci_contains(const char* hay, int hlen, const char* needle) {
    int nlen = (int)strlen(needle);
    if (!nlen || nlen > hlen) return 0;
    for (int i = 0; i <= hlen - nlen; i++) {
        if (ci_eq_n(hay + i, needle, nlen)) return 1;
    }
    return 0;
}

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int color_luma(uint32_t c) {
    int r = (int)((c >> 16) & 0xFF), g = (int)((c >> 8) & 0xFF), b = (int)(c & 0xFF);
    return (r * 3 + g * 6 + b) / 10;
}

uint32_t css_ensure_contrast(uint32_t fg, uint32_t bg) {
    int lf = color_luma(fg), lb = color_luma(bg);
    if (lb < 110 && lf < 100) return 0xFFE8EAEDU;
    if (lb > 180 && lf > 195) return 0xFF202124U;
    return fg;
}

uint32_t css_get_body_bg(void) {
    return s_body_bg;
}

// ---- CSS Custom Properties (--name: value) и разрешение var(--name, fallback) ----
static void css_var_set(const char* name, const char* val) {
    if (!name || name[0] != '-' || name[1] != '-' || !val || !val[0]) return;
    for (int i = 0; i < s_var_cnt; i++) {
        if (strcmp(s_vars[i].name, name) == 0) {
            scpy(s_vars[i].val, val, sizeof(s_vars[i].val));
            return;
        }
    }
    if (s_var_cnt >= s_var_cap) {
        int ncap = s_var_cap ? s_var_cap * 2 : 64;
        css_var_t* nv = (css_var_t*)web_realloc(s_vars, (uint64_t)ncap * sizeof(css_var_t));
        if (!nv) return;
        s_vars = nv; s_var_cap = ncap;
    }
    scpy(s_vars[s_var_cnt].name, name, sizeof(s_vars[s_var_cnt].name));
    scpy(s_vars[s_var_cnt].val,  val,  sizeof(s_vars[s_var_cnt].val));
    s_var_cnt++;
}

static const char* css_var_get(const char* name) {
    for (int i = 0; i < s_var_cnt; i++) {
        if (strcmp(s_vars[i].name, name) == 0) return s_vars[i].val;
    }
    return NULL;
}

static void resolve_css_value(const char* in, char* out, int max, int depth) {
    while (*in == ' ' || *in == '\t') in++;
    if (depth >= 4 || !ci_eq_n(in, "var(", 4)) {
        scpy(out, in, max);
        return;
    }

    const char* p = in + 4;
    while (*p == ' ' || *p == '\t') p++;

    char vname[48]; int ni = 0;
    while (*p && *p != ',' && *p != ')' && *p != ' ' && ni < 47) vname[ni++] = *p++;
    vname[ni] = '\0';

    while (*p == ' ' || *p == '\t') p++;
    const char* fb_start = NULL;
    int fb_len = 0;
    if (*p == ',') {
        p++;
        while (*p == ' ' || *p == '\t') p++;
        fb_start = p;
        int par = 1;
        while (*p && par > 0) {
            if (*p == '(') par++;
            else if (*p == ')') { par--; if (par == 0) break; }
            p++;
        }
        fb_len = (int)(p - fb_start);
        while (fb_len > 0 && (fb_start[fb_len - 1] == ' ' || fb_start[fb_len - 1] == '\t')) fb_len--;
    }

    const char* found = css_var_get(vname);
    if (found && found[0]) {
        resolve_css_value(found, out, max, depth + 1);
        return;
    }
    if (fb_start && fb_len > 0) {
        char fb[96];
        int n = fb_len < 95 ? fb_len : 95;
        memcpy(fb, fb_start, (size_t)n);
        fb[n] = '\0';
        resolve_css_value(fb, out, max, depth + 1);
        return;
    }
    out[0] = '\0';
}

static uint32_t parse_css_color(const char* raw) {
    char buf[96];
    resolve_css_value(raw, buf, sizeof(buf), 0);
    const char* s = buf;
    while (*s == ' ' || *s == '\t') s++;
    if (*s == '#') {
        s++;
        int h[6], n = 0;
        while (n < 6) { int v = hex_val(s[n]); if (v < 0) break; h[n++] = v; }
        if (n == 3) return 0xFF000000U | ((uint32_t)(h[0]*17)<<16) | ((uint32_t)(h[1]*17)<<8) | (uint32_t)(h[2]*17);
        if (n == 6) return 0xFF000000U | ((uint32_t)((h[0]<<4)|h[1])<<16) | ((uint32_t)((h[2]<<4)|h[3])<<8) | (uint32_t)((h[4]<<4)|h[5]);
        return 0;
    }
    if (ci_eq_n(s, "rgb(", 4) || ci_eq_n(s, "rgba(", 5)) {
        const char* p = strchr(s, '(');
        if (!p) return 0;
        p++;
        int c[3] = {0, 0, 0};
        for (int k = 0; k < 3; k++) {
            while (*p == ' ' || *p == ',' || *p == '\t') p++;
            if (*p < '0' || *p > '9') return 0;
            int v = 0;
            while (*p >= '0' && *p <= '9') { v = v * 10 + (*p - '0'); p++; }
            if (v > 255) v = 255;
            c[k] = v;
        }
        return 0xFF000000U | ((uint32_t)c[0]<<16) | ((uint32_t)c[1]<<8) | (uint32_t)c[2];
    }
    if (ci_eq_n(s, "white", 5))  return 0xFFFFFFFFU;
    if (ci_eq_n(s, "black", 5))  return 0xFF202124U;
    if (ci_eq_n(s, "red", 3))    return 0xFFD93025U;
    if (ci_eq_n(s, "green", 5))  return 0xFF188038U;
    if (ci_eq_n(s, "blue", 4))   return 0xFF1A73E8U;
    if (ci_eq_n(s, "gray", 4) || ci_eq_n(s, "grey", 4)) return 0xFF5F6368U;
    if (ci_eq_n(s, "silver", 6)) return 0xFFDADCE0U;
    return 0;
}

static int parse_css_len(const char* raw, int max_v) {
    char buf[64];
    resolve_css_value(raw, buf, sizeof(buf), 0);
    const char* s = buf;
    while (*s == ' ' || *s == '\t') s++;
    if (*s < '0' || *s > '9') return -1;
    int v = 0;
    while (*s >= '0' && *s <= '9') { v = v * 10 + (*s - '0'); s++; }
    if (*s == '.') { s++; while (*s >= '0' && *s <= '9') s++; }

    if (ci_eq_n(s, "vw", 2) || ci_eq_n(s, "vh", 2) || *s == '%') return -1;
    if (ci_eq_n(s, "em", 2) || ci_eq_n(s, "rem", 3)) v *= 16;

    if (v > max_v) v = max_v;
    return v;
}

static void css_rule_init(css_rule_t* r) {
    memset(r, 0, sizeof(*r));
    r->display       = -1;
    r->align         = -1;
    r->bold          = -1;
    r->no_underline  = -1;
    r->flex_dir      = -1;
    r->justify       = -1;
    r->margin_auto   = -1;
    r->float_mode    = -1;
    r->position      = -1;
    r->border_radius = -1;
    r->gap           = -1;
    r->width         = -1;
    r->max_width     = -1;
    r->margin_v      = -1;
    r->padding       = -1;
}

static void parse_css_decls(const char* decls, int len, css_rule_t* r, int save_root_vars) {
    int i = 0;
    while (i < len) {
        while (i < len && (decls[i] == ' ' || decls[i] == '\t' || decls[i] == '\r' || decls[i] == '\n' || decls[i] == ';')) i++;
        if (i >= len) break;

        char prop[48]; int pi = 0;
        while (i < len && decls[i] != ':' && decls[i] != ';' && decls[i] != '}') {
            if (decls[i] != ' ' && decls[i] != '\t' && pi < 47) {
                // Имена CSS-переменных (--fooBar) чувствительны к регистру!
                prop[pi++] = (pi == 0 && decls[i] == '-') || (pi > 0 && prop[0] == '-') ? decls[i] : to_lo(decls[i]);
            }
            i++;
        }
        prop[pi] = '\0';
        if (i >= len || decls[i] != ':') { while (i < len && decls[i] != ';') i++; continue; }
        i++;

        while (i < len && (decls[i] == ' ' || decls[i] == '\t')) i++;
        char val[96]; int vi = 0;
        while (i < len && decls[i] != ';' && decls[i] != '}') {
            if (vi < 95) val[vi++] = decls[i];
            i++;
        }
        while (vi > 0 && (val[vi - 1] == ' ' || val[vi - 1] == '\t')) vi--;
        val[vi] = '\0';

        // Убираем !important в конце значения
        char* imp = strstr(val, "!important");
        if (imp) {
            *imp = '\0';
            vi = (int)strlen(val);
            while (vi > 0 && (val[vi - 1] == ' ' || val[vi - 1] == '\t')) val[--vi] = '\0';
        }

        if (prop[0] == '-' && prop[1] == '-') {
            if (save_root_vars) css_var_set(prop, val);
            continue;
        }
        if (!r) continue;

        if (ci_eq(prop, "color")) {
            uint32_t c = parse_css_color(val);
            if (c) { r->color = c; r->has_color = 1; }
        } else if (ci_eq(prop, "background-color") || ci_eq(prop, "background")) {
            uint32_t c = parse_css_color(val);
            if (c) { r->bg_color = c; r->has_bg = 1; }
        } else if (ci_eq(prop, "text-align")) {
            if (ci_eq_n(val, "center", 6)) r->align = ALIGN_CENTER;
            else if (ci_eq_n(val, "right", 5)) r->align = ALIGN_RIGHT;
            else if (ci_eq_n(val, "left", 4)) r->align = ALIGN_LEFT;
        } else if (ci_eq(prop, "text-decoration")) {
            if (ci_eq_n(val, "none", 4)) r->no_underline = 1;
            else if (ci_eq_n(val, "underline", 9)) r->no_underline = 0;
        } else if (ci_eq(prop, "display")) {
            if (ci_eq_n(val, "none", 4)) r->display = DISP_NONE;
            else if (ci_eq_n(val, "inline-block", 12)) r->display = DISP_INLINE_BLOCK;
            else if (ci_eq_n(val, "flex", 4) || ci_eq_n(val, "inline-flex", 11)) r->display = DISP_FLEX;
            else if (ci_eq_n(val, "block", 5) || ci_eq_n(val, "grid", 4)) r->display = DISP_BLOCK;
            else if (ci_eq_n(val, "inline", 6)) r->display = DISP_INLINE;
        } else if (ci_eq(prop, "float")) {
            if (ci_eq_n(val, "right", 5)) r->float_mode = FLOAT_RIGHT;
            else if (ci_eq_n(val, "left", 4)) r->float_mode = FLOAT_LEFT;
            else if (ci_eq_n(val, "none", 4)) r->float_mode = FLOAT_NONE;
        } else if (ci_eq(prop, "position")) {
            if (ci_eq_n(val, "fixed", 5)) r->position = POS_FIXED;
            else r->position = POS_STATIC;
        } else if (ci_eq(prop, "bottom")) {
            int b = parse_css_len(val, 400);
            if (b >= 0) { r->has_bottom = 1; r->bottom_val = (int16_t)b; }
        } else if (ci_eq(prop, "border-radius")) {
            int br = parse_css_len(val, 24);
            if (br >= 0) r->border_radius = (int16_t)br;
        } else if (ci_eq(prop, "flex-direction")) {
            if (ci_eq_n(val, "column", 6)) r->flex_dir = FLEX_COL;
            else if (ci_eq_n(val, "row", 3)) r->flex_dir = FLEX_ROW;
        } else if (ci_eq(prop, "justify-content")) {
            if (ci_eq_n(val, "center", 6)) r->justify = JUSTIFY_CENTER;
            else if (ci_eq_n(val, "flex-end", 8) || ci_eq_n(val, "end", 3)) r->justify = JUSTIFY_END;
            else if (ci_eq_n(val, "space-between", 13) || ci_eq_n(val, "space-around", 12)) r->justify = JUSTIFY_BETWEEN;
            else r->justify = JUSTIFY_START;
        } else if (ci_eq(prop, "gap") || ci_eq(prop, "column-gap")) {
            int g = parse_css_len(val, 64);
            if (g >= 0) r->gap = (int16_t)g;
        } else if (ci_eq(prop, "width")) {
            int w = parse_css_len(val, 1600);
            if (w >= 40) r->width = (int16_t)w;
        } else if (ci_eq(prop, "max-width")) {
            int w = parse_css_len(val, 1600);
            if (w >= 40) r->max_width = (int16_t)w;
        } else if (ci_eq(prop, "visibility")) {
            if (ci_eq_n(val, "hidden", 6)) r->display = DISP_NONE;
        } else if (ci_eq(prop, "font-weight")) {
            if (ci_eq_n(val, "bold", 4) || val[0] >= '6') r->bold = 1;
        } else if (ci_eq(prop, "margin")) {
            if (ci_contains(val, vi, "auto")) r->margin_auto = 1;
            int m = parse_css_len(val, 48);
            if (m >= 0) r->margin_v = (int16_t)m;
        } else if (ci_eq(prop, "margin-top") || ci_eq(prop, "margin-bottom")) {
            int m = parse_css_len(val, 48);
            if (m >= 0) r->margin_v = (int16_t)m;
        } else if (ci_eq(prop, "padding")) {
            int p = parse_css_len(val, 48);
            if (p >= 0) r->padding = (int16_t)p;
        } else if (ci_eq(prop, "border")) {
            if (!ci_eq_n(val, "none", 4) && !ci_eq_n(val, "0", 1)) {
                r->has_border = 1;
                r->border_color = 0xFFDADCE0U;
            }
        }
    }
}

static int calc_spec(const char* s) {
    if (!s || !s[0]) return 0;
    int sp = 0;
    if (s[0] != '.' && s[0] != '#' && s[0] != '[' && s[0] != '*') sp += 1;
    for (const char* p = s; *p; p++) {
        if (*p == '#') sp += 100;
        else if (*p == '.' || *p == '[') sp += 10;
    }
    return sp ? sp : 1;
}

static int selector_is_dynamic_pseudo(const char* s, int len) {
    return ci_contains(s, len, ":hover") || ci_contains(s, len, ":focus") ||
    ci_contains(s, len, ":active") || ci_contains(s, len, ":before") ||
    ci_contains(s, len, ":after") || ci_contains(s, len, "::") ||
    ci_contains(s, len, ":visited") || ci_contains(s, len, ":has(");
}

void css_reset(void) {
    if (s_css)  { web_free(s_css);  s_css  = NULL; }
    if (s_vars) { web_free(s_vars); s_vars = NULL; }
    s_css_cnt = s_css_cap = 0;
    s_var_cnt = s_var_cap = 0;
    s_body_bg = 0xFFFFFFFFU;
}

void css_parse_stylesheet(const char* css, int len) {
    int i = 0;
    while (i < len) {
        while (i < len && (css[i] == ' ' || css[i] == '\t' || css[i] == '\r' || css[i] == '\n')) i++;
        if (i >= len) break;
        if (i + 1 < len && css[i] == '/' && css[i + 1] == '*') {
            i += 2;
            while (i + 1 < len && !(css[i] == '*' && css[i + 1] == '/')) i++;
            i += 2; continue;
        }

        if (css[i] == '@') {
            int at_start = i;
            while (i < len && css[i] != '{' && css[i] != ';') i++;
            if (i >= len) break;
            if (css[i] == ';') { i++; continue; }

            int hdr_len = i - at_start;
            int inner_start = ++i;
            int depth = 1;
            while (i < len && depth > 0) {
                if (css[i] == '{') depth++;
                else if (css[i] == '}') depth--;
                i++;
            }
            int inner_end = (depth == 0) ? (i - 1) : i;

            if (ci_eq_n(css + at_start, "@media", 6)) {
                int is_dark  = ci_contains(css + at_start, hdr_len, "dark");
                int is_print = ci_contains(css + at_start, hdr_len, "print");
                int is_forced = ci_contains(css + at_start, hdr_len, "forced-colors");
                if (!is_dark && !is_print && !is_forced && !ci_contains(css + at_start, hdr_len, "max-width")) {
                    css_parse_stylesheet(css + inner_start, inner_end - inner_start);
                }
            }
            continue;
        }

        int sel_start = i;
        while (i < len && css[i] != '{') i++;
        if (i >= len) break;
        int sel_end = i++;

        int body_start = i;
        while (i < len && css[i] != '}') i++;
        int body_end = i;
        if (i < len) i++;

        int is_root = ci_contains(css + sel_start, sel_end - sel_start, ":root");
        css_rule_t base;
        css_rule_init(&base);
        parse_css_decls(css + body_start, body_end - body_start, &base, is_root);

        if (!base.has_color && !base.has_bg && base.align < 0 && base.display < 0 &&
            base.bold < 0 && base.no_underline < 0 && !base.has_border &&
            base.margin_v < 0 && base.padding < 0 && base.flex_dir < 0 &&
            base.justify < 0 && base.gap < 0 && base.width < 0 && base.max_width < 0 &&
            base.margin_auto < 0 && base.float_mode < 0 && base.position < 0 &&
            !base.has_bottom && base.border_radius < 0)
            continue;

        int p = sel_start;
        while (p < sel_end) {
            while (p < sel_end && (css[p] == ' ' || css[p] == '\t' || css[p] == ',' || css[p] == '\r' || css[p] == '\n')) p++;
            int s0 = p;
            while (p < sel_end && css[p] != ',') p++;
            int s1 = p;
            while (s1 > s0 && (css[s1 - 1] == ' ' || css[s1 - 1] == '\t' || css[s1 - 1] == '\r' || css[s1 - 1] == '\n')) s1--;
            int slen = s1 - s0;
            if (slen <= 0 || slen >= 86) continue;
            if (selector_is_dynamic_pseudo(css + s0, slen)) continue;

            if (s_css_cnt >= s_css_cap) {
                int ncap = s_css_cap ? s_css_cap * 2 : 128;
                css_rule_t* nc = (css_rule_t*)web_realloc(s_css, (uint64_t)ncap * sizeof(css_rule_t));
                if (!nc) break;
                s_css = nc; s_css_cap = ncap;
            }
            css_rule_t* dst = &s_css[s_css_cnt++];
            *dst = base;

            char tmp[88];
            memcpy(tmp, css + s0, (size_t)slen);
            tmp[slen] = '\0';

            // Разделяем на parent и target по последнему '>' или пробелу
            char* gt = strrchr(tmp, '>');
            char* sp = strrchr(tmp, ' ');
            char* sep = (gt && (!sp || gt > sp)) ? gt : sp;
            if (sep) {
                dst->direct_child = (sep == gt) ? 1 : 0;
                *sep = '\0';
                char* rhs = sep + 1;
                while (*rhs == ' ' || *rhs == '\t') rhs++;
                // обрезаем хвост пробелов у parent
                int plen = (int)strlen(tmp);
                while (plen > 0 && (tmp[plen - 1] == ' ' || tmp[plen - 1] == '\t')) tmp[--plen] = '\0';
                // если в parent ещё несколько уровней — берём последний сегмент
                char* p_last = strrchr(tmp, ' ');
                scpy(dst->sel_parent, p_last ? (p_last + 1) : tmp, sizeof(dst->sel_parent));
                scpy(dst->sel_target, rhs, sizeof(dst->sel_target));
            } else {
                dst->direct_child = 0;
                dst->sel_parent[0] = '\0';
                scpy(dst->sel_target, tmp, sizeof(dst->sel_target));
            }
            dst->specificity = calc_spec(dst->sel_parent) + calc_spec(dst->sel_target);
        }
    }
}

static int class_has(const char* cls_list, const char* target) {
    if (!cls_list || !target || !target[0]) return 0;
    int tlen = (int)strlen(target);
    const char* p = cls_list;
    while (*p) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        const char* s = p;
        while (*p && *p != ' ' && *p != '\t') p++;
        if ((int)(p - s) == tlen && ci_eq_n(s, target, tlen)) return 1;
    }
    return 0;
}

// Поддержка tag, #id, .a.b, tag.a.b и input[type="submit"]
static int match_simple_sel(const dom_node_t* n, const char* sel) {
    if (!n || n->is_text || !sel || !sel[0]) return 0;
    if (sel[0] == '*') return 1;
    if (ci_eq(sel, ":root")) return ci_eq(n->tag, "html");

    const char* p = sel;
    // 1. Необязательный тег в начале
    if (*p != '.' && *p != '#' && *p != '[') {
        char tag[24]; int ti = 0;
        while (*p && *p != '.' && *p != '#' && *p != '[' && ti < 23) tag[ti++] = *p++;
        tag[ti] = '\0';
        if (!ci_eq(n->tag, tag)) return 0;
    }
    // 2. Цепочка .class, #id, [attr=val]
    while (*p) {
        if (*p == '.') {
            p++;
            char cls[40]; int ci = 0;
            while (*p && *p != '.' && *p != '#' && *p != '[' && ci < 39) cls[ci++] = *p++;
            cls[ci] = '\0';
            if (!class_has(n->cls, cls)) return 0;
        } else if (*p == '#') {
            p++;
            char id[40]; int ii = 0;
            while (*p && *p != '.' && *p != '#' && *p != '[' && ii < 39) id[ii++] = *p++;
            id[ii] = '\0';
            if (!n->id || !ci_eq(n->id, id)) return 0;
        } else if (*p == '[') {
            p++;
            char aname[24], aval[32];
            int ai = 0, vi = 0;
            while (*p && *p != '=' && *p != ']' && ai < 23) aname[ai++] = *p++;
            aname[ai] = '\0';
            if (*p == '=') {
                p++;
                if (*p == '"' || *p == '\'') p++;
                while (*p && *p != '"' && *p != '\'' && *p != ']' && vi < 31) aval[vi++] = *p++;
                aval[vi] = '\0';
            }
            while (*p && *p != ']') p++;
            if (*p == ']') p++;

            if (ci_eq(aname, "type")) {
                if (!n->input_type || !ci_eq(n->input_type, aval)) return 0;
            } else {
                return 0; // Неизвестные атрибуты ([disabled], [selected]) по умолчанию не матчатся
            }
        } else {
            return 0;
        }
    }
    return 1;
}

static int match_rule(const dom_node_t* n, const css_rule_t* r) {
    if (!match_simple_sel(n, r->sel_target)) return 0;
    if (!r->sel_parent[0]) return 1;
    if (r->direct_child) {
        return n->parent && match_simple_sel(n->parent, r->sel_parent);
    }
    for (const dom_node_t* p = n->parent; p; p = p->parent) {
        if (match_simple_sel(p, r->sel_parent)) return 1;
    }
    return 0;
}

static int is_default_block_tag(const char* t) {
    return ci_eq(t, "html") || ci_eq(t, "body") || ci_eq(t, "div") || ci_eq(t, "p") ||
    ci_eq(t, "section") || ci_eq(t, "article") || ci_eq(t, "header") || ci_eq(t, "footer") ||
    ci_eq(t, "nav") || ci_eq(t, "main") || ci_eq(t, "center") || ci_eq(t, "form") ||
    ci_eq(t, "blockquote") || ci_eq(t, "pre") || ci_eq(t, "table") || ci_eq(t, "tr") ||
    ci_eq(t, "ul") || ci_eq(t, "ol") || ci_eq(t, "li") || ci_eq(t, "hr") ||
    ci_eq(t, "h1") || ci_eq(t, "h2") || ci_eq(t, "h3") || ci_eq(t, "h4") || ci_eq(t, "h5") || ci_eq(t, "h6");
}

static void apply_rule(const css_rule_t* r, computed_style_t* st) {
    if (r->display >= 0)       st->display       = (uint8_t)r->display;
    if (r->align >= 0)         st->align         = (uint8_t)r->align;
    if (r->bold >= 0)          st->bold          = (uint8_t)r->bold;
    if (r->no_underline >= 0)  st->no_underline  = (uint8_t)r->no_underline;
    if (r->flex_dir >= 0)      st->flex_dir      = (uint8_t)r->flex_dir;
    if (r->justify >= 0)       st->justify       = (uint8_t)r->justify;
    if (r->margin_auto >= 0)   st->margin_auto   = (uint8_t)r->margin_auto;
    if (r->float_mode >= 0)    st->float_mode    = (uint8_t)r->float_mode;
    if (r->position >= 0)      st->position      = (uint8_t)r->position;
    if (r->has_bottom)         { st->has_bottom = 1; st->bottom_val = r->bottom_val; }
    if (r->border_radius >= 0) st->border_radius = r->border_radius;
    if (r->gap >= 0)           st->gap           = r->gap;
    if (r->width >= 0)         st->width         = r->width;
    if (r->max_width >= 0)     st->max_width     = r->max_width;
    if (r->has_color)          st->color         = r->color;
    if (r->has_bg)             st->bg_color      = r->bg_color;
    if (r->has_border)         st->border_color  = r->border_color;
    if (r->margin_v >= 0)      { st->margin_top = r->margin_v; st->margin_bot = r->margin_v; }
    if (r->padding >= 0)       { st->pad_top = st->pad_bot = st->pad_left = st->pad_right = r->padding; }
}

static void compute_node(dom_node_t* n, const computed_style_t* parent_st) {
    if (!n) return;
    computed_style_t st;
    memset(&st, 0, sizeof(st));

    if (parent_st) {
        st.color        = parent_st->color;
        st.align        = parent_st->align;
        st.bold         = parent_st->bold;
        st.no_underline = parent_st->no_underline;
        st.is_code      = parent_st->is_code;
        st.is_pre       = parent_st->is_pre;
        st.heading      = parent_st->heading;
        st.is_link      = parent_st->is_link;
        st.link_href    = parent_st->link_href;
    } else {
        st.color = 0xFF202124U;
        st.align = ALIGN_LEFT;
    }

    if (n->is_text) {
        st.display = DISP_INLINE;
        n->style = st;
        return;
    }

    st.display = is_default_block_tag(n->tag) ? DISP_BLOCK : DISP_INLINE;

    if (ci_eq(n->tag, "head") || ci_eq(n->tag, "script") || ci_eq(n->tag, "style") ||
        ci_eq(n->tag, "svg")  || ci_eq(n->tag, "select") || ci_eq(n->tag, "title") ||
        ci_eq(n->tag, "dialog")) {
        st.display = DISP_NONE;
        } else if (ci_eq(n->tag, "center")) {
            st.align = ALIGN_CENTER;
        } else if (ci_eq(n->tag, "a") && n->href && n->href[0]) {
            st.is_link = 1;
            st.link_href = n->href;
            st.color = 0xFF1A0DABU;
        } else if (ci_eq(n->tag, "b") || ci_eq(n->tag, "strong") || ci_eq(n->tag, "th")) {
            st.bold = 1;
        } else if (ci_eq(n->tag, "code")) {
            st.is_code = 1;
            st.color = 0xFF1E4620U;
            st.bg_color = 0xFFF1F3F4U;
        } else if (ci_eq(n->tag, "pre")) {
            st.is_pre = 1; st.is_code = 1;
            st.color = 0xFF202124U;
            st.bg_color = 0xFFF1F3F4U;
            st.border_color = 0xFFDADCE0U;
            st.border_radius = 6;
            st.pad_top = st.pad_bot = 8;
            st.pad_left = st.pad_right = 12;
            st.margin_top = st.margin_bot = 8;
        } else if (ci_eq(n->tag, "blockquote")) {
            st.bg_color = 0xFFF8F9FAU;
            st.border_color = 0xFF1A73E8U;
            st.left_bar = 1;
            st.margin_left = 14;
            st.pad_top = st.pad_bot = 6;
            st.pad_left = 12; st.pad_right = 8;
            st.margin_top = st.margin_bot = 6;
        } else if (ci_eq(n->tag, "p")) {
            st.margin_top = 6; st.margin_bot = 6;
        } else if (ci_eq(n->tag, "ul") || ci_eq(n->tag, "ol")) {
            st.margin_left = 18;
            st.margin_top = 4; st.margin_bot = 4;
        } else if (ci_eq(n->tag, "h1") || ci_eq(n->tag, "h2") || ci_eq(n->tag, "h3") || ci_eq(n->tag, "h4")) {
            st.heading = (uint8_t)(n->tag[1] - '0');
            st.color = 0xFF202124U;
            st.bold = 1;
            st.margin_top = 12; st.margin_bot = 6;
        }

        int tiers[3] = { 1, 10, 100 };
        for (int t = 0; t < 3; t++) {
            int lo = tiers[t];
            int hi = (t < 2) ? tiers[t + 1] : 10000;
            for (int i = 0; i < s_css_cnt; i++) {
                if (s_css[i].specificity >= lo && s_css[i].specificity < hi) {
                    if (match_rule(n, &s_css[i])) apply_rule(&s_css[i], &st);
                }
            }
        }

        if (n->style_attr && n->style_attr[0]) {
            css_rule_t inl;
            css_rule_init(&inl);
            parse_css_decls(n->style_attr, (int)strlen(n->style_attr), &inl, 0);
            apply_rule(&inl, &st);
        }

        if (ci_eq(n->tag, "body") && st.bg_color) {
            s_body_bg = st.bg_color;
        }

        n->style = st;
        if (st.display == DISP_NONE) return;

        for (dom_node_t* ch = n->first_child; ch; ch = ch->next_sibling) {
            compute_node(ch, &n->style);
        }
}

void css_compute_tree(dom_node_t* root) {
    s_body_bg = 0xFFFFFFFFU;
    compute_node(root, NULL);
}
