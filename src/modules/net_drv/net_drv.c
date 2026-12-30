// net_drv.c — Перезагружаемый драйвер сети overOS (/drivers/net.drv)
// Realtek RTL8168/8111 + фоновый DHCP/ARP/ICMP Ping + Ring-3 UDP/TCP + агент ovlink (UDP:9090)
#include "../../drivers/api.h"
#include <stdint.h>
#include <stddef.h>

#define DMAP_BASE 0xFFFF800000000000ULL
#define NUM_DESC  32
#define OVLINK_PORT 9090

#define OP_PING   1
#define OP_LS     2
#define OP_READ   3
#define OP_WBEGIN 4
#define OP_WDATA  5
#define OP_WEND   6
#define OP_RM     7
#define OP_MKDIR  8
#define OP_EXEC   9
#define OP_RELOAD 10
#define OP_FBINFO 11
#define OP_FB2X   12
#define OP_DIAG   13
#define OP_FB1X   14

typedef struct {
    volatile uint32_t opts1;
    volatile uint32_t opts2;
    volatile uint32_t buf_low;
    volatile uint32_t buf_high;
} __attribute__((packed)) rtl_desc_t;

typedef struct {
    uint8_t  dest_mac[6];
    uint8_t  src_mac[6];
    uint16_t ethertype;
} __attribute__((packed)) eth_hdr_t;

typedef struct {
    uint16_t hw_type;
    uint16_t proto_type;
    uint8_t  hw_len;
    uint8_t  proto_len;
    uint16_t opcode;
    uint8_t  src_mac[6];
    uint32_t src_ip;
    uint8_t  dst_mac[6];
    uint32_t dst_ip;
} __attribute__((packed)) arp_pkt_t;

typedef struct {
    uint8_t  ver_ihl;
    uint8_t  tos;
    uint16_t total_length;
    uint16_t id;
    uint16_t frag_off;
    uint8_t  ttl;
    uint8_t  protocol;
    uint16_t checksum;
    uint32_t src_ip;
    uint32_t dst_ip;
} __attribute__((packed)) ipv4_hdr_t;

typedef struct {
    uint8_t  type;
    uint8_t  code;
    uint16_t checksum;
    uint16_t id;
    uint16_t seq;
} __attribute__((packed)) icmp_hdr_t;

typedef struct {
    uint16_t src_port;
    uint16_t dst_port;
    uint16_t length;
    uint16_t checksum;
} __attribute__((packed)) udp_hdr_t;

typedef struct {
    uint8_t  op, htype, hlen, hops;
    uint32_t xid;
    uint16_t secs, flags;
    uint32_t ciaddr, yiaddr, siaddr, giaddr;
    uint8_t  chaddr[16];
    uint8_t  sname[64];
    uint8_t  file[128];
    uint32_t magic;
    uint8_t  options[64];
} __attribute__((packed)) dhcp_pkt_t;

typedef struct {
    char     magic[4];   // "OVLK"
    uint8_t  op;
    uint8_t  status;
    uint16_t seq;
    uint32_t arg1;
    uint32_t data_len;
    uint8_t  data[1024];
} __attribute__((packed)) ovlink_pkt_t;

// Заголовок модуля .DRV (формат DSYS + SREL)
int driver_entry(const devos_api_t* api, const char* args);

__attribute__((section(".header"), used))
const sys_header_t drv_header = {
    { SYS_MAGIC_0, SYS_MAGIC_1, SYS_MAGIC_2, SYS_MAGIC_3 },
    (driver_entry_t)driver_entry,
    1,
    "net",
    SYS_FLAG_RESIDENT
};

static const devos_api_t* g_api = 0;

// --- Синхронизация доступа к RTL8168 и буферам между drv_poll_thread и сисколлами ---
static volatile int s_net_lock = 0;

static inline int net_trylock(void) {
    return __sync_lock_test_and_set(&s_net_lock, 1) == 0;
}

static inline void net_lock(void) {
    while (__sync_lock_test_and_set(&s_net_lock, 1)) {
        __asm__ volatile ("pause" ::: "memory");
    }
}

static inline void net_unlock(void) {
    __sync_lock_release(&s_net_lock);
}

static uint8_t  ring_storage_tx[sizeof(rtl_desc_t) * NUM_DESC + 256];
static uint8_t  ring_storage_rx[sizeof(rtl_desc_t) * NUM_DESC + 256];
static rtl_desc_t* tx_ring = 0;
static rtl_desc_t* rx_ring = 0;
static uint8_t  tx_buffers[NUM_DESC][2048] __attribute__((aligned(128)));
static uint8_t  rx_buffers[NUM_DESC][2048] __attribute__((aligned(128)));

static uint16_t rtl_io_base = 0;
static uint8_t  rtl_mac[6];
static int      tx_idx = 0;
static int      rx_idx = 0;
static volatile int rtl_ok = 0;

static uint32_t my_ip      = 0xC0A80064; // fallback 192.168.0.100
static uint32_t gateway_ip = 0xC0A80001; // 192.168.0.1
static uint32_t rx_count   = 0;
static uint32_t tx_count   = 0;
static uint16_t ip_id_seq  = 1;

// Буфер загрузки файла (OP_WBEGIN/WDATA/WEND) и кэш чтения (OP_READ)
static uint64_t up_phys = 0;
static uint32_t up_pages = 0;
static uint32_t up_size = 0;
static char     up_path[160];

static uint64_t rd_phys = 0;
static uint32_t rd_pages = 0;
static int      rd_size = 0;
static char     rd_path[160];

// Захват вывода exec_cmd для OP_EXEC
static char     exec_cap[1024];
static int      exec_cap_len = 0;

// --- Вспомогательные функции (без libc) ---
static inline uint16_t htons(uint16_t v) { return (uint16_t)((v << 8) | (v >> 8)); }
static inline uint32_t htonl(uint32_t v) {
    return ((v & 0xFF000000U) >> 24) | ((v & 0x00FF0000U) >> 8) |
           ((v & 0x0000FF00U) << 8)  | ((v & 0x000000FFU) << 24);
}
#define ntohs htons
#define ntohl htonl

static void k_memset(void* p, uint8_t v, size_t n) {
    uint8_t* b = (uint8_t*)p;
    for (size_t i = 0; i < n; i++) b[i] = v;
}
static void k_memcpy(void* d, const void* s, size_t n) {
    uint8_t* dst = (uint8_t*)d;
    const uint8_t* src = (const uint8_t*)s;
    for (size_t i = 0; i < n; i++) dst[i] = src[i];
}
static int k_streq(const char* a, const char* b) {
    while (*a && *b && *a == *b) { a++; b++; }
    return *a == 0 && *b == 0;
}
static void k_strlcpy(char* d, const char* s, int cap) {
    int i = 0;
    if (s) while (s[i] && i < cap - 1) { d[i] = s[i]; i++; }
    d[i] = 0;
}
static void k_append(char* out, int max, int* pos, const char* s) {
    while (*s && *pos < max - 1) out[(*pos)++] = *s++;
    out[*pos] = 0;
}
static void k_append_u32(char* out, int max, int* pos, uint32_t v) {
    char tmp[16]; int n = 0;
    if (v == 0) tmp[n++] = '0';
    else while (v > 0 && n < 15) { tmp[n++] = (char)('0' + (v % 10)); v /= 10; }
    while (n > 0 && *pos < max - 1) out[(*pos)++] = tmp[--n];
    out[*pos] = 0;
}
static void k_append_ip(char* out, int max, int* pos, uint32_t ip) {
    k_append_u32(out, max, pos, (ip >> 24) & 0xFF); k_append(out, max, pos, ".");
    k_append_u32(out, max, pos, (ip >> 16) & 0xFF); k_append(out, max, pos, ".");
    k_append_u32(out, max, pos, (ip >> 8)  & 0xFF); k_append(out, max, pos, ".");
    k_append_u32(out, max, pos, ip & 0xFF);
}

static inline uint32_t virt_to_phys(void* vaddr) {
    uintptr_t va = (uintptr_t)vaddr;
    if (va >= 0xFFFFFFFF80000000ULL) return (uint32_t)(va - 0xFFFFFFFF80000000ULL);
    if (va >= DMAP_BASE)             return (uint32_t)(va - DMAP_BASE);
    return (uint32_t)va;
}
static inline void flush_cl(volatile void* p) {
    __asm__ volatile ("clflush (%0)" :: "r"(p) : "memory");
}
static inline void flush_range(volatile void* p, size_t len) {
    uintptr_t a = (uintptr_t)p;
    for (size_t i = 0; i < len; i += 64) flush_cl((volatile void*)(a + i));
    __asm__ volatile ("mfence" ::: "memory");
}

static uint16_t net_checksum(const void* data, size_t len) {
    uint32_t sum = 0;
    const uint16_t* ptr = (const uint16_t*)data;
    while (len > 1) { sum += *ptr++; len -= 2; }
    if (len == 1) sum += *(const uint8_t*)ptr;
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    return (uint16_t)(~sum);
}

// --- Realtek RTL8168/8111 HW ---
static void pci_wake_d0(uint8_t bus, uint8_t slot, uint8_t func) {
    uint32_t st = g_api->pci_config_read(bus, slot, func, 0x04);
    if (!(st & (1U << 20))) return;
    uint8_t cap = (uint8_t)(g_api->pci_config_read(bus, slot, func, 0x34) & 0xFF);
    int lim = 48;
    while (cap >= 0x40 && lim--) {
        uint32_t hdr = g_api->pci_config_read(bus, slot, func, cap);
        if ((hdr & 0xFF) == 0x01) {
            uint32_t pm = g_api->pci_config_read(bus, slot, func, (uint8_t)(cap + 4));
            if (pm & 0x03) {
                g_api->pci_config_write(bus, slot, func, (uint8_t)(cap + 4), pm & ~0x03U);
                g_api->sleep_ms(15);
            }
            return;
        }
        cap = (uint8_t)((hdr >> 8) & 0xFF);
    }
}

