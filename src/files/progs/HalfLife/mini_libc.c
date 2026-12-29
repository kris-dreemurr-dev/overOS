#include "ovos.h"   // общие обёртки сисколов (src/lib)
#include <stddef.h>
#include <stdarg.h>

extern void devos_set_palette(const uint8_t* raw_rgb);

// 1. Предварительное объявление strlen (полная реализация лежит ниже)
size_t strlen(const char* s);

// -----------------------------------------------------------------------------
// ВЫВОД НА ЭКРАН DEVOS ЧЕРЕЗ VFS (FD 1 -> /dev/tty)
// -----------------------------------------------------------------------------



extern void q2_log(const char* str);

void sys_print(const char* str) {
    if (!str) return;
    q2_log(str);
}

void* stderr = (void*)2;
void* stdout = (void*)1;
void* stdin  = (void*)0;

int vsnprintf(char* str, size_t size, const char* format, va_list ap);

int puts(const char* s) {
    if (s) {
        sys_print(s);
        sys_print("\n");
    }
    return 0;
}

int putchar(int c) {
    char buf[2] = { (char)c, 0 };
    sys_print(buf);
    return c;
}

int putc(int c, void* stream) { (void)stream; return putchar(c); }
int fputc(int c, void* stream) { (void)stream; return putchar(c); }
int fflush(void* stream) { (void)stream; return 0; }

int printf(const char* fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int res = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    sys_print(buf);
    return res;
}

int fprintf(void* stream, const char* fmt, ...) {
    (void)stream;
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int res = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    sys_print(buf);
    return res;
}

int vfprintf(void* stream, const char* fmt, va_list ap) {
    (void)stream;
    char buf[512];
    int res = vsnprintf(buf, sizeof(buf), fmt, ap);
    sys_print(buf);
    return res;
}

// -----------------------------------------------------------------------------
// ПАМЯТЬ И КУЧА (RING 3)
// -----------------------------------------------------------------------------
static uintptr_t g_heap_top = 0x01600000;

// Побайтовые memcpy/memset/memmove были реальным узким местом для движков вроде
// Doom/Quake (софтверный рендерер гоняет их по своим внутренним буферам каждый
// кадр, независимо от разрешения экрана). Ниже — та же логика блоками по 8 байт
// (uint64_t) с байтовым хвостом, в духе rep movsq, который уже используется в
// flush_buffer(). Быстрый путь включается только когда dest/src одинаково
// выровнены по 8 байт (обычный случай для буферов кадра/кучи) — иначе честно
// откатываемся на побайтовый цикл, который всегда корректен.

void* memset(void* dest, int c, size_t n) {
    uint8_t* d = (uint8_t*)dest;
    uint8_t byte = (uint8_t)c;

    while (n && ((uintptr_t)d & 7)) { *d++ = byte; n--; }   // довыравниваем начало

    if (n >= 8) {
        uint64_t pattern = (uint64_t)byte * 0x0101010101010101ULL;
        uint64_t* d64 = (uint64_t*)d;
        size_t words = n / 8;
        for (size_t i = 0; i < words; i++) d64[i] = pattern;
        d += words * 8;
        n -= words * 8;
    }

    while (n--) *d++ = byte;   // хвост < 8 байт
    return dest;
}

void* memcpy(void* dest, const void* src, size_t n) {
    uint8_t* d = (uint8_t*)dest;
    const uint8_t* s = (const uint8_t*)src;

    if ((((uintptr_t)d ^ (uintptr_t)s) & 7) == 0) {   // одинаковое выравнивание по 8
        while (n && ((uintptr_t)d & 7)) { *d++ = *s++; n--; }

        size_t words = n / 8;
        uint64_t* d64 = (uint64_t*)d;
        const uint64_t* s64 = (const uint64_t*)s;
        for (size_t i = 0; i < words; i++) d64[i] = s64[i];
        d += words * 8;
        s += words * 8;
        n -= words * 8;
    }

    while (n--) *d++ = *s++;   // хвост, либо весь n при разном выравнивании
    return dest;
}

void* memmove(void* dest, const void* src, size_t n) {
    uint8_t* d = (uint8_t*)dest;
    const uint8_t* s = (const uint8_t*)src;
    if (d == s || n == 0) return dest;

    if (d < s) {
        if ((((uintptr_t)d ^ (uintptr_t)s) & 7) == 0) {
            while (n && ((uintptr_t)d & 7)) { *d++ = *s++; n--; }
            size_t words = n / 8;
            uint64_t* d64 = (uint64_t*)d;
            const uint64_t* s64 = (const uint64_t*)s;
            for (size_t i = 0; i < words; i++) d64[i] = s64[i];
            d += words * 8;
            s += words * 8;
            n -= words * 8;
        }
        while (n--) *d++ = *s++;
    } else {
        d += n;
        s += n;
        if ((((uintptr_t)d ^ (uintptr_t)s) & 7) == 0) {
            while (n && ((uintptr_t)d & 7)) { *--d = *--s; n--; }
            size_t words = n / 8;
            for (size_t i = 0; i < words; i++) {
                d -= 8;
                s -= 8;
                *(uint64_t*)d = *(uint64_t*)s;
            }
            n -= words * 8;
        }
        while (n--) { *--d = *--s; }
    }
    return dest;
}

static void* sbrk(int64_t increment) { return ov_sbrk(increment); }

void* malloc(size_t size) {
    if (size == 0 || size > 256 * 1024 * 1024) return NULL;

    size = (size + 15) & ~15; // Выравнивание по 16 байт
    void* ptr = sbrk((int64_t)size);
    if (ptr == (void*)-1) {
        sys_print("\n>>> [DOOM LIBC] Out of memory via sys_brk! <<<\n");
        return NULL;
    }
    memset(ptr, 0, size);
    return ptr;
}

void* calloc(size_t num, size_t size) {
    return malloc(num * size);
}

void* realloc(void* ptr, size_t size) {
    void* new_ptr = malloc(size);
    if (ptr && new_ptr) memcpy(new_ptr, ptr, size);
    return new_ptr;
}

void free(void* ptr) {
    (void)ptr;
}
// -----------------------------------------------------------------------------
// МАТЕМАТИКА
// -----------------------------------------------------------------------------
double fabs(double x) { return (x < 0.0) ? -x : x; }
float fabsf(float x) { return (x < 0.0f) ? -x : x; }
int abs(int j) { return (j < 0) ? -j : j; }

// -----------------------------------------------------------------------------
// СТРОКИ И ЧИСЛА
// -----------------------------------------------------------------------------
size_t strlen(const char* s) {
    size_t len = 0;
    while (s && s[len]) len++;
    return len;
}

