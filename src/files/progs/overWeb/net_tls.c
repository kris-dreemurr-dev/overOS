// net_tls.c — UDP DNS + RFC-793 TCP + BearSSL TLS 1.2 + HTTP/1.1 client for overOS
#include "net_tls.h"
#include "common/ovos.h"
#include "bearssl.h"

#include <string.h>
#include <stdint.h>

// ---- String helpers (freestanding) ----
static int ci_cmp_n(const char* a, const char* b, int n) {
    for (int i = 0; i < n; i++) {
        char c1 = a[i], c2 = b[i];
        if (c1 >= 'A' && c1 <= 'Z') c1 += 32;
        if (c2 >= 'A' && c2 <= 'Z') c2 += 32;
        if (c1 != c2 || !c1) return (unsigned char)c1 - (unsigned char)c2;
    }
    return 0;
}

static const char* ci_strstr(const char* hay, const char* needle) {
    int nlen = (int)strlen(needle);
    if (!nlen) return hay;
    for (; *hay; hay++) {
        if (ci_cmp_n(hay, needle, nlen) == 0) return hay;
    }
    return NULL;
}

static void strlcpy_s(char* dst, const char* src, int max) {
    if (!dst || max <= 0) return;
    int i = 0;
    if (src) while (src[i] && i < max - 1) { dst[i] = src[i]; i++; }
    dst[i] = '\0';
}

static void append_int(char* dst, int max, int val) {
    int l = (int)strlen(dst);
    if (val < 0 && l < max - 1) {
        dst[l++] = '-';
        val = -val;
    }
    char tmp[16];
    int ti = 0;
    if (val == 0) tmp[ti++] = '0';
    else {
        while (val > 0 && ti < 15) {
            tmp[ti++] = (char)('0' + (val % 10));
            val /= 10;
        }
    }
    while (ti > 0 && l < max - 1) dst[l++] = tmp[--ti];
    dst[l] = '\0';
}

// Кодирует не-ASCII байты (UTF-8) и пробелы в пути HTTP-запроса, чтобы nginx не отдавал 400 Bad Request
static void encode_http_path(const char* src, char* dst, int max) {
    static const char hx[] = "0123456789ABCDEF";
    int j = 0;
    for (int i = 0; src[i] && j < max - 4; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c <= 0x20 || c >= 0x7F || c == '"' || c == '<' || c == '>' || c == '\\') {
            dst[j++] = '%';
            dst[j++] = hx[(c >> 4) & 0xF];
            dst[j++] = hx[c & 0xF];
        } else {
            dst[j++] = (char)c;
        }
    }
    dst[j] = '\0';
}

// ---- Parse IPv4 literal ----
static int parse_ipv4(const char* s, uint32_t* out_ip) {
    uint32_t oct[4] = {0};
    int idx = 0;
    const char* p = s;
    while (*p && idx < 4) {
        if (*p < '0' || *p > '9') return 0;
        uint32_t v = 0;
        while (*p >= '0' && *p <= '9') {
            v = v * 10 + (uint32_t)(*p - '0');
            if (v > 255) return 0;
            p++;
        }
        oct[idx++] = v;
        if (*p == '.') p++;
        else break;
    }
    if (idx != 4 || *p != '\0') return 0;
    *out_ip = (oct[0] << 24) | (oct[1] << 16) | (oct[2] << 8) | oct[3];
    return 1;
}

// ---- UDP DNS Resolver (8.8.8.8 & 1.1.1.1) ----
typedef struct {
    char     host[128];
    uint32_t ip;
} dns_cache_t;
static dns_cache_t s_dns_cache[32];
static int         s_dns_cache_n = 0;
static uint16_t    s_dns_txid = 0x4210;

