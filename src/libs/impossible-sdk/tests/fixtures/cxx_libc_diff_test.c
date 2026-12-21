/* Target-width differential tests for parts/cxx/libc/{string,math,runtime}.c
   Compiled as a Windows x86_64 binary with -DIM_LIBC_PREFIX=im_test_ alongside UCRT/libm. */
#include "im_libc.h"
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

void *im_alloc(size_t bytes) { return calloc(1, bytes); }
void im_free(void *p) { free(p); }

static uint64_t g_rng = 0xD1B54A32D192ED03ULL;
static uint64_t next_u64(void) {
    uint64_t x = g_rng;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    g_rng = x;
    return x * 0x2545F4914F6CDD1DULL;
}

static int sgn(int x) { return (x > 0) - (x < 0); }

static uint64_t d2u(double x) { uint64_t u; memcpy(&u, &x, 8); return u; }
static double u2d(uint64_t u) { double x; memcpy(&x, &u, 8); return x; }
static uint32_t f2u(float x) { uint32_t u; memcpy(&u, &x, 4); return u; }
static float u2f(uint32_t u) { float x; memcpy(&x, &u, 4); return x; }

static uint64_t ulp_dist_d(double a, double b) {
    uint64_t ua = d2u(a), ub = d2u(b);
    int64_t ia = (ua & (1ULL << 63)) ? -(int64_t)(ua & ~(1ULL << 63)) : (int64_t)ua;
    int64_t ib = (ub & (1ULL << 63)) ? -(int64_t)(ub & ~(1ULL << 63)) : (int64_t)ub;
    return (uint64_t)(ia > ib ? ia - ib : ib - ia);
}

static uint32_t ulp_dist_f(float a, float b) {
    uint32_t ua = f2u(a), ub = f2u(b);
    int32_t ia = (ua & (1U << 31)) ? -(int32_t)(ua & ~(1U << 31)) : (int32_t)ua;
    int32_t ib = (ub & (1U << 31)) ? -(int32_t)(ub & ~(1U << 31)) : (int32_t)ub;
    return (uint32_t)(ia > ib ? ia - ib : ib - ia);
}

static void check_same_d(const char *name, double got, double ref, uint64_t max_ulp) {
    if (isnan(ref)) {
        if (!isnan(got)) { fprintf(stderr, "FAIL %s: expected NaN, got %g\n", name, got); exit(1); }
        return;
    }
    if (isinf(ref)) {
        if (!isinf(got) || (signbit(got) != signbit(ref))) {
            fprintf(stderr, "FAIL %s: expected %g, got %g\n", name, ref, got);
            exit(1);
        }
        return;
    }
    if (ref == 0.0) {
        if (got != 0.0 || (max_ulp == 0 && signbit(got) != signbit(ref))) {
            fprintf(stderr, "FAIL %s: zero mismatch ref=%g got=%g\n", name, ref, got);
            exit(1);
        }
        return;
    }
    if (ulp_dist_d(got, ref) > max_ulp) {
        fprintf(stderr, "FAIL %s: ref=%.17g (0x%016llx) got=%.17g (0x%016llx) ulp=%llu\n",
                name, ref, (unsigned long long)d2u(ref), got, (unsigned long long)d2u(got),
                (unsigned long long)ulp_dist_d(got, ref));
        exit(1);
    }
}

static void check_same_f(const char *name, float got, float ref, uint32_t max_ulp) {
    if (isnan(ref)) {
        if (!isnan(got)) { fprintf(stderr, "FAIL %s: expected NaN, got %g\n", name, got); exit(1); }
        return;
    }
    if (isinf(ref)) {
        if (!isinf(got) || (signbit(got) != signbit(ref))) {
            fprintf(stderr, "FAIL %s: expected %g, got %g\n", name, ref, got);
            exit(1);
        }
        return;
    }
    if (ref == 0.0f) {
        if (got != 0.0f || (max_ulp == 0 && signbit(got) != signbit(ref))) {
            fprintf(stderr, "FAIL %s: zero mismatch ref=%g got=%g\n", name, ref, got);
            exit(1);
        }
        return;
    }
    if (ulp_dist_f(got, ref) > max_ulp) {
        fprintf(stderr, "FAIL %s: ref=%.9g (0x%08x) got=%.9g (0x%08x) ulp=%u\n",
                name, ref, f2u(ref), got, f2u(got), ulp_dist_f(got, ref));
        exit(1);
    }
}

