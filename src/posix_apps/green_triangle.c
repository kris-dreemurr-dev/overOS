// green_triangle.c — интерактивный нативный Linux x86_64 Wayland ELF (PIE).
// Открывает окно 480x360 и рисует зелёный треугольник через чистый бинарный
// протокол Wayland (wl_compositor, wl_shm, xdg_wm_base, wl_seat: wl_pointer +
// wl_keyboard). Один и тот же бинарник запускается на CachyOS и на overOS!
//
// Управление:
//   Space / R / G / B — сменить цвет треугольника
//   ЛКМ в окне        — перенести вершину треугольника в точку клика
//   Esc / [X]         — выход

#include <stdint.h>
#include <stddef.h>

static inline int64_t sc1(uint64_t n, uint64_t a1) {
    int64_t r;
    __asm__ volatile("syscall" : "=a"(r) : "a"(n), "D"(a1) : "rcx", "r11", "memory");
    return r;
}
static inline int64_t sc2(uint64_t n, uint64_t a1, uint64_t a2) {
    int64_t r;
    __asm__ volatile("syscall" : "=a"(r) : "a"(n), "D"(a1), "S"(a2) : "rcx", "r11", "memory");
    return r;
}
static inline int64_t sc3(uint64_t n, uint64_t a1, uint64_t a2, uint64_t a3) {
    int64_t r;
    __asm__ volatile("syscall" : "=a"(r) : "a"(n), "D"(a1), "S"(a2), "d"(a3) : "rcx", "r11", "memory");
    return r;
}
static inline int64_t sc6(uint64_t n, uint64_t a1, uint64_t a2, uint64_t a3,
                          uint64_t a4, uint64_t a5, uint64_t a6) {
    int64_t r;
    register uint64_t r10 __asm__("r10") = a4;
    register uint64_t r8  __asm__("r8")  = a5;
    register uint64_t r9  __asm__("r9")  = a6;
    __asm__ volatile("syscall"
                     : "=a"(r)
                     : "a"(n), "D"(a1), "S"(a2), "d"(a3), "r"(r10), "r"(r8), "r"(r9)
                     : "rcx", "r11", "memory");
    return r;
}

#define SYS_WRITE        1
#define SYS_CLOSE        3
#define SYS_POLL         7
#define SYS_MMAP         9
#define SYS_SOCKET       41
#define SYS_CONNECT      42
#define SYS_SENDMSG      46
#define SYS_RECVMSG      47
#define SYS_FTRUNCATE    77
#define SYS_EXIT_GROUP   231
#define SYS_MEMFD_CREATE 319

#define WIN_W 480
#define WIN_H 360

struct iovec   { void* iov_base; uint64_t iov_len; };
struct msghdr  {
    void* msg_name; uint32_t msg_namelen; uint32_t _p0;
    struct iovec* msg_iov; uint64_t msg_iovlen;
    void* msg_control; uint64_t msg_controllen;
    int32_t msg_flags; int32_t _p1;
};
struct cmsghdr { uint64_t cmsg_len; int32_t cmsg_level; int32_t cmsg_type; };
struct pollfd  { int32_t fd; int16_t events; int16_t revents; };
struct sockaddr_un { uint16_t sun_family; char sun_path[108]; };

static size_t slen(const char* s) { size_t n = 0; while (s[n]) n++; return n; }
static int streq(const char* a, const char* b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}
static void log_str(const char* s) { sc3(SYS_WRITE, 2, (uint64_t)s, slen(s)); }

static const char* find_env(char** envp, const char* key) {
    size_t klen = slen(key);
    for (int i = 0; envp[i]; i++) {
        size_t j = 0;
        while (j < klen && envp[i][j] == key[j]) j++;
        if (j == klen && envp[i][j] == '=') return envp[i] + j + 1;
    }
    return 0;
}

static int      g_sock = -1;
static uint32_t g_next_id = 2;

