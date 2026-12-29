// =============================================================================
// linux_wayland.c — транслятор нативного бинарного протокола Wayland (wayland +
// xdg-shell) в оконный протокол overOS (desktop.prg / wproto.h).
//
// Благодаря этому один и тот же Linux x86_64 ELF-бинарник, говорящий по
// стандартному UNIX-сокету Wayland, открывает окно и на Linux (CachyOS),
// и внутри рабочего стола overOS.
// =============================================================================

#include "linux_abi.h"
#include "sched.h"
#include "ipc.h"
#include "../libs/common/wproto.h"
#include <stdint.h>

extern uint32_t timer_ticks;

#define WL_MAX_CONNS   8
#define WL_MAX_POOLS   8
#define WL_MAX_BUFS    16
#define WL_RX_CAP      4096
#define WL_TX_CAP      4096

// Имена глобальных объектов реестра
#define GNAME_COMPOSITOR 1
#define GNAME_SHM        2
#define GNAME_XDG_WM     3

typedef struct {
    uint32_t id;
    int      shm_id;
    int32_t  size;
} wl_pool_t;

typedef struct {
    uint32_t id;
    int      shm_id;
    int32_t  offset;
    int32_t  w, h, stride;
    uint32_t format;
} wl_buf_t;

typedef struct {
    int      used;
    int      pid;
    int      desktop_pid;
    int32_t  win_id;

    // ID объектов Wayland, назначенные клиентом
    uint32_t registry_id;
    uint32_t compositor_id;
    uint32_t shm_obj_id;
    uint32_t xdg_wm_id;
    uint32_t surface_id;
    uint32_t xdg_surf_id;
    uint32_t toplevel_id;
    uint32_t pending_buf_id;
    uint32_t frame_cb_id;
    int      configured;

    char     title[64];

    wl_pool_t pools[WL_MAX_POOLS];
    wl_buf_t  bufs[WL_MAX_BUFS];

    // Незавершённые входящие байты от клиента
    uint8_t  in_buf[WL_TX_CAP];
    uint32_t in_len;
    int      in_shms[16];
    int      in_shm_cnt;

    // Исходящая очередь Wayland-событий для клиента (read/recvmsg)
    uint8_t  out_buf[WL_RX_CAP];
    uint32_t out_len;
} wl_conn_t;

static wl_conn_t s_conns[WL_MAX_CONNS];

static void wl_zero(void* p, uint64_t n) {
    uint8_t* b = (uint8_t*)p;
    for (uint64_t i = 0; i < n; i++) b[i] = 0;
}

static void wl_copy(void* dst, const void* src, uint64_t n) {
    uint8_t* d = (uint8_t*)dst;
    const uint8_t* s = (const uint8_t*)src;
    for (uint64_t i = 0; i < n; i++) d[i] = s[i];
}

static uint32_t wl_strlen(const char* s) {
    uint32_t n = 0;
    while (s[n]) n++;
    return n;
}

static void out_push_bytes(wl_conn_t* c, const void* data, uint32_t len) {
    if (c->out_len + len > WL_RX_CAP) return;
    wl_copy(c->out_buf + c->out_len, data, len);
    c->out_len += len;
}

static void out_push_u32(wl_conn_t* c, uint32_t v) {
    out_push_bytes(c, &v, 4);
}

static void out_push_str(wl_conn_t* c, const char* s) {
    uint32_t len = wl_strlen(s) + 1;
    uint32_t pad = (len + 3U) & ~3U;
    out_push_u32(c, len);
    out_push_bytes(c, s, len);
    uint8_t z[4] = {0, 0, 0, 0};
    if (pad > len) out_push_bytes(c, z, pad - len);
}

static void emit_event_hdr(wl_conn_t* c, uint32_t obj_id, uint16_t opcode, uint16_t size) {
    out_push_u32(c, obj_id);
    out_push_u32(c, ((uint32_t)size << 16) | opcode);
}

static void emit_global(wl_conn_t* c, uint32_t name, const char* iface, uint32_t ver) {
    uint32_t slen = wl_strlen(iface) + 1;
    uint32_t spad = (slen + 3U) & ~3U;
    uint16_t total = (uint16_t)(8 + 4 + 4 + spad + 4);
    emit_event_hdr(c, c->registry_id, 0, total); // wl_registry.global (op 0)
    out_push_u32(c, name);
    out_push_str(c, iface);
    out_push_u32(c, ver);
}

