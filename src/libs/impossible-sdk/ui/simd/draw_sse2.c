/* Impossible UI: optional x86_64 SSE2 row kernels, bit-exact with scalar blend() in ui/draw.c. */
#include "simd.h"
#include <emmintrin.h>

static void sse2_fill_span_opaque(uint32_t *dst, int count, uint32_t rgb24) {
    uint32_t px = rgb24 & 0x00FFFFFFu;
    int i = 0;
    __m128i v = _mm_set1_epi32((int)px);
    for (; i + 4 <= count; i += 4) {
        _mm_storeu_si128((__m128i *)(dst + i), v);
    }
    for (; i < count; i++) {
        dst[i] = px;
    }
}

static void sse2_blend_span_const(uint32_t *dst, int count, uint32_t color, uint32_t alpha) {
    uint32_t inv_a = 255u - alpha;
    uint32_t pb = (((color & 255u) * alpha + 127u) / 255u);
    uint32_t pg = ((((color >> 8) & 255u) * alpha + 127u) / 255u);
    uint32_t pr = ((((color >> 16) & 255u) * alpha + 127u) / 255u);

    __m128i zero = _mm_setzero_si128();
    __m128i v_inva = _mm_set1_epi16((short)inv_a);
    __m128i v_128 = _mm_set1_epi16(128); /* 127 + 1 for exact div255: ((u*inv_a + 127) + 1) */
    __m128i v_premul = _mm_setr_epi16(
        (short)pb, (short)pg, (short)pr, 0,
        (short)pb, (short)pg, (short)pr, 0);
    __m128i v_mask_rgb = _mm_set1_epi32(0x00FFFFFF);

    int i = 0;
    for (; i + 4 <= count; i += 4) {
        __m128i d4 = _mm_loadu_si128((const __m128i *)(dst + i));
        __m128i lo = _mm_unpacklo_epi8(d4, zero);
        __m128i hi = _mm_unpackhi_epi8(d4, zero);

        __m128i t_lo = _mm_add_epi16(_mm_mullo_epi16(lo, v_inva), v_128);
        t_lo = _mm_srli_epi16(_mm_add_epi16(t_lo, _mm_srli_epi16(t_lo, 8)), 8);
        __m128i r_lo = _mm_add_epi16(v_premul, t_lo);

        __m128i t_hi = _mm_add_epi16(_mm_mullo_epi16(hi, v_inva), v_128);
        t_hi = _mm_srli_epi16(_mm_add_epi16(t_hi, _mm_srli_epi16(t_hi, 8)), 8);
        __m128i r_hi = _mm_add_epi16(v_premul, t_hi);

        __m128i packed = _mm_and_si128(_mm_packus_epi16(r_lo, r_hi), v_mask_rgb);
        _mm_storeu_si128((__m128i *)(dst + i), packed);
    }
    for (; i < count; i++) {
        uint32_t below = dst[i];
        uint32_t ub = below & 255u;
        uint32_t ug = (below >> 8) & 255u;
        uint32_t ur = (below >> 16) & 255u;
        uint32_t ob = pb + (ub * inv_a + 127u) / 255u;
        uint32_t og = pg + (ug * inv_a + 127u) / 255u;
        uint32_t or_ = pr + (ur * inv_a + 127u) / 255u;
        dst[i] = ob | (og << 8) | (or_ << 16);
    }
}

static const im_draw_simd_ops k_sse2_ops = {
    .fill_span_opaque = sse2_fill_span_opaque,
    .blend_span_const = sse2_blend_span_const,
};

const im_draw_simd_ops *im_simd_sse2_ops(void) {
    return &k_sse2_ops;
}