int strcmp(const char* s1, const char* s2) {
    while (*s1 && (*s1 == *s2)) { s1++; s2++; }
    return *(const unsigned char*)s1 - *(const unsigned char*)s2;
}

int strncmp(const char* s1, const char* s2, size_t n) {
    while (n && *s1 && (*s1 == *s2)) { s1++; s2++; n--; }
    if (n == 0) return 0;
    return *(const unsigned char*)s1 - *(const unsigned char*)s2;
}

int strcasecmp(const char* s1, const char* s2) {
    while (*s1 && *s2) {
        char c1 = (*s1 >= 'A' && *s1 <= 'Z') ? *s1 + 32 : *s1;
        char c2 = (*s2 >= 'A' && *s2 <= 'Z') ? *s2 + 32 : *s2;
        if (c1 != c2) return (unsigned char)c1 - (unsigned char)c2;
        s1++; s2++;
    }
    return (unsigned char)*s1 - (unsigned char)*s2;
}

int strncasecmp(const char* s1, const char* s2, size_t n) {
    if (n == 0) return 0;

    while (n-- > 0) {
        unsigned char c1 = (unsigned char)*s1++;
        unsigned char c2 = (unsigned char)*s2++;

        if (c1 >= 'A' && c1 <= 'Z') c1 += 32;
        if (c2 >= 'A' && c2 <= 'Z') c2 += 32;

        if (c1 != c2) {
            return c1 - c2;
        }
        if (c1 == '\0') {
            return 0;
        }
    }
    return 0;
}
char* strcpy(char* dest, const char* src) {
    char* d = dest;
    while ((*d++ = *src++));
    return dest;
}

char* strncpy(char* dest, const char* src, size_t n) {
    size_t i;
    for (i = 0; i < n && src[i] != '\0'; i++) dest[i] = src[i];
    for ( ; i < n; i++) dest[i] = '\0';
    return dest;
}

char* strcat(char* dest, const char* src) {
    char* d = dest;
    while (*d) d++;
    while ((*d++ = *src++));
    return dest;
}

char* strchr(const char* s, int c) {
    while (*s) {
        if (*s == (char)c) return (char*)s;
        s++;
    }
    return (c == 0) ? (char*)s : NULL;
}

char* strrchr(const char* s, int c) {
    const char* last = NULL;
    do {
        if (*s == (char)c) last = s;
    } while (*s++);
    return (char*)last;
}

char* strstr(const char* haystack, const char* needle) {
    if (!*needle) return (char*)haystack;
    for (; *haystack; haystack++) {
        if (*haystack == *needle) {
            const char *h = haystack, *n = needle;
            while (*h && *n && *h == *n) { h++; n++; }
            if (!*n) return (char*)haystack;
        }
    }
    return NULL;
}

char* strdup(const char* s) {
    if (!s) return NULL;
    size_t len = strlen(s);
    char* d = (char*)malloc(len + 1);
    if (d) memcpy(d, s, len + 1);
    return d;
}

long strtol(const char* nptr, char** endptr, int base) {
    while (*nptr == ' ' || *nptr == '\t' || *nptr == '\n' || *nptr == '\r') nptr++;
    int sign = 1;
    if (*nptr == '-') { sign = -1; nptr++; }
    else if (*nptr == '+') { nptr++; }

    if (base == 0) {
        if (*nptr == '0') {
            if (nptr[1] == 'x' || nptr[1] == 'X') { base = 16; nptr += 2; }
            else base = 8;
        } else base = 10;
    } else if (base == 16 && *nptr == '0' && (nptr[1] == 'x' || nptr[1] == 'X')) {
        nptr += 2;
    }

    long res = 0;
    while (*nptr) {
        int digit;
        if (*nptr >= '0' && *nptr <= '9') digit = *nptr - '0';
        else if (*nptr >= 'a' && *nptr <= 'f') digit = *nptr - 'a' + 10;
        else if (*nptr >= 'A' && *nptr <= 'F') digit = *nptr - 'A' + 10;
        else break;
        if (digit >= base) break;
        res = res * base + digit;
        nptr++;
    }
    if (endptr) *endptr = (char*)nptr;
    return res * sign;
}

double strtod(const char* nptr, char** endptr) {
    while (*nptr == ' ' || *nptr == '\t') nptr++;
    double sign = 1.0;
    if (*nptr == '-') { sign = -1.0; nptr++; }
    else if (*nptr == '+') { nptr++; }
    double val = 0.0;
    while (*nptr >= '0' && *nptr <= '9') {
        val = val * 10.0 + (*nptr - '0');
        nptr++;
    }
    if (*nptr == '.') {
        nptr++;
        double div = 10.0;
        while (*nptr >= '0' && *nptr <= '9') {
            val += (*nptr - '0') / div;
            div *= 10.0;
            nptr++;
        }
    }
    if (endptr) *endptr = (char*)nptr;
    return val * sign;
}

int atoi(const char* s) { return (int)strtol(s, NULL, 10); }

// -----------------------------------------------------------------------------
// ТАБЛИЦА CTYPE
// -----------------------------------------------------------------------------
static int32_t g_toupper_table[384];
static int32_t* g_toupper_ptr = &g_toupper_table[128];

const int32_t** __ctype_toupper_loc(void) {
    static int initialized = 0;
    if (!initialized) {
        for (int i = 0; i < 256; i++) {
            g_toupper_table[128 + i] = (i >= 'a' && i <= 'z') ? (i - 32) : i;
        }
        initialized = 1;
    }
    return (const int32_t**)&g_toupper_ptr;
}

static uint16_t g_ctype_b_table[384];
static uint16_t* g_ctype_b_ptr = &g_ctype_b_table[128];

const uint16_t** __ctype_b_loc(void) {
    static int initialized = 0;
    if (!initialized) {
        for (int i = 0; i < 256; i++) {
            uint16_t mask = 0;
            if (i >= 'A' && i <= 'Z') mask |= 0x0100;
            if (i >= 'a' && i <= 'z') mask |= 0x0200;
            if (i >= '0' && i <= '9') mask |= 0x0800;
            if (i >= 0x20 && i <= 0x7E) mask |= 0x4000;
            if (i == ' ' || i == '\t' || i == '\n' || i == '\r') mask |= 0x2000;
            g_ctype_b_table[128 + i] = mask;
        }
        initialized = 1;
    }
    return (const uint16_t**)&g_ctype_b_ptr;
}

int toupper(int c) { return (c >= 'a' && c <= 'z') ? (c - 32) : c; }
int tolower(int c) { return (c >= 'A' && c <= 'Z') ? (c + 32) : c; }

