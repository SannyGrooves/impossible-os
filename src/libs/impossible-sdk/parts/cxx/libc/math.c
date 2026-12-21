/* IEEE-754 math, integer/float string conversions and formatting for the C++ runtime.
   Compiled with -fno-builtin; no <windows.h>, no C runtime, no libm. */
#include "im_libc.h"
#include <impossible/base.h>
#include <limits.h>

/* -------------------------------------------------------------------------- */
/* IEEE-754 bit helpers (0 ULP exact)                                         */
/* -------------------------------------------------------------------------- */

static uint64_t im_d2u(double x) {
    uint64_t u;
    memcpy(&u, &x, sizeof(u));
    return u;
}

static double im_u2d(uint64_t u) {
    double x;
    memcpy(&x, &u, sizeof(x));
    return x;
}

static uint32_t im_f2u(float x) {
    uint32_t u;
    memcpy(&u, &x, sizeof(u));
    return u;
}

static float im_u2f(uint32_t u) {
    float x;
    memcpy(&x, &u, sizeof(x));
    return x;
}

double IM_LIBC_SYM(fabs)(double x) {
    return im_u2d(im_d2u(x) & 0x7FFFFFFFFFFFFFFFULL);
}

float IM_LIBC_SYM(fabsf)(float x) {
    return im_u2f(im_f2u(x) & 0x7FFFFFFFU);
}

double IM_LIBC_SYM(copysign)(double x, double y) {
    return im_u2d((im_d2u(x) & 0x7FFFFFFFFFFFFFFFULL) | (im_d2u(y) & 0x8000000000000000ULL));
}

float IM_LIBC_SYM(copysignf)(float x, float y) {
    return im_u2f((im_f2u(x) & 0x7FFFFFFFU) | (im_f2u(y) & 0x80000000U));
}

double IM_LIBC_SYM(trunc)(double x) {
    uint64_t u = im_d2u(x);
    int exp = (int)((u >> 52) & 0x7FFU) - 1023;
    if (exp >= 52) return x;
    if (exp < 0) return im_u2d(u & 0x8000000000000000ULL);
    uint64_t mask = (1ULL << (52 - exp)) - 1ULL;
    return im_u2d(u & ~mask);
}

float IM_LIBC_SYM(truncf)(float x) {
    uint32_t u = im_f2u(x);
    int exp = (int)((u >> 23) & 0xFFU) - 127;
    if (exp >= 23) return x;
    if (exp < 0) return im_u2f(u & 0x80000000U);
    uint32_t mask = (1U << (23 - exp)) - 1U;
    return im_u2f(u & ~mask);
}

double IM_LIBC_SYM(floor)(double x) {
    uint64_t u = im_d2u(x);
    int exp = (int)((u >> 52) & 0x7FFU) - 1023;
    if (exp >= 52) return x;
    uint64_t sign = u >> 63;
    if (exp < 0) {
        if ((u & 0x7FFFFFFFFFFFFFFFULL) == 0) return x;
        return sign ? -1.0 : 0.0;
    }
    uint64_t mask = (1ULL << (52 - exp)) - 1ULL;
    if ((u & mask) == 0) return x;
    double t = im_u2d(u & ~mask);
    return sign ? (t - 1.0) : t;
}

float IM_LIBC_SYM(floorf)(float x) {
    uint32_t u = im_f2u(x);
    int exp = (int)((u >> 23) & 0xFFU) - 127;
    if (exp >= 23) return x;
    uint32_t sign = u >> 31;
    if (exp < 0) {
        if ((u & 0x7FFFFFFFU) == 0) return x;
        return sign ? -1.0f : 0.0f;
    }
    uint32_t mask = (1U << (23 - exp)) - 1U;
    if ((u & mask) == 0) return x;
    float t = im_u2f(u & ~mask);
    return sign ? (t - 1.0f) : t;
}

double IM_LIBC_SYM(ceil)(double x) {
    uint64_t u = im_d2u(x);
    int exp = (int)((u >> 52) & 0x7FFU) - 1023;
    if (exp >= 52) return x;
    uint64_t sign = u >> 63;
    if (exp < 0) {
        if ((u & 0x7FFFFFFFFFFFFFFFULL) == 0) return x;
        return sign ? -0.0 : 1.0;
    }
    uint64_t mask = (1ULL << (52 - exp)) - 1ULL;
    if ((u & mask) == 0) return x;
    double t = im_u2d(u & ~mask);
    return sign ? t : (t + 1.0);
}

float IM_LIBC_SYM(ceilf)(float x) {
    uint32_t u = im_f2u(x);
    int exp = (int)((u >> 23) & 0xFFU) - 127;
    if (exp >= 23) return x;
    uint32_t sign = u >> 31;
    if (exp < 0) {
        if ((u & 0x7FFFFFFFU) == 0) return x;
        return sign ? -0.0f : 1.0f;
    }
    uint32_t mask = (1U << (23 - exp)) - 1U;
    if ((u & mask) == 0) return x;
    float t = im_u2f(u & ~mask);
    return sign ? t : (t + 1.0f);
}

double IM_LIBC_SYM(frexp)(double x, int *exp) {
    uint64_t u = im_d2u(x);
    int e = (int)((u >> 52) & 0x7FFU);
    if (e == 0) {
        if ((u & 0x7FFFFFFFFFFFFFFFULL) == 0) {
            if (exp) *exp = 0;
            return x;
        }
        /* Subnormal: multiply by 2^64 to normalize. */
        x *= im_u2d(0x43F0000000000000ULL);
        u = im_d2u(x);
        e = (int)((u >> 52) & 0x7FFU) - 64;
    } else if (e == 0x7FF) {
        if (exp) *exp = 0;
        return x;
    }
    if (exp) *exp = e - 1022;
    u = (u & 0x800FFFFFFFFFFFFFULL) | 0x3FE0000000000000ULL;
    return im_u2d(u);
}

float IM_LIBC_SYM(frexpf)(float x, int *exp) {
    uint32_t u = im_f2u(x);
    int e = (int)((u >> 23) & 0xFFU);
    if (e == 0) {
        if ((u & 0x7FFFFFFFU) == 0) {
            if (exp) *exp = 0;
            return x;
        }
        x *= im_u2f(0x4F800000U); /* 2^32 */
        u = im_f2u(x);
        e = (int)((u >> 23) & 0xFFU) - 32;
    } else if (e == 0xFF) {
        if (exp) *exp = 0;
        return x;
    }
    if (exp) *exp = e - 126;
    u = (u & 0x807FFFFFU) | 0x3F000000U;
    return im_u2f(u);
}

double IM_LIBC_SYM(logb)(double x) {
    uint64_t u = im_d2u(x);
    uint64_t abs_u = u & 0x7FFFFFFFFFFFFFFFULL;
    if (abs_u == 0) return -__builtin_inf();
    int e = (int)(abs_u >> 52);
    if (e == 0x7FF) {
        return (abs_u & 0x000FFFFFFFFFFFFFULL) ? (x + x) : __builtin_inf();
    }
    if (e == 0) {
        int exp = 0;
        (void)IM_LIBC_SYM(frexp)(x, &exp);
        return (double)(exp - 1);
    }
    return (double)(e - 1023);
}

float IM_LIBC_SYM(logbf)(float x) {
    uint32_t u = im_f2u(x);
    uint32_t abs_u = u & 0x7FFFFFFFU;
    if (abs_u == 0) return -__builtin_inff();
    int e = (int)(abs_u >> 23);
    if (e == 0xFF) {
        return (abs_u & 0x007FFFFFU) ? (x + x) : __builtin_inff();
    }
    if (e == 0) {
        int exp = 0;
        (void)IM_LIBC_SYM(frexpf)(x, &exp);
        return (float)(exp - 1);
    }
    return (float)(e - 127);
}

