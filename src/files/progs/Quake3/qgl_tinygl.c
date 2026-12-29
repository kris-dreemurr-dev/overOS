// qgl_tinygl.c — OpenGL 1.1 (TinyGL) + libui.ll Window/Input backend for Quake III Arena on overOS
#include "ioq3/code/renderergl1/tr_local.h"
#include <zbuffer.h>
#include "libui/ui.h"
#include "libui/libui_ll.h"
#include "ovos.h"

#define Q3_REN_W 640
#define Q3_REN_H 400
#define Q3_WIN_W 640
#define Q3_WIN_H 400

int qglMajorVersion = 1, qglMinorVersion = 1;
int qglesMajorVersion = 0, qglesMinorVersion = 0;

// Extension pointers — NULL so renderergl1 uses pure OpenGL 1.1 single-texture path
void (APIENTRYP qglActiveTextureARB) (GLenum texture) = NULL;
void (APIENTRYP qglClientActiveTextureARB) (GLenum texture) = NULL;
void (APIENTRYP qglMultiTexCoord2fARB) (GLenum target, GLfloat s, GLfloat t) = NULL;
void (APIENTRYP qglLockArraysEXT) (GLint first, GLsizei count) = NULL;
void (APIENTRYP qglUnlockArraysEXT) (void) = NULL;

// Define all qgl* function pointers declared in tr_local.h
#define GLE(ret, name, ...) name##proc * qgl##name = NULL;
QGL_1_1_PROCS;
QGL_1_1_FIXED_FUNCTION_PROCS;
QGL_DESKTOP_1_1_PROCS;
QGL_DESKTOP_1_1_FIXED_FUNCTION_PROCS;
QGL_3_0_PROCS;
#undef GLE

// ---- Custom wrappers for TinyGL compatibility ----

static void APIENTRY ov_glBindTexture(GLenum target, GLuint texture) { glBindTexture(target, texture); }
static void APIENTRY ov_glBlendFunc(GLenum sf, GLenum df) { glBlendFunc(sf, df); }
static void APIENTRY ov_glClearColor(GLclampf r, GLclampf g, GLclampf b, GLclampf a) { glClearColor(r, g, b, a); }
static void APIENTRY ov_glClear(GLbitfield mask) {
    glClear(mask & (GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT));
}
static void APIENTRY ov_glClearStencil(GLint s) { (void)s; }
static void APIENTRY ov_glColorMask(GLboolean r, GLboolean g, GLboolean b, GLboolean a) { (void)r; (void)g; (void)b; (void)a; }
static void APIENTRY ov_glCopyTexSubImage2D(GLenum t, GLint l, GLint xo, GLint yo, GLint x, GLint y, GLsizei w, GLsizei h) {
    (void)t; (void)l; (void)xo; (void)yo; (void)x; (void)y; (void)w; (void)h;
}
static void APIENTRY ov_glCullFace(GLenum mode) { glCullFace(mode); }
static void APIENTRY ov_glDeleteTextures(GLsizei n, const GLuint *textures) { glDeleteTextures(n, textures); }
static void APIENTRY ov_glDepthFunc(GLenum func) { (void)func; }
static void APIENTRY ov_glDepthMask(GLboolean flag) { (void)flag; }
static void APIENTRY ov_glDisable(GLenum cap) {
    if (cap == GL_TEXTURE_2D || cap == GL_DEPTH_TEST || cap == GL_CULL_FACE || cap == GL_BLEND || cap == GL_LIGHTING)
        glDisable(cap);
}
static void APIENTRY ov_glEnable(GLenum cap) {
    if (cap == GL_TEXTURE_2D || cap == GL_DEPTH_TEST || cap == GL_CULL_FACE || cap == GL_BLEND || cap == GL_LIGHTING)
        glEnable(cap);
}
// Track vertex/texcoord/color arrays ourselves so standard OpenGL byte-strides
// and GL_UNSIGNED_BYTE color arrays work 100% accurately with TinyGL!
static const uint8_t *s_va_ptr = NULL;
static int s_va_size = 3, s_va_stride = 12, s_va_en = 0;
static const uint8_t *s_tc_ptr = NULL;
static int s_tc_size = 2, s_tc_stride = 8, s_tc_en = 0;
static const uint8_t *s_co_ptr = NULL;
static int s_co_size = 4, s_co_stride = 4, s_co_type = GL_UNSIGNED_BYTE, s_co_en = 0;