// -----------------------------------------------------------------------------
// ФОРМАТИРОВАНИЕ
// -----------------------------------------------------------------------------
static int vsscanf_impl(const char* str, const char* format, va_list ap) {
    int count = 0;
    while (*format && *str) {
        if (*format == ' ' || *format == '\t' || *format == '\n' || *format == '\r') {
            while (*format == ' ' || *format == '\t' || *format == '\n' || *format == '\r') format++;
            while (*str == ' ' || *str == '\t' || *str == '\n' || *str == '\r') str++;
            continue;
        }
        if (*format == '%') {
            format++;
            if (*format == '%') {
                if (*str != '%') break;
                format++; str++;
                continue;
            }
            int is_long = 0;
            while (*format >= '0' && *format <= '9') format++;
            if (*format == 'l') { is_long = 1; format++; }
            while (*str == ' ' || *str == '\t' || *str == '\n' || *str == '\r') str++;
            if (!*str) break;

            if (*format == 'd' || *format == 'i') {
                format++;
                int sign = 1;
                if (*str == '-') { sign = -1; str++; }
                else if (*str == '+') { str++; }
                long val = 0; int read = 0;
                while (*str >= '0' && *str <= '9') {
                    val = val * 10 + (*str - '0');
                    str++; read = 1;
                }
                if (!read) break;
                if (is_long) *va_arg(ap, long*) = val * sign;
                else         *va_arg(ap, int*)  = (int)(val * sign);
                count++;
            } else if (*format == 'u') {
                format++;
                unsigned long val = 0; int read = 0;
                while (*str >= '0' && *str <= '9') {
                    val = val * 10 + (unsigned long)(*str - '0');
                    str++; read = 1;
                }
                if (!read) break;
                if (is_long) *va_arg(ap, unsigned long*) = val;
                else         *va_arg(ap, unsigned int*)  = (unsigned int)val;
                count++;
            } else if (*format == 'x' || *format == 'X') {
                format++;
                if (str[0] == '0' && (str[1] == 'x' || str[1] == 'X')) str += 2;
                unsigned long val = 0; int read = 0;
                while ((*str >= '0' && *str <= '9') || (*str >= 'a' && *str <= 'f') || (*str >= 'A' && *str <= 'F')) {
                    unsigned int d = 0;
                    if (*str >= '0' && *str <= '9') d = (unsigned int)(*str - '0');
                    else if (*str >= 'a' && *str <= 'f') d = (unsigned int)(*str - 'a' + 10);
                    else d = (unsigned int)(*str - 'A' + 10);
                    val = (val << 4) | d;
                    str++; read = 1;
                }
                if (!read) break;
                if (is_long) *va_arg(ap, unsigned long*) = val;
                else         *va_arg(ap, unsigned int*)  = (unsigned int)val;
                count++;
            } else if (*format == 'f' || *format == 'g' || *format == 'e' || *format == 'F' || *format == 'G' || *format == 'E') {
                format++;
                double sign = 1.0;
                if (*str == '-') { sign = -1.0; str++; }
                else if (*str == '+') { str++; }
                double val = 0.0; int read = 0;
                while (*str >= '0' && *str <= '9') {
                    val = val * 10.0 + (double)(*str - '0');
                    str++; read = 1;
                }
                if (*str == '.') {
                    str++;
                    double frac = 0.1;
                    while (*str >= '0' && *str <= '9') {
                        val += (double)(*str - '0') * frac;
                        frac *= 0.1;
                        str++; read = 1;
                    }
                }
                if (read && (*str == 'e' || *str == 'E')) {
                    str++;
                    int esign = 1, expv = 0;
                    if (*str == '-') { esign = -1; str++; }
                    else if (*str == '+') { str++; }
                    while (*str >= '0' && *str <= '9') { expv = expv * 10 + (*str - '0'); str++; }
                    while (expv-- > 0) val = (esign > 0) ? (val * 10.0) : (val * 0.1);
                }
                if (!read) break;
                val *= sign;
                if (is_long) *va_arg(ap, double*) = val;
                else         *va_arg(ap, float*)  = (float)val;
                count++;
            } else if (*format == 's') {
                format++;
                char* out = va_arg(ap, char*);
                int read = 0;
                while (*str && *str != ' ' && *str != '\t' && *str != '\n' && *str != '\r') {
                    *out++ = *str++;
                    read = 1;
                }
                *out = '\0';
                if (!read) break;
                count++;
            } else if (*format == 'c') {
                format++;
                *va_arg(ap, char*) = *str++;
                count++;
            } else {
                break;
            }
        } else {
            if (*format != *str) break;
            format++;
            str++;
        }
    }
    return count;
}

int __isoc23_sscanf(const char* s, const char* format, ...) __attribute__((alias("sscanf")));
int sscanf(const char* s, const char* format, ...) {
    va_list ap;
    va_start(ap, format);
    int ret = vsscanf_impl(s, format, ap);
    va_end(ap);
    return ret;
}

int __isoc99_sscanf(const char* s, const char* format, ...) {
    va_list ap;
    va_start(ap, format);
    int ret = vsscanf_impl(s, format, ap);
    va_end(ap);
    return ret;
}

