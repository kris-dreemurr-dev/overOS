// =============================================================================
// mtproto.c — реальная реализация Telegram MTProto 2.0 (Abridged TCP, RSA-2048
// rsa_pad, DH-2048, AES-256-IGE, auth.exportLoginToken QR-вход, миграция DC,
// messages.getDialogs и messages.sendMessage) на BearSSL + POSIX AF_INET.
// =============================================================================

#include "mtproto.h"
#include "tg_keys.h"
#include "bearssl.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <sys/random.h>

static const char* const k_dc_ips[6] = {
    "",
    "149.154.175.53",  // DC1
    "149.154.167.50",  // DC2
    "149.154.175.100", // DC3
    "149.154.167.91",  // DC4
    "91.108.56.130",   // DC5
};

static void rand_bytes(uint8_t* dst, size_t n) {
    size_t got = 0;
    while (got < n) {
        ssize_t r = getrandom(dst + got, n - got, 0);
        if (r > 0) got += (size_t)r;
        else {
            uint64_t t = (uint64_t)time(NULL) ^ ((uint64_t)(uintptr_t)dst);
            for (size_t i = got; i < n; i++) {
                t = t * 6364136223846793005ULL + 1442695040888963407ULL;
                dst[i] = (uint8_t)(t >> 56);
            }
            break;
        }
    }
}

static void sha1(const uint8_t* data, size_t len, uint8_t out[20]) {
    br_sha1_context sc;
    br_sha1_init(&sc);
    br_sha1_update(&sc, data, len);
    br_sha1_out(&sc, out);
}

static void sha256(const uint8_t* data, size_t len, uint8_t out[32]) {
    br_sha256_context sc;
    br_sha256_init(&sc);
    br_sha256_update(&sc, data, len);
    br_sha256_out(&sc, out);
}

// AES-256-IGE поверх BearSSL (1-блочный CBC с нулевым IV = чистый AES-ECB блок)
static void aes256_ige_encrypt(const uint8_t* in, uint8_t* out, size_t len,
                               const uint8_t key[32], const uint8_t iv[32]) {
    br_aes_big_cbcenc_keys kc;
    br_aes_big_cbcenc_init(&kc, key, 32);
    uint8_t iv1[16], iv2[16], zero[16], blk[16], x_prev[16];
    memcpy(iv1, iv, 16);
    memcpy(iv2, iv + 16, 16);
    memset(zero, 0, 16);
    for (size_t off = 0; off < len; off += 16) {
        memcpy(x_prev, in + off, 16);
        for (int i = 0; i < 16; i++) blk[i] = x_prev[i] ^ iv1[i];
        memset(zero, 0, 16);
        br_aes_big_cbcenc_run(&kc, zero, blk, 16);
        for (int i = 0; i < 16; i++) {
            out[off + i] = blk[i] ^ iv2[i];
            iv1[i] = out[off + i];
            iv2[i] = x_prev[i];
        }
    }
}

static void aes256_ige_decrypt(const uint8_t* in, uint8_t* out, size_t len,
                               const uint8_t key[32], const uint8_t iv[32]) {
    br_aes_big_cbcdec_keys kc;
    br_aes_big_cbcdec_init(&kc, key, 32);
    uint8_t iv1[16], iv2[16], zero[16], blk[16], y_prev[16];
    memcpy(iv1, iv, 16);
    memcpy(iv2, iv + 16, 16);
    for (size_t off = 0; off < len; off += 16) {
        memcpy(y_prev, in + off, 16);
        for (int i = 0; i < 16; i++) blk[i] = y_prev[i] ^ iv2[i];
        memset(zero, 0, 16);
        br_aes_big_cbcdec_run(&kc, zero, blk, 16);
        for (int i = 0; i < 16; i++) {
            out[off + i] = blk[i] ^ iv1[i];
            iv1[i] = y_prev[i];
            iv2[i] = out[off + i];
        }
    }
}

// --- TL буфер чтения / записи ---
typedef struct {
    uint8_t* buf;
    size_t   cap;
    size_t   pos;
} tl_buf_t;

static void tl_w32(tl_buf_t* b, uint32_t v) {
    if (b->pos + 4 <= b->cap) { memcpy(b->buf + b->pos, &v, 4); b->pos += 4; }
}
static void tl_w64(tl_buf_t* b, uint64_t v) {
    if (b->pos + 8 <= b->cap) { memcpy(b->buf + b->pos, &v, 8); b->pos += 8; }
}
static void tl_wraw(tl_buf_t* b, const void* p, size_t n) {
    if (b->pos + n <= b->cap) { memcpy(b->buf + b->pos, p, n); b->pos += n; }
}
static void tl_wbytes(tl_buf_t* b, const uint8_t* p, size_t n) {
    size_t hdr_len;
    if (n < 254) {
        if (b->pos + 1 > b->cap) return;
        b->buf[b->pos++] = (uint8_t)n;
        hdr_len = 1;
    } else {
        if (b->pos + 4 > b->cap) return;
        b->buf[b->pos++] = 254;
        b->buf[b->pos++] = (uint8_t)(n & 0xFF);
        b->buf[b->pos++] = (uint8_t)((n >> 8) & 0xFF);
        b->buf[b->pos++] = (uint8_t)((n >> 16) & 0xFF);
        hdr_len = 4;
    }
    tl_wraw(b, p, n);
    size_t pad = (4 - ((hdr_len + n) % 4)) % 4;
    uint8_t z[4] = {0, 0, 0, 0};
    tl_wraw(b, z, pad);
}
static void tl_wstr(tl_buf_t* b, const char* s) {
    tl_wbytes(b, (const uint8_t*)s, strlen(s));
}

static uint32_t tl_r32(tl_buf_t* b) {
    if (b->pos + 4 > b->cap) return 0;
    uint32_t v; memcpy(&v, b->buf + b->pos, 4); b->pos += 4; return v;
}
static uint64_t tl_r64(tl_buf_t* b) {
    if (b->pos + 8 > b->cap) return 0;
    uint64_t v; memcpy(&v, b->buf + b->pos, 8); b->pos += 8; return v;
}
static size_t tl_rbytes(tl_buf_t* b, uint8_t* out, size_t max_out) {
    if (b->pos >= b->cap) return 0;
    uint8_t first = b->buf[b->pos++];
    size_t len, hdr;
    if (first < 254) {
        len = first; hdr = 1;
    } else {
        if (b->pos + 3 > b->cap) return 0;
        len = (size_t)b->buf[b->pos] | ((size_t)b->buf[b->pos + 1] << 8) | ((size_t)b->buf[b->pos + 2] << 16);
        b->pos += 3; hdr = 4;
    }
    if (b->pos + len > b->cap) return 0;
    size_t take = len < max_out ? len : max_out;
    if (out && take) memcpy(out, b->buf + b->pos, take);
    b->pos += len;
    size_t pad = (4 - ((hdr + len) % 4)) % 4;
    if (b->pos + pad <= b->cap) b->pos += pad;
    return len;
}

