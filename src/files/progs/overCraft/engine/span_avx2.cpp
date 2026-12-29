// span_avx2.cpp — растеризация отрезка строки по 8 пикселей (AVX2 + FMA).
//
// Весь файл собирается под AVX2 прагмой ниже, остальной движок остаётся на
// SSE: эти функции зовутся, только если simd_avx2() сказал «да». Результат —
// пиксель в пиксель тот же, что у скалярного put_pixel/shade_fog в
// renderer.cpp: та же целочисленная арифметика, только в восьми полосах.
#pragma GCC target("avx2,fma")
#define _MM_MALLOC_H_INCLUDED          // mm_malloc.h тянет stdlib.h, а libc у нас нет
#include <immintrin.h>
#include "span.h"

namespace ov {

bool simd_avx2(void) {
    uint32_t a, b, c, d;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1), "c"(0));
    if (!((c >> 27) & 1) || !((c >> 28) & 1) || !((c >> 12) & 1)) return false;   // OSXSAVE, AVX, FMA
    uint32_t lo, hi;
    __asm__ volatile("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
    if ((lo & 6) != 6) return false;                     // ОС не сохраняет ymm — нельзя
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(0), "c"(0));
    if (a < 7) return false;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(7), "c"(0));
    return (b >> 5) & 1;                                 // AVX2
}

