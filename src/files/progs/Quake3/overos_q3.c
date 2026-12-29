// overos_q3.c — Platform layer (Sys_*, NET_* over ov_udp_*, IN_*, SNDDMA_* HDA PCM, main) for Quake III Arena on overOS
#include "ioq3/code/qcommon/q_shared.h"
#include "ioq3/code/qcommon/qcommon.h"
#include "ioq3/code/client/client.h"
#include "ioq3/code/client/snd_local.h"
#include "libui/ui.h"
#include "libui/libui_ll.h"
#include "ovos.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

extern ui_win_t *g_q3_win;
extern void q3_toggle_fullscreen(void);
extern void GLimp_Shutdown(void);

// Satisfy mini_libc.c log hooks (from Quake2 mini_libc)
static char s_log_buf[8192];
static int  s_log_len = 0;

static int  s_log_flushes = 0;
void q2_log_flush(void);

void q2_log(const char *s) {
    if (!s) return;
    int had_nl = 0;
    while (*s && s_log_len < (int)sizeof(s_log_buf) - 1) {
        if (*s == '\n') had_nl = 1;
        s_log_buf[s_log_len++] = *s++;
    }
    s_log_buf[s_log_len] = '\0';
    if (had_nl && s_log_flushes < 40) {
        s_log_flushes++;
        q2_log_flush();
    }
}

void q2_log_flush(void) {
    if (s_log_len <= 0) return;
    int fd = ov_open("/programs/Quake3/q3.log", 1 | 0x40);
    if (fd >= 0) {
        ov_write(fd, s_log_buf, (size_t)s_log_len);
        ov_close(fd);
    }
}

void q2_loading_progress(const char *base, int64_t done, int64_t total) { (void)base; (void)done; (void)total; }

// ---- Timing ----
static uint64_t s_base_ms = 0;

int Sys_Milliseconds(void) {
    uint64_t now = ov_ms();
    if (s_base_ms == 0) s_base_ms = now;
    return (int)(now - s_base_ms);
}

void Sys_Sleep(int msec) {
    if (msec <= 0) msec = 1;
    ov_sleep((uint32_t)msec);
}

// ---- Logging / Error / Quit ----
void Sys_Print(const char *msg) {
    q2_log(msg);
}

void QDECL Sys_Error(const char *error, ...) {
    va_list ap;
    char buf[1024];
    va_start(ap, error);
    vsnprintf(buf, sizeof(buf), error, ap);
    va_end(ap);
    q2_log("[SYS_ERROR] ");
    q2_log(buf);
    q2_log("\n");
    q2_log_flush();
    GLimp_Shutdown();
    ov_exit(1);
}

void Sys_Quit(void) {
    q2_log_flush();
    GLimp_Shutdown();
    ov_exit(0);
}

void Sys_Exit(int ex) {
    q2_log_flush();
    GLimp_Shutdown();
    ov_exit(ex);
}

void Sys_Init(void) {
    Cvar_Set("arch", "overos x86_64");
    Cvar_Set("username", "overos");
}

qboolean Sys_LowPhysicalMemory(void) { return qfalse; }
qboolean Sys_RandomBytes(byte *string, int len) {
    uint64_t seed = ov_ms() ^ 0x9E3779B97F4A7C15ULL;
    for (int i = 0; i < len; i++) {
        seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
        string[i] = (byte)(seed >> 32);
    }
    return qtrue;
}

// ---- Filesystem helpers ----
char *Sys_Cwd(void) {
    static char cwd[] = "/programs/Quake3";
    return cwd;
}

char *Sys_DefaultBasePath(void) { return Sys_Cwd(); }
char *Sys_DefaultHomePath(void) { return Sys_Cwd(); }
char *Sys_DefaultInstallPath(void) { return Sys_Cwd(); }
char *Sys_SteamPath(void) { return ""; }
char *Sys_GogPath(void) { return ""; }
char *Sys_MicrosoftStorePath(void) { return ""; }
char *Sys_DefaultAppPath(void) { return Sys_Cwd(); }

qboolean Sys_Mkdir(const char *path) {
    (void)path;
    return qtrue;
}

FILE *Sys_Mkfifo(const char *ospath) { (void)ospath; return NULL; }

