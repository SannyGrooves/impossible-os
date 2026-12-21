/* D07 T01 s4: Windows pointer receiver (touch, pen, high-res wheel/touchpad) and portable gesture/inertia tests. */
#include <impossible/pointer.h>
#include <impossible/win_host.h>
#include <impossible/window.h>
#include "../../src/window_state.h"
#include "gesture.h"
#include "input.h"
#include "layout.h"
#include "tree.h"
#include <windows.h>

#define WM_POINTERUPDATE_T         0x0245u
#define WM_POINTERDOWN_T           0x0246u
#define WM_POINTERUP_T             0x0247u
#define WM_POINTERCAPTURECHANGED_T 0x024Cu
#define WM_POINTERWHEEL_T          0x024Eu
#define WM_POINTERHWHEEL_T         0x024Fu

static void *raw_alloc(void *ctx, size_t n) {
    (void)ctx;
    return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, n ? n : 1u);
}

static void *raw_realloc(void *ctx, void *p, size_t old_n, size_t new_n) {
    (void)ctx;
    (void)old_n;
    if (!p) return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, new_n ? new_n : 1u);
    return HeapReAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, p, new_n ? new_n : 1u);
}

static void raw_free(void *ctx, void *p, size_t n) {
    (void)ctx;
    (void)n;
    if (p) HeapFree(GetProcessHeap(), 0, p);
}

static void put_s(const char *s) {
    DWORD n = 0;
    while (s[n]) n++;
    DWORD wr = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, n, &wr, NULL);
}

static void put_i64(int64_t v) {
    char buf[32];
    int i = 0;
    if (v < 0) {
        put_s("-");
        v = -v;
    }
    if (v == 0) {
        put_s("0");
        return;
    }
    while (v > 0 && i < 31) {
        buf[i++] = (char)('0' + (v % 10));
        v /= 10;
    }
    while (i > 0) {
        char c[2] = { buf[--i], 0 };
        put_s(c);
    }
}

/* Mock pointer query seam for deterministic touch, pen, and timestamp replay. */
typedef struct mock_ptr_table {
    im_win_pointer_sample samples[8];
    int count;
    uint32_t clock_ms;
} mock_ptr_table;

static bool mock_query_ptr(void *user, uint32_t pointer_id, im_win_pointer_sample *out) {
    mock_ptr_table *t = (mock_ptr_table *)user;
    for (int i = 0; i < t->count; i++) {
        if (t->samples[i].pointer_id == pointer_id) {
            *out = t->samples[i];
            return true;
        }
    }
    return false;
}

static bool mock_s2c(void *user, void *hwnd, int32_t *x, int32_t *y) {
    (void)user;
    (void)hwnd;
    (void)x;
    (void)y;
    return true;
}

static uint32_t mock_now(void *user) {
    return ((mock_ptr_table *)user)->clock_ms;
}

typedef struct win_rec {
    im_event events[32];
    int count;
    int mouse_events;
} win_rec;

static void dummy_paint(im_window *w, im_canvas *c) {
    (void)w;
    (void)c;
}

static bool rec_win_event(im_window *w, const im_event *ev) {
    win_rec *r = (win_rec *)w->user;
    if (ev->kind == IM_POINTER_DOWN || ev->kind == IM_POINTER_UP || ev->kind == IM_POINTER_MOVE) {
        r->mouse_events++;
    }
    if (r->count < 32) r->events[r->count++] = *ev;
    return false;
}

static void dummy_popup_paint(im_popup_handle p, void *user, im_canvas *c) {
    (void)p;
    (void)user;
    (void)c;
}

static bool rec_popup_event(im_popup_handle p, void *user, const im_event *ev) {
    (void)p;
    win_rec *r = (win_rec *)user;
    if (ev->kind == IM_POINTER_DOWN || ev->kind == IM_POINTER_UP || ev->kind == IM_POINTER_MOVE) {
        r->mouse_events++;
    }
    if (r->count < 32) r->events[r->count++] = *ev;
    return false;
}

typedef struct pen_ctrl_ctx {
    int seen;
    im_input_event last;
} pen_ctrl_ctx;

static bool pen_ctrl_handler(im_routed_event *ev, void *ctx) {
    pen_ctrl_ctx *pc = (pen_ctrl_ctx *)ctx;
    if (ev->current_target == ev->original_target) {
        pc->seen++;
        pc->last = ev->input;
    }
    return false;
}

typedef struct gest_log {
    im_gesture_event items[64];
    int count;
} gest_log;

static void on_gest(const im_gesture_event *ev, void *ctx) {
    gest_log *g = (gest_log *)ctx;
    if (g->count < 64) g->items[g->count++] = *ev;
}

typedef struct destroy_on_tap_ctx {
    im_tree *tree;
    im_node *parent;
    im_node *target;
    int fired;
} destroy_on_tap_ctx;

static void on_gest_destroy_target(const im_gesture_event *ev, void *ctx) {
    destroy_on_tap_ctx *dc = (destroy_on_tap_ctx *)ctx;
    if (ev->kind == IM_GESTURE_TAP && dc->target) {
        dc->fired++;
        im_tree_remove_child(dc->tree, dc->parent, dc->target);
        im_tree_destroy_subtree(dc->tree, dc->target);
        dc->target = NULL;
    }
}

typedef struct custom_drag_ctx {
    int down_seen;
    int move_seen;
    im_fixed last_lx;
    im_fixed last_ly;
} custom_drag_ctx;

static bool custom_drag_handler(im_routed_event *ev, void *ctx) {
    custom_drag_ctx *cd = (custom_drag_ctx *)ctx;
    if (ev->current_target != ev->original_target) return false;
    if (ev->input.kind == IM_INPUT_POINTER_DOWN) {
        cd->down_seen++;
        return true; /* consume PointerDown like a slider or drawing canvas */
    }
    if (ev->input.kind == IM_INPUT_POINTER_MOVE) {
        cd->move_seen++;
        cd->last_lx = ev->local_x;
        cd->last_ly = ev->local_y;
        return true;
    }
    return false;
}

typedef struct mock_frame_sched {
    int count;
    uint32_t last_delay;
} mock_frame_sched;

static bool mock_req_frame(void *ctx, uint32_t delay_ms) {
    mock_frame_sched *s = (mock_frame_sched *)ctx;
    s->count++;
    s->last_delay = delay_ms;
    return true;
}

static bool fail_pen_query_ptr(void *user, uint32_t pointer_id, im_win_pointer_sample *out) {
    (void)user;
    (void)pointer_id;
    out->kind = IM_POINTER_KIND_PEN;
    return false;
}

static int parse_i64_w(const wchar_t **pp, int64_t *out) {
    const wchar_t *p = *pp;
    while (*p == L' ' || *p == L'\t') p++;
    if (!*p) return 0;
    int neg = 0;
    if (*p == L'-') { neg = 1; p++; }
    if (*p < L'0' || *p > L'9') return 0;
    int64_t v = 0;
    while (*p >= L'0' && *p <= L'9') {
        v = v * 10 + (int64_t)(*p - L'0');
        p++;
    }
    *out = neg ? -v : v;
    *pp = p;
    return 1;
}

static int run_probe_inertia(void) {
    /* Print 10 instants of free-scroll inertia and over-scroll bounce for live WinUI comparison.
       Optional args after --probe-inertia: <start_fixed> <vel_fixed> <min_fixed> <max_fixed> <t0..t9>. */
    im_fixed start_pos = 0;
    im_fixed vel = 1200 * IM_ONE;
    im_fixed min_off = 0;
    im_fixed max_off = 2000 * IM_ONE;
    uint32_t times[10] = { 0u, 50u, 100u, 150u, 200u, 300u, 400u, 500u, 700u, 900u };

    const wchar_t *cmd = GetCommandLineW();
    const wchar_t *p = cmd;
    while (*p) {
        if (p[0] == L'-' && p[1] == L'-' && p[2] == L'p' && p[3] == L'r' && p[4] == L'o' &&
            p[5] == L'b' && p[6] == L'e' && p[7] == L'-' && p[8] == L'i' && p[9] == L'n' &&
            p[10] == L'e' && p[11] == L'r' && p[12] == L't' && p[13] == L'i' && p[14] == L'a') {
            p += 15;
            int64_t vals[14];
            int n = 0;
            while (n < 14 && parse_i64_w(&p, &vals[n])) n++;
            if (n == 14) {
                start_pos = (im_fixed)vals[0];
                vel = (im_fixed)vals[1];
                min_off = (im_fixed)vals[2];
                max_off = (im_fixed)vals[3];
                for (int i = 0; i < 10; i++) times[i] = (uint32_t)vals[4 + i];
            }
            break;
        }
        p++;
    }

    im_scroll_inertia free_in;
    im_scroll_inertia_start(&free_in, start_pos, vel, min_off, max_off, 0u);
    put_s("FREE");
    for (int i = 0; i < 10; i++) {
        im_fixed stepped = free_in.pos;
        (void)im_scroll_inertia_step(&free_in, times[i], &stepped);
        put_s(" ");
        put_i64(stepped);
    }
    put_s("\n");

    im_scroll_inertia bounce_in;
    im_scroll_inertia_start(&bounce_in, 1950 * IM_ONE, 1500 * IM_ONE, 0, 2000 * IM_ONE, 0u);
    put_s("BOUNCE");
    for (int i = 0; i < 10; i++) {
        put_s(" ");
        put_i64(im_scroll_inertia_eval_at(&bounce_in, times[i]));
    }
    put_s("\n");
    return 0;
}

