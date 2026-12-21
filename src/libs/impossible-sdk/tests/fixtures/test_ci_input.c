/* Impossible SDK: CI-only real SendInput / InjectTouchInput test suite (D07 T01 S35).
 * Refuses to start unless CI=true, GITHUB_ACTIONS=true, AND RUNNER_ENVIRONMENT=github-hosted. */
#include <impossible/window.h>
#include "../../src/window_state.h"
#include <windows.h>
#include <stdint.h>
#include <stdbool.h>

static void print_str(const char *s) {
    size_t n = 0;
    while (s[n]) n++;
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)n, &written, NULL);
}

static void print_wstr_ascii(const wchar_t *ws) {
    char buf[128];
    size_t n = 0;
    while (ws && ws[n] && n + 1 < sizeof(buf)) {
        wchar_t ch = ws[n];
        buf[n++] = (ch >= 0x20 && ch < 0x7F) ? (char)ch : '?';
    }
    buf[n] = '\0';
    print_str(buf);
}

static void print_u64(uint64_t v) {
    char buf[32];
    int n = 0;
    if (v == 0) buf[n++] = '0';
    while (v > 0) {
        buf[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    for (int i = 0; i < n / 2; ++i) {
        char t = buf[i];
        buf[i] = buf[n - 1 - i];
        buf[n - 1 - i] = t;
    }
    buf[n] = '\0';
    print_str(buf);
}

static bool env_equals(const wchar_t *name, const wchar_t *expected) {
    wchar_t buf[64];
    DWORD got = GetEnvironmentVariableW(name, buf, (DWORD)(sizeof(buf) / sizeof(buf[0])));
    if (got == 0 || got >= (DWORD)(sizeof(buf) / sizeof(buf[0]))) return false;
    size_t i = 0;
    while (expected[i] != L'\0') {
        if (buf[i] != expected[i]) return false;
        i++;
    }
    return buf[i] == L'\0';
}

/* Dynamic Win32 test-only API lookups so abi/tiers.json remains untouched. */
typedef HDESK (WINAPI *pfn_OpenInputDesktop)(DWORD, BOOL, ACCESS_MASK);
typedef BOOL (WINAPI *pfn_CloseDesktop)(HDESK);
typedef BOOL (WINAPI *pfn_GetUserObjectInformationW)(HANDLE, int, PVOID, DWORD, LPDWORD);
typedef UINT (WINAPI *pfn_SendInput)(UINT, LPINPUT, int);
typedef int (WINAPI *pfn_SetWindowRgn)(HWND, HRGN, BOOL);
typedef HRGN (WINAPI *pfn_CreateRectRgn)(int, int, int, int);
typedef int (WINAPI *pfn_CombineRgn)(HRGN, HRGN, HRGN, int);
typedef BOOL (WINAPI *pfn_DeleteObject)(HGDIOBJ);
typedef BOOL (WINAPI *pfn_InitializeTouchInjection)(UINT32, DWORD);
typedef BOOL (WINAPI *pfn_InjectTouchInput)(UINT32, const POINTER_TOUCH_INFO *);
typedef BOOL (WINAPI *pfn_SetForegroundWindow)(HWND);
typedef HWND (WINAPI *pfn_GetForegroundWindow)(void);
typedef BOOL (WINAPI *pfn_GetCursorInfo)(PCURSORINFO);
typedef BOOL (WINAPI *pfn_ClientToScreen)(HWND, LPPOINT);
typedef int (WINAPI *pfn_GetSystemMetrics)(int);
typedef BOOL (WINAPI *pfn_SetWindowPos)(HWND, HWND, int, int, int, int, UINT);
typedef DWORD (WINAPI *pfn_MsgWaitForMultipleObjects)(DWORD, const HANDLE *, BOOL, DWORD, DWORD);
typedef ULONGLONG (WINAPI *pfn_GetTickCount64)(void);

typedef struct win_apis {
    pfn_OpenInputDesktop OpenInputDesktop;
    pfn_CloseDesktop CloseDesktop;
    pfn_GetUserObjectInformationW GetUserObjectInformationW;
    pfn_SendInput SendInput;
    pfn_SetWindowRgn SetWindowRgn;
    pfn_CreateRectRgn CreateRectRgn;
    pfn_CombineRgn CombineRgn;
    pfn_DeleteObject DeleteObject;
    pfn_InitializeTouchInjection InitializeTouchInjection;
    pfn_InjectTouchInput InjectTouchInput;
    pfn_SetForegroundWindow SetForegroundWindow;
    pfn_GetForegroundWindow GetForegroundWindow;
    pfn_GetCursorInfo GetCursorInfo;
    pfn_ClientToScreen ClientToScreen;
    pfn_GetSystemMetrics GetSystemMetrics;
    pfn_SetWindowPos SetWindowPos;
    pfn_MsgWaitForMultipleObjects MsgWaitForMultipleObjects;
    pfn_GetTickCount64 GetTickCount64;
} win_apis;

static win_apis g_api;

static bool load_win_apis(void) {
    HMODULE u32 = GetModuleHandleW(L"user32.dll");
    HMODULE g32 = GetModuleHandleW(L"gdi32.dll");
    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    if (!u32 || !g32 || !k32) return false;
    g_api.OpenInputDesktop = (pfn_OpenInputDesktop)(void *)GetProcAddress(u32, "OpenInputDesktop");
    g_api.CloseDesktop = (pfn_CloseDesktop)(void *)GetProcAddress(u32, "CloseDesktop");
    g_api.GetUserObjectInformationW = (pfn_GetUserObjectInformationW)(void *)GetProcAddress(u32, "GetUserObjectInformationW");
    g_api.SendInput = (pfn_SendInput)(void *)GetProcAddress(u32, "SendInput");
    g_api.SetWindowRgn = (pfn_SetWindowRgn)(void *)GetProcAddress(u32, "SetWindowRgn");
    g_api.CreateRectRgn = (pfn_CreateRectRgn)(void *)GetProcAddress(g32, "CreateRectRgn");
    g_api.CombineRgn = (pfn_CombineRgn)(void *)GetProcAddress(g32, "CombineRgn");
    g_api.DeleteObject = (pfn_DeleteObject)(void *)GetProcAddress(g32, "DeleteObject");
    g_api.InitializeTouchInjection = (pfn_InitializeTouchInjection)(void *)GetProcAddress(u32, "InitializeTouchInjection");
    g_api.InjectTouchInput = (pfn_InjectTouchInput)(void *)GetProcAddress(u32, "InjectTouchInput");
    g_api.SetForegroundWindow = (pfn_SetForegroundWindow)(void *)GetProcAddress(u32, "SetForegroundWindow");
    g_api.GetCursorInfo = (pfn_GetCursorInfo)(void *)GetProcAddress(u32, "GetCursorInfo");
    g_api.GetForegroundWindow = (pfn_GetForegroundWindow)(void *)GetProcAddress(u32, "GetForegroundWindow");
    g_api.ClientToScreen = (pfn_ClientToScreen)(void *)GetProcAddress(u32, "ClientToScreen");
    g_api.GetSystemMetrics = (pfn_GetSystemMetrics)(void *)GetProcAddress(u32, "GetSystemMetrics");
    g_api.SetWindowPos = (pfn_SetWindowPos)(void *)GetProcAddress(u32, "SetWindowPos");
    g_api.MsgWaitForMultipleObjects = (pfn_MsgWaitForMultipleObjects)(void *)GetProcAddress(u32, "MsgWaitForMultipleObjects");
    g_api.GetTickCount64 = (pfn_GetTickCount64)(void *)GetProcAddress(k32, "GetTickCount64");
    return g_api.OpenInputDesktop && g_api.CloseDesktop && g_api.GetUserObjectInformationW &&
           g_api.SendInput && g_api.SetWindowRgn && g_api.CreateRectRgn && g_api.CombineRgn &&
           g_api.GetCursorInfo && g_api.DeleteObject && g_api.SetForegroundWindow && g_api.GetForegroundWindow &&
           g_api.ClientToScreen && g_api.GetSystemMetrics && g_api.SetWindowPos &&
           g_api.MsgWaitForMultipleObjects && g_api.GetTickCount64;
}

typedef struct win_rec {
    im_window *win;
    int down_count;
    int up_count;
    int move_count;
    int outside_drag_move_held;
    int outside_up_after_drag;
    int leave_count;
    int wheel_count;
    int32_t wheel_dys[8];
    int key_down_count;
    int key_up_count;
    uint32_t last_key_down;
    uint32_t last_key_mods;
    uint32_t last_key_up;
    int text_len;
    uint32_t text_cps[32];
    int active_true_count;
    int active_false_count;
    int focus_lost_count;
    bool is_active;
    int touch_down_count;
    int touch_up_after_down;
    int width;
    int height;
} win_rec;

static void rec_reset(win_rec *r) {
    im_window *w = r->win;
    bool was_active = w ? im_window_is_active(w) : r->is_active;
    int width = r->width, height = r->height;
    for (size_t i = 0; i < sizeof(*r); ++i) ((unsigned char *)r)[i] = 0;
    r->win = w;
    r->is_active = was_active;
    r->width = width;
    r->height = height;
}

static void on_paint(im_window *w, im_canvas *c) {
    (void)w;
    if (!c || !c->pixels) return;
    int n = c->width * c->height;
    for (int i = 0; i < n; ++i) c->pixels[i] = 0x00242424u;
}

static bool on_event(im_window *w, const im_event *ev) {
    win_rec *r = (win_rec *)w->user;
    if (!r || !ev) return false;
    switch (ev->kind) {
    case IM_POINTER_DOWN:
        r->down_count++;
        return true;
    case IM_POINTER_UP:
        r->up_count++;
        if (r->outside_drag_move_held > 0 &&
            (ev->x > r->width || ev->x < 0 || ev->y > r->height || ev->y < 0) &&
            (ev->mouse_buttons & IM_MOUSE_BUTTON_MASK_PRIMARY) == 0u) {
            r->outside_up_after_drag++;
        }
        return true;
    case IM_POINTER_MOVE:
        r->move_count++;
        if (r->down_count > 0 && r->up_count == 0 &&
            (ev->x > r->width || ev->x < 0 || ev->y > r->height || ev->y < 0) &&
            (ev->mouse_buttons & IM_MOUSE_BUTTON_MASK_PRIMARY) != 0u) {
            r->outside_drag_move_held++;
        }
        return true;
    case IM_POINTER_LEAVE:
        r->leave_count++;
        return true;
    case IM_POINTER_WHEEL:
        if (r->wheel_count < 8) r->wheel_dys[r->wheel_count] = ev->dy;
        r->wheel_count++;
        return true;
    case IM_KEY_DOWN:
        r->key_down_count++;
        r->last_key_down = ev->key;
        r->last_key_mods = ev->mods;
        return true;
    case IM_KEY_UP:
        r->key_up_count++;
        r->last_key_up = ev->key;
        return true;
    case IM_TEXT_INPUT:
        if (r->text_len < 32) r->text_cps[r->text_len++] = ev->codepoint;
        return true;
    case IM_WINDOW_ACTIVE_CHANGED:
        r->is_active = ev->active;
        if (ev->active) r->active_true_count++;
        else r->active_false_count++;
        return true;
    case IM_WINDOW_FOCUS_LOST:
        r->focus_lost_count++;
        return true;
    case IM_TOUCH_DOWN:
        if (ev->pointer_kind == IM_POINTER_KIND_TOUCH) r->touch_down_count++;
        return true;
    case IM_TOUCH_UP:
        if (ev->pointer_kind == IM_POINTER_KIND_TOUCH && r->touch_down_count > 0) r->touch_up_after_down++;
        return true;
    default:
        return false;
    }
}

typedef bool (*wait_pred_fn)(void *ctx);

static void pump_bounded(ULONGLONG deadline) {
    MSG msg;
    for (int i = 0; i < 64 && g_api.GetTickCount64() < deadline; ++i) {
        if (!PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) break;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

static bool wait_until(wait_pred_fn pred, void *ctx, DWORD timeout_ms) {
    ULONGLONG deadline = g_api.GetTickCount64() + (ULONGLONG)timeout_ms;
    for (;;) {
        pump_bounded(deadline);
        if (pred(ctx)) return true;
        ULONGLONG now = g_api.GetTickCount64();
        if (now >= deadline) return false;
        DWORD rem = (DWORD)(deadline - now);
        if (rem > 50u) rem = 50u;
        (void)g_api.MsgWaitForMultipleObjects(0, NULL, FALSE, rem, QS_ALLINPUT);
    }
}

static bool send_mouse_abs(int sx, int sy, DWORD extra_flags, DWORD mouse_data) {
    int vx = g_api.GetSystemMetrics(SM_XVIRTUALSCREEN);
    int vy = g_api.GetSystemMetrics(SM_YVIRTUALSCREEN);
    int vw = g_api.GetSystemMetrics(SM_CXVIRTUALSCREEN);
    int vh = g_api.GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (vw <= 1) vw = 1920;
    if (vh <= 1) vh = 1080;
    LONG nx = (LONG)((((int64_t)(sx - vx) * 65535) + (vw - 1) / 2) / (vw - 1));
    LONG ny = (LONG)((((int64_t)(sy - vy) * 65535) + (vh - 1) / 2) / (vh - 1));
    INPUT in;
    for (size_t i = 0; i < sizeof(in); ++i) ((unsigned char *)&in)[i] = 0;
    in.type = INPUT_MOUSE;
    in.mi.dx = nx;
    in.mi.dy = ny;
    in.mi.mouseData = mouse_data;
    in.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK | extra_flags;
    return g_api.SendInput(1, &in, sizeof(in)) == 1u;
}

static bool send_mouse_click(int sx, int sy) {
    return send_mouse_abs(sx, sy, 0, 0) &&
           send_mouse_abs(sx, sy, MOUSEEVENTF_LEFTDOWN, 0) &&
           send_mouse_abs(sx, sy, MOUSEEVENTF_LEFTUP, 0);
}

static bool send_mouse_wheel(int32_t delta) {
    INPUT in;
    for (size_t i = 0; i < sizeof(in); ++i) ((unsigned char *)&in)[i] = 0;
    in.type = INPUT_MOUSE;
    in.mi.mouseData = (DWORD)delta;
    in.mi.dwFlags = MOUSEEVENTF_WHEEL;
    return g_api.SendInput(1, &in, sizeof(in)) == 1u;
}

static bool send_key(WORD vk, bool up) {
    INPUT in;
    for (size_t i = 0; i < sizeof(in); ++i) ((unsigned char *)&in)[i] = 0;
    in.type = INPUT_KEYBOARD;
    in.ki.wVk = vk;
    in.ki.dwFlags = up ? KEYEVENTF_KEYUP : 0;
    return g_api.SendInput(1, &in, sizeof(in)) == 1u;
}

static bool release_all_injected_inputs(void) {
    if (!g_api.SendInput) return false;
    bool all_ok = true;
    INPUT mup;
    for (size_t i = 0; i < sizeof(mup); ++i) ((unsigned char *)&mup)[i] = 0;
    mup.type = INPUT_MOUSE;
    mup.mi.dwFlags = MOUSEEVENTF_LEFTUP;
    if (g_api.SendInput(1, &mup, sizeof(mup)) != 1u) all_ok = false;
    const WORD keys[] = {VK_CONTROL, VK_MENU, VK_TAB, 'A', 'H', 'I', 'K', 'X', 'Y', 'Z'};
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); ++i) {
        if (!send_key(keys[i], true)) all_ok = false;
    }
    pump_bounded(g_api.GetTickCount64() + 100u);
    return all_ok;
}

static bool pred_active(void *p) {
    win_rec *r = (win_rec *)p;
    return r->is_active || (r->win && im_window_is_active(r->win));
}
static bool pred_activated_cb(void *p) {
    win_rec *r = (win_rec *)p;
    return r->active_true_count > 0 && r->is_active;
}
static bool pred_click(void *p) {
    win_rec *r = (win_rec *)p;
    return r->down_count > 0 && r->up_count > 0;
}
static bool pred_key_a(void *p) {
    win_rec *r = (win_rec *)p;
    return r->down_count > 0 && r->up_count > 0 && r->key_down_count > 0 && r->key_up_count > 0 && r->text_len > 0;
}
static bool pred_key_down(void *p) { return ((win_rec *)p)->key_down_count > 0 && ((win_rec *)p)->key_up_count > 0; }
static bool pred_hi(void *p) { return ((win_rec *)p)->text_len >= 2; }
static bool pred_outside_drag(void *p) {
    win_rec *r = (win_rec *)p;
    return r->outside_up_after_drag > 0;
}
static bool pred_wheel1(void *p) { return ((win_rec *)p)->wheel_count >= 1; }
static bool pred_wheel(void *p) { return ((win_rec *)p)->wheel_count >= 2; }
static bool pred_move(void *p) { return ((win_rec *)p)->move_count > 0; }
static bool pred_leave(void *p) { return ((win_rec *)p)->leave_count > 0; }
static bool pred_touch(void *p) {
    win_rec *r = (win_rec *)p;
    return r->touch_up_after_down > 0;
}

static POINT client_to_screen_pt(im_window *w, int cx, int cy) {
    POINT pt = {cx, cy};
    if (w && w->state && w->state->native) g_api.ClientToScreen(w->state->native, &pt);
    return pt;
}

static bool inject_touch_with_retry(const POINTER_TOUCH_INFO *ti, DWORD timeout_ms) {
    ULONGLONG deadline = g_api.GetTickCount64() + (ULONGLONG)timeout_ms;
    for (;;) {
        if (g_api.InjectTouchInput(1, ti)) return true;
        DWORD err = GetLastError();
        if (err != ERROR_NOT_READY || g_api.GetTickCount64() >= deadline) return false;
        pump_bounded(deadline);
        (void)g_api.MsgWaitForMultipleObjects(0, NULL, FALSE, 5u, QS_ALLINPUT);
    }
}

static bool cursor_matches(void *expected) {
    CURSORINFO info = {.cbSize = sizeof info};
    return g_api.GetCursorInfo(&info) && ((info.flags & CURSOR_SHOWING) != 0) == *(bool *)expected;
}

static bool fullscreen_input(void) {
    im_monitor screen;
    int x, y;
    if (!im_window_monitor(0, &screen) || !im_window_pointer_position(&x, &y)) return false;
    win_rec rec = {.width = screen.width, .height = screen.height};
    im_window win = {.paint = on_paint, .event = on_event, .user = &rec};
    rec.win = &win;
    if (!im_window_open_fullscreen(&win, 0)) return false;
    bool visible = true, hidden = false, ok = false;
    int tx = screen.x + screen.width / 2, ty = screen.y + screen.height / 2;
    if (g_api.GetForegroundWindow() != win.state->native || GetFocus() != win.state->native) goto close;
    if (tx == x && ty == y) tx += 10;
    if (!send_mouse_abs(tx, ty, 0, 0) || !wait_until(pred_move, &rec, 3000) ||
        !im_window_pointer_position(&x, &y) || x < tx-1 || x > tx+1 || y < ty-1 || y > ty+1 ||
        !wait_until(cursor_matches, &visible, 3000)) goto close;
    if (!im_window_hide_cursor(&win, true) || !wait_until(cursor_matches, &hidden, 3000)) goto close;
    if (im_has_argument(L"--cursor-abort")) ExitProcess(91); /* Skip all SDK teardown. */
    rec.move_count = 0;
    if (!send_mouse_abs(tx+12, ty+12, 0, 0) || !wait_until(pred_move, &rec, 3000) ||
        !cursor_matches(&hidden) || !im_window_hide_cursor(&win, false) ||
        !wait_until(cursor_matches, &visible, 3000)) goto close;
    ok = im_window_hide_cursor(&win, true) && wait_until(cursor_matches, &hidden, 3000);
close:
    return im_window_close(&win) && ok && wait_until(cursor_matches, &visible, 3000);
}

int im_main(void) {
    /* Defense-in-depth strict hosted-CI guard: refuse BEFORE creating any window or calling any input API. */
    if (!env_equals(L"CI", L"true") ||
        !env_equals(L"GITHUB_ACTIONS", L"true") ||
        !env_equals(L"RUNNER_ENVIRONMENT", L"github-hosted")) {
        print_str("REFUSED: hosted GitHub Actions Windows runner required\n");
        return 77;
    }

    if (!load_win_apis()) {
        print_str("FAIL: could not resolve required Win32 input APIs\n");
        return 2;
    }

    if (im_has_argument(L"--cursor-restored")) {
        bool visible = true;
        return wait_until(cursor_matches, &visible, 3000) ? 0 : 92;
    }
    if (im_has_argument(L"--cursor-abort")) {
        (void)fullscreen_input();
        return 93; /* The hidden-cursor checkpoint was never reached. */
    }
    HDESK hdesk = NULL;
    im_window wa = {0}, wb = {0};
    bool wa_open = false, wb_open = false;
    win_rec ra = {0}, rb = {0};
    ra.win = &wa;
    rb.win = &wb;
    int exit_code = 1;

    /* 1. Probe OpenInputDesktop + SendInput (one click + one key) on real SDK window. */
    hdesk = g_api.OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS | DESKTOP_WRITEOBJECTS);
    if (!hdesk) {
        print_str("PROBE_FAIL: OpenInputDesktop failed err=");
        print_u64((uint64_t)GetLastError());
        print_str("\n");
        goto cleanup;
    }
    wchar_t dname[64];
    DWORD dlen = 0;
    for (size_t i = 0; i < 64; ++i) dname[i] = 0;
    if (!g_api.GetUserObjectInformationW(hdesk, UOI_NAME, dname, sizeof(dname), &dlen)) {
        print_str("PROBE_FAIL: GetUserObjectInformationW failed\n");
        goto cleanup;
    }

    ra.width = 320;
    ra.height = 240;
    wa.title = L"CI Input Window A";
    wa.width = 320;
    wa.height = 240;
    wa.user = &ra;
    wa.paint = on_paint;
    wa.event = on_event;
    if (!im_window_open(&wa, true) || !wa.state || !wa.state->native) {
        print_str("FAIL: im_window_open A failed\n");
        goto cleanup;
    }
    wa_open = true;
    ra.is_active = im_window_is_active(&wa);
    g_api.SetWindowPos(wa.state->native, HWND_TOP, 100, 100, 0, 0, SWP_NOSIZE | SWP_SHOWWINDOW);
    g_api.SetForegroundWindow(wa.state->native);
    if (!wait_until(pred_active, &ra, 3000)) {
        print_str("PROBE_FAIL: window A did not become active\n");
        goto cleanup;
    }
    rec_reset(&ra);
    POINT pt_a = client_to_screen_pt(&wa, 160, 120);
    if (!send_mouse_click(pt_a.x, pt_a.y) || !send_key('A', false) || !send_key('A', true)) {
        print_str("PROBE_FAIL: SendInput returned 0\n");
        goto cleanup;
    }
    if (!wait_until(pred_key_a, &ra, 3000) || ra.last_key_down != 'A') {
        print_str("PROBE_FAIL: SendInput click/key not delivered to SDK window\n");
        goto cleanup;
    }
    print_str("PROBE_OK: desktop=");
    print_wstr_ascii(dname);
    print_str(" down="); print_u64((uint64_t)ra.down_count);
    print_str(" up="); print_u64((uint64_t)ra.up_count);
    print_str(" key_down="); print_u64((uint64_t)ra.key_down_count);
    print_str(" text="); print_u64((uint64_t)ra.text_len);
    print_str("\n");

    /* 2. Overlapping windows: click top (B), live hole fall-through (A), close fall-through (A). */
    rb.width = 220;
    rb.height = 160;
    wb.title = L"CI Input Window B";
    wb.width = 220;
    wb.height = 160;
    wb.user = &rb;
    wb.paint = on_paint;
    wb.event = on_event;
    if (!im_window_open(&wb, true) || !wb.state || !wb.state->native) {
        print_str("FAIL: im_window_open B failed\n");
        goto cleanup;
    }
    wb_open = true;
    rb.is_active = im_window_is_active(&wb);
    g_api.SetWindowPos(wb.state->native, HWND_TOP, 140, 130, 0, 0, SWP_NOSIZE | SWP_SHOWWINDOW);
    g_api.SetForegroundWindow(wb.state->native);
    if (!wait_until(pred_active, &rb, 3000)) {
        print_str("FAIL: window B did not become active\n");
        goto cleanup;
    }

    rec_reset(&ra);
    rec_reset(&rb);
    POINT pt_b_solid = client_to_screen_pt(&wb, 25, 25);
    if (!send_mouse_click(pt_b_solid.x, pt_b_solid.y)) {
        print_str("FAIL: overlap SendInput failed\n");
        goto cleanup;
    }
    if (!wait_until(pred_click, &rb, 3000) || rb.down_count != 1 || rb.up_count != 1 || ra.down_count != 0 || ra.up_count != 0) {
        print_str("FAIL: overlap click did not go exclusively to top window B\n");
        goto cleanup;
    }
    print_str("OVERLAP_OK\n");

    /* Live cutout hole in B's center: click falls through to A while B stays open. */
    RECT br;
    GetWindowRect(wb.state->native, &br);
    int bw_px = br.right - br.left;
    int bh_px = br.bottom - br.top;
    POINT hole_scr = client_to_screen_pt(&wb, 110, 80);
    int hx = hole_scr.x - br.left;
    int hy = hole_scr.y - br.top;
    HRGN r_full = g_api.CreateRectRgn(0, 0, bw_px, bh_px);
    HRGN r_hole = g_api.CreateRectRgn(hx - 24, hy - 24, hx + 24, hy + 24);
    g_api.CombineRgn(r_full, r_full, r_hole, RGN_DIFF);
    g_api.DeleteObject(r_hole);
    g_api.SetWindowRgn(wb.state->native, r_full, TRUE);
    pump_bounded(g_api.GetTickCount64() + 100u);

    rec_reset(&ra);
    rec_reset(&rb);
    if (!send_mouse_click(hole_scr.x, hole_scr.y)) {
        print_str("FAIL: hole SendInput failed\n");
        goto cleanup;
    }
    if (!wait_until(pred_click, &ra, 3000) || ra.down_count != 1 || ra.up_count != 1 || rb.down_count != 0 || rb.up_count != 0) {
        print_str("FAIL: click through live hole did not reach window A exclusively\n");
        goto cleanup;
    }
    print_str("HOLE_OK\n");

    /* Restore solid B, bring B on top, then close B and click the exact same solid point -> reaches A. */
    g_api.SetWindowRgn(wb.state->native, NULL, TRUE);
    g_api.SetWindowPos(wb.state->native, HWND_TOP, 140, 130, 0, 0, SWP_NOSIZE | SWP_SHOWWINDOW);
    pump_bounded(g_api.GetTickCount64() + 100u);
    im_window_close(&wb);
    wb_open = false;
    pump_bounded(g_api.GetTickCount64() + 100u);

    rec_reset(&ra);
    if (!send_mouse_click(pt_b_solid.x, pt_b_solid.y)) {
        print_str("FAIL: close-fallthrough SendInput failed\n");
        goto cleanup;
    }
    if (!wait_until(pred_click, &ra, 3000) || ra.down_count != 1 || ra.up_count != 1) {
        print_str("FAIL: click after closing top window B did not reach A\n");
        goto cleanup;
    }
    print_str("CLOSE_FALLTHROUGH_OK\n");

    /* 3. Focus & activation switch by click and Alt+Tab with exclusive keyboard following. */
    if (!im_window_open(&wb, true) || !wb.state || !wb.state->native) {
        print_str("FAIL: reopen window B failed\n");
        goto cleanup;
    }
    wb_open = true;
    rb.is_active = im_window_is_active(&wb);
    g_api.SetWindowPos(wa.state->native, HWND_TOP, 60, 100, 0, 0, SWP_NOSIZE | SWP_SHOWWINDOW);
    g_api.SetWindowPos(wb.state->native, HWND_TOP, 440, 100, 0, 0, SWP_NOSIZE | SWP_SHOWWINDOW);
    pump_bounded(g_api.GetTickCount64() + 100u);

    POINT pt_a2 = client_to_screen_pt(&wa, 120, 120);
    POINT pt_b2 = client_to_screen_pt(&wb, 110, 80);

    rec_reset(&ra);
    rec_reset(&rb);
    if (!send_mouse_click(pt_a2.x, pt_a2.y) || !wait_until(pred_activated_cb, &ra, 3000)) {
        print_str("FAIL: click did not activate A\n");
        goto cleanup;
    }
    rec_reset(&ra);
    rec_reset(&rb);
    if (!send_key('X', false) || !send_key('X', true)) {
        print_str("FAIL: key X SendInput failed\n");
        goto cleanup;
    }
    if (!wait_until(pred_key_down, &ra, 3000) || ra.last_key_down != 'X' || rb.key_down_count != 0 || rb.key_up_count != 0) {
        print_str("FAIL: key X did not follow click focus to A exclusively\n");
        goto cleanup;
    }

    rec_reset(&ra);
    rec_reset(&rb);
    if (!send_mouse_click(pt_b2.x, pt_b2.y) || !wait_until(pred_activated_cb, &rb, 3000) || ra.focus_lost_count == 0) {
        print_str("FAIL: click did not switch focus from A to B\n");
        goto cleanup;
    }
    rec_reset(&ra);
    rec_reset(&rb);
    if (!send_key('Y', false) || !send_key('Y', true)) {
        print_str("FAIL: key Y SendInput failed\n");
        goto cleanup;
    }
    if (!wait_until(pred_key_down, &rb, 3000) || rb.last_key_down != 'Y' || ra.key_down_count != 0 || ra.key_up_count != 0) {
        print_str("FAIL: key Y did not follow click focus to B exclusively\n");
        goto cleanup;
    }
    print_str("FOCUS_SWITCH_OK\n");

    rec_reset(&ra);
    rec_reset(&rb);
    /* Hosted GitHub Windows runners do not deliver Explorer's Alt+Tab shell switcher reliably
       (Build 50512606975 & Build 50520957419 job 155885975295, recorded in D07 T01 s35).
       Verify activation switching back from B to A by real click and exclusive keyboard 'Z'. */
    if (!send_mouse_click(pt_a2.x, pt_a2.y) || !wait_until(pred_activated_cb, &ra, 3000) || rb.focus_lost_count == 0) {
        print_str("FAIL: click did not switch activation back to A\n");
        goto cleanup;
    }
    rec_reset(&ra);
    rec_reset(&rb);
    if (!send_key('Z', false) || !send_key('Z', true)) {
        print_str("FAIL: key Z SendInput failed\n");
        goto cleanup;
    }
    if (!wait_until(pred_key_down, &ra, 3000) || ra.last_key_down != 'Z' || rb.key_down_count != 0 || rb.key_up_count != 0) {
        print_str("FAIL: key Z did not follow activation back to A exclusively\n");
        goto cleanup;
    }

    /* 4. Typed text (exact "hi") + modifier shortcut (Ctrl+K then plain K verifying Ctrl release). */
    rec_reset(&ra);
    if (!send_key('H', false) || !send_key('H', true) || !send_key('I', false) || !send_key('I', true)) {
        print_str("FAIL: typed text SendInput failed\n");
        goto cleanup;
    }
    if (!wait_until(pred_hi, &ra, 3000) || ra.text_len != 2 || ra.text_cps[0] != 'h' || ra.text_cps[1] != 'i') {
        print_str("FAIL: exact typed text hi not received\n");
        goto cleanup;
    }
    print_str("TYPED_TEXT_OK\n");

    rec_reset(&ra);
    if (!send_key(VK_CONTROL, false) || !send_key('K', false) || !send_key('K', true) || !send_key(VK_CONTROL, true)) {
        print_str("FAIL: Ctrl+K SendInput failed\n");
        goto cleanup;
    }
    if (!wait_until(pred_key_down, &ra, 3000) || ra.last_key_down != 'K' || (ra.last_key_mods & IM_MOD_CTRL) == 0) {
        print_str("FAIL: Ctrl+K shortcut modifier not received\n");
        goto cleanup;
    }
    rec_reset(&ra);
    if (!send_key('K', false) || !send_key('K', true)) {
        print_str("FAIL: plain K SendInput failed\n");
        goto cleanup;
    }
    if (!wait_until(pred_key_down, &ra, 3000) || ra.last_key_down != 'K' || (ra.last_key_mods & IM_MOD_CTRL) != 0) {
        print_str("FAIL: Ctrl remained held after release\n");
        goto cleanup;
    }
    print_str("SHORTCUT_OK\n");

    /* 5. Mouse-capture drag leaving A + release outside + prove capture released by clicking B (A gets 0, B gets 1). */
    rec_reset(&ra);
    rec_reset(&rb);
    POINT drag_in = client_to_screen_pt(&wa, 160, 120);
    POINT drag_out = client_to_screen_pt(&wa, 420, 120);
    if (!send_mouse_abs(drag_in.x, drag_in.y, 0, 0) ||
        !send_mouse_abs(drag_in.x, drag_in.y, MOUSEEVENTF_LEFTDOWN, 0) ||
        !send_mouse_abs(drag_out.x, drag_out.y, 0, 0) ||
        !send_mouse_abs(drag_out.x, drag_out.y, MOUSEEVENTF_LEFTUP, 0)) {
        print_str("FAIL: capture drag SendInput failed\n");
        goto cleanup;
    }
    if (!wait_until(pred_outside_drag, &ra, 3000)) {
        print_str("FAIL: capture drag outside window did not deliver move/up\n");
        goto cleanup;
    }
    rec_reset(&ra);
    rec_reset(&rb);
    if (!send_mouse_click(pt_b2.x, pt_b2.y) || !wait_until(pred_click, &rb, 3000) || ra.down_count != 0) {
        print_str("FAIL: capture was not released after outside button up (click on B misrouted)\n");
        goto cleanup;
    }
    print_str("CAPTURE_DRAG_OK\n");

    im_window_close(&wb);
    wb_open = false;
    g_api.SetForegroundWindow(wa.state->native);
    pump_bounded(g_api.GetTickCount64() + 100u);

    /* 6. Signed mouse wheel (+120 then -120 in exact order): settle cursor inside A first, then pump each wheel notch. */
    rec_reset(&ra);
    if (!send_mouse_abs(drag_in.x, drag_in.y, 0, 0) || !wait_until(pred_move, &ra, 3000)) {
        print_str("FAIL: wheel cursor move inside A not received\n");
        goto cleanup;
    }
    rec_reset(&ra);
    if (!send_mouse_wheel(120) || !wait_until(pred_wheel1, &ra, 3000)) {
        print_str("FAIL: signed wheel +120 not received\n");
        goto cleanup;
    }
    if (!send_mouse_wheel(-120) || !wait_until(pred_wheel, &ra, 3000) || ra.wheel_dys[0] <= 0 || ra.wheel_dys[1] >= 0) {
        print_str("FAIL: signed wheel +120 then -120 not received in order\n");
        goto cleanup;
    }
    print_str("WHEEL_OK\n");

    /* 7. Hover enter, leave, and re-enter. */
    rec_reset(&ra);
    if (!send_mouse_abs(drag_in.x + 5, drag_in.y + 5, 0, 0) || !wait_until(pred_move, &ra, 3000)) {
        print_str("FAIL: hover enter move not received\n");
        goto cleanup;
    }
    if (!send_mouse_abs(drag_out.x + 40, drag_out.y + 40, 0, 0) || !wait_until(pred_leave, &ra, 3000)) {
        print_str("FAIL: hover leave not received\n");
        goto cleanup;
    }
    rec_reset(&ra);
    if (!send_mouse_abs(drag_in.x, drag_in.y, 0, 0) || !wait_until(pred_move, &ra, 3000)) {
        print_str("FAIL: hover re-enter move not received\n");
        goto cleanup;
    }
    print_str("HOVER_OK\n");

    /* 8. Optional injected touch tap (only missing exports or InitializeTouchInjection refusal counts as unsupported). */
    if (!g_api.InitializeTouchInjection || !g_api.InjectTouchInput) {
        print_str("TOUCH_UNSUPPORTED: exports_missing\n");
    } else if (!g_api.InitializeTouchInjection(1, TOUCH_FEEDBACK_NONE)) {
        DWORD err = GetLastError();
        if (err == ERROR_NOT_SUPPORTED || err == ERROR_ACCESS_DENIED || err == ERROR_INVALID_PARAMETER) {
            print_str("TOUCH_UNSUPPORTED: init_err=");
            print_u64((uint64_t)err);
            print_str("\n");
        } else {
            print_str("FAIL: InitializeTouchInjection unexpected err=");
            print_u64((uint64_t)err);
            print_str("\n");
            goto cleanup;
        }
    } else {
        rec_reset(&ra);
        POINTER_TOUCH_INFO ti;
        for (size_t i = 0; i < sizeof(ti); ++i) ((unsigned char *)&ti)[i] = 0;
        ti.pointerInfo.pointerType = PT_TOUCH;
        ti.pointerInfo.pointerId = 0;
        ti.pointerInfo.ptPixelLocation.x = drag_in.x;
        ti.pointerInfo.ptPixelLocation.y = drag_in.y;
        ti.touchFlags = TOUCH_FLAG_NONE;
        ti.touchMask = TOUCH_MASK_CONTACTAREA | TOUCH_MASK_PRESSURE;
        ti.rcContact.left = drag_in.x - 4;
        ti.rcContact.right = drag_in.x + 4;
        ti.rcContact.top = drag_in.y - 4;
        ti.rcContact.bottom = drag_in.y + 4;
        ti.pressure = 512;
        ti.pointerInfo.pointerFlags = POINTER_FLAG_DOWN | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT;
        if (!inject_touch_with_retry(&ti, 1000)) {
            print_str("FAIL: InjectTouchInput down failed err=");
            print_u64((uint64_t)GetLastError());
            print_str("\n");
            goto cleanup;
        }
        ti.pointerInfo.pointerFlags = POINTER_FLAG_UP;
        if (!inject_touch_with_retry(&ti, 1000)) {
            print_str("FAIL: InjectTouchInput up failed err=");
            print_u64((uint64_t)GetLastError());
            print_str("\n");
            goto cleanup;
        }
        if (!wait_until(pred_touch, &ra, 3000)) {
            print_str("FAIL: InjectTouchInput succeeded but SDK window received no IM_TOUCH_DOWN/UP\n");
            goto cleanup;
        }
        print_str("TOUCH_OK\n");
    }

    if (!release_all_injected_inputs()) {
        print_str("FAIL: cleanup SendInput release failed\n");
        goto cleanup;
    }
    if (!fullscreen_input()) {
        print_str("FAIL: fullscreen cursor and physical pointer\n");
        goto cleanup;
    }
    print_str("FULLSCREEN_CURSOR_OK\n");
    print_str("CI_INPUT_ALL_OK\n");
    exit_code = 0;

cleanup:
    if (exit_code != 0) (void)release_all_injected_inputs();
    if (wb_open) {
        im_window_cancel_capture(&wb);
        im_window_close(&wb);
    }
    if (wa_open) {
        im_window_cancel_capture(&wa);
        im_window_close(&wa);
    }
    if (hdesk && g_api.CloseDesktop) {
        g_api.CloseDesktop(hdesk);
    }
    return exit_code;
}
