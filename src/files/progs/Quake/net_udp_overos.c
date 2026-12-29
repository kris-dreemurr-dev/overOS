// net_udp_overos.c — стандартный NetQuake UDP-драйвер (порт 26000) поверх ov_udp_* (сисколл 156)
#include "quakedef.h"
#include "ovos.h"

static int s_accept_sock  = -1;
static int s_control_sock = -1;

static inline uint32_t q_be32(uint32_t v) {
    return ((v & 0xFF000000U) >> 24) | ((v & 0x00FF0000U) >> 8) |
           ((v & 0x0000FF00U) << 8)  | ((v & 0x000000FFU) << 24);
}

static void q_set_addr(struct qsockaddr *sa, uint32_t ip_h, uint16_t port_h) {
    memset(sa, 0, sizeof(*sa));
    sa->sa_family = 2; // AF_INET
    sa->sa_data[0] = (unsigned char)(port_h >> 8);
    sa->sa_data[1] = (unsigned char)(port_h & 0xFF);
    sa->sa_data[2] = (unsigned char)((ip_h >> 24) & 0xFF);
    sa->sa_data[3] = (unsigned char)((ip_h >> 16) & 0xFF);
    sa->sa_data[4] = (unsigned char)((ip_h >> 8)  & 0xFF);
    sa->sa_data[5] = (unsigned char)(ip_h & 0xFF);
}

static void q_get_addr(const struct qsockaddr *sa, uint32_t *ip_h, uint16_t *port_h) {
    *port_h = (uint16_t)(((uint16_t)sa->sa_data[0] << 8) | sa->sa_data[1]);
    *ip_h   = ((uint32_t)sa->sa_data[2] << 24) | ((uint32_t)sa->sa_data[3] << 16) |
              ((uint32_t)sa->sa_data[4] << 8)  | (uint32_t)sa->sa_data[5];
}

static int q_parse_ip(const char *s, uint32_t *ip_h, uint16_t *port_h) {
    unsigned int oct[4] = {0, 0, 0, 0};
    const char *p = s;
    for (int i = 0; i < 4; i++) {
        if (*p < '0' || *p > '9') return 0;
        unsigned int v = 0;
        while (*p >= '0' && *p <= '9') { v = v * 10 + (unsigned int)(*p - '0'); p++; }
        if (v > 255) return 0;
        oct[i] = v;
        if (i < 3) {
            if (*p != '.') return 0;
            p++;
        }
    }
    unsigned int port = (unsigned int)net_hostport;
    if (*p == ':') {
        p++;
        unsigned int pv = 0;
        while (*p >= '0' && *p <= '9') { pv = pv * 10 + (unsigned int)(*p - '0'); p++; }
        if (pv > 0 && pv <= 65535) port = pv;
    }
    *ip_h   = (oct[0] << 24) | (oct[1] << 16) | (oct[2] << 8) | oct[3];
    *port_h = (uint16_t)port;
    return 1;
}

static void q_udp_send_raw(int sock, uint32_t ip_h, uint16_t port_h, const void *buf, int len) {
    if (sock < 0 || len <= 0 || len > 1472) return;
    static ov_udp_pkt_t tx;
    tx.ip   = ip_h;
    tx.port = port_h;
    tx.len  = (uint16_t)len;
    memcpy(tx.data, buf, (size_t)len);
    ov_udp_send(sock, &tx);
}

int UDP_Init(void) {
    uint32_t ip = ov_udp_my_ip();
    if (!ip) return -1;
    s_control_sock = ov_udp_open(0);
    if (s_control_sock < 0) return -1;
    tcpipAvailable = true;
    sprintf(my_tcpip_address, "%u.%u.%u.%u",
            (ip >> 24) & 0xFF, (ip >> 16) & 0xFF, (ip >> 8) & 0xFF, ip & 0xFF);
    Con_Printf("overOS UDP Initialized (%s)\n", my_tcpip_address);
    return s_control_sock;
}

void UDP_Shutdown(void) {
    if (s_accept_sock >= 0)  { ov_udp_close(s_accept_sock);  s_accept_sock  = -1; }
    if (s_control_sock >= 0) { ov_udp_close(s_control_sock); s_control_sock = -1; }
}

void UDP_Listen(qboolean state) {
    if (state) {
        if (s_accept_sock < 0) {
            s_accept_sock = ov_udp_open((uint16_t)net_hostport);
            if (s_accept_sock >= 0) {
                Con_Printf("Quake1 LAN UDP listening on %s:%d\n", my_tcpip_address, net_hostport);
            }
        }
    } else {
        if (s_accept_sock >= 0) {
            ov_udp_close(s_accept_sock);
            s_accept_sock = -1;
        }
    }
}