char **Sys_ListFiles(const char *directory, const char *extension, char *filter, int *numfiles, qboolean wantsubs) {
    (void)filter; (void)wantsubs;
    static ov_dirent_t ents[128];
    int n = ov_listdir(directory, ents, 128);
    if (n <= 0) {
        *numfiles = 0;
        return NULL;
    }
    char **list = (char **)Z_Malloc((size_t)(n + 1) * sizeof(char *));
    int out = 0;
    int extlen = extension ? (int)strlen(extension) : 0;
    for (int i = 0; i < n; i++) {
        const char *name = ents[i].clean_name[0] ? ents[i].clean_name : ents[i].name;
        if (name[0] == '.') continue;
        if (extension && extlen > 0) {
            if (strcmp(extension, "/") == 0) {
                if (!(ents[i].attr & OV_ATTR_DIR)) continue;
            } else {
                int len = (int)strlen(name);
                if (len < extlen || Q_stricmp(name + len - extlen, extension) != 0) continue;
            }
        }
        list[out++] = CopyString(name);
    }
    list[out] = NULL;
    *numfiles = out;
    return list;
}

void Sys_FreeFileList(char **list) {
    if (!list) return;
    for (int i = 0; list[i]; i++) Z_Free(list[i]);
    Z_Free(list);
}

// ---- DLL/QVM stubs (use interpreted QVM from .pk3!) ----
void *Sys_LoadDll(const char *name, qboolean useSystemLib) { (void)name; (void)useSystemLib; return NULL; }
void * QDECL Sys_LoadGameDll(const char *name, vmMainProc *entryPoint, intptr_t (QDECL *systemcalls)(intptr_t, ...)) {
    (void)name; (void)entryPoint; (void)systemcalls;
    return NULL;
}
void Sys_UnloadDll(void *dllHandle) { (void)dllHandle; }
void *Sys_LoadFunction(void *dllHandle, const char *functionName) { (void)dllHandle; (void)functionName; return NULL; }
char *Sys_LibraryError(void) { return "not supported on overOS"; }
char *Sys_GetClipboardData(void) { return NULL; }
void Sys_SendPacket(int length, const void *data, netadr_t to);
dialogResult_t Sys_Dialog(dialogType_t type, const char *message, const char *title) { (void)type; (void)message; (void)title; return DR_OK; }
void Sys_SetEnv(const char *name, const char *value) { (void)name; (void)value; }
int Sys_PID(void) { return 1; }
qboolean Sys_PIDIsRunning(int pid) { (void)pid; return qtrue; }
qboolean Sys_IsNumLockDown(void) { return qfalse; }
void Sys_PlatformInit(void) {}
void Sys_PlatformExit(void) {}
void Sys_SigHandler(int signal) { (void)signal; }
char *Sys_ConsoleInput(void) { return NULL; }
void Sys_ShowConsole(int visLevel, qboolean quitOnClose) { (void)visLevel; (void)quitOnClose; }
void Sys_GLimpSafeInit(void) {}
void Sys_GLimpInit(void) {}
void Sys_QueEvent(int time, sysEventType_t type, int value, int value2, int ptrLength, void *ptr) {
    Com_QueueEvent(time, type, value, value2, ptrLength, ptr);
}

// ---- Input (libui.ll -> ioq3 events) ----
static const int sc_to_q3[128] = {
    [0x01] = K_ESCAPE, [0x02] = '1', [0x03] = '2', [0x04] = '3', [0x05] = '4',
    [0x06] = '5', [0x07] = '6', [0x08] = '7', [0x09] = '8', [0x0A] = '9',
    [0x0B] = '0', [0x0C] = '-', [0x0D] = '=', [0x0E] = K_BACKSPACE, [0x0F] = K_TAB,
    [0x10] = 'q', [0x11] = 'w', [0x12] = 'e', [0x13] = 'r', [0x14] = 't',
    [0x15] = 'y', [0x16] = 'u', [0x17] = 'i', [0x18] = 'o', [0x19] = 'p',
    [0x1A] = '[', [0x1B] = ']', [0x1C] = K_ENTER, [0x1D] = K_CTRL, [0x1E] = 'a',
    [0x1F] = 's', [0x20] = 'd', [0x21] = 'f', [0x22] = 'g', [0x23] = 'h',
    [0x24] = 'j', [0x25] = 'k', [0x26] = 'l', [0x27] = ';', [0x28] = '\'',
    [0x29] = '`', [0x2A] = K_SHIFT, [0x2B] = '\\', [0x2C] = 'z', [0x2D] = 'x',
    [0x2E] = 'c', [0x2F] = 'v', [0x30] = 'b', [0x31] = 'n', [0x32] = 'm',
    [0x33] = ',', [0x34] = '.', [0x35] = '/', [0x36] = K_SHIFT, [0x38] = K_ALT,
    [0x39] = K_SPACE,
    [0x3B] = K_F1, [0x3C] = K_F2, [0x3D] = K_F3, [0x3E] = K_F4, [0x3F] = K_F5,
    [0x40] = K_F6, [0x41] = K_F7, [0x42] = K_F8, [0x43] = K_F9, [0x44] = K_F10,
    [0x47] = K_HOME, [0x48] = K_UPARROW, [0x49] = K_PGUP, [0x4B] = K_LEFTARROW,
    [0x4D] = K_RIGHTARROW, [0x4F] = K_END, [0x50] = K_DOWNARROW, [0x51] = K_PGDN,
    [0x52] = K_INS, [0x53] = K_DEL, [0x57] = K_F11, [0x58] = K_F12
};