static int run_probe_gestures(void) {
    /* Run the recorded gesture scripts through production ui/gesture.c for 1:1 comparison
       with live WinUI 3 in tests/test_live.py. */
    im_gesture_recognizer g;
    im_gesture_init(&g, 500u);
    gest_log gl = { 0 };
    im_gesture_set_callback(&g, on_gest, &gl);

    /* 1. Single tap */
    im_input_event e = { .kind = IM_INPUT_POINTER_DOWN, .device = IM_DEVICE_TOUCH, .pointer_id = 1u, .dev_x = 100 * IM_ONE, .dev_y = 100 * IM_ONE, .timestamp_ms = 1000u };
    (void)im_gesture_process(&g, &e, IM_ONE, NULL);
    e.kind = IM_INPUT_POINTER_UP; e.timestamp_ms = 1030u;
    (void)im_gesture_process(&g, &e, IM_ONE, NULL);
    put_s("TAP "); put_i64(gl.count > 0 && gl.items[gl.count - 1].kind == IM_GESTURE_TAP ? 1 : 0); put_s("\n");

    /* 2. Double tap (second tap 120 ms later) */
    e.kind = IM_INPUT_POINTER_DOWN; e.pointer_id = 2u; e.timestamp_ms = 1150u;
    (void)im_gesture_process(&g, &e, IM_ONE, NULL);
    e.kind = IM_INPUT_POINTER_UP; e.timestamp_ms = 1180u;
    (void)im_gesture_process(&g, &e, IM_ONE, NULL);
    put_s("DOUBLE_TAP "); put_i64(gl.count > 0 && gl.items[gl.count - 1].kind == IM_GESTURE_DOUBLE_TAP ? 1 : 0); put_s("\n");

    /* 3. Hold (stationary 900 ms) */
    gl.count = 0;
    e.kind = IM_INPUT_POINTER_DOWN; e.pointer_id = 3u; e.timestamp_ms = 2000u;
    (void)im_gesture_process(&g, &e, IM_ONE, NULL);
    uint32_t delay = 0u;
    bool has_dl = im_gesture_next_deadline_ms(&g, 2000u, &delay);
    (void)im_gesture_tick(&g, 2900u, NULL);
    e.kind = IM_INPUT_POINTER_UP; e.timestamp_ms = 2950u;
    (void)im_gesture_process(&g, &e, IM_ONE, NULL);
    int hold_ok = (has_dl && delay == 500u && gl.count == 2 &&
                   gl.items[0].kind == IM_GESTURE_HOLD_START && gl.items[1].kind == IM_GESTURE_HOLD_END) ? 1 : 0;
    put_s("HOLD "); put_i64(hold_ok); put_s(" "); put_i64(delay); put_s("\n");

    /* 4. Drag (+60 DIP X) */
    gl.count = 0;
    e.kind = IM_INPUT_POINTER_DOWN; e.pointer_id = 4u; e.dev_x = 100 * IM_ONE; e.dev_y = 100 * IM_ONE; e.timestamp_ms = 4000u;
    (void)im_gesture_process(&g, &e, IM_ONE, NULL);
    for (int s = 1; s <= 6; s++) {
        e.kind = IM_INPUT_POINTER_MOVE; e.dev_x = (100 + s * 10) * IM_ONE; e.timestamp_ms = 4000u + (uint32_t)(s * 16);
        (void)im_gesture_process(&g, &e, IM_ONE, NULL);
    }
    e.kind = IM_INPUT_POINTER_UP; e.timestamp_ms = 4110u;
    (void)im_gesture_process(&g, &e, IM_ONE, NULL);
    int drag_ok = (gl.count >= 2 && gl.items[0].kind == IM_GESTURE_DRAG_START &&
                   gl.items[gl.count - 1].kind == IM_GESTURE_DRAG_END &&
                   gl.items[gl.count - 1].total_dx == 60 * IM_ONE) ? 1 : 0;
    put_s("DRAG "); put_i64(drag_ok); put_s("\n");

    /* 5. Two-finger pinch (40 DIP -> 120 DIP => scale 3.0) */
    gl.count = 0;
    im_input_event pa = { .kind = IM_INPUT_POINTER_DOWN, .device = IM_DEVICE_TOUCH, .pointer_id = 5u, .dev_x = 80 * IM_ONE, .dev_y = 100 * IM_ONE, .timestamp_ms = 5000u };
    im_input_event pb = { .kind = IM_INPUT_POINTER_DOWN, .device = IM_DEVICE_TOUCH, .pointer_id = 6u, .dev_x = 120 * IM_ONE, .dev_y = 100 * IM_ONE, .timestamp_ms = 5000u };
    (void)im_gesture_process(&g, &pa, IM_ONE, NULL);
    (void)im_gesture_process(&g, &pb, IM_ONE, NULL);
    pa.kind = IM_INPUT_POINTER_MOVE; pa.dev_x = 40 * IM_ONE; pa.timestamp_ms = 5040u;
    pb.kind = IM_INPUT_POINTER_MOVE; pb.dev_x = 160 * IM_ONE; pb.timestamp_ms = 5040u;
    (void)im_gesture_process(&g, &pa, IM_ONE, NULL);
    (void)im_gesture_process(&g, &pb, IM_ONE, NULL);
    im_fixed max_sc = 0;
    for (int i = 0; i < gl.count; i++) {
        if (gl.items[i].kind == IM_GESTURE_PINCH_DELTA && gl.items[i].scale > max_sc) max_sc = gl.items[i].scale;
    }
    pa.kind = IM_INPUT_POINTER_UP; pa.timestamp_ms = 5080u;
    pb.kind = IM_INPUT_POINTER_UP; pb.timestamp_ms = 5080u;
    (void)im_gesture_process(&g, &pa, IM_ONE, NULL);
    (void)im_gesture_process(&g, &pb, IM_ONE, NULL);
    int pinch_ok = (max_sc >= (3 * IM_ONE - 1024) && max_sc <= (3 * IM_ONE + 1024) &&
                    gl.items[gl.count - 1].kind == IM_GESTURE_PINCH_END) ? 1 : 0;
    put_s("PINCH "); put_i64(pinch_ok); put_s(" "); put_i64(max_sc); put_s("\n");

    /* 6. Two-finger cancel: cancel finger 7, finger 8 remains active and releases cleanly */
    gl.count = 0;
    im_input_event c7 = { .kind = IM_INPUT_POINTER_DOWN, .device = IM_DEVICE_TOUCH, .pointer_id = 7u, .dev_x = 80 * IM_ONE, .dev_y = 100 * IM_ONE, .timestamp_ms = 6000u };
    im_input_event c8 = { .kind = IM_INPUT_POINTER_DOWN, .device = IM_DEVICE_TOUCH, .pointer_id = 8u, .dev_x = 120 * IM_ONE, .dev_y = 100 * IM_ONE, .timestamp_ms = 6000u };
    (void)im_gesture_process(&g, &c7, IM_ONE, NULL);
    (void)im_gesture_process(&g, &c8, IM_ONE, NULL);
    c7.kind = IM_INPUT_POINTER_CANCEL; c7.timestamp_ms = 6030u;
    (void)im_gesture_process(&g, &c7, IM_ONE, NULL);
    int saw_cancel = 0;
    for (int i = 0; i < gl.count; i++) {
        if (gl.items[i].kind == IM_GESTURE_CANCEL && gl.items[i].pointer_id == 7u) saw_cancel = 1;
    }
    c8.kind = IM_INPUT_POINTER_UP; c8.timestamp_ms = 6060u;
    (void)im_gesture_process(&g, &c8, IM_ONE, NULL);
    put_s("CANCEL "); put_i64(saw_cancel && g.active_count == 0u ? 1 : 0); put_s("\n");
    return 0;
}

static LRESULT dispatch_msg(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    /* Invoke the window's registered WndProc directly: Windows rejects synthetic
       WM_POINTER* through SendMessageW with ERROR_INVALID_PARAMETER (87) once
       touch/pointer injection is active on the desktop session. */
    WNDPROC proc = (WNDPROC)GetWindowLongPtrW(hwnd, GWLP_WNDPROC);
    if (proc) return proc(hwnd, msg, wp, lp);
    return SendMessageW(hwnd, msg, wp, lp);
}