void UDP_SearchForHosts(qboolean xmit) {
    if (s_control_sock < 0) return;
    if (xmit) {
        SZ_Clear(&net_message);
        MSG_WriteLong(&net_message, 0);
        MSG_WriteByte(&net_message, CCREQ_SERVER_INFO);
        MSG_WriteString(&net_message, "QUAKE");
        MSG_WriteByte(&net_message, NET_PROTOCOL_VERSION);
        *(uint32_t*)net_message.data = q_be32(NETFLAG_CTL | (uint32_t)net_message.cursize);
        q_udp_send_raw(s_control_sock, 0xFFFFFFFFU, (uint16_t)net_hostport, net_message.data, net_message.cursize);
    }

    static ov_udp_pkt_t rx;
    while (ov_udp_recv(s_control_sock, &rx) > 4) {
        uint32_t hdr = q_be32(*(uint32_t*)rx.data);
        if (!(hdr & NETFLAG_CTL)) continue;
        SZ_Clear(&net_message);
        memcpy(net_message.data, rx.data, rx.len);
        net_message.cursize = rx.len;
        MSG_BeginReading();
        MSG_ReadLong();
        if (MSG_ReadByte() != CCREP_SERVER_INFO) continue;
        MSG_ReadString(); // addr
        char *hname = MSG_ReadString();
        char *mname = MSG_ReadString();
        int users    = MSG_ReadByte();
        int maxusers = MSG_ReadByte();
        int proto    = MSG_ReadByte();
        if (proto != NET_PROTOCOL_VERSION) continue;
        if (hostCacheCount < HOSTCACHESIZE) {
            hostcache_t *hc = &hostcache[hostCacheCount++];
            strncpy(hc->name, hname, sizeof(hc->name) - 1);
            strncpy(hc->map,  mname, sizeof(hc->map)  - 1);
            hc->users    = users;
            hc->maxusers = maxusers;
            hc->driver   = net_driverlevel;
            hc->ldriver  = 0;
            q_set_addr(&hc->addr, rx.ip, rx.port);
            sprintf(hc->cname, "%u.%u.%u.%u:%u",
                    (rx.ip >> 24) & 0xFF, (rx.ip >> 16) & 0xFF,
                    (rx.ip >> 8)  & 0xFF, rx.ip & 0xFF, rx.port);
        }
    }
}

qsocket_t *UDP_Connect(char *host) {
    uint32_t ip_h = 0; uint16_t port_h = 0;
    if (!host || !q_parse_ip(host, &ip_h, &port_h)) return NULL;

    int sock = ov_udp_open(0);
    if (sock < 0) return NULL;

    // Отправляем CCREQ_CONNECT
    SZ_Clear(&net_message);
    MSG_WriteLong(&net_message, 0);
    MSG_WriteByte(&net_message, CCREQ_CONNECT);
    MSG_WriteString(&net_message, "QUAKE");
    MSG_WriteByte(&net_message, NET_PROTOCOL_VERSION);
    *(uint32_t*)net_message.data = q_be32(NETFLAG_CTL | (uint32_t)net_message.cursize);

    static ov_udp_pkt_t rx;
    uint16_t accept_port = 0;
    for (int tries = 0; tries < 5 && !accept_port; tries++) {
        q_udp_send_raw(sock, ip_h, port_h, net_message.data, net_message.cursize);
        for (int w = 0; w < 40; w++) {
            int n = ov_udp_recv(sock, &rx);
            if (n > 4) {
                uint32_t hdr = q_be32(*(uint32_t*)rx.data);
                if (hdr & NETFLAG_CTL) {
                    SZ_Clear(&net_message);
                    memcpy(net_message.data, rx.data, (size_t)n);
                    net_message.cursize = n;
                    MSG_BeginReading();
                    MSG_ReadLong();
                    int rep = MSG_ReadByte();
                    if (rep == CCREP_ACCEPT) {
                        accept_port = (uint16_t)MSG_ReadLong();
                        break;
                    }
                    if (rep == CCREP_REJECT) {
                        ov_udp_close(sock);
                        return NULL;
                    }
                }
            }
            ov_sleep(10);
        }
    }
    if (!accept_port) {
        ov_udp_close(sock);
        return NULL;
    }

    qsocket_t *qs = NET_NewQSocket();
    if (!qs) { ov_udp_close(sock); return NULL; }
    qs->socket = sock;
    qs->canSend = true;
    q_set_addr(&qs->addr, ip_h, accept_port);
    sprintf(qs->address, "%u.%u.%u.%u:%u",
            (ip_h >> 24) & 0xFF, (ip_h >> 16) & 0xFF,
            (ip_h >> 8)  & 0xFF, ip_h & 0xFF, accept_port);
    return qs;
}