int vsnprintf(char* str, size_t size, const char* format, va_list ap) {
    if (!str || size == 0) return 0;
    size_t idx = 0;

    while (*format && idx + 1 < size) {
        if (*format != '%') {
            str[idx++] = *format++;
            continue;
        }
        format++;
        if (!*format) break;
        if (*format == '%') { str[idx++] = '%'; format++; continue; }

        int left_align = 0, zero_pad = 0, plus_sign = 0, space_sign = 0;
        for (;;) {
            if (*format == '-')      { left_align = 1; format++; }
            else if (*format == '0') { zero_pad = 1;   format++; }
            else if (*format == '+') { plus_sign = 1;  format++; }
            else if (*format == ' ') { space_sign = 1; format++; }
            else if (*format == '#') { format++; }
            else break;
        }

        int width = 0;
        if (*format == '*') {
            width = va_arg(ap, int);
            if (width < 0) { left_align = 1; width = -width; }
            format++;
        } else {
            while (*format >= '0' && *format <= '9') {
                width = width * 10 + (*format - '0');
                format++;
            }
        }

        int prec = -1;
        if (*format == '.') {
            format++;
            prec = 0;
            if (*format == '*') {
                prec = va_arg(ap, int);
                format++;
            } else {
                while (*format >= '0' && *format <= '9') {
                    prec = prec * 10 + (*format - '0');
                    format++;
                }
            }
        }

        int is_long = 0;
        if (*format == 'l') {
            is_long = 1; format++;
            if (*format == 'l') { is_long = 2; format++; }
        } else if (*format == 'z' || *format == 't') {
            is_long = 2; format++;
        } else if (*format == 'h') {
            format++;
            if (*format == 'h') format++;
        }

        char spec = *format++;
        if (!spec) break;

        if (spec == 's') {
            const char* s = va_arg(ap, const char*);
            if (!s) s = "(null)";
            int slen = 0;
            while (s[slen] && (prec < 0 || slen < prec)) slen++;
            int pad = (width > slen) ? (width - slen) : 0;
            if (!left_align) { while (pad-- > 0 && idx + 1 < size) str[idx++] = ' '; }
            for (int i = 0; i < slen && idx + 1 < size; i++) str[idx++] = s[i];
            if (left_align)  { while (pad-- > 0 && idx + 1 < size) str[idx++] = ' '; }
        } else if (spec == 'c') {
            char c = (char)va_arg(ap, int);
            int pad = (width > 1) ? (width - 1) : 0;
            if (!left_align) { while (pad-- > 0 && idx + 1 < size) str[idx++] = ' '; }
            if (idx + 1 < size) str[idx++] = c;
            if (left_align)  { while (pad-- > 0 && idx + 1 < size) str[idx++] = ' '; }
        } else if (spec == 'd' || spec == 'i') {
            long long val = is_long ? va_arg(ap, long long) : (long long)va_arg(ap, int);
            char sign = 0;
            unsigned long long uval;
            if (val < 0) { sign = '-'; uval = (unsigned long long)(-val); }
            else {
                if (plus_sign) sign = '+';
                else if (space_sign) sign = ' ';
                uval = (unsigned long long)val;
            }
            char buf[32]; int bidx = 0;
            if (uval == 0) buf[bidx++] = '0';
            else { while (uval > 0 && bidx < 31) { buf[bidx++] = (char)('0' + (uval % 10)); uval /= 10; } }
            int min_digits = (prec >= 0) ? prec : (zero_pad && !left_align && width > (sign ? 1 : 0) ? width - (sign ? 1 : 0) : 1);
            while (bidx < min_digits && bidx < 31) buf[bidx++] = '0';
            int tot = bidx + (sign ? 1 : 0);
            int pad = (width > tot) ? (width - tot) : 0;
            if (!left_align) { while (pad-- > 0 && idx + 1 < size) str[idx++] = ' '; }
            if (sign && idx + 1 < size) str[idx++] = sign;
            while (bidx > 0 && idx + 1 < size) str[idx++] = buf[--bidx];
            if (left_align)  { while (pad-- > 0 && idx + 1 < size) str[idx++] = ' '; }
        } else if (spec == 'u' || spec == 'x' || spec == 'X' || spec == 'p') {
            unsigned long long uval;
            if (spec == 'p') uval = (unsigned long long)(uintptr_t)va_arg(ap, void*);
            else uval = is_long ? va_arg(ap, unsigned long long) : (unsigned long long)va_arg(ap, unsigned int);
            unsigned int base = (spec == 'u') ? 10 : 16;
            const char* digits = (spec == 'X') ? "0123456789ABCDEF" : "0123456789abcdef";
            char buf[32]; int bidx = 0;
            if (uval == 0) buf[bidx++] = '0';
            else { while (uval > 0 && bidx < 31) { buf[bidx++] = digits[uval % base]; uval /= base; } }
            int min_digits = (prec >= 0) ? prec : (zero_pad && !left_align && width > 0 ? width : 1);
            while (bidx < min_digits && bidx < 31) buf[bidx++] = '0';
            int pad = (width > bidx) ? (width - bidx) : 0;
            if (!left_align) { while (pad-- > 0 && idx + 1 < size) str[idx++] = ' '; }
            if (spec == 'p' && idx + 2 < size) { str[idx++] = '0'; str[idx++] = 'x'; }
            while (bidx > 0 && idx + 1 < size) str[idx++] = buf[--bidx];
            if (left_align)  { while (pad-- > 0 && idx + 1 < size) str[idx++] = ' '; }
        } else if (spec == 'f' || spec == 'F' || spec == 'g' || spec == 'G' || spec == 'e' || spec == 'E') {
            double dv = va_arg(ap, double);
            if (dv != dv) { // NaN
                const char* ns = "nan";
                while (*ns && idx + 1 < size) str[idx++] = *ns++;
            } else {
                int fprec = (prec >= 0) ? prec : 2;
                if (fprec > 6) fprec = 6;
                if (dv < 0.0) { if (idx + 1 < size) str[idx++] = '-'; dv = -dv; }
                long long ip = (long long)dv;
                double frac = dv - (double)ip;
                char buf[32]; int bidx = 0;
                if (ip == 0) buf[bidx++] = '0';
                else { while (ip > 0 && bidx < 31) { buf[bidx++] = (char)('0' + (ip % 10)); ip /= 10; } }
                while (bidx > 0 && idx + 1 < size) str[idx++] = buf[--bidx];
                if (fprec > 0 && idx + 1 < size) {
                    str[idx++] = '.';
                    for (int p = 0; p < fprec && idx + 1 < size; p++) {
                        frac *= 10.0;
                        int d = (int)frac;
                        if (d < 0) d = 0;
                        if (d > 9) d = 9;
                        str[idx++] = (char)('0' + d);
                        frac -= (double)d;
                    }
                }
            }
        } else {
            if (idx + 1 < size) str[idx++] = spec;
        }
    }
    str[idx] = '\0';
    return (int)idx;
}

int snprintf(char* str, size_t size, const char* format, ...) {
    va_list ap;
    va_start(ap, format);
    int res = vsnprintf(str, size, format, ap);
    va_end(ap);
    return res;
}

int sprintf(char* str, const char* format, ...) {
    va_list ap;
    va_start(ap, format);
    int res = vsnprintf(str, 1024, format, ap);
    va_end(ap);
    return res;
}

// -----------------------------------------------------------------------------
// СИСТЕМНЫЕ ВЫЗОВЫ И ЗАВЕРШЕНИЕ
// -----------------------------------------------------------------------------
static int g_errno = 0;
int* __errno_location(void) { return &g_errno; }

int system(const char* command) { (void)command; return 0; }
int remove(const char* pathname) { (void)pathname; return 0; }
int mkdir(const char* pathname, unsigned int mode) {
    (void)mode;
    if (!pathname || !pathname[0]) return -1;
    char norm[256];
    if (pathname[0] == '.' && pathname[1] == '/') {
        snprintf(norm, sizeof(norm), "/programs/HalfLife/%s", pathname + 2);
        pathname = norm;
    } else if (pathname[0] != '/') {
        snprintf(norm, sizeof(norm), "/programs/HalfLife/%s", pathname);
        pathname = norm;
    }
    ov_mkdir(pathname);
    return 0;
}