static int rtl_cplus; // QEMU RTL8139C+ uses a different TX doorbell.
static int rtl_init(void) {
    for (uint16_t b = 0; b < 8; b++) {
        for (uint8_t s = 0; s < 32; s++) {
            for (uint8_t f = 0; f < 8; f++) {
                uint32_t vd = g_api->pci_config_read((uint8_t)b, s, f, 0x00);
                if ((vd & 0xFFFF) == 0xFFFF) continue;
                uint8_t cls = (uint8_t)((g_api->pci_config_read((uint8_t)b, s, f, 0x08) >> 24) & 0xFF);
                if (cls == 0x02 || cls == 0x06) {
                    uint32_t cmd = g_api->pci_config_read((uint8_t)b, s, f, 0x04);
                    g_api->pci_config_write((uint8_t)b, s, f, 0x04, cmd | 0x07U);
                }
            }
        }
    }

    uint8_t bus = 0, slot = 0, func = 0;
    int found = 0;
    for (uint16_t b = 0; b < 256 && !found; b++) {
        for (uint8_t s = 0; s < 32 && !found; s++) {
            for (uint8_t f = 0; f < 8; f++) {
                uint32_t id = g_api->pci_config_read((uint8_t)b, s, f, 0x00);
                if (id == 0x816810ECU || id == 0x813910ECU) {
                    rtl_cplus = id == 0x813910ECU;
                    bus = (uint8_t)b; slot = s; func = f;
                    found = 1;
                    break;
                }
            }
        }
    }
    if (!found) return 0;

    pci_wake_d0(bus, slot, func);
    uint32_t pci_cmd = g_api->pci_config_read(bus, slot, func, 0x04);
    g_api->pci_config_write(bus, slot, func, 0x04, pci_cmd | 0x07U);

    uint32_t bar0 = g_api->pci_config_read(bus, slot, func, 0x10);
    rtl_io_base = (uint16_t)(bar0 & ~0x3U);

    // Soft reset
    g_api->outb((uint16_t)(rtl_io_base + 0x37), 0x10);
    for (int t = 0; t < 1000 && (g_api->inb((uint16_t)(rtl_io_base + 0x37)) & 0x10); t++) {
        g_api->sleep_ms(1);
    }

    for (int i = 0; i < 6; i++) rtl_mac[i] = g_api->inb((uint16_t)(rtl_io_base + i));

    tx_ring = (rtl_desc_t*)(((uintptr_t)ring_storage_tx + 255) & ~(uintptr_t)255);
    rx_ring = (rtl_desc_t*)(((uintptr_t)ring_storage_rx + 255) & ~(uintptr_t)255);

    for (int i = 0; i < NUM_DESC; i++) {
        tx_ring[i].opts1 = (i == NUM_DESC - 1) ? 0x40000000U : 0;
        tx_ring[i].opts2 = 0;
        tx_ring[i].buf_low = virt_to_phys(tx_buffers[i]);
        tx_ring[i].buf_high = 0;
        flush_cl(&tx_ring[i]);
    }
    for (int i = 0; i < NUM_DESC; i++) {
        uint32_t fl = 0x80000000U | 1536U;
        if (i == NUM_DESC - 1) fl |= 0x40000000U;
        rx_ring[i].opts1 = fl;
        rx_ring[i].opts2 = 0;
        rx_ring[i].buf_low = virt_to_phys(rx_buffers[i]);
        rx_ring[i].buf_high = 0;
        flush_cl(&rx_ring[i]);
    }

    g_api->outb((uint16_t)(rtl_io_base + 0x50), 0xC0);
    g_api->outw((uint16_t)(rtl_io_base + 0xE0), rtl_cplus ? 0x0003 : 0x0020);

    uint32_t tx_p = virt_to_phys(tx_ring);
    uint32_t rx_p = virt_to_phys(rx_ring);
    g_api->outl((uint16_t)(rtl_io_base + 0x24), 0);
    g_api->outl((uint16_t)(rtl_io_base + 0x20), tx_p);
    g_api->outl((uint16_t)(rtl_io_base + 0x2C), 0);
    g_api->outl((uint16_t)(rtl_io_base + 0x28), tx_p);
    g_api->outl((uint16_t)(rtl_io_base + 0xE8), 0);
    g_api->outl((uint16_t)(rtl_io_base + 0xE4), rx_p);

    g_api->outw((uint16_t)(rtl_io_base + 0xDA), 0x3FFF);
    g_api->outb((uint16_t)(rtl_io_base + 0xEC), 0x3B);
    g_api->outl((uint16_t)(rtl_io_base + 0x40), 0x03000500U);
    g_api->outl((uint16_t)(rtl_io_base + 0x44), 0x0000E50EU);

    g_api->outb((uint16_t)(rtl_io_base + 0x37), 0x0C);
    g_api->outb((uint16_t)(rtl_io_base + 0x50), 0x00);
    g_api->outw((uint16_t)(rtl_io_base + 0x3E), 0xFFFF);
    g_api->outw((uint16_t)(rtl_io_base + 0x3C), 0x0000);

    tx_idx = 0; rx_idx = 0;
    rtl_ok = 1;
    return 1;
}

// Вызывается только под s_net_lock (или при инициализации до регистрации хуков)
static int net_send(const void* pkt, size_t len) {
    if (!rtl_ok || len > 1518) return 0;
    uint8_t* dst = tx_buffers[tx_idx];
    k_memcpy(dst, pkt, len);
    size_t wlen = (len < 60) ? 60 : len;
    if (wlen > len) k_memset(dst + len, 0, wlen - len);

    tx_ring[tx_idx].buf_low  = virt_to_phys(dst);
    tx_ring[tx_idx].buf_high = 0;
    tx_ring[tx_idx].opts2    = 0;
    uint32_t fl = 0x80000000U | 0x20000000U | 0x10000000U | ((uint32_t)wlen & 0x3FFFU);
    if (tx_idx == NUM_DESC - 1) fl |= 0x40000000U;
    tx_ring[tx_idx].opts1 = fl;

    flush_range(dst, wlen);
    flush_cl(&tx_ring[tx_idx]);

    g_api->outw((uint16_t)(rtl_io_base + 0x3E), 0x0004);
    g_api->outb((uint16_t)(rtl_io_base + (rtl_cplus ? 0xD9 : 0x38)), 0x40);

    uint32_t wait = 4000000;
    while (--wait) {
        uint16_t isr = g_api->inw((uint16_t)(rtl_io_base + 0x3E));
        if (isr & 0x0004) { g_api->outw((uint16_t)(rtl_io_base + 0x3E), 0x0004); break; }
        flush_cl(&tx_ring[tx_idx]);
        if (!(tx_ring[tx_idx].opts1 & 0x80000000U)) break;
        __asm__ volatile ("pause" ::: "memory");
    }
    if (!wait) return 0;
    tx_idx = (tx_idx + 1) % NUM_DESC;
    tx_count++;
    return 1;
}

// Вызывается только под s_net_lock (или при инициализации)
static int net_recv(uint8_t* out, size_t max_len) {
    if (!rtl_ok) return 0;
    flush_cl(&rx_ring[rx_idx]);
    if (rx_ring[rx_idx].opts1 & 0x80000000U) return 0;

    uint32_t opts = rx_ring[rx_idx].opts1;
    int len = (int)(opts & 0x3FFFU) - 4;
    if (len > (int)max_len) len = (int)max_len;
    if (len > 0) {
        flush_range(rx_buffers[rx_idx], (size_t)len);
        k_memcpy(out, rx_buffers[rx_idx], (size_t)len);
        rx_count++;
    }

    uint32_t fl = 0x80000000U | 1536U;
    if (rx_idx == NUM_DESC - 1) fl |= 0x40000000U;
    rx_ring[rx_idx].opts2 = 0;
    rx_ring[rx_idx].opts1 = fl;
    flush_cl(&rx_ring[rx_idx]);
    g_api->outw((uint16_t)(rtl_io_base + 0x3E), 0x0031);
    rx_idx = (rx_idx + 1) % NUM_DESC;
    return len > 0 ? len : 0;
}

static void send_arp_reply(const uint8_t* dst_mac, uint32_t dst_ip) {
    uint8_t buf[64];
    k_memset(buf, 0, sizeof(buf));
    eth_hdr_t* eth = (eth_hdr_t*)buf;
    arp_pkt_t* arp = (arp_pkt_t*)(buf + sizeof(eth_hdr_t));
    k_memcpy(eth->dest_mac, dst_mac, 6);
    k_memcpy(eth->src_mac, rtl_mac, 6);
    eth->ethertype = htons(0x0806);
    arp->hw_type = htons(1); arp->proto_type = htons(0x0800);
    arp->hw_len = 6; arp->proto_len = 4;
    arp->opcode = htons(2);
    k_memcpy(arp->src_mac, rtl_mac, 6);
    arp->src_ip = htonl(my_ip);
    k_memcpy(arp->dst_mac, dst_mac, 6);
    arp->dst_ip = htonl(dst_ip);
    net_send(buf, sizeof(eth_hdr_t) + sizeof(arp_pkt_t));
}

