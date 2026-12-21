/* Impossible SDK: the window sample's Mica path end to end (D01 T01 s12). A window asks for Mica through the frame's
   material regions; with the backdrop active its client is see-through and the screen under it is not the magenta
   fallback, and once the user's settings force the fallback the host clears the backdrop and magenta shows.
   Exit 0 passed, 1 failed, 77 the system has no backdrop (Windows before 11 22H2). */
#include <impossible/window.h>
#include <impossible/win_host.h>
#include "../../src/window_state.h"
#include "host.h"
#include "material.h"
#include <windows.h>
#include <dwmapi.h>

#define MAGENTA 0x00FF00FFu

typedef struct backdrop_test {
    im_host host;
    int phase;           /* 0: Mica wanted, 1: fallback forced, 2: done */
    bool forced;         /* the user's settings force the fallback (transparency off) */
    bool timer_armed;
    uint32_t seen[2];    /* screen colour under the client centre in each phase */
    DWORD attr[2];       /* DWMWA_SYSTEMBACKDROP_TYPE in each phase */
    bool active[2];      /* window->backdrop_active in each phase */
    im_palette pal;      /* system palette read from host */
    uint32_t want_fb;    /* independent WinUI 3 Dark Mica fallback RGB (0x202020) */
    bool host_pref_ok;   /* im_host_transparency_enabled + im_host_system_palette + Contrast fallback verified */
    bool refusal_ok;     /* real DwmSetWindowAttribute refusal path verified */
    bool clip_skip_ok;   /* clipped, rounded-clipped, zero-opacity, and partial-opacity Mica Alt do not override Mica */
    bool initial_fallback; /* true when live OS starts with transparency off or High Contrast */
    bool phase1_ran;       /* true only after Phase 1 actually captured slot 1 */
    bool unsupported;
} backdrop_test;

static backdrop_test g_test;

static void print_str(const char *s) {
    size_t n = 0;
    while (s[n]) n++;
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)n, &written, NULL);
}

static void print_hex(uint32_t v) {
    char buf[11] = "0x00000000";
    for (int i = 0; i < 8; i++) {
        uint32_t d = (v >> (28 - 4 * i)) & 15u;
        buf[2 + i] = (char)(d < 10u ? '0' + d : 'A' + d - 10u);
    }
    print_str(buf);
}

static uint32_t screen_pixel(int x, int y) {
    HDC screen = GetDC(NULL);
    if (!screen) return 0xFFFFFFFFu;
    HDC mem = CreateCompatibleDC(screen);
    BITMAPINFO bi = {.bmiHeader = {.biSize = sizeof(BITMAPINFOHEADER), .biWidth = 1, .biHeight = -1, .biPlanes = 1,
                                   .biBitCount = 32, .biCompression = BI_RGB}};
    void *bits = NULL;
    HBITMAP dib = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    uint32_t value = 0xFFFFFFFFu;
    if (mem && dib && bits) {
        HGDIOBJ old = SelectObject(mem, dib);
        if (BitBlt(mem, 0, 0, 1, 1, screen, x, y, SRCCOPY)) value = *(const uint32_t *)bits & 0x00FFFFFFu;
        SelectObject(mem, old);
    }
    if (dib) DeleteObject(dib);
    if (mem) DeleteDC(mem);
    ReleaseDC(NULL, screen);
    return value;
}