static void test_strings(void) {
    char a[80], b[80], d1[80], d2[80];
    wchar_t wa[80], wb[80], wd1[80], wd2[80];
    for (int i = 0; i < 10000; i++) {
        size_t la = (size_t)(next_u64() % 64u);
        size_t lb = (size_t)(next_u64() % 64u);
        for (size_t k = 0; k < la; k++) a[k] = (char)((next_u64() % 255u) + 1u);
        a[la] = '\0';
        for (size_t k = 0; k < lb; k++) b[k] = (char)((next_u64() % 255u) + 1u);
        b[lb] = '\0';
        if ((i & 3) == 0 && la > 0) { memcpy(b, a, la + 1u); lb = la; }
        size_t n = (size_t)(next_u64() % 72u);
        int ch = (int)(next_u64() % 256u);

        if (im_test_strlen(a) != strlen(a)) { fprintf(stderr, "FAIL strlen\n"); exit(1); }
        if (im_test_strnlen(a, n) != strnlen(a, n)) { fprintf(stderr, "FAIL strnlen\n"); exit(1); }
        if (sgn(im_test_strcmp(a, b)) != sgn(strcmp(a, b))) { fprintf(stderr, "FAIL strcmp\n"); exit(1); }
        if (sgn(im_test_strncmp(a, b, n)) != sgn(strncmp(a, b, n))) { fprintf(stderr, "FAIL strncmp\n"); exit(1); }
        if (im_test_memchr(a, ch, la + 1u) != memchr(a, ch, la + 1u)) { fprintf(stderr, "FAIL memchr\n"); exit(1); }
        if (im_test_strchr(a, ch) != strchr(a, ch)) { fprintf(stderr, "FAIL strchr\n"); exit(1); }
        if (im_test_strrchr(a, ch) != strrchr(a, ch)) { fprintf(stderr, "FAIL strrchr\n"); exit(1); }

        memset(d1, 0xCC, sizeof(d1));
        memset(d2, 0xCC, sizeof(d2));
        im_test_strcpy(d1, a);
        strcpy(d2, a);
        if (memcmp(d1, d2, sizeof(d1)) != 0) { fprintf(stderr, "FAIL strcpy\n"); exit(1); }

        memset(d1, 0xCC, sizeof(d1));
        memset(d2, 0xCC, sizeof(d2));
        im_test_strncpy(d1, a, n);
        strncpy(d2, a, n);
        if (memcmp(d1, d2, sizeof(d1)) != 0) { fprintf(stderr, "FAIL strncpy\n"); exit(1); }

        /* Wide strings (16-bit wchar_t on Windows). */
        for (size_t k = 0; k < la; k++) wa[k] = (wchar_t)((next_u64() % 65535u) + 1u);
        wa[la] = 0;
        for (size_t k = 0; k < lb; k++) wb[k] = (wchar_t)((next_u64() % 65535u) + 1u);
        wb[lb] = 0;
        if ((i & 3) == 0 && la > 0) { memcpy(wb, wa, (la + 1u) * sizeof(wchar_t)); lb = la; }
        wchar_t wch = (wchar_t)(next_u64() % 65536u);

        if (im_test_wcslen(wa) != wcslen(wa)) { fprintf(stderr, "FAIL wcslen\n"); exit(1); }
        if (im_test_wcsnlen(wa, n) != wcsnlen(wa, n)) { fprintf(stderr, "FAIL wcsnlen\n"); exit(1); }
        if (sgn(im_test_wcscmp(wa, wb)) != sgn(wcscmp(wa, wb))) { fprintf(stderr, "FAIL wcscmp\n"); exit(1); }
        if (sgn(im_test_wcsncmp(wa, wb, n)) != sgn(wcsncmp(wa, wb, n))) { fprintf(stderr, "FAIL wcsncmp\n"); exit(1); }
        if (im_test_wmemchr(wa, wch, la + 1u) != wmemchr(wa, wch, la + 1u)) { fprintf(stderr, "FAIL wmemchr\n"); exit(1); }
        if (sgn(im_test_wmemcmp(wa, wb, (la < lb ? la : lb) + 1u)) != sgn(wmemcmp(wa, wb, (la < lb ? la : lb) + 1u))) {
            fprintf(stderr, "FAIL wmemcmp\n"); exit(1);
        }
        memset(wd1, 0xAA, sizeof(wd1));
        memset(wd2, 0xAA, sizeof(wd2));
        im_test_wmemcpy(wd1, wa, la + 1u);
        wmemcpy(wd2, wa, la + 1u);
        if (memcmp(wd1, wd2, sizeof(wd1)) != 0) { fprintf(stderr, "FAIL wmemcpy\n"); exit(1); }
        im_test_wmemmove(wd1 + 3, wd1, 20);
        wmemmove(wd2 + 3, wd2, 20);
        im_test_wmemmove(wd1, wd1 + 2, 20);
        wmemmove(wd2, wd2 + 2, 20);
        if (memcmp(wd1, wd2, sizeof(wd1)) != 0) { fprintf(stderr, "FAIL wmemmove\n"); exit(1); }
        im_test_wmemset(wd1, wch, 16);
        wmemset(wd2, wch, 16);
        if (memcmp(wd1, wd2, sizeof(wd1)) != 0) { fprintf(stderr, "FAIL wmemset\n"); exit(1); }

        memset(wd1, 0xBB, sizeof(wd1));
        memset(wd2, 0xBB, sizeof(wd2));
        im_test_wcscpy(wd1, wa);
        wcscpy(wd2, wa);
        if (memcmp(wd1, wd2, sizeof(wd1)) != 0) { fprintf(stderr, "FAIL wcscpy\n"); exit(1); }

        memset(wd1, 0xBB, sizeof(wd1));
        memset(wd2, 0xBB, sizeof(wd2));
        im_test_wcsncpy(wd1, wa, n);
        wcsncpy(wd2, wa, n);
        if (memcmp(wd1, wd2, sizeof(wd1)) != 0) { fprintf(stderr, "FAIL wcsncpy\n"); exit(1); }
    }
    if (*im_test___sys_nerr() != 43) { fprintf(stderr, "FAIL __sys_nerr\n"); exit(1); }
    char ebuf[64];
    if (im_test_strerror_s(ebuf, sizeof(ebuf), IM_ERANGE) != 0 || ebuf[0] == '\0') {
        fprintf(stderr, "FAIL strerror_s ERANGE\n"); exit(1);
    }
    if (im_test_strerror_s(ebuf, sizeof(ebuf), 9) != 0 || strcmp(ebuf, "Bad file descriptor") != 0) {
        fprintf(stderr, "FAIL strerror_s EBADF: %s\n", ebuf); exit(1);
    }
    if (im_test_strerror_s(ebuf, 0, IM_ERANGE) != IM_EINVAL) {
        fprintf(stderr, "FAIL strerror_s zero len\n"); exit(1);
    }
}