static void send_udp(const uint8_t* dst_mac, uint32_t dst_ip, uint16_t src_port, uint16_t dst_port,
                     const void* payload, uint16_t plen) {
    static uint8_t tx[1536];
    size_t udp_len = sizeof(udp_hdr_t) + plen;
    size_t ip_len  = sizeof(ipv4_hdr_t) + udp_len;
    size_t tot_len = sizeof(eth_hdr_t) + ip_len;
    if (tot_len > sizeof(tx)) return;

    eth_hdr_t*  eth = (eth_hdr_t*)tx;
    ipv4_hdr_t* ip  = (ipv4_hdr_t*)(tx + sizeof(eth_hdr_t));
    udp_hdr_t*  udp = (udp_hdr_t*)(tx + sizeof(eth_hdr_t) + sizeof(ipv4_hdr_t));
    uint8_t*    dat = tx + sizeof(eth_hdr_t) + sizeof(ipv4_hdr_t) + sizeof(udp_hdr_t);

    k_memcpy(eth->dest_mac, dst_mac, 6);
    k_memcpy(eth->src_mac, rtl_mac, 6);
    eth->ethertype = htons(0x0800);

    ip->ver_ihl = 0x45; ip->tos = 0;
    ip->total_length = htons((uint16_t)ip_len);
    ip->id = htons(ip_id_seq++);
    ip->frag_off = 0; ip->ttl = 64; ip->protocol = 17;
    ip->checksum = 0;
    ip->src_ip = htonl(my_ip);
    ip->dst_ip = htonl(dst_ip);
    ip->checksum = net_checksum(ip, sizeof(ipv4_hdr_t));

    udp->src_port = htons(src_port);
    udp->dst_port = htons(dst_port);
    udp->length   = htons((uint16_t)udp_len);
    udp->checksum = 0;

    k_memcpy(dat, payload, plen);
    net_send(tx, tot_len);
}

// --- Быстрый DHCP при инициализации ---
static void run_dhcp(void) {
    static uint8_t rx[1536];
    static dhcp_pkt_t d;
    uint8_t bcast[6] = {0xFF,0xFF,0xFF,0xFF,0xFF,0xFF};
    uint32_t xid = 0x4F564552U;

    for (int i = 0; i < 20; i++) {
        if (rtl_cplus || g_api->inb((uint16_t)(rtl_io_base + 0x6C)) & 0x02) break;
        g_api->sleep_ms(100);
    }

    uint32_t saved_ip = my_ip;
    my_ip = 0;

    k_memset(&d, 0, sizeof(d));
    d.op = 1; d.htype = 1; d.hlen = 6; d.xid = htonl(xid); d.flags = htons(0x8000);
    k_memcpy(d.chaddr, rtl_mac, 6);
    d.magic = htonl(0x63825363U);
    int o = 0;
    d.options[o++] = 53; d.options[o++] = 1; d.options[o++] = 1;
    d.options[o++] = 55; d.options[o++] = 2; d.options[o++] = 1; d.options[o++] = 3;
    d.options[o++] = 255;

    send_udp(bcast, 0xFFFFFFFFU, 68, 67, &d, (uint16_t)sizeof(d));

    uint32_t offered_ip = 0, server_ip = 0, router_ip = 0;
    uint32_t start = *g_api->timer_ticks_ptr;
    while ((*g_api->timer_ticks_ptr - start) < 2500) {
        int len = net_recv(rx, sizeof(rx));
        if (len >= (int)(sizeof(eth_hdr_t) + sizeof(ipv4_hdr_t) + sizeof(udp_hdr_t) + 240)) {
            eth_hdr_t* eth = (eth_hdr_t*)rx;
            if (ntohs(eth->ethertype) == 0x0800) {
                ipv4_hdr_t* ip = (ipv4_hdr_t*)(rx + sizeof(eth_hdr_t));
                if (ip->protocol == 17) {
                    udp_hdr_t* udp = (udp_hdr_t*)(rx + sizeof(eth_hdr_t) + sizeof(ipv4_hdr_t));
                    if (ntohs(udp->dst_port) == 68) {
                        dhcp_pkt_t* r = (dhcp_pkt_t*)((uint8_t*)udp + sizeof(udp_hdr_t));
                        if (r->op == 2 && ntohl(r->xid) == xid && r->yiaddr) {
                            offered_ip = ntohl(r->yiaddr);
                            server_ip  = ntohl(ip->src_ip);
                            for (int i = 0; i < 60 && r->options[i] != 255; ) {
                                uint8_t code = r->options[i++];
                                if (code == 0) continue;
                                uint8_t olen = r->options[i++];
                                if (code == 3 && olen >= 4) {
                                    router_ip = ((uint32_t)r->options[i] << 24) | ((uint32_t)r->options[i+1] << 16) |
                                                ((uint32_t)r->options[i+2] << 8) | r->options[i+3];
                                } else if (code == 54 && olen >= 4) {
                                    server_ip = ((uint32_t)r->options[i] << 24) | ((uint32_t)r->options[i+1] << 16) |
                                                ((uint32_t)r->options[i+2] << 8) | r->options[i+3];
                                }
                                i += olen;
                            }
                            break;
                        }
                    }
                }
            }
        }
        g_api->sleep_ms(5);
    }

    if (offered_ip) {
        k_memset(&d, 0, sizeof(d));
        d.op = 1; d.htype = 1; d.hlen = 6; d.xid = htonl(xid); d.flags = htons(0x8000);
        k_memcpy(d.chaddr, rtl_mac, 6);
        d.magic = htonl(0x63825363U);
        o = 0;
        d.options[o++] = 53; d.options[o++] = 1; d.options[o++] = 3;
        d.options[o++] = 50; d.options[o++] = 4;
        d.options[o++] = (uint8_t)(offered_ip >> 24); d.options[o++] = (uint8_t)(offered_ip >> 16);
        d.options[o++] = (uint8_t)(offered_ip >> 8);  d.options[o++] = (uint8_t)(offered_ip);
        d.options[o++] = 54; d.options[o++] = 4;
        d.options[o++] = (uint8_t)(server_ip >> 24); d.options[o++] = (uint8_t)(server_ip >> 16);
        d.options[o++] = (uint8_t)(server_ip >> 8);  d.options[o++] = (uint8_t)(server_ip);
        d.options[o++] = 255;
        send_udp(bcast, 0xFFFFFFFFU, 68, 67, &d, (uint16_t)sizeof(d));
        g_api->sleep_ms(150);

        my_ip = offered_ip;
        if (router_ip) gateway_ip = router_ip;
    } else {
        my_ip = saved_ip;
    }
}

// --- Освобождение временных PMM буферов ---
static void free_pages_buf(uint64_t* phys, uint32_t* pages) {
    if (*phys && *pages) {
        for (uint32_t i = 0; i < *pages; i++) {
            g_api->pmm_free_page((void*)(*phys + (uint64_t)i * 4096ULL));
        }
    }
    *phys = 0; *pages = 0;
}

static void exec_term_hook(const char* text) {
    if (!text) return;
    while (*text && exec_cap_len < (int)sizeof(exec_cap) - 1) {
        exec_cap[exec_cap_len++] = *text++;
    }
    exec_cap[exec_cap_len] = '\0';
}

