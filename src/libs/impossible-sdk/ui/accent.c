/* Impossible UI: fixed-point Q24 HSL accent shade derivation. Portable: no float, no libc. */
#include "accent.h"

/* Q24 fixed-point scale (1.0 == 16777216) for sRGB <-> HSL intermediate math. */
#define Q24_ONE 16777216LL
#define Q24_HALF 8388608LL

static int64_t mul_q24(int64_t a, int64_t b) {
    __int128 p = (__int128)a * (__int128)b;
    if (p >= 0) return (int64_t)((p + Q24_HALF) >> 24);
    return -(int64_t)(((-p) + Q24_HALF) >> 24);
}

static int64_t abs_i64(int64_t v) {
    return v < 0 ? -v : v;
}

static uint8_t q24_to_u8(int64_t v) {
    if (v <= 0) return 0u;
    if (v >= Q24_ONE) return 255u;
    int64_t scaled = (v * 255LL + Q24_HALF) >> 24;
    if (scaled < 0) return 0u;
    if (scaled > 255) return 255u;
    return (uint8_t)scaled;
}

static void rgb_to_hsl_q24(uint8_t r8, uint8_t g8, uint8_t b8,
                           int64_t *out_h6, int64_t *out_s, int64_t *out_l) {
    int64_t r = ((int64_t)r8 * Q24_ONE + 127LL) / 255LL;
    int64_t g = ((int64_t)g8 * Q24_ONE + 127LL) / 255LL;
    int64_t b = ((int64_t)b8 * Q24_ONE + 127LL) / 255LL;

    int64_t cmax = r;
    if (g > cmax) cmax = g;
    if (b > cmax) cmax = b;
    int64_t cmin = r;
    if (g < cmin) cmin = g;
    if (b < cmin) cmin = b;

    int64_t delta = cmax - cmin;
    int64_t l = (cmax + cmin) >> 1;
    *out_l = l;

    if (delta <= 0) {
        *out_h6 = 0;
        *out_s = 0;
        return;
    }

    int64_t denom = (l <= Q24_HALF) ? (cmax + cmin) : (2LL * Q24_ONE - cmax - cmin);
    if (denom <= 0) {
        *out_s = 0;
    } else {
        int64_t s = (int64_t)((((__int128)delta << 24) + (denom >> 1)) / denom);
        if (s > Q24_ONE) s = Q24_ONE;
        *out_s = s;
    }

    int64_t h6 = 0;
    if (cmax == r) {
        int64_t num = g - b;
        h6 = (num >= 0)
            ? (int64_t)((((__int128)num << 24) + (delta >> 1)) / delta)
            : -(int64_t)((((__int128)(-num) << 24) + (delta >> 1)) / delta);
        if (h6 < 0) h6 += 6LL * Q24_ONE;
    } else if (cmax == g) {
        int64_t num = b - r;
        int64_t q = (num >= 0)
            ? (int64_t)((((__int128)num << 24) + (delta >> 1)) / delta)
            : -(int64_t)((((__int128)(-num) << 24) + (delta >> 1)) / delta);
        h6 = q + 2LL * Q24_ONE;
    } else {
        int64_t num = r - g;
        int64_t q = (num >= 0)
            ? (int64_t)((((__int128)num << 24) + (delta >> 1)) / delta)
            : -(int64_t)((((__int128)(-num) << 24) + (delta >> 1)) / delta);
        h6 = q + 4LL * Q24_ONE;
    }
    if (h6 >= 6LL * Q24_ONE) h6 -= 6LL * Q24_ONE;
    if (h6 < 0) h6 += 6LL * Q24_ONE;
    *out_h6 = h6;
}