template <bool CUT>
static inline void span8(const Span& s) {
    const __m256i lane = _mm256_setr_epi32(0, 1, 2, 3, 4, 5, 6, 7);
    const __m256 lanef = _mm256_setr_ps(0, 1, 2, 3, 4, 5, 6, 7);
    __m256i U = _mm256_add_epi32(_mm256_set1_epi32((int)s.U), _mm256_mullo_epi32(lane, _mm256_set1_epi32((int)s.dU)));
    __m256i V = _mm256_add_epi32(_mm256_set1_epi32((int)s.V), _mm256_mullo_epi32(lane, _mm256_set1_epi32((int)s.dV)));
    __m256i F = _mm256_add_epi32(_mm256_set1_epi32(s.F), _mm256_mullo_epi32(lane, _mm256_set1_epi32(s.dF)));
    __m256i S = _mm256_add_epi32(_mm256_set1_epi32(s.S), _mm256_mullo_epi32(lane, _mm256_set1_epi32(s.dS)));
    __m256 z = _mm256_fmadd_ps(lanef, _mm256_set1_ps(s.dz), _mm256_set1_ps(s.z));
    const __m256i dU8 = _mm256_set1_epi32((int)(s.dU * 8)), dV8 = _mm256_set1_epi32((int)(s.dV * 8));
    const __m256i dF8 = _mm256_set1_epi32(s.dF * 8), dS8 = _mm256_set1_epi32(s.dS * 8);
    const __m256 dz8 = _mm256_set1_ps(s.dz * 8.0f);
    const __m256i tmx = _mm256_set1_epi32(s.tmx), tmy = _mm256_set1_epi32(s.tmy);
    const __m128i tsh = _mm_cvtsi32_si128(s.tsh);
    const __m256i k255 = _mm256_set1_epi32(255), k256 = _mm256_set1_epi32(256), zero = _mm256_setzero_si256();
    const __m256i skr = _mm256_set1_epi32(s.sr), skg = _mm256_set1_epi32(s.sg), skb = _mm256_set1_epi32(s.sb);
    const int* tp = (const int*)s.tp;
    uint32_t* frow = s.frow + s.x;
    float* zrow = s.zrow + s.x;

    for (int i = 0; i < s.n; i += 8) {
        int left = s.n - i;
        __m256i valid = left >= 8 ? _mm256_set1_epi32(-1) : _mm256_cmpgt_epi32(_mm256_set1_epi32(left), lane);
        __m256 zold = _mm256_maskload_ps(zrow + i, valid);
        __m256i m = _mm256_and_si256(valid, _mm256_castps_si256(_mm256_cmp_ps(z, zold, _CMP_GT_OQ)));
        if (!_mm256_testz_si256(m, m)) {
            // Тексель: (((V >> 16) & tmy) << tsh) + ((U >> 16) & tmx)
            __m256i idx = _mm256_add_epi32(
                _mm256_sll_epi32(_mm256_and_si256(_mm256_srli_epi32(V, 16), tmy), tsh),
                _mm256_and_si256(_mm256_srli_epi32(U, 16), tmx));
            __m256i c = _mm256_mask_i32gather_epi32(zero, tp, idx, m, 4);
            if (CUT) m = _mm256_and_si256(m, _mm256_srai_epi32(c, 31));     // альфа >= 0x80 — пиксель есть
            if (!_mm256_testz_si256(m, m)) {
                // Яркость: s8 = clamp(S >> 8, 0, 256), канал * s8 >> 8
                __m256i s8 = _mm256_min_epi32(_mm256_max_epi32(_mm256_srai_epi32(S, 8), zero), k256);
                __m256i r = _mm256_srli_epi32(_mm256_mullo_epi32(_mm256_and_si256(_mm256_srli_epi32(c, 16), k255), s8), 8);
                __m256i g = _mm256_srli_epi32(_mm256_mullo_epi32(_mm256_and_si256(_mm256_srli_epi32(c, 8), k255), s8), 8);
                __m256i b = _mm256_srli_epi32(_mm256_mullo_epi32(_mm256_and_si256(c, k255), s8), 8);
                // Туман: f = clamp(F >> 8, 0, 256); f = 0 оставляет цвет как есть
                __m256i f = _mm256_min_epi32(_mm256_max_epi32(_mm256_srai_epi32(F, 8), zero), k256);
                r = _mm256_add_epi32(r, _mm256_srai_epi32(_mm256_mullo_epi32(_mm256_sub_epi32(skr, r), f), 8));
                g = _mm256_add_epi32(g, _mm256_srai_epi32(_mm256_mullo_epi32(_mm256_sub_epi32(skg, g), f), 8));
                b = _mm256_add_epi32(b, _mm256_srai_epi32(_mm256_mullo_epi32(_mm256_sub_epi32(skb, b), f), 8));
                __m256i px = _mm256_or_si256(_mm256_or_si256(_mm256_slli_epi32(r, 16), _mm256_slli_epi32(g, 8)), b);
                _mm256_maskstore_epi32((int*)frow + i, m, px);
                _mm256_maskstore_ps(zrow + i, m, z);
            }
        }
        U = _mm256_add_epi32(U, dU8);
        V = _mm256_add_epi32(V, dV8);
        F = _mm256_add_epi32(F, dF8);
        S = _mm256_add_epi32(S, dS8);
        z = _mm256_add_ps(z, dz8);
    }
}