// --- Обработчик пакетов удалённого агента ovlink (UDP:9090) ---
static void handle_ovlink(const uint8_t* src_mac, uint32_t src_ip, uint16_t src_port,
                          const ovlink_pkt_t* req) {
    ovlink_pkt_t rep;
    const int slow = req->op >= OP_LS && req->op <= OP_RELOAD;
    k_memset(&rep, 0, sizeof(rep));
    rep.magic[0]='O'; rep.magic[1]='V'; rep.magic[2]='L'; rep.magic[3]='K';
    rep.op  = req->op;
    rep.seq = req->seq;
    rep.status = 0;

    if (req->op == OP_PING) {
        int p = 0;
        k_append((char*)rep.data, 1024, &p, "overOS net.drv v6 | IP=");
        k_append_ip((char*)rep.data, 1024, &p, my_ip);
        k_append((char*)rep.data, 1024, &p, " | up=");
        k_append_u32((char*)rep.data, 1024, &p, (*g_api->timer_ticks_ptr) / 1000U);
        k_append((char*)rep.data, 1024, &p, "s | rx=");
        k_append_u32((char*)rep.data, 1024, &p, rx_count);
        k_append((char*)rep.data, 1024, &p, " tx=");
        k_append_u32((char*)rep.data, 1024, &p, tx_count);
        rep.data_len = (uint32_t)p;
    }
    else if (req->op == OP_DIAG) {
        rep.status = 99;
        if (g_api->kernel_symbols) {
            for (int i = 0; g_api->kernel_symbols[i].name; ++i) {
                if (!k_streq(g_api->kernel_symbols[i].name, "tg_diag_snapshot")) continue;
                typedef unsigned (*snap_fn)(char*, unsigned);
                snap_fn fn = (snap_fn)(intptr_t)(int32_t)g_api->kernel_symbols[i].addr;
                rep.data_len = fn((char*)rep.data, sizeof(rep.data));
                rep.status = 0;
                break;
            }
        }
    }
    else if (req->op == OP_LS) {
        char path[160];
        uint32_t n = req->data_len < 159 ? req->data_len : 159;
        k_memcpy(path, req->data, n); path[n] = 0;
        static fs_file_info_api_t ents[32];
        g_api->fs_lock();
        int cnt = g_api->fs_list_dir_abs(path[0] ? path : "/", ents, 32);
        g_api->fs_unlock();
        if (cnt < 0) {
            rep.status = 1;
        } else {
            int p = 0;
            for (int i = 0; i < cnt && p < 980; i++) {
                const char* nm = ents[i].clean_name[0] ? ents[i].clean_name : ents[i].name;
                k_append((char*)rep.data, 1024, &p, (ents[i].attr & 0x10) ? "[D] " : "[F] ");
                k_append((char*)rep.data, 1024, &p, nm);
                if (!(ents[i].attr & 0x10)) {
                    k_append((char*)rep.data, 1024, &p, " (");
                    k_append_u32((char*)rep.data, 1024, &p, ents[i].size);
                    k_append((char*)rep.data, 1024, &p, "B)");
                }
                k_append((char*)rep.data, 1024, &p, "\n");
            }
            rep.data_len = (uint32_t)p;
        }
    }
    else if (req->op == OP_READ) {
        char path[160];
        uint32_t n = req->data_len < 159 ? req->data_len : 159;
        k_memcpy(path, req->data, n); path[n] = 0;
        uint32_t off = req->arg1;

        if (!rd_phys || !k_streq(rd_path, path) || off == 0) {
            free_pages_buf(&rd_phys, &rd_pages);
            uint32_t max_bytes = 2U * 1024U * 1024U;
            uint32_t pages = max_bytes / 4096U;
            uint64_t phys = (uint64_t)g_api->pmm_alloc_pages(pages);
            if (!phys) { rep.status = 2; goto send_rep; }
            uint8_t* vbuf = (uint8_t*)(DMAP_BASE + phys);
            g_api->fs_lock();
            int got = g_api->fs_read_file(path, vbuf, max_bytes);
            g_api->fs_unlock();
            if (got < 0) {
                for (uint32_t i = 0; i < pages; i++) g_api->pmm_free_page((void*)(phys + (uint64_t)i * 4096ULL));
                rep.status = 1;
                goto send_rep;
            }
            rd_phys = phys; rd_pages = pages; rd_size = got;
            k_strlcpy(rd_path, path, sizeof(rd_path));
        }

        rep.arg1 = (uint32_t)rd_size;
        if ((int)off < rd_size) {
            uint32_t rem = (uint32_t)rd_size - off;
            uint32_t chunk = rem > 1024 ? 1024 : rem;
            k_memcpy(rep.data, (uint8_t*)(DMAP_BASE + rd_phys) + off, chunk);
            rep.data_len = chunk;
        } else {
            rep.data_len = 0;
        }
    }
    else if (req->op == OP_WBEGIN) {
        free_pages_buf(&up_phys, &up_pages);
        uint32_t tot = req->arg1;
        if (tot == 0 || tot > 64U * 1024U * 1024U) { rep.status = 3; goto send_rep; }
        uint32_t pages = (tot + 4095U) / 4096U;
        uint64_t phys = (uint64_t)g_api->pmm_alloc_pages(pages);
        if (!phys) { rep.status = 2; goto send_rep; }
        up_phys = phys; up_pages = pages; up_size = tot;
        uint32_t n = req->data_len < 159 ? req->data_len : 159;
        k_memcpy(up_path, req->data, n); up_path[n] = 0;
        k_memset((void*)(DMAP_BASE + up_phys), 0, (size_t)pages * 4096U);
    }
    else if (req->op == OP_WDATA) {
        uint32_t off = req->arg1;
        uint32_t len = req->data_len;
        if (!up_phys || len > 1024 || off > up_size || len > up_size - off) { rep.status = 4; goto send_rep; }
        k_memcpy((uint8_t*)(DMAP_BASE + up_phys) + off, req->data, len);
    }
    else if (req->op == OP_WEND) {
        if (!up_phys || !up_path[0]) { rep.status = 4; goto send_rep; }
        g_api->fs_lock();
        int ok = g_api->fs_write_file(up_path, (const void*)(DMAP_BASE + up_phys), up_size);
        g_api->fs_unlock();
        if (!ok) {
            int p = 0;
            k_append((char*)rep.data, 1024, &p, "fs_write_file=0 path=");
            k_append((char*)rep.data, 1024, &p, up_path);
            k_append((char*)rep.data, 1024, &p, " size=");
            k_append_u32((char*)rep.data, 1024, &p, up_size);
            rep.data_len = (uint32_t)p;
            rep.status = 5;
        }
        free_pages_buf(&up_phys, &up_pages);
        up_size = 0; up_path[0] = 0;
    }
    else if (req->op == OP_RM) {
        char path[160];
        uint32_t n = req->data_len < 159 ? req->data_len : 159;
        k_memcpy(path, req->data, n); path[n] = 0;
        g_api->fs_lock();
        int ok = g_api->fs_remove_file(path);
        g_api->fs_unlock();
        if (!ok) rep.status = 1;
    }
    else if (req->op == OP_MKDIR) {
        char path[160];
        uint32_t n = req->data_len < 159 ? req->data_len : 159;
        k_memcpy(path, req->data, n); path[n] = 0;
        g_api->fs_lock();
        int ok = g_api->fs_make_folder(path);
        g_api->fs_unlock();
        if (!ok) rep.status = 1;
    }
    else if (req->op == OP_EXEC) {
        char cmd[160];
        uint32_t n = req->data_len < 159 ? req->data_len : 159;
        k_memcpy(cmd, req->data, n); cmd[n] = 0;

        if (cmd[0] == 's' && cmd[1] == 'p' && cmd[2] == 'a' && cmd[3] == 'w' && cmd[4] == 'n' && cmd[5] == ' ') {
            const char* p = cmd + 6;
            while (*p == ' ') p++;
            char path[128]; int pl = 0;
            while (p[pl] && p[pl] != ' ' && pl < 127) { path[pl] = p[pl]; pl++; }
            path[pl] = 0;
            const char* arg = p + pl;
            while (*arg == ' ') arg++;

            void* fn_spawn = 0;
            void* fn_start = 0;
            if (g_api->kernel_symbols) {
                for (int i = 0; g_api->kernel_symbols[i].name; i++) {
                    if (k_streq(g_api->kernel_symbols[i].name, "prog_spawn"))
                        fn_spawn = (void*)(uint64_t)(int64_t)(int32_t)g_api->kernel_symbols[i].addr;
                    else if (k_streq(g_api->kernel_symbols[i].name, "sched_start_process"))
                        fn_start = (void*)(uint64_t)(int64_t)(int32_t)g_api->kernel_symbols[i].addr;
                }
            }
            int outp = 0;
            if (fn_spawn && fn_start) {
                typedef void* (*spawn_t)(const char*, const char*, int, int, int, int*);
                typedef void  (*start_t)(void*);
                int err = 0;
                void* proc = ((spawn_t)fn_spawn)(path, arg, 0, 0, 1, &err);
                if (proc) {
                    uint32_t pid = (uint32_t)(((uint64_t*)proc)[6]);
                    ((start_t)fn_start)(proc);
                    k_append((char*)rep.data, 1024, &outp, "spawned pid=");
                    k_append_u32((char*)rep.data, 1024, &outp, pid);
                    k_append((char*)rep.data, 1024, &outp, " path=");
                    k_append((char*)rep.data, 1024, &outp, path);
                } else {
                    k_append((char*)rep.data, 1024, &outp, "spawn failed err=");
                    k_append_u32((char*)rep.data, 1024, &outp, (uint32_t)(err < 0 ? -err : err));
                    rep.status = 1;
                }
            } else {
                k_append((char*)rep.data, 1024, &outp, "ksym prog_spawn not found");
                rep.status = 1;
            }
            rep.data_len = (uint32_t)outp;
        } else if (cmd[0] == 'k' && cmd[1] == 'i' && cmd[2] == 'l' && cmd[3] == 'l' && cmd[4] == ' ') {
            const char* p = cmd + 5;
            while (*p == ' ') p++;
            uint32_t pid = 0;
            while (*p >= '0' && *p <= '9') { pid = pid * 10 + (uint32_t)(*p - '0'); p++; }
            void* fn_kill = 0;
            if (g_api->kernel_symbols) {
                for (int i = 0; g_api->kernel_symbols[i].name; i++) {
                    if (k_streq(g_api->kernel_symbols[i].name, "sched_send_signal")) {
                        fn_kill = (void*)(uint64_t)(int64_t)(int32_t)g_api->kernel_symbols[i].addr;
                        break;
                    }
                }
            }
            int outp = 0;
            if (fn_kill && pid > 0) {
                typedef int (*kill_t)(uint64_t, int);
                int r = ((kill_t)fn_kill)((uint64_t)pid, 9);
                k_append((char*)rep.data, 1024, &outp, r == 0 ? "killed pid=" : "kill failed pid=");
                k_append_u32((char*)rep.data, 1024, &outp, pid);
                if (r != 0) rep.status = 1;
            } else {
                k_append((char*)rep.data, 1024, &outp, "kill invalid");
                rep.status = 1;
            }
            rep.data_len = (uint32_t)outp;
        } else {
            exec_cap_len = 0; exec_cap[0] = 0;
            g_api->set_term_hook(exec_term_hook);
            g_api->exec_cmd(cmd);
            g_api->set_term_hook(0);
            k_memcpy(rep.data, exec_cap, (size_t)exec_cap_len);
            rep.data_len = (uint32_t)exec_cap_len;
        }
    }
    else if (req->op == OP_RELOAD) {
        int p = 0;
        k_append((char*)rep.data, 1024, &p, "Reloading /drivers/net.drv...");
        rep.data_len = (uint32_t)p;
        goto send_rep;
    }
    else if (req->op == OP_FBINFO) {
        uint32_t info[4];
        info[0] = (uint32_t)g_api->screen_width;
        info[1] = (uint32_t)g_api->screen_height;
        info[2] = (uint32_t)(g_api->screen_width / 2);
        info[3] = (uint32_t)(g_api->screen_height / 2);
        k_memcpy(rep.data, info, sizeof(info));
        rep.data_len = sizeof(info);
    }
    else if (req->op == OP_FB2X) {
        if (!g_api->lfb || g_api->screen_width < 2 || g_api->screen_height < 2) {
            rep.status = 1;
            goto send_rep;
        }
        uint32_t w2 = (uint32_t)(g_api->screen_width / 2);
        uint32_t h2 = (uint32_t)(g_api->screen_height / 2);
        uint32_t total_px = w2 * h2;
        uint32_t stride_px = (uint32_t)(g_api->screen_pitch / 4);
        if (stride_px < g_api->screen_width) stride_px = g_api->screen_width;

        uint32_t start_px = req->arg1;
        uint32_t cnt = 0;
        uint8_t* dst = rep.data;
        const volatile uint32_t* lfb = g_api->lfb;
        while (cnt < 340 && (start_px + cnt) < total_px) {
            uint32_t idx = start_px + cnt;
            uint32_t y2 = idx / w2;
            uint32_t x2 = idx - y2 * w2;
            uint32_t px = lfb[(y2 * 2) * stride_px + (x2 * 2)];
            dst[cnt * 3 + 0] = (uint8_t)((px >> 16) & 0xFF);
            dst[cnt * 3 + 1] = (uint8_t)((px >> 8)  & 0xFF);
            dst[cnt * 3 + 2] = (uint8_t)(px & 0xFF);
            cnt++;
        }
        rep.arg1 = cnt;
        rep.data_len = cnt * 3;
    }
    else if (req->op == OP_FB1X) {
        if (!g_api->lfb || g_api->screen_width < 1 || g_api->screen_height < 1) {
            rep.status = 1;
            goto send_rep;
        }
        uint32_t w = (uint32_t)g_api->screen_width;
        uint32_t h = (uint32_t)g_api->screen_height;
        uint32_t total_px = w * h;
        uint32_t stride_px = (uint32_t)(g_api->screen_pitch / 4);
        if (stride_px < w) stride_px = w;

        uint32_t start_px = req->arg1;
        uint32_t cnt = 0;
        uint8_t* dst = rep.data;
        const volatile uint32_t* lfb = g_api->lfb;
        while (cnt < 340 && (start_px + cnt) < total_px) {
            uint32_t idx = start_px + cnt;
            uint32_t y = idx / w;
            uint32_t x = idx - y * w;
            uint32_t px = lfb[y * stride_px + x];
            dst[cnt * 3 + 0] = (uint8_t)((px >> 16) & 0xFF);
            dst[cnt * 3 + 1] = (uint8_t)((px >> 8)  & 0xFF);
            dst[cnt * 3 + 2] = (uint8_t)(px & 0xFF);
            cnt++;
        }
        rep.arg1 = cnt;
        rep.data_len = cnt * 3;
    } else {
        rep.status = 99;
    }

send_rep:
    if (slow) net_lock();
    send_udp(src_mac, src_ip, OVLINK_PORT, src_port, &rep, (uint16_t)(16 + rep.data_len));
    if (slow) net_unlock();
    if (req->op == OP_RELOAD) g_api->drv_request_reload("net");
}

