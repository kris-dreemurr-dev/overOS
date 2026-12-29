// gltest.prg — демонстрация настоящего /lib/opengl.ll (OpenGL 1.1 поверх ovgpu + софт)
#include <stdint.h>
#include <stddef.h>
#include "libui/ui.h"
#include "libui/libui_ll.h"
#include "opengl/opengl_ll.h"

#define WIN_W 520
#define WIN_H 360

static const uint16_t icon_gl[16] = {
    0b0000000110000000, 0b0000001111000000, 0b0000011001100000, 0b0000110000110000,
    0b0001100110011000, 0b0011001111001100, 0b0110011001100110, 0b1100110000110011,
    0b1111111111111111, 0b1111111111111111, 0b0000000000000000, 0b0000000000000000,
    0b0000000000000000, 0b0000000000000000, 0b0000000000000000, 0b0000000000000000,
};

static uint32_t s_tex_crate[32 * 32];

static void gen_crate_tex(void) {
    for (int y = 0; y < 32; y++) {
        for (int x = 0; x < 32; x++) {
            int brd = (x < 3 || y < 3 || x >= 29 || y >= 29);
            int d = x - y; if (d < 0) d = -d;
            uint32_t c;
            if (brd)    c = 0xFF5A3D22;
            else if (d < 2) c = 0xFF3DAEE9;
            else if (((x >> 2) + (y >> 2)) & 1) c = 0xFFC08848;
            else c = 0xFFA67238;
            s_tex_crate[y * 32 + x] = c;
        }
    }
}

static void draw_cube(void) {
    glBegin(GL_QUADS);
    // +Z
    glColor3f(1.0f, 1.0f, 1.0f);
    glTexCoord2f(0,1); glVertex3f(-1,-1, 1);
    glTexCoord2f(1,1); glVertex3f( 1,-1, 1);
    glTexCoord2f(1,0); glVertex3f( 1, 1, 1);
    glTexCoord2f(0,0); glVertex3f(-1, 1, 1);
    // -Z
    glColor3f(0.75f, 0.75f, 0.75f);
    glTexCoord2f(0,1); glVertex3f( 1,-1,-1);
    glTexCoord2f(1,1); glVertex3f(-1,-1,-1);
    glTexCoord2f(1,0); glVertex3f(-1, 1,-1);
    glTexCoord2f(0,0); glVertex3f( 1, 1,-1);
    // +X
    glColor3f(0.88f, 0.88f, 0.88f);
    glTexCoord2f(0,1); glVertex3f( 1,-1, 1);
    glTexCoord2f(1,1); glVertex3f( 1,-1,-1);
    glTexCoord2f(1,0); glVertex3f( 1, 1,-1);
    glTexCoord2f(0,0); glVertex3f( 1, 1, 1);
    // -X
    glColor3f(0.68f, 0.68f, 0.68f);
    glTexCoord2f(0,1); glVertex3f(-1,-1,-1);
    glTexCoord2f(1,1); glVertex3f(-1,-1, 1);
    glTexCoord2f(1,0); glVertex3f(-1, 1, 1);
    glTexCoord2f(0,0); glVertex3f(-1, 1,-1);
    // +Y
    glColor3f(1.0f, 1.0f, 1.0f);
    glTexCoord2f(0,1); glVertex3f(-1, 1, 1);
    glTexCoord2f(1,1); glVertex3f( 1, 1, 1);
    glTexCoord2f(1,0); glVertex3f( 1, 1,-1);
    glTexCoord2f(0,0); glVertex3f(-1, 1,-1);
    // -Y
    glColor3f(0.55f, 0.55f, 0.55f);
    glTexCoord2f(0,1); glVertex3f(-1,-1,-1);
    glTexCoord2f(1,1); glVertex3f( 1,-1,-1);
    glTexCoord2f(1,0); glVertex3f( 1,-1, 1);
    glTexCoord2f(0,0); glVertex3f(-1,-1, 1);
    glEnd();
}

static void draw_pyramid(void) {
    glBegin(GL_TRIANGLES);
    glColor3f(1.0f, 0.35f, 0.30f);
    glVertex3f( 0, 1, 0); glVertex3f(-1,-1, 1); glVertex3f( 1,-1, 1);
    glColor3f(0.30f, 0.90f, 0.45f);
    glVertex3f( 0, 1, 0); glVertex3f( 1,-1, 1); glVertex3f( 1,-1,-1);
    glColor3f(0.25f, 0.70f, 1.0f);
    glVertex3f( 0, 1, 0); glVertex3f( 1,-1,-1); glVertex3f(-1,-1,-1);
    glColor3f(1.0f, 0.80f, 0.25f);
    glVertex3f( 0, 1, 0); glVertex3f(-1,-1,-1); glVertex3f(-1,-1, 1);
    glEnd();
}

