// overos_stubs.c — недостающие libc/math/Hunk/stub-функции для Yamagi Quake II
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <math.h>
#include <time.h>
#include "ovos.h"
#include "yquake2/src/common/header/common.h"
#include "yquake2/src/client/header/client.h"
#include "yquake2/src/client/vid/header/ref.h"
#include "yquake2/src/client/vid/header/vid.h"

// --- Глобалы, которые ищет cl_input ---
unsigned sys_frame_time = 0;

cvar_t* freelook   = NULL;
cvar_t* lookstrafe = NULL;
cvar_t* m_pitch    = NULL;
cvar_t* gyro_mode  = NULL;
cvar_t* joy_layout = NULL;
int     joy_altselector_pressed = 0;
int     joy_current_lbls = 0;
int     show_gamepad = 0;
int     show_gyro    = 0;
int     show_haptic  = 0;
int     japanese_confirm = 0;

// --- Hunk (выделение памяти моделей/карт через malloc) ---
static uint8_t* s_hunk_base = NULL;
static int      s_hunk_cur  = 0;
static int      s_hunk_max  = 0;

void* Hunk_Begin(int maxsize) {
    s_hunk_max  = maxsize + 4096;
    s_hunk_cur  = 0;
    s_hunk_base = (uint8_t*)calloc(1, (size_t)s_hunk_max);
    return s_hunk_base;
}
void* Hunk_Alloc(int size) {
    size = (size + 31) & ~31;
    if (!s_hunk_base || s_hunk_cur + size > s_hunk_max) return calloc(1, (size_t)size);
    void* p = s_hunk_base + s_hunk_cur;
    s_hunk_cur += size;
    return p;
}
int Hunk_End(void) { return s_hunk_cur; }
void Hunk_Free(void* base) { if (base) free(base); }

// --- Недостающая математика (float обёртки поверх double из mini_libc.c) ---
float sinf(float x)  { return (float)sin((double)x); }
float cosf(float x)  { return (float)cos((double)x); }
float tanf(float x)  { return (float)tan((double)x); }
float atanf(float x) { return (float)atan((double)x); }
float sqrtf(float x) { return (float)sqrt((double)x); }
double round(double x) { return (x >= 0.0) ? floor(x + 0.5) : ceil(x - 0.5); }
double fmod(double x, double y) {
    if (y == 0.0) return 0.0;
    double q = (x / y);
    q = (q >= 0.0) ? floor(q) : ceil(q);
    return x - q * y;
}
double acos(double x) {
    if (x <= -1.0) return 3.14159265358979323846;
    if (x >=  1.0) return 0.0;
    return atan2(sqrt(1.0 - x * x), x);
}
double log10(double x) {
    if (x <= 0.0) return 0.0;
    int e = 0;
    double m = frexp(x, &e);
    double y = (m - 1.0) / (m + 1.0);
    double ln_m = 2.0 * (y + (y*y*y)/3.0 + (y*y*y*y*y)/5.0);
    return (ln_m + (double)e * 0.6931471805599453) * 0.4342944819032518;
}
double frexp(double x, int *exp) {
    int e = 0;
    if (x != 0.0) {
        double ax = x < 0 ? -x : x;
        while (ax >= 1.0) { ax *= 0.5; e++; }
        while (ax <  0.5) { ax *= 2.0; e--; }
        x = (x < 0) ? -ax : ax;
    }
    if (exp) *exp = e;
    return x;
}

// --- Недостающие функции libc / POSIX ---
int memcmp(const void* a, const void* b, size_t n) {
    const uint8_t* p = (const uint8_t*)a;
    const uint8_t* q = (const uint8_t*)b;
    for (size_t i = 0; i < n; i++) {
        if (p[i] != q[i]) return (int)p[i] - (int)q[i];
    }
    return 0;
}

char* strncat(char* dst, const char* src, size_t n) {
    char* d = dst;
    while (*d) d++;
    while (n-- && *src) *d++ = *src++;
    *d = '\0';
    return dst;
}

char* strtok(char* str, const char* delim) {
    static char* saved = NULL;
    if (str) saved = str;
    if (!saved) return NULL;
    while (*saved && strchr(delim, *saved)) saved++;
    if (!*saved) { saved = NULL; return NULL; }
    char* start = saved;
    while (*saved && !strchr(delim, *saved)) saved++;
    if (*saved) *saved++ = '\0';
    else saved = NULL;
    return start;
}

static int32_t s_tolower_tbl[384];
static const int32_t* s_tolower_ptr = NULL;
const int32_t** __ctype_tolower_loc(void) {
    if (!s_tolower_ptr) {
        for (int i = -128; i < 256; i++) {
            s_tolower_tbl[i + 128] = (i >= 'A' && i <= 'Z') ? (i + 32) : i;
        }
        s_tolower_ptr = &s_tolower_tbl[128];
    }
    return &s_tolower_ptr;
}

char* __xpg_basename(char* path) {
    if (!path || !*path) return ".";
    char* s = strrchr(path, '/');
    return s ? (s + 1) : path;
}

int ferror(FILE* f) { (void)f; return 0; }
int ungetc(int c, FILE* f) { if (f) fseek(f, -1, SEEK_CUR); return c; }
int fputs(const char* s, FILE* f) { return (int)fwrite(s, 1, strlen(s), f); }
char* fgets(char* s, int size, FILE* f) {
    if (!s || size <= 0 || !f) return NULL;
    int i = 0;
    while (i < size - 1) {
        char c;
        if (fread(&c, 1, 1, f) != 1) break;
        s[i++] = c;
        if (c == '\n') break;
    }
    if (i == 0) return NULL;
    s[i] = '\0';
    return s;
}