// --- Ring-3 UDP-сокеты + ARP-кэш (сисколл 156) ---
#define OV_UDP_OPEN   1
#define OV_UDP_CLOSE  2
#define OV_UDP_SEND   3
#define OV_UDP_RECV   4
#define OV_UDP_MY_IP  5
#define OV_UDP_PORT   6

typedef struct {
    uint32_t ip;
    uint16_t port;
    uint16_t len;
    uint8_t  data[1472];
} __attribute__((packed)) ov_udp_pkt_t;

#define UDP_MAX_SOCKS 8
#define UDP_RING_LEN  16

typedef struct {
    int               used;
    uint16_t          port;
    volatile uint32_t head;
    volatile uint32_t tail;
} udp_sock_t;

typedef struct {
    uint32_t ip;
    uint8_t  mac[6];
    uint8_t  valid;
} arp_ent_t;

static udp_sock_t s_udp_socks[UDP_MAX_SOCKS];
static uint64_t   udp_ring_phys  = 0;
static uint32_t   udp_ring_pages = 0;
static arp_ent_t  s_arp_cache[16];
static int        s_arp_next = 0;
static uint16_t   s_ephemeral_seq = 41000;

static void net_poll(void);

static ov_udp_pkt_t* udp_ring_slot(int s, uint32_t idx) {
    if (!udp_ring_phys) return 0;
    ov_udp_pkt_t* base = (ov_udp_pkt_t*)(DMAP_BASE + udp_ring_phys);
    return &base[(uint32_t)s * UDP_RING_LEN + (idx & (UDP_RING_LEN - 1))];
}

static void arp_learn(uint32_t ip, const uint8_t* mac) {
    if (!ip || ip == 0xFFFFFFFFU) return;
    for (int i = 0; i < 16; i++) {
        if (s_arp_cache[i].valid && s_arp_cache[i].ip == ip) {
            k_memcpy(s_arp_cache[i].mac, mac, 6);
            return;
        }
    }
    int idx = s_arp_next++ & 15;
    s_arp_cache[idx].ip = ip;
    k_memcpy(s_arp_cache[idx].mac, mac, 6);
    s_arp_cache[idx].valid = 1;
}

static int arp_lookup(uint32_t ip, uint8_t* out_mac) {
    for (int i = 0; i < 16; i++) {
        if (s_arp_cache[i].valid && s_arp_cache[i].ip == ip) {
            k_memcpy(out_mac, s_arp_cache[i].mac, 6);
            return 1;
        }
    }
    return 0;
}

static void send_arp_request(uint32_t target_ip) {
    uint8_t pkt[sizeof(eth_hdr_t) + sizeof(arp_pkt_t)];
    eth_hdr_t* eth = (eth_hdr_t*)pkt;
    arp_pkt_t* arp = (arp_pkt_t*)(pkt + sizeof(eth_hdr_t));
    k_memset(eth->dest_mac, 0xFF, 6);
    k_memcpy(eth->src_mac, rtl_mac, 6);
    eth->ethertype = htons(0x0806);
    arp->hw_type = htons(1); arp->proto_type = htons(0x0800);
    arp->hw_len = 6; arp->proto_len = 4; arp->opcode = htons(1);
    k_memcpy(arp->src_mac, rtl_mac, 6);
    arp->src_ip = htonl(my_ip);
    k_memset(arp->dst_mac, 0, 6);
    arp->dst_ip = htonl(target_ip);
    net_send(pkt, sizeof(pkt));
}

// --- Ring-3 TCP Client (RFC 793: SYN/ACK/PSH/FIN + 64KB RX ring per socket) ---
#define OV_TCP_CONNECT 10
#define OV_TCP_SEND    11
#define OV_TCP_RECV    12
#define OV_TCP_CLOSE   13
#define OV_TCP_POLL    14

#define TCP_MAX_SOCKS  4
#define TCP_RX_SIZE    65536
#define TCP_RX_MASK    (TCP_RX_SIZE - 1)
#define TCP_MSS        1360

#define TCP_FIN 0x01
#define TCP_SYN 0x02
#define TCP_RST 0x04
#define TCP_PSH 0x08
#define TCP_ACK 0x10

#define TCPS_CLOSED      0
#define TCPS_SYN_SENT    1
#define TCPS_ESTABLISHED 2
#define TCPS_CLOSE_WAIT  3

typedef struct {
    uint16_t src_port;
    uint16_t dst_port;
    uint32_t seq;
    uint32_t ack;
    uint8_t  off_res;
    uint8_t  flags;
    uint16_t window;
    uint16_t checksum;
    uint16_t urg_ptr;
} __attribute__((packed)) tcp_hdr_t;

typedef struct {
    volatile int      state;
    uint32_t          remote_ip;
    uint16_t          remote_port;
    uint16_t          local_port;
    uint8_t           remote_mac[6];
    uint32_t          snd_nxt;
    volatile uint32_t snd_una;
    uint32_t          rcv_nxt;
    volatile uint32_t rx_head;
    volatile uint32_t rx_tail;
    uint64_t          rx_phys;
    uint32_t          rx_pages;
    uint8_t           ack_pending;
} tcp_sock_t;

static tcp_sock_t s_tcp_socks[TCP_MAX_SOCKS];
static uint16_t   s_tcp_port_seq = 50000;
static uint32_t   s_tcp_isn_seq  = 0x13572468U;

static uint16_t tcp_checksum(uint32_t src_ip_be, uint32_t dst_ip_be, const uint8_t* seg, size_t len) {
    uint32_t sum = 0;
    sum += (src_ip_be & 0xFFFFU) + ((src_ip_be >> 16) & 0xFFFFU);
    sum += (dst_ip_be & 0xFFFFU) + ((dst_ip_be >> 16) & 0xFFFFU);
    sum += htons(6);
    sum += htons((uint16_t)len);
    const uint16_t* p = (const uint16_t*)seg;
    size_t n = len;
    while (n > 1) { sum += *p++; n -= 2; }
    if (n == 1) sum += *(const uint8_t*)p;
    while (sum >> 16) sum = (sum & 0xFFFFU) + (sum >> 16);
    return (uint16_t)(~sum);
}

