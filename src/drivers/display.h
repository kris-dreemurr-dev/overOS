#ifndef DISPLAY_H
#define DISPLAY_H

#include <stdint.h>

void intel_set_backlight(int percent, int silent);

// ---- смена разрешения на лету (без VBE и без перезагрузки) ----
// Кто умеет менять режим, после того как загрузчик поставил свой
#define DISP_NONE  0              // только VBE: новый режим — со следующей загрузки
#define DISP_BOCHS 1              // QEMU/Bochs/VirtualBox: регистры DISPI
#define DISP_INTEL 2              // Intel Haswell/Broadwell: pipe + panel fitter

// Найти, кто выводит загрузочный кадр (lfb_phys), и проверить, что его
// состояние то, которое мы понимаем. Только чтение, в устройство не пишет.
int  display_init(uint32_t lfb_phys, int w, int h, int pitch);
int  display_kind(void);
const char* display_kind_name(void);
// Самый большой режим, который можно поставить на лету: не больше
// загрузочного (под него выделены буферы консолей и отображение кадра)
void display_limits(uint16_t* max_w, uint16_t* max_h, uint16_t* panel_w, uint16_t* panel_h);
// Перевести железо в w x h (32 бит); *pitch — новый шаг строки.
// 0 — готово, -1 — драйвера нет, -2 — размер не годится, -3 — железо не приняло
int  display_hw_set(int w, int h, int* pitch);

// ---- аппаратный курсор (плоскость курсора Intel) ----
// Картинку 64x64 ARGB даёт композитор, позицию ядро пишет само при каждом
// шаге мыши — курсор не ждёт кадра композитора. Виден, только пока на экране
// TTY того, кто его поставил (рабочий стол), и пока тот жив.
int  display_cursor_available(void);              // 1 — есть и не выключен
int  display_cursor_set_image(const uint32_t* argb64, int hot_x, int hot_y, int owner_pid, int owner_tty);
void display_cursor_show(int on);
void display_cursor_moved(int x, int y);          // из обработчика мыши
void display_cursor_refresh(void);                // сменился TTY на экране
void display_cursor_pid_exit(int pid);
void display_cursor_enable(int on);               // команда hwcursor on|off
int  display_cursor_enabled(void);

#endif