// --- Факторизация 64-битного pq = p * q (Pollard's Rho) ---
static uint64_t gcd64(uint64_t a, uint64_t b) {
    while (b) { uint64_t t = a % b; a = b; b = t; }
    return a;
}
static uint64_t mulmod64(uint64_t a, uint64_t b, uint64_t m) {
    return (uint64_t)(((__uint128_t)a * b) % m);
}
static void factorize_pq(uint64_t pq, uint64_t* out_p, uint64_t* out_q) {
    if ((pq & 1) == 0) { *out_p = 2; *out_q = pq / 2; return; }
    for (uint64_t c = 1; c < 100; c++) {
        uint64_t x = 2, y = 2, d = 1;
        while (d == 1) {
            x = (mulmod64(x, x, pq) + c) % pq;
            y = (mulmod64(y, y, pq) + c) % pq;
            y = (mulmod64(y, y, pq) + c) % pq;
            uint64_t diff = x > y ? x - y : y - x;
            d = gcd64(diff, pq);
        }
        if (d > 1 && d < pq) {
            uint64_t q = pq / d;
            if (d < q) { *out_p = d; *out_q = q; }
            else       { *out_p = q; *out_q = d; }
            return;
        }
    }
    *out_p = 1; *out_q = pq;
}

// --- TCP транспорт (MTProto Abridged) ---
static int tcp_send_all(int sock, const uint8_t* data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(sock, data + sent, len - sent, 0);
        if (n <= 0) return -1;
        sent += (size_t)n;
    }
    return 0;
}

static int tcp_recv_all(int sock, uint8_t* data, size_t len) {
    size_t got = 0;
    while (got < len) {
        ssize_t n = recv(sock, data + got, len - got, 0);
        if (n <= 0) return -1;
        got += (size_t)n;
    }
    return 0;
}

static int abridged_send(int sock, const uint8_t* payload, size_t len) {
    size_t words = len / 4;
    uint8_t hdr[4];
    size_t hlen;
    if (words < 0x7F) {
        hdr[0] = (uint8_t)words;
        hlen = 1;
    } else {
        hdr[0] = 0x7F;
        hdr[1] = (uint8_t)(words & 0xFF);
        hdr[2] = (uint8_t)((words >> 8) & 0xFF);
        hdr[3] = (uint8_t)((words >> 16) & 0xFF);
        hlen = 4;
    }
    if (tcp_send_all(sock, hdr, hlen) < 0) return -1;
    return tcp_send_all(sock, payload, len);
}

static int abridged_recv(int sock, uint8_t* out, size_t cap) {
    uint8_t b0;
    if (tcp_recv_all(sock, &b0, 1) < 0) return -1;
    size_t words;
    if (b0 < 0x7F) {
        words = b0;
    } else {
        uint8_t ext[3];
        if (tcp_recv_all(sock, ext, 3) < 0) return -1;
        words = (size_t)ext[0] | ((size_t)ext[1] << 8) | ((size_t)ext[2] << 16);
    }
    size_t len = words * 4;
    if (len == 0 || len > cap) return -1;
    if (tcp_recv_all(sock, out, len) < 0) return -1;
    return (int)len;
}

static int64_t next_msg_id(mt_ctx_t* c) {
    int64_t t = (int64_t)time(NULL) + c->time_offset;
    int64_t id = (t << 32) & ~3LL;
    if (id <= c->last_msg_id) id = (c->last_msg_id + 4) & ~3LL;
    c->last_msg_id = id;
    return id;
}

static int send_unencrypted(mt_ctx_t* c, const uint8_t* body, size_t len) {
    uint8_t pkt[2048];
    if (20 + len > sizeof(pkt)) return -1;
    tl_buf_t b = { pkt, sizeof(pkt), 0 };
    tl_w64(&b, 0);
    tl_w64(&b, (uint64_t)next_msg_id(c));
    tl_w32(&b, (uint32_t)len);
    tl_wraw(&b, body, len);
    return abridged_send(c->sock, pkt, b.pos);
}

static int recv_unencrypted(mt_ctx_t* c, uint8_t* out, size_t cap) {
    uint8_t pkt[4096];
    int n = abridged_recv(c->sock, pkt, sizeof(pkt));
    if (n < 20) return -1;
    tl_buf_t b = { pkt, (size_t)n, 0 };
    uint64_t ak = tl_r64(&b);
    (void)ak;
    (void)tl_r64(&b); // msg_id
    uint32_t mlen = tl_r32(&b);
    if (mlen > cap || 20 + mlen > (size_t)n) return -1;
    memcpy(out, pkt + 20, mlen);
    return (int)mlen;
}

// --- MTProto 2.0 rsa_pad ---
static int rsa_pad_encrypt(const uint8_t* data, size_t dlen, const tg_rsa_key_t* key, uint8_t out256[256]) {
    if (dlen > 144) return -1;
    uint8_t dwp[192], dpr[192], tk[32], dwh[224], aes_enc[224], zero_iv[32];
    memset(zero_iv, 0, 32);

    for (int tries = 0; tries < 64; tries++) {
        memcpy(dwp, data, dlen);
        rand_bytes(dwp + dlen, 192 - dlen);
        for (int i = 0; i < 192; i++) dpr[i] = dwp[191 - i];

        rand_bytes(tk, 32);
        br_sha256_context sc;
        br_sha256_init(&sc);
        br_sha256_update(&sc, tk, 32);
        br_sha256_update(&sc, dwp, 192);
        uint8_t h[32];
        br_sha256_out(&sc, h);

        memcpy(dwh, dpr, 192);
        memcpy(dwh + 192, h, 32);
        aes256_ige_encrypt(dwh, aes_enc, 224, tk, zero_iv);

        uint8_t h_aes[32];
        sha256(aes_enc, 224, h_aes);
        for (int i = 0; i < 32; i++) out256[i] = tk[i] ^ h_aes[i];
        memcpy(out256 + 32, aes_enc, 224);

        if (memcmp(out256, key->n, 256) < 0) {
            br_rsa_public_key pk;
            pk.n = (unsigned char*)key->n;
            pk.nlen = 256;
            pk.e = (unsigned char*)key->e;
            pk.elen = 3;
            if (br_rsa_i31_public(out256, 256, &pk) == 1) return 0;
        }
    }
    return -1;
}

void mt_init(mt_ctx_t* c, int dc_id) {
    memset(c, 0, sizeof(*c));
    c->sock = -1;
    c->dc_id = (dc_id >= 1 && dc_id <= 5) ? dc_id : 2;
    rand_bytes((uint8_t*)&c->session_id, 8);
}

void mt_set_proxy(mt_ctx_t* c, const char* host_port) {
    c->proxy_host[0] = '\0';
    c->proxy_port = 0;
    if (!host_port || !host_port[0]) return;
    const char* p = host_port;
    if (strncmp(p, "socks5://", 9) == 0) p += 9;
    const char* colon = strchr(p, ':');
    if (!colon) return;
    size_t hlen = (size_t)(colon - p);
    if (hlen == 0 || hlen >= sizeof(c->proxy_host)) return;
    int port = atoi(colon + 1);
    if (port <= 0 || port > 65535) return;
    memcpy(c->proxy_host, p, hlen);
    c->proxy_host[hlen] = '\0';
    c->proxy_port = port;
}