void exit(int status) {
    if (status != 0) {
        sys_print("\n>>> [MINI_LIBC] exit() with code: ");
        char buf[16];
        int s = status, p = 0;
        if (s < 0) { sys_print("-"); s = -s; }
        if (s == 0) buf[p++] = '0';
        char tmp[16]; int tp = 0;
        while (s > 0) { tmp[tp++] = '0' + (s % 10); s /= 10; }
        while (tp > 0) buf[p++] = tmp[--tp];
        buf[p] = '\0';
        sys_print(buf);
        sys_print("\n");
    }

    if (status >= 0x01000000 && status < 0x02000000) {
        sys_print(">>> [ERROR TEXT]: ");
        sys_print((const char*)(uintptr_t)status);
        sys_print("\n");
    }

    ov_exit(status);
}

void abort(void) { exit(1); }

// -----------------------------------------------------------------------------
// ФАЙЛОВАЯ СИСТЕМА, СОХРАНЕНИЯ И КОНФИГИ (RING 3)
// -----------------------------------------------------------------------------
#define WAD_RAM_ADDR 0x05000000


#define MAX_FILES     64
#define FBUF_SIZE     65536
#define MAX_RAM_PAKS  16

extern void q2_loading_progress(const char* name, int64_t done, int64_t total);

typedef struct {
    char     basename[64];
    uint8_t* data;
    int64_t  size;
} ram_pak_t;

static ram_pak_t g_ram_paks[MAX_RAM_PAKS];
static int       g_num_ram_paks = 0;

typedef struct {
    int        is_open;
    int        fd;
    int        is_write;
    int        eof;
    int64_t    file_pos;   // логическая позиция чтения
    int64_t    buf_start;  // смещение в файле, с которого лежит buf[]
    int        buf_len;    // сколько валидных байт в buf[]
    uint8_t*   buf;        // 64 КБ кэш чтения
    ram_pak_t* pak;        // если != NULL — весь .pak в RAM (0 USB I/O в игре!)
} devos_file_t;

static devos_file_t g_files[MAX_FILES];

static const char* get_base_name(const char* path) {
    const char* base = path;
    for (const char* p = path; *p; p++) {
        if (*p == '/' || *p == '\\') base = p + 1;
    }
    return base;
}

static int is_pak_filename(const char* name) {
    size_t n = strlen(name);
    if (n < 4) return 0;
    const char* e = name + n - 4;
    if (e[0] != '.') return 0;
    if ((e[1] == 'p' || e[1] == 'P') && (e[2] == 'a' || e[2] == 'A') && (e[3] == 'k' || e[3] == 'K')) return 1;
    if ((e[1] == 'p' || e[1] == 'P') && (e[2] == 'k' || e[2] == 'K') && e[3] == '3') return 1;
    return 0;
}

int q2_is_pak_only_asset(const char* path) {
    if (!path) return 0;
    static const char* const dirs[] = {
        "/textures/", "/models/", "/sound/", "/maps/", "/pics/",
        "/env/", "/sprites/", "/players/", "/video/", "/music/",
        "/demos/", "/scripts/", NULL
    };
    for (int i = 0; dirs[i]; i++) {
        if (strstr(path, dirs[i])) return 1;
    }
    return 0;
}

void* fopen(const char* filename, const char* mode) {
    if (!filename || !filename[0] || !mode) return NULL;

    char norm_path[256];
    if (filename[0] == '.' && filename[1] == '/') {
        snprintf(norm_path, sizeof(norm_path), "/programs/HalfLife/%s", filename + 2);
        filename = norm_path;
    } else if (filename[0] != '/') {
        snprintf(norm_path, sizeof(norm_path), "/programs/HalfLife/%s", filename);
        filename = norm_path;
    }

    int is_write = (mode[0] == 'w' || mode[0] == 'a' || strchr(mode, '+') != NULL);

    devos_file_t* f = NULL;
    for (int i = 0; i < MAX_FILES; i++) {
        if (!g_files[i].is_open) { f = &g_files[i]; break; }
    }
    if (!f) return NULL;

    // Последовательный RAM-кэш .pak пачками по 8 МБ (всего 6 чтений -> <7 с один раз,
    // после этого все карты и ассеты грузятся из RAM за 0.2 с без единого фриза!)
    if (!is_write && is_pak_filename(filename)) {
        const char* base = get_base_name(filename);
        for (int i = 0; i < g_num_ram_paks; i++) {
            if (strcmp(g_ram_paks[i].basename, base) == 0) {
                f->is_open   = 1;
                f->fd        = -1;
                f->is_write  = 0;
                f->eof       = 0;
                f->file_pos  = 0;
                f->buf_start = -1;
                f->buf_len   = 0;
                f->pak       = &g_ram_paks[i];
                return f;
            }
        }
        int pfd = ov_open(filename, OV_O_RDONLY);
        if (pfd < 0) return NULL;
        int64_t psz = ov_lseek(pfd, 0, OV_SEEK_END);
        if (psz > 0 && psz <= (int64_t)(80 * 1024 * 1024) && g_num_ram_paks < MAX_RAM_PAKS) {
            uint8_t* mem = (uint8_t*)malloc((size_t)psz);
            if (mem) {
                const int64_t CHUNK = 8 * 1024 * 1024;
                int64_t done = 0;
                int ok = 1;
                while (done < psz) {
                    int64_t want = (psz - done > CHUNK) ? CHUNK : (psz - done);
                    ov_lseek(pfd, done, OV_SEEK_SET);
                    int64_t got = ov_read(pfd, mem + done, (uint64_t)want);
                    if (got <= 0) { ok = 0; break; }
                    done += got;
                    q2_loading_progress(base, done, psz);
                }
                if (ok && done == psz) {
                    ov_close(pfd);
                    ram_pak_t* rp = &g_ram_paks[g_num_ram_paks++];
                    size_t bl = strlen(base);
                    if (bl >= sizeof(rp->basename)) bl = sizeof(rp->basename) - 1;
                    memcpy(rp->basename, base, bl);
                    rp->basename[bl] = '\0';
                    rp->data = mem;
                    rp->size = psz;

                    f->is_open   = 1;
                    f->fd        = -1;
                    f->is_write  = 0;
                    f->eof       = 0;
                    f->file_pos  = 0;
                    f->buf_start = -1;
                    f->buf_len   = 0;
                    f->pak       = rp;
                    return f;
                }
            }
        }
        ov_lseek(pfd, 0, OV_SEEK_SET);
        f->is_open   = 1;
        f->fd        = pfd;
        f->is_write  = 0;
        f->eof       = 0;
        f->file_pos  = 0;
        f->buf_start = -1;
        f->buf_len   = 0;
        f->pak       = NULL;
        if (!f->buf) f->buf = (uint8_t*)malloc(FBUF_SIZE);
        return f;
    }

    int flags = OV_O_RDONLY;
    if (is_write) {
        if (strchr(mode, '+')) flags = OV_O_RDWR | OV_O_CREAT;
        else flags = OV_O_WRONLY | OV_O_CREAT;
        ov_create(filename);
    }

    int fd = ov_open(filename, flags);
    if (fd < 0) return NULL;
    int64_t start_pos = 0;
    if (mode[0] == 'a') {
        start_pos = ov_lseek(fd, 0, OV_SEEK_END);
        if (start_pos < 0) start_pos = 0;
    }

    f->is_open   = 1;
    f->fd        = fd;
    f->is_write  = is_write;
    f->eof       = 0;
    f->file_pos  = start_pos;
    f->buf_start = -1;
    f->buf_len   = 0;
    f->pak       = NULL;
    if (!is_write && !f->buf) {
        f->buf = (uint8_t*)malloc(FBUF_SIZE);
    }
    return f;
}

