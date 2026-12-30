// =============================================================================
// linux_wayland.c — транслятор нативного бинарного протокола Wayland (wayland +
// xdg-shell + wl_seat/wl_pointer/wl_keyboard + wl_output) в оконный протокол
// overOS (desktop.prg / wproto.h).
//
// Один и тот же Linux x86_64 ELF-бинарник, говорящий по стандартному UNIX-сокету
// Wayland, открывает интерактивное окно (с мышью и клавиатурой) и на Linux,
// и внутри рабочего стола overOS.
// =============================================================================

#include "linux_abi.h"
#include "tg_diag.h"
#include "sched.h"
#include "smp.h"
#include "ipc.h"
#include "../libs/common/wproto.h"
#include <stdint.h>

extern uint32_t timer_ticks;
extern uint16_t screen_width;
extern uint16_t screen_height;

#define WL_MAX_CONNS   8
#define WL_MAX_POOLS   32
#define WL_MAX_BUFS    64
#define WL_RX_CAP      32768
#define WL_TX_CAP      8192

// Имена глобальных объектов реестра
#define GNAME_COMPOSITOR    1
#define GNAME_SHM           2
#define GNAME_XDG_WM        3
#define GNAME_SEAT          4
#define GNAME_OUTPUT        5
#define GNAME_SUBCOMPOSITOR 6
#define GNAME_DATA_DEV_MGR  7
#define GNAME_REL_PTR_MGR   8
#define GNAME_PTR_CONSTR    9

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
    int32_t  win_w;
    int32_t  win_h;
    int32_t  win_shm_id;

    // ID объектов Wayland, назначенные клиентом
    uint32_t registry_id;
    uint32_t compositor_id;
    uint32_t shm_obj_id;
    uint32_t xdg_wm_id;
    uint32_t seat_id;
    uint32_t output_id;
    uint32_t pointer_id;
    uint32_t keyboard_id;
    uint32_t rel_ptr_mgr_id;    // zwp_relative_pointer_manager_v1
    uint32_t rel_ptr_id;        // zwp_relative_pointer_v1
    uint32_t ptr_constr_id;     // zwp_pointer_constraints_v1
    uint32_t locked_ptr_id;     // zwp_locked_pointer_v1
    uint32_t surface_id;        // wl_surface привязанный к xdg_surface (главное окно!)
    uint32_t xdg_surf_id;
    uint32_t toplevel_id;
    uint32_t pending_buf_id;
    uint32_t frame_cb_id;
    uint32_t frame_cb_tick;
    uint32_t serial;
    int      configured;
    int      win_creating;
    wl_buf_t queued;
    uint32_t reading, sent_tick, ack;
    int failed;
    int      csd;               // 1 = клиентские декорации (Qt6/GTK3/Telegram): без системной шапки
    int      maximized;         // 1 = развёрнуто (передаём XDG_TOPLEVEL_STATE_MAXIMIZED)
    int      pointer_inside;
    int      kbd_focused;
    int32_t  last_buttons;
    int32_t  last_mods;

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

static void emit_output_info(wl_conn_t* c, uint32_t out_id) {
    const char* make  = "overOS";
    const char* model = "VBE-LFB";
    uint32_t ml1 = (wl_strlen(make) + 1 + 3U) & ~3U;
    uint32_t ml2 = (wl_strlen(model) + 1 + 3U) & ~3U;
    uint16_t gsz = (uint16_t)(8 + 20 + 4 + ml1 + 4 + ml2 + 4);
    // wl_output.geometry (op 0)
    emit_event_hdr(c, out_id, 0, gsz);
    out_push_u32(c, 0);   // x
    out_push_u32(c, 0);   // y
    out_push_u32(c, 340); // physical_width mm
    out_push_u32(c, 210); // physical_height mm
    out_push_u32(c, 0);   // subpixel unknown
    out_push_str(c, make);
    out_push_str(c, model);
    out_push_u32(c, 0);   // transform normal

    // wl_output.mode (op 1): flags=CURRENT|PREFERRED(3), w, h, refresh=60000 mHz
    uint32_t w = screen_width ? screen_width : 1280;
    uint32_t h = screen_height ? screen_height : 800;
    emit_event_hdr(c, out_id, 1, 24);
    out_push_u32(c, 3);
    out_push_u32(c, w);
    out_push_u32(c, h);
    out_push_u32(c, 60000);

    // wl_output.scale (op 3): factor = 1
    emit_event_hdr(c, out_id, 3, 12);
    out_push_u32(c, 1);

    // wl_output.done (op 2)
    emit_event_hdr(c, out_id, 2, 8);
}