static int run_probe_two_finger(void) {
    /* Drive the exact two-finger touch script through BOTH a real im_window WndProc and a real
       im_popup WndProc, plus the two-finger cancel-surviving-contact script, printing normalized
       ordered transition sequences for 1:1 comparison with live WinUI 3. */
    mock_ptr_table tbl = { .clock_ms = 1000u };
    tbl.samples[0] = (im_win_pointer_sample){
        .kind = IM_POINTER_KIND_TOUCH, .pointer_id = 101u, .screen_x = 60, .screen_y = 70,
        .timestamp_ms = 1100u, .valid_mask = IM_POINTER_HAS_PRESSURE, .pressure = 512u, .in_contact = true,
    };
    tbl.samples[1] = (im_win_pointer_sample){
        .kind = IM_POINTER_KIND_TOUCH, .pointer_id = 102u, .screen_x = 120, .screen_y = 70,
        .timestamp_ms = 1100u, .valid_mask = IM_POINTER_HAS_PRESSURE, .pressure = 512u, .in_contact = true,
    };
    tbl.count = 2;
    im_win_pointer_ops ops = {
        .query_pointer = mock_query_ptr,
        .screen_to_client = mock_s2c,
        .now_ms = mock_now,
        .user = &tbl,
    };
    im_win_set_pointer_ops(&ops);

    win_rec wrec = { 0 };
    im_window win = { 0 };
    win.title = L"Impossible Two-Finger Probe";
    win.width = 260;
    win.height = 200;
    win.paint = dummy_paint;
    win.event = rec_win_event;
    win.user = &wrec;
    if (!im_window_open(&win, false)) { im_win_set_pointer_ops(NULL); return 1; }
    HWND hwnd = (HWND)win.state->native;

    LRESULT w_rc = dispatch_msg(hwnd, WM_POINTERDOWN_T, MAKEWPARAM(101, 0), MAKELPARAM(60, 70));
    DWORD w_err = GetLastError();
    dispatch_msg(hwnd, WM_POINTERDOWN_T, MAKEWPARAM(102, 0), MAKELPARAM(120, 70));
    dispatch_msg(hwnd, WM_POINTERUPDATE_T, MAKEWPARAM(101, 0), MAKELPARAM(60, 70));
    dispatch_msg(hwnd, WM_POINTERUPDATE_T, MAKEWPARAM(102, 0), MAKELPARAM(120, 70));
    dispatch_msg(hwnd, WM_POINTERUP_T, MAKEWPARAM(101, 0), MAKELPARAM(60, 70));
    dispatch_msg(hwnd, WM_POINTERUP_T, MAKEWPARAM(102, 0), MAKELPARAM(120, 70));

    put_s("WIN_SEQ");
    for (int i = 0; i < wrec.count; i++) {
        const char *k = (wrec.events[i].kind == IM_TOUCH_DOWN) ? "DOWN"
                      : (wrec.events[i].kind == IM_TOUCH_MOVE) ? "MOVE"
                      : (wrec.events[i].kind == IM_TOUCH_UP) ? "UP"
                      : (wrec.events[i].kind == IM_TOUCH_CANCEL) ? "CANCEL" : NULL;
        if (!k) continue;
        uint32_t pid = wrec.events[i].pointer_id;
        put_s(" "); put_s(k); put_s(":");
        if (pid == 101u) put_i64(0);
        else if (pid == 102u) put_i64(1);
        else { put_s("UNEXPECTED_"); put_i64((int64_t)pid); }
    }
    put_s("\nWIN_MOUSE "); put_i64(wrec.mouse_events); put_s("\n");

    /* Cancel script on main window: down 0, down 1, cancel 0, move 1, up 1 */
    int first_wcount = wrec.count;
    int first_wkind = wrec.count > 0 ? (int)wrec.events[0].kind : -1;
    wrec.count = 0;
    wrec.mouse_events = 0;
    dispatch_msg(hwnd, WM_POINTERDOWN_T, MAKEWPARAM(101, 0), MAKELPARAM(60, 70));
    dispatch_msg(hwnd, WM_POINTERDOWN_T, MAKEWPARAM(102, 0), MAKELPARAM(120, 70));
    dispatch_msg(hwnd, WM_POINTERUP_T, MAKEWPARAM(101, 0x8000u), MAKELPARAM(60, 70));
    dispatch_msg(hwnd, WM_POINTERUPDATE_T, MAKEWPARAM(102, 0), MAKELPARAM(120, 70));
    dispatch_msg(hwnd, WM_POINTERUP_T, MAKEWPARAM(102, 0), MAKELPARAM(120, 70));
    put_s("CANCEL_SEQ");
    for (int i = 0; i < wrec.count; i++) {
        const char *k = (wrec.events[i].kind == IM_TOUCH_DOWN) ? "DOWN"
                      : (wrec.events[i].kind == IM_TOUCH_MOVE) ? "MOVE"
                      : (wrec.events[i].kind == IM_TOUCH_UP) ? "UP"
                      : (wrec.events[i].kind == IM_TOUCH_CANCEL) ? "CANCEL" : NULL;
        if (!k) continue;
        uint32_t pid = wrec.events[i].pointer_id;
        put_s(" "); put_s(k); put_s(":");
        if (pid == 101u) put_i64(0);
        else if (pid == 102u) put_i64(1);
        else { put_s("UNEXPECTED_"); put_i64((int64_t)pid); }
    }
    put_s("\nWIN_CANCEL_MOUSE "); put_i64(wrec.mouse_events); put_s("\n");

    /* Pop-up two-finger script */
    win_rec prec = { 0 };
    im_popup_config pcfg = {
        .anchor = { 40, 30, 80, 60 },
        .width_dip = 180,
        .height_dip = 140,
        .placement = IM_POPUP_EDGE_BELOW,
        .anchor_is_client_dip = true,
        .user = &prec,
        .paint = dummy_popup_paint,
        .event = rec_popup_event,
    };
    im_popup_handle pop = im_popup_open(&win, &pcfg);
    if (pop == 0u) { im_window_close(&win); im_win_set_pointer_ops(NULL); return 2; }
    HWND pop_hwnd = im_win_popup_hwnd(pop);
    if (!pop_hwnd) { im_popup_close(pop); im_window_close(&win); im_win_set_pointer_ops(NULL); return 3; }
    LRESULT p_rc = dispatch_msg(pop_hwnd, WM_POINTERDOWN_T, MAKEWPARAM(101, 0), MAKELPARAM(60, 70));
    DWORD p_err = GetLastError();
    dispatch_msg(pop_hwnd, WM_POINTERDOWN_T, MAKEWPARAM(102, 0), MAKELPARAM(120, 70));
    dispatch_msg(pop_hwnd, WM_POINTERUPDATE_T, MAKEWPARAM(101, 0), MAKELPARAM(60, 70));
    dispatch_msg(pop_hwnd, WM_POINTERUPDATE_T, MAKEWPARAM(102, 0), MAKELPARAM(120, 70));
    dispatch_msg(pop_hwnd, WM_POINTERUP_T, MAKEWPARAM(101, 0), MAKELPARAM(60, 70));
    dispatch_msg(pop_hwnd, WM_POINTERUP_T, MAKEWPARAM(102, 0), MAKELPARAM(120, 70));
    put_s("POPUP_SEQ");
    for (int i = 0; i < prec.count; i++) {
        const char *k = (prec.events[i].kind == IM_TOUCH_DOWN) ? "DOWN"
                      : (prec.events[i].kind == IM_TOUCH_MOVE) ? "MOVE"
                      : (prec.events[i].kind == IM_TOUCH_UP) ? "UP"
                      : (prec.events[i].kind == IM_TOUCH_CANCEL) ? "CANCEL" : NULL;
        if (!k) continue;
        uint32_t pid = prec.events[i].pointer_id;
        put_s(" "); put_s(k); put_s(":");
        if (pid == 101u) put_i64(0);
        else if (pid == 102u) put_i64(1);
        else { put_s("UNEXPECTED_"); put_i64((int64_t)pid); }
    }
    put_s("\nPOPUP_MOUSE "); put_i64(prec.mouse_events); put_s("\n");

    /* Pop-up two-finger cancellation script: down 0, down 1, cancel 0, move 1, up 1 */
    prec.count = 0;
    prec.mouse_events = 0;
    dispatch_msg(pop_hwnd, WM_POINTERDOWN_T, MAKEWPARAM(101, 0), MAKELPARAM(60, 70));
    dispatch_msg(pop_hwnd, WM_POINTERDOWN_T, MAKEWPARAM(102, 0), MAKELPARAM(120, 70));
    dispatch_msg(pop_hwnd, WM_POINTERUP_T, MAKEWPARAM(101, 0x8000u), MAKELPARAM(60, 70));
    dispatch_msg(pop_hwnd, WM_POINTERUPDATE_T, MAKEWPARAM(102, 0), MAKELPARAM(120, 70));
    dispatch_msg(pop_hwnd, WM_POINTERUP_T, MAKEWPARAM(102, 0), MAKELPARAM(120, 70));
    put_s("POPUP_CANCEL_SEQ");
    for (int i = 0; i < prec.count; i++) {
        const char *k = (prec.events[i].kind == IM_TOUCH_DOWN) ? "DOWN"
                      : (prec.events[i].kind == IM_TOUCH_MOVE) ? "MOVE"
                      : (prec.events[i].kind == IM_TOUCH_UP) ? "UP"
                      : (prec.events[i].kind == IM_TOUCH_CANCEL) ? "CANCEL" : NULL;
        if (!k) continue;
        uint32_t pid = prec.events[i].pointer_id;
        put_s(" "); put_s(k); put_s(":");
        if (pid == 101u) put_i64(0);
        else if (pid == 102u) put_i64(1);
        else { put_s("UNEXPECTED_"); put_i64((int64_t)pid); }
    }
    put_s("\nPOPUP_CANCEL_MOUSE "); put_i64(prec.mouse_events); put_s("\n");
    if (first_wcount == 0 || prec.count == 0) {
        put_s("DIAG wcount="); put_i64(first_wcount);
        put_s(" wkind="); put_i64(first_wkind);
        put_s(" wrc="); put_i64((int64_t)w_rc);
        put_s(" werr="); put_i64((int64_t)w_err);
        put_s(" pcount="); put_i64(prec.count);
        put_s(" prc="); put_i64((int64_t)p_rc);
        put_s(" perr="); put_i64((int64_t)p_err);
        put_s(" pop_open="); put_i64(im_popup_is_open(pop) ? 1 : 0);
        put_s("\n");
    }

    im_popup_close(pop);
    im_window_close(&win);
    im_win_set_pointer_ops(NULL);
    return 0;
}

static int parse_i64_a(const char **pp, int64_t *out) {
    const char *p = *pp;
    while (*p == ' ' || *p == '\t') p++;
    if (!*p) return 0;
    int neg = 0;
    if (*p == '-') { neg = 1; p++; }
    if (*p < '0' || *p > '9') return 0;
    int64_t v = 0;
    while (*p >= '0' && *p <= '9') {
        v = v * 10 + (int64_t)(*p - '0');
        p++;
    }
    *out = neg ? -v : v;
    *pp = p;
    return 1;
}

