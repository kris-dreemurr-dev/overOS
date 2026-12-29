// ov_lan_net.c — Deterministic 2-player lockstep UDP multiplayer for DOOM
// Compiles identically on bare-metal overOS (syscall #156 ov_udp_*) and Linux (POSIX UDP).
#include "ov_lan_net.h"
#include "doomgeneric.h"
#include "m_argv.h"
#include <stdio.h>
#include <string.h>
#include <stdint.h>

#ifdef LINUX_LAN_CLIENT
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#else
#include "ovos.h"
#endif

ov_lan_state_t g_ov_lan;

#define PKT_HELLO 0x01
#define PKT_START 0x02
#define PKT_TICS  0x03
#define PKT_QUIT  0x04

#define HIST_SIZE 128
#define HIST_MASK (HIST_SIZE - 1)
#define SEND_WINDOW 6

static int      s_sock = -1;
static uint32_t s_peer_ip = 0;   // network byte order (big-endian IPv4)
static uint16_t s_peer_port = 0; // host byte order
static uint32_t s_last_send_ms = 0;
static uint32_t s_last_recv_ms = 0;
static int      s_last_sent_tic = -1;

static ticcmd_t s_local_hist[HIST_SIZE];
static int      s_local_hist_tic[HIST_SIZE];
static int      s_peer_got_tic[HIST_SIZE];

static char     s_connect_ip_str[64];

// ---- Pure C IPv4 dotted-quad parser -> host byte order (0xC0A80064 = 192.168.0.100) ----
static uint32_t parse_ipv4_hbo(const char *s) {
    uint32_t oct[4] = {0, 0, 0, 0};
    int idx = 0;
    const char *p = s;
    if (!p || !*p) return 0;
    while (*p && idx < 4) {
        if (*p < '0' || *p > '9') return 0;
        uint32_t v = 0;
        while (*p >= '0' && *p <= '9') {
            v = v * 10 + (uint32_t)(*p - '0');
            if (v > 255) return 0;
            p++;
        }
        oct[idx++] = v;
        if (*p == '.') { p++; if (!*p) return 0; }
        else if (*p != '\0') return 0;
    }
    if (idx != 4) return 0;
    return (oct[0] << 24) | (oct[1] << 16) | (oct[2] << 8) | oct[3];
}

// ---- Platform UDP shim ----
static int udp_open(uint16_t port) {
#ifdef LINUX_LAN_CLIENT
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return -1;
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    if (port != 0) {
        struct sockaddr_in sa;
        memset(&sa, 0, sizeof(sa));
        sa.sin_family = AF_INET;
        sa.sin_addr.s_addr = INADDR_ANY;
        sa.sin_port = htons(port);
        if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
            close(fd);
            return -1;
        }
    }
    return fd;
#else
    return (int)ov_udp_open(port);
#endif
}

static void udp_close(int fd) {
    if (fd < 0) return;
#ifdef LINUX_LAN_CLIENT
    close(fd);
#else
    ov_udp_close(fd);
#endif
}

static int udp_send(int fd, uint32_t ip_hbo, uint16_t port, const void *buf, int len) {
    if (fd < 0 || ip_hbo == 0 || port == 0 || len <= 0) return -1;
#ifdef LINUX_LAN_CLIENT
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(ip_hbo);
    sa.sin_port = htons(port);
    return (int)sendto(fd, buf, (size_t)len, 0, (struct sockaddr *)&sa, sizeof(sa));
#else
    static ov_udp_pkt_t pkt;
    if (len > 1472) len = 1472;
    pkt.ip = ip_hbo;
    pkt.port = port;
    pkt.len = (uint16_t)len;
    memcpy(pkt.data, buf, (size_t)len);
    return ov_udp_send(fd, &pkt);
#endif
}