static void test_math_exact(void) {
    static const double specials_d[] = {
        0.0, -0.0, 1.0, -1.0, 0.5, -0.5, 1.5, -1.5, 2.2250738585072014e-308,
        5e-324, -5e-324, 1.7976931348623157e+308, -1.7976931348623157e+308,
        4503599627370495.5, -4503599627370495.5, 4503599627370496.0,
        __builtin_inf(), -__builtin_inf(), __builtin_nan("")
    };
    for (size_t i = 0; i < sizeof(specials_d) / sizeof(specials_d[0]); i++) {
        double x = specials_d[i];
        check_same_d("fabs", im_test_fabs(x), fabs(x), 0);
        check_same_d("copysign+", im_test_copysign(x, 1.0), copysign(x, 1.0), 0);
        check_same_d("copysign-", im_test_copysign(x, -1.0), copysign(x, -1.0), 0);
        check_same_d("floor", im_test_floor(x), floor(x), 0);
        check_same_d("ceil", im_test_ceil(x), ceil(x), 0);
        check_same_d("trunc", im_test_trunc(x), trunc(x), 0);
        check_same_d("logb", im_test_logb(x), logb(x), 0);
        int e1 = -999, e2 = -999;
        double f1 = im_test_frexp(x, &e1), f2 = frexp(x, &e2);
        check_same_d("frexp", f1, f2, 0);
        if (isfinite(x) && e1 != e2) { fprintf(stderr, "FAIL frexp exp %d vs %d\n", e1, e2); exit(1); }
        int shifts[] = {-2100, -1075, -53, -1, 0, 1, 53, 1024, 2100};
        for (size_t s = 0; s < sizeof(shifts) / sizeof(shifts[0]); s++) {
            check_same_d("scalbn", im_test_scalbn(x, shifts[s]), scalbn(x, shifts[s]), 0);
        }
    }

    for (int i = 0; i < 10000; i++) {
        double x = u2d(next_u64());
        double y = u2d(next_u64());
        int n = (int)(next_u64() % 4001u) - 2000;
        check_same_d("fabs", im_test_fabs(x), fabs(x), 0);
        check_same_d("copysign", im_test_copysign(x, y), copysign(x, y), 0);
        check_same_d("floor", im_test_floor(x), floor(x), 0);
        check_same_d("ceil", im_test_ceil(x), ceil(x), 0);
        check_same_d("trunc", im_test_trunc(x), trunc(x), 0);
        check_same_d("logb", im_test_logb(x), logb(x), 0);
        check_same_d("scalbn", im_test_scalbn(x, n), scalbn(x, n), 0);
        check_same_d("ldexp", im_test_ldexp(x, n), ldexp(x, n), 0);
        int e1 = 0, e2 = 0;
        check_same_d("frexp", im_test_frexp(x, &e1), frexp(x, &e2), 0);
        if (isfinite(x) && e1 != e2) { fprintf(stderr, "FAIL frexp rand exp\n"); exit(1); }

        float fx = u2f((uint32_t)next_u64());
        float fy = u2f((uint32_t)next_u64());
        int fn = (int)(next_u64() % 601u) - 300;
        check_same_f("fabsf", im_test_fabsf(fx), fabsf(fx), 0);
        check_same_f("copysignf", im_test_copysignf(fx, fy), copysignf(fx, fy), 0);
        check_same_f("floorf", im_test_floorf(fx), floorf(fx), 0);
        check_same_f("ceilf", im_test_ceilf(fx), ceilf(fx), 0);
        check_same_f("truncf", im_test_truncf(fx), truncf(fx), 0);
        check_same_f("logbf", im_test_logbf(fx), logbf(fx), 0);
        check_same_f("scalbnf", im_test_scalbnf(fx, fn), scalbnf(fx, fn), 0);
        check_same_f("ldexpf", im_test_ldexpf(fx, fn), ldexpf(fx, fn), 0);
        int fe1 = 0, fe2 = 0;
        check_same_f("frexpf", im_test_frexpf(fx, &fe1), frexpf(fx, &fe2), 0);
        if (isfinite(fx) && fe1 != fe2) { fprintf(stderr, "FAIL frexpf rand exp\n"); exit(1); }
    }
}