static void emit_array_vertex(GLint idx) {
    if (s_co_en && s_co_ptr) {
        const uint8_t *cp = s_co_ptr + (size_t)idx * (size_t)s_co_stride;
        if (s_co_type == GL_UNSIGNED_BYTE) {
            glColor4f(cp[0] / 255.0f, cp[1] / 255.0f, cp[2] / 255.0f,
                      (s_co_size >= 4) ? (cp[3] / 255.0f) : 1.0f);
        } else if (s_co_type == GL_FLOAT) {
            const float *fp = (const float *)cp;
            glColor4f(fp[0], fp[1], fp[2], (s_co_size >= 4) ? fp[3] : 1.0f);
        }
    }
    if (s_tc_en && s_tc_ptr) {
        const float *tp = (const float *)(s_tc_ptr + (size_t)idx * (size_t)s_tc_stride);
        glTexCoord2f(tp[0], tp[1]);
    }
    if (s_va_en && s_va_ptr) {
        const float *vp = (const float *)(s_va_ptr + (size_t)idx * (size_t)s_va_stride);
        if (s_va_size == 2) glVertex2f(vp[0], vp[1]);
        else glVertex3f(vp[0], vp[1], vp[2]);
    }
}

static void APIENTRY ov_glDrawArrays(GLenum mode, GLint first, GLsizei count) {
    if (count <= 0) return;
    glBegin(mode);
    for (GLsizei i = 0; i < count; i++) emit_array_vertex(first + i);
    glEnd();
}
static void APIENTRY ov_glDrawElements(GLenum mode, GLsizei count, GLenum type, const GLvoid *indices) {
    if (!indices || count <= 0) return;
    glBegin(mode);
    if (type == GL_UNSIGNED_INT) {
        const GLuint *idx = (const GLuint *)indices;
        for (GLsizei i = 0; i < count; i++) emit_array_vertex((GLint)idx[i]);
    } else if (type == GL_UNSIGNED_SHORT) {
        const GLushort *idx = (const GLushort *)indices;
        for (GLsizei i = 0; i < count; i++) emit_array_vertex((GLint)idx[i]);
    } else if (type == GL_UNSIGNED_BYTE) {
        const GLubyte *idx = (const GLubyte *)indices;
        for (GLsizei i = 0; i < count; i++) emit_array_vertex((GLint)idx[i]);
    }
    glEnd();
}
static void APIENTRY ov_glFinish(void) { glFlush(); }
static void APIENTRY ov_glFlush(void) { glFlush(); }
static void APIENTRY ov_glGenTextures(GLsizei n, GLuint *textures) { glGenTextures(n, textures); }
static void APIENTRY ov_glGetBooleanv(GLenum pname, GLboolean *params) { if (params) *params = 0; (void)pname; }
static GLenum APIENTRY ov_glGetError(void) { return GL_NO_ERROR; }
static void APIENTRY ov_glGetIntegerv(GLenum pname, GLint *params) {
    if (!params) return;
    if (pname == GL_MAX_TEXTURE_SIZE) { *params = 256; return; }
    if (pname == GL_DEPTH_BITS) { *params = 16; return; }
    if (pname == GL_STENCIL_BITS) { *params = 0; return; }
    if (pname == GL_MAX_TEXTURE_UNITS_ARB) { *params = 1; return; }
    glGetIntegerv(pname, params);
}
static const GLubyte* APIENTRY ov_glGetString(GLenum name) {
    switch (name) {
        case GL_VENDOR:     return (const GLubyte *)"overOS TinyGL";
        case GL_RENDERER:   return (const GLubyte *)"TinyGL Software 32-bit";
        case GL_VERSION:    return (const GLubyte *)"1.1 overOS";
        case GL_EXTENSIONS: return (const GLubyte *)"";
        default:            return (const GLubyte *)"";
    }
}
static const GLubyte* APIENTRY ov_glGetStringi(GLenum name, GLuint index) {
    (void)name; (void)index; return (const GLubyte *)"";
}
static void APIENTRY ov_glLineWidth(GLfloat w) { (void)w; }
static void APIENTRY ov_glPolygonOffset(GLfloat f, GLfloat u) { glPolygonOffset(f, u); }
static void APIENTRY ov_glReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum fmt, GLenum type, GLvoid *p) {
    (void)x; (void)y; (void)w; (void)h; (void)fmt; (void)type; (void)p;
}
static void APIENTRY ov_glScissor(GLint x, GLint y, GLsizei w, GLsizei h) { (void)x; (void)y; (void)w; (void)h; }
static void APIENTRY ov_glStencilFunc(GLenum f, GLint r, GLuint m) { (void)f; (void)r; (void)m; }
static void APIENTRY ov_glStencilMask(GLuint m) { (void)m; }
static void APIENTRY ov_glStencilOp(GLenum f, GLenum zf, GLenum zp) { (void)f; (void)zf; (void)zp; }