int dns_resolve(const char* host, uint32_t* out_ip) {
    if (!host || !host[0] || !out_ip) return 0;
    if (parse_ipv4(host, out_ip)) return 1;

    for (int i = 0; i < s_dns_cache_n; i++) {
        if (ci_cmp_n(s_dns_cache[i].host, host, 128) == 0) {
            *out_ip = s_dns_cache[i].ip;
            return 1;
        }
    }

    int sock = ov_udp_open(0);
    if (sock < 0) return 0;

    static ov_udp_pkt_t pkt;
    uint32_t dns_servers[2] = { 0x08080808U, 0x01010101U };

    struct { uint32_t state, ip, gateway; uint16_t speed; } __attribute__((packed)) ni = {0};
    ov_sc(60, (uint64_t)&ni, 0, 0);
    if (ni.gateway == 0x0A000202) dns_servers[0] = 0x0A000203; // QEMU user network
    for (int srv = 0; srv < 2; srv++) {
        uint16_t txid = s_dns_txid++;
        uint8_t* q = pkt.data;
        memset(q, 0, 512);
        q[0] = (uint8_t)(txid >> 8); q[1] = (uint8_t)(txid & 0xFF);
        q[2] = 0x01; q[3] = 0x00;
        q[4] = 0x00; q[5] = 0x01;
        int pos = 12;
        const char* p = host;
        while (*p && pos < 240) {
            const char* dot = p;
            while (*dot && *dot != '.') dot++;
            int l = (int)(dot - p);
            if (l <= 0 || l > 63) break;
            q[pos++] = (uint8_t)l;
            for (int k = 0; k < l; k++) q[pos++] = (uint8_t)p[k];
            p = (*dot == '.') ? (dot + 1) : dot;
        }
        q[pos++] = 0x00;
        q[pos++] = 0x00; q[pos++] = 0x01;
        q[pos++] = 0x00; q[pos++] = 0x01;

        pkt.ip   = dns_servers[srv];
        pkt.port = 53;
        pkt.len  = (uint16_t)pos;

        for (int attempt = 0; attempt < 3; attempt++) {
            ov_udp_send(sock, &pkt);
            for (int w = 0; w < 60; w++) {
                ov_udp_pkt_t rx;
                if (ov_udp_recv(sock, &rx) > 0 && rx.len >= 12) {
                    uint16_t rxid = ((uint16_t)rx.data[0] << 8) | rx.data[1];
                    if (rxid != txid) continue;
                    uint16_t ancount = ((uint16_t)rx.data[6] << 8) | rx.data[7];
                    int rpos = 12;
                    while (rpos < rx.len && rx.data[rpos] != 0) {
                        if ((rx.data[rpos] & 0xC0) == 0xC0) { rpos += 2; break; }
                        rpos += 1 + rx.data[rpos];
                    }
                    if (rpos < rx.len && rx.data[rpos] == 0) rpos++;
                    rpos += 4;
                    for (uint16_t a = 0; a < ancount && rpos + 12 <= rx.len; a++) {
                        if ((rx.data[rpos] & 0xC0) == 0xC0) rpos += 2;
                        else {
                            while (rpos < rx.len && rx.data[rpos] != 0) rpos += 1 + rx.data[rpos];
                            rpos++;
                        }
                        if (rpos + 10 > rx.len) break;
                        uint16_t rtype = ((uint16_t)rx.data[rpos] << 8) | rx.data[rpos + 1];
                        uint16_t rdlen = ((uint16_t)rx.data[rpos + 8] << 8) | rx.data[rpos + 9];
                        rpos += 10;
                        if (rtype == 1 && rdlen == 4 && rpos + 4 <= rx.len) {
                            uint32_t ip = ((uint32_t)rx.data[rpos] << 24) |
                            ((uint32_t)rx.data[rpos + 1] << 16) |
                            ((uint32_t)rx.data[rpos + 2] << 8) |
                            (uint32_t)rx.data[rpos + 3];
                            ov_udp_close(sock);
                            if (s_dns_cache_n < 32) {
                                strlcpy_s(s_dns_cache[s_dns_cache_n].host, host, 128);
                                s_dns_cache[s_dns_cache_n].ip = ip;
                                s_dns_cache_n++;
                            }
                            *out_ip = ip;
                            return 1;
                        }
                        rpos += rdlen;
                    }
                }
                ov_sleep(15);
            }
        }
    }
    ov_udp_close(sock);
    return 0;
}