void mt_close(mt_ctx_t* c) {
    if (c->sock >= 0) { close(c->sock); c->sock = -1; }
}

static int socks5_handshake(int s, const char* dst_ip, uint16_t dst_port, char* err, size_t ecap) {
    uint8_t greet[3] = { 0x05, 0x01, 0x00 }; // SOCKS5, 1 method: No Auth
    if (tcp_send_all(s, greet, 3) < 0) { snprintf(err, ecap, "SOCKS5 greet send failed"); return -1; }
    uint8_t gresp[2];
    if (tcp_recv_all(s, gresp, 2) < 0 || gresp[0] != 0x05 || gresp[1] != 0x00) {
        snprintf(err, ecap, "SOCKS5 auth rejected (%02x %02x)", gresp[0], gresp[1]);
        return -1;
    }
    struct in_addr ina;
    if (inet_pton(AF_INET, dst_ip, &ina) != 1) { snprintf(err, ecap, "SOCKS5 bad dst IP"); return -1; }
    uint8_t req[10];
    req[0] = 0x05; req[1] = 0x01; req[2] = 0x00; req[3] = 0x01; // CONNECT IPv4
    memcpy(req + 4, &ina.s_addr, 4);
    req[8] = (uint8_t)(dst_port >> 8);
    req[9] = (uint8_t)(dst_port & 0xFF);
    if (tcp_send_all(s, req, 10) < 0) { snprintf(err, ecap, "SOCKS5 connect send failed"); return -1; }
    uint8_t rrep[4];
    if (tcp_recv_all(s, rrep, 4) < 0 || rrep[0] != 0x05 || rrep[1] != 0x00) {
        snprintf(err, ecap, "SOCKS5 connect failed (rep=0x%02x)", rrep[1]);
        return -1;
    }
    if (rrep[3] == 0x01) { // IPv4 + port
        uint8_t skip[6];
        if (tcp_recv_all(s, skip, 6) < 0) return -1;
    } else if (rrep[3] == 0x03) { // Domain
        uint8_t dlen = 0, skip[260];
        if (tcp_recv_all(s, &dlen, 1) < 0 || tcp_recv_all(s, skip, (size_t)dlen + 2) < 0) return -1;
    } else if (rrep[3] == 0x04) { // IPv6 + port
        uint8_t skip[18];
        if (tcp_recv_all(s, skip, 18) < 0) return -1;
    }
    return 0;
}

int mt_connect(mt_ctx_t* c, int dc_id) {
    mt_close(c);
    if (dc_id >= 1 && dc_id <= 5) c->dc_id = dc_id;
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) { snprintf(c->last_err, sizeof(c->last_err), "socket() failed"); return -1; }

    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    if (c->proxy_host[0] && c->proxy_port > 0) {
        sa.sin_port = htons((uint16_t)c->proxy_port);
        if (inet_pton(AF_INET, c->proxy_host, &sa.sin_addr) != 1) {
            close(s);
            snprintf(c->last_err, sizeof(c->last_err), "invalid proxy IP: %s", c->proxy_host);
            return -1;
        }
        if (connect(s, (struct sockaddr*)&sa, sizeof(sa)) < 0) {
            close(s);
            snprintf(c->last_err, sizeof(c->last_err), "SOCKS5 connect(%s:%d) failed", c->proxy_host, c->proxy_port);
            return -1;
        }
        if (socks5_handshake(s, k_dc_ips[c->dc_id], 443, c->last_err, sizeof(c->last_err)) < 0) {
            close(s);
            return -1;
        }
    } else {
        sa.sin_port = htons(443);
        inet_pton(AF_INET, k_dc_ips[c->dc_id], &sa.sin_addr);
        if (connect(s, (struct sockaddr*)&sa, sizeof(sa)) < 0) {
            close(s);
            snprintf(c->last_err, sizeof(c->last_err), "connect(DC%d %s:443) failed", c->dc_id, k_dc_ips[c->dc_id]);
            return -1;
        }
    }
    uint8_t hdr = 0xEF; // Abridged transport
    if (tcp_send_all(s, &hdr, 1) < 0) {
        close(s);
        snprintf(c->last_err, sizeof(c->last_err), "abridged header send failed");
        return -1;
    }
    c->sock = s;
    return 0;
}