static void check_int_case(const char *s, int base) {
    char *e1 = NULL, *e2 = NULL;
    *im_test__errno() = 0; errno = 0;
    long r1 = im_test_strtol(s, &e1, base);
    long r2 = strtol(s, &e2, base);
    if (r1 != r2 || (e1 - s) != (e2 - s) || (*im_test__errno() == IM_ERANGE) != (errno == ERANGE)) {
        fprintf(stderr, "FAIL strtol(%s, %d): got=%ld off=%td err=%d vs ref=%ld off=%td err=%d\n",
                s, base, r1, e1 - s, *im_test__errno(), r2, e2 - s, errno);
        exit(1);
    }
    *im_test__errno() = 0; errno = 0;
    unsigned long u1 = im_test_strtoul(s, &e1, base);
    unsigned long u2 = strtoul(s, &e2, base);
    if (u1 != u2 || (e1 - s) != (e2 - s) || (*im_test__errno() == IM_ERANGE) != (errno == ERANGE)) {
        fprintf(stderr, "FAIL strtoul(%s, %d): got=%lu off=%td err=%d vs ref=%lu off=%td err=%d\n",
                s, base, u1, e1 - s, *im_test__errno(), u2, e2 - s, errno);
        exit(1);
    }
    *im_test__errno() = 0; errno = 0;
    long long ll1 = im_test_strtoll(s, &e1, base);
    long long ll2 = strtoll(s, &e2, base);
    if (ll1 != ll2 || (e1 - s) != (e2 - s) || (*im_test__errno() == IM_ERANGE) != (errno == ERANGE)) {
        fprintf(stderr, "FAIL strtoll(%s, %d)\n", s, base);
        exit(1);
    }
    *im_test__errno() = 0; errno = 0;
    unsigned long long ull1 = im_test_strtoull(s, &e1, base);
    unsigned long long ull2 = strtoull(s, &e2, base);
    if (ull1 != ull2 || (e1 - s) != (e2 - s) || (*im_test__errno() == IM_ERANGE) != (errno == ERANGE)) {
        fprintf(stderr, "FAIL strtoull(%s, %d)\n", s, base);
        exit(1);
    }
    /* Wide mirror. */
    wchar_t ws[128];
    size_t sl = strlen(s);
    for (size_t k = 0; k <= sl; k++) ws[k] = (wchar_t)(unsigned char)s[k];
    wchar_t *we1 = NULL, *we2 = NULL;
    *im_test__errno() = 0; errno = 0;
    long wr1 = im_test_wcstol(ws, &we1, base);
    long wr2 = wcstol(ws, &we2, base);
    if (wr1 != wr2 || (we1 - ws) != (we2 - ws) || (*im_test__errno() == IM_ERANGE) != (errno == ERANGE)) {
        fprintf(stderr, "FAIL wcstol(%s, %d)\n", s, base);
        exit(1);
    }
    *im_test__errno() = 0; errno = 0;
    unsigned long wu1 = im_test_wcstoul(ws, &we1, base);
    unsigned long wu2 = wcstoul(ws, &we2, base);
    if (wu1 != wu2 || (we1 - ws) != (we2 - ws) || (*im_test__errno() == IM_ERANGE) != (errno == ERANGE)) {
        fprintf(stderr, "FAIL wcstoul(%s, %d)\n", s, base);
        exit(1);
    }
    *im_test__errno() = 0; errno = 0;
    long long wll1 = im_test_wcstoll(ws, &we1, base);
    long long wll2 = wcstoll(ws, &we2, base);
    if (wll1 != wll2 || (we1 - ws) != (we2 - ws) || (*im_test__errno() == IM_ERANGE) != (errno == ERANGE)) {
        fprintf(stderr, "FAIL wcstoll(%s, %d)\n", s, base);
        exit(1);
    }
    *im_test__errno() = 0; errno = 0;
    unsigned long long wull1 = im_test_wcstoull(ws, &we1, base);
    unsigned long long wull2 = wcstoull(ws, &we2, base);
    if (wull1 != wull2 || (we1 - ws) != (we2 - ws) || (*im_test__errno() == IM_ERANGE) != (errno == ERANGE)) {
        fprintf(stderr, "FAIL wcstoull(%s, %d)\n", s, base);
        exit(1);
    }
}

static void check_same_ld(const char *name, const char *s, long double got, long double ref) {
    if (isnan(ref)) {
        if (!isnan(got)) { fprintf(stderr, "FAIL %s nan(%s)\n", name, s); exit(1); }
        return;
    }
    if (isinf(ref)) {
        if (!isinf(got) || (signbit(got) != signbit(ref))) {
            fprintf(stderr, "FAIL %s inf(%s)\n", name, s);
            exit(1);
        }
        return;
    }
    if (got == ref) return;
    long double up = nextafterl(ref, __builtin_infl());
    long double dn = nextafterl(ref, -__builtin_infl());
    if (got != up && got != dn) {
        fprintf(stderr, "FAIL %s(%s): >1 ULP got=%.21Lg ref=%.21Lg\n", name, s, got, ref);
        exit(1);
    }
}

