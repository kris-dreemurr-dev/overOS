// overos_hl_stubs.c — Ring-3 UDP netcode (port 27015), opendir/readdir over ov_listdir,
// math/libc helpers, and Xash3D FWGS platform stubs for 64-bit overOS.
#include "platform/platform.h"
#include "net_encode.h"
#include "client.h"
#include "vid_common.h"
#include "ovos.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>

// ---- Build metadata ----
const char *g_buildcommit      = "overos";
const char *g_buildbranch      = "master";
const char *g_buildcommit_date = "2026-12-03";
const char *Q_buildos(void)    { return "overOS"; }
const char *Q_buildarch(void)  { return "x86_64"; }

int Q_stricmp(const char *s1, const char *s2) { return strcasecmp(s1, s2); }
int Q_strnicmp(const char *s1, const char *s2, size_t n) { return strncasecmp(s1, s2, n); }

// ---- Ring-3 UDP Networking (port 27015) ----
static int s_hl_sock = -1;
convar_t net_clockwindow = { "net_clockwindow", "0.5", 0, 0.5f, NULL, NULL, NULL };

void NET_Init(void) {
    if (s_hl_sock < 0) s_hl_sock = ov_udp_open(27015);
}
void NET_Shutdown(void) {
    if (s_hl_sock >= 0) { ov_udp_close(s_hl_sock); s_hl_sock = -1; }
}
void NET_Config(qboolean net_enable, qboolean changeport) {
    (void)changeport;
    if (net_enable) NET_Init();
    else NET_Shutdown();
}
qboolean NET_IsActive(void) { return s_hl_sock >= 0; }
void NET_GetLocalAddress(netadr_t *ip4, netadr_t *ip6) {
    if (ip4) memset(ip4, 0, sizeof(*ip4));
    if (ip6) memset(ip6, 0, sizeof(*ip6));
}
qboolean NET_IsSocketValid(int sock) { return sock >= 0; }
qboolean NET_IsSocketError(int retval) { return retval < 0; }
int NET_MakeSocketNonBlocking(int sock) { (void)sock; return 0; }
int NET_MakeSocketReuseAddr(int sock) { (void)sock; return 0; }

#define MAX_LOOPBACK 16
#define MAX_LOOPMSG  65536
typedef struct {
    byte   data[MAX_LOOPMSG];
    size_t datalen;
} hl_loopmsg_t;
typedef struct {
    hl_loopmsg_t msgs[MAX_LOOPBACK];
    int get, send;
} hl_loopback_t;
static hl_loopback_t s_loopbacks[2];

static qboolean NET_GetLoopPacket(netsrc_t sock, netadr_t *from, byte *data, size_t *length) {
    int idx = (sock == NS_SERVER) ? 1 : 0;
    hl_loopback_t *loop = &s_loopbacks[idx];
    if (loop->send - loop->get > MAX_LOOPBACK)
        loop->get = loop->send - MAX_LOOPBACK;
    if (loop->get >= loop->send) return false;
    int i = loop->get & (MAX_LOOPBACK - 1);
    loop->get++;
    size_t n = loop->msgs[i].datalen;
    if (n > *length) n = *length;
    memcpy(data, loop->msgs[i].data, n);
    *length = n;
    memset(from, 0, sizeof(*from));
    from->type = NA_LOOPBACK;
    return true;
}

static void NET_SendLoopPacket(netsrc_t sock, size_t length, const void *data) {
    int dst = (sock == NS_SERVER) ? 0 : 1; // NS_SERVER -> NS_CLIENT, NS_CLIENT -> NS_SERVER
    hl_loopback_t *loop = &s_loopbacks[dst];
    if (length > MAX_LOOPMSG) return;
    int i = loop->send & (MAX_LOOPBACK - 1);
    loop->send++;
    memcpy(loop->msgs[i].data, data, length);
    loop->msgs[i].datalen = length;
}

