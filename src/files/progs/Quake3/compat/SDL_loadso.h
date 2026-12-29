#ifndef OVEROS_SDL_LOADSO_H
#define OVEROS_SDL_LOADSO_H
static inline void *SDL_LoadObject(const char *sofile) { (void)sofile; return (void*)0; }
static inline void *SDL_LoadFunction(void *handle, const char *name) { (void)handle; (void)name; return (void*)0; }
static inline void  SDL_UnloadObject(void *handle) { (void)handle; }
#endif
