#ifndef CONFIG_H
#define CONFIG_H

#include <stdint.h>

// ==================== [ OS System Config ] ====================
#define  OS_NAME            "overOS"
#define  OS_LOWER_NAME      "overos"
#define  OS_ARCH            "x86_64"
#define  OS_VERSION         "0.0.1"

#define  FUN_EDITION        1
#define  DEBUG_MODE         0
#define  BSOD_ENABLED       1
// Intel (7-я серия и новее): порты USB на старте у EHCI ("Smart Auto" в BIOS),
// а мы, как и Linux, перекидываем их на xHCI -- там работают и флешки, и
// USB-клавиатуры с мышами. 0 -- оставить, как раздала прошивка
#define  USB_ROUTE_TO_XHCI  1

// Пределы имён и путей (байт UTF-8, с нулём в конце). Имя — как NAME_MAX в
// Linux (255 байт: русское имя до ~127 букв), путь — с запасом. Раньше имя
// резалось на 63 байтах, путь — на 128: русское имя в полстроки искажалось
// при создании, не находилось при открытии и обрезалось в аргументе запуска.
#define  OV_NAME_MAX        256
#define  OV_PATH_MAX        512
// ==============================================================

#if !FUN_EDITION
#define LOGO_ASCII_ROWS     16
#define LOGO_ASCII_COLS     30

static const char* const logo_ascii[LOGO_ASCII_ROWS] = {
    "           @@@@@@@@           ",
    "           @      @           ",
    "      @@    @@  @@            ",
    "     @@ @@@@@@@@@@@@@         ",
    "      @@@  @@@@@@@@  @@       ",
    "     @@ @@@        @@@ @@     ",
    "    @  @@     @@     @@  @    ",
    "   @@ @       @@       @ @@   ",
    "   @ @@      @@@@      @@ @   ",
    "   @ @@      @  @      @@ @   ",
    "   @ @@       @@       @@ @   ",
    "   @@ @@              @@ @@   ",
    "    @@ @@            @@ @@    ",
    "     @@  @@@      @@@  @@     ",
    "       @@@   @@@@   @@@       ",
    "          @@@@@@@@@@          "
};
#endif

#endif // CONFIG_H