static void emit_xdg_configure(wl_conn_t* c) {
    if (!c->xdg_surf_id || !c->toplevel_id || c->configured) return;
    c->configured = 1;
    // xdg_toplevel.configure(width=0, height=0, states=[]) — op 0, 20 байт
    emit_event_hdr(c, c->toplevel_id, 0, 20);
    out_push_u32(c, 0);
    out_push_u32(c, 0);
    out_push_u32(c, 0);
    // xdg_surface.configure(serial) — op 0, 12 байт
    emit_event_hdr(c, c->xdg_surf_id, 0, 12);
    out_push_u32(c, ++c->serial);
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

static uint32_t scancode_to_evdev(int32_t sc) {
    if (sc & 0x100) {
        switch (sc & 0x7F) {
            case 0x48: return 103; // KEY_UP
            case 0x50: return 108; // KEY_DOWN
            case 0x4B: return 105; // KEY_LEFT
            case 0x4D: return 106; // KEY_RIGHT
            case 0x47: return 102; // KEY_HOME
            case 0x4F: return 107; // KEY_END
            case 0x53: return 111; // KEY_DELETE
            case 0x49: return 104; // KEY_PAGEUP
            case 0x51: return 109; // KEY_PAGEDOWN
            default:   return (uint32_t)(sc & 0x7F);
        }
    }
    return (uint32_t)(sc & 0x7F);
}

static void wl_ser_puts(const char* s) { (void)s; }
static void wl_ser_u32(uint32_t v) { (void)v; }

static task_t* wl_leader(task_t* me) {
    if (me && me->is_thread && me->tgid) {
        task_t* l = sched_find_task(me->tgid);
        if (l) return l;
    }
    return me;
}

static void submit_pending(task_t* me, wl_conn_t* c) {
    // At most one Desktop reader. Retain the newest pending buffer while
    // creating the window or waiting for the previous copy to finish.
    wl_buf_t *b = &c->queued;
    if (!b->id || c->reading || c->failed) return;
    me = wl_leader(me);
    if (c->desktop_pid <= 0) c->desktop_pid = ipc_lookup(WP_SERVICE_NAME);
    if (c->desktop_pid <= 0) return;
    int32_t eff_w = (b->stride >= b->w * 4 && !(b->stride & 3)) ? b->stride / 4 : b->w;
    if (c->win_id < 0) {
        if (c->win_creating) return;
        shm_grant(me, b->shm_id, c->desktop_pid);
        wp_create_t cr;
        wl_zero(&cr, sizeof(cr));
        cr.type = WP_CREATE;
        cr.shm_id = b->shm_id;
        cr.w = eff_w;
        cr.h = b->h;
        cr.flags = WP_FLAG_RESIZABLE | (c->csd ? WP_FLAG_BORDERLESS : 0);
        const char* t = c->title[0] ? c->title : "Wayland ELF";
        for (int i = 0; t[i] && i < 63; i++) cr.title[i] = t[i];
        wl_copy(cr.app, "elf-wayland", sizeof("elf-wayland"));
        if (ipc_send(wl_leader(me), c->desktop_pid, &cr, sizeof(cr))) return;
        c->win_creating = 1;
        c->win_w = eff_w;
        c->win_h = b->h;
        c->win_shm_id = b->shm_id;
        diag_stage(D_CREATE);
        return; // WP_CREATED is handled by the normal nonblocking IPC pump
    }
    if (eff_w != c->win_w || b->h != c->win_h || b->shm_id != c->win_shm_id) {
        shm_grant(me, b->shm_id, c->desktop_pid);
        wp_newbuf_t nb = {0};
        nb.type = WP_RESIZE;
        nb.win = c->win_id;
        nb.shm_id = b->shm_id;
        nb.w = eff_w;
        nb.h = b->h;
        if (ipc_send(wl_leader(me), c->desktop_pid, &nb, sizeof(nb))) return;
        c->win_w = eff_w;
        c->win_h = b->h;
        c->win_shm_id = b->shm_id;
    }
    wp_commit_t cm = {0};
    cm.type = WP_COMMIT;
    cm.win = c->win_id;
    cm.off = (uint32_t)b->offset / 4;
    if (ipc_send(wl_leader(me), c->desktop_pid, &cm, sizeof(cm))) return;
    c->reading = b->id;
    c->sent_tick = timer_ticks;
    b->id = 0;
    diag_stage(D_COMMIT);
}

static void handle_commit(task_t* me, wl_conn_t* c) {
    me = wl_leader(me);
    if (!c->pending_buf_id) {
        emit_xdg_configure(c);
        return;
    }
    wl_buf_t* b = find_buf(c, c->pending_buf_id);
    if (!b || b->shm_id < 0 || b->w <= 0 || b->h <= 0) {
        wl_ser_puts("[wl] commit: bad buf pbid="); wl_ser_u32(c->pending_buf_id);
        if (b) {
            wl_ser_puts(" shm="); wl_ser_u32((uint32_t)b->shm_id);
            wl_ser_puts(" w="); wl_ser_u32((uint32_t)b->w);
            wl_ser_puts(" h="); wl_ser_u32((uint32_t)b->h);
        } else {
            wl_ser_puts(" b=NULL");
        }
        wl_ser_puts("\n");
        return;
    }
    if (c->queued.id && c->queued.id != b->id && c->queued.id != c->reading)
        emit_event_hdr(c, c->queued.id, 0, 8);
    c->queued = *b;
    if (c->frame_cb_id) c->frame_cb_tick = timer_ticks;
    submit_pending(me, c);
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
            emit_global(c, GNAME_COMPOSITOR,    "wl_compositor",    4);
            emit_global(c, GNAME_SHM,           "wl_shm",           1);
            emit_global(c, GNAME_XDG_WM,        "xdg_wm_base",      2);
            emit_global(c, GNAME_SEAT,          "wl_seat",          5);
            emit_global(c, GNAME_OUTPUT,        "wl_output",        2);
            emit_global(c, GNAME_SUBCOMPOSITOR, "wl_subcompositor", 1);
            emit_global(c, GNAME_DATA_DEV_MGR,  "wl_data_device_manager", 3);
            emit_global(c, GNAME_REL_PTR_MGR,   "zwp_relative_pointer_manager_v1", 1);
            emit_global(c, GNAME_PTR_CONSTR,    "zwp_pointer_constraints_v1", 1);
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
                emit_event_hdr(c, new_id, 0, 12); out_push_u32(c, 0); // ARGB8888
                emit_event_hdr(c, new_id, 0, 12); out_push_u32(c, 1); // XRGB8888
            } else if (name == GNAME_XDG_WM) {
                c->xdg_wm_id = new_id;
            } else if (name == GNAME_SEAT) {
                c->seat_id = new_id;
                // wl_seat.capabilities (op 0): POINTER(1) | KEYBOARD(2)
                emit_event_hdr(c, new_id, 0, 12);
                out_push_u32(c, 3);
                // wl_seat.name (op 1): "seat0"
                emit_event_hdr(c, new_id, 1, 20);
                out_push_str(c, "seat0");
            } else if (name == GNAME_OUTPUT) {
                c->output_id = new_id;
                emit_output_info(c, new_id);
            } else if (name == GNAME_DATA_DEV_MGR) {
                c->csd = 1; // тулкиты с буфером обмена (Qt6/GTK3/Telegram) рисуют свою шапку (CSD)
            } else if (name == GNAME_REL_PTR_MGR) {
                c->rel_ptr_mgr_id = new_id;
            } else if (name == GNAME_PTR_CONSTR) {
                c->ptr_constr_id = new_id;
            }
        }
        return;
    }

    // Stage 4: zwp_relative_pointer_manager_v1 (op 1 = get_relative_pointer(id, pointer))
    if (c->rel_ptr_mgr_id && obj == c->rel_ptr_mgr_id) {
        if (op == 1 && pay_len >= 4) c->rel_ptr_id = w[0];
        return;
    }
    if (c->rel_ptr_id && obj == c->rel_ptr_id && op == 0) { // destroy
        c->rel_ptr_id = 0;
        return;
    }

    // Stage 4: zwp_pointer_constraints_v1 (op 1 = lock_pointer(id, surface, pointer, region, lifetime))
    if (c->ptr_constr_id && obj == c->ptr_constr_id) {
        if (op == 1 && pay_len >= 4) {
            c->locked_ptr_id = w[0];
            if (c->desktop_pid > 0 && c->win_id >= 0) {
                wp_grab_t gr = { WP_GRAB, c->win_id, 1 };
                ipc_send(wl_leader(me), c->desktop_pid, &gr, sizeof(gr));
            }
            emit_event_hdr(c, c->locked_ptr_id, 0, 8); // zwp_locked_pointer_v1.locked
        }
        return;
    }
    if (c->locked_ptr_id && obj == c->locked_ptr_id && op == 0) { // destroy (unlock!)
        if (c->desktop_pid > 0 && c->win_id >= 0) {
            wp_grab_t gr = { WP_GRAB, c->win_id, 0 };
            ipc_send(wl_leader(me), c->desktop_pid, &gr, sizeof(gr));
        }
        c->locked_ptr_id = 0;
        return;
    }

    // wl_seat
    if (obj == c->seat_id) {
        if (op == 0 && pay_len >= 4) { // get_pointer(id)
            c->pointer_id = w[0];
        } else if (op == 1 && pay_len >= 4) { // get_keyboard(id)
            c->keyboard_id = w[0];
            // wl_keyboard.repeat_info (op 5): rate=0 отключает клиентский таймер автоповтора Qt6,
            // чтобы при лаге 1 нажатие НИКОГДА не спамило "111111111" (реальный повтор даёт PS/2)
            emit_event_hdr(c, c->keyboard_id, 5, 16);
            out_push_u32(c, 0);
            out_push_u32(c, 0);
        }
        return;
    }

    // wl_compositor: не перезаписываем surface_id, если уже привязан xdg_surface (Qt6 создаёт доп. surface для курсора!)
    if (obj == c->compositor_id && op == 0 && pay_len >= 4) { // create_surface(id)
        if (!c->xdg_surf_id && !c->surface_id) c->surface_id = w[0];
        wl_ser_puts("[wl] create_surface id="); wl_ser_u32(w[0]); wl_ser_puts("\n");
        return;
    }

    // wl_shm
    if (obj == c->shm_obj_id && op == 0 && pay_len >= 8) { // create_pool(id, size) + SCM_RIGHTS fd
        uint32_t pool_id = w[0];
        int32_t  size    = (int32_t)w[1];
        int      shm_id  = pop_shm_id(c);
        wl_ser_puts("[wl] create_pool id="); wl_ser_u32(pool_id);
        wl_ser_puts(" sz="); wl_ser_u32((uint32_t)size);
        wl_ser_puts(" shm="); wl_ser_u32((uint32_t)shm_id); wl_ser_puts("\n");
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
            wl_ser_puts("[wl] create_buf id="); wl_ser_u32(w[0]);
            wl_ser_puts(" w="); wl_ser_u32(w[2]);
            wl_ser_puts(" h="); wl_ser_u32(w[3]);
            wl_ser_puts(" shm="); wl_ser_u32((uint32_t)pool->shm_id); wl_ser_puts("\n");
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
        } else if (op == 2 && pay_len >= 4) { // resize(size)
            pool->size = (int32_t)w[0];
        }
        return;
    }

    // xdg_wm_base
    if (obj == c->xdg_wm_id) {
        if (op == 2 && pay_len >= 8) { // get_xdg_surface(id, surface)
            c->xdg_surf_id = w[0];
            c->surface_id  = w[1]; // запоминаем ТОЧНЫЙ wl_surface главного окна!
            wl_ser_puts("[wl] get_xdg_surface xs="); wl_ser_u32(w[0]);
            wl_ser_puts(" surf="); wl_ser_u32(w[1]); wl_ser_puts("\n");
        }
        return;
    }

    // xdg_surface
    if (obj == c->xdg_surf_id) {
        if (op == 1 && pay_len >= 4) { // get_toplevel(id)
            c->toplevel_id = w[0];
            wl_ser_puts("[wl] get_toplevel tl="); wl_ser_u32(w[0]); wl_ser_puts("\n");
            emit_xdg_configure(c);
        } else if (op == 3 && pay_len >= 16) { // set_window_geometry(x, y, w, h) -> CSD
            c->csd = 1;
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
                    ipc_send(wl_leader(me), c->desktop_pid, &mt, sizeof(mt));
                }
            }
        } else if (op == 5 && c->win_id >= 0 && c->desktop_pid > 0) { // move(seat, serial)
            wp_simple_t mv = { WP_BEGIN_MOVE, c->win_id };
            ipc_send(wl_leader(me), c->desktop_pid, &mv, sizeof(mv));
        } else if ((op == 9 || op == 10 || op == 13) && c->win_id >= 0 && c->desktop_pid > 0) {
            int st = (op == 9) ? WP_STATE_MAXIMIZE : (op == 10 ? WP_STATE_UNMAXIMIZE : WP_STATE_MINIMIZE);
            if (op == 9) c->maximized = 1;
            else if (op == 10) c->maximized = 0;
            wp_state_t ms = { WP_SET_STATE, c->win_id, st };
            ipc_send(wl_leader(me), c->desktop_pid, &ms, sizeof(ms));
        }
        return;
    }

    // wl_surface
    if (obj == c->surface_id) {
        if (op == 1 && pay_len >= 12) { // attach(buf, x, y)
            c->pending_buf_id = w[0];
        } else if (op == 3 && pay_len >= 4) { // frame(cb)
            c->frame_cb_id   = w[0];
            c->frame_cb_tick = timer_ticks;
        } else if (op == 6) { // commit()
            handle_commit(me, c);
        }
        return;
    }
}