// Тексель, яркость и туман для восьми пикселей и запись по маске m — общая
// часть с span8 (та же арифметика, что у скалярного shade_fog)
template <bool CUT>
static inline void shade_store(uint32_t* frow, float* zrow, __m256i m, __m256 z, __m256i U, __m256i V, __m256i F, __m256i S,
                               const int* tp, __m256i tmx, __m256i tmy, __m128i tsh,
                               __m256i skr, __m256i skg, __m256i skb) {
    const __m256i k255 = _mm256_set1_epi32(255), k256 = _mm256_set1_epi32(256), zero = _mm256_setzero_si256();
    __m256i idx = _mm256_add_epi32(_mm256_sll_epi32(_mm256_and_si256(_mm256_srli_epi32(V, 16), tmy), tsh),
                                   _mm256_and_si256(_mm256_srli_epi32(U, 16), tmx));
    __m256i c = _mm256_mask_i32gather_epi32(zero, tp, idx, m, 4);
    if (CUT) {
        m = _mm256_and_si256(m, _mm256_srai_epi32(c, 31));
        if (_mm256_testz_si256(m, m)) return;
    }
    __m256i s8 = _mm256_min_epi32(_mm256_max_epi32(_mm256_srai_epi32(S, 8), zero), k256);
    __m256i r = _mm256_srli_epi32(_mm256_mullo_epi32(_mm256_and_si256(_mm256_srli_epi32(c, 16), k255), s8), 8);
    __m256i g = _mm256_srli_epi32(_mm256_mullo_epi32(_mm256_and_si256(_mm256_srli_epi32(c, 8), k255), s8), 8);
    __m256i b = _mm256_srli_epi32(_mm256_mullo_epi32(_mm256_and_si256(c, k255), s8), 8);
    __m256i f = _mm256_min_epi32(_mm256_max_epi32(_mm256_srai_epi32(F, 8), zero), k256);
    r = _mm256_add_epi32(r, _mm256_srai_epi32(_mm256_mullo_epi32(_mm256_sub_epi32(skr, r), f), 8));
    g = _mm256_add_epi32(g, _mm256_srai_epi32(_mm256_mullo_epi32(_mm256_sub_epi32(skg, g), f), 8));
    b = _mm256_add_epi32(b, _mm256_srai_epi32(_mm256_mullo_epi32(_mm256_sub_epi32(skb, b), f), 8));
    __m256i px = _mm256_or_si256(_mm256_or_si256(_mm256_slli_epi32(r, 16), _mm256_slli_epi32(g, 8)), b);
    _mm256_maskstore_epi32((int*)frow, m, px);
    _mm256_maskstore_ps(zrow, m, z);
}