qboolean NET_GetPacket(netsrc_t sock, netadr_t *from, byte *data, size_t *length) {
    if (NET_GetLoopPacket(sock, from, data, length)) return true;
    if (s_hl_sock < 0) return false;
    static ov_udp_pkt_t pkt;
    if (ov_udp_recv(s_hl_sock, &pkt) <= 0) return false;
    size_t n = pkt.len;
    if (n > *length) n = *length;
    memcpy(data, pkt.data, n);
    *length = n;
    memset(from, 0, sizeof(*from));
    from->type = NA_IP;
    from->ip[0] = (byte)((pkt.ip >> 24) & 0xFF);
    from->ip[1] = (byte)((pkt.ip >> 16) & 0xFF);
    from->ip[2] = (byte)((pkt.ip >> 8) & 0xFF);
    from->ip[3] = (byte)(pkt.ip & 0xFF);
    from->port = (uint16_t)(((pkt.port & 0xFF) << 8) | ((pkt.port >> 8) & 0xFF));
    return true;
}

void NET_SendPacketEx(netsrc_t sock, size_t length, const void *data, netadr_t to, size_t splitsize) {
    (void)splitsize;
    if (length == 0) return;
    if (to.type == NA_LOOPBACK) {
        NET_SendLoopPacket(sock, length, data);
        return;
    }
    if (s_hl_sock < 0 || length > 1472) return;
    static ov_udp_pkt_t pkt;
    if (to.type == NA_BROADCAST) pkt.ip = 0xFFFFFFFFU;
    else if (to.type == NA_IP) {
        pkt.ip = ((uint32_t)to.ip[0] << 24) | ((uint32_t)to.ip[1] << 16) |
                 ((uint32_t)to.ip[2] << 8)  | (uint32_t)to.ip[3];
    } else return;
    pkt.port = (uint16_t)(((to.port & 0xFF) << 8) | ((to.port >> 8) & 0xFF));
    pkt.len = (uint16_t)length;
    memcpy(pkt.data, data, length);
    ov_udp_send(s_hl_sock, &pkt);
}

void NET_SendPacket(netsrc_t sock, size_t length, const void *data, netadr_t to) {
    NET_SendPacketEx(sock, length, data, to, 0);
}