double IM_LIBC_SYM(scalbn)(double x, int n) {
    if (n > 1023) {
        x *= im_u2d(0x7FE0000000000000ULL); /* 2^1023 */
        n -= 1023;
        if (n > 1023) {
            x *= im_u2d(0x7FE0000000000000ULL);
            n -= 1023;
            if (n > 1023) n = 1023;
        }
    } else if (n < -1022) {
        /* Scale by 2^-1022 * 2^53 = 2^-969 so intermediate stays normal (no double rounding). */
        x *= im_u2d(0x0360000000000000ULL);
        n += 969;
        if (n < -1022) {
            x *= im_u2d(0x0360000000000000ULL);
            n += 969;
            if (n < -1022) n = -1022;
        }
    }
    return x * im_u2d((uint64_t)(n + 1023) << 52);
}

float IM_LIBC_SYM(scalbnf)(float x, int n) {
    if (n > 127) {
        x *= im_u2f(0x7F000000U); /* 2^127 */
        n -= 127;
        if (n > 127) {
            x *= im_u2f(0x7F000000U);
            n -= 127;
            if (n > 127) n = 127;
        }
    } else if (n < -126) {
        /* Scale by 2^-126 * 2^24 = 2^-102 so intermediate stays normal. */
        x *= im_u2f(0x0C800000U);
        n += 102;
        if (n < -126) {
            x *= im_u2f(0x0C800000U);
            n += 102;
            if (n < -126) n = -126;
        }
    }
    return x * im_u2f((uint32_t)(n + 127) << 23);
}

double IM_LIBC_SYM(ldexp)(double x, int exp) {
    return IM_LIBC_SYM(scalbn)(x, exp);
}

float IM_LIBC_SYM(ldexpf)(float x, int exp) {
    return IM_LIBC_SYM(scalbnf)(x, exp);
}

/* -------------------------------------------------------------------------- */
/* Integer string conversions (exact errno = ERANGE and endptr)               */
/* -------------------------------------------------------------------------- */

static bool im_isspace_u32(uint32_t c) {
    return c == ' ' || (c >= '\t' && c <= '\r');
}

static int im_digit_val(uint32_t c) {
    if (c >= '0' && c <= '9') return (int)(c - '0');
    if (c >= 'a' && c <= 'z') return (int)(c - 'a' + 10);
    if (c >= 'A' && c <= 'Z') return (int)(c - 'A' + 10);
    return -1;
}

typedef uint32_t (*im_char_at_fn)(const void *s, size_t idx);

static uint32_t im_char_at_c(const void *s, size_t idx) {
    return (unsigned char)((const char *)s)[idx];
}

static uint32_t im_char_at_w(const void *s, size_t idx) {
    return (uint32_t)((const wchar_t *)s)[idx];
}

static uint64_t im_parse_uint(const void *s, im_char_at_fn at, size_t *end_idx,
                              int base, bool is_signed, uint64_t max_pos, uint64_t max_neg) {
    size_t i = 0;
    if (base != 0 && (base < 2 || base > 36)) {
        *IM_LIBC_SYM(_errno)() = IM_EINVAL;
        if (end_idx) *end_idx = 0;
        return 0;
    }
    while (im_isspace_u32(at(s, i))) i++;
    bool neg = false;
    uint32_t ch = at(s, i);
    if (ch == '+' || ch == '-') {
        neg = (ch == '-');
        i++;
    }
    if (base == 0 || base == 16) {
        if (at(s, i) == '0' && (at(s, i + 1) == 'x' || at(s, i + 1) == 'X')) {
            int d = im_digit_val(at(s, i + 2));
            if (d >= 0 && d < 16) {
                base = 16;
                i += 2;
            }
        }
    }
    if (base == 0) {
        base = (at(s, i) == '0') ? 8 : 10;
    }

    uint64_t limit = is_signed ? (neg ? max_neg : max_pos) : max_pos;
    uint64_t cutoff = limit / (uint64_t)base;
    uint64_t cutlim = limit % (uint64_t)base;
    uint64_t acc = 0;
    bool any = false;
    bool overflow = false;

    for (;;) {
        int d = im_digit_val(at(s, i));
        if (d < 0 || d >= base) break;
        any = true;
        if (overflow || acc > cutoff || (acc == cutoff && (uint64_t)d > cutlim)) {
            overflow = true;
        } else {
            acc = acc * (uint64_t)base + (uint64_t)d;
        }
        i++;
    }

    if (!any) {
        if (end_idx) *end_idx = 0;
        return 0;
    }
    if (end_idx) *end_idx = i;
    if (overflow) {
        *IM_LIBC_SYM(_errno)() = IM_ERANGE;
        return limit;
    }
    if (neg) {
        return (uint64_t)(0ULL - acc);
    }
    return acc;
}

long IM_LIBC_SYM(strtol)(const char *nptr, char **endptr, int base) {
    size_t idx = 0;
    uint64_t v = im_parse_uint(nptr, im_char_at_c, &idx, base, true,
                               (uint64_t)LONG_MAX, (uint64_t)LONG_MAX + 1ULL);
    if (endptr) *endptr = (char *)(nptr + idx);
    return (long)v;
}

unsigned long IM_LIBC_SYM(strtoul)(const char *nptr, char **endptr, int base) {
    size_t idx = 0;
    uint64_t v = im_parse_uint(nptr, im_char_at_c, &idx, base, false,
                               (uint64_t)ULONG_MAX, (uint64_t)ULONG_MAX);
    if (endptr) *endptr = (char *)(nptr + idx);
    return (unsigned long)v;
}

long long IM_LIBC_SYM(strtoll)(const char *nptr, char **endptr, int base) {
    size_t idx = 0;
    uint64_t v = im_parse_uint(nptr, im_char_at_c, &idx, base, true,
                               (uint64_t)LLONG_MAX, (uint64_t)LLONG_MAX + 1ULL);
    if (endptr) *endptr = (char *)(nptr + idx);
    return (long long)v;
}

unsigned long long IM_LIBC_SYM(strtoull)(const char *nptr, char **endptr, int base) {
    size_t idx = 0;
    uint64_t v = im_parse_uint(nptr, im_char_at_c, &idx, base, false,
                               (uint64_t)ULLONG_MAX, (uint64_t)ULLONG_MAX);
    if (endptr) *endptr = (char *)(nptr + idx);
    return (unsigned long long)v;
}

long IM_LIBC_SYM(wcstol)(const wchar_t *nptr, wchar_t **endptr, int base) {
    size_t idx = 0;
    uint64_t v = im_parse_uint(nptr, im_char_at_w, &idx, base, true,
                               (uint64_t)LONG_MAX, (uint64_t)LONG_MAX + 1ULL);
    if (endptr) *endptr = (wchar_t *)(nptr + idx);
    return (long)v;
}

unsigned long IM_LIBC_SYM(wcstoul)(const wchar_t *nptr, wchar_t **endptr, int base) {
    size_t idx = 0;
    uint64_t v = im_parse_uint(nptr, im_char_at_w, &idx, base, false,
                               (uint64_t)ULONG_MAX, (uint64_t)ULONG_MAX);
    if (endptr) *endptr = (wchar_t *)(nptr + idx);
    return (unsigned long)v;
}

long long IM_LIBC_SYM(wcstoll)(const wchar_t *nptr, wchar_t **endptr, int base) {
    size_t idx = 0;
    uint64_t v = im_parse_uint(nptr, im_char_at_w, &idx, base, true,
                               (uint64_t)LLONG_MAX, (uint64_t)LLONG_MAX + 1ULL);
    if (endptr) *endptr = (wchar_t *)(nptr + idx);
    return (long long)v;
}

unsigned long long IM_LIBC_SYM(wcstoull)(const wchar_t *nptr, wchar_t **endptr, int base) {
    size_t idx = 0;
    uint64_t v = im_parse_uint(nptr, im_char_at_w, &idx, base, false,
                               (uint64_t)ULLONG_MAX, (uint64_t)ULLONG_MAX);
    if (endptr) *endptr = (wchar_t *)(nptr + idx);
    return (unsigned long long)v;
}