// TinyGL only supports level==0, components==3, format==GL_RGB, type==GL_UNSIGNED_BYTE.
// Convert GL_RGBA -> GL_RGB on the fly (with alpha < 128 -> 0xFF00FF TGL_NO_DRAW_COLOR!).
static void APIENTRY ov_glTexImage2D(GLenum target, GLint level, GLint internalFormat,
                                     GLsizei width, GLsizei height, GLint border,
                                     GLenum format, GLenum type, const GLvoid *pixels) {
    (void)internalFormat; (void)border;
    if (target != GL_TEXTURE_2D || level != 0 || !pixels || width <= 0 || height <= 0) return;
    if (type != GL_UNSIGNED_BYTE) return;

    if (format == GL_RGB) {
        glTexImage2D(GL_TEXTURE_2D, 0, 3, width, height, 0, GL_RGB, GL_UNSIGNED_BYTE, (void *)pixels);
        return;
    }
    if (format == GL_RGBA) {
        size_t npix = (size_t)width * (size_t)height;
        uint8_t *rgb = (uint8_t *)malloc(npix * 3);
        if (!rgb) return;
        const uint8_t *src = (const uint8_t *)pixels;
        for (size_t i = 0; i < npix; i++) {
            uint8_t r = src[i * 4 + 0];
            uint8_t g = src[i * 4 + 1];
            uint8_t b = src[i * 4 + 2];
            uint8_t a = src[i * 4 + 3];
            if (a < 128) {
                rgb[i * 3 + 0] = 0xFF;
                rgb[i * 3 + 1] = 0x00;
                rgb[i * 3 + 2] = 0xFF;
            } else {
                // Avoid accidental TGL_NO_DRAW_COLOR (0xFF00FF) on opaque pixels
                if (r == 0xFF && g == 0x00 && b == 0xFF) g = 1;
                rgb[i * 3 + 0] = r;
                rgb[i * 3 + 1] = g;
                rgb[i * 3 + 2] = b;
            }
        }
        glTexImage2D(GL_TEXTURE_2D, 0, 3, width, height, 0, GL_RGB, GL_UNSIGNED_BYTE, rgb);
        free(rgb);
    }
}

static void APIENTRY ov_glTexSubImage2D(GLenum target, GLint level, GLint xo, GLint yo,
                                        GLsizei w, GLsizei h, GLenum fmt, GLenum type, const GLvoid *pixels) {
    if (level == 0 && xo == 0 && yo == 0) {
        ov_glTexImage2D(target, 0, 3, w, h, 0, fmt, type, pixels);
    }
}
static void APIENTRY ov_glTexParameterf(GLenum t, GLenum p, GLfloat v) { (void)t; (void)p; (void)v; }
static void APIENTRY ov_glTexParameteri(GLenum t, GLenum p, GLint v) { glTexParameteri(t, p, v); }
static void APIENTRY ov_glViewport(GLint x, GLint y, GLsizei w, GLsizei h) { glViewport(x, y, w, h); }