size_t fread(void* ptr, size_t size, size_t nmemb, void* stream) {
    if (!stream || !ptr || size == 0 || nmemb == 0) return 0;
    devos_file_t* f = (devos_file_t*)stream;
    if (!f->is_open) return 0;
    uint64_t total = (uint64_t)size * (uint64_t)nmemb;

    // Мгновенное чтение из RAM-кэша .pak (0 сисколов, 0 USB I/O!)
    if (f->pak) {
        ram_pak_t* rp = f->pak;
        if (f->file_pos >= rp->size) { f->eof = 1; return 0; }
        uint64_t avail = (uint64_t)(rp->size - f->file_pos);
        uint64_t take  = (total < avail) ? total : avail;
        memcpy(ptr, rp->data + f->file_pos, (size_t)take);
        f->file_pos += (int64_t)take;
        if (take < total) f->eof = 1;
        return (size_t)(take / (uint64_t)size);
    }

    // Быстрый путь: буферизованное чтение 64 КБ
    if (!f->is_write && f->buf && total <= FBUF_SIZE) {
        uint8_t* dst = (uint8_t*)ptr;
        uint64_t done = 0;
        while (done < total) {
            if (f->buf_start < 0 || f->file_pos < f->buf_start || f->file_pos >= f->buf_start + f->buf_len) {
                ov_lseek(f->fd, f->file_pos, OV_SEEK_SET);
                int64_t got = ov_read(f->fd, f->buf, FBUF_SIZE);
                if (got <= 0) { f->eof = 1; break; }
                f->buf_start = f->file_pos;
                f->buf_len   = (int)got;
            }
            int64_t in_off = f->file_pos - f->buf_start;
            uint64_t avail = (uint64_t)(f->buf_len - in_off);
            uint64_t take  = (total - done < avail) ? (total - done) : avail;
            memcpy(dst + done, f->buf + in_off, (size_t)take);
            f->file_pos += (int64_t)take;
            done += take;
        }
        return (size_t)(done / (uint64_t)size);
    }

    // Большие чтения (>64 КБ) напрямую с диска
    ov_lseek(f->fd, f->file_pos, OV_SEEK_SET);
    int64_t got = ov_read(f->fd, ptr, total);
    if (got <= 0) {
        f->eof = 1;
        return 0;
    }
    f->file_pos += got;
    if ((uint64_t)got < total) f->eof = 1;
    return (size_t)((uint64_t)got / (uint64_t)size);
}

size_t fwrite(const void* ptr, size_t size, size_t nmemb, void* stream) {
    if (!stream || !ptr || size == 0 || nmemb == 0) return 0;
    devos_file_t* f = (devos_file_t*)stream;
    if (!f->is_open || !f->is_write) return 0;
    uint64_t total = (uint64_t)size * (uint64_t)nmemb;
    int64_t put = ov_write(f->fd, ptr, total);
    if (put <= 0) return 0;
    f->file_pos += put;
    f->buf_start = -1;
    return (size_t)((uint64_t)put / (uint64_t)size);
}

int fclose(void* stream) {
    if (!stream) return 0;
    devos_file_t* f = (devos_file_t*)stream;
    if (!f->is_open) return 0;
    if (f->fd >= 0) ov_close(f->fd);
    f->is_open   = 0;
    f->fd        = -1;
    f->buf_start = -1;
    f->buf_len   = 0;
    f->pak       = NULL;
    return 0;
}

int fseek(void* stream, long offset, int whence) {
    if (!stream) return -1;
    devos_file_t* f = (devos_file_t*)stream;
    if (!f->is_open) return -1;
    if (f->pak) {
        int64_t np = f->file_pos;
        if (whence == OV_SEEK_SET)      np = (int64_t)offset;
        else if (whence == OV_SEEK_CUR) np = f->file_pos + (int64_t)offset;
        else if (whence == OV_SEEK_END) np = f->pak->size + (int64_t)offset;
        if (np < 0) np = 0;
        if (np > f->pak->size) np = f->pak->size;
        f->file_pos = np;
        f->eof = 0;
        return 0;
    }
    if (whence == OV_SEEK_SET && !f->is_write) {
        f->file_pos = (int64_t)offset;
        if (f->file_pos < 0) f->file_pos = 0;
        f->eof = 0;
        return 0;
    }
    if (whence == OV_SEEK_CUR && !f->is_write) {
        f->file_pos += (int64_t)offset;
        if (f->file_pos < 0) f->file_pos = 0;
        f->eof = 0;
        return 0;
    }
    int64_t r = ov_lseek(f->fd, (int64_t)offset, whence);
    if (r < 0) return -1;
    f->file_pos = r;
    f->eof = 0;
    return 0;
}

long ftell(void* stream) {
    if (!stream) return -1;
    devos_file_t* f = (devos_file_t*)stream;
    if (!f->is_open) return -1;
    return (long)f->file_pos;
}

int feof(void* stream) {
    if (!stream) return 1;
    return ((devos_file_t*)stream)->eof;
}

int rename(const char* oldpath, const char* newpath) {
    const char* base_old = get_base_name(oldpath);
    const char* base_new = get_base_name(newpath);

    int fd = ov_open(base_old, 0); // 0 = O_RDONLY
    if (fd < 0) return -1;

    uint8_t* temp_buf = malloc(512 * 1024);
    if (!temp_buf) { 
        ov_close(fd); 
        return -1; 
    }

    int sz = ov_read(fd, temp_buf, 512 * 1024);
    ov_close(fd);

    if (sz > 0) {
        int out_fd = ov_open(base_new, 1 | 0x40); // 1 = O_WRONLY, 0x40 = O_CREAT
        if (out_fd >= 0) {
            ov_write(out_fd, temp_buf, sz);
            ov_close(out_fd);
        }
    }

    free(temp_buf);
    return 0;
}

// Низкоуровневые POSIX обертки (на случай если Doom использует их для сейвов)
int open(const char* filename, int flags, ...) {
    void* stream = fopen(filename, (flags & 1) ? "wb" : "rb");
    return stream ? (int)((devos_file_t*)stream - g_files) + 100 : -1;
}

