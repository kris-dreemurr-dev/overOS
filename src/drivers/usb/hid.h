#ifndef USB_HID_H
#define USB_HID_H
// hid.h — USB-клавиатуры и мыши (класс HID, «загрузочный» протокол).
//
// Контроллер (xhci-hid.c) приносит готовые отчёты сюда из прерывания таймера;
// здесь они превращаются в то, что система и так понимает: клавиатура — в
// скан-коды набора 1 (как от PS/2), мышь — в движения и кнопки. Всё это
// копится в кольце и разбирается в ps2_hw_service (usb_hid_drain) — там же,
// где байты PS/2, так что для TTY, композитора и игр USB-клавиатура ничем не
// отличается от встроенной. Повтор зажатой клавиши (у USB его нет) — тоже здесь.

#include <stdint.h>

#define HID_KBD_MAX 4

int  hid_kbd_alloc(void);                                  // номер клавиатуры или -1
void hid_kbd_free(int kb);                                 // отключили: отпустить её клавиши
void hid_kbd_report(int kb, const uint8_t* r, int len);   // 8 байт загрузочного отчёта
void hid_mouse_report(const uint8_t* r, int len);          // кнопки, dx, dy, [колесо]

// Где поля мыши лежат в её отчёте (в битах от начала данных, после Report ID).
// Загрузочный отчёт колеса не содержит вовсе — по стандарту это три байта, и
// большинство мышей в этом режиме колесо просто не присылают. Колесо есть
// только в обычном (report) протоколе, а его вид описывает дескриптор отчёта.
typedef struct {
    uint8_t  ok, report_id;          // report_id 0 — отчёты без номера
    uint16_t btn_off, btn_cnt;
    uint16_t x_off, y_off, w_off, pan_off;
    uint8_t  x_size, y_size, w_size, pan_size;   // 0 — поля нет
    uint8_t  x_sign, y_sign, w_sign, pan_sign;
} hid_mouse_layout_t;

// Разобрать дескриптор отчёта (GET_DESCRIPTOR 0x22): 1 — нашлись X и Y
int  hid_parse_mouse(const uint8_t* d, int len, hid_mouse_layout_t* out);
void hid_mouse_report_ex(const hid_mouse_layout_t* l, const uint8_t* r, int len);
void hid_mouse_count(int delta);

// Из прерывания таймера (1 мс): опрос контроллеров и повтор клавиш
void usb_hid_tick(void);
// Из ps2_hw_service: отдать накопленное клавиатуре и мыши ядра
void usb_hid_drain(void);
// Для lsusb
void usb_hid_counts(int* kbds, int* mice);

#endif