static void APIENTRY ov_glAlphaFunc(GLenum f, GLclampf r) { (void)f; (void)r; }
static void APIENTRY ov_glColor4f(GLfloat r, GLfloat g, GLfloat b, GLfloat a) { glColor4f(r, g, b, a); }
static void APIENTRY ov_glColorPointer(GLint s, GLenum t, GLsizei st, const GLvoid *p) {
    s_co_size = s; s_co_type = (int)t;
    s_co_stride = (st > 0) ? st : (s * ((t == GL_UNSIGNED_BYTE) ? 1 : 4));
    s_co_ptr = (const uint8_t *)p;
}
static void APIENTRY ov_glDisableClientState(GLenum cap) {
    if (cap == GL_VERTEX_ARRAY) s_va_en = 0;
    else if (cap == GL_TEXTURE_COORD_ARRAY) s_tc_en = 0;
    else if (cap == GL_COLOR_ARRAY) s_co_en = 0;
}
static void APIENTRY ov_glEnableClientState(GLenum cap) {
    if (cap == GL_VERTEX_ARRAY) s_va_en = 1;
    else if (cap == GL_TEXTURE_COORD_ARRAY) s_tc_en = 1;
    else if (cap == GL_COLOR_ARRAY) s_co_en = 1;
}
static void APIENTRY ov_glLoadIdentity(void) { glLoadIdentity(); }
static void APIENTRY ov_glLoadMatrixf(const GLfloat *m) { glLoadMatrixf(m); }
static void APIENTRY ov_glMatrixMode(GLenum m) { glMatrixMode(m); }
static void APIENTRY ov_glPopMatrix(void) { glPopMatrix(); }
static void APIENTRY ov_glPushMatrix(void) { glPushMatrix(); }
static void APIENTRY ov_glShadeModel(GLenum m) { glShadeModel(m); }
static void APIENTRY ov_glTexCoordPointer(GLint s, GLenum t, GLsizei st, const GLvoid *p) {
    (void)t;
    s_tc_size = s;
    s_tc_stride = (st > 0) ? st : (s * 4);
    s_tc_ptr = (const uint8_t *)p;
}
static void APIENTRY ov_glTexEnvf(GLenum t, GLenum p, GLfloat v) { (void)t; (void)p; (void)v; }
static void APIENTRY ov_glTranslatef(GLfloat x, GLfloat y, GLfloat z) { glTranslatef(x, y, z); }
static void APIENTRY ov_glVertexPointer(GLint s, GLenum t, GLsizei st, const GLvoid *p) {
    (void)t;
    s_va_size = s;
    s_va_stride = (st > 0) ? st : (s * 4);
    s_va_ptr = (const uint8_t *)p;
}

static void APIENTRY ov_glClearDepth(GLclampd d) { glClearDepth(d); }
static void APIENTRY ov_glDepthRange(GLclampd n, GLclampd f) { (void)n; (void)f; }
static void APIENTRY ov_glDrawBuffer(GLenum m) { (void)m; }
static void APIENTRY ov_glPolygonMode(GLenum f, GLenum m) { glPolygonMode(f, m); }

static void APIENTRY ov_glArrayElement(GLint i) { emit_array_vertex(i); }
static void APIENTRY ov_glBegin(GLenum m) { glBegin(m); }
static void APIENTRY ov_glClipPlane(GLenum p, const GLdouble *eq) { (void)p; (void)eq; }
static void APIENTRY ov_glColor3f(GLfloat r, GLfloat g, GLfloat b) { glColor3f(r, g, b); }
static void APIENTRY ov_glColor4ubv(const GLubyte *v) {
    if (v) glColor4f(v[0] / 255.0f, v[1] / 255.0f, v[2] / 255.0f, v[3] / 255.0f);
}
static void APIENTRY ov_glEnd(void) { glEnd(); }
static void APIENTRY ov_glFrustum(GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f) {
    glFrustum(l, r, b, t, n, f);
}
static void APIENTRY ov_glOrtho(GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f) {
    GLfloat m[16];
    memset(m, 0, sizeof(m));
    m[0]  = (GLfloat)(2.0 / (r - l));
    m[5]  = (GLfloat)(2.0 / (t - b));
    m[10] = (GLfloat)(-2.0 / (f - n));
    m[12] = (GLfloat)(-(r + l) / (r - l));
    m[13] = (GLfloat)(-(t + b) / (t - b));
    m[14] = (GLfloat)(-(f + n) / (f - n));
    m[15] = 1.0f;
    glMultMatrixf(m);
}
static void APIENTRY ov_glTexCoord2f(GLfloat s, GLfloat t) { glTexCoord2f(s, t); }
static void APIENTRY ov_glTexCoord2fv(const GLfloat *v) { if (v) glTexCoord2f(v[0], v[1]); }
static void APIENTRY ov_glVertex2f(GLfloat x, GLfloat y) { glVertex2f(x, y); }
static void APIENTRY ov_glVertex3f(GLfloat x, GLfloat y, GLfloat z) { glVertex3f(x, y, z); }
static void APIENTRY ov_glVertex3fv(const GLfloat *v) { if (v) glVertex3f(v[0], v[1], v[2]); }

