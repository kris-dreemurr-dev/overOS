// igpu_cmd.h — команды GPU Intel Haswell (gen7.5), только формирование слов.
//
// Без регистров и памяти: функция пишет команду в буфер и возвращает число
// слов. Общий для ядра (igpu.c) и стенда на ПК (tools/gpu): стенд складывает
// те же слова в дамп и прогоняет их через декодер Mesa (ovdecode), так что
// формат каждой команды проверяется до запуска на ноутбуке.
#ifndef IGPU_CMD_H
#define IGPU_CMD_H

#include <stdint.h>

#define MI_NOOP             0x00000000u
#define MI_USER_INTERRUPT   0x01000000u
#define MI_BATCH_BUFFER_END 0x05000000u
#define MI_STORE_DW_INDEX   0x10800001u  // MI_INSTR(0x21, 1)
#define MI_FLUSH_DW         0x13000001u  // MI_INSTR(0x26, 1)
#define FLUSH_STORE_INDEX   (1u << 21)
#define FLUSH_OP_STOREDW    (1u << 14)
#define FLUSH_USE_GTT       (1u << 2)
#define XY_COLOR_BLT        0x54300004u  // 2<<29 | 0x50<<22 | ARGB | 6-2
#define XY_SRC_COPY_BLT     0x54F00006u  // 2<<29 | 0x53<<22 | ARGB | 8-2
#define BR13_32BPP          (3u << 24)
#define ROP_PAT             (0xF0u << 16)
#define ROP_SRC             (0xCCu << 16)

#define MI_BATCH_START      0x18800000u  // MI_INSTR(0x31, 0); бит 8 = 0 — адрес в GGTT
#define PIPE_CONTROL        0x7A000003u  // 5 слов
#define PC_CS_STALL         (1u << 20)
#define PC_RT_FLUSH         (1u << 12)
#define PC_DC_FLUSH         (1u << 5)
#define PC_STALL_SCOREBOARD (1u << 1)
#define PC_DEPTH_FLUSH      (1u << 0)
#define PC_STATE_INV        (1u << 2)
#define PC_CONST_INV        (1u << 3)
#define PC_VF_INV           (1u << 4)
#define PC_TEX_INV          (1u << 10)
#define PC_INSTR_INV        (1u << 11)
#define PC_DEPTH_STALL      (1u << 13)

#define HWS_SEQNO           0x30         // слово страницы статуса под номер (как у i915)
#define HWS_SCRATCH         0x80

static inline int cmd_color_blt(uint32_t* p, uint32_t dst, uint32_t pitch,
                                int x, int y, int w, int h, uint32_t argb) {
    p[0] = XY_COLOR_BLT;
    p[1] = BR13_32BPP | ROP_PAT | (pitch & 0xFFFF);
    p[2] = ((uint32_t)y << 16) | (uint32_t)x;
    p[3] = ((uint32_t)(y + h) << 16) | (uint32_t)(x + w);
    p[4] = dst;
    p[5] = argb;
    return 6;
}

static inline int cmd_src_copy(uint32_t* p, uint32_t dst, uint32_t dpitch, int dx, int dy,
                               uint32_t src, uint32_t spitch, int sx, int sy, int w, int h) {
    p[0] = XY_SRC_COPY_BLT;
    p[1] = BR13_32BPP | ROP_SRC | (dpitch & 0xFFFF);
    p[2] = ((uint32_t)dy << 16) | (uint32_t)dx;
    p[3] = ((uint32_t)(dy + h) << 16) | (uint32_t)(dx + w);
    p[4] = dst;
    p[5] = ((uint32_t)sy << 16) | (uint32_t)sx;
    p[6] = spitch & 0xFFFF;
    p[7] = src;
    return 8;
}

// Конец пачки на кольце BCS: сбросить кеши движка, записать номер в
// страницу статуса (последовательность i915 для gen7). 8 слов
static inline int cmd_bcs_seqno(uint32_t* p, uint32_t seq) {
    p[0] = MI_FLUSH_DW | FLUSH_STORE_INDEX | FLUSH_OP_STOREDW;
    p[1] = (HWS_SCRATCH << 2) | FLUSH_USE_GTT;
    p[2] = 0;
    p[3] = MI_NOOP;
    p[4] = MI_STORE_DW_INDEX;
    p[5] = HWS_SEQNO << 2;
    p[6] = seq;
    p[7] = MI_USER_INTERRUPT;
    return 8;
}

