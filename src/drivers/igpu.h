#ifndef IGPU_H
#define IGPU_H

#include <stdint.h>

// ---- движок копирования (BLT) встроенной графики Intel Haswell ----
// Отдельный от 3D блок GPU: заливает и копирует прямоугольники сам, по
// командам из кольцевого буфера, пока процессор занят своим. Включается
// только командой «gpu init» / «gpu test» — не при загрузке, пока драйвер
// не проверен на железе.

int  igpu_ready(void);                  // 1 — кольцо BCS работает
int  igpu_init(void);                   // 1 — готово, 0 — нет (причина напечатана)

// Записи GGTT для своих страниц: phys — подряд, pages штук; адрес в GTT
uint32_t igpu_gtt_map(uint64_t phys, uint32_t pages);

// Команды движку; возвращают номер (seqno) или 0, если кольцо не готово
uint32_t igpu_fill(uint32_t dst, uint32_t pitch, int x, int y, int w, int h, uint32_t argb);
uint32_t igpu_copy(uint32_t dst, uint32_t dpitch, int dx, int dy,
                   uint32_t src, uint32_t spitch, int sx, int sy, int w, int h);
int  igpu_wait(uint32_t seqno, int ms); // 1 — выполнено, 0 — зависло (движок выключен)

void igpu_command(const char* args);    // служебная команда ядра «gpu ...»

// ---- рисование на GPU для программ (syscall 148, ov_gpu_* в ovos.h) ----
// Буферы — обычная память программы: ядро проверяет каждую страницу по её
// таблицам (есть, пользовательская, кадр — доступен на запись), на время
// рисования отображает в отдельное окно GGTT, само собирает пачку команд
// (igpu_3d.h, r3d_world_parts) и ждёт GPU. Через GPU программа достаёт только до своей памяти.
typedef struct {
    uint64_t target;          // кадр XRGB8888
    uint64_t verts;           // треугольники: по 3 вершины r3d_wvert_t (64 байта)
    uint64_t tex;             // массив текстур ARGB8888: layers слоёв tw x th подряд
    uint64_t zout;            // float-буфер глубины для программы (zk * 1/w + zb) или 0
    uint64_t parts;           // части кадра r3d_part_t[nparts] или 0 (тогда одна: все ntri, mode)
    uint32_t target_pitch;    // байт в строке кадра, кратно 4
    uint32_t zout_pitch;      // байт в строке zout, кратно 4
    uint16_t w, h;
    uint16_t tw, th;
    uint16_t layers;
    uint16_t mode;            // R3D_OPAQUE / CUTOUT / BLEND / SKY (без parts)
    uint32_t ntri;            // треугольников в буфере вершин
    uint32_t flags;           // IGPU_CLEAR_DEPTH
    uint32_t gpu_us;          // ответ: сколько GPU рисовал
    uint32_t nparts;
    uint32_t map_us;          // ответ: сколько ядро готовило вызов (проверка и отображение памяти, пачка)
    uint32_t gt_mhz;          // ответ: частота GPU в конце кадра
    uint32_t fence;           // ответ: метка пачки (для igpu_user_wait)
} igpu_draw_t;
#define IGPU_CLEAR_DEPTH 1u
#define IGPU_ASYNC       2u   // не ждать GPU: вернуть метку, ждать — igpu_user_wait
#define IGPU_FRONT_CW    4u   // кадр с VS: лицевые грани — по часовой на экране
#define IGPU_PASS_VS     8u   // кадр с VS: диагностический шейдер без констант (позиция как есть, небо пурпурное)
#define IGPU_VID_VS     16u   // кадр с VS: и без буфера вершин — позиция из номера вершины (весь экран)
#define IGPU_NOCLIP     32u   // вместе с IGPU_VID_VS / IGPU_NOVS: отсечение выключено
#define IGPU_NOVS       64u   // кадр с VS: VS выключен, вершина в URB прямо из VF (как у PASS_VS)
_Static_assert(sizeof(igpu_draw_t) == 88, "igpu_draw_t = ov_gpu_draw_t");

int igpu_available(void);               // 1 — можно рисовать (Intel Haswell)
// 0 — нарисовано; -1 нет GPU, -2 неверные параметры или память, -3 нет места,
// -4 GPU завис (движок 3D выключен), -16 GPU занят другой программой
int igpu_user_draw(igpu_draw_t* d, int pid);
void igpu_pid_exit(int pid, uint64_t cr3);   // из обоих путей смерти процесса (sched.c), до освобождения пространства
int64_t igpu_user_wait(uint32_t fence, int ms, int pid);   // >= 0 — мкс GPU, -1 нет метки, -4 завис

// ---- буферы в памяти GPU (syscall 148 op 4 / 5) ----
// Как буфер GEM в Linux: страницы принадлежат ядру, отображены в GGTT
// (пул GTT_BO, ниже окна программ) и в адресное пространство владельца
// (BO_VA_BASE + место в пуле), запись в них видна GPU без вызова ядра. Живут
// между кадрами — сюда кладутся вершины, константы и текстуры, которые
// перестали ходить через процессор. Освобождаются по op 5 или со смертью
// владельца, всегда после того, как GPU закончил всё отправленное
typedef struct {
    uint64_t size;            // байт; округляется вверх до 4 КБ, до 128 МБ
    uint64_t va;              // ответ: адрес буфера в программе
    uint32_t handle;          // ответ: номер буфера для вызовов
    uint32_t pad;
} igpu_bo_t;
_Static_assert(sizeof(igpu_bo_t) == 24, "igpu_bo_t = ov_gpu_bo_t");
// 0 — создан; -1 нет GPU, -2 неверный размер, -3 нет места (пул, память)
int igpu_bo_create(igpu_bo_t* b, int pid, uint64_t cr3);
int64_t igpu_bo_destroy(uint32_t handle, int pid, uint64_t cr3);   // байт освобождено или -2 (не его буфер)