static volatile int s_wl_lock = 0;
static inline void wl_spin_lock(void) {
    while (__atomic_test_and_set(&s_wl_lock, __ATOMIC_ACQUIRE)) {
        __asm__ volatile("pause" ::: "memory");
    }
}
static inline void wl_spin_unlock(void) {
    __atomic_clear(&s_wl_lock, __ATOMIC_RELEASE);
}

// Called with BSP interrupts disabled. Never take the bridge lock from
// ipc_send: it can also be called by the bridge itself. One frame in flight
// permits one dedicated completion slot, independent of input queue pressure.
int wl_desktop_ack(int desktop, int pid, int win) {
    for (int i = 0; i < WL_MAX_CONNS; i++) {
        wl_conn_t *c = &s_conns[i];
        if (!c->used || c->pid != pid || c->desktop_pid != desktop ||
            c->win_id != win || !c->reading) continue;
        __atomic_store_n(&c->ack, 1, __ATOMIC_RELEASE);
        sched_wake_poll(pid);
        return 1;
    }
    return 0;
}

static void drain_ack(wl_conn_t* c) {
    if (!__atomic_exchange_n(&c->ack, 0, __ATOMIC_ACQ_REL) || !c->reading) return;
    if (c->reading != c->queued.id && find_buf(c,c->reading))
        emit_event_hdr(c, c->reading, 0, 8);
    c->reading = 0;
    diag_stage(D_DONE);
    uint32_t now = timer_ticks;
    if (c->frame_cb_id && (uint32_t)(now - c->frame_cb_tick) >= 10U) {
        uint32_t cb = c->frame_cb_id;
        c->frame_cb_id = 0;
        emit_callback_done(c, cb, now);
    }
}

