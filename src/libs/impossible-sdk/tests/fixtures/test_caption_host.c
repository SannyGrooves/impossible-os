/* Replay the WinUI machine's palette at the Windows settings boundary, never
   by assigning theme options in the comparison. One live window owns the bar. */
#include <impossible/base.h>
#include <impossible/fonts.h>
#include <impossible/win_host.h>
#include "../../src/window_state.h"
#include "controls/title_bar.h"
#include "resources.h"

enum { WIDTH = 480, HEIGHT = 32 };
static struct {
    uint32_t colors[8];
    bool accent, dark, contrast, painted;
    unsigned notifications;
    im_host host;
    im_font font;
    im_title_bar bar;
    const im_picture *icon;
    uint32_t frame[WIDTH * HEIGHT];
} probe;

static bool equal(const wchar_t *a, const wchar_t *b) {
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}

static LONG setting(void *ctx, HKEY root, LPCWSTR path, LPCWSTR key, DWORD flags, LPDWORD type,
                    PVOID data, LPDWORD size) {
    (void)ctx; (void)flags;
    if (!data || !size || !key || !path || root != HKEY_CURRENT_USER) return ERROR_FILE_NOT_FOUND;
    if (equal(key, L"AccentPalette")) {
        if (*size < 32) return ERROR_MORE_DATA;
        for (int i = 0; i < 32; i += 4) {
            uint8_t *rgb = (uint8_t *)data + i;
            rgb[0] = (uint8_t)(probe.colors[0] >> 16);
            rgb[1] = (uint8_t)(probe.colors[0] >> 8);
            rgb[2] = (uint8_t)probe.colors[0];
            rgb[3] = 0;
        }
        *size = 32;
        if (type) *type = REG_BINARY;
        return ERROR_SUCCESS;
    }
    if (equal(key, L"Flags") || equal(path, L"Control Panel\\Colors")) {
        wchar_t text[12];
        unsigned n = 0;
        if (equal(key, L"Flags")) text[n++] = probe.contrast ? L'1' : L'0';
        else {
            const wchar_t *names[] = {L"Window", L"WindowText", L"ButtonFace", L"ButtonText",
                                      L"Hilight", L"HilightText", L"GrayText", L"HotTrackingColor"};
            unsigned index = 0;
            while (index < 8 && !equal(key, names[index])) ++index;
            if (index == 8) return ERROR_FILE_NOT_FOUND;
            uint32_t color = probe.colors[index == 7 ? 5 : index + 1];
            for (int shift = 16; shift >= 0; shift -= 8) {
                unsigned b = (color >> shift) & 255;
                if (n) text[n++] = L' ';
                if (b >= 100) text[n++] = (wchar_t)(L'0' + b/100);
                if (b >= 10) text[n++] = (wchar_t)(L'0' + b/10%10);
                text[n++] = (wchar_t)(L'0' + b%10);
            }
        }
        text[n++] = 0;
        if (*size < n*sizeof(wchar_t)) return ERROR_MORE_DATA;
        for (unsigned i = 0; i < n; ++i) ((wchar_t *)data)[i] = text[i];
        if (type) *type = REG_SZ;
        *size = n*sizeof(wchar_t);
        return ERROR_SUCCESS;
    }
    if (*size < sizeof(DWORD)) return ERROR_MORE_DATA;
    DWORD value;
    if (equal(key, L"ColorPrevalence") && equal(path, L"Software\\Microsoft\\Windows\\DWM")) value = probe.accent;
    else if (equal(key, L"AppsUseLightTheme")) value = !probe.dark;
    else if (equal(key, L"TextScaleFactor")) value = 100;
    else if (equal(key, L"EnableTransparency")) value = 0;
    else return ERROR_FILE_NOT_FOUND;
    *(DWORD *)data = value;
    *size = sizeof(DWORD);
    if (type) *type = REG_DWORD;
    return ERROR_SUCCESS;
}

static im_caption_hit hit(const im_window *w, int x, int y, unsigned dpi) {
    (void)w; (void)dpi;
    /* This capture uses a 1:1 surface, independent of desktop scaling. */
    if (probe.icon && x>=0 && x<WIDTH && y>=0 && y<HEIGHT &&
        im_title_bar_hit(&probe.bar,x*IM_ONE,y*IM_ONE,IM_DEVICE_MOUSE)==IM_TITLE_ICON) return IM_CAPTION_ICON;
    return IM_CAPTION_DRAG;
}

static bool observe(im_window *w, const im_event *e) {
    (void)w;
    if (e->kind == IM_THEME_CHANGED) ++probe.notifications;
    return false;
}

static void paint(im_window *w, im_canvas *canvas) {
    im_appearance app;
    if (canvas->width < WIDTH || canvas->height < HEIGHT ||
        im_host_appearance(&probe.host, &app) != IM_HOST_OK) return;
    im_surface surface = {.pixels=canvas->pixels, .stride=canvas->width, .width=canvas->width,
                          .height=canvas->height, .palette=app.palette, .scale=IM_ONE};
    uint32_t bg = im_brush_over(&app.palette, IM_BRUSH_ApplicationPageBackgroundThemeBrush, 0, IM_ONE, IM_ONE);
    for (int i = 0; i < canvas->width * canvas->height; ++i) canvas->pixels[i] = bg;
    im_title_bar_options options = {
        .alloc=im_host_allocator(&probe.host), .palette=app.palette, .width=WIDTH*IM_ONE, .title="Calculator",
        .icon_picture=probe.icon, .left_inset=probe.icon ? 2*IM_ONE : 0,
        .text_scale=app.text_scale_percent, .inactive=!im_window_is_active(w), .accent_title_bars=app.accent_title_bars,
        .caption={.font=&probe.font,.font_size=im_type_ramp(IM_TYPE_CAPTION)->font_size,.kerning=true}
    };
    if (!im_title_bar_update(&probe.bar, &options, 0) || !im_title_bar_draw(&probe.bar, &surface)) return;
    probe.painted = true;
}