static void check_float_case(const char *s) {
    char *e1 = NULL, *e2 = NULL;
    *im_test__errno() = 0; errno = 0;
    double d1 = im_test_strtod(s, &e1);
    double d2 = strtod(s, &e2);
    if ((e1 - s) != (e2 - s)) {
        fprintf(stderr, "FAIL strtod endptr(%s): got=%td ref=%td\n", s, e1 - s, e2 - s);
        exit(1);
    }
    check_same_d("strtod", d1, d2, 1);
    if (fpclassify(d2) == FP_SUBNORMAL) {
        if (*im_test__errno() != IM_ERANGE) {
            fprintf(stderr, "FAIL strtod subnormal ERANGE(%s): got=%d\n", s, *im_test__errno());
            exit(1);
        }
    } else if ((*im_test__errno() == IM_ERANGE) != (errno == ERANGE)) {
        fprintf(stderr, "FAIL strtod ERANGE(%s): got=%d ref=%d\n", s, *im_test__errno(), errno);
        exit(1);
    }

    *im_test__errno() = 0; errno = 0;
    float f1 = im_test_strtof(s, &e1);
    float f2 = strtof(s, &e2);
    if ((e1 - s) != (e2 - s)) {
        fprintf(stderr, "FAIL strtof endptr(%s): got=%td ref=%td\n", s, e1 - s, e2 - s);
        exit(1);
    }
    check_same_f("strtof", f1, f2, 1);
    if (fpclassify(f2) == FP_SUBNORMAL) {
        if (*im_test__errno() != IM_ERANGE) {
            fprintf(stderr, "FAIL strtof subnormal ERANGE(%s): got=%d\n", s, *im_test__errno());
            exit(1);
        }
    } else if ((*im_test__errno() == IM_ERANGE) != (errno == ERANGE)) {
        fprintf(stderr, "FAIL strtof ERANGE(%s): got=%d ref=%d\n", s, *im_test__errno(), errno);
        exit(1);
    }

    *im_test__errno() = 0; errno = 0;
    long double ld1 = im_test_strtold(s, &e1);
    long double ld2 = strtold(s, &e2);
    if ((e1 - s) != (e2 - s)) {
        fprintf(stderr, "FAIL strtold endptr(%s): got=%td ref=%td\n", s, e1 - s, e2 - s);
        exit(1);
    }
    check_same_ld("strtold", s, ld1, ld2);
    if (fpclassify(ld2) == FP_SUBNORMAL) {
        if (*im_test__errno() != IM_ERANGE) {
            fprintf(stderr, "FAIL strtold subnormal ERANGE(%s): got=%d\n", s, *im_test__errno());
            exit(1);
        }
    } else if ((*im_test__errno() == IM_ERANGE) != (errno == ERANGE)) {
        fprintf(stderr, "FAIL strtold ERANGE(%s): got=%d ref=%d\n", s, *im_test__errno(), errno);
        exit(1);
    }

    wchar_t ws[128];
    size_t sl = strlen(s);
    for (size_t k = 0; k <= sl; k++) ws[k] = (wchar_t)(unsigned char)s[k];
    wchar_t *we1 = NULL, *we2 = NULL;
    *im_test__errno() = 0; errno = 0;
    double wd1 = im_test_wcstod(ws, &we1);
    double wd2 = wcstod(ws, &we2);
    if ((we1 - ws) != (we2 - ws)) { fprintf(stderr, "FAIL wcstod endptr(%s)\n", s); exit(1); }
    check_same_d("wcstod", wd1, wd2, 1);
    if (fpclassify(wd2) == FP_SUBNORMAL) {
        if (*im_test__errno() != IM_ERANGE) { fprintf(stderr, "FAIL wcstod subnormal ERANGE(%s)\n", s); exit(1); }
    } else if ((*im_test__errno() == IM_ERANGE) != (errno == ERANGE)) {
        fprintf(stderr, "FAIL wcstod ERANGE(%s)\n", s);
        exit(1);
    }

    *im_test__errno() = 0; errno = 0;
    float wf1 = im_test_wcstof(ws, &we1);
    float wf2 = wcstof(ws, &we2);
    if ((we1 - ws) != (we2 - ws)) { fprintf(stderr, "FAIL wcstof endptr(%s)\n", s); exit(1); }
    check_same_f("wcstof", wf1, wf2, 1);
    if (fpclassify(wf2) == FP_SUBNORMAL) {
        if (*im_test__errno() != IM_ERANGE) { fprintf(stderr, "FAIL wcstof subnormal ERANGE(%s)\n", s); exit(1); }
    } else if ((*im_test__errno() == IM_ERANGE) != (errno == ERANGE)) {
        fprintf(stderr, "FAIL wcstof ERANGE(%s)\n", s);
        exit(1);
    }

    *im_test__errno() = 0; errno = 0;
    long double wld1 = im_test_wcstold(ws, &we1);
    long double wld2 = wcstold(ws, &we2);
    if ((we1 - ws) != (we2 - ws)) { fprintf(stderr, "FAIL wcstold endptr(%s)\n", s); exit(1); }
    check_same_ld("wcstold", s, wld1, wld2);
    if (fpclassify(wld2) == FP_SUBNORMAL) {
        if (*im_test__errno() != IM_ERANGE) { fprintf(stderr, "FAIL wcstold subnormal ERANGE(%s)\n", s); exit(1); }
    } else if ((*im_test__errno() == IM_ERANGE) != (errno == ERANGE)) {
        fprintf(stderr, "FAIL wcstold ERANGE(%s)\n", s);
        exit(1);
    }
}