static void pump_desktop_ipc(task_t* me, wl_conn_t* c, uint32_t wait_ms) {
    task_t* ldr = wl_leader(me);
    // КРИТИЧНО: никогда не усыпляем чужой task_t (лидера PID 7 на BSP) из дочернего/AP потока!
    drain_ack(c);
    (void)wait_ms; // No sleep under s_wl_lock, including on the leader.
    ipc_msg_t m;
    while (ipc_recv(ldr, &m, 0) > 0) {
        if (m.len < 4) continue;
        uint32_t type = *(const uint32_t*)m.data;
        uint32_t now  = timer_ticks;

        if (type == WP_CREATED && c->win_creating && m.sender_pid == c->desktop_pid &&
            m.len >= sizeof(wp_created_t)) {
            c->win_creating = 0;
            c->win_id = ((const wp_created_t*)m.data)->win;
            if (c->win_id < 0) c->failed = 1;
            diag_stage(D_CREATED);
        } else if (type == WP_EV_CLOSE && c->toplevel_id) {
            emit_event_hdr(c, c->toplevel_id, 1, 8); // xdg_toplevel.close
        } else if (type == WP_EV_RESIZE && m.len >= sizeof(wp_resize_t) && c->toplevel_id && c->xdg_surf_id) {
            const wp_resize_t* ev = (const wp_resize_t*)m.data;
            if (c->maximized) {
                emit_event_hdr(c, c->toplevel_id, 0, 28); // xdg_toplevel.configure(w, h, [MAXIMIZED, ACTIVATED])
                out_push_u32(c, (uint32_t)ev->w);
                out_push_u32(c, (uint32_t)ev->h);
                out_push_u32(c, 8);
                out_push_u32(c, 1); // XDG_TOPLEVEL_STATE_MAXIMIZED
                out_push_u32(c, 4); // XDG_TOPLEVEL_STATE_ACTIVATED
            } else {
                emit_event_hdr(c, c->toplevel_id, 0, 24); // xdg_toplevel.configure(w, h, [ACTIVATED])
                out_push_u32(c, (uint32_t)ev->w);
                out_push_u32(c, (uint32_t)ev->h);
                out_push_u32(c, 4);
                out_push_u32(c, 4); // XDG_TOPLEVEL_STATE_ACTIVATED
            }
            emit_event_hdr(c, c->xdg_surf_id, 0, 12); // xdg_surface.configure(serial)
            out_push_u32(c, ++c->serial);
        } else if (type == WP_FRAME_DONE) {
            // No reader was in flight at send time (e.g. a resize).
            continue;
        } else if (type == WP_EV_MOUSE && m.len >= sizeof(wp_mouse_t) && c->pointer_id && c->surface_id) {
            const wp_mouse_t* ev = (const wp_mouse_t*)m.data;
            uint32_t fx = (uint32_t)(ev->x << 8);
            uint32_t fy = (uint32_t)(ev->y << 8);
            if (ev->kind == WP_MOUSE_LEAVE) {
                if (c->pointer_inside) {
                    emit_event_hdr(c, c->pointer_id, 1, 16); // wl_pointer.leave
                    out_push_u32(c, ++c->serial);
                    out_push_u32(c, c->surface_id);
                    c->pointer_inside = 0;
                }
            } else {
                if (!c->pointer_inside) {
                    emit_event_hdr(c, c->pointer_id, 0, 24); // wl_pointer.enter
                    out_push_u32(c, ++c->serial);
                    out_push_u32(c, c->surface_id);
                    out_push_u32(c, fx);
                    out_push_u32(c, fy);
                    c->pointer_inside = 1;
                }
                if (ev->kind == WP_MOUSE_MOVE) {
                    emit_event_hdr(c, c->pointer_id, 2, 20); // wl_pointer.motion
                    out_push_u32(c, now);
                    out_push_u32(c, fx);
                    out_push_u32(c, fy);
                }
                // Кнопки мыши (BTN_LEFT=272, BTN_RIGHT=273, BTN_MIDDLE=274)
                int32_t diff = ev->buttons ^ c->last_buttons;
                static const uint32_t btn_codes[3] = { 272, 273, 274 };
                for (int b = 0; b < 3; b++) {
                    if (diff & (1 << b)) {
                        emit_event_hdr(c, c->pointer_id, 3, 24); // wl_pointer.button
                        out_push_u32(c, ++c->serial);
                        out_push_u32(c, now);
                        out_push_u32(c, btn_codes[b]);
                        out_push_u32(c, (ev->buttons & (1 << b)) ? 1U : 0U);
                    }
                }
                c->last_buttons = ev->buttons;
            }
            emit_event_hdr(c, c->pointer_id, 5, 8); // wl_pointer.frame
        } else if (type == WP_EV_MOTION && m.len >= sizeof(wp_motion_t)) {
            const wp_motion_t* ev = (const wp_motion_t*)m.data;
            if (c->rel_ptr_id && (ev->dx || ev->dy)) {
                uint64_t utime = (uint64_t)now * 1000ULL;
                emit_event_hdr(c, c->rel_ptr_id, 0, 32); // zwp_relative_pointer_v1.relative_motion
                out_push_u32(c, (uint32_t)(utime >> 32));
                out_push_u32(c, (uint32_t)(utime & 0xFFFFFFFFU));
                out_push_u32(c, (uint32_t)(ev->dx << 8));
                out_push_u32(c, (uint32_t)(ev->dy << 8));
                out_push_u32(c, (uint32_t)(ev->dx << 8));
                out_push_u32(c, (uint32_t)(ev->dy << 8));
            }
            if (c->pointer_id) {
                int32_t diff = ev->buttons ^ c->last_buttons;
                static const uint32_t btn_codes[3] = { 272, 273, 274 };
                for (int b = 0; b < 3; b++) {
                    if (diff & (1 << b)) {
                        emit_event_hdr(c, c->pointer_id, 3, 24);
                        out_push_u32(c, ++c->serial);
                        out_push_u32(c, now);
                        out_push_u32(c, btn_codes[b]);
                        out_push_u32(c, (ev->buttons & (1 << b)) ? 1U : 0U);
                    }
                }
                c->last_buttons = ev->buttons;
                emit_event_hdr(c, c->pointer_id, 5, 8); // wl_pointer.frame
            }
        } else if (type == WP_EV_GRAB && m.len >= sizeof(wp_grab_t) && c->locked_ptr_id) {
            const wp_grab_t* ev = (const wp_grab_t*)m.data;
            emit_event_hdr(c, c->locked_ptr_id, ev->on ? 0 : 1, 8); // locked(0) / unlocked(1)
        } else if (type == WP_EV_SCROLL && m.len >= sizeof(wp_scroll_t) && c->pointer_id) {
            const wp_scroll_t* ev = (const wp_scroll_t*)m.data;
            emit_event_hdr(c, c->pointer_id, 4, 20); // wl_pointer.axis
            out_push_u32(c, now);
            out_push_u32(c, 0); // vertical
            out_push_u32(c, (uint32_t)((ev->clicks * 15) << 8));
            emit_event_hdr(c, c->pointer_id, 5, 8);  // wl_pointer.frame
        } else if (type == WP_EV_FOCUS && m.len >= sizeof(wp_focus_t) && c->keyboard_id && c->surface_id) {
            const wp_focus_t* ev = (const wp_focus_t*)m.data;
            if (ev->focused && !c->kbd_focused) {
                emit_event_hdr(c, c->keyboard_id, 1, 20); // wl_keyboard.enter
                out_push_u32(c, ++c->serial);
                out_push_u32(c, c->surface_id);
                out_push_u32(c, 0); // keys array len = 0
                c->kbd_focused = 1;
            } else if (!ev->focused && c->kbd_focused) {
                emit_event_hdr(c, c->keyboard_id, 2, 16); // wl_keyboard.leave
                out_push_u32(c, ++c->serial);
                out_push_u32(c, c->surface_id);
                c->kbd_focused = 0;
            }
        } else if (type == WP_EV_KEY && m.len >= sizeof(wp_key_t) && c->keyboard_id && c->surface_id) {
            const wp_key_t* ev = (const wp_key_t*)m.data;
            if (!c->kbd_focused) {
                emit_event_hdr(c, c->keyboard_id, 1, 20); // wl_keyboard.enter
                out_push_u32(c, ++c->serial);
                out_push_u32(c, c->surface_id);
                out_push_u32(c, 0);
                c->kbd_focused = 1;
            }
            uint32_t key = scancode_to_evdev(ev->scancode);
            emit_event_hdr(c, c->keyboard_id, 3, 24); // wl_keyboard.key
            out_push_u32(c, ++c->serial);
            out_push_u32(c, now);
            out_push_u32(c, key);
            out_push_u32(c, ev->pressed ? 1U : 0U);
            if (ev->mods != c->last_mods) {
                c->last_mods = ev->mods;
                uint32_t dep = 0;
                uint32_t lck = 0;
                uint32_t grp = 0;
                if (ev->mods & WP_MOD_SHIFT) dep |= 1U;
                if (ev->mods & WP_MOD_CTRL)  dep |= 4U;
                if (ev->mods & WP_MOD_ALT)   dep |= 8U;
                if (ev->mods & WP_MOD_CAPS)  lck |= 2U;
                if (ev->mods & WP_MOD_RU)    grp  = 1U;
                emit_event_hdr(c, c->keyboard_id, 4, 28); // wl_keyboard.modifiers
                out_push_u32(c, ++c->serial);
                out_push_u32(c, dep);
                out_push_u32(c, 0);
                out_push_u32(c, lck);
                out_push_u32(c, grp);
            }
        }
    }
    submit_pending(me, c);
}

