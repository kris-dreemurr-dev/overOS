#ifndef OVEROS_GL_H
#define OVEROS_GL_H

// =============================================================================
// gl.h — стандартные типы и константы OpenGL 1.1 для overOS (/lib/opengl.ll)
// =============================================================================

#include <stdint.h>

typedef uint32_t GLenum;
typedef uint8_t  GLboolean;
typedef uint32_t GLbitfield;
typedef int32_t  GLint;
typedef uint32_t GLuint;
typedef int32_t  GLsizei;
typedef float    GLfloat;
typedef float    GLclampf;

#define GL_FALSE                0
#define GL_TRUE                 1

// Примитивы
#define GL_TRIANGLES            0x0004
#define GL_TRIANGLE_STRIP       0x0005
#define GL_TRIANGLE_FAN         0x0006
#define GL_QUADS                0x0007

// Матрицы
#define GL_MODELVIEW            0x1700
#define GL_PROJECTION           0x1701

// Буферы очистки
#define GL_DEPTH_BUFFER_BIT     0x00000100
#define GL_COLOR_BUFFER_BIT     0x00004000

// Возможности (glEnable / glDisable)
#define GL_CULL_FACE            0x0B44
#define GL_DEPTH_TEST           0x0B71
#define GL_BLEND                0x0BE2
#define GL_TEXTURE_2D           0x0DE1

// Форматы текстур
#define GL_RGB                  0x1907
#define GL_RGBA                 0x1908
#define GL_BGRA                 0x80E1
#define GL_UNSIGNED_BYTE        0x1401

// Блендинг
#define GL_SRC_ALPHA            0x0302
#define GL_ONE_MINUS_SRC_ALPHA  0x0303

#endif
