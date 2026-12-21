#include <impossible/thread.h>
#include "../../src/window_state.h"

static int paints, failed, changes, ending, cancelled, ended, downs;
static bool shown_early;
static im_event last_button;
static int ups, cancels, motion_x, motion_y;
static void animate(im_window *w) {
    im_window_request_frame(w, 0);
}
static im_window *close_during_paint;
static void disable_before_show(im_window *w, HWND handle, void *user) {
    (void)w;
    (void)user;
    SetWindowLongPtrW(handle, GWL_STYLE, GetWindowLongPtrW(handle, GWL_STYLE) | WS_DISABLED);
}

static bool veto(im_window *w) {
    (void)w;
    return false;
}
static void draw(im_window *w, im_canvas *canvas) {
    if (!paints && (GetWindowLongPtrW(w->state->native, GWL_STYLE) & WS_VISIBLE)) shown_early = true;
    paints++;
    if (close_during_paint) {
        im_window *parent = close_during_paint;
        close_during_paint = NULL;
        im_window_close(parent);
    }
    for (int i = 0; i < canvas->width * canvas->height; ++i) canvas->pixels[i] = 0xFF1468A0u;
}

static bool receive(im_window *w, const im_event *ev) {
    (void)w;
    if (ev->kind == IM_POINTER_MOVE) im_window_pointer_position(&motion_x, &motion_y);
    if (ev->kind == IM_WINDOW_FAILED) failed++;
    if (ev->kind == IM_DISPLAYS_CHANGED) changes++;
    if (ev->kind == IM_SESSION_END_QUERY) ending++;
    if (ev->kind == IM_SESSION_END_CANCELLED) cancelled++;
    if (ev->kind == IM_SESSION_ENDED) ended++;
    if (ev->kind == IM_POINTER_DOWN || ev->kind == IM_POINTER_UP) last_button = *ev;
    if (ev->kind == IM_POINTER_UP) ups++;
    if (ev->kind == IM_POINTER_CANCEL) cancels++;
    if (ev->kind == IM_POINTER_DOWN) downs++;
    return false;
}

static int host_process(bool parent, bool preview) {
    im_window view = {.paint=draw, .width=180, .height=130};
    if (parent) {
        if (!im_window_open(&view, true)) return 31;
    } else {
        const wchar_t *at = im_command_line();
        while (*at && *at != L' ') at++;
        if (!*at) return 32;
        uintptr_t owner = 0;
        while (*++at) {
            if (*at < L'0' || *at > L'9') return 33;
            owner = owner * 10 + (*at - L'0');
        }
        if (!(preview ? im_window_open_child(&view, owner) : im_window_open_owned(&view, owner))) return 34;
    }
    uintptr_t value = (uintptr_t)view.state->native;
    char text[32] = {0};
    char *end = text + sizeof text - 2;
    *end = '\n';
    do {
        *--end = (char)('0' + value % 10);
        value /= 10;
    } while (value);
    if (!im_print(end)) return 35;
    if (!im_window_run_loop() || view.failed || view.state || im_window_open_count()) return 36;
    return 0;
}

