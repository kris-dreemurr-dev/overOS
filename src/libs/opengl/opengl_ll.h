#ifndef OPENGL_LL_H
#define OPENGL_LL_H

// =============================================================================
// opengl_ll.h — подключение /lib/opengl.ll (OpenGL 1.1 поверх ovgpu + софт)
// =============================================================================

#include "ovos.h"
#include "gl.h"

#define OPENGL_LL_PATH "/lib/opengl.ll"

typedef struct {
    int lib;
    void (*make_current)(uint32_t* target, int w, int h);
    int  (*get_backend)(void);
    int  (*get_tri_count)(void);
    void (*viewport)(GLint x, GLint y, GLsizei w, GLsizei h);
    void (*clear_color)(GLclampf r, GLclampf g, GLclampf b, GLclampf a);
    void (*clear)(GLbitfield mask);
    void (*enable)(GLenum cap);
    void (*disable)(GLenum cap);
    void (*matrix_mode)(GLenum mode);
    void (*load_identity)(void);
    void (*load_matrixf)(const GLfloat* m);
    void (*mult_matrixf)(const GLfloat* m);
    void (*push_matrix)(void);
    void (*pop_matrix)(void);
    void (*translatef)(GLfloat x, GLfloat y, GLfloat z);
    void (*rotatef)(GLfloat angle, GLfloat x, GLfloat y, GLfloat z);
    void (*scalef)(GLfloat x, GLfloat y, GLfloat z);
    void (*frustum)(GLfloat l, GLfloat r, GLfloat b, GLfloat t, GLfloat n, GLfloat f);
    void (*ortho)(GLfloat l, GLfloat r, GLfloat b, GLfloat t, GLfloat n, GLfloat f);
    void (*perspective)(GLfloat fovy, GLfloat aspect, GLfloat znear, GLfloat zfar);
    void (*gen_textures)(GLsizei n, GLuint* textures);
    void (*bind_texture)(GLenum target, GLuint texture);
    void (*tex_image_2d)(GLenum target, GLint level, GLint internal,
                         GLsizei w, GLsizei h, GLint border,
                         GLenum format, GLenum type, const void* pixels);
    void (*begin)(GLenum mode);
    void (*end)(void);
    void (*color3f)(GLfloat r, GLfloat g, GLfloat b);
    void (*color4f)(GLfloat r, GLfloat g, GLfloat b, GLfloat a);
    void (*tex_coord2f)(GLfloat u, GLfloat v);
    void (*vertex2f)(GLfloat x, GLfloat y);
    void (*vertex3f)(GLfloat x, GLfloat y, GLfloat z);
    void (*flush)(void);
} opengl_api_t;

static opengl_api_t g_gl;

