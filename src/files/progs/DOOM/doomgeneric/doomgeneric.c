#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "m_argv.h"
#include "doomgeneric.h"

#ifndef LINUX_LAN_CLIENT
#include "ovos.h"
#endif

pixel_t* DG_ScreenBuffer = NULL;

void M_FindResponseFile(void);
void D_DoomMain (void);
void doomgeneric_Create(int argc, char **argv);
void doomgeneric_Tick(void);

#ifndef LINUX_LAN_CLIENT
extern void wad_reset(void);

static int file_exists_overos(const char *path) {
    int fd = ov_open(path, 0);
    if (fd >= 0) {
        ov_close(fd);
        return 1;
    }
    return 0;
}

int main(void) {
    // Чистим структуру перед стартом
    wad_reset();
    ov_chdir("/programs/DOOM");

    static char argbuf[128];
    argbuf[0] = '\0';
    ov_get_arg(argbuf, sizeof(argbuf));

    // Определяем IWAD: явный аргумент или автовыбор (DOOM2 / Final DOOM / DOOM / DOOM1)
    const char *iwad = NULL;
    int is_doom2 = 0;

    // Токенизируем аргументы из ov_get_arg
    static char *tokens[16];
    int ntok = 0;
    char *p = argbuf;
    while (*p && ntok < 16) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        tokens[ntok++] = p;
        while (*p && *p != ' ' && *p != '\t') p++;
        if (*p) *p++ = '\0';
    }

    int mode_lanhost = 0;
    int mode_coop = 0;
    const char *connect_ip = NULL;

    for (int i = 0; i < ntok; i++) {
        if (strcmp(tokens[i], "lanhost") == 0) { mode_lanhost = 1; }
        else if (strcmp(tokens[i], "coop") == 0) { mode_coop = 1; }
        else if (strcmp(tokens[i], "connect") == 0 && i + 1 < ntok) { connect_ip = tokens[++i]; }
        else if (strcmp(tokens[i], "doom2") == 0) { iwad = "DOOM2.WAD"; is_doom2 = 1; }
        else if (strcmp(tokens[i], "tnt") == 0) { iwad = "TNT.WAD"; is_doom2 = 1; }
        else if (strcmp(tokens[i], "plutonia") == 0) { iwad = "PLUTONIA.WAD"; is_doom2 = 1; }
        else if (strcmp(tokens[i], "doom") == 0) { iwad = "DOOM.WAD"; is_doom2 = 0; }
        else if (strcmp(tokens[i], "doom1") == 0) { iwad = "DOOM1.WAD"; is_doom2 = 0; }
    }

    if (!iwad) {
        if (file_exists_overos("DOOM2.WAD"))         { iwad = "DOOM2.WAD"; is_doom2 = 1; }
        else if (file_exists_overos("TNT.WAD"))      { iwad = "TNT.WAD"; is_doom2 = 1; }
        else if (file_exists_overos("PLUTONIA.WAD")) { iwad = "PLUTONIA.WAD"; is_doom2 = 1; }
        else if (file_exists_overos("DOOM.WAD"))     { iwad = "DOOM.WAD"; is_doom2 = 0; }
        else                                         { iwad = "DOOM1.WAD"; is_doom2 = 0; }
    }

    static char *argv[20];
    int argc = 0;
    argv[argc++] = "doom";
    argv[argc++] = "-iwad";
    argv[argc++] = (char *)iwad;

    if (mode_lanhost || mode_coop) {
        argv[argc++] = "-lanhost";
        if (mode_lanhost) argv[argc++] = "-deathmatch";
        argv[argc++] = "-warp";
        if (is_doom2) {
            argv[argc++] = "1";
        } else {
            argv[argc++] = "1";
            argv[argc++] = "1";
        }
    } else if (connect_ip) {
        argv[argc++] = "-connect";
        argv[argc++] = (char *)connect_ip;
    }
    argv[argc] = 0;

    doomgeneric_Create(argc, argv);

    __asm__ volatile ("int $0x80" : : "a"(5), "b"(0x00000000) : "memory");
    while (1) {
        doomgeneric_Tick();
    }

    return 0;
}
#endif

void doomgeneric_Create(int argc, char **argv)
{
    myargc = argc;
    myargv = argv;

    M_FindResponseFile();
    DG_ScreenBuffer = malloc(DOOMGENERIC_RESX * DOOMGENERIC_RESY * 4);
    DG_Init();
    D_DoomMain ();
}
