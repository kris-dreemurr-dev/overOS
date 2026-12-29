#include <ctype.h>
#undef isalnum
#undef isspace
#undef tolower
static inline int web_lower(unsigned char c) {
    return c >= 'A' && c <= 'Z' ? c + 32 : c;
}
#define tolower web_lower