static inline int opengl_bind(void) {
    for (unsigned i = 0; i < sizeof(g_gl); i++) ((char*)&g_gl)[i] = 0;
    int h = ov_lib_open(OPENGL_LL_PATH);
    if (h < 0) return -1;
    g_gl.lib = h;
    OV_BIND(h, g_gl.make_current,  "ovgl_make_current");
    OV_BIND(h, g_gl.get_backend,   "ovgl_get_backend");
    OV_BIND(h, g_gl.get_tri_count, "ovgl_get_tri_count");
    OV_BIND(h, g_gl.viewport,      "glViewport");
    OV_BIND(h, g_gl.clear_color,   "glClearColor");
    OV_BIND(h, g_gl.clear,         "glClear");
    OV_BIND(h, g_gl.enable,        "glEnable");
    OV_BIND(h, g_gl.disable,       "glDisable");
    OV_BIND(h, g_gl.matrix_mode,   "glMatrixMode");
    OV_BIND(h, g_gl.load_identity, "glLoadIdentity");
    OV_BIND(h, g_gl.load_matrixf,  "glLoadMatrixf");
    OV_BIND(h, g_gl.mult_matrixf,  "glMultMatrixf");
    OV_BIND(h, g_gl.push_matrix,   "glPushMatrix");
    OV_BIND(h, g_gl.pop_matrix,    "glPopMatrix");
    OV_BIND(h, g_gl.translatef,    "glTranslatef");
    OV_BIND(h, g_gl.rotatef,       "glRotatef");
    OV_BIND(h, g_gl.scalef,        "glScalef");
    OV_BIND(h, g_gl.frustum,       "glFrustum");
    OV_BIND(h, g_gl.ortho,         "glOrtho");
    OV_BIND(h, g_gl.perspective,   "glPerspective");
    OV_BIND(h, g_gl.gen_textures,  "glGenTextures");
    OV_BIND(h, g_gl.bind_texture,  "glBindTexture");
    OV_BIND(h, g_gl.tex_image_2d,  "glTexImage2D");
    OV_BIND(h, g_gl.begin,         "glBegin");
    OV_BIND(h, g_gl.end,           "glEnd");
    OV_BIND(h, g_gl.color3f,       "glColor3f");
    OV_BIND(h, g_gl.color4f,       "glColor4f");
    OV_BIND(h, g_gl.tex_coord2f,   "glTexCoord2f");
    OV_BIND(h, g_gl.vertex2f,      "glVertex2f");
    OV_BIND(h, g_gl.vertex3f,      "glVertex3f");
    OV_BIND(h, g_gl.flush,         "glFlush");

    const void* const* p = (const void* const*)&g_gl;
    for (unsigned i = 1; i < sizeof(g_gl) / sizeof(void*); i++) if (!p[i]) return -2;
    return 0;
}

#define ovgl_make_current(t, w, h)  g_gl.make_current((t), (w), (h))
#define ovgl_get_backend()          g_gl.get_backend()
#define ovgl_get_tri_count()        g_gl.get_tri_count()
#define glViewport(x, y, w, h)      g_gl.viewport((x), (y), (w), (h))
#define glClearColor(r, g, b, a)    g_gl.clear_color((r), (g), (b), (a))
#define glClear(m)                  g_gl.clear((m))
#define glEnable(c)                 g_gl.enable((c))
#define glDisable(c)                g_gl.disable((c))
#define glMatrixMode(m)             g_gl.matrix_mode((m))
#define glLoadIdentity()            g_gl.load_identity()
#define glLoadMatrixf(m)            g_gl.load_matrixf((m))
#define glMultMatrixf(m)            g_gl.mult_matrixf((m))
#define glPushMatrix()              g_gl.push_matrix()
#define glPopMatrix()               g_gl.pop_matrix()
#define glTranslatef(x, y, z)       g_gl.translatef((x), (y), (z))
#define glRotatef(a, x, y, z)       g_gl.rotatef((a), (x), (y), (z))
#define glScalef(x, y, z)           g_gl.scalef((x), (y), (z))
#define glFrustum(l,r,b,t,n,f)      g_gl.frustum((l),(r),(b),(t),(n),(f))
#define glOrtho(l,r,b,t,n,f)        g_gl.ortho((l),(r),(b),(t),(n),(f))
#define glPerspective(fv,as,zn,zf)  g_gl.perspective((fv),(as),(zn),(zf))
#define glGenTextures(n, t)         g_gl.gen_textures((n), (t))
#define glBindTexture(t, id)        g_gl.bind_texture((t), (id))
#define glTexImage2D(t,l,i,w,h,b,f,ty,p) g_gl.tex_image_2d((t),(l),(i),(w),(h),(b),(f),(ty),(p))
#define glBegin(m)                  g_gl.begin((m))
#define glEnd()                     g_gl.end()
#define glColor3f(r, g, b)          g_gl.color3f((r), (g), (b))
#define glColor4f(r, g, b, a)       g_gl.color4f((r), (g), (b), (a))
#define glTexCoord2f(u, v)          g_gl.tex_coord2f((u), (v))
#define glVertex2f(x, y)            g_gl.vertex2f((x), (y))
#define glVertex3f(x, y, z)         g_gl.vertex3f((x), (y), (z))
#define glFlush()                   g_gl.flush()

#endif