static void emit_callback_done(wl_conn_t* c, uint32_t cb_id, uint32_t data) {
    emit_event_hdr(c, cb_id, 0, 12); // wl_callback.done (op 0)
    out_push_u32(c, data);
    emit_event_hdr(c, 1, 1, 12);     // wl_display.delete_id (op 1)
    out_push_u32(c, cb_id);
}

static void emit_xdg_configure(wl_conn_t* c) {
    if (!c->xdg_surf_id || !c->toplevel_id || c->configured) return;
    c->configured = 1;
    // xdg_toplevel.configure(width=0, height=0, states=[]) — op 0, 20 байт
    emit_event_hdr(c, c->toplevel_id, 0, 20);
    out_push_u32(c, 0);
    out_push_u32(c, 0);
    out_push_u32(c, 0); // длина массива states = 0
    // xdg_surface.configure(serial=1) — op 0, 12 байт
    emit_event_hdr(c, c->xdg_surf_id, 0, 12);
    out_push_u32(c, 1);
}

static wl_pool_t* find_pool(wl_conn_t* c, uint32_t id) {
    for (int i = 0; i < WL_MAX_POOLS; i++)
        if (c->pools[i].id == id) return &c->pools[i];
    return NULL;
}

static wl_buf_t* find_buf(wl_conn_t* c, uint32_t id) {
    for (int i = 0; i < WL_MAX_BUFS; i++)
        if (c->bufs[i].id == id) return &c->bufs[i];
    return NULL;
}

static int pop_shm_id(wl_conn_t* c) {
    if (c->in_shm_cnt <= 0) return -1;
    int id = c->in_shms[0];
    for (int i = 1; i < c->in_shm_cnt; i++) c->in_shms[i - 1] = c->in_shms[i];
    c->in_shm_cnt--;
    return id;
}

static void handle_commit(task_t* me, wl_conn_t* c) {
    if (!c->pending_buf_id) {
        emit_xdg_configure(c);
        return;
    }
    wl_buf_t* b = find_buf(c, c->pending_buf_id);
    if (!b || b->shm_id < 0 || b->w <= 0 || b->h <= 0) return;

    if (c->desktop_pid <= 0) c->desktop_pid = ipc_lookup(WP_SERVICE_NAME);
    if (c->desktop_pid <= 0) return;

    if (c->win_id < 0) {
        shm_grant(me, b->shm_id, c->desktop_pid);
        wp_create_t cr;
        wl_zero(&cr, sizeof(cr));
        cr.type   = WP_CREATE;
        cr.shm_id = b->shm_id;
        cr.w      = b->w;
        cr.h      = b->h;
        cr.flags  = 0;
        const char* t = c->title[0] ? c->title : "Wayland ELF";
        for (int i = 0; t[i] && i < 63; i++) cr.title[i] = t[i];
        const char* app = "elf-wayland";
        for (int i = 0; app[i] && i < 23; i++) cr.app[i] = app[i];

        if (ipc_send(me, c->desktop_pid, &cr, sizeof(cr)) == 0) {
            ipc_msg_t rep;
            if (ipc_recv(me, &rep, 1000) > 0 && rep.len >= sizeof(wp_created_t)) {
                const wp_created_t* r = (const wp_created_t*)rep.data;
                if (r->type == WP_CREATED) c->win_id = r->win;
            }
        }
    }

    if (c->win_id >= 0) {
        wp_commit_t cm;
        cm.type = WP_COMMIT;
        cm.win  = c->win_id;
        cm.off  = (uint32_t)(b->offset / 4);
        ipc_send(me, c->desktop_pid, &cm, sizeof(cm));
    }

    // Сигналим клиенту wl_buffer.release (op 0), что буфер можно переиспользовать
    emit_event_hdr(c, b->id, 0, 8);
}