static int s_last_btns = 0;

void IN_Init(void *windowData) { (void)windowData; }
void IN_Shutdown(void) {}
void IN_Restart(void) {}
void IN_Frame(void) {
    if (!g_q3_win) return;
    int t = Sys_Milliseconds();

    int raw[32];
    int n = ui_raw_keys(g_q3_win, raw, 32);
    for (int i = 0; i < n; i++) {
        int down = !(raw[i] & 0x80);
        int sc = raw[i] & 0x7F;
        if (sc == 0x57 && down) { q3_toggle_fullscreen(); continue; }
        int qk = sc_to_q3[sc];
        if (qk) {
            Com_QueueEvent(t, SE_KEY, qk, down, 0, NULL);
            if (down && qk >= 32 && qk < 127) {
                Com_QueueEvent(t, SE_CHAR, qk, 0, 0, NULL);
            }
        }
    }

    int btns = ui_buttons(g_q3_win);
    if (!ui_grabbed(g_q3_win) && (btns & 1)) ui_grab(g_q3_win, 1);
    int diff = btns ^ s_last_btns;
    for (int b = 0; b < 3; b++) {
        if (diff & (1 << b)) {
            Com_QueueEvent(t, SE_KEY, K_MOUSE1 + b, (btns >> b) & 1, 0, NULL);
        }
    }
    s_last_btns = btns;

    if (ui_grabbed(g_q3_win)) {
        int dx = 0, dy = 0;
        ui_motion(g_q3_win, &dx, &dy);
        if (dx || dy) Com_QueueEvent(t, SE_MOUSE, dx, dy, 0, NULL);
    }
}

// ---- Ring-3 UDP Networking (ov_udp_* on port 27960) ----
static int s_q3_sock = -1;

void NET_Init(void) {
    if (s_q3_sock < 0) s_q3_sock = ov_udp_open(27960);
}
void NET_Shutdown(void) {
    if (s_q3_sock >= 0) { ov_udp_close(s_q3_sock); s_q3_sock = -1; }
}
void NET_Config(qboolean enableNetworking) {
    if (enableNetworking) NET_Init();
    else NET_Shutdown();
}
void NET_Restart_f(void) { NET_Shutdown(); NET_Init(); }
void NET_Sleep(int msec) { (void)msec; }

qboolean Sys_GetPacket(netadr_t *net_from, msg_t *net_message) {
    if (s_q3_sock < 0) return qfalse;
    static ov_udp_pkt_t pkt;
    if (ov_udp_recv(s_q3_sock, &pkt) <= 0) return qfalse;
    int len = (int)pkt.len;
    if (len > net_message->maxsize) len = net_message->maxsize;
    memcpy(net_message->data, pkt.data, (size_t)len);
    net_message->cursize = len;
    net_message->readcount = 0;

    memset(net_from, 0, sizeof(*net_from));
    net_from->type = NA_IP;
    net_from->ip[0] = (byte)((pkt.ip >> 24) & 0xFF);
    net_from->ip[1] = (byte)((pkt.ip >> 16) & 0xFF);
    net_from->ip[2] = (byte)((pkt.ip >> 8) & 0xFF);
    net_from->ip[3] = (byte)(pkt.ip & 0xFF);
    net_from->port = BigShort(pkt.port);
    return qtrue;
}

void Sys_SendPacket(int length, const void *data, netadr_t to) {
    if (s_q3_sock < 0 || length <= 0 || length > 1472) return;
    static ov_udp_pkt_t pkt;
    if (to.type == NA_BROADCAST) {
        pkt.ip = 0xFFFFFFFFU;
    } else if (to.type == NA_IP) {
        pkt.ip = ((uint32_t)to.ip[0] << 24) | ((uint32_t)to.ip[1] << 16) |
                 ((uint32_t)to.ip[2] << 8)  | (uint32_t)to.ip[3];
    } else {
        return;
    }
    pkt.port = BigShort(to.port);
    pkt.len = (uint16_t)length;
    memcpy(pkt.data, data, (size_t)length);
    ov_udp_send(s_q3_sock, &pkt);
}