#include <sys/stat.h>
#include <errno.h>

extern int q2_is_pak_only_asset(const char* path);

int stat(const char* path, struct stat* st) {
    if (st) memset(st, 0, sizeof(*st));
    if (!path || q2_is_pak_only_asset(path)) {
        errno = ENOENT;
        return -1;
    }
    int fd = ov_open(path, OV_O_RDONLY);
    if (fd >= 0) {
        int64_t sz = ov_lseek(fd, 0, OV_SEEK_END);
        ov_close(fd);
        if (st) {
            st->st_mode = S_IFREG | 0644;
            st->st_size = (sz > 0) ? sz : 0;
        }
        return 0;
    }
    ov_dirent_t tmp[1];
    // ov_listdir возвращает 0 и для несуществующих файлов! Считаем каталогом только
    // если в нём реально есть записи (> 0) или путь явно оканчивается на '/' или '.'
    size_t plen = strlen(path);
    int looks_dir = (plen > 0 && (path[plen - 1] == '/' || strcmp(path, ".") == 0));
    if (ov_listdir(path, tmp, 1) > 0 || looks_dir) {
        if (st) st->st_mode = S_IFDIR | 0755;
        return 0;
    }
    errno = ENOENT;
    return -1;
}

char* getenv(const char* name) { (void)name; return NULL; }
int   putenv(char* s) { (void)s; return 0; }

static struct tm s_tm_zero;
struct tm* localtime(const time_t* t) { (void)t; return &s_tm_zero; }
size_t strftime(char* s, size_t max, const char* fmt, const struct tm* tm) {
    (void)fmt; (void)tm;
    if (max > 0) s[0] = '\0';
    return 0;
}

void __assert_fail(const char* expr, const char* file, unsigned line, const char* func) {
    (void)expr; (void)file; (void)line; (void)func;
    ov_print("Q2 ASSERT FAILED\n");
    ov_exit(1);
    for (;;) {}
}

// --- Sys_GetWorkDir / Sys_SetWorkDir ---
void Sys_GetWorkDir(char *buffer, size_t len) {
    if (ov_getcwd(buffer, (int)len) < 0 && len > 0) buffer[0] = '\0';
}
qboolean Sys_SetWorkDir(char *path) {
    return ov_chdir(path) == 0;
}

// --- Неиспользуемые подсистемы (Zip, OGG, Download, Gamepad/Gyro, Haptics) ---
void* unzOpen(const char* p) { (void)p; return NULL; }
int   unzClose(void* f) { (void)f; return 0; }
int   unzGetGlobalInfo(void* f, void* i) { (void)f; (void)i; return -1; }
int   unzGoToFirstFile(void* f) { (void)f; return -1; }
int   unzGoToNextFile(void* f) { (void)f; return -1; }
int   unzGetCurrentFileInfo(void* f, void* a, char* b, unsigned long c, void* d, unsigned long e, char* g, unsigned long h) {
    (void)f;(void)a;(void)b;(void)c;(void)d;(void)e;(void)g;(void)h; return -1;
}
int   unzLocateFile(void* f, const char* n, int cs) { (void)f; (void)n; (void)cs; return -1; }
int   unzOpenCurrentFile(void* f) { (void)f; return -1; }
int   unzCloseCurrentFile(void* f) { (void)f; return 0; }
int   unzReadCurrentFile(void* f, void* b, unsigned len) { (void)f; (void)b; (void)len; return -1; }

unsigned long mz_compressBound(unsigned long n) { return n + 64; }
int mz_compress2(unsigned char* d, unsigned long* dl, const unsigned char* s, unsigned long sl, int lvl) {
    (void)d; (void)dl; (void)s; (void)sl; (void)lvl; return -1;
}

void OGG_Init(void) {}
void OGG_Shutdown(void) {}
void OGG_InitTrackList(void) {}
void OGG_PlayTrack(const char* t, qboolean r, qboolean l) { (void)t; (void)r; (void)l; }
void OGG_Stop(void) {}
int  OGG_Status(void) { return 0; }
void OGG_SaveState(void) {}
void OGG_RecoverState(void) {}
void OGG_LoadAsWav(char* f, wavinfo_t* info, void** buf) { (void)f; (void)info; if (buf) *buf = NULL; }

void CL_Download_f(void) {}
void CL_ParseDownload(void) {}
// CL_RequestNextDownload реализован в overos_q2.c (вызывает CM_LoadMap + CL_RegisterSounds + CL_PrepRefresh + begin!)

void In_FlushQueue(void) {}
char* IN_GetClipboardText(void) { return NULL; }
int   IN_SetClipboardText(const char* s) { (void)s; return 0; }
qboolean IN_NumpadIsOn(void) { return false; }
void IN_ApplyJoyPreset(int p) { (void)p; }
int  IN_MatchJoyPreset(void) { return 0; }
void Controller_Rumble(const char* n, vec3_t s, qboolean f, unsigned int d, unsigned short i) {
    (void)n;(void)s;(void)f;(void)d;(void)i;
}
void Haptic_Feedback(const char* n, int a, int b, int c, int d, int e, int f, int g, int h, float j) {
    (void)n;(void)a;(void)b;(void)c;(void)d;(void)e;(void)f;(void)g;(void)h;(void)j;
}
qboolean IsCalibrationZero(void) { return true; }
void StartCalibration(void) {}
int  SDL_DriftBeginofs(float t) { (void)t; return 0; }