const char *NET_AdrToString(const netadr_t a) {
    static char s[64];
    if (a.type == NA_LOOPBACK) return "loopback";
    uint16_t port = (uint16_t)(((a.port & 0xFF) << 8) | ((a.port >> 8) & 0xFF));
    snprintf(s, sizeof(s), "%u.%u.%u.%u:%u", a.ip[0], a.ip[1], a.ip[2], a.ip[3], port);
    return s;
}
const char *NET_BaseAdrToString(const netadr_t a) {
    static char s[64];
    if (a.type == NA_LOOPBACK) return "loopback";
    snprintf(s, sizeof(s), "%u.%u.%u.%u", a.ip[0], a.ip[1], a.ip[2], a.ip[3]);
    return s;
}
qboolean NET_CompareAdr(const netadr_t a, const netadr_t b) {
    if (a.type != b.type) return false;
    if (a.type == NA_LOOPBACK) return true;
    return (memcmp(a.ip, b.ip, 4) == 0 && a.port == b.port);
}
qboolean NET_CompareBaseAdr(const netadr_t a, const netadr_t b) {
    if (a.type != b.type) return false;
    if (a.type == NA_LOOPBACK) return true;
    return memcmp(a.ip, b.ip, 4) == 0;
}
qboolean NET_CompareAdrByMask(const netadr_t a, const netadr_t b, uint prefixlen) {
    (void)prefixlen; return NET_CompareBaseAdr(a, b);
}
int NET_CompareAdrSort(const void *_a, const void *_b) {
    return memcmp(_a, _b, sizeof(netadr_t));
}
qboolean NET_IsReservedAdr(netadr_t a) { return a.type == NA_LOOPBACK; }
qboolean NET_StringToAdr(const char *string, netadr_t *adr) {
    memset(adr, 0, sizeof(*adr));
    if (!string || strcmp(string, "localhost") == 0) { adr->type = NA_LOOPBACK; return true; }
    uint32_t oct[4] = {0}; int idx = 0; const char *p = string;
    while (*p && idx < 4) {
        if (*p < '0' || *p > '9') return false;
        uint32_t v = 0;
        while (*p >= '0' && *p <= '9') { v = v * 10 + (uint32_t)(*p - '0'); if (v > 255) return false; p++; }
        oct[idx++] = v;
        if (*p == '.') p++; else break;
    }
    if (idx != 4) return false;
    adr->type = NA_IP;
    adr->ip[0] = (byte)oct[0]; adr->ip[1] = (byte)oct[1];
    adr->ip[2] = (byte)oct[2]; adr->ip[3] = (byte)oct[3];
    uint16_t port = 27015;
    if (*p == ':') port = (uint16_t)atoi(p + 1);
    adr->port = (uint16_t)(((port & 0xFF) << 8) | ((port >> 8) & 0xFF));
    return true;
}
net_gai_state_t NET_StringToAdrNB(const char *string, netadr_t *adr, qboolean v6only) {
    (void)v6only;
    return NET_StringToAdr(string, adr) ? NET_EAI_OK : NET_EAI_NONAME;
}
qboolean NET_StringToFilterAdr(const char *s, netadr_t *adr, uint *prefixlen) {
    if (prefixlen) *prefixlen = 32;
    return NET_StringToAdr(s, adr);
}
void NET_IP6BytesToNetadr(netadr_t *adr, const uint8_t *ip6) { (void)adr; (void)ip6; }
void NET_NetadrToIP6Bytes(uint8_t *ip6, const netadr_t *adr) { (void)adr; memset(ip6, 0, 16); }
void NET_NetadrToSockadr(netadr_t *a, void *s) { (void)a; (void)s; }
void NET_SockadrToNetadr(void *s, netadr_t *a) { (void)s; memset(a, 0, sizeof(*a)); }
int  NET_StringToSockaddr(const char *s, void *sadr, qboolean nonblocking, int family) {
    (void)s; (void)sadr; (void)nonblocking; (void)family; return 0;
}

// ---- Directory scanning (opendir / readdir / closedir over ov_listdir) ----
#include <dirent.h>

typedef struct {
    ov_dirent_t ents[128];
    int count;
    int idx;
    struct dirent cur;
} ov_dir_t;

static const char *ov_norm_path(const char *path, char *buf, size_t sz) {
    if (!path || !path[0] || strcmp(path, ".") == 0 || strcmp(path, "./") == 0)
        return "/programs/HalfLife";
    if (path[0] == '.' && path[1] == '/') {
        snprintf(buf, sz, "/programs/HalfLife/%s", path + 2);
        return buf;
    }
    if (path[0] != '/') {
        snprintf(buf, sz, "/programs/HalfLife/%s", path);
        return buf;
    }
    return path;
}

DIR *opendir(const char *name) {
    if (!name) return NULL;
    char pbuf[256];
    const char *p = ov_norm_path(name, pbuf, sizeof(pbuf));
    ov_dir_t *d = (ov_dir_t *)malloc(sizeof(ov_dir_t));
    if (!d) return NULL;
    d->count = ov_listdir(p, d->ents, 128);
    if (d->count < 0) { free(d); return NULL; }
    d->idx = 0;
    return (DIR *)d;
}

struct dirent *readdir(DIR *dirp) {
    ov_dir_t *d = (ov_dir_t *)dirp;
    if (!d || d->idx >= d->count) return NULL;
    ov_dirent_t *e = &d->ents[d->idx++];
    const char *nm = e->clean_name[0] ? e->clean_name : e->name;
    memset(&d->cur, 0, sizeof(d->cur));
    d->cur.d_ino = (ino_t)d->idx;
    d->cur.d_reclen = (unsigned short)sizeof(struct dirent);
    d->cur.d_type = (e->attr & OV_ATTR_DIR) ? DT_DIR : DT_REG;
    strncpy(d->cur.d_name, nm, 255);
    d->cur.d_name[255] = '\0';
    return &d->cur;
}