int mt_handshake(mt_ctx_t* c) {
    if (c->sock < 0 && mt_connect(c, c->dc_id) < 0) return -1;

    uint8_t nonce[16], server_nonce[16], new_nonce[32];
    rand_bytes(nonce, 16);
    rand_bytes(new_nonce, 32);

    // 1. req_pq_multi#be7e8ef1
    uint8_t req1[32];
    tl_buf_t b1 = { req1, sizeof(req1), 0 };
    tl_w32(&b1, 0xbe7e8ef1U);
    tl_wraw(&b1, nonce, 16);
    if (send_unencrypted(c, req1, b1.pos) < 0) { snprintf(c->last_err, sizeof(c->last_err), "req_pq send failed"); return -1; }

    uint8_t rep1[1024];
    int n1 = recv_unencrypted(c, rep1, sizeof(rep1));
    if (n1 < 40) { snprintf(c->last_err, sizeof(c->last_err), "resPQ recv failed (%d)", n1); return -1; }
    tl_buf_t r1 = { rep1, (size_t)n1, 0 };
    uint32_t cid = tl_r32(&r1);
    if (cid != 0x05162463U) { snprintf(c->last_err, sizeof(c->last_err), "unexpected resPQ 0x%08x", cid); return -1; }
    r1.pos += 16; // nonce
    memcpy(server_nonce, rep1 + r1.pos, 16); r1.pos += 16;
    uint8_t pq_bytes[16];
    size_t pq_len = tl_rbytes(&r1, pq_bytes, sizeof(pq_bytes));
    uint64_t pq = 0;
    for (size_t i = 0; i < pq_len; i++) pq = (pq << 8) | pq_bytes[i];

    uint32_t vec_id = tl_r32(&r1); (void)vec_id;
    uint32_t nfp = tl_r32(&r1);
    const tg_rsa_key_t* chosen_key = NULL;
    for (uint32_t i = 0; i < nfp; i++) {
        uint64_t fp = tl_r64(&r1);
        for (int k = 0; k < TG_RSA_KEY_COUNT; k++) {
            if (g_tg_rsa_keys[k].fingerprint == fp) { chosen_key = &g_tg_rsa_keys[k]; break; }
        }
    }
    if (!chosen_key) { snprintf(c->last_err, sizeof(c->last_err), "no matching Telegram RSA key"); return -1; }

    uint64_t p_val, q_val;
    factorize_pq(pq, &p_val, &q_val);
    uint8_t p_be[4] = { (uint8_t)(p_val >> 24), (uint8_t)(p_val >> 16), (uint8_t)(p_val >> 8), (uint8_t)p_val };
    uint8_t q_be[4] = { (uint8_t)(q_val >> 24), (uint8_t)(q_val >> 16), (uint8_t)(q_val >> 8), (uint8_t)q_val };

    // 2. p_q_inner_data_dc#a9f55f95 -> rsa_pad -> req_DH_params#d712e4be
    uint8_t inner[144];
    tl_buf_t bi = { inner, sizeof(inner), 0 };
    tl_w32(&bi, 0xa9f55f95U); // p_q_inner_data_dc
    tl_wbytes(&bi, pq_bytes, pq_len);
    tl_wbytes(&bi, p_be, 4);
    tl_wbytes(&bi, q_be, 4);
    tl_wraw(&bi, nonce, 16);
    tl_wraw(&bi, server_nonce, 16);
    tl_wraw(&bi, new_nonce, 32);
    tl_w32(&bi, (uint32_t)c->dc_id);

    uint8_t enc_rsa[256];
    if (rsa_pad_encrypt(inner, bi.pos, chosen_key, enc_rsa) < 0) {
        snprintf(c->last_err, sizeof(c->last_err), "rsa_pad_encrypt failed");
        return -1;
    }

    uint8_t req2[512];
    tl_buf_t b2 = { req2, sizeof(req2), 0 };
    tl_w32(&b2, 0xd712e4beU); // req_DH_params
    tl_wraw(&b2, nonce, 16);
    tl_wraw(&b2, server_nonce, 16);
    tl_wbytes(&b2, p_be, 4);
    tl_wbytes(&b2, q_be, 4);
    tl_w64(&b2, chosen_key->fingerprint);
    tl_wbytes(&b2, enc_rsa, 256);
    if (send_unencrypted(c, req2, b2.pos) < 0) { snprintf(c->last_err, sizeof(c->last_err), "req_DH_params send failed"); return -1; }

    uint8_t rep2[2048];
    int n2 = recv_unencrypted(c, rep2, sizeof(rep2));
    if (n2 < 64) { snprintf(c->last_err, sizeof(c->last_err), "server_DH recv failed (%d)", n2); return -1; }
    tl_buf_t r2 = { rep2, (size_t)n2, 0 };
    uint32_t dh_cid = tl_r32(&r2);
    if (dh_cid != 0xd0e8075cU) { snprintf(c->last_err, sizeof(c->last_err), "server_DH fail 0x%08x", dh_cid); return -1; }
    r2.pos += 32; // nonce + server_nonce
    uint8_t enc_ans[1024];
    size_t enc_ans_len = tl_rbytes(&r2, enc_ans, sizeof(enc_ans));
    if (enc_ans_len == 0 || (enc_ans_len & 15)) { snprintf(c->last_err, sizeof(c->last_err), "bad DH answer len"); return -1; }

    // Derive tmp_aes_key / tmp_aes_iv
    uint8_t ns[48], sn[48], nn[64], h_ns[20], h_sn[20], h_nn[20];
    memcpy(ns, new_nonce, 32); memcpy(ns + 32, server_nonce, 16); sha1(ns, 48, h_ns);
    memcpy(sn, server_nonce, 16); memcpy(sn + 16, new_nonce, 32); sha1(sn, 48, h_sn);
    memcpy(nn, new_nonce, 32); memcpy(nn + 32, new_nonce, 32);    sha1(nn, 64, h_nn);
    uint8_t tmp_key[32], tmp_iv[32];
    memcpy(tmp_key, h_ns, 20);      memcpy(tmp_key + 20, h_sn, 12);
    memcpy(tmp_iv,  h_sn + 12, 8);  memcpy(tmp_iv + 8,   h_nn, 20); memcpy(tmp_iv + 28, new_nonce, 4);

    uint8_t dec_ans[1024];
    aes256_ige_decrypt(enc_ans, dec_ans, enc_ans_len, tmp_key, tmp_iv);

    // Пропускаем 20-байтный SHA1 и читаем server_DH_inner_data#b5890dba
    tl_buf_t rdh = { dec_ans + 20, enc_ans_len - 20, 0 };
    if (tl_r32(&rdh) != 0xb5890dbaU) { snprintf(c->last_err, sizeof(c->last_err), "bad server_DH_inner_data"); return -1; }
    rdh.pos += 32; // nonce + server_nonce
    uint32_t g_val = tl_r32(&rdh);
    uint8_t dh_prime[256], g_a[256];
    if (tl_rbytes(&rdh, dh_prime, 256) != 256 || tl_rbytes(&rdh, g_a, 256) != 256) {
        snprintf(c->last_err, sizeof(c->last_err), "bad dh_prime/g_a size");
        return -1;
    }
    uint32_t server_time = tl_r32(&rdh);
    c->time_offset = (int64_t)server_time - (int64_t)time(NULL);

    // 3. Вычисляем g_b = g^b mod dh_prime и auth_key = g_a^b mod dh_prime
    uint8_t b_exp[256], g_b[256], ak[256];
    rand_bytes(b_exp, 256);
    memset(g_b, 0, 256);
    g_b[252] = (uint8_t)(g_val >> 24);
    g_b[253] = (uint8_t)(g_val >> 16);
    g_b[254] = (uint8_t)(g_val >> 8);
    g_b[255] = (uint8_t)g_val;
    memcpy(ak, g_a, 256);

    br_rsa_public_key dh_pk = { dh_prime, 256, b_exp, 256 };
    if (br_rsa_i31_public(g_b, 256, &dh_pk) != 1 || br_rsa_i31_public(ak, 256, &dh_pk) != 1) {
        snprintf(c->last_err, sizeof(c->last_err), "DH modpow failed");
        return -1;
    }

    // client_DH_inner_data#6643b654
    uint8_t cdh[512];
    tl_buf_t bc = { cdh + 20, sizeof(cdh) - 20, 0 };
    tl_w32(&bc, 0x6643b654U);
    tl_wraw(&bc, nonce, 16);
    tl_wraw(&bc, server_nonce, 16);
    tl_w64(&bc, 0); // retry_id
    tl_wbytes(&bc, g_b, 256);
    sha1(cdh + 20, bc.pos, cdh);
    size_t cdh_len = 20 + bc.pos;
    size_t pad = (16 - (cdh_len & 15)) & 15;
    rand_bytes(cdh + cdh_len, pad);
    cdh_len += pad;

    uint8_t enc_cdh[512];
    aes256_ige_encrypt(cdh, enc_cdh, cdh_len, tmp_key, tmp_iv);

    uint8_t req3[1024];
    tl_buf_t b3 = { req3, sizeof(req3), 0 };
    tl_w32(&b3, 0xf5045f1fU); // set_client_DH_params
    tl_wraw(&b3, nonce, 16);
    tl_wraw(&b3, server_nonce, 16);
    tl_wbytes(&b3, enc_cdh, cdh_len);
    if (send_unencrypted(c, req3, b3.pos) < 0) { snprintf(c->last_err, sizeof(c->last_err), "set_client_DH send failed"); return -1; }

    uint8_t rep3[256];
    int n3 = recv_unencrypted(c, rep3, sizeof(rep3));
    if (n3 < 40) { snprintf(c->last_err, sizeof(c->last_err), "dh_gen recv failed"); return -1; }
    tl_buf_t r3 = { rep3, (size_t)n3, 0 };
    uint32_t gen_cid = tl_r32(&r3);
    if (gen_cid != 0x3bcbf734U) { // dh_gen_ok
        snprintf(c->last_err, sizeof(c->last_err), "dh_gen not ok: 0x%08x", gen_cid);
        return -1;
    }

    memcpy(c->auth_key, ak, 256);
    uint8_t ak_sha1[20];
    sha1(c->auth_key, 256, ak_sha1);
    memcpy(&c->auth_key_id, ak_sha1 + 12, 8);
    uint64_t nn0, sn0;
    memcpy(&nn0, new_nonce, 8);
    memcpy(&sn0, server_nonce, 8);
    c->server_salt = nn0 ^ sn0;
    c->has_auth_key = 1;
    c->seq_no = 0;
    c->inited_layer = 0;
    c->last_err[0] = '\0';
    return 0;
}