static int udp_recv(int fd, uint32_t *src_ip_hbo, uint16_t *src_port, void *buf, int maxlen) {
    if (fd < 0) return 0;
#ifdef LINUX_LAN_CLIENT
    struct sockaddr_in sa;
    socklen_t sl = sizeof(sa);
    ssize_t n = recvfrom(fd, buf, (size_t)maxlen, 0, (struct sockaddr *)&sa, &sl);
    if (n <= 0) return 0;
    if (src_ip_hbo) *src_ip_hbo = ntohl(sa.sin_addr.s_addr);
    if (src_port)   *src_port   = ntohs(sa.sin_port);
    return (int)n;
#else
    static ov_udp_pkt_t pkt;
    int r = ov_udp_recv(fd, &pkt);
    if (r <= 0) return 0;
    int n = (int)pkt.len;
    if (n > maxlen) n = maxlen;
    memcpy(buf, pkt.data, (size_t)n);
    if (src_ip_hbo) *src_ip_hbo = pkt.ip;
    if (src_port)   *src_port   = pkt.port;
    return n;
#endif
}

static void send_start_pkt(void) {
    uint8_t pkt[11];
    pkt[0] = 'D'; pkt[1] = 'O'; pkt[2] = 'O'; pkt[3] = 'M';
    pkt[4] = PKT_START;
    pkt[5] = 1; // client gets player_id = 1
    pkt[6] = 2; // num_players = 2
    pkt[7] = (uint8_t)g_ov_lan.deathmatch;
    pkt[8] = (uint8_t)g_ov_lan.skill;
    pkt[9] = (uint8_t)g_ov_lan.episode;
    pkt[10] = (uint8_t)g_ov_lan.map;
    udp_send(s_sock, s_peer_ip, s_peer_port, pkt, sizeof(pkt));
}

int ov_lan_detect_args(void) {
    memset(&g_ov_lan, 0, sizeof(g_ov_lan));
    s_connect_ip_str[0] = '\0';

    if (M_CheckParm("-lanhost") > 0 || M_CheckParm("-server") > 0) {
        g_ov_lan.active = 1;
        g_ov_lan.is_host = 1;
        g_ov_lan.local_player = 0;
        g_ov_lan.num_players = 2;
        return 1;
    }

    int idx = M_CheckParmWithArgs("-connect", 1);
    if (idx > 0) {
        g_ov_lan.active = 1;
        g_ov_lan.is_host = 0;
        g_ov_lan.local_player = 1;
        g_ov_lan.num_players = 2;
        strncpy(s_connect_ip_str, myargv[idx + 1], sizeof(s_connect_ip_str) - 1);
        s_connect_ip_str[sizeof(s_connect_ip_str) - 1] = '\0';
        return 1;
    }

    return 0;
}