static void test_conversions_and_format(void) {
    static const char *int_cases[] = {
        "", "   ", "+", "-", "0", "-0", "12px", "  -42abc", "0x1aG", "0777",
        "2147483647", "2147483648", "-2147483648", "-2147483649",
        "4294967295", "4294967296",
        "9223372036854775807", "9223372036854775808",
        "-9223372036854775808", "-9223372036854775809",
        "18446744073709551615", "18446744073709551616",
        "zzzzzz", "-1"
    };
    /* Standard C99 backtracking on "0x" (parse '0', leave 'x' unconsumed). */
    {
        char *ep = NULL;
        *im_test__errno() = 0;
        long v = im_test_strtol("0x", &ep, 0);
        if (v != 0 || (ep - "0x") != 1 || *im_test__errno() != 0) {
            fprintf(stderr, "FAIL strtol(\"0x\", 0) C99 backtrack\n");
            exit(1);
        }
    }
    static const int bases[] = {0, 2, 8, 10, 16, 36};
    for (size_t i = 0; i < sizeof(int_cases) / sizeof(int_cases[0]); i++) {
        for (size_t b = 0; b < sizeof(bases) / sizeof(bases[0]); b++) {
            check_int_case(int_cases[i], bases[b]);
        }
    }
    char buf[64];
    for (int i = 0; i < 5000; i++) {
        int64_t v = (int64_t)next_u64();
        snprintf(buf, sizeof(buf), " %lldtail", (long long)v);
        check_int_case(buf, 10);
        snprintf(buf, sizeof(buf), "0x%llx!", (unsigned long long)v);
        check_int_case(buf, 0);
    }

    static const char *flt_cases[] = {
        "", "  ", "abc", "0", "-0.0", "0.00125", "-0.0000125", "1.5", "-123.456",
        "1.0000000000000000099", "1.23456789123456789123456e-4782",
        "123456789012345678901234e-4961",
        "12px", "1.5e+", "1.5e-2z",
        "2.315447528158723e+266",
        "1e308", "1e500", "1e5000", "-1e5000", "1e-500", "-1e-500", "1e-320",
        "inf", "-INF", "+Infinity", "nan", "-NaN(abc)", "0x1.8p+4", "-0x1.fp-3"
    };
    for (size_t i = 0; i < sizeof(flt_cases) / sizeof(flt_cases[0]); i++) {
        check_float_case(flt_cases[i]);
    }
    /* Regression: direct 53-bit rounding from 128-bit accumulator prevents double rounding. */
    {
        char *e1 = NULL;
        double got_dr = im_test_strtod("2.315447528158723e+266", &e1);
        double want_dr = 0x1.cb93d5e785c79p+884;
        if (d2u(got_dr) != d2u(want_dr)) {
            fprintf(stderr, "FAIL strtod double-rounding: got=0x%016llx want=0x%016llx\n",
                    (unsigned long long)d2u(got_dr), (unsigned long long)d2u(want_dr));
            exit(1);
        }
    }
    for (int i = 0; i < 10000; i++) {
        uint64_t mant = (next_u64() % 900000000000000ULL) + 1ULL;
        int exp = (int)(next_u64() % 636u) - 325;
        const char *sign = (next_u64() & 1u) ? "-" : "";
        snprintf(buf, sizeof(buf), "%s%llu.%03ue%d", sign,
                 (unsigned long long)(mant / 1000ULL), (unsigned)(mant % 1000ULL), exp);
        check_float_case(buf);
    }

    /* Formatting checks: %f (including 1e18 fixed-point, %.0f round-to-nearest-even), %e, %g, %.*s, %ls, %lc. */
    char f1[128], f2[128];
    int n1 = im_test_snprintf(f1, sizeof(f1), "%f", 1.5);
    int n2 = snprintf(f2, sizeof(f2), "%f", 1.5);
    if (n1 != n2 || strcmp(f1, f2) != 0) {
        fprintf(stderr, "FAIL snprintf(%%f, 1.5): %s vs %s\n", f1, f2); exit(1);
    }
    n1 = im_test_snprintf(f1, sizeof(f1), "%f", 1e18);
    if (strcmp(f1, "1000000000000000000.000000") != 0) {
        fprintf(stderr, "FAIL snprintf(%%f, 1e18): %s\n", f1); exit(1);
    }
    n1 = im_test_snprintf(f1, sizeof(f1), "%.0f", 0x1p100);
    if (strcmp(f1, "1267650600228229401496703205376") != 0) {
        fprintf(stderr, "FAIL snprintf(%%.0f, 0x1p100): %s\n", f1); exit(1);
    }
    n1 = im_test_snprintf(f1, sizeof(f1), "%lc", (int)0x0100);
    if (n1 != 2 || (unsigned char)f1[0] != 0xC4u || (unsigned char)f1[1] != 0x80u || f1[2] != '\0') {
        fprintf(stderr, "FAIL snprintf(%%lc, U+0100): n=%d [0]=%02x [1]=%02x\n",
                n1, (unsigned char)f1[0], (unsigned char)f1[1]);
        exit(1);
    }
    n1 = im_test_snprintf(f1, sizeof(f1), "%.0f %.0f %.0f %.0f %.0f", 0.25, 0.5, 0.5000001, 0.75, 2.5);
    if (strcmp(f1, "0 0 1 1 2") != 0) {
        fprintf(stderr, "FAIL snprintf(%%.0f sub-unit): %s\n", f1); exit(1);
    }
    n1 = im_test_snprintf(f1, sizeof(f1), "%.0f %.0f", 2.5, 3.5);
    if (strcmp(f1, "2 4") != 0) {
        fprintf(stderr, "FAIL snprintf(%%.0f, 2.5/3.5): %s\n", f1); exit(1);
    }
    n1 = im_test_snprintf(f1, sizeof(f1), "%e", 1.5);
    if (strcmp(f1, "1.500000e+00") != 0) {
        fprintf(stderr, "FAIL snprintf(%%e, 1.5): %s\n", f1); exit(1);
    }
    n1 = im_test_snprintf(f1, sizeof(f1), "%g %g %.1g %g %g", 1.5, 1e-6, 9.9, 999999.9, 0.00009999999);
    if (strcmp(f1, "1.5 1e-06 1e+01 1e+06 0.0001") != 0) {
        fprintf(stderr, "FAIL snprintf(%%g): %s\n", f1); exit(1);
    }
#if __LDBL_MAX_10_EXP__ >= 4000
    n1 = im_test_snprintf(f1, sizeof(f1), "%.1Le %.1Le", 1e-4000L, 1e4000L);
    if (strcmp(f1, "1.0e-4000 1.0e+4000") != 0) {
        fprintf(stderr, "FAIL snprintf(%%.1Le extended): %s\n", f1); exit(1);
    }
    static char big_got[6400], big_ref[6400];
    int bn1 = im_test_snprintf(big_got, sizeof(big_got), "%.6000Le", 1e-4000L);
    int bn2 = snprintf(big_ref, sizeof(big_ref), "%.6000Le", 1e-4000L);
    if (bn1 != bn2 || strcmp(big_got, big_ref) != 0) {
        fprintf(stderr, "FAIL snprintf(%%.6000Le, 1e-4000L): bn1=%d bn2=%d\n", bn1, bn2); exit(1);
    }
#endif
    /* Non-NUL-terminated 1-element wide array placed immediately before a no-access guard page
       so any overread past the byte budget faults immediately, plus %.0ls at the guard page. */
    {
        size_t page_sz = 4096;
        unsigned char *pages = NULL;
#ifdef _WIN32
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        page_sz = (size_t)si.dwPageSize;
        pages = (unsigned char *)VirtualAlloc(NULL, page_sz * 2u, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        DWORD old_prot = 0;
        if (!pages || !VirtualProtect(pages + page_sz, page_sz, PAGE_NOACCESS, &old_prot)) {
            fprintf(stderr, "FAIL VirtualAlloc/VirtualProtect for guard page\n"); exit(1);
        }
#else
        long ps = sysconf(_SC_PAGESIZE);
        if (ps > 0) page_sz = (size_t)ps;
        pages = (unsigned char *)mmap(NULL, page_sz * 2u, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (pages == MAP_FAILED || mprotect(pages + page_sz, page_sz, PROT_NONE) != 0) {
            fprintf(stderr, "FAIL mmap/mprotect for guard page\n"); exit(1);
        }
#endif
        wchar_t *guard_page = (wchar_t *)(void *)(pages + page_sz);
        wchar_t *raw_w1 = guard_page - 1;
        raw_w1[0] = L'A';
        n1 = im_test_snprintf(f1, sizeof(f1), "%.1ls", raw_w1);
        if (n1 != 1 || strcmp(f1, "A") != 0) {
            fprintf(stderr, "FAIL snprintf(%%.1ls guarded raw_w1): n=%d s=%s\n", n1, f1); exit(1);
        }
        n1 = im_test_snprintf(f1, sizeof(f1), "%.0ls", guard_page);
        if (n1 != 0 || f1[0] != '\0') {
            fprintf(stderr, "FAIL snprintf(%%.0ls guard_page): n=%d s=%s\n", n1, f1); exit(1);
        }
#ifdef _WIN32
        VirtualFree(pages, 0, MEM_RELEASE);
#else
        munmap(pages, page_sz * 2u);
#endif
    }
    /* Narrow %ls precision bounds output bytes and decodes UTF-16 surrogate pairs on Windows. */
    n1 = im_test_snprintf(f1, sizeof(f1), "%.1ls", L"\u0100");
    if (n1 != 0 || f1[0] != '\0') {
        fprintf(stderr, "FAIL snprintf(%%.1ls U+0100): n=%d s=%s\n", n1, f1); exit(1);
    }
    n1 = im_test_snprintf(f1, sizeof(f1), "%.2ls", L"\u0100");
    if (n1 != 2 || (unsigned char)f1[0] != 0xC4u || (unsigned char)f1[1] != 0x80u || f1[2] != '\0') {
        fprintf(stderr, "FAIL snprintf(%%.2ls U+0100): n=%d\n", n1); exit(1);
    }
    n1 = im_test_snprintf(f1, sizeof(f1), "%ls", L"\U0001F600");
    if (n1 != 4 || (unsigned char)f1[0] != 0xF0u || (unsigned char)f1[1] != 0x9Fu ||
        (unsigned char)f1[2] != 0x98u || (unsigned char)f1[3] != 0x80u || f1[4] != '\0') {
        fprintf(stderr, "FAIL snprintf(%%ls U+1F600): n=%d %02x %02x %02x %02x\n",
                n1, (unsigned char)f1[0], (unsigned char)f1[1], (unsigned char)f1[2], (unsigned char)f1[3]);
        exit(1);
    }
    n1 = im_test_snprintf(f1, sizeof(f1), "%.3ls", L"\U0001F600");
    if (n1 != 0 || f1[0] != '\0') {
        fprintf(stderr, "FAIL snprintf(%%.3ls U+1F600): n=%d\n", n1); exit(1);
    }
    /* Non-NUL-terminated bounded %.*s must not read past precision. */
    const char raw_chars[3] = {'A', 'B', 'C'};
    n1 = im_test_snprintf(f1, sizeof(f1), "%.*s", 3, raw_chars);
    if (n1 != 3 || strcmp(f1, "ABC") != 0) {
        fprintf(stderr, "FAIL snprintf(%%.*s): %s\n", f1); exit(1);
    }
    n1 = im_test_snprintf(f1, sizeof(f1), "%d %u %llx %s", -42, 99u, 0x1234abcdULL, "ok");
    n2 = snprintf(f2, sizeof(f2), "%d %u %llx %s", -42, 99u, 0x1234abcdULL, "ok");
    if (n1 != n2 || strcmp(f1, f2) != 0) {
        fprintf(stderr, "FAIL snprintf mix: %s vs %s\n", f1, f2); exit(1);
    }
    wchar_t wf1[128], wf2[128];
    int wn1 = im_test_swprintf(wf1, 128, L"%f", 1.5);
    int wn2 = swprintf(wf2, 128, L"%f", 1.5);
    if (wn1 != wn2 || wcscmp(wf1, wf2) != 0) {
        fprintf(stderr, "FAIL swprintf(%%f, 1.5)\n"); exit(1);
    }
    wn1 = im_test_swprintf(wf1, 128, L"%.*ls %lc", 2, L"WXYZ", (int)L'\u03A9');
    if (wn1 != 4 || wf1[0] != L'W' || wf1[1] != L'X' || wf1[2] != L' ' || wf1[3] != L'\u03A9') {
        fprintf(stderr, "FAIL swprintf(%%.*ls %%lc)\n"); exit(1);
    }
    if (im_test_swprintf(wf1, 3, L"hello") != -1) {
        fprintf(stderr, "FAIL swprintf truncation\n"); exit(1);
    }
}

#ifdef _WIN32
static DWORD WINAPI errno_worker(LPVOID arg) {
    int id = (int)(intptr_t)arg;
    /* Fresh thread must always observe initial errno == 0 even if Windows reused a TEB. */
    if (*im_test__errno() != 0) {
        return 2;
    }
    int expected = 1000 + id * 17;
    *im_test__errno() = expected;
    for (int i = 0; i < 20000; i++) {
        if (*im_test__errno() != expected) {
            return 1;
        }
        *im_test__errno() = expected + (i & 7);
        expected = expected + (i & 7);
    }
    return 0;
}

static void test_threaded_errno(void) {
    /* 1. 8 concurrent workers. */
    HANDLE threads[8];
    for (int i = 0; i < 8; i++) {
        threads[i] = CreateThread(NULL, 0, errno_worker, (LPVOID)(intptr_t)(i + 1), 0, NULL);
        if (!threads[i]) { fprintf(stderr, "FAIL CreateThread\n"); exit(1); }
    }
    WaitForMultipleObjects(8, threads, TRUE, INFINITE);
    for (int i = 0; i < 8; i++) {
        DWORD code = 1;
        GetExitCodeThread(threads[i], &code);
        CloseHandle(threads[i]);
        if (code != 0) { fprintf(stderr, "FAIL threaded errno (%lu)\n", (unsigned long)code); exit(1); }
    }
    /* 2. 32 sequential replacement workers (exercises TEB reuse reset-to-0). */
    for (int i = 0; i < 32; i++) {
        HANDLE h = CreateThread(NULL, 0, errno_worker, (LPVOID)(intptr_t)(100 + i), 0, NULL);
        if (!h) { fprintf(stderr, "FAIL seq CreateThread\n"); exit(1); }
        WaitForSingleObject(h, INFINITE);
        DWORD code = 1;
        GetExitCodeThread(h, &code);
        CloseHandle(h);
        if (code != 0) { fprintf(stderr, "FAIL replacement thread errno (%lu)\n", (unsigned long)code); exit(1); }
    }
}
#endif

int main(void) {
    test_strings();
    test_math_exact();
    test_conversions_and_format();
#ifdef _WIN32
    test_threaded_errno();
    printf("diff_test: string(10000) + math(10000) + conv(10000) + format + threaded_errno OK\n");
#else
    printf("diff_test: string(10000) + math(10000) + conv(10000) + format OK (threaded_errno Windows-only)\n");
#endif
    return 0;
}
