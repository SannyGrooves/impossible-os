/* Impossible SDK: Windows Tier 1 live user regional number formatting reader. */
#include <impossible/settings.h>
#include "host.h"
#include "window_state.h"
#include <windows.h>

#ifndef LOCALE_NAME_USER_DEFAULT
#define LOCALE_NAME_USER_DEFAULT NULL
#endif
#ifndef LOCALE_SDECIMAL
#define LOCALE_SDECIMAL 0x0000000Eu
#endif
#ifndef LOCALE_STHOUSAND
#define LOCALE_STHOUSAND 0x0000000Fu
#endif
#ifndef LOCALE_SGROUPING
#define LOCALE_SGROUPING 0x00000010u
#endif
#ifndef LOCALE_SNATIVEDIGITS
#define LOCALE_SNATIVEDIGITS 0x00000013u
#endif
#ifndef LOCALE_SNEGATIVESIGN
#define LOCALE_SNEGATIVESIGN 0x00000051u
#endif
#ifndef LOCALE_IDIGITSUBSTITUTION
#define LOCALE_IDIGITSUBSTITUTION 0x00001014u
#endif

typedef int (WINAPI *get_locale_info_ex_fn)(LPCWSTR, LCTYPE, LPWSTR, int);

static get_locale_info_ex_fn resolve_get_locale_info_ex(void) {
    static int once_state = 0;
    static void *cached_fn = NULL;
    if (__atomic_load_n(&once_state, __ATOMIC_ACQUIRE) != 2) {
        int expected = 0;
        if (__atomic_compare_exchange_n(&once_state, &expected, 1, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            HMODULE k32 = LoadLibraryW(L"kernel32.dll");
            void *fn = k32 ? (void *)GetProcAddress(k32, "GetLocaleInfoEx") : NULL;
            __atomic_store_n(&cached_fn, fn ? fn : (void *)(uintptr_t)1, __ATOMIC_RELEASE);
            __atomic_store_n(&once_state, 2, __ATOMIC_RELEASE);
        } else {
            while (__atomic_load_n(&once_state, __ATOMIC_ACQUIRE) != 2) {
#if defined(__x86_64__) || defined(__i386__)
                __builtin_ia32_pause();
#endif
            }
        }
    }
    void *p = __atomic_load_n(&cached_fn, __ATOMIC_ACQUIRE);
    return (!p || p == (void *)(uintptr_t)1) ? NULL : (get_locale_info_ex_fn)p;
}

static const im_win_locale_ops *g_locale_ops = NULL;

void im_win_set_locale_ops(const im_win_locale_ops *ops) {
    __atomic_store_n(&g_locale_ops, ops, __ATOMIC_RELEASE);
}

static int call_get_locale_info(const im_win_locale_ops *ops, LPCWSTR locale, LCTYPE lctype, LPWSTR buf, int cch) {
    if (ops && ops->get_locale_info_ex) {
        return ops->get_locale_info_ex(ops->user, locale, lctype, buf, cch);
    }
    get_locale_info_ex_fn fn = resolve_get_locale_info_ex();
    if (!fn) return 0;
    return fn(locale, lctype, buf, cch);
}

static size_t encode_utf8_cp(uint32_t cp, char out[4]) {
    if (cp == 0u || cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) return 0u;
    if (cp < 0x80u) {
        out[0] = (char)cp;
        return 1u;
    }
    if (cp < 0x800u) {
        out[0] = (char)(0xC0u | (cp >> 6));
        out[1] = (char)(0x80u | (cp & 0x3Fu));
        return 2u;
    }
    if (cp < 0x10000u) {
        out[0] = (char)(0xE0u | (cp >> 12));
        out[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        out[2] = (char)(0x80u | (cp & 0x3Fu));
        return 3u;
    }
    out[0] = (char)(0xF0u | (cp >> 18));
    out[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
    out[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
    out[3] = (char)(0x80u | (cp & 0x3Fu));
    return 4u;
}

/* Convert NUL-terminated UTF-16 string to UTF-8 within dst[0..cap-1].
   Zero-fills dst, rejects lone surrogates, and returns false if UTF-8 exceeds cap - 1. */
static bool utf16_to_utf8(const wchar_t *src, char *dst, size_t cap) {
    if (!src || !dst || cap == 0u) return false;
    for (size_t z = 0u; z < cap; z++) dst[z] = '\0';
    size_t out_i = 0u;
    for (size_t i = 0u; src[i] != L'\0'; i++) {
        uint32_t w = (uint32_t)(uint16_t)src[i];
        uint32_t cp = w;
        if (w >= 0xD800u && w <= 0xDBFFu) {
            uint32_t w2 = (uint32_t)(uint16_t)src[i + 1u];
            if (w2 < 0xDC00u || w2 > 0xDFFFu) return false;
            cp = 0x10000u + (((w - 0xD800u) << 10) | (w2 - 0xDC00u));
            i++;
        } else if (w >= 0xDC00u && w <= 0xDFFFu) {
            return false;
        }
        char enc[4];
        size_t n = encode_utf8_cp(cp, enc);
        if (n == 0u || out_i + n >= cap) return false;
        for (size_t k = 0u; k < n; k++) dst[out_i++] = enc[k];
    }
    dst[out_i] = '\0';
    return true;
}

static bool parse_native_digits(const wchar_t *src, char out_digits[10][8]) {
    if (!src) return false;
    char tmp[10][8];
    for (uint32_t d = 0u; d < 10u; d++) {
        for (size_t k = 0u; k < 8u; k++) tmp[d][k] = '\0';
    }
    uint32_t count = 0u;
    for (size_t i = 0u; src[i] != L'\0'; i++) {
        if (count >= 10u) return false;
        uint32_t w = (uint32_t)(uint16_t)src[i];
        uint32_t cp = w;
        if (w >= 0xD800u && w <= 0xDBFFu) {
            uint32_t w2 = (uint32_t)(uint16_t)src[i + 1u];
            if (w2 < 0xDC00u || w2 > 0xDFFFu) return false;
            cp = 0x10000u + (((w - 0xD800u) << 10) | (w2 - 0xDC00u));
            i++;
        } else if (w >= 0xDC00u && w <= 0xDFFFu) {
            return false;
        }
        char enc[4];
        size_t n = encode_utf8_cp(cp, enc);
        if (n == 0u || n >= 8u) return false;
        for (size_t k = 0u; k < n; k++) tmp[count][k] = enc[k];
        tmp[count][n] = '\0';
        count++;
    }
    if (count != 10u) return false;
    for (uint32_t d = 0u; d < 10u; d++) {
        for (size_t k = 0u; k < 8u; k++) out_digits[d][k] = tmp[d][k];
    }
    return true;
}

static bool query_locale_str(const im_win_locale_ops *ops, LCTYPE lctype, wchar_t *buf, int cap) {
    buf[0] = L'\0';
    int n = call_get_locale_info(ops, LOCALE_NAME_USER_DEFAULT, lctype, buf, cap);
    if (n <= 0 || n > cap) return false;
    buf[cap - 1] = L'\0';
    return true;
}

static bool cstr_equal_n(const char *a, const char *b, size_t cap) {
    for (size_t i = 0u; i < cap; i++) {
        if (a[i] != b[i]) return false;
        if (a[i] == '\0') return true;
    }
    return true;
}

bool im_win_number_format_equal(const im_number_format *a, const im_number_format *b) {
    if (!a || !b) return a == b;
    if (!cstr_equal_n(a->decimal_sep, b->decimal_sep, sizeof(a->decimal_sep))) return false;
    if (!cstr_equal_n(a->grouping_sep, b->grouping_sep, sizeof(a->grouping_sep))) return false;
    if (!cstr_equal_n(a->negative_sign, b->negative_sign, sizeof(a->negative_sign))) return false;
    if (a->primary_group != b->primary_group) return false;
    if (a->secondary_group != b->secondary_group) return false;
    if (a->digit_sub != b->digit_sub) return false;
    for (uint32_t d = 0u; d < 10u; d++) {
        if (!cstr_equal_n(a->digits[d], b->digits[d], sizeof(a->digits[d]))) return false;
    }
    return true;
}

bool im_number_format_read(im_number_format *out) {
    if (!out) return false;
    im_number_format_default(out);

    const im_win_locale_ops *ops = __atomic_load_n(&g_locale_ops, __ATOMIC_ACQUIRE);
    im_number_format cand;
    im_number_format_default(&cand);

    wchar_t wdec[32], wthou[32], wgrp[32], wneg[32], wdig[32], wsub[16];
    if (!query_locale_str(ops, LOCALE_SDECIMAL, wdec, 32)) return false;
    if (!query_locale_str(ops, LOCALE_STHOUSAND, wthou, 32)) return false;
    if (!query_locale_str(ops, LOCALE_SGROUPING, wgrp, 32)) return false;
    if (!query_locale_str(ops, LOCALE_SNEGATIVESIGN, wneg, 32)) return false;
    if (!query_locale_str(ops, LOCALE_SNATIVEDIGITS, wdig, 32)) return false;
    if (!query_locale_str(ops, LOCALE_IDIGITSUBSTITUTION, wsub, 16)) return false;

    char udec[sizeof(cand.decimal_sep)], uthou[sizeof(cand.grouping_sep)];
    char uneg[sizeof(cand.negative_sign)], ugrp[32], usub[16];
    if (utf16_to_utf8(wdec, udec, sizeof(udec)) && udec[0] != '\0') {
        for (size_t i = 0u; i < sizeof(cand.decimal_sep); i++) cand.decimal_sep[i] = udec[i];
    }
    if (utf16_to_utf8(wthou, uthou, sizeof(uthou))) {
        /* Empty grouping separator is valid (e.g., user cleared thousands separator). */
        for (size_t i = 0u; i < sizeof(cand.grouping_sep); i++) cand.grouping_sep[i] = uthou[i];
    }
    if (utf16_to_utf8(wneg, uneg, sizeof(uneg)) && uneg[0] != '\0') {
        for (size_t i = 0u; i < sizeof(cand.negative_sign); i++) cand.negative_sign[i] = uneg[i];
    }
    if (utf16_to_utf8(wgrp, ugrp, sizeof(ugrp))) {
        uint8_t pg = 3u, sg = 3u;
        if (im_number_format_parse_grouping(ugrp, &pg, &sg)) {
            cand.primary_group = pg;
            cand.secondary_group = sg;
        }
    }
    im_digit_substitution sub = IM_DIGIT_SUB_NONE;
    if (utf16_to_utf8(wsub, usub, sizeof(usub)) && usub[0] >= '0' && usub[0] <= '2' && usub[1] == '\0') {
        sub = (im_digit_substitution)(usub[0] - '0');
    }
    cand.digit_sub = sub;
    if (sub == IM_DIGIT_SUB_NATIONAL || sub == IM_DIGIT_SUB_CONTEXT) {
        (void)parse_native_digits(wdig, cand.digits);
    }

    *out = cand;
    return true;
}

bool im_number_format_read_window(const im_window *window, im_number_format *out) {
    if (!out) return false;
    if (window && window->state && window->state->native && !window->state->closing && window->state->has_number_format) {
        *out = window->state->last_number_format;
        return true;
    }
    return im_number_format_read(out);
}