int ov_lan_handshake(int deathmatch, int skill, int episode, int map) {
    if (!g_ov_lan.active) return 0;

    for (int i = 0; i < HIST_SIZE; i++) {
        s_local_hist_tic[i] = -1;
        s_peer_got_tic[i] = -1;
    }
    s_last_sent_tic = -1;

    if (g_ov_lan.is_host) {
        g_ov_lan.deathmatch = deathmatch;
        g_ov_lan.skill = skill;
        g_ov_lan.episode = episode;
        g_ov_lan.map = map;

        s_sock = udp_open(OV_DOOM_PORT);
        if (s_sock < 0) {
            printf("[DOOM LAN] Failed to bind UDP port %d\n", OV_DOOM_PORT);
            g_ov_lan.active = 0;
            return 0;
        }
        printf("[DOOM LAN] Hosting on UDP :%d (dm=%d ep=%d map=%d), waiting for Player 2...\n",
               OV_DOOM_PORT, deathmatch, episode, map);
        DG_SetWindowTitle("DOOM LAN - Waiting for Player 2 (UDP :2342)...");

        uint8_t buf[128];
        for (;;) {
            uint32_t ip = 0;
            uint16_t pt = 0;
            int n = udp_recv(s_sock, &ip, &pt, buf, sizeof(buf));
            if (n >= 5 && buf[0] == 'D' && buf[1] == 'O' && buf[2] == 'O' && buf[3] == 'M' && buf[4] == PKT_HELLO) {
                s_peer_ip = ip;
                s_peer_port = pt;
                send_start_pkt();
                send_start_pkt();
                g_ov_lan.peer_alive = 1;
                s_last_recv_ms = DG_GetTicksMs();
                s_last_send_ms = s_last_recv_ms;
                printf("[DOOM LAN] Player 2 joined from port %u! Starting match!\n", (unsigned)pt);
                DG_SetWindowTitle("DOOM LAN - Player 1 (Host)");
                return 1;
            }
            DG_DrawFrame();
            DG_SleepMs(10);
        }
    } else {
        uint32_t ip = parse_ipv4_hbo(s_connect_ip_str);
        if (ip == 0) {
            printf("[DOOM LAN] Invalid server IP: %s\n", s_connect_ip_str);
            g_ov_lan.active = 0;
            return 0;
        }
        s_sock = udp_open(0);
        if (s_sock < 0) {
            printf("[DOOM LAN] Failed to open UDP socket\n");
            g_ov_lan.active = 0;
            return 0;
        }
        s_peer_ip = ip;
        s_peer_port = OV_DOOM_PORT;
        printf("[DOOM LAN] Connecting to %s:%d...\n", s_connect_ip_str, OV_DOOM_PORT);
        DG_SetWindowTitle("DOOM LAN - Connecting to host...");

        uint8_t hello[5] = {'D', 'O', 'O', 'M', PKT_HELLO};
        uint8_t buf[128];
        uint32_t last_hello = 0;

        for (;;) {
            uint32_t now = DG_GetTicksMs();
            if (last_hello == 0 || (now - last_hello) >= 200) {
                udp_send(s_sock, s_peer_ip, s_peer_port, hello, sizeof(hello));
                last_hello = now;
            }
            uint32_t rip = 0;
            uint16_t rpt = 0;
            int n = udp_recv(s_sock, &rip, &rpt, buf, sizeof(buf));
            if (n >= 11 && buf[0] == 'D' && buf[1] == 'O' && buf[2] == 'O' && buf[3] == 'M' && buf[4] == PKT_START) {
                g_ov_lan.local_player = buf[5];
                g_ov_lan.num_players  = buf[6];
                g_ov_lan.deathmatch   = buf[7];
                g_ov_lan.skill        = buf[8];
                g_ov_lan.episode      = buf[9];
                g_ov_lan.map          = buf[10];
                g_ov_lan.peer_alive   = 1;
                s_last_recv_ms = now;
                s_last_send_ms = now;
                printf("[DOOM LAN] Connected! Player %d of %d (dm=%d ep=%d map=%d)\n",
                       g_ov_lan.local_player + 1, g_ov_lan.num_players,
                       g_ov_lan.deathmatch, g_ov_lan.episode, g_ov_lan.map);
                DG_SetWindowTitle("DOOM LAN - Player 2 (Client)");
                return 1;
            }
            DG_DrawFrame();
            DG_SleepMs(10);
        }
    }
}

static void send_tic_window(int latest_tic) {
    if (s_sock < 0 || latest_tic < 0 || !g_ov_lan.peer_alive) return;
    int first = latest_tic - (SEND_WINDOW - 1);
    if (first < 0) first = 0;
    int count = latest_tic - first + 1;
    if (count > SEND_WINDOW) count = SEND_WINDOW;

    uint8_t pkt[10 + SEND_WINDOW * 7];
    pkt[0] = 'D'; pkt[1] = 'O'; pkt[2] = 'O'; pkt[3] = 'M';
    pkt[4] = PKT_TICS;
    pkt[5] = (uint8_t)g_ov_lan.local_player;
    pkt[6] = (uint8_t)count;
    pkt[7] = (uint8_t)(first & 0xFF);
    pkt[8] = (uint8_t)((first >> 8) & 0xFF);
    pkt[9] = (uint8_t)((first >> 16) & 0xFF);
    // Use 3 bytes for first_tic (good for 133 hours at 35Hz!)

    int off = 10;
    for (int i = 0; i < count; i++) {
        int t = first + i;
        const ticcmd_t *c = &s_local_hist[t & HIST_MASK];
        pkt[off + 0] = (uint8_t)c->forwardmove;
        pkt[off + 1] = (uint8_t)c->sidemove;
        pkt[off + 2] = (uint8_t)(c->angleturn & 0xFF);
        pkt[off + 3] = (uint8_t)((c->angleturn >> 8) & 0xFF);
        pkt[off + 4] = c->chatchar;
        pkt[off + 5] = c->buttons;
        pkt[off + 6] = c->consistancy;
        off += 7;
    }
    udp_send(s_sock, s_peer_ip, s_peer_port, pkt, off);
    s_last_send_ms = DG_GetTicksMs();
}