/* -------------------------------------------------------------------------- */
/* Floating-point string conversions (<= 1 ULP, exact inf/nan/hex/errno/end)  */
/* -------------------------------------------------------------------------- */

static uint32_t im_tolower_u32(uint32_t c) {
    return (c >= 'A' && c <= 'Z') ? (c + ('a' - 'A')) : c;
}

static bool im_match_ci(const void *s, im_char_at_fn at, size_t idx, const char *lit) {
    for (size_t k = 0; lit[k]; k++) {
        if (im_tolower_u32(at(s, idx + k)) != (uint32_t)(unsigned char)lit[k]) return false;
    }
    return true;
}

/* 128-bit normalized floating-point scaling (bit 127 = 1, value = (hi*2^64 + lo) * 2^(e - 128))
   giving 120+ bits of precision so strtof/strtod/strtold round within <= 1 ULP across 10^-4932..10^4932. */
typedef struct {
    uint64_t hi;
    uint64_t lo;
    int e;
} im_f128;

static im_f128 im_f128_mul(im_f128 a, im_f128 b) {
    unsigned __int128 p0 = (unsigned __int128)a.lo * b.lo;
    unsigned __int128 p1 = (unsigned __int128)a.lo * b.hi;
    unsigned __int128 p2 = (unsigned __int128)a.hi * b.lo;
    unsigned __int128 p3 = (unsigned __int128)a.hi * b.hi;
    unsigned __int128 mid = (p0 >> 64) + (uint64_t)p1 + (uint64_t)p2;
    unsigned __int128 hi128 = p3 + (p1 >> 64) + (p2 >> 64) + (mid >> 64);
    uint64_t hi = (uint64_t)(hi128 >> 64);
    uint64_t lo = (uint64_t)hi128;
    int e = a.e + b.e;
    if ((hi & (1ULL << 63)) == 0) {
        hi = (hi << 1) | (lo >> 63);
        lo = (lo << 1) | ((uint64_t)mid >> 63);
        e -= 1;
    }
    im_f128 r = {hi, lo, e};
    return r;
}

static long double im_scalbnl(long double x, int n) {
    while (n > 8192) { x *= 0x1p8192L; n -= 8192; }
    while (n < -8192) { x *= 0x1p-8192L; n += 8192; }
    static const int steps[] = {4096, 2048, 1024, 512, 256, 128, 64, 32, 16, 8, 4, 2, 1};
    static const long double pos2[] = {
        0x1p4096L, 0x1p2048L, 0x1p1024L, 0x1p512L, 0x1p256L, 0x1p128L,
        0x1p64L, 0x1p32L, 0x1p16L, 0x1p8L, 0x1p4L, 0x1p2L, 0x1p1L
    };
    static const long double neg2[] = {
        0x1p-4096L, 0x1p-2048L, 0x1p-1024L, 0x1p-512L, 0x1p-256L, 0x1p-128L,
        0x1p-64L, 0x1p-32L, 0x1p-16L, 0x1p-8L, 0x1p-4L, 0x1p-2L, 0x1p-1L
    };
    if (n > 0) {
        while (n >= 4096) { x *= pos2[0]; n -= 4096; }
        for (size_t i = 1; i < sizeof(steps) / sizeof(steps[0]); i++) {
            if (n >= steps[i]) { x *= pos2[i]; n -= steps[i]; }
        }
    } else if (n < 0) {
        int m = -n;
        while (m >= 4096) { x *= neg2[0]; m -= 4096; }
        for (size_t i = 1; i < sizeof(steps) / sizeof(steps[0]); i++) {
            if (m >= steps[i]) { x *= neg2[i]; m -= steps[i]; }
        }
    }
    return x;
}

static long double im_scale_dec_to_ld(unsigned __int128 mant, long exp10, int target_prec, int min_exp) {
    static const im_f128 p10_pos[13] = {
        {0xa000000000000000ULL, 0x0000000000000000ULL, 4},
        {0xc800000000000000ULL, 0x0000000000000000ULL, 7},
        {0x9c40000000000000ULL, 0x0000000000000000ULL, 14},
        {0xbebc200000000000ULL, 0x0000000000000000ULL, 27},
        {0x8e1bc9bf04000000ULL, 0x0000000000000000ULL, 54},
        {0x9dc5ada82b70b59dULL, 0xf020000000000000ULL, 107},
        {0xc2781f49ffcfa6d5ULL, 0x3cbf6b71c76b25fbULL, 213},
        {0x93ba47c980e98cdfULL, 0xc66f336c36b10137ULL, 426},
        {0xaa7eebfb9df9de8dULL, 0xddbb901b98feeab8ULL, 851},
        {0xe319a0aea60e91c6ULL, 0xcc655c54bc5058f9ULL, 1701},
        {0xc976758681750c17ULL, 0x650d3d28f18b50ceULL, 3402},
        {0x9e8b3b5dc53d5de4ULL, 0xa74d28ce329ace52ULL, 6804},
        {0xc46052028a20979aULL, 0xc94c153f804a4a92ULL, 13607},
    };
    static const im_f128 p10_neg[13] = {
        {0xccccccccccccccccULL, 0xcccccccccccccccdULL, -3},
        {0xa3d70a3d70a3d70aULL, 0x3d70a3d70a3d70a4ULL, -6},
        {0xd1b71758e219652bULL, 0xd3c36113404ea4a9ULL, -13},
        {0xabcc77118461cefcULL, 0xfdc20d2b36ba7c3dULL, -26},
        {0xe69594bec44de15bULL, 0x4c2ebe687989a9b4ULL, -53},
        {0xcfb11ead453994baULL, 0x67de18eda5814af2ULL, -106},
        {0xa87fea27a539e9a5ULL, 0x3f2398d747b36224ULL, -212},
        {0xddd0467c64bce4a0ULL, 0xac7cb3f6d05ddbdfULL, -425},
        {0xc0314325637a1939ULL, 0xfa911155fefb5309ULL, -850},
        {0x9049ee32db23d21cULL, 0x7132d332e3f204d5ULL, -1700},
        {0xa2a682a5da57c0bdULL, 0x87a601586bd3f699ULL, -3401},
        {0xceae534f34362de4ULL, 0x492512d4f2ead2ccULL, -6803},
        {0xa6dd04c8d2ce9fdeULL, 0x2de38123a1c3cffcULL, -13606},
    };
    uint64_t hi = (uint64_t)(mant >> 64);
    uint64_t lo = (uint64_t)mant;
    int e = 128;
    if (hi == 0) {
        int sh = __builtin_clzll(lo);
        hi = lo << sh;
        lo = 0;
        e = 64 - sh;
    } else {
        int sh = __builtin_clzll(hi);
        if (sh > 0) {
            hi = (hi << sh) | (lo >> (64 - sh));
            lo <<= sh;
            e = 128 - sh;
        }
    }
    im_f128 acc = {hi, lo, e};
    const im_f128 *tab = (exp10 >= 0) ? p10_pos : p10_neg;
    unsigned long ae = (unsigned long)(exp10 >= 0 ? exp10 : -exp10);
    for (int bit = 0; bit < 13 && ae != 0; bit++, ae >>= 1) {
        if (ae & 1u) acc = im_f128_mul(acc, tab[bit]);
    }
    /* Round directly from 128-bit acc to the target precision (24, 53, or 64 bits) with
       round-to-nearest-even to eliminate double rounding when narrowing to float or double. */
    int eff_prec = target_prec;
    if (acc.e <= min_exp) {
        eff_prec = target_prec - (min_exp + 1 - acc.e);
    }
    if (eff_prec < 0) {
        return 0.0L;
    }
    if (eff_prec == 0) {
        bool above_half = ((acc.hi & ((1ULL << 63) - 1ULL)) != 0ULL) || (acc.lo != 0ULL);
        return above_half ? im_scalbnl(1.0L, min_exp - target_prec + 1) : 0.0L;
    }
    if (eff_prec >= 64) {
        uint64_t sig64 = acc.hi;
        if (acc.lo > (1ULL << 63) || (acc.lo == (1ULL << 63) && (sig64 & 1ULL))) {
            sig64++;
            if (sig64 == 0) {
                sig64 = 1ULL << 63;
                acc.e += 1;
            }
        }
        return im_scalbnl((long double)sig64, acc.e - 64);
    }
    int shift = 64 - eff_prec;
    uint64_t sig = acc.hi >> shift;
    uint64_t rem_hi = acc.hi & ((1ULL << shift) - 1ULL);
    uint64_t half = 1ULL << (shift - 1);
    if (rem_hi > half || (rem_hi == half && (acc.lo != 0ULL || (sig & 1ULL)))) {
        sig++;
        if (sig == (1ULL << eff_prec)) {
            sig >>= 1;
            acc.e += 1;
        }
    }
    return im_scalbnl((long double)sig, acc.e - eff_prec);
}