static void CALLBACK on_timer(HWND hwnd, UINT msg, UINT_PTR id, DWORD now) {
    (void)msg;
    (void)now;
    KillTimer(hwnd, id);
    g_test.timer_armed = false;
    im_window *window = (im_window *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    RECT client;
    GetClientRect(hwnd, &client);
    POINT centre = {client.right / 2, client.bottom / 2};
    RECT wr;
    GetWindowRect(hwnd, &wr);
    POINT origin = {wr.left, wr.top};
    ScreenToClient(hwnd, &origin);
    int p = g_test.phase;
    g_test.seen[p] = screen_pixel(wr.left - origin.x + centre.x, wr.top - origin.y + centre.y);
    DWORD attr = 0;
    DwmGetWindowAttribute(hwnd, 38u /* DWMWA_SYSTEMBACKDROP_TYPE */, &attr, sizeof(attr));
    g_test.attr[p] = attr;
    g_test.active[p] = window && window->backdrop_active;
    if (p == 1) g_test.phase1_ran = true;
    if (p == 0 && !g_test.active[0] && !g_test.initial_fallback) {
        /* Only skip on pre-22H2 Windows where DwmSetWindowAttribute is absent; on Windows 11 a failure fails. */
        HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
        if (!dwm || !GetProcAddress(dwm, "DwmSetWindowAttribute")) {
            g_test.unsupported = true;
        }
        g_test.phase = 2;
        PostMessageW(hwnd, WM_CLOSE, 0, 0);
        return;
    }
    if (p == 0) {
        /* R2-3: exercise the real native DwmSetWindowAttribute refusal path using a destroyed HWND
           (non-NULL handle that passes enum/state checks and makes apply_native_backdrop return false),
           plus verify invalid enum leaves active state untouched. */
        bool real_dwm_refusal = false;
        HWND bad_hwnd = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, NULL, NULL);
        if (bad_hwnd) {
            DestroyWindow(bad_hwnd);
            im_window_state ref_st = {0};
            ref_st.native = bad_hwnd;
            im_window ref_win = {0};
            ref_win.state = &ref_st;
            im_host ref_host;
            im_win_host_init(&ref_host, &ref_win);
            im_material_region ref_reg;
            im_palette rpal = {.theme = IM_DARK};
            im_material_resolve(IM_MATERIAL_MICA, NULL, &rpal, true, true, &ref_reg);
            ref_reg.bounds = ref_reg.device_bounds = (im_rect){0, 0, 100 * IM_ONE, 100 * IM_ONE};
            ref_reg.clip_left = 0; ref_reg.clip_top = 0; ref_reg.clip_right = 100; ref_reg.clip_bottom = 100;
            ref_reg.opacity = 255u;
            im_material_list ref_frame = {.items = &ref_reg, .count = 1u, .cap = 1u};
            bool set_failed = !im_window_set_backdrop(&ref_win, IM_BACKDROP_MICA);
            im_host_result pres = im_host_present_materials(&ref_host, &ref_frame);
            real_dwm_refusal = set_failed && (pres == IM_HOST_UNSUPPORTED) && !ref_win.backdrop_active;
        }
        bool active_before = window->backdrop_active;
        g_test.refusal_ok = real_dwm_refusal &&
                            !im_window_set_backdrop(window, (im_backdrop_kind)99) &&
                            (window->backdrop_active == active_before);
        if (g_test.initial_fallback) {
            g_test.clip_skip_ok = true;
            g_test.phase = 2;
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
            return;
        }

        /* R2-1, R2-2, R3-1, R1-s12: clipped, rounded-clipped, zero-opacity, partial-opacity (1/255),
           own-radii, and +0.75px-shifted Mica Alt never replace full-client Mica. */
        im_material_region regs[7];
        im_palette pal = {.theme = IM_DARK};
        im_material_resolve(IM_MATERIAL_MICA, NULL, &pal, true, true, &regs[0]);
        regs[0].bounds = regs[0].device_bounds = (im_rect){0, 0, client.right * IM_ONE, client.bottom * IM_ONE};
        regs[0].clip_left = 0; regs[0].clip_top = 0; regs[0].clip_right = client.right; regs[0].clip_bottom = client.bottom;
        regs[0].opacity = 255u;
        im_material_resolve(IM_MATERIAL_MICA_ALT, NULL, &pal, true, true, &regs[1]);
        regs[1].bounds = regs[1].device_bounds = regs[0].device_bounds;
        regs[1].clip_left = 0; regs[1].clip_top = 0; regs[1].clip_right = client.right; regs[1].clip_bottom = 20;
        regs[1].opacity = 255u;
        im_material_resolve(IM_MATERIAL_MICA_ALT, NULL, &pal, true, true, &regs[2]);
        regs[2].bounds = regs[2].device_bounds = regs[0].device_bounds;
        regs[2].clip_left = 0; regs[2].clip_top = 0; regs[2].clip_right = client.right; regs[2].clip_bottom = client.bottom;
        regs[2].opacity = 0u;
        im_material_resolve(IM_MATERIAL_MICA_ALT, NULL, &pal, true, true, &regs[3]);
        regs[3].bounds = regs[3].device_bounds = regs[0].device_bounds;
        regs[3].clip_left = 0; regs[3].clip_top = 0; regs[3].clip_right = client.right; regs[3].clip_bottom = client.bottom;
        regs[3].opacity = 1u;
        im_material_resolve(IM_MATERIAL_MICA_ALT, NULL, &pal, true, true, &regs[4]);
        regs[4].bounds = regs[4].device_bounds = regs[0].device_bounds;
        regs[4].clip_left = 0; regs[4].clip_top = 0; regs[4].clip_right = client.right; regs[4].clip_bottom = client.bottom;
        regs[4].opacity = 255u;
        regs[4].has_nonrect_clip = true;
        im_material_resolve(IM_MATERIAL_MICA_ALT, NULL, &pal, true, true, &regs[5]);
        regs[5].bounds = regs[5].device_bounds = regs[0].device_bounds;
        regs[5].radii = (im_radii){12 * IM_ONE, 12 * IM_ONE, 12 * IM_ONE, 12 * IM_ONE};
        regs[5].clip_left = 0; regs[5].clip_top = 0; regs[5].clip_right = client.right; regs[5].clip_bottom = client.bottom;
        regs[5].opacity = 255u;
        regs[5].has_nonrect_clip = false;
        im_material_resolve(IM_MATERIAL_MICA_ALT, NULL, &pal, true, true, &regs[6]);
        regs[6].bounds = regs[6].device_bounds = (im_rect){
            (im_fixed)(3 * IM_ONE / 4), 0,
            client.right * IM_ONE + (im_fixed)(3 * IM_ONE / 4), client.bottom * IM_ONE
        };
        regs[6].clip_left = 0; regs[6].clip_top = 0; regs[6].clip_right = client.right; regs[6].clip_bottom = client.bottom;
        regs[6].opacity = 255u;
        regs[6].has_nonrect_clip = false;
        im_material_list frame = {.items = regs, .count = 7u, .cap = 7u};
        (void)im_host_present_materials(&g_test.host, &frame);
        g_test.clip_skip_ok = (window->applied_backdrop == IM_BACKDROP_MICA && window->backdrop_active);

        g_test.phase = 1;
        g_test.forced = true; /* the user turned transparency effects off */
        InvalidateRect(hwnd, NULL, FALSE);
        return;
    }
    g_test.phase = 2;
    PostMessageW(hwnd, WM_CLOSE, 0, 0);
}