int wl_bridge_has_pid(int pid) {
    for (int i = 0; i < WL_MAX_CONNS; i++) {
        if (s_conns[i].used && s_conns[i].pid == pid) return 1;
    }
    return 0;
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
        ipc_send(wl_leader(me), c->desktop_pid, &d, sizeof(d));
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
    wl_spin_lock();
    drain_ack(c);

    for (int i = 0; i < n_shms && c->in_shm_cnt < 16; i++) {
        c->in_shms[c->in_shm_cnt++] = shm_ids[i];
    }

    uint64_t take = len;
    if (c->in_len + take > WL_TX_CAP) take = WL_TX_CAP - c->in_len;
    wl_copy(c->in_buf + c->in_len, data, take);
    c->in_len += (uint32_t)take;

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
    wl_spin_unlock();
    return (int64_t)take;
}

static void wl_check_frame_cb(wl_conn_t* c) {
    if (c->frame_cb_id && (uint32_t)(timer_ticks - c->frame_cb_tick) >= 16U) {
        uint32_t cb = c->frame_cb_id;
        c->frame_cb_id = 0;
        emit_callback_done(c, cb, timer_ticks);
    }
}

int64_t wl_bridge_read(task_t* me, int handle, uint8_t* dst, uint64_t max_len, int nonblock) {
    if (handle < 0 || handle >= WL_MAX_CONNS || !s_conns[handle].used) return -9;
    wl_conn_t* c = &s_conns[handle];

    wl_spin_lock();
    // ВСЕГДА неблокирующе вычитываем свежие WP_EV_KEY/WP_EV_MOUSE из IPC до отдачи out_buf,
    // чтобы клавиши не застревали позади wl_buffer.release!
    pump_desktop_ipc(me, c, 0);
    wl_check_frame_cb(c);
    while (!c->failed && c->out_len == 0 && !nonblock) {
        int has_cb = (c->frame_cb_id != 0);
        wl_spin_unlock();
        if (smp_on_ap() || wl_leader(me) != me) {
            sched_sleep_poll_ms(has_cb ? 4 : 8);
        } else {
            sched_sleep_poll_ms(has_cb ? 12 : 30);
        }
        wl_spin_lock();
        pump_desktop_ipc(me, c, 0);
        wl_check_frame_cb(c);
    }
    if (c->failed) { wl_spin_unlock(); return -32; }
    if (c->out_len == 0) {
        wl_spin_unlock();
        return max_len ? -11 : 0;
    }

    uint32_t n = c->out_len;
    if (n > max_len) n = (uint32_t)max_len;
    wl_copy(dst, c->out_buf, n);
    uint32_t rem = c->out_len - n;
    for (uint32_t i = 0; i < rem; i++) c->out_buf[i] = c->out_buf[n + i];
    c->out_len = rem;
    wl_spin_unlock();
    return (int64_t)n;
}

int wl_bridge_poll(task_t* me, int handle, int timeout_ms) {
    if (handle < 0 || handle >= WL_MAX_CONNS || !s_conns[handle].used) return 0;
    wl_conn_t* c = &s_conns[handle];
    wl_spin_lock();
    wl_check_frame_cb(c);
    pump_desktop_ipc(me, c, 0);
    wl_check_frame_cb(c);
    int ready = c->failed || c->out_len > 0;
    wl_spin_unlock();
    (void)timeout_ms;
    return ready;
}