static void bind_qgl_procs(void) {
    qglBindTexture = ov_glBindTexture;
    qglBlendFunc = ov_glBlendFunc;
    qglClearColor = ov_glClearColor;
    qglClear = ov_glClear;
    qglClearStencil = ov_glClearStencil;
    qglColorMask = ov_glColorMask;
    qglCopyTexSubImage2D = ov_glCopyTexSubImage2D;
    qglCullFace = ov_glCullFace;
    qglDeleteTextures = ov_glDeleteTextures;
    qglDepthFunc = ov_glDepthFunc;
    qglDepthMask = ov_glDepthMask;
    qglDisable = ov_glDisable;
    qglDrawArrays = ov_glDrawArrays;
    qglDrawElements = ov_glDrawElements;
    qglEnable = ov_glEnable;
    qglFinish = ov_glFinish;
    qglFlush = ov_glFlush;
    qglGenTextures = ov_glGenTextures;
    qglGetBooleanv = ov_glGetBooleanv;
    qglGetError = ov_glGetError;
    qglGetIntegerv = ov_glGetIntegerv;
    qglGetString = ov_glGetString;
    qglGetStringi = ov_glGetStringi;
    qglLineWidth = ov_glLineWidth;
    qglPolygonOffset = ov_glPolygonOffset;
    qglReadPixels = ov_glReadPixels;
    qglScissor = ov_glScissor;
    qglStencilFunc = ov_glStencilFunc;
    qglStencilMask = ov_glStencilMask;
    qglStencilOp = ov_glStencilOp;
    qglTexImage2D = ov_glTexImage2D;
    qglTexParameterf = ov_glTexParameterf;
    qglTexParameteri = ov_glTexParameteri;
    qglTexSubImage2D = ov_glTexSubImage2D;
    qglViewport = ov_glViewport;

    qglAlphaFunc = ov_glAlphaFunc;
    qglColor4f = ov_glColor4f;
    qglColorPointer = ov_glColorPointer;
    qglDisableClientState = ov_glDisableClientState;
    qglEnableClientState = ov_glEnableClientState;
    qglLoadIdentity = ov_glLoadIdentity;
    qglLoadMatrixf = ov_glLoadMatrixf;
    qglMatrixMode = ov_glMatrixMode;
    qglPopMatrix = ov_glPopMatrix;
    qglPushMatrix = ov_glPushMatrix;
    qglShadeModel = ov_glShadeModel;
    qglTexCoordPointer = ov_glTexCoordPointer;
    qglTexEnvf = ov_glTexEnvf;
    qglTranslatef = ov_glTranslatef;
    qglVertexPointer = ov_glVertexPointer;

    qglClearDepth = ov_glClearDepth;
    qglDepthRange = ov_glDepthRange;
    qglDrawBuffer = ov_glDrawBuffer;
    qglPolygonMode = ov_glPolygonMode;

    qglArrayElement = ov_glArrayElement;
    qglBegin = ov_glBegin;
    qglClipPlane = ov_glClipPlane;
    qglColor3f = ov_glColor3f;
    qglColor4ubv = ov_glColor4ubv;
    qglEnd = ov_glEnd;
    qglFrustum = ov_glFrustum;
    qglOrtho = ov_glOrtho;
    qglTexCoord2f = ov_glTexCoord2f;
    qglTexCoord2fv = ov_glTexCoord2fv;
    qglVertex2f = ov_glVertex2f;
    qglVertex3f = ov_glVertex3f;
    qglVertex3fv = ov_glVertex3fv;
}

// ---- libui.ll Window + ZBuffer lifecycle ----

static const uint16_t icon_q3_16[16] = {
    0x07E0, 0x1818, 0x2424, 0x4422, 0x4422, 0x8421, 0x8421, 0x8FF1,
    0x8181, 0x4182, 0x4182, 0x2184, 0x1998, 0x07E0, 0x0180, 0x0000
};

ui_win_t *g_q3_win = NULL;
static ZBuffer *s_q3_zb = NULL;
static uint32_t s_q3_fb[Q3_REN_W * Q3_REN_H];
static int s_q3_fullscreen = 0;

void q3_toggle_fullscreen(void) {
    if (!g_q3_win) return;
    int was_grabbed = ui_grabbed(g_q3_win);
    ui_close(g_q3_win);
    g_q3_win = NULL;
    s_q3_fullscreen = !s_q3_fullscreen;
    int tw = Q3_WIN_W, th = Q3_WIN_H;
    if (s_q3_fullscreen) {
        ov_display_info_t di;
        memset(&di, 0, sizeof(di));
        if (ov_display_info(&di) == 0 && di.cur_w >= 640 && di.cur_h >= 400) {
            tw = (int)di.cur_w;
            th = (int)di.cur_h - 60;
        } else {
            tw = 1600; th = 840;
        }
    }
    ui_app_id("quake3");
    g_q3_win = ui_open("Quake III Arena", tw, th, icon_q3_16, WP_FLAG_RESIZABLE);
    if (!g_q3_win) ov_exit(1);
    ui_redraw_all(g_q3_win);
    if (was_grabbed) ui_grab(g_q3_win, 1);
}