// Вызывается только под s_net_lock
static void tcp_send_seg(tcp_sock_t* ts, uint8_t flags, const uint8_t* data, size_t dlen, uint32_t seq_override) {
    static uint8_t tx[1536];
    size_t tcp_len = sizeof(tcp_hdr_t) + dlen;
    size_t ip_len  = sizeof(ipv4_hdr_t) + tcp_len;
    size_t tot_len = sizeof(eth_hdr_t) + ip_len;
    if (tot_len > sizeof(tx)) return;

    eth_hdr_t*  eth = (eth_hdr_t*)tx;
    ipv4_hdr_t* ip  = (ipv4_hdr_t*)(tx + sizeof(eth_hdr_t));
    tcp_hdr_t*  tcp = (tcp_hdr_t*)(tx + sizeof(eth_hdr_t) + sizeof(ipv4_hdr_t));
    uint8_t*    pl  = tx + sizeof(eth_hdr_t) + sizeof(ipv4_hdr_t) + sizeof(tcp_hdr_t);

    k_memcpy(eth->dest_mac, ts->remote_mac, 6);
    k_memcpy(eth->src_mac, rtl_mac, 6);
    eth->ethertype = htons(0x0800);

    ip->ver_ihl = 0x45; ip->tos = 0;
    ip->total_length = htons((uint16_t)ip_len);
    ip->id = htons(ip_id_seq++);
    ip->frag_off = htons(0x4000);
    ip->ttl = 64; ip->protocol = 6; ip->checksum = 0;
    ip->src_ip = htonl(my_ip);
    ip->dst_ip = htonl(ts->remote_ip);
    ip->checksum = net_checksum(ip, sizeof(ipv4_hdr_t));

    uint32_t used = ts->rx_head - ts->rx_tail;
    uint32_t win  = (used < TCP_RX_SIZE) ? (TCP_RX_SIZE - used) : 0;
    if (win > 65535U) win = 65535U;

    tcp->src_port = htons(ts->local_port);
    tcp->dst_port = htons(ts->remote_port);
    tcp->seq      = htonl(seq_override);
    tcp->ack      = htonl((flags & TCP_ACK) ? ts->rcv_nxt : 0);
    tcp->off_res  = 0x50;
    tcp->flags    = flags;
    tcp->window   = htons((uint16_t)win);
    tcp->checksum = 0;
    tcp->urg_ptr  = 0;
    if (dlen > 0 && data) k_memcpy(pl, data, dlen);
    tcp->checksum = tcp_checksum(ip->src_ip, ip->dst_ip, (const uint8_t*)tcp, tcp_len);

    net_send(tx, tot_len);
}

// Вызывается только под s_net_lock из net_poll()
static void tcp_handle_rx(uint32_t src_ip, const uint8_t* seg, size_t len) {
    if (len < sizeof(tcp_hdr_t)) return;
    const tcp_hdr_t* tcp = (const tcp_hdr_t*)seg;
    uint16_t sport = ntohs(tcp->src_port);
    uint16_t dport = ntohs(tcp->dst_port);
    uint8_t  hdr_len = (uint8_t)((tcp->off_res >> 4) * 4);
    if (hdr_len < 20 || hdr_len > len) return;
    const uint8_t* payload = seg + hdr_len;
    size_t plen = len - hdr_len;
    uint32_t seq = ntohl(tcp->seq);
    uint32_t ack = ntohl(tcp->ack);
    uint8_t  fl  = tcp->flags;

    for (int i = 0; i < TCP_MAX_SOCKS; i++) {
        tcp_sock_t* ts = &s_tcp_socks[i];
        if (ts->state == TCPS_CLOSED) continue;
        if (ts->remote_ip != src_ip || ts->remote_port != sport || ts->local_port != dport) continue;

        if (fl & TCP_RST) {
            ts->state = TCPS_CLOSED;
            return;
        }
        if (ts->state == TCPS_SYN_SENT) {
            if ((fl & (TCP_SYN | TCP_ACK)) == (TCP_SYN | TCP_ACK) && ack == ts->snd_nxt) {
                ts->snd_una = ack;
                ts->rcv_nxt = seq + 1;
                ts->state   = TCPS_ESTABLISHED;
                tcp_send_seg(ts, TCP_ACK, 0, 0, ts->snd_nxt);
            }
            return;
        }
        if (ts->state == TCPS_ESTABLISHED || ts->state == TCPS_CLOSE_WAIT) {
            if (fl & TCP_ACK) {
                if ((int32_t)(ack - ts->snd_una) > 0 && (int32_t)(ts->snd_nxt - ack) >= 0) {
                    ts->snd_una = ack;
                }
            }
            int need_ack = 0;
            if (plen > 0) {
                if (seq == ts->rcv_nxt && ts->rx_phys) {
                    uint32_t space = TCP_RX_SIZE - (ts->rx_head - ts->rx_tail);
                    size_t take = (plen <= space) ? plen : space;
                    if (take > 0) {
                        uint8_t* rbuf = (uint8_t*)(DMAP_BASE + ts->rx_phys);
                        uint32_t pos = ts->rx_head & TCP_RX_MASK;
                        size_t first = TCP_RX_SIZE - pos;
                        if (first > take) first = take;
                        k_memcpy(rbuf + pos, payload, first);
                        if (take > first) k_memcpy(rbuf, payload + first, take - first);
                        ts->rx_head += (uint32_t)take;
                        ts->rcv_nxt += (uint32_t)take;
                    }
                    ts->ack_pending = 1;
                } else if ((int32_t)(seq - ts->rcv_nxt) < 0) {
                    int32_t skip = (int32_t)(ts->rcv_nxt - seq);
                    if (skip > 0 && (size_t)skip < plen && ts->rx_phys) {
                        size_t rem = plen - (size_t)skip;
                        uint32_t space = TCP_RX_SIZE - (ts->rx_head - ts->rx_tail);
                        size_t take = (rem <= space) ? rem : space;
                        if (take > 0) {
                            uint8_t* rbuf = (uint8_t*)(DMAP_BASE + ts->rx_phys);
                            uint32_t pos = ts->rx_head & TCP_RX_MASK;
                            size_t first = TCP_RX_SIZE - pos;
                            if (first > take) first = take;
                            k_memcpy(rbuf + pos, payload + skip, first);
                            if (take > first) k_memcpy(rbuf, payload + skip + first, take - first);
                            ts->rx_head += (uint32_t)take;
                            ts->rcv_nxt += (uint32_t)take;
                        }
                    }
                    need_ack = 1;
                } else {
                    need_ack = 1;
                }
            }
            if ((fl & TCP_FIN) && seq + (uint32_t)plen == ts->rcv_nxt) {
                ts->rcv_nxt++;
                ts->state = TCPS_CLOSE_WAIT;
                need_ack = 1;
            }
            if (need_ack) {
                ts->ack_pending = 0;
                tcp_send_seg(ts, TCP_ACK, 0, 0, ts->snd_nxt);
            }
        }
        return;
    }
}

static int arp_resolve_sync(uint32_t next_hop, uint8_t* out_mac, int wait_iters, uint32_t step_ms) {
    net_lock();
    int found = arp_lookup(next_hop, out_mac);
    if (!found) send_arp_request(next_hop);
    net_unlock();
    if (found) return 1;

    for (int w = 0; w < wait_iters; w++) {
        g_api->sleep_ms(step_ms);
        net_poll();
        net_lock();
        found = arp_lookup(next_hop, out_mac);
        net_unlock();
        if (found) return 1;
    }
    return 0;
}