static uint32_t independent_winui_mica_fallback(const im_palette *pal) {
    if (pal->theme == IM_CONTRAST) return pal->slot[IM_SLOT_COLOR_WINDOW] & 0x00FFFFFFu;
    if (pal->theme == IM_LIGHT) return 0x00F3F3F3u; /* WinUI 3 SolidBackgroundFillColorBase (Light) */
    return 0x00202020u; /* WinUI 3 SolidBackgroundFillColorBase (Dark) */
}

static void paint(im_window *window, im_canvas *canvas) {
    im_palette pal = {.theme = IM_DARK};
    (void)im_host_system_palette(&g_test.host, &pal);
    bool host_trans = true;
    (void)im_host_transparency_enabled(&g_test.host, &host_trans);
    bool eff_trans = host_trans && !g_test.forced;
    im_material_region reg;
    im_material_resolve(IM_MATERIAL_MICA, NULL, &pal, eff_trans, window->backdrop_active, &reg);
    g_test.want_fb = independent_winui_mica_fallback(&pal);
    reg.bounds = reg.device_bounds = (im_rect){0, 0, canvas->width * IM_ONE, canvas->height * IM_ONE};
    reg.clip_left = reg.clip_top = 0;
    reg.clip_right = canvas->width;
    reg.clip_bottom = canvas->height;
    reg.opacity = 255u;
    im_material_list frame = {.items = &reg, .count = 1u, .cap = 1u};
    (void)im_host_present_materials(&g_test.host, &frame);
    bool see_through = window->backdrop_active && !reg.uses_fallback;
    uint32_t px = see_through ? 0u : (0xFF000000u | (reg.fallback_argb & 0x00FFFFFFu));
    for (int i = 0; i < canvas->width * canvas->height; i++) canvas->pixels[i] = px;
    HWND hwnd = window->state ? window->state->native : NULL;
    if (hwnd && !g_test.timer_armed && g_test.phase < 2) {
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)window);
        SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        g_test.timer_armed = SetTimer(hwnd, 1u, 1500u, on_timer) != 0; /* DWM composes (and cross-fades) after the paint */
    }
}

