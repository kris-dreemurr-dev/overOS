#ifndef OVEROS_SDL_OPENGL_H
#define OVEROS_SDL_OPENGL_H

#include <stdint.h>
#include <stddef.h>
#include <GL/gl.h>

#ifndef APIENTRY
#define APIENTRY
#endif
#ifndef APIENTRYP
#define APIENTRYP APIENTRY *
#endif
#ifndef GLAPI
#define GLAPI extern
#endif

typedef unsigned int GLbitfield;
typedef float  GLclampf;
typedef double GLclampd;
typedef char   GLchar;
typedef intptr_t  GLintptr;
typedef ptrdiff_t GLsizeiptr;
typedef uint16_t  GLhalf;

#ifndef GL_UNSIGNED_INT_8_8_8_8
#define GL_UNSIGNED_INT_8_8_8_8 0x8035
#endif
#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F
#endif
#ifndef GL_CLAMP
#define GL_CLAMP 0x2900
#endif
#ifndef GL_TEXTURE0_ARB
#define GL_TEXTURE0_ARB 0x84C0
#define GL_TEXTURE1_ARB 0x84C1
#define GL_ACTIVE_TEXTURE_ARB 0x84E0
#define GL_CLIENT_ACTIVE_TEXTURE_ARB 0x84E1
#define GL_MAX_TEXTURE_UNITS_ARB 0x84E2
#endif
#ifndef GL_TEXTURE0
#define GL_TEXTURE0 0x84C0
#endif
#ifndef GL_BGR
#define GL_BGR  0x80E0
#define GL_BGRA 0x80E1
#endif
#ifndef GL_RGB8
#define GL_RGB8  0x8051
#define GL_RGBA8 0x8058
#define GL_RGB5  0x8050
#define GL_RGBA4 0x8056
#define GL_RGB4  0x804F
#endif
#ifndef GL_STENCIL_BUFFER_BIT
#define GL_STENCIL_BUFFER_BIT 0x00000400
#define GL_STENCIL_TEST       0x0B90
#define GL_STENCIL_BITS       0x0D57
#define GL_DEPTH_BITS         0x0D56
#define GL_KEEP               0x1E00
#define GL_INCR               0x1E02
#define GL_DECR               0x1E03
#endif
#ifndef GL_ALPHA_TEST
#define GL_ALPHA_TEST         0x0BC0
#endif
#ifndef GL_SCISSOR_TEST
#define GL_SCISSOR_TEST       0x0C11
#endif
#ifndef GL_CLIP_PLANE0
#define GL_CLIP_PLANE0        0x3000
#endif
#ifndef GL_MAX_TEXTURE_SIZE
#define GL_MAX_TEXTURE_SIZE   0x0D33
#endif
#ifndef GL_VERSION
#define GL_VERSION            0x1F02
#define GL_VENDOR             0x1F00
#define GL_RENDERER           0x1F01
#define GL_EXTENSIONS         0x1F03
#endif
#ifndef GL_NUM_EXTENSIONS
#define GL_NUM_EXTENSIONS     0x821D
#endif
#ifndef GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT
#define GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT 0x84FF
#define GL_TEXTURE_MAX_ANISOTROPY_EXT     0x84FE
#endif
#ifndef GL_COMPRESSED_RGB_S3TC_DXT1_EXT
#define GL_COMPRESSED_RGB_S3TC_DXT1_EXT          0x83F0
#define GL_COMPRESSED_RGBA_S3TC_DXT1_EXT         0x83F1
#define GL_COMPRESSED_RGBA_S3TC_DXT3_EXT         0x83F2
#define GL_COMPRESSED_RGBA_S3TC_DXT5_EXT         0x83F3
#define GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT1_EXT   0x8C4D
#define GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT5_EXT   0x8C4F
#define GL_COMPRESSED_LUMINANCE_ALPHA_LATC2_EXT  0x8C72
#define GL_SRGB_EXT                              0x8C40
#define GL_SRGB8_EXT                             0x8C41
#define GL_SRGB_ALPHA_EXT                        0x8C42
#define GL_SRGB8_ALPHA8_EXT                      0x8C43
#define GL_SLUMINANCE_ALPHA_EXT                  0x8C44
#define GL_SLUMINANCE8_ALPHA8_EXT                0x8C45
#define GL_SLUMINANCE_EXT                        0x8C46
#define GL_SLUMINANCE8_EXT                       0x8C47
#endif
#ifndef GL_RGB_S3TC
#define GL_RGB_S3TC                       0x83A0
#define GL_RGB4_S3TC                      0x83A1
#endif
#ifndef GL_ADD
#define GL_ADD                            0x0104
#endif
#ifndef GL_SRC_ALPHA_SATURATE
#define GL_SRC_ALPHA_SATURATE             0x0308
#endif
#ifndef GL_ZERO
#define GL_ZERO 0
#define GL_ONE  1
#endif
#ifndef GL_FRONT_AND_BACK
#define GL_FRONT_AND_BACK 0x0408
#endif
#ifndef GL_OUT_OF_MEMORY
#define GL_OUT_OF_MEMORY 0x0505
#endif
#ifndef GL_STACK_OVERFLOW
#define GL_STACK_OVERFLOW 0x0503
#define GL_STACK_UNDERFLOW 0x0504
#endif
#ifndef GL_INVALID_FRAMEBUFFER_OPERATION
#define GL_INVALID_FRAMEBUFFER_OPERATION 0x0506
#endif
#ifndef GL_PACK_ALIGNMENT
#define GL_PACK_ALIGNMENT 0x0D05
#define GL_UNPACK_ALIGNMENT 0x0CF5
#endif
#ifndef GL_DOUBLEBUFFER
#define GL_DOUBLEBUFFER 0x0C32
#endif
#ifndef GL_STEREO
#define GL_STEREO 0x0C33
#endif
#ifndef GL_AUX_BUFFERS
#define GL_AUX_BUFFERS 0x0C00
#endif

#endif