template <bool CUT>
static void tri8(const TriBand& t) {
    const __m256 lanef = _mm256_setr_ps(0, 1, 2, 3, 4, 5, 6, 7);
    const __m256i lane = _mm256_setr_epi32(0, 1, 2, 3, 4, 5, 6, 7);
    const __m256i tmx = _mm256_set1_epi32(t.tmx), tmy = _mm256_set1_epi32(t.tmy);
    const __m128i tsh = _mm_cvtsi32_si128(t.tsh);
    const int* tp = (const int*)t.tp;
    const __m256 k65536 = _mm256_set1_ps(65536.0f), one = _mm256_set1_ps(1.0f);
    const __m256 ftw = _mm256_set1_ps(t.ftw), fth = _mm256_set1_ps(t.fth);
    const __m256 fs = _mm256_set1_ps(t.fs), fmul = _mm256_set1_ps(t.finv * 256.0f);
    double erd[3] = { t.erd[0], t.erd[1], t.erd[2] };
    // Где ребро пересекает строку: X = bx0 - erd / a. erd растёт на b за
    // строку, так что X — на -b/a: одно сложение вместо умножения на строку.
    // Ребро с a == 0 (горизонтальное) только решает, пуста ли строка
    double X[3], dX[3];
    for (int k = 0; k < 3; k++) {
        X[k] = (double)t.bx0 - erd[k] * t.inva[k];
        dX[k] = -t.b[k] * t.inva[k];
    }

    for (int y = t.y0; y < t.y1; y++) {
        float xs = (float)t.bx0, xe = (float)t.bx1;
        bool empty = false;
        for (int k = 0; k < 3; k++) {
            float ak = t.a[k];
            if (ak > 0.0f) { float x = (float)X[k] - 2e-3f; if (x > xs) xs = x; }   // запас: без щелей на общих рёбрах
            else if (ak < 0.0f) { float x = (float)X[k] + 2e-3f; if (x + 1.0f < xe) xe = x + 1.0f; }
            else if (erd[k] < 0.0) { empty = true; break; }
        }
        for (int k = 0; k < 3; k++) { erd[k] += t.b[k]; X[k] += dX[k]; }
        if (empty) continue;
        int ix0 = (int)xs;
        if ((float)ix0 < xs) ix0++;
        int ix1 = (int)xe;
        if (ix0 < t.bx0) ix0 = t.bx0;
        if (ix1 > t.bx1) ix1 = t.bx1;
        if (ix0 >= ix1) continue;

        // Значения атрибутов в начале строки (y - y0 строк от вершины полосы)
        const float dy = (float)(y - t.y0);
        const float r_iw = t.iw + t.iw_dy * dy, r_uw = t.uw + t.uw_dy * dy, r_vw = t.vw + t.vw_dy * dy;
        const float r_s = t.s + t.s_dy * dy;
        const float r_u = t.u + t.u_dy * dy, r_v = t.v + t.v_dy * dy, r_f = t.f + t.f_dy * dy;
        const uint32_t sky = t.sky[y];
        const __m256i skr = _mm256_set1_epi32((sky >> 16) & 255), skg = _mm256_set1_epi32((sky >> 8) & 255), skb = _mm256_set1_epi32(sky & 255);
        uint32_t* frow = t.color + y * t.w;
        float* zrow = t.zbuf + y * t.w;

        for (int x = ix0; x < ix1; x += 8) {
            const int left = ix1 - x;
            __m256i valid = left >= 8 ? _mm256_set1_epi32(-1) : _mm256_cmpgt_epi32(_mm256_set1_epi32(left), lane);
            const __m256 off = _mm256_add_ps(_mm256_set1_ps((float)(x - t.bx0)), lanef);
            __m256 z = _mm256_fmadd_ps(off, _mm256_set1_ps(t.iw_dx), _mm256_set1_ps(r_iw));
            __m256 zold = _mm256_maskload_ps(zrow + x, valid);
            __m256i m = _mm256_and_si256(valid, _mm256_castps_si256(_mm256_cmp_ps(z, zold, _CMP_GT_OQ)));
            if (_mm256_testz_si256(m, m)) continue;
            __m256i S = _mm256_cvttps_epi32(_mm256_mul_ps(_mm256_fmadd_ps(off, _mm256_set1_ps(t.s_dx), _mm256_set1_ps(r_s)), k65536));
            __m256i U, V, F;
            if (t.affine) {
                U = _mm256_cvttps_epi32(_mm256_fmadd_ps(off, _mm256_set1_ps(t.u_dx), _mm256_set1_ps(r_u)));
                V = _mm256_cvttps_epi32(_mm256_fmadd_ps(off, _mm256_set1_ps(t.v_dx), _mm256_set1_ps(r_v)));
                F = _mm256_cvttps_epi32(_mm256_fmadd_ps(off, _mm256_set1_ps(t.f_dx), _mm256_set1_ps(r_f)));
            } else {
                __m256 w = _mm256_div_ps(one, z);                // честная перспектива на каждый пиксель
                __m256 uw = _mm256_fmadd_ps(off, _mm256_set1_ps(t.uw_dx), _mm256_set1_ps(r_uw));
                __m256 vw = _mm256_fmadd_ps(off, _mm256_set1_ps(t.vw_dx), _mm256_set1_ps(r_vw));
                U = _mm256_cvttps_epi32(_mm256_mul_ps(_mm256_mul_ps(uw, w), ftw));
                V = _mm256_cvttps_epi32(_mm256_mul_ps(_mm256_mul_ps(vw, w), fth));
                F = t.fog ? _mm256_cvttps_epi32(_mm256_mul_ps(_mm256_sub_ps(w, fs), fmul)) : _mm256_setzero_si256();
            }
            shade_store<CUT>(frow + x, zrow + x, m, z, U, V, F, S, tp, tmx, tmy, tsh, skr, skg, skb);
        }
    }
}

void tri_avx2_opaque(const TriBand& t) { tri8<false>(t); }
void tri_avx2_cutout(const TriBand& t) { tri8<true>(t); }

void span_avx2_opaque(const Span& s) { span8<false>(s); }
void span_avx2_cutout(const Span& s) { span8<true>(s); }

} // namespace ov
