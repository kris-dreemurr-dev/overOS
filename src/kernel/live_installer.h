#ifndef LIVE_INSTALLER_H
#define LIVE_INSTALLER_H

// Если загрузились с Live-флешки (/etc/live_installer):
// копирует образ системы (/install/sysroot.ovr) полностью в ОЗУ,
// запускает интерактивный установщик (выбор ФС: FAT32 / ext2 / btrfs,
// размера раздела и пакетов), форматирует, распаковывает и передаёт
// управление первоначальной настройке (OOBE).
// Возвращает 1, если установка была выполнена, 0 — обычная загрузка.
int live_installer_check_and_run(void);

#endif
