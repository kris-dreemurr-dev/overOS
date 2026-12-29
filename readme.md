# overOS (x86_64 Bare-Metal Operating System)

```
                          ___   ____  
  ___ __   __ ___  _ __  / _ \ / ___| 
 / _ \\ \ / // _ \| '__|| | | |\___ \ 
| (_) |\ V /|  __/| |   | |_| | ___) |
 \___/  \_/  \___||_|    \___/ |____/ 

```

[![Arch](https://img.shields.io/badge/Architecture-x86__64%20Long%20Mode-blue.svg)](https://github.com/kris-dreemurr-dev/overOS)
[![Memory](https://img.shields.io/badge/Kernel-Higher--Half%20(0xFFFFFFFF80000000)-green.svg)](https://github.com/kris-dreemurr-dev/overOS)
[![ABI](https://img.shields.io/badge/Linux%20ABI-ELF64%20PIE%20%2B%20ld.so%20%2B%20Wayland-purple.svg)](https://github.com/kris-dreemurr-dev/overOS)
[![Ring](https://img.shields.io/badge/Security-Ring%203%20%7C%20UNIX%20DAC-orange.svg)](https://github.com/kris-dreemurr-dev/overOS)
[![FS](https://img.shields.io/badge/Storage-FAT32%20LFN%20%7C%20USB%20EHCI%20%2B%20xHCI-lightgrey.svg)](https://github.com/kris-dreemurr-dev/overOS)

**overOS** — 64-битная модульная операционная система для `x86_64`, написанная с нуля на C99/C++ и NASM. Загружается на реальном железе и в QEMU собственным двухстадийным загрузчиком из FAT32 (образ по умолчанию **1024 МБ**), работает в higher-half виртуальном пространстве, аппаратно изолирует процессы (Ring 3), поддерживает SMP-рабочие ядра, USB 2.0/3.0 (EHCI + xHCI, накопители и HID), аппаратный 3D-движок Intel Haswell (`igpu.c`), перезагружаемые сетевой и аудио-драйверы (`.drv`), браузер `overWeb` с TLS 1.2 (BearSSL), собственный 3D-воксельный движок `overCraft`, композитор рабочего стола в духе Wayland и **слой совместимости Linux x86_64 ELF64 / POSIX ABI** (включая `ld-linux-x86-64.so.2`, `libc.so.6` и мост бинарного протокола Wayland).

---

## 1. Архитектура и слои системы

| Слой | Что это | Ring |
| :--- | :--- | :---: |
| `kernel.bin` | Монолитное ядро: PMM/VMM, планировщик, SMP, сисколлы (`int 0x80` + `syscall`), Linux/POSIX ABI, Wayland-мост, TTY, VFS, драйверы | 0 |
| `.sys` (SREL, `DSYS`) | Подгружаемые модули ядра (`redactor.sys`, `mc.sys`, `memedit.sys`, `cloak.sys`), доступ к ядру через `devos_api_t` | 0 |
| `.drv` (`/drivers/*.drv`) | Перезагружаемые драйверы ядра: `net.drv` (RTL8139/RTL8168, DHCP/ARP/UDP/TCP, `ovlink`) и `audio.drv` (Intel HDA) | 0 |
| `.prg` (DPRG) | Нативные приложения overOS в Ring 3, база `0x4000000000` (`/sys/login.prg`, `/sys/sh.prg`, `desktop.prg` и др.) | 3 |
| `.ll` (DLIB, `/lib/*.ll`) | Разделяемые библиотеки overOS (`libc.ll`, `libm.ll`, `ffmpeg.ll`, `libgfx.ll`, `libui.ll`) | 3 |
| **Linux ELF64** (`.elf`) | Нативные Linux x86_64 бинарники (`ET_EXEC`, `static-pie`, динамические с `PT_INTERP` → `/lib64/ld-linux-x86-64.so.2`) | 3 |

---

## 2. Основные подсистемы

### 2.1. Загрузка и память
* **Two-Stage MBR + FAT32 загрузчик** ([src/boot/](src/boot)): Stage 1 читает Stage 2 (Unreal Mode + FAT32), загружает `/sys/KERNEL.BIN` в `0x100000`, автоматически выбирает VBE LFB-режим по EDID монитора (с TUI-меню по нажатию клавиши) и передаёт управление в 64-битный Long Mode ([entry_kernel.asm](src/boot/entry_kernel.asm)).
* **Higher-Half + Direct Physical Map:** образ ядра — `0xFFFFFFFF80000000`, прямое окно всей ОЗУ — `0xFFFF800000000000` (2 МБ страницы, до 64 ГБ), процессы Ring 3 живут выше 4 ГБ (`0x4000000000`..`0x7FFFFFFF0000`).
* **PMM / VMM** ([src/memory/](src/memory)): битовая карта физических фреймов (до 32 ГБ ОЗУ по `E820`), 4-уровневый пейджинг, per-process `PML4`, `brk` с ростом и сжатием, анонимный и **файловый `mmap` с `MAP_FIXED`**, разделяемая память (`shm_*` по `0x500000000000`).

### 2.2. Планировщик, SMP и изоляция
* Вытесняющий Round-Robin на тиках PIT (1000 Гц, квант 20 мс), 64 КБ ядерный стек на процесс (`TSS.RSP0`), сохранение FPU/SSE/AVX (`FXSAVE`/`XSAVE`) и **per-task TLS (`IA32_FS_BASE`, MSR `0xC0000100`)** при переключении контекста ([sched.c](src/kernel/sched.c)).
* **SMP-рабочие ядра** ([smp.c](src/kernel/smp.c), [ap_boot.asm](src/asm/ap_boot.asm)): подъём AP-ядер через `INIT-SIPI-SIPI` в Long Mode и исполнение вычислительных задач Ring 3 на рабочих ядрах (используется в `overCraft`, `overMark`, `smptest`).
* **UNIX DAC:** `/etc/passwd`, `/etc/group`, `/etc/shadow` (`$ov$salt$sha256`), `/etc/perms` для FAT32, `sudo` через группу `wheel`, блокировка `root` после OOBE.

### 2.3. Слой совместимости Linux x86_64 ELF64 / POSIX ABI
Реализован в [prog_loader.c](src/kernel/prog_loader.c), [user_mode.c](src/kernel/user_mode.c), [linux_abi.c](src/kernel/linux_abi.c) и [linux_wayland.c](src/kernel/linux_wayland.c):
* **Аппаратный `syscall`:** настроены MSR `EFER.SCE`, `STAR`, `LSTAR` (`linux_syscall_entry`) и `FMASK`.
* **Загрузчик ELF64:** поддерживает `ET_EXEC`, `static-pie` (`ET_DYN` + `DT_RELA` `R_X86_64_RELATIVE`) и **динамические ELF с `PT_INTERP`** (`/lib64/ld-linux-x86-64.so.2` грузится в `0x440000000000`), формирует стек System V AMD64 (`argc`, `argv`, `envp`, `auxv` с `AT_BASE`, `AT_PHDR`, `AT_ENTRY`, `AT_PAGESZ`, `AT_RANDOM`).
* **Системные вызовы Linux x86_64:** `read`, `write`, `writev`, `pread64`, `open`/`openat`, `close`, `stat`/`lstat`/`fstat`/`newfstatat` (с реальными `st_size` и `st_ino`), `lseek`, `ioctl`, `access`/`faccessat`, `readlink`/`readlinkat` (`/proc/self/exe`), `brk`, `mmap` (анонимный, `memfd`, **файловый + `MAP_FIXED`**), `mprotect`, `munmap`, `dup`/`dup2`/`dup3`, `fcntl`, `pipe`/`pipe2`, `eventfd`/`eventfd2`, `poll`, `epoll_create1`/`epoll_ctl`/`epoll_wait`/`epoll_pwait`, `futex` (базовый), `arch_prctl` (`ARCH_SET_FS`/`ARCH_GET_FS`), `uname`, `getcwd`, `getpid`/`getuid`/`getgid`, `clock_gettime`, `nanosleep`, `getrandom`, `memfd_create`, `ftruncate`, `socket(AF_UNIX)`/`connect`/`sendmsg`/`recvmsg` (`SCM_RIGHTS`), `rt_sigaction`/`rt_sigprocmask`, `exit`/`exit_group`.
* **Мост Wayland ↔ `desktop.prg`:** Linux-программа подключается к UNIX-сокету `$XDG_RUNTIME_DIR/$WAYLAND_DISPLAY` и говорит по стандартному бинарному протоколу Wayland (`wl_display`, `wl_registry`, `wl_compositor`, `wl_shm`, `wl_shm_pool`, `wl_surface`, `xdg_wm_base`, `xdg_surface`, `xdg_toplevel`), а ядро транслирует это напрямую в IPC/SHM окна `desktop.prg`.
* **Проверено на реальных бинарниках Linux (CachyOS):**
  * Нетронутый динамический `/usr/bin/uname -a` через `/lib64/ld-linux-x86-64.so.2` + `/usr/lib/libc.so.6`.
  * Нетронутый `static-pie` `/usr/bin/sln` из GNU glibc.
  * Общие бинарники в [src/posix_apps/](src/posix_apps) (`posix_hello.elf` и GUI-окно с зелёным треугольником `green_triangle.elf`), запускающиеся **байт-в-байт одинаково на Linux и на overOS**.

### 2.4. Драйверы и железо
* **USB:** EHCI (USB 2.0) и xHCI (USB 3.0) — накопители (MSC/BOT/SCSI) с горячим подключением в `/media/<метка>` и HID-клавиатуры/мыши ([src/drivers/usb/](src/drivers/usb)).
* **Графика:** VBE LFB (32 bpp, write-combining, грязные прямоугольники) + нативный драйвер **Intel Haswell Gen7 iGPU** ([igpu.c](src/drivers/igpu.c): forcewake, GGTT, BCS blitter и RCS 3D-конвейер).
* **Сеть и звук:** перезагружаемые `/drivers/net.drv` (Realtek RTL8139/RTL8168, DHCP/ARP/ICMP/UDP/TCP, агент `ovlink`) и `/drivers/audio.drv` (Intel HDA с микшированием потоков), плюс экспериментальный Wi-Fi Atheros AR9565 ([ath9k.c](src/drivers/wifi/ath9k.c), пассивный приём).
* **ФС и VFS:** FAT32 с длинными именами (LFN UTF-16 ↔ UTF-8), VFS до 64 дескрипторов на процесс, `devfs` (`/dev/tty`, `/dev/fb0`, `/dev/null`, `/dev/zero`, `/dev/memory`), 6 виртуальных консолей (`Alt+F1..F6`) и псевдотерминалы (`pty_*`).

### 2.5. Графическая среда, библиотеки и приложения
* **Композитор `desktop.prg`** ([src/files/progs/Desktop/](src/files/progs/Desktop)): окна вне ядра через IPC + SHM ([wproto.h](src/libs/common/wproto.h)), стиль Breeze, экран входа (greeter), док, уведомления, запуск `.prg` и `.elf`.
* **Библиотеки ([src/libs/](src/libs)):** `libc.ll`, `libm.ll`, **`ffmpeg.ll`** (настоящий FFmpeg 7.1), `libgfx.ll` (PNG/BMP/TTF/SVG), `libui.ll` (immediate-mode тулкит), а также `bearssl` (TLS 1.2), `tinygl`, `opengl`, `cxxrt`.
* **Приложения и игры ([src/files/progs/](src/files/progs)):**
  * `overWeb` — веб-браузер (litehtml + Duktape JS + BearSSL TLS 1.2);
  * `overCraft` — 3D-воксельная игра с AVX2/iGPU-рендерером и крафтом;
  * `overFiles`, `overPlayer`, `overImages`, `overTerm`, `overTask`, `overSettings`, `overInfo`, `overMark`, `overPaint`, `overHex`, `overAsm`, `ovdrv`, `notepad`;
  * `redactor.sys` — встроенная TUI IDE + однопроходный компилятор Си (JIT / `.PRG` / `.SYS`);
  * порты DOOM, Quake / Quake 2 / Quake 3 (`q3Arena`), Half-Life.

---

## 3. Структура репозитория

```text
├── build/                 # Артефакты сборки и образ диска build/os.img (1024 МБ)
├── tools/                 # Упаковщики (elf2prg.py, elf2sys.py, elf2ll.py, mkusers.py, build_ffmpeg.sh, installer_gui.py)
├── linker.ld / user.ld    # Линкер-скрипты ядра и нативных программ
├── Makefile               # Главный сценарий сборки и запуска QEMU
└── src/
    ├── asm/               # crt0, interrupts, switch, ap_boot
    ├── boot/              # Stage 1 MBR, Stage 2 FAT32/VBE, entry_kernel
    ├── cmd_bin/           # Системные .elf утилиты (dmesg, free, uname, uptime)
    ├── posix_apps/        # Общие Linux/overOS POSIX ELF (posix_hello.elf, green_triangle.elf)
    ├── drivers/           # PCI, ACPI, display, igpu (Haswell 3D), HDA, Ethernet, USB (EHCI/xHCI), Wi-Fi (ath9k)
    ├── fs/                # FAT32 LFN, mount, VFS, devfs
    ├── kernel/            # main, sched, smp, user_mode, linux_abi, linux_wayland, prog_loader, ipc, tty, users, bsod
    ├── libs/              # libc, libm, libgfx, libui, ffmpeg, bearssl, tinygl, opengl, cxxrt
    ├── memory/            # PMM и VMM
    ├── modules/           # Модули Ring 0 (.sys) и драйверы (.drv: net_drv, audio_drv)
    ├── programs/          # Консольные программы Ring 3 (.prg: sh, login, drvman, ifconfig, lsmod, тесты)
    └── files/             # Графические приложения, игры, иконки, шрифты, медиа
```

---

## 4. Сборка и запуск

### Зависимости
```bash
# Arch Linux / CachyOS
sudo pacman -S base-devel gcc nasm mtools dosfstools qemu-system-x86 python

# Ubuntu / Debian
sudo apt install build-essential gcc nasm mtools dosfstools qemu-system-x86 python3
```

### Основные команды
```bash
make                                  # собрать образ build/os.img (1024 МБ FAT32)
make OS_USER=kris OS_PASS=1234        # собрать образ с готовым администратором (без OOBE)
make run                              # запустить overOS в QEMU (KVM, USB EHCI, HDA, VGA)
make run-web                          # запустить с пробросом сети RTL8139 для overWeb
make -C src/posix_apps                # пересобрать общие Linux/overOS ELF-примеры
make install                          # записать образ на реальную USB-флешку (Legacy BIOS / CSM)
```

---

## 5. Текущий статус и дорожная карта

**Реализовано:** higher-half x86_64 ядро, Ring 3, вытесняющая многозадачность, per-task TLS (`FS_BASE`), AP-ядра SMP, UNIX DAC + OOBE, USB 2/3 (EHCI/xHCI), FAT32 LFN + hot-plug, Intel Haswell 3D iGPU, перезагружаемые `net.drv`/`audio.drv`, Wayland-подобный композитор, FFmpeg 7.1, браузер `overWeb`, `overCraft`, а также **Linux x86_64 ELF64** (static-PIE + динамический `PT_INTERP` / `ld-linux-x86-64.so.2` + файловый `mmap` + многопоточность `clone`/`futex` + POSIX `AF_INET` TCP/UDP-сокеты + интерактивный Wayland-мост `wl_seat`/`wl_output`).

**Следующие этапы развития:**
* **Настоящий Telegram-клиент (`overGram`):** нативный MTProto 2.0 клиент (RSA-2048 + DH-2048 + AES-256-IGE на BearSSL, вход по реальному QR-коду `auth.exportLoginToken`, миграция DC, чаты и отправка сообщений) — единый POSIX ELF для CachyOS и overOS.
* **Опциональные файловые системы (`ext2` / `btrfs`):** поддержка нативных POSIX-ФС с симлинками и правами в inode (выбираются опционально при установке).
* **3 режима сборки и загрузки с USB-флешки:**
  1. **Live-установщик в ОЗУ:** система на FAT32 полностью копируется в RAM и запускает установщик — выбор целевой ФС (`FAT32` / `ext2` / `btrfs`), размера раздела и состава пакетов (ядро, драйверы, desktop, DOOM/Quake/игры — ненужное исключается на этапе установки), распаковка на диск и переход к первоначальной настройке (OOBE).
  2. **Только первоначальная настройка (OOBE):** уже реализовано (сборка без `OS_USER`).
  3. **Готовая преднастроенная ОС:** чистый образ с заданными параметрами сразу при сборке (например, часовой пояс `Moscow`, пользователь `admin`, пароль `123`).
* **Накопители и загрузка:** драйверы NVMe / SATA AHCI и поддержка UEFI-загрузки (помимо Legacy BIOS / CSM).