int im_main(void) {
    im_window window = {.title = L"BackdropTest", .width = 320, .height = 200, .paint = paint,
                        .backdrop = IM_BACKDROP_MICA};
    im_win_host_init(&g_test.host, &window);
    bool trans = false;
    bool reg_match_ok = true;
    {
        typedef LONG (WINAPI *reg_get_fn)(HKEY, LPCWSTR, LPCWSTR, DWORD, LPDWORD, PVOID, LPDWORD);
        HMODULE adv = LoadLibraryW(L"advapi32.dll");
        reg_get_fn rgv = adv ? (reg_get_fn)(void *)GetProcAddress(adv, "RegGetValueW") : NULL;
        if (rgv) {
            DWORD et = 1u, esz = sizeof(et);
            bool want_trans = true;
            if (rgv(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                    L"EnableTransparency", 0x00000010u, NULL, &et, &esz) == 0) {
                want_trans = (et != 0u);
            }
            typedef BOOL (WINAPI *spi_fn)(UINT, UINT, PVOID, UINT);
            HMODULE u32 = LoadLibraryW(L"user32.dll");
            spi_fn spi = u32 ? (spi_fn)(void *)GetProcAddress(u32, "SystemParametersInfoW") : NULL;
            HIGHCONTRASTW hcw = { .cbSize = sizeof(hcw) };
            bool is_hc = spi && spi(SPI_GETHIGHCONTRAST, sizeof(hcw), &hcw, 0) &&
                         ((hcw.dwFlags & HCF_HIGHCONTRASTON) != 0u);
            DWORD lt = 0u, lsz = sizeof(lt);
            im_theme want_theme = IM_DARK;
            if (is_hc) {
                want_theme = IM_CONTRAST;
            } else if (rgv(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                           L"AppsUseLightTheme", 0x00000010u, NULL, &lt, &lsz) == 0) {
                want_theme = lt ? IM_LIGHT : IM_DARK;
            }
            bool got_trans = false;
            im_palette got_pal = {.theme = IM_DARK};
            reg_match_ok = (im_host_transparency_enabled(&g_test.host, &got_trans) == IM_HOST_OK) &&
                           (got_trans == want_trans) &&
                           (im_host_system_palette(&g_test.host, &got_pal) == IM_HOST_OK) &&
                           (got_pal.theme == want_theme);
        }
    }
    im_palette light_pal = {.theme = IM_LIGHT};
    im_palette dark_pal = {.theme = IM_DARK};
    im_palette contrast_pal = {.theme = IM_CONTRAST};
    contrast_pal.slot[IM_SLOT_COLOR_WINDOW] = 0xFF123456u;
    im_material_region light_reg, dark_reg, contrast_reg;
    im_material_resolve(IM_MATERIAL_MICA, NULL, &light_pal, false, true, &light_reg);
    im_material_resolve(IM_MATERIAL_MICA, NULL, &dark_pal, false, true, &dark_reg);
    im_material_resolve(IM_MATERIAL_MICA, NULL, &contrast_pal, true, true, &contrast_reg);
    g_test.host_pref_ok = reg_match_ok &&
                          (im_host_transparency_enabled(&g_test.host, &trans) == IM_HOST_OK) &&
                          (im_host_system_palette(&g_test.host, &g_test.pal) == IM_HOST_OK) &&
                          ((light_reg.fallback_argb & 0x00FFFFFFu) == 0x00F3F3F3u) &&
                          ((dark_reg.fallback_argb & 0x00FFFFFFu) == 0x00202020u) &&
                          contrast_reg.uses_fallback && contrast_reg.forced_fallback &&
                          (contrast_reg.fallback_argb == 0xFF123456u);
    g_test.initial_fallback = !trans || (g_test.pal.theme == IM_CONTRAST);
    bool ran = im_window_run(&window, false);
    if (!ran) {
        print_str("test_backdrop: window failed\n");
        return 1;
    }
    if (g_test.unsupported) {
        print_str("test_backdrop: SKIP system backdrop unsupported here\n");
        return 77;
    }
    /* When initial OS settings require fallback (transparency off or High Contrast), Phase 0 must
       present inactive fallback pixels matching the independent WinUI 3 constant; otherwise Phase 0
       proves live DWM composition over transparent pixels and Phase 1 proves forced fallback. */
    bool mica_ok = g_test.initial_fallback
        ? (!g_test.active[0] && g_test.attr[0] == 1u && g_test.seen[0] == g_test.want_fb)
        : (g_test.active[0] && g_test.attr[0] == 2u &&
           g_test.seen[0] != 0xFFFFFFFFu && g_test.seen[0] != 0x00000000u);
    bool fallback_ok = g_test.initial_fallback
        ? true
        : (g_test.phase1_ran && !g_test.active[1] && g_test.attr[1] == 1u && g_test.seen[1] == g_test.want_fb);
    if (g_test.initial_fallback) {
        print_str("initial_fallback: active=");
        print_str(g_test.active[0] ? "1" : "0");
        print_str(" attr=");
        print_hex(g_test.attr[0]);
        print_str(" seen=");
        print_hex(g_test.seen[0]);
        print_str(" want=");
        print_hex(g_test.want_fb);
        print_str("\n");
    } else {
        print_str("mica: active=");
        print_str(g_test.active[0] ? "1" : "0");
        print_str(" attr=");
        print_hex(g_test.attr[0]);
        print_str(" seen=");
        print_hex(g_test.seen[0]);
        if (g_test.phase1_ran) {
            print_str("\nfallback: active=");
            print_str(g_test.active[1] ? "1" : "0");
            print_str(" attr=");
            print_hex(g_test.attr[1]);
            print_str(" seen=");
            print_hex(g_test.seen[1]);
            print_str(" want=");
            print_hex(g_test.want_fb);
        }
        print_str("\n");
    }
    if (mica_ok && fallback_ok && g_test.host_pref_ok && g_test.refusal_ok && g_test.clip_skip_ok) {
        print_str("test_backdrop: ALL PASSED\n");
        return 0;
    }
    print_str("test_backdrop: FAILED mica="); print_str(mica_ok ? "1" : "0");
    print_str(" fb="); print_str(fallback_ok ? "1" : "0");
    print_str(" pref="); print_str(g_test.host_pref_ok ? "1" : "0");
    print_str(" ref="); print_str(g_test.refusal_ok ? "1" : "0");
    print_str(" clip="); print_str(g_test.clip_skip_ok ? "1" : "0");
    print_str("\n");
    return 1;
}