static uint32_t g_registry_id = 0;
static uint32_t g_comp_name = 0, g_comp_ver = 0, g_comp_id = 0;
static uint32_t g_shm_name  = 0, g_shm_ver  = 0, g_shm_id  = 0;
static uint32_t g_xdg_name  = 0, g_xdg_ver  = 0, g_xdg_id  = 0;
static uint32_t g_seat_name = 0, g_seat_ver = 0, g_seat_id = 0;
static uint32_t g_ptr_id    = 0, g_kbd_id   = 0;
static uint32_t g_surf_id   = 0, g_xdg_surf_id = 0, g_toplevel_id = 0;
static uint32_t g_pool_id   = 0, g_buf_id   = 0, g_sync_id = 0;

static int      g_sync_done  = 0;
static int      g_configured = 0;
static int      g_closed     = 0;
static int      g_dirty      = 0;

// Интерактивное состояние треугольника
static int      g_color_mode = 0; // 0=green, 1=cyan, 2=amber, 3=red
static int      g_apex_x     = WIN_W / 2;
static int      g_apex_y     = 46;
static int      g_ptr_x      = WIN_W / 2;
static int      g_ptr_y      = 46;
static uint32_t* g_pixels    = 0;

static void wl_send(const void* data, size_t len, int pass_fd) {
    struct iovec iov = { (void*)data, len };
    struct msghdr m;
    for (size_t i = 0; i < sizeof(m); i++) ((uint8_t*)&m)[i] = 0;
    m.msg_iov = &iov;
    m.msg_iovlen = 1;

    uint8_t cbuf[32];
    if (pass_fd >= 0) {
        for (size_t i = 0; i < sizeof(cbuf); i++) cbuf[i] = 0;
        struct cmsghdr* cm = (struct cmsghdr*)cbuf;
        cm->cmsg_len   = sizeof(struct cmsghdr) + sizeof(int32_t);
        cm->cmsg_level = 1;
        cm->cmsg_type  = 1;
        *(int32_t*)(cbuf + sizeof(struct cmsghdr)) = pass_fd;
        m.msg_control    = cbuf;
        m.msg_controllen = 24;
    }
    sc3(SYS_SENDMSG, (uint64_t)g_sock, (uint64_t)&m, 0);
}

static void wl_bind(uint32_t name, const char* iface, uint32_t ver, uint32_t new_id) {
    uint32_t sl = (uint32_t)slen(iface) + 1;
    uint32_t sp = (sl + 3U) & ~3U;
    uint32_t total = 8 + 4 + 4 + sp + 4 + 4;
    uint8_t buf[128];
    for (size_t i = 0; i < total; i++) buf[i] = 0;
    uint32_t* w = (uint32_t*)buf;
    w[0] = g_registry_id;
    w[1] = (total << 16) | 0;
    w[2] = name;
    w[3] = sl;
    for (uint32_t i = 0; i < sl; i++) buf[16 + i] = (uint8_t)iface[i];
    *(uint32_t*)(buf + 16 + sp)     = ver;
    *(uint32_t*)(buf + 16 + sp + 4) = new_id;
    wl_send(buf, total, -1);
}

static void wl_set_title(uint32_t toplevel, const char* title) {
    uint32_t sl = (uint32_t)slen(title) + 1;
    uint32_t sp = (sl + 3U) & ~3U;
    uint32_t total = 8 + 4 + sp;
    uint8_t buf[128];
    for (size_t i = 0; i < total; i++) buf[i] = 0;
    uint32_t* w = (uint32_t*)buf;
    w[0] = toplevel;
    w[1] = (total << 16) | 2;
    w[2] = sl;
    for (uint32_t i = 0; i < sl; i++) buf[12 + i] = (uint8_t)title[i];
    wl_send(buf, total, -1);
}

static void wl_commit(uint32_t surf) {
    uint32_t msg[2] = { surf, (8U << 16) | 6U };
    wl_send(msg, sizeof(msg), -1);
}

static int64_t edge_fn(int x0, int y0, int x1, int y1, int x, int y) {
    return (int64_t)(x - x0) * (y1 - y0) - (int64_t)(y - y0) * (x1 - x0);
}