static void dispatch_wl_msg(task_t* me, wl_conn_t* c, uint32_t obj, uint16_t op,
                            const uint8_t* pay, uint32_t pay_len) {
    const uint32_t* w = (const uint32_t*)pay;

    // wl_display (id 1)
    if (obj == 1) {
        if (op == 0 && pay_len >= 4) { // sync(callback)
            emit_callback_done(c, w[0], 0);
        } else if (op == 1 && pay_len >= 4) { // get_registry(registry)
            c->registry_id = w[0];
            emit_global(c, GNAME_COMPOSITOR, "wl_compositor", 4);
            emit_global(c, GNAME_SHM,        "wl_shm",        1);
            emit_global(c, GNAME_XDG_WM,     "xdg_wm_base",   2);
        }
        return;
    }

    // wl_registry
    if (obj == c->registry_id && op == 0 && pay_len >= 12) { // bind(name, iface, ver, new_id)
        uint32_t name = w[0];
        uint32_t slen = w[1];
        uint32_t spad = (slen + 3U) & ~3U;
        if (8 + spad + 8 <= pay_len) {
            uint32_t new_id = *(const uint32_t*)(pay + 8 + spad + 4);
            if (name == GNAME_COMPOSITOR) c->compositor_id = new_id;
            else if (name == GNAME_SHM) {
                c->shm_obj_id = new_id;
                // wl_shm.format(ARGB8888=0), wl_shm.format(XRGB8888=1)
                emit_event_hdr(c, new_id, 0, 12); out_push_u32(c, 0);
                emit_event_hdr(c, new_id, 0, 12); out_push_u32(c, 1);
            } else if (name == GNAME_XDG_WM) {
                c->xdg_wm_id = new_id;
            }
        }
        return;
    }

    // wl_compositor
    if (obj == c->compositor_id && op == 0 && pay_len >= 4) { // create_surface(id)
        c->surface_id = w[0];
        return;
    }

    // wl_shm
    if (obj == c->shm_obj_id && op == 0 && pay_len >= 8) { // create_pool(id, size) + SCM_RIGHTS fd
        uint32_t pool_id = w[0];
        int32_t  size    = (int32_t)w[1];
        int      shm_id  = pop_shm_id(c);
        for (int i = 0; i < WL_MAX_POOLS; i++) {
            if (c->pools[i].id == 0) {
                c->pools[i].id     = pool_id;
                c->pools[i].shm_id = shm_id;
                c->pools[i].size   = size;
                break;
            }
        }
        return;
    }

    // wl_shm_pool
    wl_pool_t* pool = find_pool(c, obj);
    if (pool) {
        if (op == 0 && pay_len >= 24) { // create_buffer(id, off, w, h, stride, fmt)
            for (int i = 0; i < WL_MAX_BUFS; i++) {
                if (c->bufs[i].id == 0) {
                    c->bufs[i].id     = w[0];
                    c->bufs[i].shm_id = pool->shm_id;
                    c->bufs[i].offset = (int32_t)w[1];
                    c->bufs[i].w      = (int32_t)w[2];
                    c->bufs[i].h      = (int32_t)w[3];
                    c->bufs[i].stride = (int32_t)w[4];
                    c->bufs[i].format = w[5];
                    break;
                }
            }
        } else if (op == 1) { // destroy
            pool->id = 0;
        }
        return;
    }

    // xdg_wm_base
    if (obj == c->xdg_wm_id) {
        if (op == 2 && pay_len >= 8) { // get_xdg_surface(id, surface)
            c->xdg_surf_id = w[0];
        }
        return;
    }

    // xdg_surface
    if (obj == c->xdg_surf_id) {
        if (op == 1 && pay_len >= 4) { // get_toplevel(id)
            c->toplevel_id = w[0];
            emit_xdg_configure(c);
        }
        return;
    }

    // xdg_toplevel
    if (obj == c->toplevel_id) {
        if (op == 2 && pay_len >= 4) { // set_title(string)
            uint32_t slen = w[0];
            if (slen > 0 && 4 + slen <= pay_len) {
                uint32_t n = slen - 1;
                if (n > 63) n = 63;
                for (uint32_t i = 0; i < n; i++) c->title[i] = (char)pay[4 + i];
                c->title[n] = '\0';
                if (c->win_id >= 0 && c->desktop_pid > 0) {
                    wp_title_t mt;
                    wl_zero(&mt, sizeof(mt));
                    mt.type = WP_SET_TITLE;
                    mt.win  = c->win_id;
                    for (uint32_t i = 0; i < n; i++) mt.title[i] = c->title[i];
                    ipc_send(me, c->desktop_pid, &mt, sizeof(mt));
                }
            }
        }
        return;
    }

    // wl_surface
    if (obj == c->surface_id) {
        if (op == 1 && pay_len >= 12) { // attach(buf, x, y)
            c->pending_buf_id = w[0];
        } else if (op == 3 && pay_len >= 4) { // frame(cb)
            c->frame_cb_id = w[0];
        } else if (op == 6) { // commit()
            handle_commit(me, c);
        }
        return;
    }
}

static void pump_desktop_ipc(task_t* me, wl_conn_t* c, uint32_t wait_ms) {
    ipc_msg_t m;
    while (ipc_recv(me, &m, wait_ms) > 0) {
        wait_ms = 0; // остальные забираем без ожидания
        if (m.len < 4) continue;
        uint32_t type = *(const uint32_t*)m.data;
        if (type == WP_EV_CLOSE && c->toplevel_id) {
            // xdg_toplevel.close() — op 1, 8 байт
            emit_event_hdr(c, c->toplevel_id, 1, 8);
        } else if (type == WP_FRAME_DONE && c->frame_cb_id) {
            uint32_t cb = c->frame_cb_id;
            c->frame_cb_id = 0;
            emit_callback_done(c, cb, timer_ticks);
        }
    }
}

