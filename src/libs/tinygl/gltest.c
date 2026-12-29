// gltest.c — Живой тест OpenGL 1.x (TinyGL) на overOS Desktop!
#include <GL/gl.h>
#include <zbuffer.h>
#include "libui/ui.h"
#include "libui/libui_ll.h"
#include "ovos.h"
#include <math.h>
#include <string.h>

#define FB_W 640
#define FB_H 480

void q2_log(const char* s) { (void)s; }
void q2_loading_progress(int n) { (void)n; }
int memcmp(const void* a, const void* b, size_t n) {
    const uint8_t *p = a, *q = b;
    for (size_t i = 0; i < n; i++) if (p[i] != q[i]) return (int)p[i] - (int)q[i];
    return 0;
}

static const uint16_t icon_gl[16] = {
    0x07E0, 0x1818, 0x2004, 0x43C2, 0x4422, 0x8811, 0x8801, 0x88F1,
    0x8811, 0x8811, 0x4422, 0x43C2, 0x2004, 0x1818, 0x07E0, 0x0000
};

static uint32_t s_gl_fb[FB_W * FB_H];

static void draw_cube(float angle) {
    glClearColor(0.06f, 0.08f, 0.14f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glTranslatef(0.0f, 0.0f, -4.2f);
    glRotatef(angle, 1.0f, 0.0f, 0.0f);
    glRotatef(angle * 1.3f, 0.0f, 1.0f, 0.0f);

    glBegin(GL_QUADS);
    // Front (red/orange)
    glColor3f(1.0f, 0.25f, 0.15f);
    glVertex3f(-1, -1,  1); glVertex3f( 1, -1,  1); glVertex3f( 1,  1,  1); glVertex3f(-1,  1,  1);
    // Back (cyan)
    glColor3f(0.15f, 0.85f, 1.0f);
    glVertex3f(-1, -1, -1); glVertex3f(-1,  1, -1); glVertex3f( 1,  1, -1); glVertex3f( 1, -1, -1);
    // Top (green)
    glColor3f(0.25f, 0.95f, 0.35f);
    glVertex3f(-1,  1, -1); glVertex3f(-1,  1,  1); glVertex3f( 1,  1,  1); glVertex3f( 1,  1, -1);
    // Bottom (purple)
    glColor3f(0.75f, 0.25f, 0.95f);
    glVertex3f(-1, -1, -1); glVertex3f( 1, -1, -1); glVertex3f( 1, -1,  1); glVertex3f(-1, -1,  1);
    // Right (yellow)
    glColor3f(1.0f, 0.85f, 0.15f);
    glVertex3f( 1, -1, -1); glVertex3f( 1,  1, -1); glVertex3f( 1,  1,  1); glVertex3f( 1, -1,  1);
    // Left (blue)
    glColor3f(0.2f, 0.45f, 1.0f);
    glVertex3f(-1, -1, -1); glVertex3f(-1, -1,  1); glVertex3f(-1,  1,  1); glVertex3f(-1,  1, -1);
    glEnd();
}

int main(void) {
    if (libui_bind() < 0) ov_exit(1);
    ui_app_id("gltest");
    ui_win_t* win = ui_open("overOS OpenGL 1.x (TinyGL)", FB_W, FB_H, icon_gl, WP_FLAG_RESIZABLE);
    if (!win) ov_exit(1);

    ZBuffer* zb = ZB_open(FB_W, FB_H, ZB_MODE_RGBA, s_gl_fb);
    glInit(zb);
    glEnable(GL_DEPTH_TEST);
    glShadeModel(GL_SMOOTH);
    glViewport(0, 0, FB_W, FB_H);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glFrustum(-1.0, 1.0, -0.75, 0.75, 1.5, 50.0);

    float angle = 25.0f;
    while (1) {
        if (!ui_begin(win, 0)) break;
        draw_cube(angle);
        angle += 1.5f;
        if (angle >= 360.0f) angle -= 360.0f;

        int dw = ui_width(win), dh = ui_height(win);
        uint32_t* dst = ui_pixels(win);
        if (dw == FB_W && dh == FB_H) {
            memcpy(dst, s_gl_fb, FB_W * FB_H * 4);
        }
        ui_request_frame(win);
        ui_end(win);
        ov_sleep(16);
    }
    glClose();
    ZB_close(zb);
    ui_close(win);
    ov_exit(0);
    return 0;
}