// ---- BearSSL Permissive Leaf-Key X.509 Extractor ----
typedef struct {
    const br_x509_class* vtable;
    br_x509_decoder_context dec;
    int got_leaf;
    int leaf_done;
    int err;
} ov_x509_noverify_t;

static void x509_start_chain(const br_x509_class** ctx, const char* server_name) {
    (void)server_name;
    ov_x509_noverify_t* xc = (ov_x509_noverify_t*)ctx;
    xc->got_leaf  = 0;
    xc->leaf_done = 0;
    xc->err       = 0;
}
static void x509_start_cert(const br_x509_class** ctx, uint32_t length) {
    (void)length;
    ov_x509_noverify_t* xc = (ov_x509_noverify_t*)ctx;
    if (!xc->got_leaf) {
        br_x509_decoder_init(&xc->dec, 0, 0);
        xc->got_leaf = 1;
    }
}
static void x509_append(const br_x509_class** ctx, const unsigned char* buf, size_t len) {
    ov_x509_noverify_t* xc = (ov_x509_noverify_t*)ctx;
    if (xc->got_leaf && !xc->leaf_done) {
        br_x509_decoder_push(&xc->dec, buf, len);
    }
}
static void x509_end_cert(const br_x509_class** ctx) {
    ov_x509_noverify_t* xc = (ov_x509_noverify_t*)ctx;
    if (xc->got_leaf && !xc->leaf_done) {
        xc->leaf_done = 1;
        xc->err = br_x509_decoder_last_error(&xc->dec);
    }
}
static unsigned x509_end_chain(const br_x509_class** ctx) {
    ov_x509_noverify_t* xc = (ov_x509_noverify_t*)ctx;
    return xc->err ? (unsigned)xc->err : 0;
}
static const br_x509_pkey* x509_get_pkey(const br_x509_class* const* ctx, unsigned* usages) {
    const ov_x509_noverify_t* xc = (const ov_x509_noverify_t*)ctx;
    if (usages) *usages = BR_KEYTYPE_KEYX | BR_KEYTYPE_SIGN;
    return br_x509_decoder_get_pkey((br_x509_decoder_context*)&xc->dec);
}

static const br_x509_class s_x509_vtable = {
    sizeof(ov_x509_noverify_t),
    x509_start_chain,
    x509_start_cert,
    x509_append,
    x509_end_cert,
    x509_end_chain,
    x509_get_pkey
};

// ---- BearSSL TCP I/O Callbacks ----
static uint32_t s_read_timeout_ms = 8000;

static int tcp_read_cb(void* ctx, unsigned char* buf, size_t len) {
    int sock = *(int*)ctx;
    uint64_t t0 = ov_ms();
    while (ov_ms() - t0 < s_read_timeout_ms) {
        int64_t r = ov_tcp_recv(sock, buf, (uint32_t)len);
        if (r > 0) return (int)r;
        if (r < 0) return -1;
        ov_sleep(5);
    }
    return -1;
}

static int tcp_write_cb(void* ctx, const unsigned char* buf, size_t len) {
    int sock = *(int*)ctx;
    uint64_t t0 = ov_ms();
    while (ov_ms() - t0 < 5000) {
        int64_t r = ov_tcp_send(sock, buf, (uint32_t)len);
        if (r > 0) return (int)r;
        if (r < 0) return -1;
        ov_sleep(5);
    }
    return -1;
}