qboolean Sys_StringToAdr(const char *s, netadr_t *a, netadrtype_t family) {
    (void)family;
    memset(a, 0, sizeof(*a));
    if (!s || !*s) return qfalse;
    if (strcmp(s, "localhost") == 0) {
        a->type = NA_LOOPBACK;
        return qtrue;
    }
    uint32_t oct[4] = {0, 0, 0, 0};
    int idx = 0;
    const char *p = s;
    while (*p && idx < 4) {
        if (*p < '0' || *p > '9') return qfalse;
        uint32_t v = 0;
        while (*p >= '0' && *p <= '9') { v = v * 10 + (uint32_t)(*p - '0'); if (v > 255) return qfalse; p++; }
        oct[idx++] = v;
        if (*p == '.') p++;
        else if (*p == ':' || *p == '\0') break;
        else return qfalse;
    }
    if (idx != 4) return qfalse;
    a->type = NA_IP;
    a->ip[0] = (byte)oct[0]; a->ip[1] = (byte)oct[1];
    a->ip[2] = (byte)oct[2]; a->ip[3] = (byte)oct[3];
    return qtrue;
}

qboolean Sys_IsLANAddress(netadr_t adr) {
    if (adr.type == NA_LOOPBACK) return qtrue;
    if (adr.type != NA_IP) return qfalse;
    if (adr.ip[0] == 127 || adr.ip[0] == 10) return qtrue;
    if (adr.ip[0] == 192 && adr.ip[1] == 168) return qtrue;
    return qfalse;
}

void Sys_ShowIP(void) {}
const char *NET_AdrToStringwPort(netadr_t a) {
    static char s[64];
    if (a.type == NA_LOOPBACK) return "loopback";
    Com_sprintf(s, sizeof(s), "%u.%u.%u.%u:%u", a.ip[0], a.ip[1], a.ip[2], a.ip[3], BigShort(a.port));
    return s;
}
const char *NET_AdrToString(netadr_t a) {
    static char s[64];
    if (a.type == NA_LOOPBACK) return "loopback";
    Com_sprintf(s, sizeof(s), "%u.%u.%u.%u", a.ip[0], a.ip[1], a.ip[2], a.ip[3]);
    return s;
}

// ---- Sound DMA (null first, easy to wire HDA PCM once graphics verified) ----
qboolean SNDDMA_Init(void) { return qfalse; }
int SNDDMA_GetDMAPos(void) { return 0; }
void SNDDMA_Shutdown(void) {}
void SNDDMA_BeginPainting(void) {}
void SNDDMA_Submit(void) {}

// ---- Console stubs ----
void CON_Init(void) {}
void CON_Shutdown(void) {}
char *CON_Input(void) { return NULL; }
void CON_Print(const char *msg) { q2_log(msg); }

// ---- Entry Point ----
int main(void) {
    ov_chdir("/programs/Quake3");
    static char argbuf[128];
    argbuf[0] = '\0';
    ov_get_arg(argbuf, sizeof(argbuf));

    char cmdline[256];
    Com_sprintf(cmdline, sizeof(cmdline),
                "+set com_basegame baseq3 +set com_hunkMegs 48 +set com_zoneMegs 16 "
                "+set sv_pure 0 +set vm_cgame 1 +set vm_game 1 +set vm_ui 1 "
                "+set r_texturebits 32 +set r_ext_multitexture 0 +set r_ext_compiled_vertex_array 0 "
                "+set s_initsound 0 %s", argbuf);

    Com_Init(cmdline);
    NET_Init();

    while (1) {
        IN_Frame();
        Com_Frame();
        ov_sleep(1);
    }
    return 0;
}

// ---- Additional libc / math / ioq3 runtime helpers ----
#include <math.h>
#include <time.h>

int memcmp(const void *s1, const void *s2, size_t n) {
    const unsigned char *a = (const unsigned char *)s1;
    const unsigned char *b = (const unsigned char *)s2;
    for (size_t i = 0; i < n; i++) {
        if (a[i] != b[i]) return (int)a[i] - (int)b[i];
    }
    return 0;
}

char *strncat(char *dst, const char *src, size_t n) {
    char *d = dst;
    while (*d) d++;
    while (n-- && *src) *d++ = *src++;
    *d = '\0';
    return dst;
}

char *strpbrk(const char *s, const char *accept) {
    for (; *s; s++) {
        for (const char *a = accept; *a; a++) {
            if (*s == *a) return (char *)s;
        }
    }
    return NULL;
}