void GLimp_Init(qboolean fixedFunction) {
    (void)fixedFunction;
    bind_qgl_procs();

    if (!g_q3_win) {
        if (libui_bind() < 0) ov_exit(1);
        ui_app_id("quake3");
        g_q3_win = ui_open("Quake III Arena", Q3_WIN_W, Q3_WIN_H, icon_q3_16, WP_FLAG_RESIZABLE);
        if (!g_q3_win) ov_exit(1);
        ui_redraw_all(g_q3_win);
    }

    if (!s_q3_zb) {
        s_q3_zb = ZB_open(Q3_REN_W, Q3_REN_H, ZB_MODE_RGBA, s_q3_fb);
        glInit(s_q3_zb);
    }

    glConfig.vidWidth = Q3_REN_W;
    glConfig.vidHeight = Q3_REN_H;
    glConfig.windowAspect = (float)Q3_REN_W / (float)Q3_REN_H;
    glConfig.colorBits = 32;
    glConfig.depthBits = 16;
    glConfig.stencilBits = 0;
    glConfig.maxTextureSize = 256;
    glConfig.numTextureUnits = 1;
    glConfig.deviceSupportsGamma = qfalse;
    glConfig.textureCompression = TC_NONE;
    glConfig.textureEnvAddAvailable = qfalse;
    glConfig.stereoEnabled = qfalse;
    glConfig.isFullscreen = qfalse;
    Q_strncpyz(glConfig.vendor_string, "overOS TinyGL", sizeof(glConfig.vendor_string));
    Q_strncpyz(glConfig.renderer_string, "TinyGL Software 32-bit", sizeof(glConfig.renderer_string));
    Q_strncpyz(glConfig.version_string, "1.1 overOS", sizeof(glConfig.version_string));
    Q_strncpyz(glConfig.extensions_string, "", sizeof(glConfig.extensions_string));
}

void GLimp_EndFrame(void) {
    if (!g_q3_win) return;
    if (!ui_begin(g_q3_win, 0)) {
        GLimp_Shutdown();
        ov_exit(0);
    }
    int dw = ui_width(g_q3_win);
    int dh = ui_height(g_q3_win);
    uint32_t *dst = ui_pixels(g_q3_win);
    if (dw == Q3_REN_W && dh == Q3_REN_H) {
        memcpy(dst, s_q3_fb, (size_t)Q3_REN_W * (size_t)Q3_REN_H * 4);
    } else if (dw > 0 && dh > 0) {
        int out_w = dw, out_h = dh;
        if (dw * Q3_REN_H > dh * Q3_REN_W) out_w = (dh * Q3_REN_W) / Q3_REN_H;
        else out_h = (dw * Q3_REN_H) / Q3_REN_W;
        if (out_w < 1) out_w = 1;
        if (out_h < 1) out_h = 1;
        int ox = (dw - out_w) / 2, oy = (dh - out_h) / 2;
        if (ox > 0 || oy > 0) memset(dst, 0, (size_t)dw * (size_t)dh * 4);
        uint32_t sx_step = ((uint32_t)Q3_REN_W << 16) / (uint32_t)out_w;
        uint32_t sy_step = ((uint32_t)Q3_REN_H << 16) / (uint32_t)out_h;
        uint32_t sy = 0;
        for (int y = 0; y < out_h; y++) {
            const uint32_t *src = s_q3_fb + (sy >> 16) * Q3_REN_W;
            uint32_t *row = dst + (oy + y) * dw + ox;
            uint32_t sx = 0;
            for (int x = 0; x < out_w; x++) {
                row[x] = src[sx >> 16];
                sx += sx_step;
            }
            sy += sy_step;
        }
    }
    ui_request_frame(g_q3_win);
    ui_end(g_q3_win);
    ov_sleep(2);
}

void GLimp_Shutdown(void) {
    if (s_q3_zb) {
        glClose();
        ZB_close(s_q3_zb);
        s_q3_zb = NULL;
    }
    if (g_q3_win) {
        ui_close(g_q3_win);
        g_q3_win = NULL;
    }
}

void GLimp_LogComment(char *comment) { (void)comment; }
void GLimp_Minimize(void) {}
void GLimp_SetGamma(unsigned char red[256], unsigned char green[256], unsigned char blue[256]) {
    (void)red; (void)green; (void)blue;
}
