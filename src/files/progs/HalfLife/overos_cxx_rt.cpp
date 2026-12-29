// overos_cxx_rt.cpp — Minimal freestanding C++ runtime for hlsdk-portable on overOS
#include <stddef.h>
#include <stdint.h>

extern "C" {
void *malloc(size_t size);
void free(void *ptr);
void *__dso_handle = 0;

void __cxa_pure_virtual(void) {}
int __cxa_atexit(void (*func)(void *), void *arg, void *dso) {
    (void)func; (void)arg; (void)dso;
    return 0;
}
int __cxa_guard_acquire(uint64_t *guard) {
    return !(*(volatile uint8_t *)guard);
}
void __cxa_guard_release(uint64_t *guard) {
    *(volatile uint8_t *)guard = 1;
}
void __cxa_guard_abort(uint64_t *guard) {
    (void)guard;
}
}

void *operator new(size_t size) { return malloc(size ? size : 1); }
void *operator new[](size_t size) { return malloc(size ? size : 1); }
void operator delete(void *p) noexcept { free(p); }
void operator delete[](void *p) noexcept { free(p); }
void operator delete(void *p, size_t) noexcept { free(p); }
void operator delete[](void *p, size_t) noexcept { free(p); }