// --- MTProto 2.0 шифрование / дешифрование RPC ---
static void mt2_kdf(const uint8_t auth_key[256], const uint8_t msg_key[16], int x,
                    uint8_t aes_key[32], uint8_t aes_iv[32]) {
    uint8_t buf[52], sa[32], sb[32];
    memcpy(buf, msg_key, 16); memcpy(buf + 16, auth_key + x, 36);
    sha256(buf, 52, sa);
    memcpy(buf, auth_key + 40 + x, 36); memcpy(buf + 36, msg_key, 16);
    sha256(buf, 52, sb);
    memcpy(aes_key, sa, 8);      memcpy(aes_key + 8,  sb + 8, 16); memcpy(aes_key + 24, sa + 24, 8);
    memcpy(aes_iv,  sb, 8);      memcpy(aes_iv  + 8,  sa + 8, 16); memcpy(aes_iv  + 24, sb + 24, 8);
}

static int64_t mt_send_enc(mt_ctx_t* c, const uint8_t* body, size_t len, int content_related) {
    uint8_t plain[4096], enc[4096], pkt[4200];
    int64_t mid = next_msg_id(c);
    int32_t seq = content_related ? (c->seq_no * 2 + 1) : (c->seq_no * 2);
    if (content_related) c->seq_no++;

    tl_buf_t b = { plain, sizeof(plain), 0 };
    tl_w64(&b, c->server_salt);
    tl_w64(&b, c->session_id);
    tl_w64(&b, (uint64_t)mid);
    tl_w32(&b, (uint32_t)seq);
    tl_w32(&b, (uint32_t)len);
    tl_wraw(&b, body, len);

    size_t pad = 12 + ((16 - ((b.pos + 12) & 15)) & 15);
    rand_bytes(plain + b.pos, pad);
    size_t plen = b.pos + pad;

    br_sha256_context sc;
    br_sha256_init(&sc);
    br_sha256_update(&sc, c->auth_key + 88, 32);
    br_sha256_update(&sc, plain, plen);
    uint8_t mkl[32], mk[16];
    br_sha256_out(&sc, mkl);
    memcpy(mk, mkl + 8, 16);

    uint8_t ak[32], iv[32];
    mt2_kdf(c->auth_key, mk, 0, ak, iv);
    aes256_ige_encrypt(plain, enc, plen, ak, iv);

    memcpy(pkt, &c->auth_key_id, 8);
    memcpy(pkt + 8, mk, 16);
    memcpy(pkt + 24, enc, plen);
    if (abridged_send(c->sock, pkt, 24 + plen) < 0) return -1;
    return mid;
}

static int mt_recv_enc_one(mt_ctx_t* c, uint8_t* out, size_t cap, int64_t* out_mid) {
    static uint8_t pkt[65536], plain[65536];
    int n = abridged_recv(c->sock, pkt, sizeof(pkt));
    if (n < 24 + 32) return -1;
    uint8_t mk[16], ak[32], iv[32];
    memcpy(mk, pkt + 8, 16);
    size_t elen = (size_t)n - 24;
    if (elen & 15) return -1;
    mt2_kdf(c->auth_key, mk, 8, ak, iv);
    aes256_ige_decrypt(pkt + 24, plain, elen, ak, iv);

    tl_buf_t r = { plain, elen, 0 };
    (void)tl_r64(&r); // salt
    (void)tl_r64(&r); // session_id
    int64_t mid = (int64_t)tl_r64(&r);
    (void)tl_r32(&r); // seq
    uint32_t mlen = tl_r32(&r);
    if (mlen > cap || 32 + mlen > elen) return -1;
    memcpy(out, plain + 32, mlen);
    if (out_mid) *out_mid = mid;
    return (int)mlen;
}

static int extract_rpc_from_msg(mt_ctx_t* c, const uint8_t* msg, size_t len,
                                int64_t want_mid, uint8_t* out, size_t cap, int* got_salt) {
    if (len < 4) return 0;
    tl_buf_t r = { (uint8_t*)msg, len, 0 };
    uint32_t cid = tl_r32(&r);
    if (cid == 0x73f1f8dcU) { // msg_container
        uint32_t cnt = tl_r32(&r);
        for (uint32_t i = 0; i < cnt && r.pos + 16 <= len; i++) {
            (void)tl_r64(&r); // inner_mid
            (void)tl_r32(&r); // inner_seq
            uint32_t ilen = tl_r32(&r);
            if (r.pos + ilen > len) break;
            int res = extract_rpc_from_msg(c, msg + r.pos, ilen, want_mid, out, cap, got_salt);
            r.pos += ilen;
            if (res != 0) return res;
        }
        return 0;
    }
    if (cid == 0xedab447bU && len >= 28) { // bad_server_salt
        (void)tl_r64(&r); (void)tl_r32(&r); (void)tl_r32(&r);
        c->server_salt = tl_r64(&r);
        if (got_salt) *got_salt = 1;
        return 0;
    }
    if (cid == 0x9ec20908U && len >= 28) { // new_session_created
        (void)tl_r64(&r); (void)tl_r64(&r);
        c->server_salt = tl_r64(&r);
        return 0;
    }
    if (cid == 0xf35c6d01U && len >= 12) { // rpc_result
        int64_t rmid = (int64_t)tl_r64(&r);
        if (rmid == want_mid) {
            size_t rlen = len - 12;
            if (rlen > cap) rlen = cap;
            memcpy(out, msg + 12, rlen);
            return (int)rlen;
        }
    }
    return 0;
}

static int mt_rpc(mt_ctx_t* c, const uint8_t* req, size_t rlen, uint8_t* out, size_t cap) {
    static uint8_t msg[65536];
    for (int attempt = 0; attempt < 3; attempt++) {
        int64_t mid = mt_send_enc(c, req, rlen, 1);
        if (mid < 0) return -1;
        for (int tries = 0; tries < 12; tries++) {
            int64_t rmid = 0;
            int n = mt_recv_enc_one(c, msg, sizeof(msg), &rmid);
            if (n < 0) return -1;
            int got_salt = 0;
            int res = extract_rpc_from_msg(c, msg, (size_t)n, mid, out, cap, &got_salt);
            if (res > 0) return res;
            if (got_salt) break; // повторить с новым server_salt
        }
    }
    return -1;
}