void ov_lan_send_tic(int tic, const ticcmd_t *cmd) {
    if (!g_ov_lan.active || s_sock < 0) return;
    s_local_hist[tic & HIST_MASK] = *cmd;
    s_local_hist_tic[tic & HIST_MASK] = tic;
    s_last_sent_tic = tic;
    send_tic_window(tic);
}

void ov_lan_poll(ov_lan_store_fn store_cb, int *recvtic, int maketic) {
    if (!g_ov_lan.active || s_sock < 0) return;

    uint8_t buf[256];
    uint32_t now = DG_GetTicksMs();
    int peer_player = (g_ov_lan.local_player == 0) ? 1 : 0;

    for (int loops = 0; loops < 32; loops++) {
        uint32_t rip = 0;
        uint16_t rpt = 0;
        int n = udp_recv(s_sock, &rip, &rpt, buf, sizeof(buf));
        if (n <= 0) break;
        if (n < 5 || buf[0] != 'D' || buf[1] != 'O' || buf[2] != 'O' || buf[3] != 'M') continue;

        uint8_t type = buf[4];
        if (type == PKT_HELLO && g_ov_lan.is_host && rip == s_peer_ip && rpt == s_peer_port) {
            send_start_pkt();
            continue;
        }
        if (type == PKT_QUIT) {
            g_ov_lan.peer_alive = 0;
            continue;
        }
        if (type == PKT_TICS && n >= 10) {
            int count = buf[6];
            int first = (int)buf[7] | ((int)buf[8] << 8) | ((int)buf[9] << 16);
            if (count > SEND_WINDOW) count = SEND_WINDOW;
            if (n < 10 + count * 7) continue;
            s_last_recv_ms = now;
            int off = 10;
            for (int i = 0; i < count; i++) {
                int t = first + i;
                if (t >= *recvtic && t < *recvtic + 64) {
                    ticcmd_t c;
                    memset(&c, 0, sizeof(c));
                    c.forwardmove = (signed char)buf[off + 0];
                    c.sidemove    = (signed char)buf[off + 1];
                    c.angleturn   = (short)((uint16_t)buf[off + 2] | ((uint16_t)buf[off + 3] << 8));
                    c.chatchar    = buf[off + 4];
                    c.buttons     = buf[off + 5];
                    c.consistancy = buf[off + 6];
                    store_cb(t, peer_player, &c);
                    s_peer_got_tic[t & HIST_MASK] = t;
                }
                off += 7;
            }
        }
    }

    // Advance recvtic for every contiguous tic received from peer
    while (s_peer_got_tic[(*recvtic) & HIST_MASK] == *recvtic) {
        (*recvtic)++;
    }

    // Retransmit if we are waiting for peer (recovers packet loss in ~40ms)
    if (g_ov_lan.peer_alive && s_last_sent_tic >= 0 && maketic > *recvtic) {
        if ((now - s_last_send_ms) >= 40) {
            send_tic_window(s_last_sent_tic);
        }
    }

    // If peer timed out (> 8 seconds), don't freeze local player
    if (g_ov_lan.peer_alive && (now - s_last_recv_ms) > 8000) {
        g_ov_lan.peer_alive = 0;
    }
    if (!g_ov_lan.peer_alive && *recvtic < maketic) {
        *recvtic = maketic;
    }
}

void ov_lan_shutdown(void) {
    if (s_sock >= 0 && g_ov_lan.peer_alive) {
        uint8_t pkt[6] = {'D', 'O', 'O', 'M', PKT_QUIT, (uint8_t)g_ov_lan.local_player};
        udp_send(s_sock, s_peer_ip, s_peer_port, pkt, sizeof(pkt));
    }
    udp_close(s_sock);
    s_sock = -1;
    g_ov_lan.active = 0;
}