// ---- URL Parsing & Encoding ----
void url_encode(const char* src, char* dst, int max_dst) {
    static const char hx[] = "0123456789ABCDEF";
    int j = 0;
    for (int i = 0; src[i] && j < max_dst - 4; i++) {
        unsigned char c = (unsigned char)src[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
            dst[j++] = (char)c;
            } else if (c == ' ') {
                dst[j++] = '+';
            } else {
                dst[j++] = '%';
                dst[j++] = hx[(c >> 4) & 0xF];
                dst[j++] = hx[c & 0xF];
            }
    }
    dst[j] = '\0';
}

static int parse_url(const char* url, int* is_https, char* host, int hmax, uint16_t* port, char* path, int pmax) {
    const char* p = url;
    if (ci_cmp_n(p, "https://", 8) == 0) {
        *is_https = 1; *port = 443; p += 8;
    } else if (ci_cmp_n(p, "http://", 7) == 0) {
        *is_https = 0; *port = 80; p += 7;
    } else {
        *is_https = 1; *port = 443;
    }
    int hi = 0;
    while (*p && *p != '/' && *p != ':' && *p != '?' && *p != '#' && hi < hmax - 1) host[hi++] = *p++;
    host[hi] = '\0';
    if (!hi) return 0;
    if (*p == ':') {
        p++;
        uint32_t prt = 0;
        while (*p >= '0' && *p <= '9') { prt = prt * 10 + (uint32_t)(*p - '0'); p++; }
        if (prt > 0 && prt <= 65535) *port = (uint16_t)prt;
    }
    // Отрезаем #fragment (он не отправляется на сервер)
    char raw_path[512];
    int pi = 0;
    if (*p == '/') {
        while (*p && *p != '#' && pi < (int)sizeof(raw_path) - 1) raw_path[pi++] = *p++;
        raw_path[pi] = '\0';
    } else if (*p == '?') {
        raw_path[pi++] = '/';
        while (*p && *p != '#' && pi < (int)sizeof(raw_path) - 1) raw_path[pi++] = *p++;
        raw_path[pi] = '\0';
    } else {
        strlcpy_s(raw_path, "/", sizeof(raw_path));
    }
    encode_http_path(raw_path, path, pmax);
    return 1;
}

void url_resolve(const char* base_url, const char* href, char* out, int max_out) {
    if (!href || !href[0]) { strlcpy_s(out, base_url, max_out); return; }
    if (ci_cmp_n(href, "http://", 7) == 0 || ci_cmp_n(href, "https://", 8) == 0) {
        strlcpy_s(out, href, max_out);
        return;
    }
    int https = 1; uint16_t port = 443;
    char host[128], path[256];
    if (!parse_url(base_url, &https, host, sizeof(host), &port, path, sizeof(path))) {
        strlcpy_s(out, href, max_out);
        return;
    }
    const char* scheme = https ? "https://" : "http://";
    if (href[0] == '/' && href[1] == '/') {
        strlcpy_s(out, https ? "https:" : "http:", max_out);
        int l = (int)strlen(out);
        strlcpy_s(out + l, href, max_out - l);
        return;
    }
    strlcpy_s(out, scheme, max_out);
    int l = (int)strlen(out);
    strlcpy_s(out + l, host, max_out - l);
    l = (int)strlen(out);
    if (href[0] == '/') {
        strlcpy_s(out + l, href, max_out - l);
    } else {
        char* last_sl = strrchr(path, '/');
        if (last_sl) *(last_sl + 1) = '\0'; else strlcpy_s(path, "/", sizeof(path));
        strlcpy_s(out + l, path, max_out - l);
        l = (int)strlen(out);
        strlcpy_s(out + l, href, max_out - l);
    }
}