static size_t wrap_init_layer(mt_ctx_t* c, int32_t api_id, const uint8_t* inner, size_t ilen,
                              uint8_t* out, size_t cap) {
    if (c->inited_layer) {
        if (ilen > cap) return 0;
        memcpy(out, inner, ilen);
        return ilen;
    }
    tl_buf_t b = { out, cap, 0 };
    tl_w32(&b, 0xda9b0d0dU); // invokeWithLayer
    tl_w32(&b, 184);         // layer 184
    tl_w32(&b, 0xc1cd5ea9U); // initConnection
    tl_w32(&b, 0);           // flags
    tl_w32(&b, (uint32_t)api_id);
    tl_wstr(&b, "overOS PC");
    tl_wstr(&b, "overOS x86_64");
    tl_wstr(&b, "1.0");
    tl_wstr(&b, "en");
    tl_wstr(&b, "");
    tl_wstr(&b, "en");
    tl_wraw(&b, inner, ilen);
    return b.pos;
}

static void base64url_encode(const uint8_t* in, size_t len, char* out, size_t cap) {
    static const char tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    size_t o = 0;
    for (size_t i = 0; i < len && o + 4 < cap; i += 3) {
        uint32_t v = ((uint32_t)in[i] << 16);
        if (i + 1 < len) v |= ((uint32_t)in[i + 1] << 8);
        if (i + 2 < len) v |= in[i + 2];
        out[o++] = tbl[(v >> 18) & 63];
        out[o++] = tbl[(v >> 12) & 63];
        if (i + 1 < len) out[o++] = tbl[(v >> 6) & 63];
        if (i + 2 < len) out[o++] = tbl[v & 63];
    }
    out[o] = '\0';
}

static void parse_user_name(const uint8_t* data, size_t len, char* out, size_t cap) {
    // Поиск user#20b1422 / user#83314fca внутри ответа auth.authorization
    snprintf(out, cap, "Telegram User");
    for (size_t i = 0; i + 24 < len; i += 4) {
        uint32_t cid; memcpy(&cid, data + i, 4);
        if (cid == 0x20b1422U || cid == 0x83314fcaU || cid == 0xeb602f25U) {
            tl_buf_t r = { (uint8_t*)data + i + 4, len - i - 4, 0 };
            uint32_t flags = tl_r32(&r);
            (void)tl_r32(&r); // flags2 (в новых слоях)
            (void)tl_r64(&r); // id
            if (flags & 1) (void)tl_r64(&r); // access_hash
            if (flags & 2) {
                uint8_t fn[64];
                size_t l = tl_rbytes(&r, fn, sizeof(fn) - 1);
                if (l > 0 && l < sizeof(fn)) {
                    fn[l] = '\0';
                    snprintf(out, cap, "%s", (char*)fn);
                    return;
                }
            }
        }
    }
}

int mt_qr_step(mt_ctx_t* c, int32_t api_id, const char* api_hash,
               char* out_url, size_t url_cap, char* out_user, size_t user_cap) {
    if (!c->has_auth_key && mt_handshake(c) < 0) return -1;

    uint8_t inner[256], req[512], rep[8192];
    tl_buf_t bi = { inner, sizeof(inner), 0 };
    tl_w32(&bi, 0xb7e085feU); // auth.exportLoginToken
    tl_w32(&bi, (uint32_t)api_id);
    tl_wstr(&bi, api_hash);
    tl_w32(&bi, 0x1cb5c415U); // vector
    tl_w32(&bi, 0);           // except_ids = []

    size_t rlen = wrap_init_layer(c, api_id, inner, bi.pos, req, sizeof(req));
    int n = mt_rpc(c, req, rlen, rep, sizeof(rep));
    if (n < 4) { snprintf(c->last_err, sizeof(c->last_err), "exportLoginToken RPC failed"); return -1; }
    c->inited_layer = 1;

    tl_buf_t r = { rep, (size_t)n, 0 };
    uint32_t cid = tl_r32(&r);
    if (cid == 0x2144ca19U) { // rpc_error
        uint32_t code = tl_r32(&r);
        char emsg[96] = {0};
        size_t el = tl_rbytes(&r, (uint8_t*)emsg, sizeof(emsg) - 1);
        emsg[el < sizeof(emsg) ? el : sizeof(emsg) - 1] = '\0';
        if (strstr(emsg, "SESSION_PASSWORD_NEEDED")) return 3;
        snprintf(c->last_err, sizeof(c->last_err), "TG RPC %u: %s", code, emsg);
        return -1;
    }
    if (cid == 0x629f1980U) { // auth.loginToken(expires, token)
        (void)tl_r32(&r); // expires
        uint8_t tok[64];
        size_t tlen = tl_rbytes(&r, tok, sizeof(tok));
        char b64[128];
        base64url_encode(tok, tlen, b64, sizeof(b64));
        snprintf(out_url, url_cap, "tg://login?token=%s", b64);
        return 1;
    }
    if (cid == 0x068e9916U) { // auth.loginTokenMigrateTo(dc_id, token)
        int target_dc = (int)tl_r32(&r);
        uint8_t tok[64];
        size_t tlen = tl_rbytes(&r, tok, sizeof(tok));
        mt_close(c);
        c->has_auth_key = 0;
        if (mt_connect(c, target_dc) < 0 || mt_handshake(c) < 0) return -1;

        tl_buf_t imp = { inner, sizeof(inner), 0 };
        tl_w32(&imp, 0x95ac5ce4U); // auth.importLoginToken
        tl_wbytes(&imp, tok, tlen);
        rlen = wrap_init_layer(c, api_id, inner, imp.pos, req, sizeof(req));
        n = mt_rpc(c, req, rlen, rep, sizeof(rep));
        if (n < 4) { snprintf(c->last_err, sizeof(c->last_err), "importLoginToken failed"); return -1; }
        c->inited_layer = 1;
        tl_buf_t r2 = { rep, (size_t)n, 0 };
        uint32_t cid2 = tl_r32(&r2);
        if (cid2 == 0x390d5c5eU) {
            parse_user_name(rep + 4, (size_t)n - 4, out_user, user_cap);
            return 2;
        }
        if (cid2 == 0x2144ca19U) {
            (void)tl_r32(&r2);
            char emsg[96] = {0};
            tl_rbytes(&r2, (uint8_t*)emsg, sizeof(emsg) - 1);
            if (strstr(emsg, "SESSION_PASSWORD_NEEDED")) return 3;
            snprintf(c->last_err, sizeof(c->last_err), "importLoginToken: %s", emsg);
            return -1;
        }
        return -1;
    }
    if (cid == 0x390d5c5eU) { // auth.loginTokenSuccess(authorization)
        parse_user_name(rep + 4, (size_t)n - 4, out_user, user_cap);
        return 2;
    }
    snprintf(c->last_err, sizeof(c->last_err), "unexpected cid 0x%08x", cid);
    return -1;
}

int mt_save_session(const mt_ctx_t* c, const char* path) {
    FILE* f = fopen(path, "wb");
    if (!f) return -1;
    fwrite(&c->dc_id, 4, 1, f);
    fwrite(&c->auth_key_id, 8, 1, f);
    fwrite(&c->server_salt, 8, 1, f);
    fwrite(c->auth_key, 1, 256, f);
    fclose(f);
    return 0;
}