static long double im_parse_float(const void *s, im_char_at_fn at, size_t *end_idx,
                                  bool *is_zero_out, bool *explicit_inf_out,
                                  int target_prec, int min_exp) {
    size_t i = 0;
    if (is_zero_out) *is_zero_out = false;
    if (explicit_inf_out) *explicit_inf_out = false;
    while (im_isspace_u32(at(s, i))) i++;
    bool neg = false;
    uint32_t ch = at(s, i);
    if (ch == '+' || ch == '-') {
        neg = (ch == '-');
        i++;
    }

    /* inf / infinity */
    if (im_match_ci(s, at, i, "infinity")) {
        if (end_idx) *end_idx = i + 8;
        if (explicit_inf_out) *explicit_inf_out = true;
        return neg ? -__builtin_infl() : __builtin_infl();
    }
    if (im_match_ci(s, at, i, "inf")) {
        if (end_idx) *end_idx = i + 3;
        if (explicit_inf_out) *explicit_inf_out = true;
        return neg ? -__builtin_infl() : __builtin_infl();
    }
    /* nan / nan(n-char-seq) */
    if (im_match_ci(s, at, i, "nan")) {
        i += 3;
        if (at(s, i) == '(') {
            size_t j = i + 1;
            while (at(s, j) != 0 && at(s, j) != ')') {
                uint32_t c = at(s, j);
                if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_')) {
                    break;
                }
                j++;
            }
            if (at(s, j) == ')') i = j + 1;
        }
        if (end_idx) *end_idx = i;
        long double q = __builtin_nanl("");
        return neg ? -q : q;
    }

    /* Hexadecimal float: 0x[hex][.hex][p[+-]dec] */
    if (at(s, i) == '0' && (at(s, i + 1) == 'x' || at(s, i + 1) == 'X')) {
        size_t j = i + 2;
        bool seen_dot = false;
        bool any_hex = false;
        uint64_t sig = 0;
        int sig_bits = 0;
        long exp2 = 0;
        bool sticky = false;
        for (;;) {
            uint32_t c = at(s, j);
            if (c == '.' && !seen_dot) {
                seen_dot = true;
                j++;
                continue;
            }
            int d = im_digit_val(c);
            if (d < 0 || d >= 16) break;
            any_hex = true;
            if (sig != 0 || d != 0) {
                if (sig_bits < 60) {
                    sig = (sig << 4) | (uint64_t)d;
                    sig_bits += 4;
                    if (seen_dot) exp2 -= 4;
                } else {
                    if (d != 0) sticky = true;
                    if (!seen_dot) exp2 += 4;
                }
            } else if (seen_dot) {
                exp2 -= 4;
            }
            j++;
        }
        if (any_hex) {
            if (at(s, j) == 'p' || at(s, j) == 'P') {
                size_t pe = j + 1;
                bool eneg = false;
                if (at(s, pe) == '+' || at(s, pe) == '-') {
                    eneg = (at(s, pe) == '-');
                    pe++;
                }
                long eacc = 0;
                bool any_e = false;
                while (at(s, pe) >= '0' && at(s, pe) <= '9') {
                    any_e = true;
                    if (eacc < 1000000L) eacc = eacc * 10L + (long)(at(s, pe) - '0');
                    pe++;
                }
                if (any_e) {
                    exp2 += eneg ? -eacc : eacc;
                    j = pe;
                }
            }
            if (end_idx) *end_idx = j;
            if (sig == 0) {
                if (is_zero_out) *is_zero_out = true;
                return neg ? -0.0L : 0.0L;
            }
            if (sticky) sig |= 1ULL;
            long double val = (long double)sig;
            if (exp2 > 16384L) return neg ? -__builtin_infl() : __builtin_infl();
            if (exp2 < -16500L) return neg ? -0.0L : 0.0L;
            while (exp2 > 512L) { val *= 0x1p512L; exp2 -= 512L; }
            while (exp2 < -512L) { val *= 0x1p-512L; exp2 += 512L; }
            if (exp2 > 0) val *= (long double)IM_LIBC_SYM(scalbn)(1.0, (int)exp2);
            else if (exp2 < 0) val *= (long double)IM_LIBC_SYM(scalbn)(1.0, (int)exp2);
            return neg ? -val : val;
        }
        /* No hex digits after 0x -> parse just the leading '0'. */
    }

    /* Decimal float: accumulate up to 24 significant digits in 128-bit integer
       so long double (64-bit significand) converts within <= 1 ULP. */
    bool seen_dot = false;
    bool any_digit = false;
    unsigned __int128 mant = 0;
    int kept_digits = 0;
    bool seen_25th = false;
    long exp10 = 0;
    bool round_half_up = false;
    bool sticky_dec = false;
    for (;;) {
        uint32_t c = at(s, i);
        if (c == '.' && !seen_dot) {
            seen_dot = true;
            i++;
            continue;
        }
        if (c < '0' || c > '9') break;
        any_digit = true;
        unsigned d = (unsigned)(c - '0');
        if (mant != 0 || d != 0) {
            if (kept_digits < 24) {
                mant = mant * 10u + d;
                kept_digits++;
                if (seen_dot) exp10--;
            } else {
                if (!seen_25th) {
                    if (d >= 5u) round_half_up = true;
                    seen_25th = true;
                } else if (d != 0) {
                    sticky_dec = true;
                }
                if (!seen_dot) exp10++;
            }
        } else if (seen_dot) {
            /* Leading zeros after decimal point shift the first nonzero digit's place value. */
            exp10--;
        }
        i++;
    }
    if (!any_digit) {
        if (end_idx) *end_idx = 0;
        if (is_zero_out) *is_zero_out = true;
        return 0.0L;
    }

    if (at(s, i) == 'e' || at(s, i) == 'E') {
        size_t pe = i + 1;
        bool eneg = false;
        if (at(s, pe) == '+' || at(s, pe) == '-') {
            eneg = (at(s, pe) == '-');
            pe++;
        }
        long eacc = 0;
        bool any_e = false;
        while (at(s, pe) >= '0' && at(s, pe) <= '9') {
            any_e = true;
            if (eacc < 1000000L) eacc = eacc * 10L + (long)(at(s, pe) - '0');
            pe++;
        }
        if (any_e) {
            exp10 += eneg ? -eacc : eacc;
            i = pe;
        }
    }
    if (end_idx) *end_idx = i;

    if (mant == 0) {
        if (is_zero_out) *is_zero_out = true;
        return neg ? -0.0L : 0.0L;
    }
    if (round_half_up || sticky_dec) {
        mant += 1u;
    }
    long eff_exp10 = exp10 + (long)(kept_digits - 1);
    if (eff_exp10 > 4935L) return neg ? -__builtin_infl() : __builtin_infl();
    if (eff_exp10 < -4960L) return neg ? -0.0L : 0.0L;

    long double val = im_scale_dec_to_ld(mant, exp10, target_prec, min_exp);
    return neg ? -val : val;
}