static int64_t net_udp_ioctl(uint64_t op, uint64_t arg1, uint64_t arg2) {
    if (!rtl_ok) return -1;
    if (op == OV_UDP_MY_IP) return (int64_t)my_ip;

    if (op == OV_UDP_OPEN) {
        net_lock();
        if (!udp_ring_phys) {
            uint32_t bytes = UDP_MAX_SOCKS * UDP_RING_LEN * (uint32_t)sizeof(ov_udp_pkt_t);
            uint32_t pages = (bytes + 4095U) / 4096U;
            uint64_t phys  = (uint64_t)g_api->pmm_alloc_pages(pages);
            if (!phys) { net_unlock(); return -1; }
            udp_ring_phys = phys; udp_ring_pages = pages;
            k_memset((void*)(DMAP_BASE + phys), 0, (size_t)pages * 4096U);
        }
        uint16_t port = (uint16_t)arg1;
        if (port != 0) {
            for (int i = 0; i < UDP_MAX_SOCKS; i++) {
                if (s_udp_socks[i].used && s_udp_socks[i].port == port) {
                    s_udp_socks[i].head = 0; s_udp_socks[i].tail = 0;
                    net_unlock();
                    return i;
                }
            }
        }
        for (int i = 0; i < UDP_MAX_SOCKS; i++) {
            if (!s_udp_socks[i].used) {
                if (port == 0) {
                    port = s_ephemeral_seq++;
                    if (s_ephemeral_seq > 60000) s_ephemeral_seq = 41000;
                }
                s_udp_socks[i].used = 1;
                s_udp_socks[i].port = port;
                s_udp_socks[i].head = 0;
                s_udp_socks[i].tail = 0;
                net_unlock();
                return i;
            }
        }
        net_unlock();
        return -1;
    }
    if (op == OV_UDP_CLOSE) {
        int s = (int)arg1;
        if (s < 0 || s >= UDP_MAX_SOCKS) return -1;
        net_lock();
        s_udp_socks[s].used = 0;
        s_udp_socks[s].port = 0;
        net_unlock();
        return 0;
    }
    if (op == OV_UDP_PORT) {
        int s = (int)arg1;
        if (s < 0 || s >= UDP_MAX_SOCKS) return 0;
        net_lock();
        int64_t p = s_udp_socks[s].used ? (int64_t)s_udp_socks[s].port : 0;
        net_unlock();
        return p;
    }
    if (op == OV_UDP_SEND) {
        int s = (int)arg1;
        const ov_udp_pkt_t* pkt = (const ov_udp_pkt_t*)arg2;
        if (s < 0 || s >= UDP_MAX_SOCKS || !pkt) return -1;
        if (pkt->len == 0 || pkt->len > 1472) return -1;

        uint8_t dst_mac[6];
        if (pkt->ip == 0xFFFFFFFFU || (pkt->ip & 0xFFU) == 0xFFU) {
            k_memset(dst_mac, 0xFF, 6);
        } else {
            uint32_t next_hop = ((pkt->ip ^ my_ip) & 0xFFFFFF00U) ? gateway_ip : pkt->ip;
            if (!arp_resolve_sync(next_hop, dst_mac, 40, 3)) return -1;
        }
        net_lock();
        if (!s_udp_socks[s].used) { net_unlock(); return -1; }
        send_udp(dst_mac, pkt->ip, s_udp_socks[s].port, pkt->port, pkt->data, pkt->len);
        net_unlock();
        return (int64_t)pkt->len;
    }
    if (op == OV_UDP_RECV) {
        int s = (int)arg1;
        ov_udp_pkt_t* out = (ov_udp_pkt_t*)arg2;
        if (s < 0 || s >= UDP_MAX_SOCKS || !out) return -1;
        net_poll();
        net_lock();
        if (!s_udp_socks[s].used) { net_unlock(); return -1; }
        if (s_udp_socks[s].tail == s_udp_socks[s].head) { net_unlock(); return 0; }
        ov_udp_pkt_t* slot = udp_ring_slot(s, s_udp_socks[s].tail);
        if (!slot) { net_unlock(); return -1; }
        out->ip   = slot->ip;
        out->port = slot->port;
        out->len  = slot->len;
        if (slot->len > 0 && slot->len <= 1472) k_memcpy(out->data, slot->data, slot->len);
        s_udp_socks[s].tail++;
        net_unlock();
        return (int64_t)out->len;
    }

    // --- TCP Client ops (10..13) ---
    if (op == OV_TCP_CONNECT) {
        uint32_t rip   = (uint32_t)((arg1 >> 16) & 0xFFFFFFFFULL);
        uint16_t rport = (uint16_t)(arg1 & 0xFFFFULL);
        if (!rip || !rport) return -1;

        uint8_t dst_mac[6];
        uint32_t next_hop = ((rip ^ my_ip) & 0xFFFFFF00U) ? gateway_ip : rip;
        if (!arp_resolve_sync(next_hop, dst_mac, 60, 5)) return -2;

        net_lock();
        int idx = -1;
        for (int i = 0; i < TCP_MAX_SOCKS; i++) {
            if (s_tcp_socks[i].state == TCPS_CLOSED) { idx = i; break; }
        }
        if (idx < 0) { net_unlock(); return -3; }
        tcp_sock_t* ts = &s_tcp_socks[idx];
        if (!ts->rx_phys) {
            uint32_t pages = TCP_RX_SIZE / 4096U;
            uint64_t phys  = (uint64_t)g_api->pmm_alloc_pages(pages);
            if (!phys) { net_unlock(); return -4; }
            ts->rx_phys = phys;
            ts->rx_pages = pages;
        }
        ts->remote_ip   = rip;
        ts->remote_port = rport;
        ts->local_port  = s_tcp_port_seq++;
        if (s_tcp_port_seq > 62000) s_tcp_port_seq = 50000;
        k_memcpy(ts->remote_mac, dst_mac, 6);
        s_tcp_isn_seq  += 0x10101U;
        ts->snd_una     = s_tcp_isn_seq;
        ts->snd_nxt     = s_tcp_isn_seq + 1;
        ts->rcv_nxt     = 0;
        ts->rx_head     = 0;
        ts->rx_tail     = 0;
        ts->state       = TCPS_SYN_SENT;
        uint32_t syn_seq = ts->snd_una;
        net_unlock();

        for (int attempt = 0; attempt < 10; attempt++) {
            net_lock();
            if (ts->state == TCPS_SYN_SENT) tcp_send_seg(ts, TCP_SYN, 0, 0, syn_seq);
            net_unlock();
            for (int w = 0; w < 60; w++) {
                g_api->sleep_ms(5);
                net_poll();
                if (ts->state == TCPS_ESTABLISHED) return idx;
                if (ts->state == TCPS_CLOSED) return -5;
            }
        }
        net_lock();
        ts->state = TCPS_CLOSED;
        net_unlock();
        return -6;
    }
    if (op == OV_TCP_SEND) {
        int idx = (int)(arg1 >> 32);
        uint32_t len = (uint32_t)(arg1 & 0xFFFFFFFFULL);
        const uint8_t* buf = (const uint8_t*)arg2;
        if (idx < 0 || idx >= TCP_MAX_SOCKS || !buf) return -1;
        tcp_sock_t* ts = &s_tcp_socks[idx];
        if (ts->state != TCPS_ESTABLISHED) return -1;

        // Конвейерная отправка окном до 16*MSS (~21.7 КБ) без паузы 4 мс на каждый сегмент!
        const uint32_t max_burst = 16U * TCP_MSS;
        uint32_t sent = 0;
        while (sent < len) {
            uint32_t burst = len - sent;
            if (burst > max_burst) burst = max_burst;

            net_lock();
            if (ts->state != TCPS_ESTABLISHED) { net_unlock(); return -1; }
            uint32_t seq0    = ts->snd_nxt;
            uint32_t seq_end = seq0 + burst;
            ts->snd_nxt = seq_end;
            net_unlock();

            int acked = 0;
            for (int retry = 0; retry < 8 && !acked; retry++) {
                // Отправляем только ещё неподтверждённый хвост окна [cur_una, seq_end)
                uint32_t cur_una = ts->snd_una;
                uint32_t off = ((int32_t)(cur_una - seq0) > 0) ? (cur_una - seq0) : 0;
                if (off >= burst) { acked = 1; break; }

                net_lock();
                if (ts->state != TCPS_ESTABLISHED) { net_unlock(); return -1; }
                for (uint32_t p = off; p < burst; p += TCP_MSS) {
                    uint32_t seg_len = burst - p;
                    if (seg_len > TCP_MSS) seg_len = TCP_MSS;
                    uint8_t flags = TCP_ACK | ((p + seg_len >= burst) ? TCP_PSH : 0);
                    tcp_send_seg(ts, flags, buf + sent + p, seg_len, seq0 + p);
                }
                net_unlock();

                for (int w = 0; w < 200; w++) {
                    net_poll();
                    if ((int32_t)(ts->snd_una - seq_end) >= 0) { acked = 1; break; }
                    if (ts->state == TCPS_CLOSED) return -1;
                    g_api->sleep_ms(1);
                }
            }
            if (!acked) return -1;
            sent += burst;
        }
        return (int64_t)sent;
    }
    if (op == OV_TCP_RECV) {
        int idx = (int)(arg1 >> 32);
        uint32_t max_len = (uint32_t)(arg1 & 0xFFFFFFFFULL);
        uint8_t* out = (uint8_t*)arg2;
        if (idx < 0 || idx >= TCP_MAX_SOCKS || !out || max_len == 0) return -1;
        tcp_sock_t* ts = &s_tcp_socks[idx];

        net_poll();

        net_lock();
        uint32_t avail = ts->rx_head - ts->rx_tail;
        if (avail == 0) {
            int st = ts->state;
            net_unlock();
            if (st == TCPS_CLOSED || st == TCPS_CLOSE_WAIT) return -1;
            return 0;
        }
        uint32_t take = (avail < max_len) ? avail : max_len;
        const uint8_t* rbuf = (const uint8_t*)(DMAP_BASE + ts->rx_phys);
        uint32_t pos = ts->rx_tail & TCP_RX_MASK;
        uint32_t first = TCP_RX_SIZE - pos;
        if (first > take) first = take;
        k_memcpy(out, rbuf + pos, first);
        if (take > first) k_memcpy(out + first, rbuf, take - first);
        ts->rx_tail += take;
        // A sender stalled at a closed receive window needs a window update
        // even when no further data packets arrive.
        if (ts->state == TCPS_ESTABLISHED && TCP_RX_SIZE - avail < TCP_MSS &&
            (TCP_RX_SIZE - avail + take >= TCP_MSS || avail == TCP_RX_SIZE))
            tcp_send_seg(ts, TCP_ACK, 0, 0, ts->snd_nxt);
        net_unlock();
        return (int64_t)take;
    }
    if (op == OV_TCP_POLL) {
        int idx = (int)arg1;
        if (idx < 0 || idx >= TCP_MAX_SOCKS) return 0;
        tcp_sock_t* ts = &s_tcp_socks[idx];
        net_poll();
        net_lock();
        uint32_t avail = ts->rx_head - ts->rx_tail;
        int st = ts->state;
        net_unlock();
        int mask = 0;
        if (avail > 0 || st == TCPS_CLOSED || st == TCPS_CLOSE_WAIT) mask |= 1; // POLLIN
        if (st == TCPS_ESTABLISHED) mask |= 4;                                  // POLLOUT
        return mask;
    }
    if (op == OV_TCP_CLOSE) {
        int idx = (int)arg1;
        if (idx < 0 || idx >= TCP_MAX_SOCKS) return -1;
        tcp_sock_t* ts = &s_tcp_socks[idx];
        net_lock();
        if (ts->state == TCPS_ESTABLISHED || ts->state == TCPS_CLOSE_WAIT) {
            tcp_send_seg(ts, TCP_FIN | TCP_ACK, 0, 0, ts->snd_nxt);
            ts->snd_nxt++;
        }
        ts->state = TCPS_CLOSED;
        net_unlock();
        return 0;
    }
    return -1;
}

