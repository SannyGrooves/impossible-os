/* Impossible SDK: Windows Tier 1 system appearance and user settings reader. */
#include <impossible/appearance.h>
#include "accent.h"
#include "theme.h"
#include "window_state.h"
#include <windows.h>

#ifndef SPI_GETCLIENTAREAANIMATION
#define SPI_GETCLIENTAREAANIMATION 0x1042u
#endif
#ifndef SPI_GETWHEELSCROLLLINES
#define SPI_GETWHEELSCROLLLINES 0x0068u
#endif
#ifndef WHEEL_PAGESCROLL
#define WHEEL_PAGESCROLL 0xFFFFFFFFu
#endif

typedef LONG (WINAPI *reg_get_value_fn)(HKEY, LPCWSTR, LPCWSTR, DWORD, LPDWORD, PVOID, LPDWORD);

#ifdef IM_WORKER_TEST_HOOKS
static uint32_t g_appearance_load_calls = 0u;
#endif

static reg_get_value_fn resolve_reg_get_value(void) {
    static int once_state = 0; /* 0 = uninit, 1 = loading, 2 = done */
    static void *cached_fn = NULL;
    if (__atomic_load_n(&once_state, __ATOMIC_ACQUIRE) != 2) {
        int expected = 0;
        if (__atomic_compare_exchange_n(&once_state, &expected, 1, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            HMODULE advapi = LoadLibraryW(L"advapi32.dll");
            void *fn = advapi ? (void *)GetProcAddress(advapi, "RegGetValueW") : NULL;
#ifdef IM_WORKER_TEST_HOOKS
            __atomic_add_fetch(&g_appearance_load_calls, 1u, __ATOMIC_RELAXED);
#endif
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
    return (!p || p == (void *)(uintptr_t)1) ? NULL : (reg_get_value_fn)p;
}

#ifdef IM_WORKER_TEST_HOOKS
uint32_t im_appearance_test_probe_resolver(void) {
    (void)resolve_reg_get_value();
    return __atomic_load_n(&g_appearance_load_calls, __ATOMIC_ACQUIRE);
}
#endif

static const im_win_appearance_ops *g_appearance_ops = NULL;

void im_win_set_appearance_ops(const im_win_appearance_ops *ops) {
    __atomic_store_n(&g_appearance_ops, ops, __ATOMIC_RELEASE);
}

static const im_win_appearance_ops *active_appearance_ops(const im_win_appearance_ops *explicit_ops) {
    if (explicit_ops) return explicit_ops;
    return __atomic_load_n(&g_appearance_ops, __ATOMIC_ACQUIRE);
}

static LONG call_reg_get_value(const im_win_appearance_ops *ops, HKEY key, LPCWSTR subkey,
                               LPCWSTR value, DWORD flags, LPDWORD type, PVOID data, LPDWORD pcb) {
    if (ops && ops->reg_get_value) {
        return ops->reg_get_value(ops->user, key, subkey, value, flags, type, data, pcb);
    }
    reg_get_value_fn fn = resolve_reg_get_value();
    if (!fn) return ERROR_PROC_NOT_FOUND;
    return fn(key, subkey, value, flags, type, data, pcb);
}

static BOOL call_spi(const im_win_appearance_ops *ops, UINT action, UINT param, PVOID pv, UINT win_ini) {
    if (ops && ops->system_parameters_info) {
        return ops->system_parameters_info(ops->user, action, param, pv, win_ini);
    }
    return SystemParametersInfoW(action, param, pv, win_ini);
}

static UINT call_caret_blink(const im_win_appearance_ops *ops) {
    if (ops && ops->get_caret_blink_time) {
        return ops->get_caret_blink_time(ops->user);
    }
    return GetCaretBlinkTime();
}

static UINT call_double_click(const im_win_appearance_ops *ops) {
    if (ops && ops->get_double_click_time) {
        return ops->get_double_click_time(ops->user);
    }
    return GetDoubleClickTime();
}

static bool parse_rgb_triplet(const wchar_t *s, uint32_t *out_argb) {
    if (!s || !out_argb) return false;
    uint32_t comps[3] = {0u, 0u, 0u};
    for (int i = 0; i < 3; i++) {
        while (*s == L' ' || *s == L'\t') s++;
        if (*s < L'0' || *s > L'9') return false;
        uint32_t v = 0u;
        while (*s >= L'0' && *s <= L'9') {
            v = v * 10u + (uint32_t)(*s - L'0');
            s++;
        }
        if (v > 255u) v = 255u;
        comps[i] = v;
    }
    *out_argb = 0xFF000000u | (comps[0] << 16) | (comps[1] << 8) | comps[2];
    return true;
}

static bool read_transparency_reg(const im_win_appearance_ops *ops, bool *out_enabled) {
    if (!out_enabled) return false;
    DWORD value = 1u, size = sizeof(value);
    LONG rc = call_reg_get_value(ops, HKEY_CURRENT_USER,
                                 L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                                 L"EnableTransparency", 0x00000010u /* RRF_RT_REG_DWORD */, NULL, &value, &size);
    if (rc == 0) {
        *out_enabled = (value != 0u);
        return true;
    }
    if (rc == 2 /* ERROR_FILE_NOT_FOUND */ || rc == 3 /* ERROR_PATH_NOT_FOUND */) {
        *out_enabled = true;
        return true;
    }
    return false;
}

static bool read_text_scale_reg(const im_win_appearance_ops *ops, uint32_t *out_percent) {
    if (!out_percent) return false;
    DWORD value = IM_APPEARANCE_TEXT_SCALE_MIN, size = sizeof(value);
    LONG rc = call_reg_get_value(ops, HKEY_CURRENT_USER,
                                 L"Software\\Microsoft\\Accessibility",
                                 L"TextScaleFactor", 0x00000010u /* RRF_RT_REG_DWORD */, NULL, &value, &size);
    if (rc == 0) {
        if (value < IM_APPEARANCE_TEXT_SCALE_MIN) value = IM_APPEARANCE_TEXT_SCALE_MIN;
        if (value > IM_APPEARANCE_TEXT_SCALE_MAX) value = IM_APPEARANCE_TEXT_SCALE_MAX;
        *out_percent = (uint32_t)value;
        return true;
    }
    if (rc == 2 /* ERROR_FILE_NOT_FOUND */ || rc == 3 /* ERROR_PATH_NOT_FOUND */) {
        *out_percent = IM_APPEARANCE_TEXT_SCALE_MIN;
        return true;
    }
    return false;
}

static bool read_reg_color_slot(const im_win_appearance_ops *ops, const wchar_t *name, uint32_t *out_argb) {
    wchar_t rgb_buf[32] = {0};
    DWORD rsize = sizeof(rgb_buf);
    if (call_reg_get_value(ops, HKEY_CURRENT_USER, L"Control Panel\\Colors", name,
                           0x00000002u /* RRF_RT_REG_SZ */, NULL, rgb_buf, &rsize) != 0) {
        return false;
    }
    return parse_rgb_triplet(rgb_buf, out_argb);
}

static void fill_accent_uniform_fallback(im_palette *pal, uint32_t base) {
    uint32_t opaque = 0xFF000000u | (base & 0x00FFFFFFu);
    pal->slot[IM_SLOT_ACCENT] = opaque;
    pal->slot[IM_SLOT_COLOR_CONTROL_ACCENT] = opaque;
    pal->slot[IM_SLOT_ACCENT_COLOR_LIGHT_1] = opaque;
    pal->slot[IM_SLOT_ACCENT_COLOR_LIGHT_2] = opaque;
    pal->slot[IM_SLOT_ACCENT_COLOR_LIGHT_3] = opaque;
    pal->slot[IM_SLOT_ACCENT_COLOR_DARK_1]  = opaque;
    pal->slot[IM_SLOT_ACCENT_COLOR_DARK_2]  = opaque;
    pal->slot[IM_SLOT_ACCENT_COLOR_DARK_3]  = opaque;
}

static bool read_accent_slots(const im_win_appearance_ops *ops, im_palette *pal, bool *out_fallback) {
    if (out_fallback) *out_fallback = false;
    uint8_t bytes[32] = {0};
    DWORD bsize = sizeof(bytes);
    if (call_reg_get_value(ops, HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Accent",
                           L"AccentPalette", 0x00000008u /* RRF_RT_REG_BINARY */, NULL, bytes, &bsize) == 0 &&
        bsize >= 28u) {
        pal->slot[IM_SLOT_ACCENT_COLOR_LIGHT_3] = 0xFF000000u | ((uint32_t)bytes[0] << 16) | ((uint32_t)bytes[1] << 8) | bytes[2];
        pal->slot[IM_SLOT_ACCENT_COLOR_LIGHT_2] = 0xFF000000u | ((uint32_t)bytes[4] << 16) | ((uint32_t)bytes[5] << 8) | bytes[6];
        pal->slot[IM_SLOT_ACCENT_COLOR_LIGHT_1] = 0xFF000000u | ((uint32_t)bytes[8] << 16) | ((uint32_t)bytes[9] << 8) | bytes[10];
        uint32_t base = 0xFF000000u | ((uint32_t)bytes[12] << 16) | ((uint32_t)bytes[13] << 8) | bytes[14];
        pal->slot[IM_SLOT_ACCENT] = base;
        pal->slot[IM_SLOT_COLOR_CONTROL_ACCENT] = base;
        pal->slot[IM_SLOT_ACCENT_COLOR_DARK_1] = 0xFF000000u | ((uint32_t)bytes[16] << 16) | ((uint32_t)bytes[17] << 8) | bytes[18];
        pal->slot[IM_SLOT_ACCENT_COLOR_DARK_2] = 0xFF000000u | ((uint32_t)bytes[20] << 16) | ((uint32_t)bytes[21] << 8) | bytes[22];
        pal->slot[IM_SLOT_ACCENT_COLOR_DARK_3] = 0xFF000000u | ((uint32_t)bytes[24] << 16) | ((uint32_t)bytes[25] << 8) | bytes[26];
        return true;
    }
    DWORD dwm_abgr = 0u;
    DWORD dsize = sizeof(dwm_abgr);
    if (call_reg_get_value(ops, HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM",
                           L"AccentColor", 0x00000010u /* RRF_RT_REG_DWORD */, NULL, &dwm_abgr, &dsize) == 0) {
        uint32_t base = 0xFF000000u |
                        ((uint32_t)(dwm_abgr & 0xFFu) << 16) |
                        ((uint32_t)(dwm_abgr & 0xFF00u)) |
                        ((uint32_t)((dwm_abgr >> 16) & 0xFFu));
        im_accent_fill_palette(pal, base);
        pal->slot[IM_SLOT_COLOR_CONTROL_ACCENT] = base;
        if (out_fallback) *out_fallback = true;
        return true;
    }
    return false;
}

bool im_win_is_high_contrast_with_ops(const im_win_appearance_ops *explicit_ops, bool *out_hc) {
    if (!out_hc) return false;
    const im_win_appearance_ops *ops = active_appearance_ops(explicit_ops);
    wchar_t flags_buf[32] = {0};
    DWORD fsize = sizeof(flags_buf);
    if (call_reg_get_value(ops, HKEY_CURRENT_USER, L"Control Panel\\Accessibility\\HighContrast",
                           L"Flags", 0x00000002u /* RRF_RT_REG_SZ */, NULL, flags_buf, &fsize) != 0) {
        return false;
    }
    uint32_t hc_flags = 0u;
    const wchar_t *p = flags_buf;
    while (*p >= L'0' && *p <= L'9') {
        hc_flags = hc_flags * 10u + (uint32_t)(*p - L'0');
        p++;
    }
    *out_hc = ((hc_flags & 1u) != 0u);
    return true;
}

bool im_win_read_appearance_with_ops(const im_win_appearance_ops *explicit_ops,
                                     im_appearance *out, bool *out_accent_fallback) {
    if (!out) return false;
    if (out_accent_fallback) *out_accent_fallback = false;
    const im_win_appearance_ops *ops = active_appearance_ops(explicit_ops);

    im_appearance snap;
    im_appearance_defaults(&snap);
    memset(&snap.palette, 0, sizeof(snap.palette));

    bool trans = true;
    if (!read_transparency_reg(ops, &trans)) return false;

    uint32_t text_scale = IM_APPEARANCE_TEXT_SCALE_MIN;
    if (!read_text_scale_reg(ops, &text_scale)) return false;

    BOOL client_anim = TRUE;
    if (!call_spi(ops, SPI_GETCLIENTAREAANIMATION, 0u, &client_anim, 0u)) {
        return false;
    }

    UINT caret_ms = call_caret_blink(ops);
    if (caret_ms == 0u) return false;

    UINT dbl_ms = call_double_click(ops);
    if (dbl_ms == 0u) dbl_ms = IM_APPEARANCE_DEFAULT_DOUBLE_CLICK_MS;

    UINT wheel_lines = IM_APPEARANCE_DEFAULT_SCROLL_LINES;
    if (!call_spi(ops, SPI_GETWHEELSCROLLLINES, 0u, &wheel_lines, 0u)) {
        return false;
    }

    wchar_t flags_buf[32] = {0};
    DWORD fsize = sizeof(flags_buf);
    if (call_reg_get_value(ops, HKEY_CURRENT_USER, L"Control Panel\\Accessibility\\HighContrast",
                           L"Flags", 0x00000002u /* RRF_RT_REG_SZ */, NULL, flags_buf, &fsize) != 0) {
        return false;
    }
    uint32_t hc_flags = 0u;
    const wchar_t *p = flags_buf;
    while (*p >= L'0' && *p <= L'9') {
        hc_flags = hc_flags * 10u + (uint32_t)(*p - L'0');
        p++;
    }
    bool hc_on = ((hc_flags & 1u) != 0u);

    bool sys_ok = true;
    sys_ok = read_reg_color_slot(ops, L"WindowText",       &snap.palette.slot[IM_SLOT_COLOR_WINDOW_TEXT]) && sys_ok;
    sys_ok = read_reg_color_slot(ops, L"Window",           &snap.palette.slot[IM_SLOT_COLOR_WINDOW]) && sys_ok;
    sys_ok = read_reg_color_slot(ops, L"ButtonFace",       &snap.palette.slot[IM_SLOT_COLOR_BUTTON_FACE]) && sys_ok;
    sys_ok = read_reg_color_slot(ops, L"ButtonText",       &snap.palette.slot[IM_SLOT_COLOR_BUTTON_TEXT]) && sys_ok;
    sys_ok = read_reg_color_slot(ops, L"Hilight",          &snap.palette.slot[IM_SLOT_COLOR_HIGHLIGHT]) && sys_ok;
    sys_ok = read_reg_color_slot(ops, L"HilightText",      &snap.palette.slot[IM_SLOT_COLOR_HIGHLIGHT_TEXT]) && sys_ok;
    sys_ok = read_reg_color_slot(ops, L"HotTrackingColor", &snap.palette.slot[IM_SLOT_COLOR_HOTLIGHT]) && sys_ok;
    sys_ok = read_reg_color_slot(ops, L"GrayText",         &snap.palette.slot[IM_SLOT_COLOR_GRAY_TEXT]) && sys_ok;
    snap.palette.slot[IM_SLOT_COLOR_DISABLED_TEXT] = snap.palette.slot[IM_SLOT_COLOR_GRAY_TEXT];

    bool accent_fb = false;
    if (!sys_ok) return false;
    if (hc_on) {
        snap.palette.theme = IM_CONTRAST;
        if (!read_accent_slots(ops, &snap.palette, &accent_fb)) {
            fill_accent_uniform_fallback(&snap.palette, snap.palette.slot[IM_SLOT_COLOR_HIGHLIGHT]);
            accent_fb = true;
        }
    } else {
        DWORD apps_light = 0u, lsize = sizeof(apps_light);
        if (call_reg_get_value(ops, HKEY_CURRENT_USER,
                               L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                               L"AppsUseLightTheme", 0x00000010u /* RRF_RT_REG_DWORD */, NULL, &apps_light, &lsize) != 0) {
            return false;
        }
        snap.palette.theme = apps_light ? IM_LIGHT : IM_DARK;
        if (!read_accent_slots(ops, &snap.palette, &accent_fb)) {
            return false;
        }
    }

    DWORD prevalence = 0, size = sizeof(prevalence);
    snap.accent_title_bars = !hc_on &&
        call_reg_get_value(ops, HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM",
                           L"ColorPrevalence", RRF_RT_REG_DWORD, NULL, &prevalence, &size) == ERROR_SUCCESS &&
        size == sizeof(prevalence) && prevalence != 0;
    snap.transparency_enabled = trans;
    snap.text_scale_percent = text_scale;
    snap.reduced_animation = (client_anim == FALSE);
    snap.caret_blink_ms = (caret_ms == 0xFFFFFFFFu) ? IM_APPEARANCE_CARET_STEADY : (uint32_t)caret_ms;
    snap.double_click_ms = (uint32_t)dbl_ms;
    snap.scroll_lines = (wheel_lines == 0xFFFFFFFFu) ? IM_APPEARANCE_SCROLL_PAGE : (uint32_t)wheel_lines;

    *out = snap;
    if (out_accent_fallback) *out_accent_fallback = accent_fb;
    return true;
}

bool im_win_read_system_settings(im_palette *out_palette, bool *out_transparency, bool *out_accent_fallback) {
    if (!out_palette) return false;
    im_appearance snap;
    if (!im_win_read_appearance_with_ops(NULL, &snap, out_accent_fallback)) {
        return false;
    }
    *out_palette = snap.palette;
    if (out_transparency) *out_transparency = snap.transparency_enabled;
    return true;
}

bool im_appearance_read(im_appearance *out) {
    if (!out) return false;
    im_appearance_defaults(out);
    im_appearance snap;
    bool fb = false;
    if (!im_win_read_appearance_with_ops(NULL, &snap, &fb)) {
        return false;
    }
    *out = snap;
    return true;
}

bool im_appearance_read_window(const im_window *window, im_appearance *out) {
    if (!out) return false;
    im_appearance_defaults(out);
    if (window && window->state) {
        if (!window->state->has_palette) return false;
        *out = window->state->last_appearance;
        return true;
    }
    return im_appearance_read(out);
}