static void draw_triangle(uint32_t* px, int w, int h) {
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            uint32_t bg = 0xFF141923U;
            if (x < 2 || y < 2 || x >= w - 2 || y >= h - 2) bg = 0xFF233044U;
            px[y * w + x] = bg;
        }
    }

    int x0 = g_apex_x, y0 = g_apex_y;
    int x1 = 96,       y1 = h - 52;
    int x2 = w - 96,   y2 = h - 52;

    for (int y = 4; y < h - 4; y++) {
        for (int x = 4; x < w - 4; x++) {
            int64_t e0 = edge_fn(x0, y0, x1, y1, x, y);
            int64_t e1 = edge_fn(x1, y1, x2, y2, x, y);
            int64_t e2 = edge_fn(x2, y2, x0, y0, x, y);
            if ((e0 >= 0 && e1 >= 0 && e2 >= 0) || (e0 <= 0 && e1 <= 0 && e2 <= 0)) {
                uint32_t r = 36, g = 232, b = 86;
                if (g_color_mode == 1)      { r = 40;  g = 215; b = 245; } // cyan
                else if (g_color_mode == 2) { r = 245; g = 185; b = 40;  } // amber
                else if (g_color_mode == 3) { r = 240; g = 68;  b = 88;  } // red
                px[y * w + x] = 0xFF000000U | (r << 16) | (g << 8) | b;
            }
        }
    }
}

static void redraw_and_commit(void) {
    if (!g_pixels || !g_buf_id) return;
    draw_triangle(g_pixels, WIN_W, WIN_H);
    uint32_t m_att[5] = { g_surf_id, (20U << 16) | 1U, g_buf_id, 0, 0 };
    wl_send(m_att, sizeof(m_att), -1);
    uint32_t m_dmg[6] = { g_surf_id, (24U << 16) | 2U, 0, 0, WIN_W, WIN_H };
    wl_send(m_dmg, sizeof(m_dmg), -1);
    wl_commit(g_surf_id);
    g_dirty = 0;
}

static void wl_handle_event(uint32_t obj, uint16_t op, const uint8_t* pay, uint32_t len) {
    const uint32_t* w = (const uint32_t*)pay;
    if (obj == g_registry_id && op == 0 && len >= 12) {
        uint32_t name = w[0], sl = w[1], sp = (sl + 3U) & ~3U;
        if (8 + sp + 4 <= len) {
            const char* iface = (const char*)(pay + 8);
            uint32_t ver = *(const uint32_t*)(pay + 8 + sp);
            if (streq(iface, "wl_compositor")) { g_comp_name = name; g_comp_ver = ver < 4 ? ver : 4; }
            else if (streq(iface, "wl_shm"))   { g_shm_name  = name; g_shm_ver  = 1; }
            else if (streq(iface, "xdg_wm_base")) { g_xdg_name = name; g_xdg_ver = ver < 2 ? ver : 2; }
            else if (streq(iface, "wl_seat"))  { g_seat_name = name; g_seat_ver = ver < 5 ? ver : 5; }
        }
    } else if (obj == g_sync_id && op == 0) {
        g_sync_done = 1;
    } else if (obj == g_xdg_id && op == 0 && len >= 4) {
        uint32_t msg[3] = { g_xdg_id, (12U << 16) | 3U, w[0] };
        wl_send(msg, sizeof(msg), -1);
    } else if (obj == g_xdg_surf_id && op == 0 && len >= 4) {
        uint32_t msg[3] = { g_xdg_surf_id, (12U << 16) | 4U, w[0] };
        wl_send(msg, sizeof(msg), -1);
        g_configured = 1;
    } else if (obj == g_toplevel_id && op == 1) {
        g_closed = 1;
    } else if (obj == g_seat_id && op == 0 && len >= 4) { // wl_seat.capabilities
        uint32_t caps = w[0];
        if ((caps & 1) && !g_ptr_id) {
            g_ptr_id = g_next_id++;
            uint32_t m[3] = { g_seat_id, (12U << 16) | 0U, g_ptr_id };
            wl_send(m, sizeof(m), -1);
        }
        if ((caps & 2) && !g_kbd_id) {
            g_kbd_id = g_next_id++;
            uint32_t m[3] = { g_seat_id, (12U << 16) | 1U, g_kbd_id };
            wl_send(m, sizeof(m), -1);
        }
    } else if (obj == g_ptr_id) {
        if (op == 0 && len >= 16) { // enter(serial, surf, sx, sy)
            g_ptr_x = (int32_t)w[2] >> 8;
            g_ptr_y = (int32_t)w[3] >> 8;
        } else if (op == 2 && len >= 12) { // motion(time, sx, sy)
            g_ptr_x = (int32_t)w[1] >> 8;
            g_ptr_y = (int32_t)w[2] >> 8;
        } else if (op == 3 && len >= 16) { // button(serial, time, btn, state)
            if (w[2] == 272 && w[3] == 1) { // BTN_LEFT pressed
                g_apex_x = g_ptr_x;
                g_apex_y = g_ptr_y;
                g_dirty = 1;
            }
        }
    } else if (obj == g_kbd_id && op == 3 && len >= 16) { // wl_keyboard.key(serial, time, key, state)
        if (w[3] == 1) { // pressed
            uint32_t key = w[2];
            if (key == 1)       { g_closed = 1; }                       // ESC
            else if (key == 57) { g_color_mode = (g_color_mode + 1) & 3; g_dirty = 1; } // SPACE
            else if (key == 19) { g_color_mode = 3; g_dirty = 1; }      // R -> red
            else if (key == 34) { g_color_mode = 0; g_dirty = 1; }      // G -> green
            else if (key == 48) { g_color_mode = 1; g_dirty = 1; }      // B -> cyan
        }
    }
}

