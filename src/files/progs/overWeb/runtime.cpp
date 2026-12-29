// Single-threaded DPRG. Instantiate strings locally for the large code model.
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
template class std::basic_string<char>;
extern "C" void web_abort() __attribute__((noreturn));
extern "C" void *web_malloc(size_t);
extern "C" void web_free(void *);
// Cache small allocations in aligned size classes. libc.ll linearly scans
// its heap, which otherwise makes constructing a DOM quadratic.
struct alignas(16) Block {
  Block *next;
  void *owner;
};
static Block *bins[9];
static void *allocate(size_t n) {
  if (n > SIZE_MAX - 64)
    return nullptr;
  size_t stride = 32, bin = 0;
  while (stride < n + sizeof(Block) && bin < 9) {
    stride *= 2;
    ++bin;
  }
  if (bin == 9) {
    auto raw = web_malloc(n + 32);
    if (!raw)
      return nullptr;
    auto b = reinterpret_cast<Block *>((uintptr_t(raw) + 15) & ~uintptr_t(15));
    b->owner = raw;
    return b + 1;
  }
  auto &head = bins[bin];
  if (!head) {
    auto raw = web_malloc(32768 + 16);
    if (!raw)
      return nullptr;
    auto start = (uintptr_t(raw) + 15) & ~uintptr_t(15);
    for (size_t offset = 0; offset < 32768; offset += stride) {
      auto b = reinterpret_cast<Block *>(start + offset);
      b->next = head;
      b->owner = &head;
      head = b;
    }
  }
  auto b = head;
  head = b->next;
  return b + 1;
}
void *operator new(size_t n) {
  auto p = allocate(n);
  if (!p)
    web_abort();
  return p;
}
void operator delete(void *p) noexcept {
  if (!p)
    return;
  auto b = static_cast<Block *>(p) - 1;
  auto addr = uintptr_t(b->owner);
  if (addr >= uintptr_t(bins) && addr < uintptr_t(bins + 9)) {
    auto &head = *static_cast<Block **>(b->owner);
    b->next = head;
    head = b;
  } else
    web_free(b->owner);
}
void operator delete(void *p, size_t) noexcept { ::operator delete(p); }
namespace std {
void __throw_bad_alloc() { web_abort(); }
void __throw_bad_array_new_length() { web_abort(); }
void __throw_length_error(const char *) { web_abort(); }
void __throw_logic_error(const char *) { web_abort(); }
void __throw_out_of_range_fmt(const char *, ...) { web_abort(); }
void __throw_out_of_range(const char *) { web_abort(); }
void __throw_system_error(int) { web_abort(); }
void __throw_bad_function_call() { web_abort(); }
bool _Sp_make_shared_tag::_S_eq(const type_info &) noexcept { return false; }
} // namespace std
extern "C" {
void *__dso_handle;
char __libc_single_threaded = 1;
int __cxa_atexit(void (*)(void *), void *, void *) noexcept { return 0; }
void __cxa_pure_virtual() { web_abort(); }
int pthread_mutex_lock(pthread_mutex_t *) noexcept { return 0; }
int pthread_mutex_unlock(pthread_mutex_t *) noexcept { return 0; }
int *__errno_location() noexcept {
  static int e;
  return &e;
}
void abort() noexcept { web_abort(); }
void *malloc(size_t n) noexcept { return ::operator new(n); }
void free(void *p) noexcept { ::operator delete(p); }
int abs(int n) noexcept { return n < 0 ? -n : n; }
int isdigit(int c) noexcept { return c >= '0' && c <= '9'; }
int isspace(int c) noexcept { return c == ' ' || (c >= 9 && c <= 13); }
int isalnum(int c) noexcept {
  return isdigit(c) || ((c | 32) >= 'a' && (c | 32) <= 'z');
}
int tolower(int c) noexcept { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
int strncasecmp(const char *a, const char *b, size_t n) noexcept {
  while (n--) {
    int d = tolower((unsigned char)*a) - tolower((unsigned char)*b++);
    if (d || !*a++)
      return d;
  }
  return 0;
}
int strcasecmp(const char *a, const char *b) noexcept {
  return strncasecmp(a, b, -1);
}
void *memchr_impl(const void *p, int c, size_t n) asm("memchr");
void *memchr_impl(const void *p, int c, size_t n) {
  auto s = (unsigned char *)p;
  while (n--) {
    if (*s == (unsigned char)c)
      return s;
    s++;
  }
  return nullptr;
}
double nearbyint(double d) noexcept {
  asm("frndint" : "=t"(d) : "0"(d));
  return d;
}
float nearbyintf(float d) noexcept { return nearbyint(d); }
extern void (*__init_array_start[])(), (*__init_array_end[])();
void web_init() {
  for (auto p = __init_array_start; p != __init_array_end; ++p)
    (*p)();
}
}
extern "C" size_t wcslen(const wchar_t *s) noexcept {
  size_t n = 0;
  while (s[n])
    ++n;
  return n;
}
extern "C" wchar_t *wmemcpy(wchar_t *d, const wchar_t *s, size_t n) noexcept {
  for (size_t i = 0; i < n; ++i)
    d[i] = s[i];
  return d;
}
template class std::basic_string<wchar_t>;
void *operator new(size_t n, const std::nothrow_t &) noexcept {
  return allocate(n);
}
namespace std {
void __glibcxx_assert_fail(const char *, int, const char *,
                           const char *) noexcept {
  web_abort();
}
} // namespace std
extern "C" void __cxa_call_unexpected(void *) { web_abort(); }
extern "C" void _Unwind_Resume(void *) { web_abort(); }
extern "C" void __gxx_personality_v0() { web_abort(); }