long labs(long x) { return x < 0 ? -x : x; }
int ferror(FILE *stream) { (void)stream; return 0; }
int setvbuf(FILE *stream, char *buf, int mode, size_t size) {
    (void)stream; (void)buf; (void)mode; (void)size; return 0;
}
char *getenv(const char *name) { (void)name; return NULL; }
unsigned int umask(unsigned int m) { return m; }
long clock(void) { return (long)ov_ms() * 1000L; }

struct tm *localtime(const time_t *t) {
    (void)t;
    static struct tm tm0;
    memset(&tm0, 0, sizeof(tm0));
    tm0.tm_year = 126; tm0.tm_mday = 1;
    return &tm0;
}
char *asctime(const struct tm *tm) { (void)tm; return "Thu Jan  1 00:00:00 2026\n"; }
char *ctime(const time_t *t) { (void)t; return "Thu Jan  1 00:00:00 2026\n"; }

void __assert_fail(const char *expr, const char *file, unsigned int line, const char *func) {
    (void)expr; (void)file; (void)line; (void)func;
    q2_log("[ASSERT FAILED]\n");
    q2_log_flush();
}

static int s_tolower_table[384];
static int s_tolower_init = 0;
const int **__ctype_tolower_loc(void) {
    if (!s_tolower_init) {
        for (int i = -128; i < 256; i++) {
            int v = i;
            if (v >= 'A' && v <= 'Z') v = v - 'A' + 'a';
            s_tolower_table[i + 128] = v;
        }
        s_tolower_init = 1;
    }
    static const int *ptr = &s_tolower_table[128];
    return &ptr;
}

extern int setjmp(void *env);
int _setjmp(void *env) { return setjmp(env); }

float sinf(float x) { return (float)sin((double)x); }
float powf(float x, float y) { return (float)pow((double)x, (double)y); }
double acos(double x) {
    if (x >= 1.0) return 0.0;
    if (x <= -1.0) return 3.14159265358979323846;
    return atan2(sqrt(1.0 - x * x), x);
}
float acosf(float x) { return (float)acos((double)x); }

// ioq3 SSE math fallbacks
long qftolsse(float f) { return (long)f; }
int qvmftolsse(void) { return 0; }
void qsnapvectorsse(vec3_t vec) {
    vec[0] = (float)(int)vec[0];
    vec[1] = (float)(int)vec[1];
    vec[2] = (float)(int)vec[2];
}

// ioq3 NET_* helpers
qboolean NET_CompareAdr(netadr_t a, netadr_t b) {
    if (a.type != b.type) return qfalse;
    if (a.type == NA_LOOPBACK) return qtrue;
    if (a.type == NA_IP) {
        return (memcmp(a.ip, b.ip, 4) == 0 && a.port == b.port) ? qtrue : qfalse;
    }
    return qfalse;
}
qboolean NET_CompareBaseAdrMask(netadr_t a, netadr_t b, int netmask) {
    (void)netmask;
    if (a.type != b.type) return qfalse;
    if (a.type == NA_LOOPBACK) return qtrue;
    if (a.type == NA_IP) return (memcmp(a.ip, b.ip, 4) == 0) ? qtrue : qfalse;
    return qfalse;
}
qboolean NET_CompareBaseAdr(netadr_t a, netadr_t b) {
    return NET_CompareBaseAdrMask(a, b, 32);
}
qboolean NET_IsLocalAddress(netadr_t adr) {
    return (adr.type == NA_LOOPBACK || adr.type == NA_BAD) ? qtrue : qfalse;
}
void NET_JoinMulticast6(void) {}
void NET_LeaveMulticast6(void) {}

// OpenAL stub
qboolean S_AL_Init(soundInterface_t *si) { (void)si; return qfalse; }

// Extra Sys_* helpers
char *Sys_DefaultHomeConfigPath(void) { return Sys_Cwd(); }
char *Sys_DefaultHomeDataPath(void)   { return Sys_Cwd(); }
char *Sys_DefaultHomeStatePath(void)  { return Sys_Cwd(); }
qboolean Sys_DllExtension(const char *name) { (void)name; return qfalse; }
FILE *Sys_FOpen(const char *ospath, const char *mode) { return fopen(ospath, mode); }
cpuFeatures_t Sys_GetProcessorFeatures(void) { return (cpuFeatures_t)0; }
void Sys_InitPIDFile(const char *gamedir) { (void)gamedir; }
qboolean Sys_OpenFolderInFileManager(const char *path, qboolean create) { (void)path; (void)create; return qfalse; }
void Sys_RemovePIDFile(const char *gamedir) { (void)gamedir; }