qsocket_t *UDP_CheckNewConnections(void) {
    if (s_accept_sock < 0) return NULL;
    static ov_udp_pkt_t rx;
    int n = ov_udp_recv(s_accept_sock, &rx);
    if (n <= 4) return NULL;

    uint32_t hdr = q_be32(*(uint32_t*)rx.data);
    if (!(hdr & NETFLAG_CTL)) return NULL;

    SZ_Clear(&net_message);
    memcpy(net_message.data, rx.data, (size_t)n);
    net_message.cursize = n;
    MSG_BeginReading();
    MSG_ReadLong();
    int cmd = MSG_ReadByte();

    if (cmd == CCREQ_SERVER_INFO) {
        if (strcmp(MSG_ReadString(), "QUAKE") != 0) return NULL;
        SZ_Clear(&net_message);
        MSG_WriteLong(&net_message, 0);
        MSG_WriteByte(&net_message, CCREP_SERVER_INFO);
        MSG_WriteString(&net_message, va("%s:%d", my_tcpip_address, net_hostport));
        MSG_WriteString(&net_message, hostname.string);
        MSG_WriteString(&net_message, sv.name);
        MSG_WriteByte(&net_message, net_activeconnections);
        MSG_WriteByte(&net_message, svs.maxclients);
        MSG_WriteByte(&net_message, NET_PROTOCOL_VERSION);
        *(uint32_t*)net_message.data = q_be32(NETFLAG_CTL | (uint32_t)net_message.cursize);
        q_udp_send_raw(s_accept_sock, rx.ip, rx.port, net_message.data, net_message.cursize);
        return NULL;
    }

    if (cmd == CCREQ_CONNECT) {
        if (strcmp(MSG_ReadString(), "QUAKE") != 0) return NULL;
        if (MSG_ReadByte() != NET_PROTOCOL_VERSION) return NULL;

        // Проверяем, не подключён ли уже этот клиент (повторный пакет)
        for (qsocket_t *s = net_activeSockets; s; s = s->next) {
            uint32_t sip; uint16_t sp;
            q_get_addr(&s->addr, &sip, &sp);
            if (s->driver == net_driverlevel && sip == rx.ip && sp == rx.port) {
                uint16_t a_port = ov_udp_port(s->socket);
                SZ_Clear(&net_message);
                MSG_WriteLong(&net_message, 0);
                MSG_WriteByte(&net_message, CCREP_ACCEPT);
                MSG_WriteLong(&net_message, a_port);
                *(uint32_t*)net_message.data = q_be32(NETFLAG_CTL | (uint32_t)net_message.cursize);
                q_udp_send_raw(s_accept_sock, rx.ip, rx.port, net_message.data, net_message.cursize);
                return NULL;
            }
        }

        int csock = ov_udp_open(0);
        if (csock < 0) return NULL;
        uint16_t accept_port = ov_udp_port(csock);

        qsocket_t *qs = NET_NewQSocket();
        if (!qs) { ov_udp_close(csock); return NULL; }
        qs->socket = csock;
        qs->canSend = true;
        q_set_addr(&qs->addr, rx.ip, rx.port);
        sprintf(qs->address, "%u.%u.%u.%u:%u",
                (rx.ip >> 24) & 0xFF, (rx.ip >> 16) & 0xFF,
                (rx.ip >> 8)  & 0xFF, rx.ip & 0xFF, rx.port);

        SZ_Clear(&net_message);
        MSG_WriteLong(&net_message, 0);
        MSG_WriteByte(&net_message, CCREP_ACCEPT);
        MSG_WriteLong(&net_message, accept_port);
        *(uint32_t*)net_message.data = q_be32(NETFLAG_CTL | (uint32_t)net_message.cursize);
        q_udp_send_raw(s_accept_sock, rx.ip, rx.port, net_message.data, net_message.cursize);
        return qs;
    }
    return NULL;
}

static int udp_send_chunk(qsocket_t *sock) {
    uint32_t ip_h; uint16_t port_h;
    q_get_addr(&sock->addr, &ip_h, &port_h);
    int len = sock->sendMessageLength;
    uint32_t flags = NETFLAG_DATA;
    if (len <= MAX_DATAGRAM) {
        flags |= NETFLAG_EOM;
    } else {
        len = MAX_DATAGRAM;
    }
    static uint8_t pkt[NET_DATAGRAMSIZE];
    *(uint32_t*)(pkt + 0) = q_be32(flags | (uint32_t)(len + NET_HEADERSIZE));
    *(uint32_t*)(pkt + 4) = q_be32(sock->sendSequence);
    memcpy(pkt + 8, sock->sendMessage, (size_t)len);
    q_udp_send_raw(sock->socket, ip_h, port_h, pkt, len + NET_HEADERSIZE);
    sock->lastSendTime = net_time;
    return 1;
}

