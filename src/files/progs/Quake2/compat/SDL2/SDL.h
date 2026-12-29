#ifndef OVEROS_SDL2_H
#define OVEROS_SDL2_H

#include <stdint.h>
#include <stddef.h>

typedef uint8_t  Uint8;
typedef int8_t   Sint8;
typedef uint16_t Uint16;
typedef int16_t  Sint16;
typedef uint32_t Uint32;
typedef int32_t  Sint32;
typedef uint64_t Uint64;
typedef int64_t  Sint64;
typedef int      SDL_bool;

#define SDL_FALSE 0
#define SDL_TRUE  1

#define SDL_LIL_ENDIAN 1234
#define SDL_BIG_ENDIAN 4321
#define SDL_BYTEORDER  SDL_LIL_ENDIAN

#define SDL_MAJOR_VERSION 2
#define SDL_MINOR_VERSION 28
#define SDL_PATCHLEVEL    0

typedef struct { Uint8 major, minor, patch; } SDL_version;
#define SDL_VERSION(x) do { (x)->major = 2; (x)->minor = 28; (x)->patch = 0; } while (0)
#define SDL_VERSIONNUM(X,Y,Z) ((X)*1000 + (Y)*100 + (Z))
#define SDL_VERSION_ATLEAST(X,Y,Z) (SDL_VERSIONNUM(2,28,0) >= SDL_VERSIONNUM(X,Y,Z))

typedef struct SDL_Window   SDL_Window;
typedef struct SDL_Renderer SDL_Renderer;
typedef struct SDL_Texture  SDL_Texture;

typedef struct { int x, y, w, h; } SDL_Rect;
typedef struct { Uint32 format; int w, h, refresh_rate; void* driverdata; } SDL_DisplayMode;

#define SDL_RENDERER_SOFTWARE      0x01
#define SDL_RENDERER_ACCELERATED   0x02
#define SDL_RENDERER_PRESENTVSYNC  0x04
#define SDL_WINDOW_ALLOW_HIGHDPI   0x00002000u
#define SDL_TEXTUREACCESS_STREAMING 1
#define SDL_PIXELFORMAT_ARGB8888   0x16362004u
#define SDL_PIXELFORMAT_BGRA8888   0x16762004u
#define SDL_PIXELFORMAT_XRGB8888   0x16161804u
#define SDL_PIXELFORMAT_RGB888     0x16161804u

const char*   SDL_GetError(void);
Uint32        SDL_GetTicks(void);
Uint64        SDL_GetTicks64(void);
void          SDL_Delay(Uint32 ms);
void          SDL_GetVersion(SDL_version* ver);
void          SDL_SetWindowTitle(SDL_Window* win, const char* title);
void          SDL_GetWindowSize(SDL_Window* win, int* w, int* h);
Uint32        SDL_GetWindowFlags(SDL_Window* win);
SDL_Renderer* SDL_CreateRenderer(SDL_Window* win, int index, Uint32 flags);
void          SDL_DestroyRenderer(SDL_Renderer* ren);
SDL_Texture*  SDL_CreateTexture(SDL_Renderer* ren, Uint32 fmt, int access, int w, int h);
void          SDL_DestroyTexture(SDL_Texture* tex);
int           SDL_LockTexture(SDL_Texture* tex, const SDL_Rect* rect, void** pixels, int* pitch);
void          SDL_UnlockTexture(SDL_Texture* tex);
int           SDL_RenderClear(SDL_Renderer* ren);
int           SDL_RenderCopy(SDL_Renderer* ren, SDL_Texture* tex, const SDL_Rect* src, const SDL_Rect* dst);
void          SDL_RenderPresent(SDL_Renderer* ren);
int           SDL_RenderSetLogicalSize(SDL_Renderer* ren, int w, int h);
int           SDL_SetRenderDrawColor(SDL_Renderer* ren, Uint8 r, Uint8 g, Uint8 b, Uint8 a);
int           SDL_GetRendererOutputSize(SDL_Renderer* ren, int* w, int* h);
int           SDL_SetHint(const char* name, const char* value);
int           SDL_RenderSetVSync(SDL_Renderer* ren, int vsync);

#endif