// ---- аппаратный вывод прямоугольника BO на экран Intel через BCS BLT (op 8) ----
typedef struct {
    uint32_t handle;          // handle BO владельца (созданный op 4)
    uint32_t src_pitch;       // шаг источника в байтах (<= 65535)
    int32_t  x, y, w, h;      // прямоугольник копирования (src и dst совпадают)
} igpu_present_t;
_Static_assert(sizeof(igpu_present_t) == 24, "igpu_present_t = 24 bytes");
int igpu_user_present(const igpu_present_t* p, int pid);

// ---- кадр с вершинным шейдером (op 6, igpu_vs.h) ----
typedef struct {
    uint32_t vb;              // буфер вершин (r3d_vsvert_t, 32 байта)
    uint32_t first, count;    // вершины [first, first + count), count кратно 3
    uint32_t cb, cb_off;      // буфер констант и смещение 128 байт этого вызова (кратно 32)
    uint16_t mode;            // R3D_OPAQUE / CUTOUT / BLEND / SKY / ZCLEAR / SKYLAST
    uint16_t cull;            // 1 — отбрасывать задние грани
} igpu_cmd_t;
_Static_assert(sizeof(igpu_cmd_t) == 24, "igpu_cmd_t = ov_gpu_cmd_t");
#define IGPU_MAX_CMDS 1024
typedef struct {
    uint64_t target;          // кадр XRGB8888 — память программы, как у igpu_draw_t
    uint64_t zout;            // float-глубина для программы или 0
    uint64_t cmds;            // igpu_cmd_t[ncmds] — память программы
    uint32_t target_pitch, zout_pitch;
    uint16_t w, h, tw, th;
    uint16_t layers, pad0;
    uint32_t tex, tex_off;    // массив текстур: буфер GPU и смещение (кратно 4096)
    uint32_t ncmds, flags;    // IGPU_CLEAR_DEPTH, IGPU_ASYNC
    uint32_t gpu_us, map_us, gt_mhz, fence;   // ответы, как у igpu_draw_t
    uint32_t pad1;
} igpu_frame_t;
_Static_assert(sizeof(igpu_frame_t) == 80, "igpu_frame_t = ov_gpu_frame_t");
// Ответы как у igpu_user_draw; -3 ещё и «вызовы не влезли в пачку»
int igpu_user_frame(igpu_frame_t* f, int pid);

// ---- глубина кадра для программы (op 7) ----
// Вместо второго выхода шейдера (zout стоил на ноутбуке 2–3 раза больше всей
// остальной работы пикселя) программа после кадра забирает из z-буфера ядра
// только нужный прямоугольник. Ядро само раскладывает Y-тайлы (128 байт x 32
// строки) в строки float — значения как их записал GPU (глубина 0..1).
// swz — перемешивание адресов (bit 6 ^= bit 9): 0 — как определит ядро,
// 1 — нет, 2 — есть (для проверки в gputest)
typedef struct {
    uint64_t out;             // float: h строк по pitch байт — память программы (запись)
    uint32_t pitch;
    uint16_t x, y, w, h;      // прямоугольник в пикселях кадра
    uint16_t swz, pad;
    uint32_t used;            // ответ: какое перемешивание взято (1 / 2)
    uint32_t arb, tilectl;    // ответ: ARB_MODE и TILECTL — по ним ядро решает
    uint32_t pad2;
} igpu_zread_t;
_Static_assert(sizeof(igpu_zread_t) == 40, "igpu_zread_t = ov_gpu_zread_t");
// 0 — прочитано; -1 — нет GPU или последним рисовал не этот процесс,
// -2 — прямоугольник или буфер не те, -16 — GPU занят
int igpu_user_zread(igpu_zread_t* z, int pid);

// ---- загрузка GPU для диспетчера задач (syscall 148 op 3) ----
// Время 3D-движка по меткам времени самого GPU: всего с загрузки и по
// процессам — как «ГП» в диспетчере задач Windows. Проценты программа
// считает сама: прирост за интервал / длина интервала
typedef struct {
    int32_t  pid;
    uint32_t pad;
    uint64_t busy_us;
} igpu_proc_t;
#define IGPU_STAT_PROCS 16
typedef struct {
    uint64_t busy_us;         // сколько 3D-движок выполнял пачки с загрузки, мкс
    uint32_t present;         // 1 — встроенная графика Intel Haswell под нашим драйвером
    uint16_t device, gt;      // номер устройства PCI (0x0A16 — HD 4400) и уровень GT
    uint32_t mhz, min_mhz, max_mhz;   // частота сейчас (0 — GPU спит, его ещё не будили) и пределы
    uint32_t nproc;
    igpu_proc_t proc[IGPU_STAT_PROCS];
} igpu_stats_t;
_Static_assert(sizeof(igpu_stats_t) == 288, "igpu_stats_t = ov_gpu_stats_t");
void igpu_stats(igpu_stats_t* out);
// Частота GT: на время рисования — максимум, после секунды простоя — минимум
// (иначе GPU так и стоит на 200 МГц: BIOS включил аппаратное управление, но
// отвечать на его запросы должен драйвер). Вызывать раз в полсекунды
void igpu_tick(void);

#endif