static int run_replay_script(void) {
    /* Replay recorded pointer events from stdin through ui/gesture.c.
       Each line: D|M|U|C <id> <x_fixed> <y_fixed> <t_ms>. */
    HANDLE hin = GetStdHandle(STD_INPUT_HANDLE);
    if (hin == INVALID_HANDLE_VALUE || hin == NULL) return 2;
    char buf[16384];
    DWORD total = 0;
    while (total < sizeof(buf) - 1) {
        DWORD got = 0;
        if (!ReadFile(hin, buf + total, (DWORD)(sizeof(buf) - 1 - total), &got, NULL) || got == 0) break;
        total += got;
    }
    buf[total] = 0;

    im_gesture_recognizer g;
    im_gesture_init(&g, 500u);
    gest_log gl = { 0 };
    im_gesture_set_callback(&g, on_gest, &gl);

    uint32_t first_down_ms = 0u;
    uint32_t last_t = 0u;
    bool have_down = false;
    const char *cur = buf;
    while (*cur) {
        while (*cur == '\r' || *cur == '\n' || *cur == ' ' || *cur == '\t') cur++;
        if (!*cur) break;
        char kch = *cur++;
        int64_t id = 0, xf = 0, yf = 0, tms = 0;
        if (!parse_i64_a(&cur, &id) || !parse_i64_a(&cur, &xf) || !parse_i64_a(&cur, &yf) || !parse_i64_a(&cur, &tms)) {
            while (*cur && *cur != '\n') cur++;
            continue;
        }
        /* Advance stationary hold deadline at its exact scheduled time before processing this event. */
        uint32_t delay = 0u;
        if (have_down && im_gesture_next_deadline_ms(&g, last_t, &delay)) {
            uint32_t due = last_t + delay;
            if ((uint32_t)((uint32_t)tms - due) < 0x80000000u) {
                (void)im_gesture_on_frame(&g, due, NULL);
            }
        }
        last_t = (uint32_t)tms;
        im_input_event ev = { 0 };
        ev.device = IM_DEVICE_TOUCH;
        ev.pointer_id = (uint32_t)id;
        ev.dev_x = (im_fixed)xf;
        ev.dev_y = (im_fixed)yf;
        ev.timestamp_ms = (uint32_t)tms;
        if (kch == 'D') {
            ev.kind = IM_INPUT_POINTER_DOWN;
            if (!have_down) { first_down_ms = (uint32_t)tms; have_down = true; }
        } else if (kch == 'M') {
            ev.kind = IM_INPUT_POINTER_MOVE;
        } else if (kch == 'U') {
            ev.kind = IM_INPUT_POINTER_UP;
        } else if (kch == 'C') {
            ev.kind = IM_INPUT_POINTER_CANCEL;
        } else {
            continue;
        }
        (void)im_gesture_process(&g, &ev, IM_ONE, NULL);
    }

    int64_t hold_ms = -1;
    im_fixed drag_dx = 0;
    im_fixed max_scale = IM_ONE;
    put_s("GESTURES");
    for (int i = 0; i < gl.count; i++) {
        im_gesture_kind k = gl.items[i].kind;
        if (k == IM_GESTURE_TAP) put_s(" TAP");
        else if (k == IM_GESTURE_DOUBLE_TAP) put_s(" DOUBLE_TAP");
        else if (k == IM_GESTURE_HOLD_START) {
            put_s(" HOLD_START");
            if (have_down && hold_ms < 0) hold_ms = (int64_t)(gl.items[i].timestamp_ms - first_down_ms);
        }
        else if (k == IM_GESTURE_HOLD_END) put_s(" HOLD_END");
        else if (k == IM_GESTURE_DRAG_START) put_s(" DRAG_START");
        else if (k == IM_GESTURE_DRAG_END) { put_s(" DRAG_END"); drag_dx = gl.items[i].total_dx; }
        else if (k == IM_GESTURE_PINCH_START) put_s(" PINCH_START");
        else if (k == IM_GESTURE_PINCH_DELTA) { if (gl.items[i].scale > max_scale) max_scale = gl.items[i].scale; }
        else if (k == IM_GESTURE_PINCH_END) put_s(" PINCH_END");
    }
    put_s("\nGESTURE_TIMES");
    for (int i = 0; i < gl.count; i++) {
        im_gesture_kind k = gl.items[i].kind;
        if (k == IM_GESTURE_TAP || k == IM_GESTURE_DOUBLE_TAP || k == IM_GESTURE_HOLD_START ||
            k == IM_GESTURE_HOLD_END || k == IM_GESTURE_DRAG_START || k == IM_GESTURE_DRAG_END ||
            k == IM_GESTURE_PINCH_START || k == IM_GESTURE_PINCH_END) {
            int64_t rel = have_down ? (int64_t)(gl.items[i].timestamp_ms - first_down_ms) : 0;
            put_s(" "); put_i64(rel);
        }
    }
    put_s("\nHOLD_MS "); put_i64(hold_ms);
    put_s("\nDRAG_DX "); put_i64(drag_dx);
    put_s("\nPINCH_SCALE "); put_i64(max_scale);
    put_s("\n");
    return 0;
}