static double im_finish_double(long double ld, bool zero_in, bool explicit_inf) {
    double d = (double)ld;
    uint64_t u = im_d2u(d);
    uint64_t abs_u = u & 0x7FFFFFFFFFFFFFFFULL;
    bool d_inf = (abs_u == 0x7FF0000000000000ULL);
    bool d_zero = (abs_u == 0);
    bool d_sub = (abs_u != 0 && abs_u < 0x0010000000000000ULL);
    if ((d_inf && !explicit_inf) || ((d_zero || d_sub) && !zero_in)) {
        *IM_LIBC_SYM(_errno)() = IM_ERANGE;
    }
    return d;
}

static float im_finish_float(long double ld, bool zero_in, bool explicit_inf) {
    float f = (float)ld;
    uint32_t u = im_f2u(f);
    uint32_t abs_u = u & 0x7FFFFFFFU;
    bool f_inf = (abs_u == 0x7F800000U);
    bool f_zero = (abs_u == 0);
    bool f_sub = (abs_u != 0 && abs_u < 0x00800000U);
    if ((f_inf && !explicit_inf) || ((f_zero || f_sub) && !zero_in)) {
        *IM_LIBC_SYM(_errno)() = IM_ERANGE;
    }
    return f;
}

static long double im_finish_ldouble(long double ld, bool zero_in, bool explicit_inf) {
    long double abs_ld = ld < 0.0L ? -ld : ld;
    bool ld_sub = (abs_ld != 0.0L && abs_ld < __LDBL_MIN__);
    if ((__builtin_isinf(ld) && !explicit_inf) || ((ld == 0.0L || ld_sub) && !zero_in)) {
        *IM_LIBC_SYM(_errno)() = IM_ERANGE;
    }
    return ld;
}

double IM_LIBC_SYM(strtod)(const char *nptr, char **endptr) {
    size_t idx = 0;
    bool zero_in = false, explicit_inf = false;
    long double ld = im_parse_float(nptr, im_char_at_c, &idx, &zero_in, &explicit_inf, 53, -1022);
    if (endptr) *endptr = (char *)(nptr + idx);
    if (idx == 0) return 0.0;
    return im_finish_double(ld, zero_in, explicit_inf);
}

float IM_LIBC_SYM(strtof)(const char *nptr, char **endptr) {
    size_t idx = 0;
    bool zero_in = false, explicit_inf = false;
    long double ld = im_parse_float(nptr, im_char_at_c, &idx, &zero_in, &explicit_inf, 24, -126);
    if (endptr) *endptr = (char *)(nptr + idx);
    if (idx == 0) return 0.0f;
    return im_finish_float(ld, zero_in, explicit_inf);
}

long double IM_LIBC_SYM(strtold)(const char *nptr, char **endptr) {
    size_t idx = 0;
    bool zero_in = false, explicit_inf = false;
    long double ld = im_parse_float(nptr, im_char_at_c, &idx, &zero_in, &explicit_inf, 64, -16382);
    if (endptr) *endptr = (char *)(nptr + idx);
    if (idx == 0) return 0.0L;
    return im_finish_ldouble(ld, zero_in, explicit_inf);
}

double IM_LIBC_SYM(wcstod)(const wchar_t *nptr, wchar_t **endptr) {
    size_t idx = 0;
    bool zero_in = false, explicit_inf = false;
    long double ld = im_parse_float(nptr, im_char_at_w, &idx, &zero_in, &explicit_inf, 53, -1022);
    if (endptr) *endptr = (wchar_t *)(nptr + idx);
    if (idx == 0) return 0.0;
    return im_finish_double(ld, zero_in, explicit_inf);
}

float IM_LIBC_SYM(wcstof)(const wchar_t *nptr, wchar_t **endptr) {
    size_t idx = 0;
    bool zero_in = false, explicit_inf = false;
    long double ld = im_parse_float(nptr, im_char_at_w, &idx, &zero_in, &explicit_inf, 24, -126);
    if (endptr) *endptr = (wchar_t *)(nptr + idx);
    if (idx == 0) return 0.0f;
    return im_finish_float(ld, zero_in, explicit_inf);
}

long double IM_LIBC_SYM(wcstold)(const wchar_t *nptr, wchar_t **endptr) {
    size_t idx = 0;
    bool zero_in = false, explicit_inf = false;
    long double ld = im_parse_float(nptr, im_char_at_w, &idx, &zero_in, &explicit_inf, 64, -16382);
    if (endptr) *endptr = (wchar_t *)(nptr + idx);
    if (idx == 0) return 0.0L;
    return im_finish_ldouble(ld, zero_in, explicit_inf);
}

/* -------------------------------------------------------------------------- */
/* Formatting: vsnprintf / snprintf / vswprintf / swprintf                    */
/* -------------------------------------------------------------------------- */

typedef struct {
    char *cbuf;
    wchar_t *wbuf;
    size_t cap;
    size_t len;
} im_fmt_out;

static void im_fmt_putc(im_fmt_out *o, uint32_t c) {
    if (o->cap > 0 && o->len + 1u < o->cap) {
        if (o->cbuf) o->cbuf[o->len] = (char)c;
        if (o->wbuf) o->wbuf[o->len] = (wchar_t)c;
    }
    o->len++;
}

static void im_fmt_puts(im_fmt_out *o, const char *s, size_t n) {
    for (size_t i = 0; i < n; i++) im_fmt_putc(o, (unsigned char)s[i]);
}

static void im_fmt_pad(im_fmt_out *o, char ch, int count) {
    for (int i = 0; i < count; i++) im_fmt_putc(o, (unsigned char)ch);
}

static void im_fmt_uint(im_fmt_out *o, uint64_t val, int base, bool upper,
                        bool neg, bool plus, bool space, bool left, bool zero,
                        int width, int prec) {
    char digits[64];
    int nd = 0;
    const char *tab = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    if (val == 0 && prec != 0) {
        digits[nd++] = '0';
    } else {
        while (val != 0) {
            digits[nd++] = tab[val % (unsigned)base];
            val /= (unsigned)base;
        }
    }
    int zeros = (prec > nd) ? (prec - nd) : 0;
    char sign = neg ? '-' : (plus ? '+' : (space ? ' ' : '\0'));
    int total = nd + zeros + (sign ? 1 : 0);
    int pad = (width > total) ? (width - total) : 0;
    if (!left && (!zero || prec >= 0)) im_fmt_pad(o, ' ', pad);
    if (sign) im_fmt_putc(o, (unsigned char)sign);
    if (!left && zero && prec < 0) im_fmt_pad(o, '0', pad);
    im_fmt_pad(o, '0', zeros);
    for (int i = nd - 1; i >= 0; i--) im_fmt_putc(o, (unsigned char)digits[i]);
    if (left) im_fmt_pad(o, ' ', pad);
}

static void im_fmt_put_wide(im_fmt_out *o, uint32_t cp) {
    if (o->wbuf) {
        im_fmt_putc(o, cp);
        return;
    }
    if (cp < 0x80u) {
        im_fmt_putc(o, cp);
    } else if (cp < 0x800u) {
        im_fmt_putc(o, 0xC0u | (cp >> 6));
        im_fmt_putc(o, 0x80u | (cp & 0x3Fu));
    } else if (cp < 0x10000u) {
        im_fmt_putc(o, 0xE0u | (cp >> 12));
        im_fmt_putc(o, 0x80u | ((cp >> 6) & 0x3Fu));
        im_fmt_putc(o, 0x80u | (cp & 0x3Fu));
    } else {
        im_fmt_putc(o, 0xF0u | ((cp >> 18) & 0x07u));
        im_fmt_putc(o, 0x80u | ((cp >> 12) & 0x3Fu));
        im_fmt_putc(o, 0x80u | ((cp >> 6) & 0x3Fu));
        im_fmt_putc(o, 0x80u | (cp & 0x3Fu));
    }
}

static size_t im_utf8_len(uint32_t cp) {
    if (cp < 0x80u) return 1u;
    if (cp < 0x800u) return 2u;
    if (cp < 0x10000u) return 3u;
    return 4u;
}