/* Read the presented client after EndPaint. The application may discard a
   superseded draw, so the callback buffer is never an observation. */
static bool read_client(HWND hwnd) {
    HDC dc = GetDC(hwnd);
    if (!dc) return false;
    HDC mem = CreateCompatibleDC(dc);
    BITMAPINFO bi = {.bmiHeader = {.biSize=sizeof(BITMAPINFOHEADER), .biWidth=WIDTH,
        .biHeight=-HEIGHT, .biPlanes=1, .biBitCount=32, .biCompression=BI_RGB}};
    void *bits = NULL;
    HBITMAP dib = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    bool ok = false;
    if (mem && dib && bits) {
        HGDIOBJ old = SelectObject(mem, dib);
        if (old) {
            ok = BitBlt(mem, 0, 0, WIDTH, HEIGHT, dc, 0, 0, SRCCOPY) != 0;
            if (!SelectObject(mem, old)) ok = false;
            if (ok) for (int i=0; i<WIDTH*HEIGHT; ++i) probe.frame[i] = ((uint32_t *)bits)[i];
        }
    }
    if (mem) DeleteDC(mem);
    if (dib) DeleteObject(dib);
    ReleaseDC(hwnd, dc);
    return ok;
}

static bool snapshot(im_window *w, bool inactive) {
    for (unsigned attempt=0; attempt<200; ++attempt) {
        MSG msg;
        for (int i=0; i<64 && PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE); ++i) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (probe.painted && w->painted && probe.bar.options.inactive == inactive &&
            probe.bar.options.accent_title_bars == probe.accent &&
            probe.bar.options.palette.theme == (probe.contrast ? IM_CONTRAST : probe.dark ? IM_DARK : IM_LIGHT)) break;
        if (attempt == 199) return false;
        Sleep(10);
    }
    probe.painted = false;
    if (!read_client(w->state->native)) return false;
    DWORD n;
    return WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), probe.frame, sizeof(probe.frame), &n, NULL) && n == sizeof(probe.frame);
}

static bool change(im_window *w, bool accent, bool dark, bool contrast) {
    unsigned before = probe.notifications;
    probe.accent = accent;
    probe.dark = dark;
    probe.contrast = contrast;
    SendMessageW(w->state->native, WM_SETTINGCHANGE, 0, (LPARAM)L"ImmersiveColorSet");
    return probe.notifications == before + 1 && snapshot(w, false);
}

static void paint_other(im_window *w, im_canvas *canvas) {
    (void)w;
    for (int i=0; i<canvas->width*canvas->height; ++i) canvas->pixels[i] = 0;
}

int im_main(void) {
    DWORD bytes;
    if (!ReadFile(GetStdHandle(STD_INPUT_HANDLE), probe.colors, sizeof(probe.colors), &bytes, NULL) ||
        bytes != sizeof(probe.colors)) return 2;
    im_win_font_buffer font = {0};
    if (!im_win_fonts_find_family("Segoe UI", &font) ||
        !im_font_init_face(&probe.font, font.data, font.size, font.face_index)) return 3;
    im_win_appearance_ops ops = {.reg_get_value=setting};
    im_win_set_appearance_ops(&ops);
    im_window w = {.title=L"Caption settings", .width=720, .height=180, .paint=paint, .event=observe};
    im_window other = {.title=L"Activation", .width=160, .height=100, .paint=paint_other};
    im_win_host_init(&probe.host, &w);
    im_title_bar_init(&probe.bar);
    int status = 4;
    if (!im_window_open(&w, true) || !im_window_set_caption(&w, HEIGHT, hit)) goto done;
    status = 5;
    if (!snapshot(&w, false)) goto done;
    status = 6;
    if (!im_window_open(&other, true) || !snapshot(&w, true)) goto done;
    status = 7;
    if (!SetWindowPos(w.state->native, HWND_TOP, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE) ||
        !im_window_close(&other) || !snapshot(&w, false)) goto done;
    status = 8;
    if (!change(&w, true, false, false)) goto done;
    status = 9;
    if (!change(&w, false, false, false)) goto done;
    status = 10;
    if (!change(&w, false, true, false)) goto done;
    status = 11;
    if (!change(&w, false, false, true)) goto done;
    status = 12;
    if (!change(&w, false, false, false)) goto done;
    static const uint32_t pixels[] = {0xffff0000u,0xff0000ffu,0xffff0000u,0xff0000ffu};
    static const im_picture brand = {pixels,2,2,2};
    status = 13;
    probe.icon = &brand;
    if (!im_window_invalidate(&w,0,0,WIDTH,HEIGHT) || !snapshot(&w,false) ||
        probe.bar.layout.height != HEIGHT*IM_ONE || probe.bar.layout.parts[IM_TITLE_ICON].left != 16*IM_ONE ||
        probe.bar.layout.parts[IM_TITLE_TEXT].left != 48*IM_ONE) goto done;
    POINT center = {24,20};
    if (!ClientToScreen(w.state->native,&center) ||
        SendMessageW(w.state->native,WM_NCHITTEST,0,MAKELPARAM(center.x,center.y)) != HTSYSMENU) goto done;
    status = 14;
    if (!im_window_open(&other,true) || !snapshot(&w,true)) goto done;
    status = 0;
done:
    if (other.state) im_window_close(&other);
    if (w.state) im_window_close(&w);
    im_title_bar_destroy(&probe.bar);
    im_win_set_appearance_ops(NULL);
    im_win_font_buffer_free(&font);
    return status;
}