int close(int fd) {
    int idx = fd - 100;
    if (idx >= 0 && idx < MAX_FILES) {
        fclose(&g_files[idx]);
    }
    return 0;
}

int read(int fd, void* buf, size_t count) {
    int idx = fd - 100;
    if (idx >= 0 && idx < MAX_FILES) {
        return (int)fread(buf, 1, count, &g_files[idx]);
    }
    return -1;
}

int write(int fd, const void* buf, size_t count) {
    int idx = fd - 100;
    if (idx >= 0 && idx < MAX_FILES) {
        return (int)fwrite(buf, 1, count, &g_files[idx]);
    }
    return -1;
}

int lseek(int fd, int offset, int whence) {
    int idx = fd - 100;
    if (idx >= 0 && idx < MAX_FILES) {
        fseek(&g_files[idx], offset, whence);
        return (int)ftell(&g_files[idx]);
    }
    return -1;
}

int dup(int fd) {
    int idx = fd - 100;
    if (idx < 0 || idx >= MAX_FILES || !g_files[idx].is_open) return -1;
    devos_file_t* src = &g_files[idx];
    devos_file_t* dst = NULL;
    for (int i = 0; i < MAX_FILES; i++) {
        if (!g_files[i].is_open) { dst = &g_files[i]; break; }
    }
    if (!dst) return -1;
    if (src->pak) {
        dst->is_open   = 1;
        dst->fd        = -1;
        dst->is_write  = 0;
        dst->eof       = 0;
        dst->file_pos  = src->file_pos;
        dst->buf_start = -1;
        dst->buf_len   = 0;
        dst->pak       = src->pak;
        return (int)(dst - g_files) + 100;
    }
    return -1;
}

void wad_reset(void) {
    for (int i = 0; i < MAX_FILES; i++) {
        if (g_files[i].is_open) ov_close(g_files[i].fd);
        memset(&g_files[i], 0, sizeof(devos_file_t));
    }
}

// -----------------------------------------------------------------------------
// АЛГОРИТМЫ (QSORT)
// -----------------------------------------------------------------------------
static void swap_bytes(char *a, char *b, size_t size) {
    do {
        char tmp = *a;
        *a++ = *b;
        *b++ = tmp;
    } while (--size > 0);
}

void qsort(void *base, size_t num, size_t size, int (*cmp)(const void *, const void *)) {
    char *pi, *pj, *pn;
    char *a = (char *)base;

    if (num <= 1) return;

    pi = a + (num / 2) * size;
    swap_bytes(a, pi, size);
    pi = a;
    pj = a + size;
    pn = a + num * size;

    while (pj < pn) {
        if (cmp(pj, a) < 0) {
            pi += size;
            swap_bytes(pi, pj, size);
        }
        pj += size;
    }
    swap_bytes(a, pi, size);

    size_t left_num = (pi - a) / size;
    size_t right_num = num - left_num - 1;

    if (left_num > 1) qsort(a, left_num, size, cmp);
    if (right_num > 1) qsort(pi + size, right_num, size, cmp);
}

// -----------------------------------------------------------------------------
// РАНДОМИЗАЦИЯ
// -----------------------------------------------------------------------------
static unsigned long int next = 1;

int rand(void) {
    next = next * 1103515245 + 12345;
    return (unsigned int)(next / 65536) % 32768;
}

void srand(unsigned int seed) {
    next = seed;
}

// -----------------------------------------------------------------------------
// УПРАВЛЕНИЕ КОНТЕКСТОМ (SETJMP / LONGJMP x86_64)
// -----------------------------------------------------------------------------
__attribute__((naked)) int setjmp(void* env) {
    __asm__ volatile (
        ".globl _setjmp\n"
        "_setjmp:\n"
        "mov %%rbx, 0x00(%%rdi)\n"
        "mov %%rbp, 0x08(%%rdi)\n"
        "mov %%r12, 0x10(%%rdi)\n"
        "mov %%r13, 0x18(%%rdi)\n"
        "mov %%r14, 0x20(%%rdi)\n"
        "mov %%r15, 0x28(%%rdi)\n"
        "lea 8(%%rsp), %%rdx\n" // Сохраняем RSP до вызова функции
        "mov %%rdx, 0x30(%%rdi)\n"
        "mov (%%rsp), %%rdx\n"  // Сохраняем адрес возврата (RIP)
        "mov %%rdx, 0x38(%%rdi)\n"
        "xor %%eax, %%eax\n"    // Возвращаем 0 при первом вызове
        "ret\n"
        ::: "memory"
    );
}

__attribute__((naked)) void longjmp(void* env, int val) {
    __asm__ volatile (
        "mov %%esi, %%eax\n"
        "test %%eax, %%eax\n"
        "jnz 1f\n"
        "inc %%eax\n"           // longjmp не может вернуть 0
        "1:\n"
        "mov 0x00(%%rdi), %%rbx\n"
        "mov 0x08(%%rdi), %%rbp\n"
        "mov 0x10(%%rdi), %%r12\n"
        "mov 0x18(%%rdi), %%r13\n"
        "mov 0x20(%%rdi), %%r14\n"
        "mov 0x28(%%rdi), %%r15\n"
        "mov 0x30(%%rdi), %%rsp\n"
        "mov 0x38(%%rdi), %%rdx\n"
        "jmp *%%rdx\n"          // Прыжок по сохраненному RIP
        ::: "memory"
    );
}

typedef long time_t;
time_t time(time_t *tloc) {
    // Временно возвращаем тики таймера, чтобы движок не застрял в одном сиде
    uint32_t lo, hi;
    __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi));
    time_t current = lo; 
    if (tloc) *tloc = current;
    return current;
}

// -----------------------------------------------------------------------------
// МАТЕМАТИКА SSE2 / ЧИСТЫЙ C (без кривого x87 inline asm!)
// -----------------------------------------------------------------------------
static const double Q_PI      = 3.14159265358979323846;
static const double Q_HALF_PI = 1.57079632679489661923;
static const double Q_TWO_PI  = 6.28318530717958647692;

double sin(double x) {
    if (x != x) return 0.0;
    // Приводим x в [-pi, pi]
    int64_t k = (int64_t)(x / Q_TWO_PI);
    x -= (double)k * Q_TWO_PI;
    if (x >  Q_PI) x -= Q_TWO_PI;
    if (x < -Q_PI) x += Q_TWO_PI;
    // Приводим в [-pi/2, pi/2]
    if (x >  Q_HALF_PI) x =  Q_PI - x;
    if (x < -Q_HALF_PI) x = -Q_PI - x;
    double x2 = x * x;
    return x * (1.0 - x2 * (1.0/6.0 - x2 * (1.0/120.0 - x2 * (1.0/5040.0 - x2 * (1.0/362880.0 - x2 * (1.0/39916800.0))))));
}