int wl_bridge_open(int pid) {
    int dp = ipc_lookup(WP_SERVICE_NAME);
    if (dp <= 0) return -1;
    for (int i = 0; i < WL_MAX_CONNS; i++) {
        if (!s_conns[i].used) {
            wl_zero(&s_conns[i], sizeof(s_conns[i]));
            s_conns[i].used        = 1;
            s_conns[i].pid         = pid;
            s_conns[i].desktop_pid = dp;
            s_conns[i].win_id      = -1;
            return i;
        }
    }
    return -1;
}

void wl_bridge_close(int handle) {
    if (handle < 0 || handle >= WL_MAX_CONNS) return;
    wl_conn_t* c = &s_conns[handle];
    if (!c->used) return;
    task_t* me = sched_get_current_task();
    if (me && c->win_id >= 0 && c->desktop_pid > 0) {
        wp_simple_t d = { WP_DESTROY, c->win_id };
        ipc_send(me, c->desktop_pid, &d, sizeof(d));
    }
    c->used = 0;
}

void wl_bridge_task_exit(int pid) {
    for (int i = 0; i < WL_MAX_CONNS; i++) {
        if (s_conns[i].used && s_conns[i].pid == pid) {
            s_conns[i].used = 0;
        }
    }
}

int64_t wl_bridge_write(task_t* me, int handle, const uint8_t* data, uint64_t len,
                        const int* shm_ids, int n_shms) {
    if (handle < 0 || handle >= WL_MAX_CONNS || !s_conns[handle].used) return -9;
    wl_conn_t* c = &s_conns[handle];

    for (int i = 0; i < n_shms && c->in_shm_cnt < 16; i++) {
        c->in_shms[c->in_shm_cnt++] = shm_ids[i];
    }

    uint64_t take = len;
    if (c->in_len + take > WL_TX_CAP) take = WL_TX_CAP - c->in_len;
    wl_copy(c->in_buf + c->in_len, data, take);
    c->in_len += (uint32_t)take;

    // Разбираем все полные Wayland-сообщения из потока
    uint32_t pos = 0;
    while (pos + 8 <= c->in_len) {
        uint32_t obj = *(const uint32_t*)(c->in_buf + pos);
        uint32_t hdr = *(const uint32_t*)(c->in_buf + pos + 4);
        uint16_t op  = (uint16_t)(hdr & 0xFFFFU);
        uint16_t sz  = (uint16_t)(hdr >> 16);
        if (sz < 8 || pos + sz > c->in_len) break;
        dispatch_wl_msg(me, c, obj, op, c->in_buf + pos + 8, (uint32_t)(sz - 8));
        pos += sz;
    }
    if (pos > 0) {
        uint32_t rem = c->in_len - pos;
        for (uint32_t i = 0; i < rem; i++) c->in_buf[i] = c->in_buf[pos + i];
        c->in_len = rem;
    }
    return (int64_t)take;
}

int64_t wl_bridge_read(task_t* me, int handle, uint8_t* dst, uint64_t max_len, int nonblock) {
    if (handle < 0 || handle >= WL_MAX_CONNS || !s_conns[handle].used) return -9;
    wl_conn_t* c = &s_conns[handle];

    if (c->out_len == 0) {
        pump_desktop_ipc(me, c, nonblock ? 0 : 100);
        while (c->out_len == 0 && !nonblock) {
            pump_desktop_ipc(me, c, 100);
        }
    }
    if (c->out_len == 0) return 0;

    uint32_t n = c->out_len;
    if (n > max_len) n = (uint32_t)max_len;
    wl_copy(dst, c->out_buf, n);
    uint32_t rem = c->out_len - n;
    for (uint32_t i = 0; i < rem; i++) c->out_buf[i] = c->out_buf[n + i];
    c->out_len = rem;
    return (int64_t)n;
}

int wl_bridge_poll(task_t* me, int handle, int timeout_ms) {
    if (handle < 0 || handle >= WL_MAX_CONNS || !s_conns[handle].used) return 0;
    wl_conn_t* c = &s_conns[handle];
    if (c->out_len > 0) return 1;
    uint32_t w = (timeout_ms < 0) ? 100 : (uint32_t)timeout_ms;
    pump_desktop_ipc(me, c, w);
    return c->out_len > 0 ? 1 : 0;
}