/* Decode one Unicode scalar from a NUL-terminated wchar_t string (handles UTF-16 surrogate pairs on Windows). */
static uint32_t im_next_wide_cp(const wchar_t *ws, size_t *pos) {
    uint32_t u = (uint32_t)ws[*pos];
    (*pos)++;
    if (sizeof(wchar_t) == 2u && u >= 0xD800u && u <= 0xDBFFu) {
        uint32_t lo = (uint32_t)ws[*pos];
        if (lo >= 0xDC00u && lo <= 0xDFFFu) {
            (*pos)++;
            return 0x10000u + ((u - 0xD800u) << 10) + (lo - 0xDC00u);
        }
    }
    return u;
}

/* Exact binary frexp for long double (handles x86_64 80-bit and 64-bit long double). */
static long double im_frexpl(long double x, int *exp_out) {
    if (x == 0.0L) {
        *exp_out = 0;
        return x;
    }
    int e = 0;
    static const int steps[] = {8192, 4096, 2048, 1024, 512, 256, 128, 64, 32, 16, 8, 4, 2, 1};
    static const long double pos2[] = {
        0x1p8192L, 0x1p4096L, 0x1p2048L, 0x1p1024L, 0x1p512L, 0x1p256L, 0x1p128L,
        0x1p64L, 0x1p32L, 0x1p16L, 0x1p8L, 0x1p4L, 0x1p2L, 0x1p1L
    };
    static const long double neg2[] = {
        0x1p-8192L, 0x1p-4096L, 0x1p-2048L, 0x1p-1024L, 0x1p-512L, 0x1p-256L, 0x1p-128L,
        0x1p-64L, 0x1p-32L, 0x1p-16L, 0x1p-8L, 0x1p-4L, 0x1p-2L, 0x1p-1L
    };
    if (x >= 1.0L) {
        for (size_t i = 0; i < sizeof(steps) / sizeof(steps[0]); i++) {
            if (x >= pos2[i]) { x *= neg2[i]; e += steps[i]; }
        }
        if (x >= 1.0L) { x *= 0.5L; e += 1; }
    } else if (x < 0.5L) {
        for (size_t i = 0; i < sizeof(steps) / sizeof(steps[0]); i++) {
            if (x < neg2[i]) { x *= pos2[i]; e -= steps[i]; }
        }
        if (x < 0.5L) { x *= 2.0L; e -= 1; }
    }
    *exp_out = e;
    return x;
}

static char *im_fmt_u9(uint32_t x, char *s) {
    for (; x; x /= 10u) *--s = (char)('0' + (x % 10u));
    return s;
}

/* Exact base-10^9 big-integer decimal formatting (handles arbitrary finite IEEE-754
   magnitudes with exact digits and round-to-nearest-even for %f, %e, %g). */