int UDP_QSendMessage(qsocket_t *sock, sizebuf_t *data) {
    if (!sock || sock->socket < 0) return -1;
    memcpy(sock->sendMessage, data->data, (size_t)data->cursize);
    sock->sendMessageLength = data->cursize;
    sock->canSend = false;
    return udp_send_chunk(sock);
}

int UDP_SendUnreliableMessage(qsocket_t *sock, sizebuf_t *data) {
    if (!sock || sock->socket < 0) return -1;
    if (data->cursize > MAX_DATAGRAM) return 0;
    uint32_t ip_h; uint16_t port_h;
    q_get_addr(&sock->addr, &ip_h, &port_h);
    static uint8_t pkt[NET_DATAGRAMSIZE];
    *(uint32_t*)(pkt + 0) = q_be32(NETFLAG_UNRELIABLE | (uint32_t)(data->cursize + NET_HEADERSIZE));
    *(uint32_t*)(pkt + 4) = q_be32(sock->unreliableSendSequence++);
    memcpy(pkt + 8, data->data, (size_t)data->cursize);
    q_udp_send_raw(sock->socket, ip_h, port_h, pkt, data->cursize + NET_HEADERSIZE);
    return 1;
}

int UDP_QGetMessage(qsocket_t *sock) {
    if (!sock || sock->socket < 0) return -1;
    uint32_t ip_h; uint16_t port_h;
    q_get_addr(&sock->addr, &ip_h, &port_h);

    // Повторная отправка reliable-пакета если ACK не пришёл за 0.5 с
    if (!sock->canSend && (net_time - sock->lastSendTime) > 0.5) {
        udp_send_chunk(sock);
    }

    static ov_udp_pkt_t rx;
    for (;;) {
        int n = ov_udp_recv(sock->socket, &rx);
        if (n <= 0) return 0;
        if (n < (int)NET_HEADERSIZE) continue;

        uint32_t hdr = q_be32(*(uint32_t*)(rx.data + 0));
        uint32_t seq = q_be32(*(uint32_t*)(rx.data + 4));
        int plen = (int)(hdr & NETFLAG_LENGTH_MASK) - (int)NET_HEADERSIZE;
        if (plen < 0 || plen + (int)NET_HEADERSIZE > n) continue;

        sock->lastMessageTime = net_time;

        if (hdr & NETFLAG_UNRELIABLE) {
            if (seq < sock->unreliableReceiveSequence) continue;
            sock->unreliableReceiveSequence = seq + 1;
            SZ_Clear(&net_message);
            SZ_Write(&net_message, rx.data + 8, plen);
            return 2;
        }

        if (hdr & NETFLAG_ACK) {
            if (seq == sock->sendSequence) {
                sock->sendSequence++;
                if (sock->sendMessageLength > MAX_DATAGRAM) {
                    sock->sendMessageLength -= MAX_DATAGRAM;
                    memmove(sock->sendMessage, sock->sendMessage + MAX_DATAGRAM, (size_t)sock->sendMessageLength);
                    udp_send_chunk(sock);
                } else {
                    sock->sendMessageLength = 0;
                    sock->canSend = true;
                }
            }
            continue;
        }

        if (hdr & NETFLAG_DATA) {
            // Всегда отвечаем ACK
            uint32_t ack[2];
            ack[0] = q_be32(NETFLAG_ACK | (uint32_t)NET_HEADERSIZE);
            ack[1] = q_be32(seq);
            q_udp_send_raw(sock->socket, ip_h, port_h, ack, 8);

            if (seq != sock->receiveSequence) continue;
            sock->receiveSequence++;

            if (sock->receiveMessageLength + plen <= NET_MAXMESSAGE) {
                memcpy(sock->receiveMessage + sock->receiveMessageLength, rx.data + 8, (size_t)plen);
                sock->receiveMessageLength += plen;
            }
            if (hdr & NETFLAG_EOM) {
                SZ_Clear(&net_message);
                SZ_Write(&net_message, sock->receiveMessage, sock->receiveMessageLength);
                sock->receiveMessageLength = 0;
                return 1;
            }
        }
    }
}

qboolean UDP_CanSendMessage(qsocket_t *sock) { return sock ? sock->canSend : false; }
qboolean UDP_CanSendUnreliableMessage(qsocket_t *sock) { (void)sock; return true; }

void UDP_Close(qsocket_t *sock) {
    if (sock && sock->socket >= 0) {
        ov_udp_close(sock->socket);
        sock->socket = -1;
    }
}