int main(void) {
    if (libui_bind() < 0) ov_exit(1);
    if (opengl_bind() < 0) ov_exit(2);

    ui_app_id("gltest");
    ui_win_t* w = ui_open("OpenGL 1.1 Demo — overOS", WIN_W, WIN_H, icon_gl, 0);
    if (!w) ov_exit(1);
    ui_redraw_all(w);

    ovgl_make_current(ui_pixels(w), WIN_W, WIN_H);
    glViewport(0, 0, WIN_W, WIN_H);
    glClearColor(0.09f, 0.11f, 0.15f, 1.0f);
    glEnable(GL_DEPTH_TEST);

    gen_crate_tex();
    GLuint tex_id = 0;
    glGenTextures(1, &tex_id);
    glBindTexture(GL_TEXTURE_2D, tex_id);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_BGRA, 32, 32, 0, GL_BGRA, GL_UNSIGNED_BYTE, s_tex_crate);

    float angle = 0.0f;
    uint32_t prev = (uint32_t)ov_ms(), fps_t = prev;
    int fps = 0, frames = 0;

    while (ui_begin(w, 16)) {
        uint32_t now = (uint32_t)ov_ms();
        float dt = (float)(now - prev) * 0.001f;
        if (dt > 0.06f) dt = 0.06f;
        prev = now;
        angle += dt * 55.0f;

        frames++;
        if (now - fps_t >= 500) {
            fps = (int)((frames * 1000) / (now - fps_t + 1));
            frames = 0; fps_t = now;
        }

        ovgl_make_current(ui_pixels(w), WIN_W, WIN_H);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

        glMatrixMode(GL_PROJECTION);
        glLoadIdentity();
        glPerspective(60.0f, (float)WIN_W / (float)WIN_H, 0.1f, 50.0f);

        glMatrixMode(GL_MODELVIEW);
        glLoadIdentity();
        glTranslatef(0.0f, 0.0f, -6.0f);

        // Центральный текстурированный куб
        glEnable(GL_TEXTURE_2D);
        glBindTexture(GL_TEXTURE_2D, tex_id);
        glPushMatrix();
        glRotatef(angle, 0.4f, 1.0f, 0.2f);
        draw_cube();
        glPopMatrix();

        // Орбитальная цветная пирамида (без текстуры)
        glDisable(GL_TEXTURE_2D);
        glPushMatrix();
        glRotatef(angle * 1.4f, 0.0f, 1.0f, 0.0f);
        glTranslatef(2.6f, 0.3f, 0.0f);
        glScalef(0.55f, 0.55f, 0.55f);
        glRotatef(-angle * 2.0f, 0.0f, 1.0f, 0.3f);
        draw_pyramid();
        glPopMatrix();

        // Второй спутник-кубик с другой стороны
        glEnable(GL_TEXTURE_2D);
        glPushMatrix();
        glRotatef(angle * 1.4f + 180.0f, 0.0f, 1.0f, 0.0f);
        glTranslatef(2.6f, -0.3f, 0.0f);
        glScalef(0.45f, 0.45f, 0.45f);
        glRotatef(angle * 2.5f, 1.0f, 0.5f, 0.0f);
        draw_cube();
        glPopMatrix();

        glFlush();

        // HUD поверх кадра через libui
        ui_fill(w, 0, 0, WIN_W, 24, 0x161A20);
        char nf[12], nt[12];
        ui_itoa(fps, nf);
        ui_itoa(ovgl_get_tri_count(), nt);
        ui_text(w, 8, 4, ovgl_get_backend() ? "OpenGL 1.1 (/lib/opengl.ll)  [Intel iGPU]" : "OpenGL 1.1 (/lib/opengl.ll)  [Software]", UI_ACCENT);
        ui_text(w, WIN_W - 120, 4, "FPS:", UI_TEXT_MUTED);
        ui_text(w, WIN_W - 86,  4, nf, UI_SUCCESS);
        ui_text(w, WIN_W - 56,  4, "Tri:", UI_TEXT_MUTED);
        ui_text(w, WIN_W - 28,  4, nt, UI_TEXT);

        ui_request_frame(w);
        ui_end(w);
    }

    ui_close(w);
    ov_exit(0);
    return 0;
}