int im_main(void) {
    if (im_has_argument(L"--parent")) return host_process(true, false);
    if (im_has_argument(L"--preview")) return host_process(false, true);
    if (im_has_argument(L"--owned")) return host_process(false, false);
    im_monitor monitor;
    if (!im_window_monitor(0, &monitor) || !monitor.primary || monitor.width <= 0 || monitor.height <= 0) return 1;
    im_window w = {.paint=draw, .event=receive};
    if (im_window_open_child(&w, 0) || im_window_open_owned(&w, UINTPTR_MAX) || w.state) return 2;
    im_win_test_fail_next_create(1);
    if (im_window_open_fullscreen(&w, 0) || w.state || im_window_open_count()) return 21;
    im_win_test_set_dpi_fit_faults(0, 0, 1, 0);
    if (im_window_open_fullscreen(&w, 0) || w.state || im_window_open_count()) return 22;
    im_win_test_set_before_show_hook(disable_before_show, NULL);
    if (im_window_open_fullscreen(&w, 0) || w.state || im_window_open_count()) return 23;
    im_win_test_activation_result(0);
    if (im_window_open_fullscreen(&w, 0) || w.state || im_window_open_count()) return 47;
    /* A private desktop cannot become the input desktop. Hosted CI checks actual activation. */
    im_win_test_activation_result(1);
    im_win_test_fail_next_draw(1);
    if (im_window_open_fullscreen(&w, 0) || w.state || !w.failed || im_window_open_count()) return 3;
    int previous = paints;
    im_win_test_fail_next_present();
    if (im_window_open_fullscreen(&w, 0) || !w.failed || paints != previous + 1 || w.state ||
        im_window_open_count()) return 29;
    if (!im_window_open_fullscreen(&w, 0)) return 4;
    HWND h = w.state->native;
    RECT r;
    if (!GetWindowRect(h, &r) || r.left != monitor.x || r.top != monitor.y ||
        r.right-r.left != monitor.width || r.bottom-r.top != monitor.height ||
        !(GetWindowLongPtrW(h, GWL_EXSTYLE) & WS_EX_TOPMOST) ||
        (GetWindowLongPtrW(h, GWL_STYLE) & WS_CAPTION) || !paints || shown_early || GetFocus() != h) return 5;
    SendMessageW(h, WM_SETCURSOR, (WPARAM)h, HTCLIENT);
    if (!im_window_hide_cursor(&w, true)) return 6;
    SetCursor(LoadCursorW(NULL, (LPCWSTR)IDC_ARROW));
    if (SendMessageW(h, WM_SETCURSOR, (WPARAM)(uintptr_t)1, HTCLIENT) || !SetCursor(NULL)) return 40;
    SendMessageW(h, WM_SETCURSOR, (WPARAM)h, HTCLIENT);
    if (SetCursor(NULL) || !im_window_hide_cursor(&w, false)) return 7;
    SendMessageW(h, WM_SETCURSOR, (WPARAM)h, HTCLIENT);
    if (!SetCursor(NULL)) return 8;
    SendMessageW(h, WM_SETCURSOR, (WPARAM)h, HTCLIENT);
    int x = 7, y = 8;
    im_win_test_set_cancel_capture_faults(false, true);
    if (im_window_pointer_position(&x, &y) || x != 7 || y != 8) return 48;
    im_win_test_set_cancel_capture_faults(false, false);
    POINT point = {17, 23};
    im_win_test_pointer_sample(&point);
    if (!im_window_pointer_position(&x, &y) || x != 17 || y != 23) return 49;
    /* Move onto a 150% display above and left of the primary. Client and screen origins differ. */
    point = (POINT){-1903, -177};
    im_win_test_pointer_sample(&point);
    SendMessageW(h, WM_DPICHANGED, MAKEWPARAM(144, 144), (LPARAM)&r);
    SendMessageW(h, WM_MOUSEMOVE, 0, MAKELPARAM(17, 23));
    im_win_test_pointer_sample(NULL);
    if (motion_x - x != -1920 || motion_y - y != -200) return 50;
    w.on_close = veto;
    SendMessageW(h, WM_CLOSE, 0, 0);
    if (!w.state) return 24;
    w.on_close = NULL;
    SendMessageW(h, WM_DISPLAYCHANGE, 0, 0);
    if (!SendMessageW(h, WM_QUERYENDSESSION, 0, 0)) return 9;
    SendMessageW(h, WM_ENDSESSION, FALSE, 0);
    SendMessageW(h, WM_ENDSESSION, TRUE, 0);
    if (changes != 1 || ending != 1 || cancelled != 1 || ended != 1) return 10;
    for (int i = 1; i <= 2; ++i) {
        im_mouse_button btn = i == 1 ? IM_MOUSE_BUTTON_X1 : IM_MOUSE_BUTTON_X2;
        unsigned mask = i == 1 ? IM_MOUSE_BUTTON_MASK_X1 : IM_MOUSE_BUTTON_MASK_X2;
        for (int dbl = 0; dbl < 2; ++dbl) {
            SendMessageW(h, dbl ? WM_XBUTTONDBLCLK : WM_XBUTTONDOWN, MAKEWPARAM(0, i), 0);
            if (last_button.kind != IM_POINTER_DOWN || last_button.mouse_button != btn ||
                last_button.mouse_buttons != mask || last_button.is_double_click != (dbl != 0)) return 41;
            SendMessageW(h, WM_XBUTTONUP, MAKEWPARAM(0, i), 0);
            if (last_button.kind != IM_POINTER_UP || last_button.mouse_button != btn ||
                last_button.mouse_buttons || last_button.is_double_click) return 42;
        }
        SendMessageW(h, WM_XBUTTONDOWN, MAKEWPARAM(0, i), 0);
        if (!PostMessageW(h, WM_XBUTTONUP, MAKEWPARAM(0, i), 0) || !ReleaseCapture()) return 43;
        MSG stale;
        if (PeekMessageW(&stale, h, WM_XBUTTONUP, WM_XBUTTONUP, PM_REMOVE)) return 44;
    }
    if (downs != 6 || ups != 4 || cancels != 2 || GetCapture() == h) return 11;
    im_win_test_fail_next_draw(1);
    InvalidateRect(h, NULL, FALSE);
    SendMessageW(h, WM_PAINT, 0, 0);
    if (!failed || w.state) return 12;
    im_window parent = {.paint=draw, .width=150, .height=90};
    if (!im_window_open(&parent, true)) return 13;
    HWND owner = parent.state->native;
    paints = 0;
    if (!im_window_open_child(&w, (uintptr_t)owner) || !paints || shown_early || GetFocus() == w.state->native) return 14;
    h = w.state->native;
    if (!(GetWindowLongPtrW(h, GWL_STYLE) & WS_CHILD) || im_window_hide_cursor(&w, true)) return 15;
    SendMessageW(h, WM_LBUTTONDOWN, MK_LBUTTON, 0);
    if (downs != 6 || GetCapture() == h) return 16;
    int before_exposure = paints;
    InvalidateRect(h, NULL, FALSE);
    SendMessageW(h, WM_PAINT, 0, 0);
    if (paints <= before_exposure) return 25;
    if (!(GetWindowLongPtrW(h, GWL_EXSTYLE) & WS_EX_NOPARENTNOTIFY)) return 45;
    w.tick = animate;
    if (!im_window_request_frame(&w, 0)) return 46;
    if (!im_window_set_client_size(&parent, 200, 110)) return 17;
    RECT target;
    GetClientRect(owner, &target);
    int64_t start = im_clock_monotonic_ns();
    do {
        MSG msg;
        if (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
        GetClientRect(h, &r);
        if (r.right == target.right && r.bottom == target.bottom) break;
    } while (im_clock_monotonic_ns() - start < 200000000);
    if (r.right != target.right || r.bottom != target.bottom) return 18;
    im_window_cancel_frame(&w);
    w.tick = NULL;
    im_window settings = {.paint=draw, .width=100, .height=80};
    if (!im_window_open_owned(&settings, (uintptr_t)owner) || GetWindow(settings.state->native, GW_OWNER) != owner) return 19;
    if (!im_window_close(&parent) || w.state || settings.state || im_window_open_count()) return 20;
    if (!im_window_open(&parent, true)) return 26;
    close_during_paint = &parent;
    if (im_window_open_child(&w, (uintptr_t)parent.state->native) || w.state || parent.state || im_window_open_count())
        return 27;
    if (!im_window_open_fullscreen(&w, 0) || !im_window_close(&w)) return 28;
    return 0;
}