static uint32_t hsl_q24_to_argb(int64_t h6, int64_t s, int64_t l) {
    if (l <= 0) return 0xFF000000u;
    if (l >= Q24_ONE) return 0xFFFFFFFFu;
    if (s <= 0) {
        uint8_t g8 = q24_to_u8(l);
        return 0xFF000000u | ((uint32_t)g8 << 16) | ((uint32_t)g8 << 8) | (uint32_t)g8;
    }
    if (s > Q24_ONE) s = Q24_ONE;

    int64_t c = mul_q24(Q24_ONE - abs_i64(2LL * l - Q24_ONE), s);
    int64_t sector = h6 >> 24;
    if (sector < 0) sector = 0;
    if (sector > 5) sector = 5;
    int64_t f = h6 - (sector << 24);
    int64_t t = (sector & 1) ? (Q24_ONE - f) : f;
    int64_t x = mul_q24(c, t);
    int64_t m = l - (c >> 1);

    int64_t r1 = 0, g1 = 0, b1 = 0;
    switch (sector) {
        case 0: r1 = c; g1 = x; b1 = 0; break;
        case 1: r1 = x; g1 = c; b1 = 0; break;
        case 2: r1 = 0; g1 = c; b1 = x; break;
        case 3: r1 = 0; g1 = x; b1 = c; break;
        case 4: r1 = x; g1 = 0; b1 = c; break;
        default: r1 = c; g1 = 0; b1 = x; break;
    }
    uint8_t r8 = q24_to_u8(r1 + m);
    uint8_t g8 = q24_to_u8(g1 + m);
    uint8_t b8 = q24_to_u8(b1 + m);
    return 0xFF000000u | ((uint32_t)r8 << 16) | ((uint32_t)g8 << 8) | (uint32_t)b8;
}

void im_accent_derive(uint32_t accent_argb, im_accent_shades *out) {
    if (!out) return;
    uint8_t r = (uint8_t)((accent_argb >> 16) & 0xFFu);
    uint8_t g = (uint8_t)((accent_argb >> 8) & 0xFFu);
    uint8_t b = (uint8_t)(accent_argb & 0xFFu);
    out->accent = 0xFF000000u | (accent_argb & 0x00FFFFFFu);

    int64_t h6 = 0, s = 0, l = 0;
    rgb_to_hsl_q24(r, g, b, &h6, &s, &l);

    /* Fixed HSL lightness steps calibrated to Windows 11 AccentPalette across chromatic and neutral inputs
       (+5.5%, +19.0%, +27.0% for Light1..3; -5.5%, -13.0%, -21.0% for Dark1..3), preserving Hue and
       Saturation so vivid primaries stay vivid and luminance remains strictly monotonic. */
    out->light1 = hsl_q24_to_argb(h6, s, l + (55LL * Q24_ONE) / 1000LL);
    out->light2 = hsl_q24_to_argb(h6, s, l + (190LL * Q24_ONE) / 1000LL);
    out->light3 = hsl_q24_to_argb(h6, s, l + (270LL * Q24_ONE) / 1000LL);
    out->dark1  = hsl_q24_to_argb(h6, s, l - (55LL * Q24_ONE) / 1000LL);
    out->dark2  = hsl_q24_to_argb(h6, s, l - (130LL * Q24_ONE) / 1000LL);
    out->dark3  = hsl_q24_to_argb(h6, s, l - (210LL * Q24_ONE) / 1000LL);
}

void im_accent_fill_palette(im_palette *palette, uint32_t accent_argb) {
    if (!palette) return;
    im_accent_shades s;
    im_accent_derive(accent_argb, &s);
    im_accent_set_os_shades(palette, &s);
}

void im_accent_set_os_shades(im_palette *palette, const im_accent_shades *shades) {
    if (!palette || !shades) return;
    palette->slot[IM_SLOT_ACCENT] = shades->accent;
    palette->slot[IM_SLOT_ACCENT_COLOR_LIGHT_1] = shades->light1;
    palette->slot[IM_SLOT_ACCENT_COLOR_LIGHT_2] = shades->light2;
    palette->slot[IM_SLOT_ACCENT_COLOR_LIGHT_3] = shades->light3;
    palette->slot[IM_SLOT_ACCENT_COLOR_DARK_1] = shades->dark1;
    palette->slot[IM_SLOT_ACCENT_COLOR_DARK_2] = shades->dark2;
    palette->slot[IM_SLOT_ACCENT_COLOR_DARK_3] = shades->dark3;
    palette->slot[IM_SLOT_COLOR_CONTROL_ACCENT] = shades->accent;
}