int mt_load_session(mt_ctx_t* c, const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f) return -1;
    int ok = fread(&c->dc_id, 4, 1, f) == 1 &&
             fread(&c->auth_key_id, 8, 1, f) == 1 &&
             fread(&c->server_salt, 8, 1, f) == 1 &&
             fread(c->auth_key, 1, 256, f) == 256;
    fclose(f);
    if (!ok) return -1;
    c->has_auth_key = 1;
    c->seq_no = 0;
    c->inited_layer = 0;
    return 0;
}

int mt_get_me(mt_ctx_t* c, int32_t api_id, char* out_user, size_t user_cap) {
    if (c->sock < 0 && mt_connect(c, c->dc_id) < 0) return -1;
    uint8_t inner[64], req[256], rep[4096];
    tl_buf_t bi = { inner, sizeof(inner), 0 };
    tl_w32(&bi, 0x0d91a548U); // users.getUsers
    tl_w32(&bi, 0x1cb5c415U); // vector
    tl_w32(&bi, 1);
    tl_w32(&bi, 0xf7c1b13fU); // inputUserSelf
    size_t rlen = wrap_init_layer(c, api_id, inner, bi.pos, req, sizeof(req));
    int n = mt_rpc(c, req, rlen, rep, sizeof(rep));
    if (n < 8) return -1;
    c->inited_layer = 1;
    uint32_t cid; memcpy(&cid, rep, 4);
    if (cid == 0x2144ca19U) return -1;
    parse_user_name(rep, (size_t)n, out_user, user_cap);
    return 0;
}

int mt_send_code(mt_ctx_t* c, int32_t api_id, const char* api_hash,
                 const char* phone, char* out_hash, size_t hash_cap) {
    for (int migrate_try = 0; migrate_try < 3; migrate_try++) {
        if (!c->has_auth_key && mt_handshake(c) < 0) return -1;
        uint8_t inner[256], req[512], rep[4096];
        tl_buf_t bi = { inner, sizeof(inner), 0 };
        tl_w32(&bi, 0xa677244fU); // auth.sendCode
        tl_wstr(&bi, phone);
        tl_w32(&bi, (uint32_t)api_id);
        tl_wstr(&bi, api_hash);
        tl_w32(&bi, 0xad253d78U); // codeSettings
        tl_w32(&bi, 0);           // flags = 0

        size_t rlen = wrap_init_layer(c, api_id, inner, bi.pos, req, sizeof(req));
        int n = mt_rpc(c, req, rlen, rep, sizeof(rep));
        if (n < 4) { snprintf(c->last_err, sizeof(c->last_err), "auth.sendCode RPC failed"); return -1; }
        c->inited_layer = 1;

        tl_buf_t r = { rep, (size_t)n, 0 };
        uint32_t cid = tl_r32(&r);
        if (cid == 0x2144ca19U) { // rpc_error
            uint32_t code = tl_r32(&r);
            char emsg[96] = {0};
            size_t el = tl_rbytes(&r, (uint8_t*)emsg, sizeof(emsg) - 1);
            emsg[el < sizeof(emsg) ? el : sizeof(emsg) - 1] = '\0';
            const char* mig = strstr(emsg, "MIGRATE_");
            if (mig) {
                int new_dc = atoi(mig + 8);
                if (new_dc >= 1 && new_dc <= 5 && new_dc != c->dc_id) {
                    mt_close(c);
                    c->has_auth_key = 0;
                    c->inited_layer = 0;
                    c->dc_id = new_dc;
                    continue;
                }
            }
            snprintf(c->last_err, sizeof(c->last_err), "sendCode %u: %s", code, emsg);
            return -1;
        }
        if (cid == 0x5e002502U) { // auth.sentCode
            (void)tl_r32(&r); // flags
            // Пропускаем auth.SentCodeType: ищем phone_code_hash как первую hex/ascii строку длиной 12..40
            // Обычно auth.sentCodeTypeApp#3dbb5986(length:int) -> 8 байт,
            // auth.sentCodeTypeSms#c000bba2(length:int) -> 8 байт,
            // auth.sentCodeTypeFragmentSms#d9565c39(url:string, length:int).
            uint32_t tcid = tl_r32(&r);
            if (tcid == 0x3dbb5986U || tcid == 0xc000bba2U || tcid == 0x5353e5a7U) {
                (void)tl_r32(&r); // length
            } else if (tcid == 0xd9565c39U) {
                tl_rbytes(&r, NULL, 0); // url
                (void)tl_r32(&r);       // length
            } else if (tcid == 0x741cd3e3U) { // sentCodeTypeSetUpEmailRequired
                (void)tl_r32(&r);
            } else {
                // fallback: 1 int field
                (void)tl_r32(&r);
            }
            size_t hl = tl_rbytes(&r, (uint8_t*)out_hash, hash_cap - 1);
            out_hash[hl < hash_cap ? hl : hash_cap - 1] = '\0';
            if (out_hash[0]) return 0;
            snprintf(c->last_err, sizeof(c->last_err), "empty phone_code_hash (type 0x%08x)", tcid);
            return -1;
        }
        snprintf(c->last_err, sizeof(c->last_err), "sendCode unexpected 0x%08x", cid);
        return -1;
    }
    snprintf(c->last_err, sizeof(c->last_err), "sendCode too many DC migrations");
    return -1;
}

int mt_sign_in(mt_ctx_t* c, const char* phone, const char* phone_code_hash,
               const char* code, char* out_user, size_t user_cap) {
    if (c->sock < 0 || !c->has_auth_key) return -1;
    uint8_t req[256], rep[8192];
    tl_buf_t b = { req, sizeof(req), 0 };
    tl_w32(&b, 0x8d52a951U); // auth.signIn
    tl_w32(&b, 1);           // flags: bit0 = phone_code present
    tl_wstr(&b, phone);
    tl_wstr(&b, phone_code_hash);
    tl_wstr(&b, code);

    int n = mt_rpc(c, req, b.pos, rep, sizeof(rep));
    if (n < 4) { snprintf(c->last_err, sizeof(c->last_err), "auth.signIn RPC failed"); return -1; }
    tl_buf_t r = { rep, (size_t)n, 0 };
    uint32_t cid = tl_r32(&r);
    if (cid == 0x2144ca19U) { // rpc_error
        uint32_t ecode = tl_r32(&r);
        char emsg[96] = {0};
        size_t el = tl_rbytes(&r, (uint8_t*)emsg, sizeof(emsg) - 1);
        emsg[el < sizeof(emsg) ? el : sizeof(emsg) - 1] = '\0';
        if (strstr(emsg, "SESSION_PASSWORD_NEEDED")) return 3;
        snprintf(c->last_err, sizeof(c->last_err), "signIn %u: %s", ecode, emsg);
        return -1;
    }
    if (cid == 0x2ea2c0d4U || cid == 0xcd050916U) { // auth.authorization
        parse_user_name(rep + 4, (size_t)n - 4, out_user, user_cap);
        return 2;
    }
    snprintf(c->last_err, sizeof(c->last_err), "signIn unexpected 0x%08x", cid);
    return -1;
}