static uint8_t  g_rx[4096];
static uint32_t g_rx_len = 0;

static int wl_dispatch_once(int timeout_ms) {
    struct pollfd pfd = { g_sock, 1, 0 };
    int64_t pr = sc3(SYS_POLL, (uint64_t)&pfd, 1, (uint64_t)(int64_t)timeout_ms);
    if (pr <= 0) return 0;

    struct iovec iov = { g_rx + g_rx_len, sizeof(g_rx) - g_rx_len };
    struct msghdr m;
    for (size_t i = 0; i < sizeof(m); i++) ((uint8_t*)&m)[i] = 0;
    m.msg_iov = &iov;
    m.msg_iovlen = 1;
    int64_t n = sc3(SYS_RECVMSG, (uint64_t)g_sock, (uint64_t)&m, 0);
    if (n <= 0) { g_closed = 1; return -1; }
    g_rx_len += (uint32_t)n;

    uint32_t pos = 0;
    while (pos + 8 <= g_rx_len) {
        uint32_t obj = *(const uint32_t*)(g_rx + pos);
        uint32_t hdr = *(const uint32_t*)(g_rx + pos + 4);
        uint16_t op  = (uint16_t)(hdr & 0xFFFFU);
        uint16_t sz  = (uint16_t)(hdr >> 16);
        if (sz < 8 || pos + sz > g_rx_len) break;
        wl_handle_event(obj, op, g_rx + pos + 8, (uint32_t)(sz - 8));
        pos += sz;
    }
    if (pos > 0) {
        uint32_t rem = g_rx_len - pos;
        for (uint32_t i = 0; i < rem; i++) g_rx[i] = g_rx[pos + i];
        g_rx_len = rem;
    }
    if (g_dirty) redraw_and_commit();
    return 1;
}

