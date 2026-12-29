// span.h — отрезок строки треугольника, 8 пикселей за шаг на AVX2.
//
// Внутри отрезка всё линейно: 1/w (z), u и v в 16.16, туман и яркость. Так
// устроены и аффинный путь rasterBand, и его перспективные куски по 16
// пикселей, поэтому одна функция обслуживает оба. Полупрозрачное (TEX_BLEND)
// идёт старым путём: его мало, а смешивание с тем, что уже лежит в кадре,
// ломает простую маску.
//
// AVX2 включается, только если его поддерживает процессор И включила ОС
// (CPUID.OSXSAVE + XGETBV): ядро overOS делает это с XSAVE в switch_to.
#ifndef OV_SPAN_H
#define OV_SPAN_H

#include <stdint.h>

namespace ov {

struct Span {
    uint32_t*       frow;          // строка кадра
    float*          zrow;          // строка z-буфера (1/w; больше — ближе)
    const uint32_t* tp;            // тексели
    int             x, n;          // первый пиксель и сколько
    float           z, dz;
    uint32_t        U, dU, V, dV;  // 16.16, по модулю 2^32 (wrap текстуры)
    int32_t         F, dF;         // туман, 1/65536 доли
    int32_t         S, dS;         // яркость, 1/65536
    int             tmx, tmy, tsh; // маски и сдвиг текстуры (размеры — степени двойки)
    int             sr, sg, sb;    // цвет неба этой строки (к нему тянет туман)
};

// Весь треугольник в пределах полосы строк: подготовку (рёбра, градиенты)
// делает renderer.cpp, строки и пиксели — AVX2. Концы отрезков строк
// считаются той же формулой в double, что и в скалярном пути (с тем же
// запасом против щелей на склеенных гранях), а перспектива — честная на
// каждый пиксель: восемь делений одной командой вместо кусков по 16 пикселей.
struct TriBand {
    int y0, y1, bx0, bx1, w;          // строки [y0, y1), столбцы [bx0, bx1), ширина кадра
    float a[3];
    double erd[3], inva[3], b[3];     // рёбра в (bx0 + 0.5, y0 + 0.5) и их шаги
    float iw, iw_dx, iw_dy;           // 1/w
    float uw, uw_dx, uw_dy, vw, vw_dx, vw_dy;
    float s, s_dx, s_dy;              // яркость 0..1
    int   affine;                     // u, v, туман линейны по треугольнику (ниже)
    float u, u_dx, u_dy, v, v_dx, v_dy, f, f_dx, f_dy;   // 16.16 и туман в 1/65536
    float ftw, fth, fs, finv;         // размер текстуры * 65536, туман: начало и 256/длина
    int   fog;
    uint32_t*       color;
    float*          zbuf;
    const uint32_t* sky;              // цвет неба по строкам
    const uint32_t* tp;
    int tmx, tmy, tsh;
};

bool simd_avx2(void);              // проверить один раз при запуске
void tri_avx2_opaque(const TriBand& t);
void tri_avx2_cutout(const TriBand& t);
void span_avx2_opaque(const Span& s);
void span_avx2_cutout(const Span& s);

} // namespace ov

#endif