// Перед пачкой 3D: сбросить TLB и кеши чтения GPU — состояние, константы,
// вершины, текстуры, шейдеры. Как gen7_render_ring_flush у i915: сначала
// PIPE_CONTROL с ожиданием (обход gen7 перед сбросом кеша состояния), затем
// сброс с ожиданием командного потока и записью в служебное слово (без
// записи сброс TLB на gen7 не работает). Без сброса TLB движок 3D читал и
// писал по старым адресам: буферы программы каждый кадр отображались в окно
// GGTT заново, и текстуры игры читались из чужих страниц, а её глубина
// писалась в чужие страницы (на ноутбуке текстуры «сходили с ума»).
// scratch — адрес в GGTT, куда можно писать 8 байт. 10 слов
#define PC_TLB_INV          (1u << 18)
#define PC_WRITE_IMM        (1u << 14)
#define PC_DEST_GGTT        (1u << 24)
#define PC_POST_TIMESTAMP   (3u << 14)   // post-sync: записать TIMESTAMP по адресу
static inline int cmd_rcs_invalidate(uint32_t* p, uint32_t scratch) {
    p[0] = PIPE_CONTROL;
    p[1] = PC_CS_STALL | PC_STALL_SCOREBOARD;
    p[2] = 0; p[3] = 0; p[4] = 0;
    p[5] = PIPE_CONTROL;
    p[6] = PC_CS_STALL | PC_TLB_INV | PC_STATE_INV | PC_CONST_INV | PC_VF_INV | PC_TEX_INV | PC_INSTR_INV |
           PC_WRITE_IMM | PC_DEST_GGTT;
    p[7] = scratch & ~7u;
    p[8] = 0; p[9] = 0;
    return 10;
}

// Внутри пачки перед 3DSTATE_DEPTH_BUFFER (gen7, как у i965): дождаться
// блока глубины, слить его кеш, снова дождаться. 15 слов
static inline int cmd_depth_stall_flush(uint32_t* p) {
    p[0] = PIPE_CONTROL; p[1] = PC_DEPTH_STALL; p[2] = 0; p[3] = 0; p[4] = 0;
    p[5] = PIPE_CONTROL; p[6] = PC_DEPTH_FLUSH; p[7] = 0; p[8] = 0; p[9] = 0;
    p[10] = PIPE_CONTROL; p[11] = PC_DEPTH_STALL; p[12] = 0; p[13] = 0; p[14] = 0;
    return 15;
}

// Запустить пачку команд из памяти (в GGTT): 2 слова
static inline int cmd_batch_start(uint32_t* p, uint32_t gtt) {
    p[0] = MI_BATCH_START;
    p[1] = gtt;
    return 2;
}

// Конец пачки на кольце 3D (RCS): дождаться пикселей, слить кеш render
// target и глубины в память, записать номер. Первый PIPE_CONTROL со «stall
// at scoreboard» — обход gen7 перед сбросом кеша (так делает i915). 14 слов
// ts_end — адрес в GGTT, куда GPU запишет своё время окончания (8 байт),
// или 0. Время пишет сам сброс кешей: после него всё нарисовано
static inline int cmd_rcs_seqno(uint32_t* p, uint32_t seq, uint32_t ts_end) {
    p[0] = PIPE_CONTROL;
    p[1] = PC_CS_STALL | PC_STALL_SCOREBOARD;
    p[2] = 0; p[3] = 0; p[4] = 0;
    p[5] = PIPE_CONTROL;
    p[6] = PC_CS_STALL | PC_RT_FLUSH | PC_DC_FLUSH | PC_DEPTH_FLUSH | (ts_end ? PC_POST_TIMESTAMP | PC_DEST_GGTT : 0);
    p[7] = ts_end & ~7u; p[8] = 0; p[9] = 0;
    p[10] = MI_STORE_DW_INDEX;
    p[11] = HWS_SEQNO << 2;
    p[12] = seq;
    p[13] = MI_USER_INTERRUPT;
    return 14;
}

// Время GPU (счётчик TIMESTAMP, 80 нс на Haswell) в addr — после того как
// всё до него выполнено: начало пачки. Как запрос времени в OpenGL. 6 слов
static inline int cmd_rcs_timestamp(uint32_t* p, uint32_t addr) {
    p[0] = PIPE_CONTROL;
    p[1] = PC_CS_STALL | PC_POST_TIMESTAMP | PC_DEST_GGTT;
    p[2] = addr & ~7u; p[3] = 0; p[4] = 0;
    p[5] = MI_NOOP;
    return 6;
}

#endif