void c_main(uint64_t* sp) {
    uint64_t argc = sp[0];
    char** envp = (char**)&sp[1 + argc + 1];

    const char* rt = find_env(envp, "XDG_RUNTIME_DIR");
    const char* wd = find_env(envp, "WAYLAND_DISPLAY");
    if (!rt) rt = "/run/user/0";
    if (!wd) wd = "wayland-0";

    struct sockaddr_un sa;
    for (size_t i = 0; i < sizeof(sa); i++) ((uint8_t*)&sa)[i] = 0;
    sa.sun_family = 1;
    size_t pos = 0;
    for (size_t i = 0; rt[i] && pos < 106; i++) sa.sun_path[pos++] = rt[i];
    if (pos < 106) sa.sun_path[pos++] = '/';
    for (size_t i = 0; wd[i] && pos < 107; i++) sa.sun_path[pos++] = wd[i];
    sa.sun_path[pos] = '\0';

    g_sock = (int)sc3(SYS_SOCKET, 1, 1, 0);
    if (g_sock < 0 || sc3(SYS_CONNECT, (uint64_t)g_sock, (uint64_t)&sa, (uint64_t)(2 + pos + 1)) < 0) {
        log_str("green_triangle: Wayland connect failed\n");
        sc1(SYS_EXIT_GROUP, 1);
    }

    g_registry_id = g_next_id++;
    uint32_t m_reg[3] = { 1, (12U << 16) | 1U, g_registry_id };
    wl_send(m_reg, sizeof(m_reg), -1);

    g_sync_id = g_next_id++;
    uint32_t m_sync[3] = { 1, (12U << 16) | 0U, g_sync_id };
    wl_send(m_sync, sizeof(m_sync), -1);

    while (!g_sync_done && !g_closed) wl_dispatch_once(500);
    if (!g_comp_name || !g_shm_name || !g_xdg_name) sc1(SYS_EXIT_GROUP, 1);

    g_comp_id = g_next_id++; wl_bind(g_comp_name, "wl_compositor", g_comp_ver, g_comp_id);
    g_shm_id  = g_next_id++; wl_bind(g_shm_name,  "wl_shm",        g_shm_ver,  g_shm_id);
    g_xdg_id  = g_next_id++; wl_bind(g_xdg_name,  "xdg_wm_base",   g_xdg_ver,  g_xdg_id);
    if (g_seat_name) {
        g_seat_id = g_next_id++;
        wl_bind(g_seat_name, "wl_seat", g_seat_ver, g_seat_id);
    }

    g_surf_id = g_next_id++;
    uint32_t m_cs[3] = { g_comp_id, (12U << 16) | 0U, g_surf_id };
    wl_send(m_cs, sizeof(m_cs), -1);

    g_xdg_surf_id = g_next_id++;
    uint32_t m_xs[4] = { g_xdg_id, (16U << 16) | 2U, g_xdg_surf_id, g_surf_id };
    wl_send(m_xs, sizeof(m_xs), -1);

    g_toplevel_id = g_next_id++;
    uint32_t m_tl[3] = { g_xdg_surf_id, (12U << 16) | 1U, g_toplevel_id };
    wl_send(m_tl, sizeof(m_tl), -1);

    wl_set_title(g_toplevel_id, "Green Triangle (POSIX ELF - Space/Click)");
    wl_commit(g_surf_id);

    while (!g_configured && !g_closed) wl_dispatch_once(500);

    uint32_t stride = WIN_W * 4;
    uint32_t buf_sz = stride * WIN_H;
    int mfd = (int)sc2(SYS_MEMFD_CREATE, (uint64_t)"tri", 0);
    if (mfd < 0 || sc2(SYS_FTRUNCATE, (uint64_t)mfd, buf_sz) < 0) sc1(SYS_EXIT_GROUP, 1);
    g_pixels = (uint32_t*)sc6(SYS_MMAP, 0, buf_sz, 3, 1, (uint64_t)mfd, 0);
    if ((int64_t)g_pixels < 0) sc1(SYS_EXIT_GROUP, 1);

    g_pool_id = g_next_id++;
    uint32_t m_pool[4] = { g_shm_id, (16U << 16) | 0U, g_pool_id, buf_sz };
    wl_send(m_pool, sizeof(m_pool), mfd);

    g_buf_id = g_next_id++;
    uint32_t m_buf[8] = { g_pool_id, (32U << 16) | 0U, g_buf_id, 0, WIN_W, WIN_H, stride, 1 };
    wl_send(m_buf, sizeof(m_buf), -1);

    redraw_and_commit();

    while (!g_closed) wl_dispatch_once(100);

    sc1(SYS_CLOSE, (uint64_t)mfd);
    sc1(SYS_CLOSE, (uint64_t)g_sock);
    sc1(SYS_EXIT_GROUP, 0);
}

__attribute__((naked)) void _start(void) {
    __asm__ volatile(
        "mov %rsp, %rdi\n\t"
        "and $-16, %rsp\n\t"
        "call c_main\n\t"
    );
}