int im_main(void) {
    if (im_has_argument(L"--probe-inertia")) {
        return run_probe_inertia();
    }
    if (im_has_argument(L"--probe-gestures")) {
        return run_probe_gestures();
    }
    if (im_has_argument(L"--probe-two-finger")) {
        return run_probe_two_finger();
    }
    if (im_has_argument(L"--replay-script")) {
        return run_replay_script();
    }

    im_allocator alloc = { .alloc = raw_alloc, .realloc = raw_realloc, .free = raw_free };

    /* 1. Windows pointer receiver through BOTH im_window and im_popup WndProcs:
          two-finger touch, planted pen (id, pressure, tilt, eraser), partial pen degradation,
          high-res wheel/touchpad, and zero duplicate mouse synthesis. */
    mock_ptr_table tbl = { .clock_ms = 1000u };
    tbl.samples[0] = (im_win_pointer_sample){
        .kind = IM_POINTER_KIND_TOUCH, .pointer_id = 101u, .screen_x = 40, .screen_y = 40,
        .timestamp_ms = 1100u, .valid_mask = IM_POINTER_HAS_PRESSURE, .pressure = 512u, .in_contact = true,
    };
    tbl.samples[1] = (im_win_pointer_sample){
        .kind = IM_POINTER_KIND_TOUCH, .pointer_id = 102u, .screen_x = 80, .screen_y = 40,
        .timestamp_ms = 1110u, .valid_mask = IM_POINTER_HAS_PRESSURE, .pressure = 480u, .in_contact = true,
    };
    tbl.samples[2] = (im_win_pointer_sample){
        .kind = IM_POINTER_KIND_PEN, .pointer_id = 201u, .screen_x = 50, .screen_y = 50,
        .timestamp_ms = 1200u,
        .valid_mask = IM_POINTER_HAS_PRESSURE | IM_POINTER_HAS_TILT_X | IM_POINTER_HAS_TILT_Y | IM_POINTER_HAS_PEN_FLAGS,
        .pressure = 768u, .tilt_x = -35, .tilt_y = 42,
        .pen_flags = IM_PEN_FLAG_ERASER | IM_PEN_FLAG_INVERTED | IM_PEN_FLAG_IN_CONTACT,
        .in_contact = true,
    };
    tbl.samples[3] = (im_win_pointer_sample){
        .kind = IM_POINTER_KIND_PEN, .pointer_id = 202u, .screen_x = 55, .screen_y = 55,
        .timestamp_ms = 1250u,
        .valid_mask = IM_POINTER_HAS_PEN_FLAGS, /* pressure/tilt unavailable */
        .pressure = 999u, .tilt_x = 50, .tilt_y = 50,
        .pen_flags = IM_PEN_FLAG_BARREL | IM_PEN_FLAG_IN_CONTACT,
        .in_contact = true,
    };
    tbl.count = 4;

    im_win_pointer_ops pops = {
        .query_pointer = mock_query_ptr,
        .screen_to_client = mock_s2c,
        .now_ms = mock_now,
        .user = &tbl,
    };
    im_win_set_pointer_ops(&pops);

    win_rec wrec = { 0 }, prec = { 0 };
    im_window win = { .title = L"PtrWin", .width = 240, .height = 180, .user = &wrec, .paint = dummy_paint, .event = rec_win_event };
    if (!im_window_open(&win, false)) { im_win_set_pointer_ops(NULL); return 1; }
    im_popup_config pcfg = {
        .anchor = { 10, 10, 20, 20 }, .width_dip = 120, .height_dip = 90,
        .placement = IM_POPUP_EDGE_BELOW, .anchor_is_client_dip = true,
        .user = &prec, .paint = dummy_popup_paint, .event = rec_popup_event,
    };
    im_popup_handle pop = im_popup_open(&win, &pcfg);
    if (!im_popup_is_open(pop)) { im_window_close(&win); im_win_set_pointer_ops(NULL); return 2; }

    /* Two-finger touch on top-level window. */
    if (dispatch_msg(win.state->native, WM_POINTERDOWN_T, MAKEWPARAM(101, 0), MAKELPARAM(40, 40)) != 0) return 3;
    if (dispatch_msg(win.state->native, WM_POINTERDOWN_T, MAKEWPARAM(102, 0), MAKELPARAM(80, 40)) != 0) return 4;
    if (wrec.count != 2 || wrec.mouse_events != 0) return 5;
    if (wrec.events[0].pointer_id != 101u || wrec.events[0].timestamp_ms != 1100u ||
        wrec.events[1].pointer_id != 102u || wrec.events[1].timestamp_ms != 1110u) return 6;

    /* Planted pen on top-level window + degraded pen (missing pressure/tilt). */
    dispatch_msg(win.state->native, WM_POINTERDOWN_T, MAKEWPARAM(201, 0), MAKELPARAM(50, 50));
    dispatch_msg(win.state->native, WM_POINTERDOWN_T, MAKEWPARAM(202, 0), MAKELPARAM(55, 55));
    if (wrec.count != 4) return 7;
    if (wrec.events[2].pointer_kind != IM_POINTER_KIND_PEN || wrec.events[2].pressure != 768u ||
        wrec.events[2].tilt_x != -35 || wrec.events[2].tilt_y != 42 ||
        wrec.events[2].pen_flags != (IM_PEN_FLAG_ERASER | IM_PEN_FLAG_INVERTED | IM_PEN_FLAG_IN_CONTACT)) return 8;
    if (wrec.events[3].pointer_kind != IM_POINTER_KIND_PEN || wrec.events[3].pressure != 0u ||
        wrec.events[3].tilt_x != 0 || wrec.events[3].tilt_y != 0 ||
        (wrec.events[3].pointer_valid_mask & (IM_POINTER_HAS_PRESSURE | IM_POINTER_HAS_TILT_X | IM_POINTER_HAS_TILT_Y)) != 0u) return 9;

    /* Cancelled update (POINTER_MESSAGE_FLAG_CANCELED on WM_POINTERUPDATE) and WM_POINTERCAPTURECHANGED. */
    dispatch_msg(win.state->native, WM_POINTERUPDATE_T, MAKEWPARAM(101, 0x8000u), MAKELPARAM(40, 40));
    dispatch_msg(win.state->native, WM_POINTERCAPTURECHANGED_T, MAKEWPARAM(102, 0), (LPARAM)win.state->native);
    if (wrec.count != 6 || wrec.events[4].kind != IM_TOUCH_CANCEL || wrec.events[4].pointer_id != 101u ||
        wrec.events[5].kind != IM_TOUCH_CANCEL || wrec.events[5].pointer_id != 102u) return 10;

    /* High-res sub-detent wheel + horizontal touchpad wheel + WM_POINTERWHEEL/HWHEEL on window. */
    dispatch_msg(win.state->native, WM_MOUSEWHEEL, MAKEWPARAM(0, 15), MAKELPARAM(60, 60));
    dispatch_msg(win.state->native, WM_MOUSEHWHEEL, MAKEWPARAM(0, (WORD)(SHORT)-15), MAKELPARAM(60, 60));
    dispatch_msg(win.state->native, WM_POINTERWHEEL_T, MAKEWPARAM(101, 30), MAKELPARAM(60, 60));
    dispatch_msg(win.state->native, WM_POINTERHWHEEL_T, MAKEWPARAM(101, (WORD)(SHORT)-30), MAKELPARAM(60, 60));
    if (wrec.count != 10 || !wrec.events[6].wheel_is_precise || wrec.events[6].dy != 15 ||
        !wrec.events[7].wheel_is_precise || wrec.events[7].dx != -15 ||
        !wrec.events[8].wheel_is_precise || wrec.events[8].dy != 30 ||
        !wrec.events[9].wheel_is_precise || wrec.events[9].dx != -30) return 11;

    /* Real pop-up WndProc: send touch, pen, cancel, and high-res wheel directly to pop_hwnd. */
    HWND pop_hwnd = im_win_popup_hwnd(pop);
    if (!pop_hwnd) return 12;
    if (dispatch_msg(pop_hwnd, WM_POINTERDOWN_T, MAKEWPARAM(101, 0), MAKELPARAM(40, 40)) != 0) return 40;
    if (dispatch_msg(pop_hwnd, WM_POINTERDOWN_T, MAKEWPARAM(201, 0), MAKELPARAM(50, 50)) != 0) return 41;
    if (dispatch_msg(pop_hwnd, WM_POINTERCAPTURECHANGED_T, MAKEWPARAM(101, 0), (LPARAM)pop_hwnd) != 0) return 42;
    if (dispatch_msg(pop_hwnd, WM_POINTERWHEEL_T, MAKEWPARAM(101, 15), MAKELPARAM(40, 40)) != 0) return 43;
    if (prec.count != 4 || prec.mouse_events != 0 ||
        prec.events[0].pointer_id != 101u || prec.events[0].kind != IM_TOUCH_DOWN ||
        prec.events[1].pointer_id != 201u || prec.events[1].pointer_kind != IM_POINTER_KIND_PEN || prec.events[1].pressure != 768u ||
        prec.events[2].pointer_id != 101u || prec.events[2].kind != IM_TOUCH_CANCEL ||
        prec.events[3].kind != IM_POINTER_WHEEL || !prec.events[3].wheel_is_precise || prec.events[3].dy != 15) return 44;

    im_popup_close(pop);
    im_window_close(&win);
    im_win_set_pointer_ops(NULL);

    /* 1b. Pen query failure: preserves IM_POINTER_KIND_PEN while falling back to lParam coordinates. */
    im_win_pointer_ops fail_pen_ops = {
        .query_pointer = fail_pen_query_ptr,
        .screen_to_client = mock_s2c,
        .now_ms = mock_now,
        .user = &tbl,
    };
    im_win_set_pointer_ops(&fail_pen_ops);
    im_event pen_fb = { 0 };
    if (!im_win_pointer_decode_message(NULL, WM_POINTERDOWN_T, (WPARAM)209u, (LPARAM)((77 << 16) | 66), 0u, &pen_fb)) return 51;
    if (pen_fb.pointer_kind != IM_POINTER_KIND_PEN || pen_fb.x != 66 || pen_fb.y != 77) return 52;
    im_win_set_pointer_ops(NULL);

    /* 1c. Backward-compatible zero-initialized IM_TOUCH_* translates to IM_DEVICE_TOUCH (not MOUSE). */
    im_event legacy_touch = { .kind = IM_TOUCH_DOWN, .pointer_id = 7u, .x = 30, .y = 30 };
    im_input_event legacy_in = { 0 };
    if (!im_win_event_to_input(&legacy_touch, &legacy_in) || legacy_in.device != IM_DEVICE_TOUCH) return 53;

    /* 2. End-to-end pen delivery into portable im_input_router + receiving control handler.
          Also prove im_input_router_init zeroes garbage stack storage (no uninitialized gesture_hook). */
    im_tree tree = { 0 };
    if (!im_tree_init(&tree, alloc)) return 13;
    im_node *root = im_tree_create_node(&tree, IM_ELEM_CANVAS, "Root");
    im_node *btn = im_tree_create_node(&tree, IM_ELEM_BUTTON, "Btn");
    btn->width = 160 * IM_ONE;
    btn->height = 120 * IM_ONE;
    btn->margin = (im_thickness){ 20 * IM_ONE, 20 * IM_ONE, 0, 0 };
    im_node *btn2 = im_tree_create_node(&tree, IM_ELEM_BUTTON, "Btn2");
    btn2->width = 120 * IM_ONE;
    btn2->height = 120 * IM_ONE;
    btn2->margin = (im_thickness){ 200 * IM_ONE, 20 * IM_ONE, 0, 0 };
    im_tree_append_child(&tree, root, btn);
    im_tree_append_child(&tree, root, btn2);
    tree.root = root;
    im_layout_run(&tree, root, 360 * IM_ONE, 260 * IM_ONE, IM_ONE);

    im_focus_manager fm = { 0 };
    im_focus_init(&fm, &tree);
    im_input_router router;
    memset(&router, 0xAA, sizeof(router));
    if (!im_input_router_init(&router, &tree, &fm, IM_ONE)) return 14;
    if (router.gesture_hook != NULL || router.gesture_cancel_hook != NULL || router.wheel_accum_x != 0 ||
        router.scroll_rem_x != 0 || router.scroll_rem_y != 0) return 54;
    pen_ctrl_ctx pc = { 0 };
    im_input_router_set_handler(&router, pen_ctrl_handler, &pc);

    im_input_event iev = { 0 };
    if (!im_win_event_to_input(&wrec.events[2], &iev)) return 15;
    (void)im_input_route(&router, &iev);
    if (pc.seen != 1 || pc.last.device != IM_DEVICE_PEN || pc.last.pointer_id != 201u ||
        pc.last.pressure != 768u || pc.last.tilt_x != -35 || pc.last.tilt_y != 42 ||
        (pc.last.pen_flags & IM_PEN_FLAG_ERASER) == 0u) return 16;
    /* Cancel 201 to leave router clean. */
    im_input_event pen_cancel = { .kind = IM_INPUT_POINTER_CANCEL, .device = IM_DEVICE_PEN, .pointer_id = 201u, .timestamp_ms = 1210u };
    (void)im_input_route(&router, &pen_cancel);

    /* 3. High-res fractional wheel/touchpad accumulation on BOTH axes (including single-unit +1 steps with
          nonzero fractional remainders 48/120), direction reversal, and 0/page modes. */
    im_appearance app;
    im_appearance_defaults(&app);
    app.scroll_lines = 3u;
    im_input_router_apply_appearance(&router, &app);
    im_fixed sum_x = 0, sum_y = 0;
    bool is_page = false;
    for (int i = 0; i < 120; i++) {
        im_fixed sdx = 0, sdy = 0;
        im_input_wheel_scroll(&router, 1, 1, true, 16 * IM_ONE, 160 * IM_ONE, &sdx, &sdy, &is_page);
        if (sdx <= 0 || sdy <= 0 || is_page) return 17;
        sum_x += sdx;
        sum_y += sdy;
    }
    /* Sum of 120 x 1 must equal exact 1 detent (3 lines * 16 px = 48 px = 3145728 subpixels). */
    if (sum_x != 48 * IM_ONE || sum_y != 48 * IM_ONE) return 18;
    /* Direction reversal mid-detent: +1 then -1 nets 0. */
    im_fixed rdx1 = 0, rdy1 = 0, rdx2 = 0, rdy2 = 0;
    im_input_wheel_scroll(&router, 1, 1, true, 16 * IM_ONE, 160 * IM_ONE, &rdx1, &rdy1, &is_page);
    im_input_wheel_scroll(&router, -1, -1, true, 16 * IM_ONE, 160 * IM_ONE, &rdx2, &rdy2, &is_page);
    if (rdx1 + rdx2 != 0 || rdy1 + rdy2 != 0) return 19;
    /* scroll_lines == 0 produces 0; scroll_lines == PAGE produces page_step_px per detent. */
    app.scroll_lines = 0u;
    im_input_router_apply_appearance(&router, &app);
    im_input_wheel_scroll(&router, 120, 120, false, 16 * IM_ONE, 160 * IM_ONE, &rdx1, &rdy1, &is_page);
    if (rdx1 != 0 || rdy1 != 0 || is_page) return 20;
    app.scroll_lines = IM_APPEARANCE_SCROLL_PAGE;
    im_input_router_apply_appearance(&router, &app);
    im_input_wheel_scroll(&router, 0, 120, false, 16 * IM_ONE, 160 * IM_ONE, &rdx1, &rdy1, &is_page);
    if (rdy1 != 160 * IM_ONE || !is_page) return 21;

    /* 4. Gesture recognizer + im_input_router arbitration: tap, double-tap, hold (timer), drag, pinch, and clean cancel. */
    im_gesture_recognizer gest;
    im_gesture_init(&gest, 500u);
    gest_log glog = { 0 };
    im_gesture_set_callback(&gest, on_gest, &glog);
    im_gesture_attach_router(&gest, &router);

    /* 4a. Quick tap inside btn -> IM_GESTURE_TAP AND IM_INPUT_OUTCOME_CLICK. */
    im_input_event td1 = { .kind = IM_INPUT_POINTER_DOWN, .device = IM_DEVICE_TOUCH, .pointer_id = 10u, .dev_x = 50 * IM_ONE, .dev_y = 50 * IM_ONE, .timestamp_ms = 2000u };
    im_input_event tu1 = { .kind = IM_INPUT_POINTER_UP,   .device = IM_DEVICE_TOUCH, .pointer_id = 10u, .dev_x = 51 * IM_ONE, .dev_y = 50 * IM_ONE, .timestamp_ms = 2060u };
    (void)im_input_route(&router, &td1);
    im_input_result r_tap = im_input_route(&router, &tu1);
    if (r_tap.outcome != IM_INPUT_OUTCOME_CLICK || glog.count != 1 || glog.items[0].kind != IM_GESTURE_TAP) return 22;

    /* 4b. Second tap within 500 ms -> IM_GESTURE_DOUBLE_TAP. */
    im_input_event td2 = { .kind = IM_INPUT_POINTER_DOWN, .device = IM_DEVICE_TOUCH, .pointer_id = 11u, .dev_x = 50 * IM_ONE, .dev_y = 50 * IM_ONE, .timestamp_ms = 2200u };
    im_input_event tu2 = { .kind = IM_INPUT_POINTER_UP,   .device = IM_DEVICE_TOUCH, .pointer_id = 11u, .dev_x = 50 * IM_ONE, .dev_y = 50 * IM_ONE, .timestamp_ms = 2250u };
    (void)im_input_route(&router, &td2);
    (void)im_input_route(&router, &tu2);
    if (glog.count != 2 || glog.items[1].kind != IM_GESTURE_DOUBLE_TAP) return 23;

    /* 4c. Stationary hold driven by automatic frame scheduling + im_gesture_on_frame -> suppresses click! */
    mock_frame_sched sched = { 0 };
    im_gesture_set_frame_requester(&gest, mock_req_frame, &sched);
    im_input_event hd = { .kind = IM_INPUT_POINTER_DOWN, .device = IM_DEVICE_TOUCH, .pointer_id = 12u, .dev_x = 60 * IM_ONE, .dev_y = 60 * IM_ONE, .timestamp_ms = 3000u };
    (void)im_input_route(&router, &hd);
    if (sched.count != 1 || sched.last_delay != 500u) return 55;
    uint32_t delay_ms = 0u;
    if (!im_gesture_next_deadline_ms(&gest, 3000u, &delay_ms) || delay_ms != 500u) return 24;
    if (im_gesture_on_frame(&gest, 3200u, NULL)) return 25; /* not yet 500 ms, reschedules 300 ms */
    if (sched.last_delay != 300u) return 56;
    if (!im_gesture_on_frame(&gest, 3500u, NULL)) return 26; /* fires IM_GESTURE_HOLD_START */
    if (glog.items[glog.count - 1].kind != IM_GESTURE_HOLD_START) return 27;
    if (im_input_is_pressed_inside(&router, 12u)) return 45; /* hold immediately clears pressed state */
    /* Stationary move after hold does not spuriously request repaint. */
    im_input_event hm_still = { .kind = IM_INPUT_POINTER_MOVE, .device = IM_DEVICE_TOUCH, .pointer_id = 12u, .dev_x = 60 * IM_ONE, .dev_y = 60 * IM_ONE, .timestamp_ms = 3850u };
    im_input_result r_still = im_input_route(&router, &hm_still);
    if (r_still.needs_repaint) return 57;
    im_input_event hu = { .kind = IM_INPUT_POINTER_UP, .device = IM_DEVICE_TOUCH, .pointer_id = 12u, .dev_x = 60 * IM_ONE, .dev_y = 60 * IM_ONE, .timestamp_ms = 3900u };
    im_input_result r_hold = im_input_route(&router, &hu);
    if (r_hold.outcome == IM_INPUT_OUTCOME_CLICK || glog.items[glog.count - 1].kind != IM_GESTURE_HOLD_END) return 28;

    /* 4d. Drag over btn and release inside btn -> suppresses click! */
    im_input_event dd = { .kind = IM_INPUT_POINTER_DOWN, .device = IM_DEVICE_TOUCH, .pointer_id = 13u, .dev_x = 40 * IM_ONE, .dev_y = 40 * IM_ONE, .timestamp_ms = 4000u };
    im_input_event dm1 = { .kind = IM_INPUT_POINTER_MOVE, .device = IM_DEVICE_TOUCH, .pointer_id = 13u, .dev_x = 60 * IM_ONE, .dev_y = 40 * IM_ONE, .timestamp_ms = 4020u };
    im_input_event dm2 = { .kind = IM_INPUT_POINTER_MOVE, .device = IM_DEVICE_TOUCH, .pointer_id = 13u, .dev_x = 90 * IM_ONE, .dev_y = 40 * IM_ONE, .timestamp_ms = 4040u };
    im_input_event du = { .kind = IM_INPUT_POINTER_UP,   .device = IM_DEVICE_TOUCH, .pointer_id = 13u, .dev_x = 90 * IM_ONE, .dev_y = 40 * IM_ONE, .timestamp_ms = 4060u };
    (void)im_input_route(&router, &dd);
    (void)im_input_route(&router, &dm1);
    (void)im_input_route(&router, &dm2);
    im_input_result r_drag = im_input_route(&router, &du);
    if (r_drag.outcome == IM_INPUT_OUTCOME_CLICK || glog.items[glog.count - 1].kind != IM_GESTURE_DRAG_END ||
        glog.items[glog.count - 1].velocity_x <= 0) return 29;

    /* 4e. Two-finger pinch over btn (40 DIPs -> 80 DIPs => scale 2.0) -> suppresses click! */
    im_input_event pa_d = { .kind = IM_INPUT_POINTER_DOWN, .device = IM_DEVICE_TOUCH, .pointer_id = 20u, .dev_x = 60 * IM_ONE, .dev_y = 60 * IM_ONE, .timestamp_ms = 5000u };
    im_input_event pb_d = { .kind = IM_INPUT_POINTER_DOWN, .device = IM_DEVICE_TOUCH, .pointer_id = 21u, .dev_x = 100 * IM_ONE, .dev_y = 60 * IM_ONE, .timestamp_ms = 5010u };
    im_input_event pa_m = { .kind = IM_INPUT_POINTER_MOVE, .device = IM_DEVICE_TOUCH, .pointer_id = 20u, .dev_x = 40 * IM_ONE, .dev_y = 60 * IM_ONE, .timestamp_ms = 5030u };
    im_input_event pb_m = { .kind = IM_INPUT_POINTER_MOVE, .device = IM_DEVICE_TOUCH, .pointer_id = 21u, .dev_x = 120 * IM_ONE, .dev_y = 60 * IM_ONE, .timestamp_ms = 5040u };
    im_input_event pa_u = { .kind = IM_INPUT_POINTER_UP,   .device = IM_DEVICE_TOUCH, .pointer_id = 20u, .dev_x = 40 * IM_ONE, .dev_y = 60 * IM_ONE, .timestamp_ms = 5060u };
    im_input_event pb_u = { .kind = IM_INPUT_POINTER_UP,   .device = IM_DEVICE_TOUCH, .pointer_id = 21u, .dev_x = 120 * IM_ONE, .dev_y = 60 * IM_ONE, .timestamp_ms = 5070u };
    (void)im_input_route(&router, &pa_d);
    (void)im_input_route(&router, &pb_d);
    (void)im_input_route(&router, &pa_m);
    (void)im_input_route(&router, &pb_m);
    if (glog.items[glog.count - 1].kind != IM_GESTURE_PINCH_DELTA ||
        glog.items[glog.count - 1].scale < (2 * IM_ONE - 1024) ||
        glog.items[glog.count - 1].scale > (2 * IM_ONE + 1024)) return 30;
    im_input_result r_pa = im_input_route(&router, &pa_u);
    im_input_result r_pb = im_input_route(&router, &pb_u);
    if (r_pa.outcome == IM_INPUT_OUTCOME_CLICK || r_pb.outcome == IM_INPUT_OUTCOME_CLICK) return 31;

    /* 4f. Clean cancellation with recognizer ATTACHED: cancel finger 401 mid-pinch -> ends pinch,
           leaves no stale capture on 401, and 402 stays active until released cleanly (no click). */
    im_input_event p2a_d = { .kind = IM_INPUT_POINTER_DOWN,   .device = IM_DEVICE_TOUCH, .pointer_id = 401u, .dev_x = 50 * IM_ONE, .dev_y = 50 * IM_ONE, .timestamp_ms = 6500u };
    im_input_event p2b_d = { .kind = IM_INPUT_POINTER_DOWN,   .device = IM_DEVICE_TOUCH, .pointer_id = 402u, .dev_x = 240 * IM_ONE, .dev_y = 50 * IM_ONE, .timestamp_ms = 6510u };
    im_input_event p2a_x = { .kind = IM_INPUT_POINTER_CANCEL, .device = IM_DEVICE_TOUCH, .pointer_id = 401u, .dev_x = 50 * IM_ONE, .dev_y = 50 * IM_ONE, .timestamp_ms = 6550u };
    im_input_event p2b_u = { .kind = IM_INPUT_POINTER_UP,     .device = IM_DEVICE_TOUCH, .pointer_id = 402u, .dev_x = 240 * IM_ONE, .dev_y = 50 * IM_ONE, .timestamp_ms = 6570u };
    (void)im_input_route(&router, &p2a_d);
    (void)im_input_route(&router, &p2b_d);
    if (!gest.pinch_active) return 48;
    (void)im_input_route(&router, &p2a_x);
    if (gest.pinch_active || im_input_captured_node(&router, 401u) != NULL) return 49;
    if (im_input_captured_node(&router, 402u) != btn2) return 46;
    im_input_result r_p2b = im_input_route(&router, &p2b_u);
    if (r_p2b.outcome == IM_INPUT_OUTCOME_CLICK || gest.active_count != 0u) return 50;

    /* 4g. Uncaptured empty-space tap balances recognizer so next tap on btn does NOT start a phantom pinch. */
    im_input_event emp_d = { .kind = IM_INPUT_POINTER_DOWN, .device = IM_DEVICE_TOUCH, .pointer_id = 501u, .dev_x = 5 * IM_ONE, .dev_y = 5 * IM_ONE, .timestamp_ms = 6700u };
    im_input_event emp_u = { .kind = IM_INPUT_POINTER_UP,   .device = IM_DEVICE_TOUCH, .pointer_id = 501u, .dev_x = 5 * IM_ONE, .dev_y = 5 * IM_ONE, .timestamp_ms = 6730u };
    (void)im_input_route(&router, &emp_d);
    (void)im_input_route(&router, &emp_u);
    if (gest.active_count != 0u) return 58;

    /* 4h. Mouse press held while two-finger touch pinch occurs does NOT suppress the mouse click. */
    im_input_event md0 = { .kind = IM_INPUT_POINTER_DOWN, .device = IM_DEVICE_MOUSE, .pointer_id = 0u, .dev_x = 240 * IM_ONE, .dev_y = 50 * IM_ONE, .timestamp_ms = 6800u };
    im_input_event tp1 = { .kind = IM_INPUT_POINTER_DOWN, .device = IM_DEVICE_TOUCH, .pointer_id = 511u, .dev_x = 50 * IM_ONE, .dev_y = 50 * IM_ONE, .timestamp_ms = 6810u };
    im_input_event tp2 = { .kind = IM_INPUT_POINTER_DOWN, .device = IM_DEVICE_TOUCH, .pointer_id = 512u, .dev_x = 90 * IM_ONE, .dev_y = 50 * IM_ONE, .timestamp_ms = 6820u };
    im_input_event tp1u = { .kind = IM_INPUT_POINTER_UP,  .device = IM_DEVICE_TOUCH, .pointer_id = 511u, .dev_x = 50 * IM_ONE, .dev_y = 50 * IM_ONE, .timestamp_ms = 6840u };
    im_input_event tp2u = { .kind = IM_INPUT_POINTER_UP,  .device = IM_DEVICE_TOUCH, .pointer_id = 512u, .dev_x = 90 * IM_ONE, .dev_y = 50 * IM_ONE, .timestamp_ms = 6850u };
    im_input_event mu0 = { .kind = IM_INPUT_POINTER_UP,   .device = IM_DEVICE_MOUSE, .pointer_id = 0u, .dev_x = 240 * IM_ONE, .dev_y = 50 * IM_ONE, .timestamp_ms = 6860u };
    (void)im_input_route(&router, &md0);
    (void)im_input_route(&router, &tp1);
    (void)im_input_route(&router, &tp2);
    (void)im_input_route(&router, &tp1u);
    (void)im_input_route(&router, &tp2u);
    im_input_result r_mouse = im_input_route(&router, &mu0);
    if (r_mouse.outcome != IM_INPUT_OUTCOME_CLICK || r_mouse.target != btn2) return 59;

    /* 4i. Drag -> second finger emits IM_GESTURE_DRAG_END before IM_GESTURE_PINCH_START;
           pause 1000 ms after dragging before lifting yields zero release velocity. */
    glog.count = 0;
    im_input_event dr1 = { .kind = IM_INPUT_POINTER_DOWN, .device = IM_DEVICE_TOUCH, .pointer_id = 521u, .dev_x = 40 * IM_ONE, .dev_y = 50 * IM_ONE, .timestamp_ms = 7100u };
    im_input_event dr2 = { .kind = IM_INPUT_POINTER_MOVE, .device = IM_DEVICE_TOUCH, .pointer_id = 521u, .dev_x = 80 * IM_ONE, .dev_y = 50 * IM_ONE, .timestamp_ms = 7120u };
    im_input_event dr3 = { .kind = IM_INPUT_POINTER_DOWN, .device = IM_DEVICE_TOUCH, .pointer_id = 522u, .dev_x = 120 * IM_ONE, .dev_y = 50 * IM_ONE, .timestamp_ms = 7140u };
    im_input_event dr1u = { .kind = IM_INPUT_POINTER_UP,  .device = IM_DEVICE_TOUCH, .pointer_id = 521u, .dev_x = 80 * IM_ONE, .dev_y = 50 * IM_ONE, .timestamp_ms = 7160u };
    im_input_event dr2u = { .kind = IM_INPUT_POINTER_UP,  .device = IM_DEVICE_TOUCH, .pointer_id = 522u, .dev_x = 120 * IM_ONE, .dev_y = 50 * IM_ONE, .timestamp_ms = 7170u };
    (void)im_input_route(&router, &dr1);
    (void)im_input_route(&router, &dr2);
    (void)im_input_route(&router, &dr3);
    if (glog.count < 3 || glog.items[glog.count - 2].kind != IM_GESTURE_DRAG_END ||
        glog.items[glog.count - 1].kind != IM_GESTURE_PINCH_START) return 60;
    (void)im_input_route(&router, &dr1u);
    (void)im_input_route(&router, &dr2u);

    glog.count = 0;
    im_input_event dp1 = { .kind = IM_INPUT_POINTER_DOWN, .device = IM_DEVICE_TOUCH, .pointer_id = 523u, .dev_x = 40 * IM_ONE, .dev_y = 50 * IM_ONE, .timestamp_ms = 7300u };
    im_input_event dp2 = { .kind = IM_INPUT_POINTER_MOVE, .device = IM_DEVICE_TOUCH, .pointer_id = 523u, .dev_x = 100 * IM_ONE, .dev_y = 50 * IM_ONE, .timestamp_ms = 7320u };
    im_input_event dp3 = { .kind = IM_INPUT_POINTER_UP,   .device = IM_DEVICE_TOUCH, .pointer_id = 523u, .dev_x = 100 * IM_ONE, .dev_y = 50 * IM_ONE, .timestamp_ms = 8320u };
    (void)im_input_route(&router, &dp1);
    (void)im_input_route(&router, &dp2);
    (void)im_input_route(&router, &dp3);
    if (glog.count < 2 || glog.items[glog.count - 1].kind != IM_GESTURE_DRAG_END ||
        glog.items[glog.count - 1].velocity_x != 0 || glog.items[glog.count - 1].velocity_y != 0) return 61;

    /* 4j. Custom control consuming PointerDown still gets accurate non-zero local coordinates on PointerMove. */
    custom_drag_ctx cd = { 0 };
    im_input_router_set_handler(&router, custom_drag_handler, &cd);
    im_input_event cm_d = { .kind = IM_INPUT_POINTER_DOWN, .device = IM_DEVICE_MOUSE, .pointer_id = 0u, .dev_x = 30 * IM_ONE, .dev_y = 30 * IM_ONE, .timestamp_ms = 8500u };
    im_input_event cm_m = { .kind = IM_INPUT_POINTER_MOVE, .device = IM_DEVICE_MOUSE, .pointer_id = 0u, .dev_x = 75 * IM_ONE, .dev_y = 65 * IM_ONE, .timestamp_ms = 8520u };
    im_input_event cm_u = { .kind = IM_INPUT_POINTER_UP,   .device = IM_DEVICE_MOUSE, .pointer_id = 0u, .dev_x = 75 * IM_ONE, .dev_y = 65 * IM_ONE, .timestamp_ms = 8540u };
    (void)im_input_route(&router, &cm_d);
    (void)im_input_route(&router, &cm_m);
    (void)im_input_route(&router, &cm_u);
    if (cd.down_seen != 1 || cd.move_seen != 1 || cd.last_lx != 55 * IM_ONE || cd.last_ly != 45 * IM_ONE) return 62;
    im_input_router_set_handler(&router, NULL, NULL);

    /* 4k. Removing a captured target cancels the recognizer contact (no late hold at +900 ms). */
    im_node *temp_btn = im_tree_create_node(&tree, IM_ELEM_BUTTON, "TempBtn");
    temp_btn->width = 60 * IM_ONE;
    temp_btn->height = 60 * IM_ONE;
    temp_btn->margin = (im_thickness){ 20 * IM_ONE, 160 * IM_ONE, 0, 0 };
    im_tree_append_child(&tree, root, temp_btn);
    im_layout_run(&tree, root, 360 * IM_ONE, 260 * IM_ONE, IM_ONE);
    im_input_event rm_d = { .kind = IM_INPUT_POINTER_DOWN, .device = IM_DEVICE_TOUCH, .pointer_id = 530u, .dev_x = 40 * IM_ONE, .dev_y = 180 * IM_ONE, .timestamp_ms = 9000u };
    (void)im_input_route(&router, &rm_d);
    im_tree_remove_child(&tree, root, temp_btn);
    im_tree_destroy_subtree(&tree, temp_btn);
    if (gest.active_count != 0u || im_gesture_tick(&gest, 9900u, NULL)) return 63;

    /* 4l. Tap callback destroying the captured node during IM_INPUT_POINTER_UP does not UAF or crash. */
    im_node *kill_btn = im_tree_create_node(&tree, IM_ELEM_BUTTON, "KillBtn");
    kill_btn->width = 60 * IM_ONE;
    kill_btn->height = 60 * IM_ONE;
    kill_btn->margin = (im_thickness){ 20 * IM_ONE, 160 * IM_ONE, 0, 0 };
    im_tree_append_child(&tree, root, kill_btn);
    im_layout_run(&tree, root, 360 * IM_ONE, 260 * IM_ONE, IM_ONE);
    destroy_on_tap_ctx dtc = { .tree = &tree, .parent = root, .target = kill_btn, .fired = 0 };
    im_gesture_set_callback(&gest, on_gest_destroy_target, &dtc);
    im_input_event kd = { .kind = IM_INPUT_POINTER_DOWN, .device = IM_DEVICE_TOUCH, .pointer_id = 531u, .dev_x = 40 * IM_ONE, .dev_y = 180 * IM_ONE, .timestamp_ms = 10000u };
    im_input_event ku = { .kind = IM_INPUT_POINTER_UP,   .device = IM_DEVICE_TOUCH, .pointer_id = 531u, .dev_x = 40 * IM_ONE, .dev_y = 180 * IM_ONE, .timestamp_ms = 10030u };
    (void)im_input_route(&router, &kd);
    im_input_result r_kill = im_input_route(&router, &ku);
    if (dtc.fired != 1 || r_kill.target != NULL || r_kill.outcome == IM_INPUT_OUTCOME_CLICK) return 64;
    im_gesture_set_callback(&gest, on_gest, &glog);

    /* Subsequent fresh tap on same pointer_id 301 works cleanly. */
    im_input_event c1_d2 = { .kind = IM_INPUT_POINTER_DOWN, .device = IM_DEVICE_TOUCH, .pointer_id = 301u, .dev_x = 50 * IM_ONE, .dev_y = 50 * IM_ONE, .timestamp_ms = 11000u };
    im_input_event c1_u2 = { .kind = IM_INPUT_POINTER_UP,   .device = IM_DEVICE_TOUCH, .pointer_id = 301u, .dev_x = 50 * IM_ONE, .dev_y = 50 * IM_ONE, .timestamp_ms = 11040u };
    (void)im_input_route(&router, &c1_d2);
    im_input_result r_next = im_input_route(&router, &c1_u2);
    if (r_next.outcome != IM_INPUT_OUTCOME_CLICK) return 35;

    /* 5. Scroll inertia & over-scroll bounce + 32-bit rollover + fresh-input interruption via im_input_route. */
    im_scroll_inertia in;
    im_scroll_inertia_start(&in, 0, 1200 * IM_ONE, 0, 2000 * IM_ONE, 0u);
    im_fixed p100 = im_scroll_inertia_eval_at(&in, 100u);
    im_fixed p500 = im_scroll_inertia_eval_at(&in, 500u);
    im_fixed p3000 = im_scroll_inertia_eval_at(&in, 3000u);
    if (p100 <= 0 || p500 <= p100 || p3000 <= p500 || p3000 > 700 * IM_ONE) return 36;

    /* 32-bit rollover across UINT32_MAX - 10 -> 20 ms advances inertia cleanly. */
    im_scroll_inertia rin;
    im_scroll_inertia_start(&rin, 0, 1200 * IM_ONE, 0, 2000 * IM_ONE, 0xFFFFFFF5u);
    im_fixed rpos = 0;
    if (!im_scroll_inertia_step(&rin, 20u, &rpos) || rpos <= 0) return 65;

    /* Over-scroll bounce: start near max_offset (1950) with +1500 DIP/s -> overshoots > 2000, springs back to 2000. */
    im_scroll_inertia bin;
    im_scroll_inertia_start(&bin, 1950 * IM_ONE, 1500 * IM_ONE, 0, 2000 * IM_ONE, 0u);
    im_fixed peak = 0;
    for (uint32_t t = 16u; t <= 1500u; t += 16u) {
        im_fixed pos = 0;
        (void)im_scroll_inertia_step(&bin, t, &pos);
        if (pos > peak) peak = pos;
    }
    if (!bin.bounced || peak <= 2005 * IM_ONE || bin.active || bin.pos != 2000 * IM_ONE) return 37;

    /* Boundary-crossing continuity: non-mutating eval_at and delayed first-frame step have no jump across 30/50/51 ms. */
    im_scroll_inertia cin;
    im_scroll_inertia_start(&cin, 2000 * IM_ONE, (im_fixed)(666.67 * (double)IM_ONE), 0, 2000 * IM_ONE, 0u);
    im_fixed prev_e = 2000 * IM_ONE;
    for (uint32_t t = 1u; t <= 80u; t++) {
        im_fixed cur_e = im_scroll_inertia_eval_at(&cin, t);
        im_fixed diff = (cur_e >= prev_e) ? (cur_e - prev_e) : (prev_e - cur_e);
        if (diff > IM_ONE) return 71;
        prev_e = cur_e;
    }
    if (im_scroll_inertia_eval_at(&cin, 51u) <= im_scroll_inertia_eval_at(&cin, 50u)) return 72;
    im_scroll_inertia d50 = cin, d51 = cin;
    im_fixed p50 = 0, p51 = 0;
    (void)im_scroll_inertia_step(&d50, 50u, &p50);
    (void)im_scroll_inertia_step(&d51, 51u, &p51);
    if (p51 <= p50 || (p51 - p50) > IM_ONE) return 73;

    /* Interruption by fresh touch, mouse press, and precision wheel routed through im_input_route. */
    im_scroll_inertia iin;
    im_scroll_inertia_start(&iin, 0, 1200 * IM_ONE, 0, 2000 * IM_ONE, 12000u);
    im_gesture_bind_inertia(&gest, NULL, &iin);
    if (!im_gesture_on_frame(&gest, 12080u, NULL) || iin.pos <= 0 || !iin.active) return 38;
    im_fixed mid = iin.pos;
    im_input_event stop_ev = { .kind = IM_INPUT_POINTER_DOWN, .device = IM_DEVICE_TOUCH, .pointer_id = 600u, .dev_x = 50 * IM_ONE, .dev_y = 50 * IM_ONE, .timestamp_ms = 12090u };
    (void)im_input_route(&router, &stop_ev);
    if (iin.active) return 66;
    im_fixed after = 0;
    if (im_scroll_inertia_step(&iin, 12400u, &after) || after != mid) return 39;

    /* Mixed-device interruption: fresh mouse press stops active inertia immediately with zero further motion. */
    im_scroll_inertia_start(&iin, 0, 1200 * IM_ONE, 0, 2000 * IM_ONE, 13000u);
    if (!im_gesture_on_frame(&gest, 13060u, NULL) || !iin.active) return 67;
    mid = iin.pos;
    im_input_event stop_mouse = { .kind = IM_INPUT_POINTER_DOWN, .device = IM_DEVICE_MOUSE, .pointer_id = 0u, .dev_x = 50 * IM_ONE, .dev_y = 50 * IM_ONE, .timestamp_ms = 13070u };
    (void)im_input_route(&router, &stop_mouse);
    if (iin.active || im_scroll_inertia_step(&iin, 13400u, &after) || after != mid) return 68;
    im_input_event stop_mouse_u = { .kind = IM_INPUT_POINTER_UP, .device = IM_DEVICE_MOUSE, .pointer_id = 0u, .dev_x = 50 * IM_ONE, .dev_y = 50 * IM_ONE, .timestamp_ms = 13080u };
    (void)im_input_route(&router, &stop_mouse_u);

    /* Mixed-device interruption: fresh precision wheel event stops active inertia immediately. */
    im_scroll_inertia_start(&iin, 0, 1200 * IM_ONE, 0, 2000 * IM_ONE, 14000u);
    if (!im_gesture_on_frame(&gest, 14060u, NULL) || !iin.active) return 69;
    mid = iin.pos;
    im_input_event stop_wheel = { .kind = IM_INPUT_POINTER_WHEEL, .device = IM_DEVICE_MOUSE, .dev_x = 50 * IM_ONE, .dev_y = 50 * IM_ONE, .wheel_dy = 15, .wheel_is_precise = true, .timestamp_ms = 14070u };
    (void)im_input_route(&router, &stop_wheel);
    if (iin.active || im_scroll_inertia_step(&iin, 14400u, &after) || after != mid) return 70;
    im_gesture_bind_inertia(&gest, NULL, NULL);

    /* Negative client coordinate at 150% DPI through to_dip does not UB/fail. */
    im_input_event neg_ev = { .kind = IM_INPUT_POINTER_MOVE, .device = IM_DEVICE_TOUCH, .pointer_id = 600u, .dev_x = -IM_ONE, .dev_y = -IM_ONE, .timestamp_ms = 12100u };
    (void)im_gesture_process(&gest, &neg_ev, (3 * IM_ONE) / 2, NULL);
    im_input_event neg_u = { .kind = IM_INPUT_POINTER_UP, .device = IM_DEVICE_TOUCH, .pointer_id = 600u, .dev_x = -IM_ONE, .dev_y = -IM_ONE, .timestamp_ms = 12110u };
    (void)im_input_route(&router, &neg_u);

    im_input_router_destroy(&router);
    im_focus_destroy(&fm);
    im_tree_destroy(&tree);
    put_s("test_pointer: ALL PASSED\n");
    return 0;
}