// ---- Chunked Transfer-Encoding decoder ----
static int decode_chunked(char* buf, int len) {
    int r = 0, w = 0;
    while (r < len) {
        int csz = 0, any = 0;
        while (r < len) {
            char c = buf[r];
            if (c >= '0' && c <= '9') { csz = (csz << 4) | (c - '0'); any = 1; r++; }
            else if (c >= 'a' && c <= 'f') { csz = (csz << 4) | (c - 'a' + 10); any = 1; r++; }
            else if (c >= 'A' && c <= 'F') { csz = (csz << 4) | (c - 'A' + 10); any = 1; r++; }
            else break;
        }
        while (r < len && buf[r] != '\n') r++;
        if (r < len && buf[r] == '\n') r++;
        if (!any || csz <= 0) break;
        if (r + csz > len) csz = len - r;
        memmove(buf + w, buf + r, (size_t)csz);
        w += csz;
        r += csz;
        if (r < len && buf[r] == '\r') r++;
        if (r < len && buf[r] == '\n') r++;
    }
    buf[w] = '\0';
    return w;
}

// ---- Early completion check ----
static int http_body_complete(const char* buf, int len) {
    const char* sep = NULL;
    for (int i = 0; i <= len - 4; i++) {
        if (buf[i] == '\r' && buf[i + 1] == '\n' && buf[i + 2] == '\r' && buf[i + 3] == '\n') {
            sep = buf + i;
            break;
        }
    }
    if (!sep) return 0;

    int hdr_len  = (int)(sep - buf);
    int body_len = len - hdr_len - 4;

    for (int i = 0; i < hdr_len - 15; i++) {
        if (ci_cmp_n(buf + i, "content-length:", 15) == 0) {
            const char* p = buf + i + 15;
            while (p < sep && (*p == ' ' || *p == '\t')) p++;
            int cl = 0;
            while (p < sep && *p >= '0' && *p <= '9') {
                cl = cl * 10 + (*p - '0');
                p++;
            }
            if (cl > 0 && body_len >= cl) return 1;
            break;
        }
    }

    if (body_len >= 5 && memcmp(buf + len - 5, "0\r\n\r\n", 5) == 0) {
        return 1;
    }
    return 0;
}

// ---- Извлечение <meta http-equiv="refresh" content="0;url=..."> ----
static int extract_meta_refresh(const char* body, int blen, char* out_url, int max_out) {
    if (blen <= 0 || blen > 4096) return 0;
    const char* m = ci_strstr(body, "http-equiv");
    if (!m) return 0;
    const char* ref = ci_strstr(m, "refresh");
    if (!ref || ref - m > 40) return 0;
    const char* u = ci_strstr(ref, "url=");
    if (!u || u - ref > 80) return 0;
    u += 4;
    while (*u == ' ' || *u == '\'' || *u == '"') u++;
    int i = 0;
    while (*u && *u != '"' && *u != '\'' && *u != '>' && *u != ' ' && i < max_out - 1) {
        if (u[0] == '&' && ci_cmp_n(u, "&amp;", 5) == 0) {
            out_url[i++] = '&';
            u += 5;
        } else {
            out_url[i++] = *u++;
        }
    }
    out_url[i] = '\0';
    return i > 0;
}

// ---- BearSSL static contexts ----
static br_ssl_client_context   s_sc;
static br_x509_minimal_context s_xc_dummy;
static ov_x509_noverify_t      s_xc;
static unsigned char           s_iobuf[BR_SSL_BUFSIZE_BIDI];
static br_sslio_context        s_ioc;
static char                    s_raw_rx[524288];