// --- Фоновый поллер драйвера (вызывается из drv_poll_thread каждые 2 мс и из ioctl) ---
// Single-flight mailbox. The receive path also runs inside client
// syscalls. Only the driver service thread may execute blocking RPCs.
static struct {
    uint8_t mac[6];
    uint32_t ip;
    uint16_t port;
    ovlink_pkt_t pkt;
    int state; // 0 empty, 1 queued, 2 running
} control;

static void service_poll(void) {
    net_poll();
    int queued = 1;
    if (!__atomic_compare_exchange_n(&control.state, &queued, 2, 0,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;
    handle_ovlink(control.mac, control.ip, control.port, &control.pkt);
    __atomic_store_n(&control.state, 0, __ATOMIC_RELEASE);
}

static void net_poll(void) {
    if (!rtl_ok || !net_trylock()) return;

    static uint8_t rx[1536];
    for (int burst = 0; burst < NUM_DESC; burst++) {
        int len = net_recv(rx, sizeof(rx));
        if (len < (int)sizeof(eth_hdr_t)) break;

        eth_hdr_t* eth = (eth_hdr_t*)rx;
        uint16_t et = ntohs(eth->ethertype);

        // 1. ARP Request & Reply
        if (et == 0x0806 && len >= (int)(sizeof(eth_hdr_t) + sizeof(arp_pkt_t))) {
            arp_pkt_t* arp = (arp_pkt_t*)(rx + sizeof(eth_hdr_t));
            arp_learn(ntohl(arp->src_ip), arp->src_mac);
            if (ntohs(arp->opcode) == 1 && ntohl(arp->dst_ip) == my_ip) {
                send_arp_reply(arp->src_mac, ntohl(arp->src_ip));
            }
            continue;
        }

        if (et != 0x0800 || len < (int)(sizeof(eth_hdr_t) + sizeof(ipv4_hdr_t))) continue;
        ipv4_hdr_t* ip = (ipv4_hdr_t*)(rx + sizeof(eth_hdr_t));
        uint32_t src_ip = ntohl(ip->src_ip);
        uint32_t dst_ip = ntohl(ip->dst_ip);
        arp_learn(src_ip, eth->src_mac);
        if (dst_ip != my_ip && dst_ip != 0xFFFFFFFFU && (dst_ip & 0xFFU) != 0xFFU) continue;
        uint16_t ip_tot = ntohs(ip->total_length);
        uint16_t ihl = (uint16_t)((ip->ver_ihl & 0x0F) * 4);
        if (ihl < 20 || ip_tot < ihl) continue;

        // 2. ICMP Ping (Echo Request -> Reply)
        if (ip->protocol == 1 && (int)(sizeof(eth_hdr_t) + ip_tot) <= len) {
            icmp_hdr_t* icmp = (icmp_hdr_t*)(rx + sizeof(eth_hdr_t) + ihl);
            if (icmp->type == 8) {
                uint8_t smac[6];
                k_memcpy(smac, eth->src_mac, 6);
                k_memcpy(eth->dest_mac, smac, 6);
                k_memcpy(eth->src_mac, rtl_mac, 6);
                ip->dst_ip = ip->src_ip;
                ip->src_ip = htonl(my_ip);
                ip->ttl    = 64;
                ip->checksum = 0;
                ip->checksum = net_checksum(ip, ihl);

                icmp->type = 0;
                icmp->checksum = 0;
                icmp->checksum = net_checksum(icmp, (size_t)(ip_tot - ihl));
                net_send(rx, (size_t)(sizeof(eth_hdr_t) + ip_tot));
            }
        }
        // 2.5. TCP (protocol 6)
        else if (ip->protocol == 6 && ip_tot >= ihl + sizeof(tcp_hdr_t) && (int)(sizeof(eth_hdr_t) + ip_tot) <= len) {
            tcp_handle_rx(src_ip, rx + sizeof(eth_hdr_t) + ihl, (size_t)(ip_tot - ihl));
        }
        // 3. UDP:9090 -> ovlink, остальные -> Ring-3 UDP-сокеты
        else if (ip->protocol == 17 && ip_tot >= ihl + sizeof(udp_hdr_t)) {
            udp_hdr_t* udp = (udp_hdr_t*)(rx + sizeof(eth_hdr_t) + ihl);
            uint16_t dport = ntohs(udp->dst_port);
            uint16_t sport = ntohs(udp->src_port);
            uint16_t ulen  = ntohs(udp->length);
            uint16_t plen  = (ulen > sizeof(udp_hdr_t)) ? (uint16_t)(ulen - sizeof(udp_hdr_t)) : 0;
            uint16_t max_p = (uint16_t)(ip_tot - ihl - sizeof(udp_hdr_t));
            if (plen > max_p) plen = max_p;
            const uint8_t* payload = (const uint8_t*)udp + sizeof(udp_hdr_t);

            if (dport == OVLINK_PORT && plen >= 16) {
                const ovlink_pkt_t* req = (const ovlink_pkt_t*)payload;
                if (req->magic[0]=='O' && req->magic[1]=='V' && req->magic[2]=='L' && req->magic[3]=='K') {
                    if (req->data_len > sizeof(req->data) || req->data_len > plen - 16U)
                        continue;
                    if (req->op >= OP_LS && req->op <= OP_RELOAD) {
                        if (__atomic_load_n(&control.state, __ATOMIC_ACQUIRE)) continue;
                        k_memcpy(control.mac, eth->src_mac, 6);
                        control.ip = src_ip;
                        control.port = sport;
                        k_memcpy(&control.pkt, req, 16 + req->data_len);
                        __atomic_store_n(&control.state, 1, __ATOMIC_RELEASE);
                    } else {
                        handle_ovlink(eth->src_mac, src_ip, sport, req);
                    }
                }
            } else if (plen > 0 && plen <= 1472 && udp_ring_phys) {
                for (int s = 0; s < UDP_MAX_SOCKS; s++) {
                    if (s_udp_socks[s].used && s_udp_socks[s].port == dport) {
                        if (s_udp_socks[s].head - s_udp_socks[s].tail < UDP_RING_LEN) {
                            ov_udp_pkt_t* slot = udp_ring_slot(s, s_udp_socks[s].head);
                            if (slot) {
                                slot->ip   = src_ip;
                                slot->port = sport;
                                slot->len  = plen;
                                k_memcpy(slot->data, payload, plen);
                                s_udp_socks[s].head++;
                            }
                        }
                        break;
                    }
                }
            }
        }
    }

    // Отложенные ACK — один общий ACK на весь burst принятых TCP-пакетов!
    for (int i = 0; i < TCP_MAX_SOCKS; i++) {
        if (s_tcp_socks[i].ack_pending && s_tcp_socks[i].state != TCPS_CLOSED) {
            s_tcp_socks[i].ack_pending = 0;
            tcp_send_seg(&s_tcp_socks[i], TCP_ACK, 0, 0, s_tcp_socks[i].snd_nxt);
        }
    }

    net_unlock();
}

static void net_stop(void) {
    if (g_api && g_api->drv_register_udp) g_api->drv_register_udp(0);
    net_lock();
    if (rtl_ok && rtl_io_base) {
        g_api->outb((uint16_t)(rtl_io_base + 0x37), 0x00);
        rtl_ok = 0;
    }
    free_pages_buf(&up_phys, &up_pages);
    free_pages_buf(&rd_phys, &rd_pages);
    free_pages_buf(&udp_ring_phys, &udp_ring_pages);
    for (int i = 0; i < TCP_MAX_SOCKS; i++) {
        free_pages_buf(&s_tcp_socks[i].rx_phys, &s_tcp_socks[i].rx_pages);
        s_tcp_socks[i].state = TCPS_CLOSED;
    }
    net_unlock();
    if (g_api && g_api->drv_set_net_status) {
        g_api->drv_set_net_status(0, 0, 0, 0);
    }
}

static int net_status(char* out, int max) {
    int p = 0;
    k_append(out, max, &p, rtl_ok ? "UP IP=" : "DOWN IP=");
    k_append_ip(out, max, &p, my_ip);
    k_append(out, max, &p, " UDP:9090+Ring3 rx=");
    k_append_u32(out, max, &p, rx_count);
    k_append(out, max, &p, " tx=");
    k_append_u32(out, max, &p, tx_count);
    return p;
}

int driver_entry(const devos_api_t* api, const char* args) {
    (void)args;
    g_api = api;
    s_net_lock = 0;
    k_memset(s_udp_socks, 0, sizeof(s_udp_socks));
    k_memset(s_tcp_socks, 0, sizeof(s_tcp_socks));
    k_memset(s_arp_cache, 0, sizeof(s_arp_cache));
    if (!rtl_init()) return -1;
    if (rtl_cplus) { my_ip = 0x0A00020F; gateway_ip = 0x0A000202; }
    run_dhcp();
    g_api->drv_set_net_status(2, my_ip, gateway_ip, rtl_mac);
    if (g_api->drv_register_udp) g_api->drv_register_udp(net_udp_ioctl);
    g_api->drv_register_hooks("net", service_poll, net_stop, net_status);
    return 0;
}