static void im_fmt_float(im_fmt_out *o, long double val, char spec,
                         bool plus, bool space, bool left, bool zero, bool alt,
                         int width, int prec) {
    bool upper = (spec == 'F' || spec == 'E' || spec == 'G');
    char kind = (spec == 'F' || spec == 'f') ? 'f' : ((spec == 'E' || spec == 'e') ? 'e' : 'g');
    bool neg = __builtin_signbit(val) != 0;
    if (__builtin_isnan(val) || __builtin_isinf(val)) {
        const char *s = __builtin_isnan(val) ? (upper ? "NAN" : "nan") : (upper ? "INF" : "inf");
        char sign = neg ? '-' : (plus ? '+' : (space ? ' ' : '\0'));
        int total = 3 + (sign ? 1 : 0);
        int pad = width > total ? width - total : 0;
        if (!left) im_fmt_pad(o, ' ', pad);
        if (sign) im_fmt_putc(o, (unsigned char)sign);
        im_fmt_puts(o, s, 3);
        if (left) im_fmt_pad(o, ' ', pad);
        return;
    }
    if (neg) val = -val;
    if (prec < 0) prec = 6;
    char sign = neg ? '-' : (plus ? '+' : (space ? ' ' : '\0'));

    /* Build exact base-10^9 representation in big[0..BIG_CAP-1], decimal point after
       virtual limb index r_idx. Covers the full IEEE-754 double and 80-bit long double
       range (+/-16445 bits) with zero lost digits using a sliding window for leading zeros. */
    enum { BIG_CAP = 1408 };
    uint32_t big[BIG_CAP];
    int e2 = 0;
    long double y = im_frexpl(val, &e2);
    if (val != 0.0L) {
        /* 0.5 <= y < 1, so y * 2^28 is strictly < 2^28 = 268,435,456 < 10^9. */
        y *= 0x1p28L;
        e2 -= 28;
    }
    int a_idx, r_idx, z_idx;
    if (e2 < 0) {
        a_idx = r_idx = z_idx = 0;
    } else {
        a_idx = r_idx = z_idx = BIG_CAP - 16;
    }
    do {
        uint32_t limb = (uint32_t)y;
        big[z_idx++] = limb;
        y = 1000000000.0L * (y - (long double)limb);
    } while (y != 0.0L && z_idx < BIG_CAP);

    while (e2 > 0) {
        uint32_t carry = 0;
        int sh = e2 < 29 ? e2 : 29;
        for (int d = z_idx - 1; d >= a_idx; d--) {
            uint64_t x = ((uint64_t)big[d] << sh) + carry;
            big[d] = (uint32_t)(x % 1000000000ULL);
            carry = (uint32_t)(x / 1000000000ULL);
        }
        if (carry && a_idx > 0) {
            big[--a_idx] = carry;
        }
        while (z_idx > a_idx && big[z_idx - 1] == 0) z_idx--;
        e2 -= sh;
    }
    bool sticky_tail = false;
    while (e2 < 0) {
        uint32_t carry = 0;
        int sh = (-e2) < 9 ? (-e2) : 9;
        uint32_t mask = (1u << sh) - 1u;
        uint32_t mul = 1000000000u >> sh;
        for (int d = a_idx; d < z_idx; d++) {
            uint32_t rem = big[d] & mask;
            big[d] = (big[d] >> sh) + carry;
            carry = mul * rem;
        }
        if (carry) {
            if (z_idx < BIG_CAP) {
                big[z_idx++] = carry;
            } else {
                sticky_tail = true;
            }
        }
        while (a_idx < z_idx && big[a_idx] == 0) a_idx++;
        if (a_idx >= 32) {
            int count = z_idx - a_idx;
            for (int k = 0; k < count; k++) big[k] = big[a_idx + k];
            r_idx -= a_idx;
            z_idx = count;
            a_idx = 0;
        }
        e2 += sh;
    }

    /* Compute decimal exponent e10 of the most significant nonzero digit. */
    int e10 = 0;
    if (a_idx < z_idx) {
        int d = a_idx;
        while (d < z_idx && big[d] == 0) d++;
        if (d < z_idx) {
            e10 = (r_idx - d) * 9;
            for (uint32_t x = big[d]; x >= 10u; x /= 10u) e10++;
            a_idx = d;
        } else {
            a_idx = r_idx = 0;
            z_idx = 1;
            big[0] = 0;
            e10 = 0;
            sticky_tail = false;
        }
    } else {
        a_idx = r_idx = 0;
        z_idx = 1;
        big[0] = 0;
        e10 = 0;
        sticky_tail = false;
    }

    bool is_g = (kind == 'g');
    int g_p = (prec == 0) ? 1 : prec;
    bool strip_trailing = false;

    /* Round exact base-10^9 limbs at the target decimal place using round-to-nearest-even.
       For %g, C11 7.21.6.1 rounds to g_p significant digits first and selects %f vs %e
       from the post-rounding exponent e10. */
    int round_digit_from_r = is_g ? ((g_p - 1) - e10) : ((kind == 'e') ? (prec - e10) : prec);
    int limb_offset = (round_digit_from_r >= 0) ? ((round_digit_from_r + 8) / 9) : (round_digit_from_r / 9);
    int pos_in_limb = limb_offset * 9 - round_digit_from_r; /* 0..8 from LSB of target limb */
    int d_round = r_idx + limb_offset;

    if (d_round >= a_idx && d_round < z_idx) {
        uint32_t unit = 1u;
        for (int k = 0; k < pos_in_limb; k++) unit *= 10u;
        uint32_t half = unit / 2u;
        uint32_t rem = (unit > 1u) ? (big[d_round] % unit) : 0u;
        bool has_tail = sticky_tail;
        for (int t = d_round + 1; t < z_idx && !has_tail; t++) {
            if (big[t] != 0) has_tail = true;
        }
        bool round_up = false;
        if (unit > 1u) {
            if (rem > half) round_up = true;
            else if (rem == half) {
                if (has_tail || (((big[d_round] / unit) & 1u) != 0u)) round_up = true;
            }
            big[d_round] -= rem;
        } else if (d_round + 1 < z_idx) {
            uint32_t next_limb = big[d_round + 1];
            bool tail2 = sticky_tail;
            for (int t = d_round + 2; t < z_idx && !tail2; t++) {
                if (big[t] != 0) tail2 = true;
            }
            if (next_limb > 500000000u) round_up = true;
            else if (next_limb == 500000000u && (tail2 || ((big[d_round] & 1u) != 0u))) round_up = true;
        }
        z_idx = d_round + 1;
        if (round_up) {
            uint32_t carry = unit;
            for (int p = d_round; p >= a_idx && carry; p--) {
                uint64_t sum = (uint64_t)big[p] + carry;
                if (sum >= 1000000000ULL) {
                    big[p] = (uint32_t)(sum - 1000000000ULL);
                    carry = 1u;
                } else {
                    big[p] = (uint32_t)sum;
                    carry = 0u;
                }
            }
            if (carry) {
                if (a_idx > 0) {
                    big[--a_idx] = carry;
                } else if (z_idx < BIG_CAP) {
                    for (int k = z_idx; k > 0; k--) big[k] = big[k - 1];
                    z_idx++;
                    r_idx++;
                    big[0] = carry;
                }
            }
            e10 = (r_idx - a_idx) * 9;
            for (uint32_t x = big[a_idx]; x >= 10u; x /= 10u) e10++;
        }
    } else if (d_round < a_idx) {
        /* Retained place is strictly left of the first nonzero limb (e.g., %.0f of 0.75). */
        bool round_up = false;
        if (d_round == a_idx - 1 && pos_in_limb == 0 && a_idx < z_idx) {
            uint32_t next_limb = big[a_idx];
            bool tail2 = sticky_tail;
            for (int t = a_idx + 1; t < z_idx && !tail2; t++) {
                if (big[t] != 0) tail2 = true;
            }
            /* Retained digit is 0 (even), so exact half rounds down to 0. */
            if (next_limb > 500000000u || (next_limb == 500000000u && tail2)) {
                round_up = true;
            }
        }
        if (round_up) {
            if (a_idx == 0 && z_idx < BIG_CAP) {
                r_idx++;
                a_idx = 1;
            }
            a_idx--;
            big[a_idx] = 1u;
            z_idx = a_idx + 1;
            e10 = (r_idx - a_idx) * 9;
        } else {
            a_idx = r_idx = 0;
            z_idx = 1;
            big[0] = 0;
            e10 = 0;
        }
    }

    if (is_g) {
        if (e10 < -4 || e10 >= g_p) {
            kind = 'e';
            prec = g_p - 1;
        } else {
            kind = 'f';
            prec = g_p - 1 - e10;
            if (prec < 0) prec = 0;
        }
        strip_trailing = !alt;
    }

    /* Helper to read the decimal digit at place 10^p (p=0 is units, p=-1 is tenths). */
    #define IM_GET_DIGIT(place) ({ \
        int _pl = (place); \
        int _lo = (_pl >= 0) ? -(_pl / 9) : ((-_pl + 8) / 9); \
        int _in = (_pl >= 0) ? (_pl % 9) : (_lo * 9 + _pl); \
        int _lp = r_idx + _lo; \
        uint32_t _lv = (_lp >= a_idx && _lp < z_idx) ? big[_lp] : 0u; \
        for (int _k = 0; _k < _in; _k++) _lv /= 10u; \
        (char)('0' + (_lv % 10u)); \
    })

    if (kind == 'e') {
        int frac_len = prec;
        if (strip_trailing) {
            while (frac_len > 0 && IM_GET_DIGIT(e10 - frac_len) == '0') frac_len--;
        }
        char ebuf[16];
        int ne = 0;
        int ae = e10 < 0 ? -e10 : e10;
        while (ae > 0 || ne < 2) { ebuf[ne++] = (char)('0' + (ae % 10)); ae /= 10; }
        int body_len = 1 + ((frac_len > 0 || alt) ? 1 + frac_len : 0) + 2 + ne;
        int total = body_len + (sign ? 1 : 0);
        int pad = width > total ? width - total : 0;
        if (!left && !zero) im_fmt_pad(o, ' ', pad);
        if (sign) im_fmt_putc(o, (unsigned char)sign);
        if (!left && zero) im_fmt_pad(o, '0', pad);
        im_fmt_putc(o, (unsigned char)IM_GET_DIGIT(e10));
        if (frac_len > 0 || alt) {
            im_fmt_putc(o, '.');
            for (int k = 1; k <= frac_len; k++) im_fmt_putc(o, (unsigned char)IM_GET_DIGIT(e10 - k));
        }
        im_fmt_putc(o, (unsigned char)(upper ? 'E' : 'e'));
        im_fmt_putc(o, (unsigned char)(e10 < 0 ? '-' : '+'));
        for (int k = ne - 1; k >= 0; k--) im_fmt_putc(o, (unsigned char)ebuf[k]);
        if (left) im_fmt_pad(o, ' ', pad);
    } else {
        int int_digits = (e10 < 0) ? 1 : (e10 + 1);
        int frac_len = prec;
        if (strip_trailing) {
            while (frac_len > 0 && IM_GET_DIGIT(-frac_len) == '0') frac_len--;
        }
        int body_len = int_digits + ((frac_len > 0 || alt) ? 1 + frac_len : 0);
        int total = body_len + (sign ? 1 : 0);
        int pad = width > total ? width - total : 0;
        if (!left && !zero) im_fmt_pad(o, ' ', pad);
        if (sign) im_fmt_putc(o, (unsigned char)sign);
        if (!left && zero) im_fmt_pad(o, '0', pad);
        for (int p = int_digits - 1; p >= 0; p--) im_fmt_putc(o, (unsigned char)IM_GET_DIGIT(p));
        if (frac_len > 0 || alt) {
            im_fmt_putc(o, '.');
            for (int f = 1; f <= frac_len; f++) im_fmt_putc(o, (unsigned char)IM_GET_DIGIT(-f));
        }
        if (left) im_fmt_pad(o, ' ', pad);
    }
    #undef IM_GET_DIGIT
    (void)im_fmt_u9;
}

