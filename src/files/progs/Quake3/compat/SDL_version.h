#ifndef OVEROS_SDL_VERSION_H
#define OVEROS_SDL_VERSION_H
typedef struct { unsigned char major, minor, patch; } SDL_version;
#define SDL_VERSION(x) do { (x)->major = 2; (x)->minor = 0; (x)->patch = 14; } while(0)
#define SDL_VERSION_ATLEAST(X, Y, Z) 1
#endif