double cos(double x) {
    return sin(x + Q_HALF_PI);
}

double sqrt(double x) {
    if (x <= 0.0 || x != x) return 0.0;
    double res;
    __asm__ volatile ("sqrtsd %1, %0" : "=x" (res) : "x" (x));
    return res;
}

double atan(double x) {
    if (x != x) return 0.0;
    int neg = 0;
    if (x < 0.0) { neg = 1; x = -x; }
    int inv = 0;
    if (x > 1.0) { inv = 1; x = 1.0 / x; }
    // Приводим к |x| <= tan(pi/12) ~ 0.2679 для высокой точности
    int shift = 0;
    if (x > 0.2679491924311227) {
        x = (x * 1.7320508075688772 - 1.0) / (1.7320508075688772 + x);
        shift = 1;
    }
    double x2 = x * x;
    double r = x * (1.0 - x2 * (1.0/3.0 - x2 * (1.0/5.0 - x2 * (1.0/7.0 - x2 * (1.0/9.0 - x2 * (1.0/11.0))))));
    if (shift) r += 0.5235987755982989; // pi/6
    if (inv)   r = Q_HALF_PI - r;
    return neg ? -r : r;
}

double atan2(double y, double x) {
    if (x > 0.0) return atan(y / x);
    if (x < 0.0) return (y >= 0.0) ? (atan(y / x) + Q_PI) : (atan(y / x) - Q_PI);
    if (y > 0.0) return  Q_HALF_PI;
    if (y < 0.0) return -Q_HALF_PI;
    return 0.0;
}

double floor(double x) {
    if (x != x) return 0.0;
    int64_t i = (int64_t)x;
    return (x < 0 && x != (double)i) ? (double)(i - 1) : (double)i;
}

double ceil(double x) {
    if (x != x) return 0.0;
    int64_t i = (int64_t)x;
    return (x > 0 && x != (double)i) ? (double)(i + 1) : (double)i;
}

// -----------------------------------------------------------------------------
// ВВОД/ВЫВОД И ФОРМАТИРОВАНИЕ (ДЛЯ QUAKE)
// -----------------------------------------------------------------------------
int vsprintf(char *str, const char *format, va_list ap) {
    return vsnprintf(str, 32768, format, ap);
}

int fgetc(void *stream) {
    unsigned char c = 0;
    if (fread(&c, 1, 1, stream) != 1) return -1;
    return (int)c;
}

int getc(void *stream) {
    return fgetc(stream);
}

int __isoc99_fscanf(void *stream, const char *format, ...) {
    if (!stream || !format) return -1;
    va_list ap;
    va_start(ap, format);
    int count = 0;
    while (*format) {
        if (*format == '%') {
            format++;
            if (*format == 'i' || *format == 'd') {
                int* out = va_arg(ap, int*);
                int c;
                do { c = fgetc(stream); } while (c == ' ' || c == '\t' || c == '\n' || c == '\r');
                int val = 0, sign = 1, read_any = 0;
                if (c == '-') { sign = -1; c = fgetc(stream); }
                else if (c == '+') { c = fgetc(stream); }
                while (c >= '0' && c <= '9') {
                    val = val * 10 + (c - '0');
                    read_any = 1;
                    c = fgetc(stream);
                }
                if (c >= 0) fseek(stream, -1, 1);
                if (read_any) { *out = val * sign; count++; }
            } else if (*format == 's') {
                char* out = va_arg(ap, char*);
                int c;
                do { c = fgetc(stream); } while (c == ' ' || c == '\t' || c == '\n' || c == '\r');
                int read_any = 0;
                while (c >= 0 && c != ' ' && c != '\t' && c != '\n' && c != '\r') {
                    *out++ = (char)c;
                    read_any = 1;
                    c = fgetc(stream);
                }
                *out = '\0';
                if (c >= 0) fseek(stream, -1, 1);
                if (read_any) count++;
            }
        } else if (*format == ' ' || *format == '\t' || *format == '\n' || *format == '\r') {
            int c;
            do { c = fgetc(stream); } while (c == ' ' || c == '\t' || c == '\n' || c == '\r');
            if (c >= 0) fseek(stream, -1, 1);
        } else {
            int c = fgetc(stream);
            if (c != (unsigned char)*format) {
                if (c >= 0) fseek(stream, -1, 1);
                break;
            }
        }
        format++;
    }
    va_end(ap);
    return count == 0 ? -1 : count;
}

int fscanf(void *stream, const char *format, ...) __attribute__((alias("__isoc99_fscanf")));

// -----------------------------------------------------------------------------
// ТАНГЕНС, СТЕПЕНЬ И ОШИБКИ (ДЛЯ QUAKE)
// -----------------------------------------------------------------------------

double tan(double x) {
    double c = cos(x);
    if (c > -1e-12 && c < 1e-12) return (c >= 0.0) ? 1e12 : -1e12;
    return sin(x) / c;
}

// Чистый C pow(x, y) без x87-ассемблера (нужно для gammatable в sw_main.c!)
static double q_exp(double x) {
    if (x > 80.0) return 1e35;
    if (x < -80.0) return 0.0;
    // exp(x) = 2^k * exp(r), |r| <= ln(2)/2
    const double LN2 = 0.69314718055994530942;
    int k = (int)(x / LN2 + (x >= 0.0 ? 0.5 : -0.5));
    double r = x - (double)k * LN2;
    double term = 1.0, sum = 1.0;
    for (int i = 1; i <= 12; i++) { term *= r / (double)i; sum += term; }
    while (k > 0) { sum *= 2.0; k--; }
    while (k < 0) { sum *= 0.5; k++; }
    return sum;
}

static double q_ln(double x) {
    if (x <= 0.0) return -80.0;
    const double LN2 = 0.69314718055994530942;
    int k = 0;
    while (x >= 2.0) { x *= 0.5; k++; }
    while (x <  0.5) { x *= 2.0; k--; }
    double y = (x - 1.0) / (x + 1.0);
    double y2 = y * y;
    double p = y * (2.0 + y2 * (2.0/3.0 + y2 * (2.0/5.0 + y2 * (2.0/7.0 + y2 * (2.0/9.0)))));
    return p + (double)k * LN2;
}

double pow(double x, double y) {
    if (y == 0.0) return 1.0;
    if (y == 1.0) return x;
    if (x <= 0.0) return 0.0;
    return q_exp(y * q_ln(x));
}

// Заглушка текста ошибки (требуется в sys_null.c при неудачной записи файла)
char* strerror(int errnum) {
    (void)errnum;
    return "I/O error";
}