static int im_vformat(im_fmt_out *o, const void *fmt, im_char_at_fn at, va_list ap) {
    size_t i = 0;
    for (;;) {
        uint32_t c = at(fmt, i++);
        if (c == 0) break;
        if (c != '%') {
            im_fmt_putc(o, c);
            continue;
        }
        bool left = false, plus = false, space = false, zero = false, alt = false;
        for (;;) {
            uint32_t f = at(fmt, i);
            if (f == '-') { left = true; i++; }
            else if (f == '+') { plus = true; i++; }
            else if (f == ' ') { space = true; i++; }
            else if (f == '0') { zero = true; i++; }
            else if (f == '#') { alt = true; i++; }
            else break;
        }
        int width = 0;
        if (at(fmt, i) == '*') {
            width = va_arg(ap, int);
            if (width < 0) { left = true; width = -width; }
            i++;
        } else {
            while (at(fmt, i) >= '0' && at(fmt, i) <= '9') {
                width = width * 10 + (int)(at(fmt, i) - '0');
                i++;
            }
        }
        int prec = -1;
        if (at(fmt, i) == '.') {
            i++;
            prec = 0;
            if (at(fmt, i) == '*') {
                prec = va_arg(ap, int);
                i++;
            } else {
                while (at(fmt, i) >= '0' && at(fmt, i) <= '9') {
                    prec = prec * 10 + (int)(at(fmt, i) - '0');
                    i++;
                }
            }
        }
        int len_mod = 0; /* 1=l, 2=ll, 3=z, 4=L */
        if (at(fmt, i) == 'l') {
            i++;
            if (at(fmt, i) == 'l') { len_mod = 2; i++; }
            else len_mod = 1;
        } else if (at(fmt, i) == 'z') {
            len_mod = 3; i++;
        } else if (at(fmt, i) == 'L') {
            len_mod = 4; i++;
        } else if (at(fmt, i) == 'h') {
            i++;
            if (at(fmt, i) == 'h') i++;
        }
        uint32_t spec = at(fmt, i++);
        if (spec == 0) break;
        switch (spec) {
            case '%':
                im_fmt_putc(o, '%');
                break;
            case 'c': {
                int ch = va_arg(ap, int);
                if (len_mod == 1) {
                    uint32_t cp = (uint32_t)(wchar_t)ch;
                    size_t out_len = o->wbuf ? 1u : im_utf8_len(cp);
                    int pad = width > (int)out_len ? width - (int)out_len : 0;
                    if (!left) im_fmt_pad(o, ' ', pad);
                    im_fmt_put_wide(o, cp);
                    if (left) im_fmt_pad(o, ' ', pad);
                } else {
                    int pad = width > 1 ? width - 1 : 0;
                    if (!left) im_fmt_pad(o, ' ', pad);
                    im_fmt_putc(o, (unsigned char)ch);
                    if (left) im_fmt_pad(o, ' ', pad);
                }
                break;
            }
            case 's': {
                if (len_mod == 1) {
                    const wchar_t *ws = va_arg(ap, const wchar_t *);
                    if (!ws) ws = L"(null)";
                    if (o->wbuf) {
                        size_t slen = (prec >= 0) ? IM_LIBC_SYM(wcsnlen)(ws, (size_t)prec) : IM_LIBC_SYM(wcslen)(ws);
                        int pad = width > (int)slen ? width - (int)slen : 0;
                        if (!left) im_fmt_pad(o, ' ', pad);
                        for (size_t k = 0; k < slen; k++) im_fmt_putc(o, (uint32_t)ws[k]);
                        if (left) im_fmt_pad(o, ' ', pad);
                    } else {
                        /* Narrow %ls: precision bounds output bytes, never reading past a satisfied budget. */
                        size_t pos = 0;
                        size_t end_pos = 0;
                        size_t out_len = 0;
                        while (prec < 0 || out_len < (size_t)prec) {
                            if (ws[pos] == (wchar_t)0) break;
                            size_t next_pos = pos;
                            uint32_t u = (uint32_t)ws[next_pos++];
                            uint32_t cp = u;
                            if (sizeof(wchar_t) == 2u && u >= 0xD800u && u <= 0xDBFFu) {
                                /* Surrogates need at least 3 UTF-8 bytes; avoid peeking ws[next_pos] if budget is already smaller. */
                                if (prec >= 0 && out_len + 3u > (size_t)prec) break;
                                uint32_t lo = (uint32_t)ws[next_pos];
                                if (lo >= 0xDC00u && lo <= 0xDFFFu) {
                                    next_pos++;
                                    cp = 0x10000u + ((u - 0xD800u) << 10) + (lo - 0xDC00u);
                                }
                            }
                            size_t nb = im_utf8_len(cp);
                            if (prec >= 0 && out_len + nb > (size_t)prec) break;
                            out_len += nb;
                            pos = next_pos;
                            end_pos = pos;
                        }
                        int pad = width > (int)out_len ? width - (int)out_len : 0;
                        if (!left) im_fmt_pad(o, ' ', pad);
                        size_t cur = 0;
                        while (cur < end_pos) {
                            uint32_t cp = im_next_wide_cp(ws, &cur);
                            im_fmt_put_wide(o, cp);
                        }
                        if (left) im_fmt_pad(o, ' ', pad);
                    }
                } else {
                    const char *s = va_arg(ap, const char *);
                    if (!s) s = "(null)";
                    size_t slen = (prec >= 0) ? IM_LIBC_SYM(strnlen)(s, (size_t)prec) : IM_LIBC_SYM(strlen)(s);
                    int pad = width > (int)slen ? width - (int)slen : 0;
                    if (!left) im_fmt_pad(o, ' ', pad);
                    im_fmt_puts(o, s, slen);
                    if (left) im_fmt_pad(o, ' ', pad);
                }
                break;
            }
            case 'd':
            case 'i': {
                int64_t v = (len_mod == 2) ? (int64_t)va_arg(ap, long long)
                          : (len_mod == 1) ? (int64_t)va_arg(ap, long)
                          : (len_mod == 3) ? (int64_t)va_arg(ap, ptrdiff_t)
                          : (int64_t)va_arg(ap, int);
                bool neg = v < 0;
                uint64_t mag = neg ? (0ULL - (uint64_t)v) : (uint64_t)v;
                im_fmt_uint(o, mag, 10, false, neg, plus, space, left, zero, width, prec);
                break;
            }
            case 'u':
            case 'x':
            case 'X':
            case 'o': {
                uint64_t v = (len_mod == 2) ? (uint64_t)va_arg(ap, unsigned long long)
                           : (len_mod == 1) ? (uint64_t)va_arg(ap, unsigned long)
                           : (len_mod == 3) ? (uint64_t)va_arg(ap, size_t)
                           : (uint64_t)va_arg(ap, unsigned int);
                int base = (spec == 'o') ? 8 : (spec == 'u' ? 10 : 16);
                im_fmt_uint(o, v, base, spec == 'X', false, false, false, left, zero, width, prec);
                break;
            }
            case 'p': {
                uintptr_t p = (uintptr_t)va_arg(ap, void *);
                im_fmt_puts(o, "0x", 2);
                im_fmt_uint(o, (uint64_t)p, 16, false, false, false, false, false, false, 0, -1);
                break;
            }
            case 'f':
            case 'F':
            case 'e':
            case 'E':
            case 'g':
            case 'G': {
                long double v = (len_mod == 4) ? va_arg(ap, long double) : (long double)va_arg(ap, double);
                im_fmt_float(o, v, (char)spec, plus, space, left, zero, alt, width, prec);
                break;
            }
            default:
                im_fmt_putc(o, '%');
                im_fmt_putc(o, spec);
                break;
        }
    }
    if (o->cap > 0) {
        size_t term = o->len < o->cap ? o->len : o->cap - 1u;
        if (o->cbuf) o->cbuf[term] = '\0';
        if (o->wbuf) o->wbuf[term] = (wchar_t)0;
    }
    return (int)o->len;
}

int IM_LIBC_SYM(vsnprintf)(char *buf, size_t size, const char *fmt, va_list ap) {
    im_fmt_out o = {buf, NULL, size, 0};
    return im_vformat(&o, fmt, im_char_at_c, ap);
}

int IM_LIBC_SYM(snprintf)(char *buf, size_t size, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = IM_LIBC_SYM(vsnprintf)(buf, size, fmt, ap);
    va_end(ap);
    return n;
}

int IM_LIBC_SYM(vswprintf)(wchar_t *buf, size_t size, const wchar_t *fmt, va_list ap) {
    im_fmt_out o = {NULL, buf, size, 0};
    int n = im_vformat(&o, fmt, im_char_at_w, ap);
    /* C standard vswprintf returns -1 if output was truncated. */
    if (size == 0 || (size_t)n >= size) return -1;
    return n;
}

int IM_LIBC_SYM(swprintf)(wchar_t *buf, size_t size, const wchar_t *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = IM_LIBC_SYM(vswprintf)(buf, size, fmt, ap);
    va_end(ap);
    return n;
}