int closedir(DIR *dirp) {
    if (dirp) free(dirp);
    return 0;
}

// ---- POSIX / libc / math helpers ----
int chdir(const char *path) { return ov_chdir(path); }
char *getcwd(char *buf, size_t size) {
    const char *c = "/programs/HalfLife";
    if (!buf) buf = (char *)malloc(size ? size : 64);
    if (buf) strncpy(buf, c, size ? size - 1 : 63);
    return buf;
}
char *realpath(const char *path, char *resolved) {
    if (!path) return NULL;
    if (!resolved) resolved = (char *)malloc(256);
    if (resolved) strncpy(resolved, path, 255);
    return resolved;
}
void *memchr(const void *s, int c, size_t n) {
    const unsigned char *p = (const unsigned char *)s;
    for (size_t i = 0; i < n; i++) if (p[i] == (unsigned char)c) return (void *)(p + i);
    return NULL;
}
int memcmp(const void *s1, const void *s2, size_t n) {
    const unsigned char *a = (const unsigned char *)s1, *b = (const unsigned char *)s2;
    for (size_t i = 0; i < n; i++) if (a[i] != b[i]) return (int)a[i] - (int)b[i];
    return 0;
}
char *strpbrk(const char *s, const char *acc) {
    for (; *s; s++) for (const char *a = acc; *a; a++) if (*s == *a) return (char *)s;
    return NULL;
}
unsigned long long strtoull(const char *nptr, char **endptr, int base) {
    return (unsigned long long)strtol(nptr, endptr, base);
}
extern void q2_log(const char *s);
#undef isalpha
#undef isdigit
#undef isspace
int isalpha(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
int isdigit(int c) { return (c >= '0' && c <= '9'); }
int isspace(int c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f'; }
char *fgets(char *s, int size, FILE *stream) {
    if (!s || size <= 0 || !stream) return NULL;
    int i = 0;
    while (i < size - 1) {
        unsigned char ch;
        if (fread(&ch, 1, 1, stream) != 1) break;
        s[i++] = (char)ch;
        if (ch == '\n') break;
    }
    if (i == 0) return NULL;
    s[i] = '\0';
    return s;
}
int fputs(const char *s, FILE *stream) { (void)stream; q2_log(s); return 0; }
int fileno(FILE *stream) { (void)stream; return -1; }
int fsync(int fd) { (void)fd; return 0; }
// dup() is implemented in mini_libc.c over RAM-cached pak0.pak
int execv(const char *path, char *const argv[]) { (void)path; (void)argv; return -1; }
void _exit(int code) { ov_exit(code); while (1) {} }
int raise(int sig) { (void)sig; return 0; }
char *getenv(const char *name) { (void)name; return NULL; }
unsigned int geteuid(void) { return 0; }
void *getpwuid(unsigned int uid) { (void)uid; return NULL; }
long sysconf(int name) { (void)name; return 4096; }
int nanosleep(const struct timespec *req, struct timespec *rem) { (void)req; (void)rem; ov_sleep(1); return 0; }
void *mmap(void *addr, size_t len, int prot, int flags, int fd, long off) {
    (void)addr; (void)len; (void)prot; (void)flags; (void)fd; (void)off; return (void *)-1;
}
int munmap(void *addr, size_t len) { (void)addr; (void)len; return 0; }
int ioctl(int fd, unsigned long req, ...) { (void)fd; (void)req; return -1; }
long sendfile(int out_fd, int in_fd, long *off, size_t count) {
    (void)out_fd; (void)in_fd; (void)off; (void)count; return -1;
}
struct tm *localtime(const time_t *t) {
    (void)t; static struct tm tm0; memset(&tm0, 0, sizeof(tm0)); tm0.tm_year = 126; tm0.tm_mday = 1; return &tm0;
}
size_t strftime(char *s, size_t max, const char *fmt, const struct tm *tm) {
    (void)fmt; (void)tm;
    if (s && max > 0) strncpy(s, "2026-12-03", max - 1);
    return s ? strlen(s) : 0;
}

// _setjmp is defined as a direct label alias inside mini_libc.c:setjmp

double acos(double x) {
    if (x >= 1.0) return 0.0;
    if (x <= -1.0) return 3.14159265358979323846;
    return atan2(sqrt(1.0 - x * x), x);
}
double asin(double x) {
    if (x >= 1.0) return 1.5707963267948966;
    if (x <= -1.0) return -1.5707963267948966;
    return atan2(x, sqrt(1.0 - x * x));
}
double exp(double x) { return pow(2.71828182845904523536, x); }
double fmod(double x, double y) { return y == 0.0 ? 0.0 : x - (double)(long long)(x / y) * y; }
float  fmodf(float x, float y) { return (float)fmod((double)x, (double)y); }
float  floorf(float x) { return (float)floor((double)x); }
float  sqrtf(float x) { return (float)sqrt((double)x); }
double round(double x) { return (x >= 0.0) ? floor(x + 0.5) : ceil(x - 0.5); }
float  sinf(float x) { return (float)sin((double)x); }
float  cosf(float x) { return (float)cos((double)x); }
float  atan2f(float y, float x) { return (float)atan2((double)y, (double)x); }
float  acosf(float x) { return (float)acos((double)x); }
float  powf(float x, float y) { return (float)pow((double)x, (double)y); }
void   sincos(double x, double *s, double *c) { if (s) *s = sin(x); if (c) *c = cos(x); }
void   sincosf(float x, float *s, float *c) { if (s) *s = sinf(x); if (c) *c = cosf(x); }
char  *stpcpy(char *dst, const char *src) { while ((*dst = *src) != '\0') { dst++; src++; } return dst; }
char  *strtok(char *str, const char *delim) {
    static char *saved = NULL;
    if (str) saved = str;
    if (!saved) return NULL;
    while (*saved && strchr(delim, *saved)) saved++;
    if (!*saved) { saved = NULL; return NULL; }
    char *tok = saved;
    while (*saved && !strchr(delim, *saved)) saved++;
    if (*saved) *saved++ = '\0'; else saved = NULL;
    return tok;
}
#undef isalnum
int isalnum(int c) { return isalpha(c) || isdigit(c); }
void __assert_fail(const char *e, const char *f, unsigned int l, const char *fn) {
    (void)e; (void)f; (void)l; (void)fn;
}
long __isoc23_strtol(const char *nptr, char **endptr, int base) { return strtol(nptr, endptr, base); }
const char *g_VCSInfo_Branch = "overOS";
const char *g_VCSInfo_Commit = "1.0";

// Socket stubs (for HTTP/unused paths)
int socket(int d, int t, int p) { (void)d; (void)t; (void)p; return -1; }
int bind(int s, const void *a, unsigned int l) { (void)s; (void)a; (void)l; return -1; }
int listen(int s, int b) { (void)s; (void)b; return -1; }
int accept(int s, void *a, unsigned int *l) { (void)s; (void)a; (void)l; return -1; }
int connect(int s, const void *a, unsigned int l) { (void)s; (void)a; (void)l; return -1; }
long send(int s, const void *b, size_t l, int f) { (void)s; (void)b; (void)l; (void)f; return -1; }
long recv(int s, void *b, size_t l, int f) { (void)s; (void)b; (void)l; (void)f; return -1; }
int getsockopt(int s, int lv, int opt, void *v, unsigned int *l) { (void)s; (void)lv; (void)opt; (void)v; (void)l; return -1; }
int select(int n, fd_set *r, fd_set *w, fd_set *e, struct timeval *t) { (void)n; (void)r; (void)w; (void)e; (void)t; return 0; }

// ---- Xash3D engine / renderer / audio / voice / platform stubs ----
void VID_Info_f(void) {}
qboolean VID_ScreenShot(const char *filename, int shot_type) { (void)filename; (void)shot_type; return false; }
int  R_MaxVideoModes(void) { return 1; }
vidmode_t *R_GetVideoMode(int num) {
    (void)num;
    static vidmode_t m = { "800x450", 800, 450 };
    return &m;
}

void Platform_EnableTextInput(qboolean enable, int x, int y, int w, int h) { (void)enable; (void)x; (void)y; (void)w; (void)h; }
void Evdev_Init(void) {}
void Evdev_Shutdown(void) {}
void Evdev_SetGrab(qboolean grab) { (void)grab; }
void IN_EvdevFrame(void) {}
// IN_EvdevMove is implemented in overos_hl.c using ui_motion()
void Linux_Init(void) {}
void Linux_Shutdown(void) {}
void Linux_SetTimer(float time) { (void)time; }
void Posix_InitConsole(void) {}
void Posix_ShutdownConsole(void) {}
char *Posix_Input(void) { return NULL; }
void Posix_Daemonize(void) {}
void Posix_ConsolePrintBegin(void) {}
void Posix_ConsolePrintEnd(const char *msg) { q2_log(msg); }
int  Posix_GetNetDeviceAddresses(uint64_t *addresses, int max) { (void)addresses; (void)max; return 0; }
void Sys_SetupCrashHandler(const char *argv0) { (void)argv0; }
void Sys_RestoreCrashHandler(void) {}
int  GenerateRevEmu2013(void *dst, const char *str) { (void)dst; (void)str; return 0; }

// SNDDMA_* implemented in overos_hl.c over overOS HDA PCM audio

convar_t voice_loopback = { "voice_loopback", "0", 0, 0.0f, NULL, NULL, NULL };
void Voice_RegisterCvars(void) {}
qboolean Voice_Init(const char *pszCodecName, int quality, qboolean preinit) { (void)pszCodecName; (void)quality; (void)preinit; return false; }
void Voice_Idle(double frametime) { (void)frametime; }
qboolean Voice_IsRecording(void) { return false; }
void Voice_RecordStop(void) {}
void Voice_RecordStart(void) {}
void Voice_Disconnect(void) {}
void Voice_AddIncomingData(int ent, const byte *data, uint size, uint frames) { (void)ent; (void)data; (void)size; (void)frames; }
void Voice_LoopbackAck(void) {}
void Voice_StopChannel(int ch) { (void)ch; }
voice_audio_info_t Voice_GetAudioInfo(void) { voice_audio_info_t v; memset(&v, 0, sizeof(v)); return v; }
void CL_AddVoiceToDatagram(void) {}

qboolean Sound_LoadOggVorbis(const char *name, const byte *buffer, fs_offset_t filesize) { (void)name; (void)buffer; (void)filesize; return false; }
qboolean Sound_LoadOggOpus(const char *name, const byte *buffer, fs_offset_t filesize) { (void)name; (void)buffer; (void)filesize; return false; }
void *Stream_OpenOggVorbis(const char *filename) { (void)filename; return NULL; }
void *Stream_OpenOggOpus(const char *filename) { (void)filename; return NULL; }
int Stream_ReadOggVorbis(void *stream, int bytes, void *buffer) { (void)stream; (void)bytes; (void)buffer; return 0; }
int Stream_ReadOggOpus(void *stream, int bytes, void *buffer) { (void)stream; (void)bytes; (void)buffer; return 0; }
int Stream_SetPosOggVorbis(void *stream, int newpos) { (void)stream; (void)newpos; return -1; }
int Stream_SetPosOggOpus(void *stream, int newpos) { (void)stream; (void)newpos; return -1; }
int Stream_GetPosOggVorbis(void *stream) { (void)stream; return 0; }
int Stream_GetPosOggOpus(void *stream) { (void)stream; return 0; }
void Stream_FreeOggVorbis(void *stream) { (void)stream; }
void Stream_FreeOggOpus(void *stream) { (void)stream; }

int BZ2_bzBuffToBuffCompress(char *d, unsigned int *dl, char *s, unsigned int sl, int b, int v, int w) {
    (void)d; (void)dl; (void)s; (void)sl; (void)b; (void)v; (void)w; return -1;
}
int BZ2_bzBuffToBuffDecompress(char *d, unsigned int *dl, char *s, unsigned int sl, int sm, int v) {
    (void)d; (void)dl; (void)s; (void)sl; (void)sm; (void)v; return -1;
}
const char *BZ2_bzlibVersion(void) { return "1.0.8-stub"; }

int deflateInit_(void *strm, int level, const char *ver, int sz) { (void)strm; (void)level; (void)ver; (void)sz; return -1; }
int deflate(void *strm, int flush) { (void)strm; (void)flush; return -1; }
int deflateEnd(void *strm) { (void)strm; return 0; }
unsigned long deflateBound(void *strm, unsigned long len) { (void)strm; return len + 64; }

// ---- stat() over ov_open / ov_listdir ----
#include <sys/stat.h>

int stat(const char *path, struct stat *st) {
    if (!path || !st) return -1;
    char pbuf[256];
    const char *p = ov_norm_path(path, pbuf, sizeof(pbuf));
    char clean[256];
    strncpy(clean, p, sizeof(clean) - 1);
    clean[sizeof(clean) - 1] = '\0';
    size_t len = strlen(clean);
    while (len > 1 && clean[len - 1] == '/') clean[--len] = '\0';
    memset(st, 0, sizeof(*st));
    if (strcmp(clean, "/") == 0) {
        st->st_mode = S_IFDIR | 0755;
        return 0;
    }
    // Check parent directory entry for exact OV_ATTR_DIR flag
    char parent[256];
    const char *slash = strrchr(clean, '/');
    const char *base = slash ? slash + 1 : clean;
    if (!slash || slash == clean) {
        strcpy(parent, "/");
    } else {
        size_t plen = (size_t)(slash - clean);
        if (plen >= sizeof(parent)) plen = sizeof(parent) - 1;
        memcpy(parent, clean, plen);
        parent[plen] = '\0';
    }
    ov_dirent_t *ents = (ov_dirent_t *)malloc(128 * sizeof(ov_dirent_t));
    if (ents) {
        int n = ov_listdir(parent, ents, 128);
        for (int i = 0; i < n; i++) {
            const char *nm = ents[i].clean_name[0] ? ents[i].clean_name : ents[i].name;
            if (strcasecmp(nm, base) == 0) {
                int is_dir = (ents[i].attr & OV_ATTR_DIR) != 0;
                uint32_t fsz = ents[i].size;
                free(ents);
                st->st_mode = is_dir ? (S_IFDIR | 0755) : (S_IFREG | 0644);
                st->st_size = is_dir ? 0 : (off_t)fsz;
                return 0;
            }
        }
        free(ents);
    }
    return -1;
}

// ---- MP3 stubs ----
qboolean Sound_LoadMPG(const char *name, const byte *buffer, fs_offset_t filesize) { (void)name; (void)buffer; (void)filesize; return false; }
void *Stream_OpenMPG(const char *filename) { (void)filename; return NULL; }
int Stream_ReadMPG(void *stream, int bytes, void *buffer) { (void)stream; (void)bytes; (void)buffer; return 0; }
int Stream_SetPosMPG(void *stream, int newpos) { (void)stream; (void)newpos; return -1; }
int Stream_GetPosMPG(void *stream) { (void)stream; return 0; }
void Stream_FreeMPG(void *stream) { (void)stream; }