int http_fetch(const char* url, char* out_body, int max_body, http_resp_t* resp,
               void (*status_cb)(const char* msg)) {
    memset(resp, 0, sizeof(*resp));
    strlcpy_s(resp->final_url, url, sizeof(resp->final_url));

    // Если status_cb == NULL, это фоновая подгрузка картинки — ставим короткие таймауты
    int fast_mode = (status_cb == NULL);
    uint32_t hs_timeout   = fast_mode ? 3000 : 7000;
    uint32_t body_timeout = fast_mode ? 1000 : 2000;
    uint32_t total_limit  = fast_mode ? 3500 : 10000;

    char cur_url[512];
    strlcpy_s(cur_url, url, sizeof(cur_url));

    for (int hop = 0; hop < 6; hop++) {
        int is_https = 1;
        uint16_t port = 443;
        char host[128], path[512];
        if (!parse_url(cur_url, &is_https, host, sizeof(host), &port, path, sizeof(path))) {
            strlcpy_s(resp->error, "Invalid URL", sizeof(resp->error));
            return -1;
        }
        resp->is_https = is_https;
        strlcpy_s(resp->final_url, cur_url, sizeof(resp->final_url));

        if (status_cb) status_cb("DNS: resolving host...");
        uint32_t ip = 0;
        if (!dns_resolve(host, &ip)) {
            strlcpy_s(resp->error, "DNS lookup failed (check gateway/internet)", sizeof(resp->error));
            return -2;
        }

        if (status_cb) status_cb(is_https ? "TCP: connecting (port 443)..." : "TCP: connecting (port 80)...");
        int sock = ov_tcp_connect(ip, port);
        if (sock < 0) {
            strlcpy_s(resp->error, "TCP connect failed", sizeof(resp->error));
            return -3;
        }

        static char req[1024];
        int rl = 0;
        const char* parts[] = {
            "GET ", path, " HTTP/1.1\r\n"
            "Host: ", host, "\r\n"
            "User-Agent: Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 overWeb/1.0\r\n"
            "Sec-CH-Prefers-Color-Scheme: dark\r\n"
            "Accept: text/html,application/xhtml+xml,image/png,image/bmp,*/*;q=0.8\r\n"
            "Accept-Language: ru-RU,ru;q=0.9,en-US;q=0.8\r\n"
            "Accept-Encoding: identity\r\n"
            "Connection: close\r\n\r\n", NULL
        };
        for (int i = 0; parts[i]; i++) {
            const char* s = parts[i];
            while (*s && rl < (int)sizeof(req) - 1) req[rl++] = *s++;
        }
        req[rl] = '\0';

        int rx_tot = 0;
        if (is_https) {
            if (status_cb) status_cb("TLS 1.2: BearSSL handshake...");
            br_ssl_client_init_full(&s_sc, &s_xc_dummy, NULL, 0);
            s_xc.vtable = &s_x509_vtable;
            br_ssl_engine_set_x509(&s_sc.eng, &s_xc.vtable);
            br_ssl_engine_set_buffer(&s_sc.eng, s_iobuf, sizeof(s_iobuf), 1);

            uint64_t seed[4];
            for (int k = 0; k < 4; k++) {
                uint32_t lo, hi;
                __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
                seed[k] = (((uint64_t)hi << 32) | lo) ^ (ov_ms() * (uint64_t)(k + 17));
            }
            br_ssl_engine_inject_entropy(&s_sc.eng, seed, sizeof(seed));
            br_ssl_client_reset(&s_sc, host, 0);
            br_sslio_init(&s_ioc, &s_sc.eng, tcp_read_cb, &sock, tcp_write_cb, &sock);

            s_read_timeout_ms = hs_timeout;
            if (br_sslio_write_all(&s_ioc, req, (size_t)rl) < 0 || br_sslio_flush(&s_ioc) < 0) {
                int err = br_ssl_engine_last_error(&s_sc.eng);
                ov_tcp_close(sock);
                strlcpy_s(resp->error, "TLS handshake/send failed (BearSSL err=", sizeof(resp->error));
                append_int(resp->error, (int)sizeof(resp->error), err);
                int l = (int)strlen(resp->error);
                if (l < (int)sizeof(resp->error) - 1) { resp->error[l++] = ')'; resp->error[l] = '\0'; }
                return -4;
            }

            if (status_cb) status_cb("HTTPS: downloading page...");
            s_read_timeout_ms = body_timeout;
            uint64_t dl_start = ov_ms();
            while (rx_tot < (int)sizeof(s_raw_rx) - 1 && (ov_ms() - dl_start) < total_limit) {
                int r = br_sslio_read(&s_ioc, s_raw_rx + rx_tot, (size_t)(sizeof(s_raw_rx) - 1 - rx_tot));
                if (r <= 0) break;
                rx_tot += r;
                if (http_body_complete(s_raw_rx, rx_tot)) break;
            }
        } else {
            if (status_cb) status_cb("HTTP: downloading page...");
            if (ov_tcp_send(sock, req, (uint32_t)rl) <= 0) {
                ov_tcp_close(sock);
                strlcpy_s(resp->error, "HTTP send failed", sizeof(resp->error));
                return -4;
            }
            uint64_t t0 = ov_ms();
            while (rx_tot < (int)sizeof(s_raw_rx) - 1 && (ov_ms() - t0) < body_timeout) {
                int64_t r = ov_tcp_recv(sock, s_raw_rx + rx_tot, (uint32_t)(sizeof(s_raw_rx) - 1 - rx_tot));
                if (r > 0) {
                    rx_tot += (int)r;
                    t0 = ov_ms();
                    if (http_body_complete(s_raw_rx, rx_tot)) break;
                } else if (r < 0) {
                    break;
                } else {
                    ov_sleep(5);
                }
            }
        }
        ov_tcp_close(sock);
        s_raw_rx[rx_tot] = '\0';

        if (rx_tot <= 0) {
            strlcpy_s(resp->error, "Empty response from server", sizeof(resp->error));
            return -5;
        }

        char* sep = strstr(s_raw_rx, "\r\n\r\n");
        int hdr_len = sep ? (int)(sep - s_raw_rx) : 0;
        char* body = sep ? (sep + 4) : s_raw_rx;
        int blen = sep ? (rx_tot - hdr_len - 4) : rx_tot;

        int code = 200;
        const char* sp = strchr(s_raw_rx, ' ');
        if (sp && sp < body) {
            code = 0;
            sp++;
            while (*sp >= '0' && *sp <= '9') { code = code * 10 + (*sp - '0'); sp++; }
        }
        resp->status_code = code;

        // 301/302/303/307/308 HTTP redirects
        if (sep && (code == 301 || code == 302 || code == 303 || code == 307 || code == 308)) {
            char save = *sep;
            *sep = '\0';
            const char* loc = ci_strstr(s_raw_rx, "\nlocation:");
            if (loc) {
                loc += 10;
                while (*loc == ' ' || *loc == '\t') loc++;
                char next_href[512];
                int ni = 0;
                while (*loc && *loc != '\r' && *loc != '\n' && ni < (int)sizeof(next_href) - 1)
                    next_href[ni++] = *loc++;
                next_href[ni] = '\0';
                *sep = save;
                char resolved[512];
                url_resolve(cur_url, next_href, resolved, sizeof(resolved));
                strlcpy_s(cur_url, resolved, sizeof(cur_url));
                continue;
            }
            *sep = save;
        }

        int is_chunked = 0;
        if (sep) {
            char save = *sep;
            *sep = '\0';
            if (ci_strstr(s_raw_rx, "transfer-encoding:") && ci_strstr(s_raw_rx, "chunked"))
                is_chunked = 1;
            *sep = save;
        }
        if (is_chunked) blen = decode_chunked(body, blen);

        // <meta http-equiv="refresh"> redirect (для DuckDuckGo и др. страниц без JS)
        if (!fast_mode && blen > 0 && blen < 4096) {
            body[blen] = '\0';
            char meta_href[384];
            if (extract_meta_refresh(body, blen, meta_href, sizeof(meta_href))) {
                char resolved[512];
                url_resolve(cur_url, meta_href, resolved, sizeof(resolved));
                if (strcmp(resolved, cur_url) != 0) {
                    strlcpy_s(cur_url, resolved, sizeof(cur_url));
                    continue;
                }
            }
        }

        if (blen >= max_body) blen = max_body - 1;
        memcpy(out_body, body, (size_t)blen);
        out_body[blen] = '\0';
        resp->body_len = blen;
        return 0;
    }

    strlcpy_s(resp->error, "Too many redirects", sizeof(resp->error));
    return -6;
               }