static void tl_write_input_peer(tl_buf_t* b, const tg_dialog_t* d) {
    if (!d || d->peer_type == 0) {
        tl_w32(b, 0x7da07ec9U); // inputPeerSelf
    } else if (d->peer_type == 1) {
        tl_w32(b, 0xdde8a54cU); // inputPeerUser
        tl_w64(b, (uint64_t)d->id);
        tl_w64(b, (uint64_t)d->access_hash);
    } else if (d->peer_type == 2) {
        tl_w32(b, 0x35a95cb9U); // inputPeerChat
        tl_w64(b, (uint64_t)d->id);
    } else {
        tl_w32(b, 0x27bcbbfcU); // inputPeerChannel
        tl_w64(b, (uint64_t)d->id);
        tl_w64(b, (uint64_t)d->access_hash);
    }
}

int mt_get_dialogs(mt_ctx_t* c, tg_dialog_t* out, int max_out) {
    if (c->sock < 0 || !c->has_auth_key || max_out <= 0) return 0;
    int cnt = 0;
    // Всегда добавляем Saved Messages первым, чтобы можно было сразу тестировать чат
    memset(&out[cnt], 0, sizeof(out[cnt]));
    out[cnt].peer_type = 0;
    snprintf(out[cnt].title, sizeof(out[cnt].title), "Saved Messages");
    snprintf(out[cnt].last_msg, sizeof(out[cnt].last_msg), "Your cloud notes");
    cnt++;

    uint8_t req[128], rep[32768];
    tl_buf_t b = { req, sizeof(req), 0 };
    tl_w32(&b, 0xa0f4cb4fU); // messages.getDialogs
    tl_w32(&b, 0);           // flags
    tl_w32(&b, 0);           // offset_date
    tl_w32(&b, 0);           // offset_id
    tl_w32(&b, 0x7f3b18eaU); // inputPeerEmpty
    tl_w32(&b, (uint32_t)(max_out > 15 ? 15 : max_out));
    tl_w64(&b, 0);           // hash
    int n = mt_rpc(c, req, b.pos, rep, sizeof(rep));
    if (n < 16) return cnt;

    // Сканер user записей из ответа messages.dialogs
    for (size_t i = 0; i + 28 < (size_t)n && cnt < max_out; i += 4) {
        uint32_t cid; memcpy(&cid, rep + i, 4);
        if (cid == 0x20b1422U || cid == 0x83314fcaU || cid == 0xeb602f25U) {
            tl_buf_t r = { rep + i + 4, (size_t)n - i - 4, 0 };
            uint32_t fl = tl_r32(&r);
            (void)tl_r32(&r); // flags2
            int64_t uid = (int64_t)tl_r64(&r);
            int64_t ah  = (fl & 1) ? (int64_t)tl_r64(&r) : 0;
            if (fl & 2) {
                char fn[64] = {0};
                size_t l = tl_rbytes(&r, (uint8_t*)fn, sizeof(fn) - 1);
                if (l > 0 && l < 60 && uid > 0) {
                    int dup = 0;
                    for (int k = 0; k < cnt; k++) if (out[k].peer_type == 1 && out[k].id == uid) dup = 1;
                    if (!dup) {
                        out[cnt].id = uid;
                        out[cnt].access_hash = ah;
                        out[cnt].peer_type = 1;
                        snprintf(out[cnt].title, sizeof(out[cnt].title), "%s", fn);
                        snprintf(out[cnt].last_msg, sizeof(out[cnt].last_msg), "User ID %lld", (long long)uid);
                        cnt++;
                    }
                }
            }
        }
    }
    return cnt;
}

int mt_get_history(mt_ctx_t* c, const tg_dialog_t* d, tg_msg_t* out, int max_out) {
    if (c->sock < 0 || !c->has_auth_key || !d || max_out <= 0) return 0;
    uint8_t req[128], rep[32768];
    tl_buf_t b = { req, sizeof(req), 0 };
    tl_w32(&b, 0x4423e6c5U); // messages.getHistory
    tl_write_input_peer(&b, d);
    tl_w32(&b, 0);           // offset_id
    tl_w32(&b, 0);           // offset_date
    tl_w32(&b, 0);           // add_offset
    tl_w32(&b, (uint32_t)(max_out > 12 ? 12 : max_out)); // limit
    tl_w32(&b, 0);           // max_id
    tl_w32(&b, 0);           // min_id
    tl_w64(&b, 0);           // hash
    int n = mt_rpc(c, req, b.pos, rep, sizeof(rep));
    if (n < 16) return 0;

    int cnt = 0;
    for (size_t i = 0; i + 28 < (size_t)n && cnt < max_out; i += 4) {
        uint32_t cid; memcpy(&cid, rep + i, 4);
        // message#94345242 (layer 184) / message#76bec211 / message#38116ee0
        if (cid == 0x94345242U || cid == 0x76bec211U || cid == 0x38116ee0U) {
            tl_buf_t r = { rep + i + 4, (size_t)n - i - 4, 0 };
            uint32_t fl = tl_r32(&r);
            int32_t mid = (int32_t)tl_r32(&r);
            // Пропускаем from_id (flags.8) и peer_id (всегда 12 байт: peerUser/Chat/Channel + int64)
            if (fl & (1U << 8)) { (void)tl_r32(&r); (void)tl_r64(&r); }
            (void)tl_r32(&r); (void)tl_r64(&r); // peer_id
            if (fl & (1U << 28)) { (void)tl_r32(&r); (void)tl_r64(&r); } // saved_peer_id
            if (fl & (1U << 2)) continue;  // fwd_from (переменная длина — пропускаем)
            if (fl & (1U << 11)) (void)tl_r64(&r); // via_bot_id
            if (fl & (1U << 3)) continue;  // reply_to (переменная длина)
            (void)tl_r32(&r); // date
            char txt[160] = {0};
            size_t tl = tl_rbytes(&r, (uint8_t*)txt, sizeof(txt) - 1);
            if (tl > 0 && tl < sizeof(txt)) {
                txt[tl] = '\0';
                out[cnt].id = mid;
                out[cnt].is_out = (fl & (1U << 1)) ? 1 : 0;
                snprintf(out[cnt].text, sizeof(out[cnt].text), "%s", txt);
                cnt++;
            }
        }
    }
    return cnt;
}

int mt_send_message(mt_ctx_t* c, const tg_dialog_t* d, const char* text) {
    if (c->sock < 0 || !c->has_auth_key || !d || !text || !text[0]) return -1;
    uint8_t req[512], rep[1024];
    uint64_t rnd_id; rand_bytes((uint8_t*)&rnd_id, 8);
    tl_buf_t b = { req, sizeof(req), 0 };
    tl_w32(&b, 0x983f9745U); // messages.sendMessage (layer 184)
    tl_w32(&b, 0);           // flags
    tl_write_input_peer(&b, d);
    tl_wstr(&b, text);
    tl_w64(&b, rnd_id);
    int n = mt_rpc(c, req, b.pos, rep, sizeof(rep));
    return n > 0 ? 0 : -1;
}
