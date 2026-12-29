// ifconfig.c — Linux-style утилита сетевого интерфейса (/programs/ifconfig.prg)
#include "ovos.h"

typedef struct {
    uint32_t state;
    uint32_t ip;
    uint32_t gateway_ip;
    uint16_t link_speed;
} __attribute__((packed)) net_info_t;

static void append(char* out, int cap, int* pos, const char* s) {
    while (*s && *pos < cap - 1) out[(*pos)++] = *s++;
    out[*pos] = '\0';
}
static void append_u32(char* out, int cap, int* pos, uint32_t v) {
    char tmp[16]; int n = 0;
    if (v == 0) tmp[n++] = '0';
    else while (v > 0 && n < 15) { tmp[n++] = (char)('0' + (v % 10)); v /= 10; }
    while (n > 0 && *pos < cap - 1) out[(*pos)++] = tmp[--n];
    out[*pos] = '\0';
}
static void append_ip(char* out, int cap, int* pos, uint32_t ip) {
    append_u32(out, cap, pos, (ip >> 24) & 0xFF); append(out, cap, pos, ".");
    append_u32(out, cap, pos, (ip >> 16) & 0xFF); append(out, cap, pos, ".");
    append_u32(out, cap, pos, (ip >> 8)  & 0xFF); append(out, cap, pos, ".");
    append_u32(out, cap, pos, ip & 0xFF);
}

int main(void) {
    net_info_t ni;
    int r = (int)(int64_t)ov_sc(60, (uint64_t)&ni, 0, 0);
    char buf[512]; int pos = 0;
    if (r < 0 || ni.state == 0) {
        append(buf, sizeof(buf), &pos, "eth0: DOWN (no network driver or link)\n");
    } else {
        append(buf, sizeof(buf), &pos, "eth0: flags=UP,RUNNING  speed=");
        append_u32(buf, sizeof(buf), &pos, ni.link_speed);
        append(buf, sizeof(buf), &pos, "Mbps\n        inet ");
        append_ip(buf, sizeof(buf), &pos, ni.ip);
        append(buf, sizeof(buf), &pos, "  netmask 255.255.255.0  gateway ");
        append_ip(buf, sizeof(buf), &pos, ni.gateway_ip);
        append(buf, sizeof(buf), &pos, "\n        ovlink UDP port 9090 (active)\n");
    }
    ov_write(1, buf, (uint32_t)pos);
    ov_exit(0);
    return 0;
}
