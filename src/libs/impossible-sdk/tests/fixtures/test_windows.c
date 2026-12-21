/* D07 T01 s1: multi-window lifecycle, callback-reentrant close, isolated draw failure,
   owned non-activating pop-ups, multi-monitor mixed-DPI placement, named errors, frame controls, and icons. */
#include <impossible/base.h>
#include <impossible/pointer.h>
#include <impossible/window.h>
#include <impossible/win_host.h>
#include "../../src/window_state.h"
#include "../../ui/engine.h"
#include "../../ui/popup.h"
#include <stddef.h>
#include <windows.h>

/* D07 T01 s22: C23 compile-time ABI assertions for preserved enum values and append-only field layouts. */
_Static_assert(IM_POINTER_MOVE == 0, "IM_POINTER_MOVE == 0");
_Static_assert(IM_POINTER_DOWN == 1, "IM_POINTER_DOWN == 1");
_Static_assert(IM_POINTER_UP == 2, "IM_POINTER_UP == 2");
_Static_assert(IM_KEY_DOWN == 3, "IM_KEY_DOWN == 3");
_Static_assert(IM_THEME_CHANGED == 4, "IM_THEME_CHANGED == 4");
_Static_assert(IM_POINTER_CANCEL == 5, "IM_POINTER_CANCEL == 5");
_Static_assert(IM_POINTER_WHEEL == 6, "IM_POINTER_WHEEL == 6");
_Static_assert(IM_TOUCH_DOWN == 7, "IM_TOUCH_DOWN == 7");
_Static_assert(IM_TOUCH_MOVE == 8, "IM_TOUCH_MOVE == 8");
_Static_assert(IM_TOUCH_UP == 9, "IM_TOUCH_UP == 9");
_Static_assert(IM_TOUCH_CANCEL == 10, "IM_TOUCH_CANCEL == 10");
_Static_assert(IM_KEY_UP == 11, "IM_KEY_UP == 11");
_Static_assert(IM_TEXT_INPUT == 12, "IM_TEXT_INPUT == 12");
_Static_assert(IM_DPI_CHANGED == 13, "IM_DPI_CHANGED == 13");
_Static_assert(IM_WINDOW_FOCUS_LOST == 14, "IM_WINDOW_FOCUS_LOST == 14");
_Static_assert(IM_WINDOW_ACTIVE_CHANGED == 15, "IM_WINDOW_ACTIVE_CHANGED == 15");
_Static_assert(IM_POINTER_LEAVE == 16, "IM_POINTER_LEAVE == 16");
_Static_assert(offsetof(im_event, kind) == 0, "im_event.kind == 0");
_Static_assert(offsetof(im_event, x) == 4, "im_event.x == 4");
_Static_assert(offsetof(im_event, y) == 8, "im_event.y == 8");
_Static_assert(offsetof(im_event, key) == 12, "im_event.key == 12");
_Static_assert(offsetof(im_event, dx) == 16, "im_event.dx == 16");
_Static_assert(offsetof(im_event, dy) == 20, "im_event.dy == 20");
_Static_assert(offsetof(im_event, codepoint) == 24, "im_event.codepoint == 24");
_Static_assert(offsetof(im_event, pointer_id) == 28, "im_event.pointer_id == 28");
_Static_assert(offsetof(im_event, mods) == 32, "im_event.mods == 32");
_Static_assert(offsetof(im_event, dpi) == 36, "im_event.dpi == 36");
_Static_assert(offsetof(im_event, scale) == 40, "im_event.scale == 40");
_Static_assert(offsetof(im_event, timestamp_ms) == 44, "im_event.timestamp_ms == 44");
_Static_assert(offsetof(im_event, pointer_kind) == 48, "im_event.pointer_kind == 48");
_Static_assert(offsetof(im_event, pointer_valid_mask) == 52, "im_event.pointer_valid_mask == 52");
_Static_assert(offsetof(im_event, pressure) == 56, "im_event.pressure == 56");
_Static_assert(offsetof(im_event, tilt_x) == 60, "im_event.tilt_x == 60");
_Static_assert(offsetof(im_event, tilt_y) == 64, "im_event.tilt_y == 64");
_Static_assert(offsetof(im_event, pen_flags) == 68, "im_event.pen_flags == 68");
_Static_assert(offsetof(im_event, wheel_is_precise) == 72, "im_event.wheel_is_precise == 72");
_Static_assert(offsetof(im_event, active) == 73, "im_event.active == 73");
_Static_assert(offsetof(im_event, mouse_button) == 76, "im_event.mouse_button == 76");
_Static_assert(offsetof(im_event, mouse_buttons) == 80, "im_event.mouse_buttons == 80");
_Static_assert(offsetof(im_event, is_double_click) == 84, "im_event.is_double_click == 84");
_Static_assert(sizeof(im_event) == 88, "sizeof(im_event) == 88");
_Static_assert(_Alignof(im_event) == 4, "alignof(im_event) == 4");
_Static_assert(offsetof(im_window, title) == 0, "im_window.title == 0");
_Static_assert(offsetof(im_window, last_error) > offsetof(im_window, title_bar_height), "im_window.last_error");
_Static_assert(offsetof(im_window, active) > offsetof(im_window, last_error), "im_window.active appended");

static void write_str(const char *s) {
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD n = 0;
    while (s[n]) n++;
    DWORD written = 0;
    WriteFile(out, s, n, &written, NULL);
}

#define CHECK(cond, msg) do { if (!(cond)) { write_str("FAIL: " msg "\n"); return 1; } } while (0)

static bool str_eq(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a && *b) { if (*a != *b) return false; a++; b++; }
    return *a == *b;
}

/* ---------- 1. Portable multi-monitor mixed-DPI placement oracle (ui/popup.c) ---------- */

static int test_popup_placement_oracle(void) {
    /* Left monitor: negative origin [-1920, 0) x [0, 1040) (40 px bottom taskbar) at 150% (144 DPI).
       Right monitor: [0, 1920) x [40, 1080) (40 px top taskbar) at 100% (96 DPI).
       Third monitor above right: [0, 2560) x [-1440, 0) at 200% (192 DPI). */
    im_popup_monitor mons[3] = {
        { .work_area = { -1920, 0, 0, 1040 }, .dpi = 144 },
        { .work_area = { 0, 40, 1920, 1080 }, .dpi = 96 },
        { .work_area = { 0, -1440, 2560, 0 }, .dpi = 192 },
    };
    im_popup_rect out = {0};
    int32_t dpi = 0;

    /* Scale helper rounding: 101 DIPs at 144 DPI = (101*144+48)/96 = 152 px; 100 DIPs at 144 DPI = 150 px. */
    CHECK(im_popup_scale_dip(100, 144) == 150, "scale 100 DIP @ 150% == 150");
    CHECK(im_popup_scale_dip(101, 144) == 152, "scale 101 DIP @ 150% == 152 (round-to-nearest)");
    CHECK(im_popup_scale_dip(100, 192) == 200, "scale 100 DIP @ 200% == 200");

    /* Left monitor (150%, negative X): bottom-right edge flips ABOVE and clamps right edge to 0. */
    CHECK(im_popup_place((im_popup_rect){ -120, 960, -20, 1000 }, 200, 100, IM_POPUP_BELOW, mons, 3, &out, &dpi),
          "left monitor bottom-right placement");
    CHECK(dpi == 144, "left monitor selects 144 DPI");
    /* 200*1.5 = 300 wide, 100*1.5 = 150 tall; below 1000 overflows 1040 -> flips above to 960-150=810; X clamped to -300..0. */
    CHECK(out.left == -300 && out.top == 810 && out.right == 0 && out.bottom == 960,
          "left monitor bottom-right exact rect [-300,810,0,960)");

    /* Left monitor top-left edge with IM_POPUP_ABOVE flips BELOW. */
    CHECK(im_popup_place((im_popup_rect){ -1920, 10, -1800, 40 }, 100, 80, IM_POPUP_ABOVE, mons, 3, &out, &dpi),
          "left monitor top-left placement");
    CHECK(dpi == 144 && out.left == -1920 && out.top == 40 && out.right == -1770 && out.bottom == 160,
          "left monitor top-left flips below to [-1920,40,-1770,160)");

    /* Right monitor (100%, top taskbar y=40): IM_POPUP_ABOVE near top taskbar flips BELOW. */
    CHECK(im_popup_place((im_popup_rect){ 50, 50, 150, 80 }, 120, 60, IM_POPUP_ABOVE, mons, 3, &out, &dpi),
          "right monitor top taskbar flip");
    CHECK(dpi == 96 && out.left == 50 && out.top == 80 && out.right == 170 && out.bottom == 140,
          "right monitor top taskbar flips below to [50,80,170,140)");

    /* Right monitor right edge with IM_POPUP_RIGHT flips LEFT. */
    CHECK(im_popup_place((im_popup_rect){ 1850, 200, 1910, 240 }, 200, 100, IM_POPUP_RIGHT, mons, 3, &out, &dpi),
          "right monitor right edge flip left");
    CHECK(dpi == 96 && out.left == 1650 && out.top == 200 && out.right == 1850 && out.bottom == 300,
          "right monitor right edge flips left to [1650,200,1850,300)");

    /* Left edge of right monitor with IM_POPUP_LEFT flips RIGHT inside right monitor (never bleeds into left monitor). */
    CHECK(im_popup_place((im_popup_rect){ 10, 200, 80, 240 }, 200, 100, IM_POPUP_LEFT, mons, 3, &out, &dpi),
          "right monitor left seam flips right");
    CHECK(dpi == 96 && out.left == 80 && out.top == 200 && out.right == 280 && out.bottom == 300,
          "right monitor left seam exact rect [80,200,280,300)");

    /* Straddling seam where center and largest overlap DISAGREE:
       monitor 0 is [-1920, 0) x [0, 1040) (144 DPI), monitor 1 is [0, 1920) x [40, 1080) (96 DPI).
       Anchor [-10, 0, 20, 40]: center is (+5, 20) which is above monitor 1's work_area top=40,
       while overlap with monitor 0 is 10x40=400 vs monitor 1 is 0 -> selects monitor 0 (144 DPI). */
    CHECK(im_popup_place((im_popup_rect){ -10, 0, 20, 40 }, 100, 50, IM_POPUP_BELOW, mons, 3, &out, &dpi),
          "center-vs-overlap disagreement selects largest overlap monitor 0");
    CHECK(dpi == 144 && out.left == -150 && out.top == 40 && out.right == 0 && out.bottom == 115,
          "overlap winner monitor 0 exact rect [-150,40,0,115)");

    /* Straddling seam [-40, 120) x [200, 240): overlap with monitor 1 (120*40=4800) > monitor 0 (40*40=1600) -> monitor 1 (96 DPI). */
    CHECK(im_popup_place((im_popup_rect){ -40, 200, 120, 240 }, 100, 50, IM_POPUP_BELOW, mons, 3, &out, &dpi),
          "straddling seam selects monitor with largest overlap");
    CHECK(dpi == 96 && out.left == 0 && out.top == 240 && out.right == 100 && out.bottom == 290,
          "straddling seam clamped wholly inside right monitor [0,240,100,290)");

    /* Off-screen anchor far left (-3000, 500) picks nearest monitor 0 (144 DPI) and clamps wholly inside it. */
    CHECK(im_popup_place((im_popup_rect){ -3000, 500, -2950, 520 }, 100, 100, IM_POPUP_AT_POINT, mons, 3, &out, &dpi),
          "off-screen anchor selects nearest monitor");
    CHECK(dpi == 144 && out.left == -1920 && out.top == 500 && out.right == -1770 && out.bottom == 650,
          "off-screen anchor clamped inside left monitor");

    /* Oversized pop-up (3000x2000 DIPs on 200% monitor 2) clamps wholly to monitor 2 work area [0,-1440,2560,0). */
    CHECK(im_popup_place((im_popup_rect){ 100, -500, 200, -450 }, 3000, 2000, IM_POPUP_BELOW, mons, 3, &out, &dpi),
          "oversized popup clamps to work area");
    CHECK(dpi == 192 && out.left == 0 && out.top == -1440 && out.right == 2560 && out.bottom == 0,
          "oversized popup exact clamped rect [0,-1440,2560,0)");

    /* Reopened-twice class regression: 1-pixel anchor inside a right-docked taskbar on left monitor [-1920,-40)
       with adjacent right monitor work area starting at x=0 -> nearest work area is right monitor (96 DPI). */
    im_popup_monitor seam_mons[2] = {
        { .work_area = { -1920, 0, -40, 1080 }, .dpi = 144 },
        { .work_area = { 0, 0, 1920, 1080 }, .dpi = 96 },
    };
    CHECK(im_popup_select_monitor((im_popup_rect){ -1, 500, 0, 501 }, seam_mons, 2) == 1,
          "1-px anchor in right-docked taskbar selects nearest work area on adjacent right monitor");
    CHECK(im_popup_place((im_popup_rect){ -1, 500, 0, 501 }, 100, 60, IM_POPUP_BELOW, seam_mons, 2, &out, &dpi),
          "taskbar seam placement succeeds on adjacent right monitor");
    CHECK(dpi == 96 && out.left == 0 && out.top == 501 && out.right == 100 && out.bottom == 561,
          "taskbar seam exact rect [0,501,100,561) at 96 DPI");

    /* Invalid arguments refused. */
    CHECK(!im_popup_place((im_popup_rect){0, 0, 10, 10}, 0, 10, IM_POPUP_BELOW, mons, 3, &out, &dpi),
          "zero width refused");
    CHECK(!im_popup_place((im_popup_rect){0, 0, 10, 10}, 10, 10, IM_POPUP_BELOW, NULL, 3, &out, &dpi),
          "null monitors refused");
    return 0;
}

/* ---------- 1b. Native monitor collection & selection regressions (src/popup.c) ---------- */

typedef struct fake_desktop {
    RECT work[48];
    int32_t count;
    int32_t fail_info_at;
    bool fail_enum;
    int32_t enum_calls;
} fake_desktop;

static BOOL fake_enum_monitors(void *user, MONITORENUMPROC proc, LPARAM data) {
    fake_desktop *d = (fake_desktop *)user;
    d->enum_calls++;
    if (d->fail_enum) return FALSE;
    for (int32_t i = 0; i < d->count; i++) {
        HMONITOR hm = (HMONITOR)(uintptr_t)(0x1000u + (uintptr_t)i);
        RECT r = d->work[i];
        if (!proc(hm, NULL, &r, data)) return FALSE;
    }
    return TRUE;
}

static BOOL fake_get_monitor_info(void *user, HMONITOR mon, LPMONITORINFO info) {
    fake_desktop *d = (fake_desktop *)user;
    uintptr_t raw = (uintptr_t)mon;
    if (raw < 0x1000u) return FALSE;
    int32_t idx = (int32_t)(raw - 0x1000u);
    if (idx < 0 || idx >= d->count) return FALSE;
    if (d->fail_info_at == idx) return FALSE;
    info->rcMonitor = d->work[idx];
    info->rcWork = d->work[idx];
    info->dwFlags = (idx == 0) ? MONITORINFOF_PRIMARY : 0u;
    return TRUE;
}

static int test_native_monitor_collection(void) {
    /* 1) Right-docked taskbar 1-px seam through src/popup.c native collector. */
    fake_desktop seam = {
        .work = { { -1920, 0, -40, 1080 }, { 0, 0, 1920, 1080 } },
        .count = 2,
        .fail_info_at = -1,
        .fail_enum = false,
        .enum_calls = 0,
    };
    im_win_popup_monitor_ops seam_ops = {
        .enum_monitors = fake_enum_monitors,
        .get_monitor_info = fake_get_monitor_info,
        .user = &seam,
    };
    HMONITOR chosen = NULL;
    RECT work = {0};
    CHECK(im_win_popup_select_native_monitor(&seam_ops, -1, 500, 0, 501, &chosen, &work),
          "native collector succeeds on 1-px right-docked taskbar seam");
    CHECK(seam.enum_calls == 1, "native collector invokes EnumDisplayMonitors");
    CHECK(chosen == (HMONITOR)(uintptr_t)0x1001u,
          "native collector selects adjacent right monitor on 1-px taskbar seam");
    CHECK(work.left == 0 && work.top == 0 && work.right == 1920 && work.bottom == 1080,
          "native collector returns right monitor work area [0,0,1920,1080)");

    /* 2) 40-monitor display wall (> 32 monitors) selects monitor 37 without truncation. */
    fake_desktop wall = { .count = 40, .fail_info_at = -1, .fail_enum = false, .enum_calls = 0 };
    for (int32_t i = 0; i < 40; i++) {
        wall.work[i] = (RECT){ i * 1000, 0, (i + 1) * 1000, 1000 };
    }
    im_win_popup_monitor_ops wall_ops = {
        .enum_monitors = fake_enum_monitors,
        .get_monitor_info = fake_get_monitor_info,
        .user = &wall,
    };
    chosen = NULL;
    work = (RECT){0};
    CHECK(im_win_popup_select_native_monitor(&wall_ops, 37100, 200, 37200, 250, &chosen, &work),
          "native collector succeeds on 40-monitor display wall");
    CHECK(chosen == (HMONITOR)(uintptr_t)(0x1000u + 37u),
          "native collector selects 38th monitor (index 37) past 32-monitor threshold");
    CHECK(work.left == 37000 && work.top == 0 && work.right == 38000 && work.bottom == 1000,
          "native collector returns 38th monitor exact work area");

    /* 3) Failed GetMonitorInfoW on any monitor fails explicitly instead of selecting from a partial prefix. */
    fake_desktop fail_info = seam;
    fail_info.fail_info_at = 1;
    im_win_popup_monitor_ops fail_info_ops = {
        .enum_monitors = fake_enum_monitors,
        .get_monitor_info = fake_get_monitor_info,
        .user = &fail_info,
    };
    CHECK(!im_win_popup_select_native_monitor(&fail_info_ops, -1, 500, 0, 501, &chosen, &work),
          "native collector refuses partial list when GetMonitorInfoW fails");

    /* 4) Failed EnumDisplayMonitors fails explicitly instead of falling back to a single-monitor probe. */
    fake_desktop fail_enum = seam;
    fail_enum.fail_enum = true;
    im_win_popup_monitor_ops fail_enum_ops = {
        .enum_monitors = fake_enum_monitors,
        .get_monitor_info = fake_get_monitor_info,
        .user = &fail_enum,
    };
    CHECK(!im_win_popup_select_native_monitor(&fail_enum_ops, -1, 500, 0, 501, &chosen, &work),
          "native collector refuses failed EnumDisplayMonitors");

    return 0;
}

typedef struct fake_move_desktop {
    fake_desktop base;
    UINT dpi[2];
    RECT cur_rect;
    int fail_set_pos_call;
    int set_pos_calls;
} fake_move_desktop;

static int fake_best_monitor_index(const fake_move_desktop *d, RECT r) {
    int best = 0;
    int64_t best_area = -1;
    for (int i = 0; i < d->base.count; i++) {
        int32_t l = r.left > d->base.work[i].left ? r.left : d->base.work[i].left;
        int32_t t = r.top > d->base.work[i].top ? r.top : d->base.work[i].top;
        int32_t ri = r.right < d->base.work[i].right ? r.right : d->base.work[i].right;
        int32_t b = r.bottom < d->base.work[i].bottom ? r.bottom : d->base.work[i].bottom;
        int64_t area = (ri > l && b > t) ? (int64_t)(ri - l) * (int64_t)(b - t) : 0;
        if (area > best_area) {
            best_area = area;
            best = i;
        }
    }
    return best;
}

static BOOL fake_get_window_rect(void *user, HWND hwnd, LPRECT rect) {
    (void)hwnd;
    fake_move_desktop *d = (fake_move_desktop *)user;
    *rect = d->cur_rect;
    return TRUE;
}

static HMONITOR fake_monitor_from_window(void *user, HWND hwnd, DWORD flags) {
    (void)hwnd;
    (void)flags;
    fake_move_desktop *d = (fake_move_desktop *)user;
    return (HMONITOR)(uintptr_t)(0x1000u + (uintptr_t)fake_best_monitor_index(d, d->cur_rect));
}

static UINT fake_get_dpi_for_window(void *user, HWND hwnd) {
    (void)hwnd;
    fake_move_desktop *d = (fake_move_desktop *)user;
    return d->dpi[fake_best_monitor_index(d, d->cur_rect)];
}

static BOOL fake_set_window_pos(void *user, HWND hwnd, HWND insert_after, int x, int y, int cx, int cy, UINT flags) {
    (void)hwnd;
    (void)insert_after;
    fake_move_desktop *d = (fake_move_desktop *)user;
    d->set_pos_calls++;
    if (d->fail_set_pos_call > 0 && d->set_pos_calls == d->fail_set_pos_call) return FALSE;
    int w = (flags & SWP_NOSIZE) ? (d->cur_rect.right - d->cur_rect.left) : cx;
    int h = (flags & SWP_NOSIZE) ? (d->cur_rect.bottom - d->cur_rect.top) : cy;
    int nx = (flags & SWP_NOMOVE) ? d->cur_rect.left : x;
    int ny = (flags & SWP_NOMOVE) ? d->cur_rect.top : y;
    d->cur_rect = (RECT){ nx, ny, nx + w, ny + h };
    return TRUE;
}

static int test_native_cross_monitor_dpi_move(void) {
    /* 3,000-px wide pop-up on Monitor 1 ([0,0,3840,2160) @ 192 DPI) moves to Monitor 0 ([-1280,0,0,1080) @ 96 DPI)
       requesting 200x100 DIPs. If the probe kept SWP_NOSIZE, 1,720 px would still overlap Monitor 1 and
       fake_get_dpi_for_window would return 192 DPI (scaling 200 DIPs to 400 px instead of 200 px). */
    fake_move_desktop desk = {
        .base = {
            .work = { { -1280, 0, 0, 1080 }, { 0, 0, 3840, 2160 } },
            .count = 2,
            .fail_info_at = -1,
            .fail_enum = false,
            .enum_calls = 0,
        },
        .dpi = { 96u, 192u },
        .cur_rect = { 0, 100, 3000, 300 },
        .fail_set_pos_call = 0,
        .set_pos_calls = 0,
    };
    im_win_popup_place_ops ops = {
        .monitor = { .enum_monitors = fake_enum_monitors, .get_monitor_info = fake_get_monitor_info, .user = &desk.base },
        .get_window_rect = fake_get_window_rect,
        .monitor_from_window = fake_monitor_from_window,
        .get_dpi_for_window = fake_get_dpi_for_window,
        .set_window_pos = fake_set_window_pos,
        .user = &desk,
    };
    im_popup_bounds bounds = {0};
    bool needs_repaint = false;
    CHECK(im_win_popup_place_with_ops(&ops, (HWND)(uintptr_t)1u, NULL, -1200, 400, -1100, 450,
                                      200, 100, IM_POPUP_EDGE_BELOW, false, &bounds, &needs_repaint),
          "cross-monitor wide-popup move succeeds");
    CHECK(bounds.left == -1200 && bounds.top == 450 && bounds.right == -1000 && bounds.bottom == 550,
          "cross-monitor move scales 200x100 DIPs at destination 96 DPI (200x100 px), not source 192 DPI");
    CHECK(needs_repaint, "cross-monitor DPI change marks repaint needed");

    /* Rollback check 1: invalid placement after DPI probe restores exact original position AND 3000x200 size. */
    desk.cur_rect = (RECT){ 0, 100, 3000, 300 };
    desk.set_pos_calls = 0;
    CHECK(!im_win_popup_place_with_ops(&ops, (HWND)(uintptr_t)1u, NULL, -1200, 400, -1100, 450,
                                       0, 100, IM_POPUP_EDGE_BELOW, false, &bounds, &needs_repaint),
          "invalid width fails after DPI probe");
    CHECK(desk.cur_rect.left == 0 && desk.cur_rect.top == 100 &&
          desk.cur_rect.right == 3000 && desk.cur_rect.bottom == 300,
          "failed placement rolls back exact original rect [0,100,3000,300)");

    /* Rollback check 2: failed final SetWindowPos restores exact original position AND 3000x200 size. */
    desk.cur_rect = (RECT){ 0, 100, 3000, 300 };
    desk.set_pos_calls = 0;
    desk.fail_set_pos_call = 2; /* 1 = 1x1 probe, 2 = final placement fails, 3 = rollback */
    CHECK(!im_win_popup_place_with_ops(&ops, (HWND)(uintptr_t)1u, NULL, -1200, 400, -1100, 450,
                                       200, 100, IM_POPUP_EDGE_BELOW, false, &bounds, &needs_repaint),
          "failed final SetWindowPos returns false");
    CHECK(desk.cur_rect.left == 0 && desk.cur_rect.top == 100 &&
          desk.cur_rect.right == 3000 && desk.cur_rect.bottom == 300,
          "failed final SetWindowPos rolls back exact original rect [0,100,3000,300)");
    return 0;
}

/* ---------- 2. Multi-window, 100 simultaneous, self-close, failure isolation, named errors ---------- */

static void simple_paint(im_window *w, im_canvas *c) {
    if (w->user) (*(int *)w->user)++;
    if (c->pixels && c->width > 0 && c->height > 0) {
        c->pixels[0] = 0x00112233u;
    }
}

typedef struct self_close_ctx {
    int paints;
    int events;
    bool close_in_paint;
    bool close_in_event;
    bool nested_loop_rejected;
    im_window *sibling;
} self_close_ctx;

static void self_close_paint(im_window *w, im_canvas *c) {
    self_close_ctx *ctx = (self_close_ctx *)w->user;
    ctx->paints++;
    if (c->pixels && c->width > 0 && c->height > 0) c->pixels[0] = 0x00445566u;
    if (ctx->close_in_paint) {
        ctx->nested_loop_rejected = !im_window_run_loop();
        im_window_close(w);
    }
}

static bool self_close_event(im_window *w, const im_event *ev) {
    self_close_ctx *ctx = (self_close_ctx *)w->user;
    ctx->events++;
    if (ctx->close_in_event && ev->kind == IM_POINTER_DOWN) {
        im_window_close(w);
        return true;
    }
    return false;
}

typedef struct sib_ctx {
    int paints;
    int close_after;
} sib_ctx;

static void sibling_paint(im_window *w, im_canvas *c) {
    sib_ctx *ctx = (sib_ctx *)w->user;
    ctx->paints++;
    if (c->pixels && c->width > 0 && c->height > 0) c->pixels[0] = 0x00778899u;
    if (ctx->paints >= ctx->close_after) {
        im_window_close(w);
    } else {
        im_window_invalidate(w, 0, 0, c->width, c->height);
    }
}

static int test_multi_window_and_errors(void) {
    /* Empty run loop returns false. */
    CHECK(im_window_open_count() == 0, "starts with 0 open windows");
    CHECK(!im_window_run_loop(), "im_window_run_loop returns false when 0 windows open");

    /* Distinct named errors. */
    CHECK(im_window_last_error(NULL) == IM_WINDOW_ERR_NULL_WINDOW, "NULL window error code");
    CHECK(str_eq(im_window_error_name(IM_WINDOW_ERR_NULL_WINDOW), "null_window"), "null_window name");

    im_window bad_size = { .title = L"BadSize", .width = 0, .height = 50, .paint = simple_paint };
    CHECK(!im_window_open(&bad_size, false), "zero width open refused");
    CHECK(im_window_last_error(&bad_size) == IM_WINDOW_ERR_INVALID_SIZE, "invalid_size error code");
    CHECK(str_eq(im_window_error_name(bad_size.last_error), "invalid_size"), "invalid_size name");

    im_window no_paint = { .title = L"NoPaint", .width = 80, .height = 60, .paint = NULL };
    CHECK(!im_window_open(&no_paint, false), "missing paint open refused");
    CHECK(im_window_last_error(&no_paint) == IM_WINDOW_ERR_MISSING_PAINT, "missing_paint error code");
    CHECK(str_eq(im_window_error_name(no_paint.last_error), "missing_paint"), "missing_paint name");

    CHECK(!im_window_close(&no_paint), "closing unopened window refused");
    CHECK(im_window_last_error(&no_paint) == IM_WINDOW_ERR_NOT_OPEN, "not_open error code");

    /* 100 simultaneous windows on one thread. */
    static im_window w100[100];
    static int paints100[100];
    for (int i = 0; i < 100; i++) {
        paints100[i] = 0;
        w100[i] = (im_window){ .title = L"W100", .width = 48, .height = 48, .user = &paints100[i], .paint = simple_paint };
        CHECK(im_window_open(&w100[i], false), "open window in 100-window batch");
    }
    CHECK(im_window_open_count() == 100, "100 windows open simultaneously");

    /* Already-open refusal on w100[0]. */
    CHECK(!im_window_open(&w100[0], false), "already-open window refused");
    CHECK(im_window_last_error(&w100[0]) == IM_WINDOW_ERR_ALREADY_OPEN, "already_open error code");

    /* Closing one leaves the other 99 running and able to paint. */
    CHECK(im_window_close(&w100[0]), "close w100[0]");
    CHECK(im_window_open_count() == 99, "99 windows still open");
    CHECK(w100[0].state == NULL, "closed window state is NULL");
    CHECK(w100[50].state != NULL && w100[50].state->native != NULL, "sibling w100[50] stays open");

    /* Planted post-allocation CreateWindowExW failure rolls back count & state while 99 stay open, then retry succeeds. */
    im_window retry_w = { .title = L"Retry", .width = 64, .height = 64, .paint = simple_paint };
    im_win_test_fail_next_create(1);
    CHECK(!im_window_open(&retry_w, false), "planted create failure returns false");
    CHECK(im_window_last_error(&retry_w) == IM_WINDOW_ERR_CREATE_FAILED, "create_failed error code");
    CHECK(str_eq(im_window_error_name(retry_w.last_error), "create_failed"), "create_failed name");
    CHECK(retry_w.state == NULL, "failed create rolled back state to NULL");
    CHECK(im_window_open_count() == 99, "failed create rolled back open count");
    CHECK(im_window_open(&retry_w, false), "retry open after planted failure succeeds");
    CHECK(im_window_last_error(&retry_w) == IM_WINDOW_OK, "last_error cleared on successful retry");
    CHECK(im_window_open_count() == 100, "open count incremented on retry");
    CHECK(im_window_close(&retry_w), "close retry window");

    /* Close all remaining 99 windows before entering loop (verifies closing last window before loop does NOT poison next loop). */
    for (int i = 1; i < 100; i++) {
        CHECK(im_window_close(&w100[i]), "close remaining w100");
    }
    CHECK(im_window_open_count() == 0, "0 windows left after closing all 100");

    /* Reopen two windows: A self-closes inside paint (and verifies nested run_loop refused), B keeps painting 3 frames then closes. */
    self_close_ctx actx = { .close_in_paint = true };
    sib_ctx bctx = { .close_after = 3 };
    im_window wa = { .title = L"SelfClosePaint", .width = 64, .height = 64, .user = &actx, .paint = self_close_paint };
    im_window wb = { .title = L"SiblingB", .width = 64, .height = 64, .user = &bctx, .paint = sibling_paint };
    CHECK(im_window_open(&wa, false) && im_window_open(&wb, false), "open A and B");
    CHECK(im_window_run_loop(), "shared run loop completes cleanly after A self-closes in paint and B finishes");
    CHECK(actx.paints == 1 && actx.nested_loop_rejected && wa.state == NULL, "A self-closed in paint and rejected nested loop");
    CHECK(bctx.paints >= 3 && wb.state == NULL && im_window_open_count() == 0, "B painted >=3 frames after A closed");

    /* Self-close inside event (WM_LBUTTONDOWN) while sibling stays alive. */
    self_close_ctx ectx = { .close_in_event = true };
    im_window we = { .title = L"SelfCloseEvent", .width = 64, .height = 64, .user = &ectx, .paint = simple_paint, .event = self_close_event };
    int sp = 0;
    im_window ws = { .title = L"SiblingS", .width = 64, .height = 64, .user = &sp, .paint = simple_paint };
    CHECK(im_window_open(&we, false) && im_window_open(&ws, false), "open E and S");
    SendMessageW(we.state->native, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(10, 10));
    CHECK(ectx.events == 1 && we.state == NULL, "E self-closed safely on pointer down");
    CHECK(ws.state != NULL && im_window_open_count() == 1, "S stays open after E self-closes in event");
    CHECK(im_window_close(&ws), "close S");

    /* External non-zero WM_QUIT makes im_window_run_loop return false. */
    im_window wq = { .title = L"ExtQuit", .width = 64, .height = 64, .paint = simple_paint };
    CHECK(im_window_open(&wq, false), "open ExtQuit");
    PostQuitMessage(2);
    CHECK(!im_window_run_loop(), "external non-zero WM_QUIT returns false");
    CHECK(im_window_close(&wq), "close ExtQuit after external quit");
    CHECK(im_window_open_count() == 0, "0 open windows after ExtQuit cleanup");

    /* Planted draw failure on window A while sibling B continues painting and closes cleanly. */
    int da_paints = 0;
    sib_ctx db_ctx = { .close_after = 3 };
    im_window wda = { .title = L"DrawFailA", .width = 64, .height = 64, .user = &da_paints, .paint = simple_paint };
    im_window wdb = { .title = L"DrawOkB", .width = 64, .height = 64, .user = &db_ctx, .paint = sibling_paint };
    CHECK(im_window_open(&wda, false) && im_window_open(&wdb, false), "open DrawFailA and DrawOkB");
    im_win_test_fail_next_draw(1);
    SendMessageW(wda.state->native, WM_PAINT, 0, 0);
    CHECK(wda.failed && im_window_last_error(&wda) == IM_WINDOW_ERR_DRAW_FAILED && wda.state == NULL,
          "DrawFailA closed cleanly with draw_failed");
    CHECK(im_window_open_count() == 1 && wdb.state != NULL, "DrawOkB stays open after DrawFailA fails");
    CHECK(im_window_run_loop(), "shared loop finishes cleanly after DrawOkB closes");
    CHECK(db_ctx.paints >= 3 && im_window_open_count() == 0, "DrawOkB painted >=3 frames");

    /* Planted draw failure through single-window im_window_run wrapper preserves IM_WINDOW_ERR_DRAW_FAILED. */
    im_window wsolo = { .title = L"SoloFail", .width = 64, .height = 64, .paint = simple_paint };
    im_win_test_fail_next_draw(1);
    CHECK(!im_window_run(&wsolo, false), "im_window_run returns false on draw failure");
    CHECK(wsolo.failed && im_window_last_error(&wsolo) == IM_WINDOW_ERR_DRAW_FAILED && wsolo.state == NULL,
          "im_window_run preserved IM_WINDOW_ERR_DRAW_FAILED after cleanup");

    return 0;
}

typedef struct worker_thread_result {
    int count;
    bool loop_ok;
    bool open_ok;
    im_window_error open_err;
} worker_thread_result;

static DWORD WINAPI non_owner_thread_proc(LPVOID arg) {
    worker_thread_result *res = (worker_thread_result *)arg;
    res->count = im_window_open_count();
    res->loop_ok = im_window_run_loop();
    im_window wt = { .title = L"WrongThread", .width = 64, .height = 64, .paint = simple_paint };
    res->open_ok = im_window_open(&wt, false);
    res->open_err = im_window_last_error(&wt);
    return 0;
}

/* ---------- 3. Owned non-activating pop-ups (src/popup.c) ---------- */

typedef struct popup_test_ctx {
    int paints;
    int downs;
    int ups;
    int cancels;
    int dismisses;
    int last_x, last_y;
    im_popup_handle dismissed_handle;
} popup_test_ctx;

static void test_popup_paint_cb(im_popup_handle h, void *user, im_canvas *c) {
    (void)h;
    popup_test_ctx *ctx = (popup_test_ctx *)user;
    ctx->paints++;
    if (c->pixels && c->width > 0 && c->height > 0) c->pixels[0] = 0x00AABBCCu;
}

static bool test_popup_event_cb(im_popup_handle h, void *user, const im_event *ev) {
    (void)h;
    popup_test_ctx *ctx = (popup_test_ctx *)user;
    if (ev->kind == IM_POINTER_DOWN) { ctx->downs++; ctx->last_x = ev->x; ctx->last_y = ev->y; return true; }
    if (ev->kind == IM_POINTER_UP) { ctx->ups++; return true; }
    if (ev->kind == IM_POINTER_CANCEL) { ctx->cancels++; return true; }
    return false;
}

static void test_popup_dismiss_cb(im_popup_handle h, void *user) {
    popup_test_ctx *ctx = (popup_test_ctx *)user;
    ctx->dismisses++;
    ctx->dismissed_handle = h;
}

typedef struct reentrant_dismiss_ctx {
    im_window *owner;
    int dismisses;
    bool close_reenter_ok;
    im_popup_handle reopen_handle;
} reentrant_dismiss_ctx;

static void reentrant_dismiss_cb(im_popup_handle h, void *user) {
    (void)h;
    reentrant_dismiss_ctx *ctx = (reentrant_dismiss_ctx *)user;
    ctx->dismisses++;
    ctx->close_reenter_ok = im_window_close(ctx->owner);
    im_popup_config rep = { .anchor = {0, 0, 10, 10}, .width_dip = 40, .height_dip = 40, .placement = IM_POPUP_EDGE_BELOW };
    ctx->reopen_handle = im_popup_open(ctx->owner, &rep);
}

static int test_native_popups(void) {
    /* Refused on unopened owner. */
    im_window closed_owner = { .title = L"Closed", .width = 100, .height = 100, .paint = simple_paint };
    im_popup_config bad_cfg = { .anchor = {0, 0, 10, 10}, .width_dip = 80, .height_dip = 40, .placement = IM_POPUP_EDGE_BELOW };
    CHECK(im_popup_open(&closed_owner, &bad_cfg) == 0u, "popup on unopened owner refused");
    CHECK(im_window_last_error(&closed_owner) == IM_WINDOW_ERR_OWNER_NOT_OPEN, "owner_not_open error");

    /* Open two owners: owner1 (activated) and owner2. */
    im_window owner1 = { .title = L"Owner1", .width = 200, .height = 160, .paint = simple_paint };
    im_window owner2 = { .title = L"Owner2", .width = 200, .height = 160, .paint = simple_paint };
    CHECK(im_window_open(&owner1, true) && im_window_open(&owner2, false), "open two owners");
    HWND h_o1 = owner1.state->native;
    HWND h_o2 = owner2.state->native;

    /* Non-owner thread check while owner1/owner2 are open on UI thread. */
    worker_thread_result wt_res = {0};
    HANDLE wt_h = CreateThread(NULL, 0, non_owner_thread_proc, &wt_res, 0, NULL);
    CHECK(wt_h != NULL, "create non-owner worker thread");
    WaitForSingleObject(wt_h, 5000);
    CloseHandle(wt_h);
    CHECK(wt_res.count == 0 && !wt_res.loop_ok && !wt_res.open_ok && wt_res.open_err == IM_WINDOW_ERR_LOOP_ACTIVE,
          "non-owner thread sees 0 open windows and refuses run_loop/open without blocking");

    /* Verify owner1 is explicitly the active window BEFORE opening pop-up. */
    CHECK(GetActiveWindow() == h_o1, "owner1 is active before opening popup");

    /* Open pop-up p1 on owner1. */
    popup_test_ctx p1ctx = {0};
    im_popup_config cfg1 = {
        .anchor = { 10, 10, 60, 30 },
        .width_dip = 120,
        .height_dip = 80,
        .placement = IM_POPUP_EDGE_BELOW,
        .anchor_is_client_dip = true,
        .user = &p1ctx,
        .paint = test_popup_paint_cb,
        .event = test_popup_event_cb,
        .on_dismiss = test_popup_dismiss_cb,
    };
    im_popup_handle h1 = im_popup_open(&owner1, &cfg1);
    CHECK(h1 != 0u && im_popup_is_open(h1) && im_popup_open_count(&owner1) == 1, "p1 opened on owner1");
    CHECK(GetActiveWindow() == h_o1, "owner1 stays active immediately after opening popup");
    im_popup_bounds b1 = {0};
    CHECK(im_popup_get_bounds(h1, &b1) && b1.right > b1.left && b1.bottom > b1.top, "p1 bounds valid");

    /* Find popup HWND, verify actual HWND rect matches placed bounds and scaled DPI size. */
    HWND p1_hwnd = NULL;
    for (HWND cur = GetWindow(h_o1, GW_HWNDPREV); cur != NULL; cur = GetWindow(cur, GW_HWNDPREV)) {
        if (GetWindow(cur, GW_OWNER) == h_o1 && im_win_popup_is_owned_hwnd(&owner1, cur)) {
            p1_hwnd = cur;
            break;
        }
    }
    CHECK(p1_hwnd != NULL, "p1 HWND is owned by owner1 and stacked above owner1 in Z-order");
    /* Verify actual popup HWND rect lies wholly inside owner monitor work area and matches scaled owner DPI. */
    RECT actual_p1 = {0};
    GetWindowRect(p1_hwnd, &actual_p1);
    HMONITOR o1_mon = MonitorFromWindow(h_o1, MONITOR_DEFAULTTONEAREST);
    MONITORINFO o1_mi = { .cbSize = sizeof(o1_mi) };
    CHECK(o1_mon != NULL && GetMonitorInfoW(o1_mon, &o1_mi), "read owner1 monitor work area");
    int o1_dpi = (int)GetDpiForWindow(h_o1);
    if (o1_dpi <= 0) o1_dpi = 96;
    CHECK(actual_p1.left == b1.left && actual_p1.top == b1.top && actual_p1.right == b1.right && actual_p1.bottom == b1.bottom,
          "actual popup HWND rect equals reported placed bounds");
    CHECK(actual_p1.left >= o1_mi.rcWork.left && actual_p1.top >= o1_mi.rcWork.top &&
          actual_p1.right <= o1_mi.rcWork.right && actual_p1.bottom <= o1_mi.rcWork.bottom,
          "actual popup HWND lies wholly inside destination monitor work area");
    CHECK((actual_p1.right - actual_p1.left) == im_popup_scale_dip(120, o1_dpi) &&
          (actual_p1.bottom - actual_p1.top) == im_popup_scale_dip(80, o1_dpi),
          "actual popup HWND size matches scaled owner monitor DPI dimensions");
    LRESULT ma = SendMessageW(p1_hwnd, WM_MOUSEACTIVATE, (WPARAM)h_o1, MAKELPARAM(HTCLIENT, WM_LBUTTONDOWN));
    CHECK(ma == MA_NOACTIVATE, "clicking popup returns MA_NOACTIVATE");
    SendMessageW(p1_hwnd, WM_PAINT, 0, 0);
    SendMessageW(p1_hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(22, 18));
    SendMessageW(p1_hwnd, WM_LBUTTONUP, 0, MAKELPARAM(22, 18));
    CHECK(p1ctx.paints >= 1, "popup paint callback executed");
    CHECK(p1ctx.downs == 1 && p1ctx.ups == 1 && p1ctx.last_x == 22 && p1ctx.last_y == 18,
          "popup received pointer down/up at exact client coordinates");
    /* Press assigns real Win32 capture to p1_hwnd; transferring capture to h_o1 delivers real WM_CAPTURECHANGED -> IM_POINTER_CANCEL. */
    SendMessageW(p1_hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(22, 18));
    HWND prev_cap = SetCapture(h_o1);
    ReleaseCapture();
    CHECK(prev_cap == p1_hwnd, "Windows assigned native mouse capture to popup HWND on press");
    CHECK(p1ctx.cancels == 1, "popup received IM_POINTER_CANCEL when native capture moved to owner");
    CHECK(GetActiveWindow() == h_o1, "owner1 stays active after clicking popup");

    /* Native WM_CLOSE on a live popup HWND dismisses it cleanly and invalidates its handle. */
    popup_test_ctx pclose_ctx = {0};
    im_popup_config cfg_close = cfg1;
    cfg_close.user = &pclose_ctx;
    im_popup_handle h_close = im_popup_open(&owner1, &cfg_close);
    im_popup_bounds bc = {0};
    CHECK(h_close != 0u && im_popup_get_bounds(h_close, &bc), "open popup for WM_CLOSE test");
    HWND pc_hwnd = NULL;
    for (HWND cur = GetWindow(h_o1, GW_HWNDPREV); cur != NULL; cur = GetWindow(cur, GW_HWNDPREV)) {
        RECT r = {0};
        if (GetWindow(cur, GW_OWNER) == h_o1 && cur != p1_hwnd && GetWindowRect(cur, &r) &&
            r.left == bc.left && r.top == bc.top && r.right == bc.right && r.bottom == bc.bottom) {
            pc_hwnd = cur;
            break;
        }
    }
    CHECK(pc_hwnd != NULL, "found WM_CLOSE popup HWND");
    SendMessageW(pc_hwnd, WM_CLOSE, 0, 0);
    CHECK(!im_popup_is_open(h_close) && pclose_ctx.dismisses == 1 && im_popup_open_count(&owner1) == 1,
          "native WM_CLOSE dismissed popup exactly once and invalidated handle");

    /* Move p1 without activating. */
    CHECK(im_popup_move(h1, (im_popup_bounds){ 40, 40, 90, 60 }, 140, 90, IM_POPUP_EDGE_RIGHT, true), "move p1");
    CHECK(GetActiveWindow() == h_o1, "owner1 stays active after moving popup");

    /* Close p1, open p2 (reusing slot 0 with bumped generation), verify stale h1 cannot move/close p2. */
    CHECK(im_popup_close(h1), "close p1");
    CHECK(!im_popup_is_open(h1) && p1ctx.dismisses == 1 && p1ctx.dismissed_handle == h1, "p1 dismissed once");
    popup_test_ctx p2ctx = {0};
    im_popup_config cfg2 = cfg1;
    cfg2.user = &p2ctx;
    im_popup_handle h2 = im_popup_open(&owner1, &cfg2);
    CHECK(h2 != 0u && h2 != h1 && im_popup_is_open(h2), "p2 got distinct generational handle");
    CHECK(!im_popup_move(h1, (im_popup_bounds){0, 0, 10, 10}, 50, 50, IM_POPUP_EDGE_BELOW, true), "stale h1 move refused");
    CHECK(!im_popup_close(h1), "stale h1 close refused");
    CHECK(im_popup_is_open(h2) && p2ctx.dismisses == 0, "p2 unaffected by stale h1 calls");

    /* Open second popup p3 on owner1 and popup q1 on owner2; owner1 resize-only dismisses p2+p3 but NOT q1. */
    popup_test_ctx p3ctx = {0}, q1ctx = {0};
    im_popup_config cfg3 = cfg1; cfg3.user = &p3ctx;
    im_popup_config cfgq = cfg1; cfgq.user = &q1ctx;
    im_popup_handle h3 = im_popup_open(&owner1, &cfg3);
    im_popup_handle hq = im_popup_open(&owner2, &cfgq);
    CHECK(h3 != 0u && im_popup_is_open(h3) && hq != 0u && im_popup_is_open(hq), "h3 and hq opened");
    CHECK(im_popup_open_count(&owner1) == 2 && im_popup_open_count(&owner2) == 1, "2 on owner1, 1 on owner2");

    /* Resize owner1 without moving it -> dismisses both p2 and p3, leaves q1 open. */
    SetWindowPos(h_o1, NULL, 0, 0, 260, 200, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    CHECK(im_popup_open_count(&owner1) == 0 && p2ctx.dismisses == 1 && p3ctx.dismisses == 1,
          "owner1 resize alone dismissed both owner1 popups");
    CHECK(im_popup_is_open(hq) && q1ctx.dismisses == 0, "owner2 popup untouched by owner1 resize");

    /* Open p4 on owner1; owner1 move without activation dismisses p4. */
    popup_test_ctx p4ctx = {0};
    im_popup_config cfg4 = cfg1; cfg4.user = &p4ctx;
    im_popup_handle h4 = im_popup_open(&owner1, &cfg4);
    CHECK(h4 != 0u, "open p4");
    RECT r1 = {0};
    GetWindowRect(h_o1, &r1);
    SetWindowPos(h_o1, NULL, r1.left + 25, r1.top + 15, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    CHECK(!im_popup_is_open(h4) && p4ctx.dismisses == 1, "owner1 move dismissed p4");

    /* Open p5 on owner1; owner1 deactivation (WM_ACTIVATE WA_INACTIVE to unrelated HWND) dismisses p5. */
    popup_test_ctx p5ctx = {0};
    im_popup_config cfg5 = cfg1; cfg5.user = &p5ctx;
    im_popup_handle h5 = im_popup_open(&owner1, &cfg5);
    CHECK(h5 != 0u, "open p5");
    SendMessageW(h_o1, WM_ACTIVATE, MAKEWPARAM(WA_INACTIVE, 0), (LPARAM)h_o2);
    CHECK(!im_popup_is_open(h5) && p5ctx.dismisses == 1, "owner1 focus loss dismissed p5");

    /* Closing owner2 dismisses q1; also test on_dismiss re-entering im_window_close + im_popup_open on owner1. */
    reentrant_dismiss_ctx rctx = { .owner = &owner1, .close_reenter_ok = true, .reopen_handle = 1u };
    im_popup_config rcfg = cfg1;
    rcfg.user = &rctx;
    rcfg.on_dismiss = reentrant_dismiss_cb;
    im_popup_handle hr = im_popup_open(&owner1, &rcfg);
    CHECK(hr != 0u, "open reentrant-dismiss popup on owner1");
    CHECK(im_window_close(&owner1), "close owner1 with reentrant on_dismiss");
    CHECK(rctx.dismisses == 1 && !rctx.close_reenter_ok && rctx.reopen_handle == 0u && im_popup_open_count(&owner1) == 0,
          "reentrant on_dismiss fired once, refused re-close and replacement popup");
    CHECK(im_popup_is_open(hq), "owner2 popup unaffected by owner1 reentrant close");
    CHECK(im_window_close(&owner2), "close owner2");
    CHECK(!im_popup_is_open(hq) && q1ctx.dismisses == 1, "closing owner2 dismissed q1");
    CHECK(im_window_open_count() == 0, "all owners closed");
    return 0;
}

/* ---------- 4. Per-window min size, state, title-bar strip, and icon ownership ---------- */

static im_caption_hit probe_caption(const im_window *w, int x, int y, unsigned dpi) {
    (void)w;
    (void)y;
    if (x < (int)dpi / 4) return IM_CAPTION_ICON;
    if (x < (int)dpi / 2) return IM_CAPTION_CLIENT;
    return IM_CAPTION_DRAG;
}

/* Keep menu input on this HWND, including on a private desktop. */
static WNDPROC caption_original;
static bool caption_select, caption_timeout;
static int caption_opened, caption_closed, vetoes;
static LRESULT CALLBACK observe_caption_menu(HWND h, UINT msg, WPARAM w, LPARAM l) {
    if (msg == WM_INITMENUPOPUP && HIWORD(l)) {
        ++caption_opened;
        if (caption_select) {
            PostMessageW(h, WM_KEYDOWN, VK_UP, 1);
            PostMessageW(h, WM_KEYDOWN, VK_RETURN, 1);
        } else {
            PostMessageW(h, WM_KEYDOWN, VK_ESCAPE, 1);
            PostMessageW(h, WM_KEYDOWN, VK_ESCAPE, 1);
        }
    }
    if (msg == WM_EXITMENULOOP) ++caption_closed;
    return caption_original(h, msg, w, l);
}

static void CALLBACK cancel_stuck_menu(HWND h, UINT msg, UINT_PTR timer, DWORD time) {
    (void)msg; (void)time;
    caption_timeout = true;
    KillTimer(h, timer);
    SendMessageW(h, WM_CANCELMODE, 0, 0);
}

static bool veto_caption_close(im_window *window) {
    (void)window;
    ++vetoes;
    return false;
}

static int test_caption_restore(void) {
    im_window w = {.title=L"Caption restore", .width=320, .height=481, .min_width=320, .min_height=481,
                   .paint=simple_paint};
    CHECK(im_window_open(&w,true) && im_window_set_caption(&w,32,probe_caption), "open compact caption at minimum");
    HWND h = w.state->native;
    int dpi = (int)GetDpiForWindow(h);
    RECT frame, client;
    CHECK(GetWindowRect(h,&frame) && GetClientRect(h,&client), "measure restored caption");
    int width = (320*dpi+48)/96 + frame.right-frame.left-client.right;
    int height = (481*dpi+48)/96 + frame.bottom-frame.top-client.bottom;
    for (int resized=0; resized<2; ++resized) {
        CHECK(SetWindowPos(h,NULL,38+16*resized,38+12*resized,width+60*resized,height+40*resized,
                           SWP_NOZORDER | SWP_NOACTIVATE), "size extended window");
        RECT before, after;
        CHECK(GetWindowRect(h,&before) && before.right-before.left==width+60*resized &&
              before.bottom-before.top==height+40*resized, "exact starting frame");
        if (resized) SendMessageW(h,WM_SYSCOMMAND,SC_MINIMIZE,0);
        else SendMessageW(h,WM_NCLBUTTONDBLCLK,HTCAPTION,MAKELPARAM(before.left+dpi,before.top+dpi/5));
        CHECK(im_window_get_state(&w)==(resized ? IM_WINDOW_MINIMIZED : IM_WINDOW_MAXIMIZED), "window left restored state");
        MINMAXINFO limits = {0};
        SendMessageW(h,WM_GETMINMAXINFO,0,(LPARAM)&limits);
        SendMessageW(h,WM_SYSCOMMAND,SC_RESTORE,0);
        CHECK(im_window_get_state(&w)==IM_WINDOW_NORMAL && GetWindowRect(h,&after) &&
              before.left==after.left && before.top==after.top && before.right==after.right &&
              before.bottom==after.bottom, "extended caption restores the exact outer rectangle");
        CHECK(limits.ptMinTrackSize.x==width && limits.ptMinTrackSize.y==height, "tracking uses restored frame insets");
    }
    CHECK(im_window_close(&w), "close caption restore test");
    return 0;
}

static int test_frame_and_icons(void) {
    if (test_caption_restore()) return 1;
    im_window wa = { .title = L"FrameA", .width = 300, .height = 240, .min_width = 240, .min_height = 180, .title_bar_height = 32, .paint = simple_paint };
    im_window wb = { .title = L"FrameB", .width = 200, .height = 150, .min_width = 0, .min_height = 0, .title_bar_height = 0, .paint = simple_paint };
    CHECK(im_window_open(&wa, false) && im_window_open(&wb, false), "open FrameA and FrameB");
    HWND ha = wa.state->native;
    HWND hb = wb.state->native;

    /* Min size check via WM_GETMINMAXINFO on A vs B. */
    MINMAXINFO mmi_a = {0}, mmi_b = {0};
    SendMessageW(ha, WM_GETMINMAXINFO, 0, (LPARAM)&mmi_a);
    SendMessageW(hb, WM_GETMINMAXINFO, 0, (LPARAM)&mmi_b);
    int dpi_a = (int)GetDpiForWindow(ha);
    if (dpi_a <= 0) dpi_a = 96;
    RECT oa = {0}, ia = {0};
    GetWindowRect(ha, &oa);
    GetClientRect(ha, &ia);
    int want_min_x = (240 * dpi_a + 48) / 96 + ((oa.right - oa.left) - ia.right);
    int want_min_y = (180 * dpi_a + 48) / 96 + ((oa.bottom - oa.top) - ia.bottom);
    CHECK(mmi_a.ptMinTrackSize.x == want_min_x && mmi_a.ptMinTrackSize.y == want_min_y,
          "FrameA WM_GETMINMAXINFO reflects scaled min client size + frame overhead");
    CHECK(mmi_b.ptMinTrackSize.x == 0 && mmi_b.ptMinTrackSize.y == 0,
          "FrameB has unconstrained min track size");
    /* Clearing one axis (min_width=0) while keeping min_height=180, plus error-clear on retry. */
    CHECK(!im_window_set_min_size(&wa, -5, 180) && im_window_last_error(&wa) == IM_WINDOW_ERR_INVALID_SIZE,
          "negative min size refused");
    CHECK(im_window_set_min_size(&wa, 0, 180) && im_window_last_error(&wa) == IM_WINDOW_OK,
          "valid min size clears last_error");
    MINMAXINFO mmi_a2 = {0};
    SendMessageW(ha, WM_GETMINMAXINFO, 0, (LPARAM)&mmi_a2);
    CHECK(mmi_a2.ptMinTrackSize.x == 0 && mmi_a2.ptMinTrackSize.y == want_min_y,
          "clearing min_width keeps min_height");

    /* Custom title-bar strip hit testing on A vs B, native resize border preserved, plus disabling strip. */
    POINT pt_strip = { 50, 10 };
    POINT pt_body = { 50, (32 * dpi_a + 48) / 96 + 16 };
    ClientToScreen(ha, &pt_strip);
    ClientToScreen(ha, &pt_body);
    CHECK(SendMessageW(ha, WM_NCHITTEST, 0, MAKELPARAM(pt_strip.x, pt_strip.y)) == HTCAPTION,
          "FrameA top strip returns HTCAPTION");
    CHECK(SendMessageW(ha, WM_NCHITTEST, 0, MAKELPARAM(pt_body.x, pt_body.y)) == HTCLIENT,
          "FrameA below strip returns HTCLIENT");
    /* Left resize border on FrameA remains HTLEFT even with custom title-bar strip enabled. */
    LRESULT border_hit = SendMessageW(ha, WM_NCHITTEST, 0, MAKELPARAM(oa.left + 1, (oa.top + oa.bottom) / 2));
    CHECK(border_hit == HTLEFT, "FrameA left resize border preserved as HTLEFT");
    POINT pt_b = { 50, 10 };
    ClientToScreen(hb, &pt_b);
    CHECK(SendMessageW(hb, WM_NCHITTEST, 0, MAKELPARAM(pt_b.x, pt_b.y)) == HTCLIENT,
          "FrameB with title_bar_height=0 returns HTCLIENT");
    CHECK(im_window_set_title_bar_height(&wa, 0) && im_window_last_error(&wa) == IM_WINDOW_OK,
          "disable FrameA title bar strip");
    CHECK(SendMessageW(ha, WM_NCHITTEST, 0, MAKELPARAM(pt_strip.x, pt_strip.y)) == HTCLIENT,
          "FrameA after disabling strip returns HTCLIENT");

    POINT before_caption = {0, 0};
    ClientToScreen(ha, &before_caption);
    for (unsigned fault = 0; fault < 4; ++fault) {
        wa.state->caption_faults = fault == 0 ? IM_FAIL_EXTEND : fault == 1 ? IM_FAIL_FRAME :
                                   fault == 2 ? IM_FAIL_FRAME | IM_FAIL_RESTORE : 0;
        if (fault == 3) im_win_test_fail_next_invalidate(1);
        CHECK(!im_window_set_caption(&wa, 48, probe_caption), "caption installation failure reaches caller");
        CHECK(!wa.state->caption_test && !wa.state->caption_height, "failed caption restores routing");
        CHECK(wa.state->caption_repair == (fault == 2), "remember failed native rollback");
        POINT unchanged = {0};
        ClientToScreen(ha, &unchanged);
        CHECK(unchanged.y == before_caption.y, "failed caption restores native origin");
        CHECK(im_window_set_caption(&wa, 0, NULL) && !wa.state->caption_repair, "retry old caption repairs frame");
        CHECK(!wa.state->caption_faults && !wb.state->caption_test, "fault injection isolated to owner");
    }
    CHECK(im_window_set_caption(&wa, 48, probe_caption), "enable extended caption");
    POINT caption_top = {0, 0};
    ClientToScreen(ha, &caption_top);
    CHECK(caption_top.y < before_caption.y, "only one caption, client extends into frame");
    CHECK(caption_top.y == oa.top, "caption starts at the native top edge");
    CHECK(SendMessageW(ha, WM_NCHITTEST, 0, MAKELPARAM(caption_top.x + 90, oa.top + 1)) == HTTOP,
          "extended caption keeps its top resize border");
    im_caption_metrics metrics = {0};
    CHECK(im_window_caption_metrics(&wa, &metrics) && metrics.dpi == (unsigned)dpi_a &&
          metrics.right_inset > 0, "native caption reservation");
    int cy = caption_top.y + dpi_a / 5;
    CHECK(SendMessageW(ha, WM_NCHITTEST, 0, MAKELPARAM(caption_top.x + dpi_a / 8, cy)) == HTSYSMENU,
          "icon selects native system menu");
    CHECK(SendMessageW(ha, WM_NCHITTEST, 0, MAKELPARAM(caption_top.x + dpi_a / 3, cy)) == HTCLIENT,
          "interactive element receives client clicks");
    CHECK(SendMessageW(ha, WM_NCHITTEST, 0, MAKELPARAM(caption_top.x + dpi_a * 2 / 3, cy)) == HTCAPTION,
          "unclaimed space drags");
    CHECK(SendMessageW(hb, WM_NCHITTEST, 0, MAKELPARAM(pt_b.x, pt_b.y)) == HTCLIENT,
          "second window keeps default frame");
    CHECK(SendMessageW(ha, WM_NCHITTEST, 0, MAKELPARAM(oa.left + 1, cy)) == HTLEFT,
          "extended caption retains its left resize border");
    RECT caption_client;
    CHECK(GetClientRect(ha, &caption_client), "read caption client bounds");
    bool saw_min = false, saw_max = false, saw_close = false;
    for (int y = 0; y < dpi_a / 3; y += 3) {
        for (int x = caption_client.right - metrics.right_inset; x < caption_client.right; x += 2) {
            LRESULT hit = SendMessageW(ha, WM_NCHITTEST, 0, MAKELPARAM(caption_top.x + x, caption_top.y + y));
            saw_min |= hit == HTMINBUTTON;
            saw_max |= hit == HTMAXBUTTON;
            saw_close |= hit == HTCLOSE;
        }
    }
    CHECK(saw_min, "native minimise button");
    CHECK(saw_max, "native maximise button for snap layouts");
    CHECK(saw_close, "native close button");
    RECT restored_client, full_client;
    MONITORINFO display = {.cbSize = sizeof(display)};
    CHECK(GetMonitorInfoW(MonitorFromWindow(ha, MONITOR_DEFAULTTONEAREST), &display), "caption monitor");
    CHECK(im_window_set_caption_fullscreen(&wa, true), "enter borderless presentation");
    CHECK(!(GetWindowLongPtrW(ha, GWL_STYLE) & WS_CAPTION) && !im_window_caption_metrics(&wa, &metrics),
          "fullscreen has no Windows or extended caption");
    CHECK(GetClientRect(ha, &full_client) && full_client.right == display.rcMonitor.right - display.rcMonitor.left &&
          full_client.bottom == display.rcMonitor.bottom - display.rcMonitor.top, "fullscreen fills monitor");
    CHECK(SendMessageW(ha, WM_NCHITTEST, 0, MAKELPARAM(display.rcMonitor.right - 20, display.rcMonitor.top + 14)) == HTCLIENT,
          "fullscreen has no native button hits");
    CHECK(im_window_set_caption_fullscreen(&wa, false) && im_window_caption_metrics(&wa, &metrics),
          "restore caption reservation");
    CHECK(GetClientRect(ha, &restored_client) && restored_client.right == caption_client.right &&
          restored_client.bottom == caption_client.bottom, "restore exact client size");
    LPARAM drag = MAKELPARAM(caption_top.x + dpi_a * 2 / 3, cy);
    SendMessageW(ha, WM_NCLBUTTONDBLCLK, HTCAPTION, drag);
    CHECK(im_window_get_state(&wa) == IM_WINDOW_MAXIMIZED, "double click maximises extended caption");
    SendMessageW(ha, WM_NCLBUTTONDBLCLK, HTCAPTION, drag);
    CHECK(im_window_get_state(&wa) == IM_WINDOW_NORMAL, "second double click restores");
    SendMessageW(ha, WM_SYSCOMMAND, SC_MINIMIZE, 0);
    CHECK(im_window_get_state(&wa) == IM_WINDOW_MINIMIZED, "system command minimises");
    SendMessageW(ha, WM_SYSCOMMAND, SC_RESTORE, 0);
    CHECK(im_window_get_state(&wa) == IM_WINDOW_NORMAL, "system command restores");
    vetoes = 0;
    wa.on_close = veto_caption_close;
    SendMessageW(ha, WM_SYSCOMMAND, SC_CLOSE, 0);
    CHECK(vetoes == 1 && wa.state && wa.state->native == ha, "extended caption respects close veto");
    caption_original = (WNDPROC)SetWindowLongPtrW(ha, GWLP_WNDPROC, (LONG_PTR)observe_caption_menu);
    CHECK(caption_original, "observe native caption menu");
    caption_opened = caption_closed = 0;
    for (int route = 0; route < 3; ++route) {
        caption_select = route == 2;
        caption_timeout = false;
        UINT_PTR timer = SetTimer(ha, 0x7755, 2000, cancel_stuck_menu);
        CHECK(timer, "caption menu deadline");
        if (route == 0) {
            POINT icon = {dpi_a / 8, dpi_a / 5};
            CHECK(ClientToScreen(ha, &icon), "icon screen position after restore");
            LPARAM at = MAKELPARAM(icon.x, icon.y);
            CHECK(SendMessageW(ha, WM_NCHITTEST, 0, at) == HTSYSMENU, "icon hit after restore");
            CHECK(PostMessageW(ha, WM_NCLBUTTONDOWN, HTSYSMENU, at), "post icon press");
            MSG press;
            CHECK(PeekMessageW(&press, ha, WM_NCLBUTTONDOWN, WM_NCLBUTTONDOWN, PM_REMOVE), "read icon press");
            DispatchMessageW(&press);
        } else SendMessageW(ha, WM_SYSCOMMAND, SC_KEYMENU, VK_SPACE);
        KillTimer(ha, timer);
        CHECK(!caption_timeout, "caption menu responded to the posted keys");
        MSG msg;
        while (PeekMessageW(&msg, ha, WM_SYSCOMMAND, WM_SYSCOMMAND, PM_REMOVE))
            DispatchMessageW(&msg);
        if (PeekMessageW(&msg, ha, WM_CLOSE, WM_CLOSE, PM_REMOVE)) DispatchMessageW(&msg);
        CHECK(caption_opened == 1 + route, "native system menu opened");
        CHECK(caption_closed == 1 + route, "native system menu dismissed");
        CHECK(vetoes == 1 + caption_select, "cancel leaves window alone and Close reaches veto");
    }
    SetWindowLongPtrW(ha, GWLP_WNDPROC, (LONG_PTR)caption_original);
    wa.on_close = NULL;
    CHECK(!im_window_set_caption(&wa, -1, probe_caption), "refuse bad caption height");
    CHECK(im_window_set_caption(&wa, 0, NULL), "restore native caption");
    POINT restored_caption = {0, 0};
    ClientToScreen(ha, &restored_caption);
    CHECK(restored_caption.y == before_caption.y, "restore original client origin");

    /* Native display state transitions (both SDK setter and direct ShowWindow) + paint/geometry read-back. */
    CHECK(im_window_get_state(&wa) == IM_WINDOW_NORMAL, "FrameA starts NORMAL");
    CHECK(im_window_set_state(&wa, IM_WINDOW_MAXIMIZED), "maximize FrameA");
    CHECK(im_window_get_state(&wa) == IM_WINDOW_MAXIMIZED, "FrameA reads MAXIMIZED");
    RECT max_client = {0};
    GetClientRect(ha, &max_client);
    SendMessageW(ha, WM_PAINT, 0, 0);
    CHECK(wa.last_width == max_client.right && wa.last_height == max_client.bottom,
          "FrameA painted at maximized client geometry");
    CHECK(im_window_set_state(&wa, IM_WINDOW_MINIMIZED), "minimize FrameA");
    CHECK(im_window_get_state(&wa) == IM_WINDOW_MINIMIZED, "FrameA reads MINIMIZED");
    CHECK(im_window_set_state(&wa, IM_WINDOW_NORMAL), "restore FrameA");
    CHECK(im_window_get_state(&wa) == IM_WINDOW_NORMAL, "FrameA reads NORMAL after restore");
    RECT rest_client = {0};
    GetClientRect(ha, &rest_client);
    SendMessageW(ha, WM_PAINT, 0, 0);
    CHECK(wa.last_width == rest_client.right && wa.last_height == rest_client.bottom,
          "FrameA painted at restored client geometry");
    /* Direct OS-driven ShowWindow state change read-back. */
    ShowWindow(ha, SW_MAXIMIZE);
    CHECK(im_window_get_state(&wa) == IM_WINDOW_MAXIMIZED, "direct OS SW_MAXIMIZE reflected by im_window_get_state");
    ShowWindow(ha, SW_SHOWNORMAL);
    CHECK(im_window_get_state(&wa) == IM_WINDOW_NORMAL, "direct OS SW_SHOWNORMAL reflected by im_window_get_state");

    /* Snapped half-monitor geometry + restore paint read-back. */
    HMONITOR ma_mon = MonitorFromWindow(ha, MONITOR_DEFAULTTONEAREST);
    MONITORINFO ma_mi = { .cbSize = sizeof(ma_mi) };
    CHECK(ma_mon != NULL && GetMonitorInfoW(ma_mon, &ma_mi), "read FrameA monitor for snap check");
    int snap_w = (ma_mi.rcWork.right - ma_mi.rcWork.left) / 2;
    int snap_h = ma_mi.rcWork.bottom - ma_mi.rcWork.top;
    SetWindowPos(ha, NULL, ma_mi.rcWork.left, ma_mi.rcWork.top, snap_w, snap_h, SWP_NOZORDER | SWP_NOACTIVATE);
    RECT snap_client = {0};
    GetClientRect(ha, &snap_client);
    SendMessageW(ha, WM_PAINT, 0, 0);
    CHECK(wa.last_width == snap_client.right && wa.last_height == snap_client.bottom && snap_client.right > 0,
          "FrameA painted at snapped half-monitor client geometry");
    SetWindowPos(ha, NULL, oa.left, oa.top, oa.right - oa.left, oa.bottom - oa.top, SWP_NOZORDER | SWP_NOACTIVATE);
    RECT unsnap_client = {0};
    GetClientRect(ha, &unsnap_client);
    SendMessageW(ha, WM_PAINT, 0, 0);
    CHECK(wa.last_width == unsnap_client.right && wa.last_height == unsnap_client.bottom,
          "FrameA painted at restored pre-snap client geometry");

    /* Per-window icon set, native read-back, sibling isolation, failed-replacement preservation, replacement, and clear. */
    uint32_t icon_px1[16 * 16], icon_px2[16 * 16];
    for (int i = 0; i < 16 * 16; i++) { icon_px1[i] = 0xFF0078D4u; icon_px2[i] = 0xFF107C10u; }
    CHECK(im_window_set_icon_rgba(&wa, icon_px1, 16, 16), "set FrameA icon 1");
    HICON small1 = (HICON)SendMessageW(ha, WM_GETICON, ICON_SMALL, 0);
    HICON big1 = (HICON)SendMessageW(ha, WM_GETICON, ICON_BIG, 0);
    CHECK(small1 != NULL && big1 == small1, "FrameA small and big icons set natively");
    CHECK(SendMessageW(hb, WM_GETICON, ICON_SMALL, 0) == 0, "FrameB icon untouched");

    /* Invalid replacement preserves existing icon. */
    CHECK(!im_window_set_icon_rgba(&wa, icon_px2, 0, 16), "zero-width icon refused");
    CHECK(!im_window_set_icon_rgba(&wa, icon_px2, 300, 16), "oversized icon refused");
    CHECK((HICON)SendMessageW(ha, WM_GETICON, ICON_SMALL, 0) == small1, "failed replacement preserved prior icon");

    /* Valid replacement updates HICON; clear restores default NULL. */
    CHECK(im_window_set_icon_rgba(&wa, icon_px2, 16, 16), "replace FrameA icon 2");
    HICON small2 = (HICON)SendMessageW(ha, WM_GETICON, ICON_SMALL, 0);
    CHECK(small2 != NULL && small2 != small1, "replacement installed a new HICON");
    CHECK(im_window_set_icon_rgba(&wa, NULL, 0, 0), "clear FrameA icon");
    CHECK(SendMessageW(ha, WM_GETICON, ICON_SMALL, 0) == 0 && SendMessageW(ha, WM_GETICON, ICON_BIG, 0) == 0,
          "clear removed both small and big icons");

    CHECK(im_window_close(&wa) && im_window_close(&wb), "close FrameA and FrameB");
    CHECK(im_window_open_count() == 0, "0 windows open after frame/icon test");
    return 0;
}

/* ---------- 7. D07 T01 s22: Window activation state, redraws, retries, and re-entrancy ---------- */

static bool wcs_contains(const wchar_t *hay, const wchar_t *needle) {
    if (!hay || !needle || !*needle) return false;
    for (const wchar_t *p = hay; *p; p++) {
        const wchar_t *a = p, *b = needle;
        while (*a && *b && *a == *b) { a++; b++; }
        if (!*b) return true;
    }
    return false;
}

static bool native_active_oracle(const im_window *w) {
    if (!w || !w->state || !w->state->native) return false;
    HWND hwnd = w->state->native;
    HWND act = GetActiveWindow();
    bool match = (act == hwnd) || im_win_popup_is_owned_hwnd(w, act);
    return match && im_window_get_state(w) != IM_WINDOW_MINIMIZED;
}

static void drain_thread_messages(int limit) {
    MSG msg;
    for (int i = 0; i < limit && PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE); i++) {
        if (msg.message == WM_QUIT) {
            PostQuitMessage((int)msg.wParam);
            break;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

typedef struct act_rec {
    int paint_count;
    bool first_paint_active;
    bool last_paint_active;
    bool last_full_redraw;
    int last_dirty_count;
    im_dirty_rect last_dirty;
    im_dirty_rect last_dirty0;
    int event_count;
    int active_changed_count;
    bool last_active_event;
    int focus_lost_count;
    bool last_focus_lost_active;
    int theme_count;
    bool last_theme_active;
    int pointer_count;
    bool last_pointer_active;
    int key_count;
    bool last_key_active;
    int text_count;
    uint32_t last_codepoint;
    int tick_count;
    bool mismatch_seen;
    int mode; /* 0=return false, 1=opposite-corner partial + true, 2=interior partial + true,
                 3=close on active_changed, 4=close on focus_lost, 5=close on theme,
                 6=reactivate on focus_lost, 7=set_title_bar_height on active_changed,
                 8=close + drain queue on active_changed, 9=nested activation + resize in paint,
                 10=nested partial paint in paint, 11=nested activation on theme */
    im_window *peer;
    bool peer_close_on_deactivate;
    bool peer_reopen_on_deactivate;
    bool peer_recursive_loop_on_deactivate;
    bool recursive_loop_res;
    bool recursive_run_res;
    im_window_error recursive_run_err;
    bool did_nested_paint_action;
    bool post_close_active_field;
    bool post_close_active_query;
    bool close_on_tick;
    bool exit_wake_seen;
    HWND target_hwnd;
    uint32_t paint_fill_color;
} act_rec;

static void act_paint(im_window *w, im_canvas *c) {
    act_rec *r = (act_rec *)w->user;
    if (!r) return;
    if (r->paint_count == 0) r->first_paint_active = w->active;
    r->paint_count++;
    r->last_paint_active = w->active;
    r->last_full_redraw = c->full_redraw;
    r->last_dirty_count = c->dirty_count;
    r->last_dirty = c->dirty;
    if (c->dirty_count > 0 && c->dirty_rects) r->last_dirty0 = c->dirty_rects[0];
    if (w->active != im_window_is_active(w)) r->mismatch_seen = true;
    uint32_t fill = r->paint_fill_color ? r->paint_fill_color : (w->active ? 0x00112233u : 0x00445566u);
    if (c->pixels && c->width > 0 && c->height > 0) {
        if (c->full_redraw) {
            for (int i = 0; i < c->width * c->height; i++) c->pixels[i] = fill;
        } else {
            for (int k = 0; k < c->dirty_count; k++) {
                im_dirty_rect d = c->dirty_rects[k];
                for (int y = d.top; y < d.bottom && y < c->height; y++) {
                    for (int x = d.left; x < d.right && x < c->width; x++) {
                        c->pixels[y * c->width + x] = fill;
                    }
                }
            }
        }
    }
    if (r->mode == 9 && !r->did_nested_paint_action && w->state && w->state->native) {
        r->did_nested_paint_action = true;
        HWND hwnd = w->state->native;
        SendMessageW(hwnd, WM_ACTIVATE, WA_INACTIVE, 0);
        SetWindowPos(hwnd, NULL, 0, 0, 420, 320, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        SendMessageW(hwnd, WM_PAINT, 0, 0);
    } else if (r->mode == 10 && !r->did_nested_paint_action && w->state && w->state->native) {
        r->did_nested_paint_action = true;
        HWND hwnd = w->state->native;
        im_window_invalidate(w, 10, 10, 30, 30);
        SendMessageW(hwnd, WM_PAINT, 0, 0);
    } else if (r->mode == 12 && !r->did_nested_paint_action && w->state && w->state->native) {
        r->did_nested_paint_action = true;
        HWND hwnd = w->state->native;
        im_win_test_fail_next_invalidate(10);
        im_win_test_fail_next_post(10);
        SendMessageW(hwnd, WM_ACTIVATE, w->active ? WA_INACTIVE : WA_ACTIVE, 0);
    } else if (r->mode == 13 && !r->did_nested_paint_action && w->state && w->state->native) {
        r->did_nested_paint_action = true;
        im_window_set_state(w, IM_WINDOW_MINIMIZED);
    } else if (r->mode == 14 && !r->did_nested_paint_action && w->state && w->state->native) {
        r->did_nested_paint_action = true;
        ShowWindow(w->state->native, SW_HIDE);
    } else if (r->mode == 16 && !r->did_nested_paint_action && w->state && w->state->native) {
        /* Retry exhaustion inside one-frame mode (4 bounded PostMessageW retries, no post fail). */
        r->did_nested_paint_action = true;
        im_win_test_fail_next_invalidate(10);
        SendMessageW(w->state->native, WM_ACTIVATE, w->active ? WA_INACTIVE : WA_ACTIVE, 0);
    } else if (r->mode == 17 && w->state && w->state->native) {
        /* Close during corrective repaint in one-frame mode. */
        if (!r->did_nested_paint_action) {
            r->did_nested_paint_action = true;
            SendMessageW(w->state->native, WM_ACTIVATE, w->active ? WA_INACTIVE : WA_ACTIVE, 0);
        } else {
            im_window_close(w);
        }
    } else if (r->mode == 18 && !r->did_nested_paint_action && w->state && w->state->native) {
        /* Resize to 0x0 empty client area mid-loop in one-frame mode -> terminal failure. */
        r->did_nested_paint_action = true;
        SetWindowPos(w->state->native, NULL, 0, 0, 1, 1, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    } else if (r->mode == 19 && !r->did_nested_paint_action && r->peer && r->peer->state && r->peer->state->native) {
        /* Post pointer move to sibling so sibling closes and reopens target window while target dispatch_depth == 0. */
        r->did_nested_paint_action = true;
        act_rec *sr = (act_rec *)r->peer->user;
        if (sr) sr->peer_reopen_on_deactivate = true;
        PostMessageW(r->peer->state->native, WM_MOUSEMOVE, 0, MAKELPARAM(4, 4));
    } else if (r->mode == 20 && !r->did_nested_paint_action) {
        /* Failed partial invalidation during first paint in one-frame mode -> must escalate to bounded full retry. */
        r->did_nested_paint_action = true;
        im_win_test_fail_next_invalidate(1);
        (void)im_window_invalidate(w, 0, 0, 10, 10);
    } else if (r->mode == 21 && !r->did_nested_paint_action && r->peer && r->peer->state && r->peer->state->native) {
        /* Post pointer move to sibling (mode 21 or 24) while target is in im_window_run. */
        r->did_nested_paint_action = true;
        PostMessageW(r->peer->state->native, WM_MOUSEMOVE, 0, MAKELPARAM(4, 4));
    } else if ((r->mode == 22 || r->mode == 23) && !r->did_nested_paint_action && w->state && w->state->native) {
        /* Activation change followed by external WM_QUIT (0 or 7) before corrective repaint in one-frame mode. */
        r->did_nested_paint_action = true;
        SendMessageW(w->state->native, WM_ACTIVATE, w->active ? WA_INACTIVE : WA_ACTIVE, 0);
        PostQuitMessage(r->mode == 22 ? 0 : 7);
    } else if (r->mode == 25 && !r->did_nested_paint_action && w->state && w->state->native) {
        /* Independent nested resize-only paint (no activation change) + outer canvas write after nested paint returns. */
        r->did_nested_paint_action = true;
        HWND hwnd = w->state->native;
        int orig_w = c->width, orig_h = c->height;
        uint32_t *orig_px = c->pixels;
        r->paint_fill_color = 0x00AABBCCu;
        SetWindowPos(hwnd, NULL, 0, 0, 320, 240, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        SendMessageW(hwnd, WM_PAINT, 0, 0);
        if (orig_px && orig_w > 0 && orig_h > 0) {
            orig_px[0] = 0x00113355u;
            orig_px[orig_w * orig_h - 1] = 0x00113355u;
        }
    } else if (r->mode == 27 && !r->did_nested_paint_action && r->target_hwnd) {
        /* Synchronously invoke sibling/popup proc which closes target and drains initial IM_MSG_LOOP_WAKE;
           only procedure/popup_proc exit im_win_maybe_wake_loop() posts a fresh IM_MSG_LOOP_WAKE (WM_APP + 3). */
        r->did_nested_paint_action = true;
        SendMessageW(r->target_hwnd, WM_MOUSEMOVE, 0, MAKELPARAM(4, 4));
        MSG wake = {0};
        r->exit_wake_seen = (PeekMessageW(&wake, NULL, WM_APP + 3, WM_APP + 3, PM_NOREMOVE) && wake.hwnd == NULL);
    } else if (r->mode == 28 && !r->did_nested_paint_action && w->state && w->state->native) {
        r->did_nested_paint_action = true;
        PostMessageW(w->state->native, WM_CLOSE, 0, 0);
    }
}

static void act_tick(im_window *w) {
    act_rec *r = (act_rec *)w->user;
    if (!r) return;
    r->tick_count++;
    if (r->close_on_tick) {
        r->close_on_tick = false;
        im_window_close(w);
        if (r->peer && r->peer->state) im_window_close(r->peer);
    }
}

static bool act_event(im_window *w, const im_event *ev) {
    act_rec *r = (act_rec *)w->user;
    if (!r) return false;
    r->event_count++;
    if (ev->active != w->active || ev->active != im_window_is_active(w)) r->mismatch_seen = true;
    if (ev->kind == IM_WINDOW_ACTIVE_CHANGED) {
        r->active_changed_count++;
        r->last_active_event = ev->active;
        if (r->peer && !ev->active) {
            if (r->peer_close_on_deactivate) {
                r->peer_close_on_deactivate = false;
                im_window_close(r->peer);
            } else if (r->peer_reopen_on_deactivate) {
                r->peer_reopen_on_deactivate = false;
                im_window_close(r->peer);
                im_window_open(r->peer, true);
            } else if (r->peer_recursive_loop_on_deactivate) {
                r->peer_recursive_loop_on_deactivate = false;
                r->recursive_loop_res = im_window_run_loop();
                im_window tmp = {.title = L"Rec", .width = 120, .height = 80, .paint = act_paint};
                r->recursive_run_res = im_window_run(&tmp, false);
                r->recursive_run_err = im_window_last_error(&tmp);
            }
        }
        if (r->mode == 1) {
            int cw = w->last_width > 16 ? w->last_width : 200;
            int ch = w->last_height > 16 ? w->last_height : 120;
            im_window_invalidate(w, 0, 0, 8, 8);
            im_window_invalidate(w, cw - 8, ch - 8, cw, ch);
            return true;
        }
        if (r->mode == 2) {
            im_window_invalidate(w, 16, 16, 48, 48);
            return true;
        }
        if (r->mode == 3) {
            im_window_close(w);
            return false;
        }
        if (r->mode == 7) {
            im_window_set_title_bar_height(w, 32);
            return false;
        }
        if (r->mode == 8) {
            im_window_close(w);
            drain_thread_messages(32);
            return false;
        }
        if (r->mode == 16 && w->state && w->state->native) {
            r->mode = 0;
            im_win_test_fail_next_draw(1);
            SendMessageW(w->state->native, WM_PAINT, 0, 0);
            return false;
        }
    } else if (ev->kind == IM_WINDOW_FOCUS_LOST) {
        r->focus_lost_count++;
        r->last_focus_lost_active = ev->active;
        if (r->mode == 4) {
            im_window_close(w);
            return false;
        }
        if (r->mode == 6 && w->state && w->state->native) {
            r->mode = 0;
            SendMessageW(w->state->native, WM_ACTIVATE, WA_ACTIVE, 0);
        }
    } else if (ev->kind == IM_THEME_CHANGED) {
        r->theme_count++;
        r->last_theme_active = ev->active;
        if (r->mode == 5) {
            im_window_close(w);
            return false;
        }
        if (r->mode == 11 && w->state && w->state->native) {
            r->mode = 0;
            SendMessageW(w->state->native, WM_ACTIVATE, WA_INACTIVE, 0);
        }
    } else if (ev->kind == IM_POINTER_MOVE) {
        r->pointer_count++;
        r->last_pointer_active = ev->active;
        if (r->peer && r->peer_reopen_on_deactivate) {
            r->peer_reopen_on_deactivate = false;
            im_window_close(r->peer);
            im_window_open(r->peer, false);
        } else if (r->mode == 21 && r->peer) {
            /* Close peer, validate surviving sibling, and drain initial IM_MSG_LOOP_WAKE so only procedure-exit wake wakes GetMessageW. */
            r->mode = 0;
            im_window_close(r->peer);
            if (w->state && w->state->native) SendMessageW(w->state->native, WM_PAINT, 0, 0);
            MSG drained = {0};
            for (int di = 0; di < 64 && PeekMessageW(&drained, NULL, WM_APP, WM_APP + 0x100, PM_REMOVE); di++) {}
        } else if (r->mode == 24 && r->peer && r->peer->state && r->peer->state->native) {
            /* Fail original peer via draw error, then reopen and paint replacement cleanly in same im_window storage. */
            r->mode = 0;
            im_win_test_fail_next_draw(1);
            SendMessageW(r->peer->state->native, WM_PAINT, 0, 0);
            if (im_window_open(r->peer, false) && r->peer->state && r->peer->state->native) {
                SendMessageW(r->peer->state->native, WM_PAINT, 0, 0);
            }
        }
    } else if (ev->kind == IM_KEY_DOWN) {
        r->key_count++;
        r->last_key_active = ev->active;
        if (r->mode == 15) {
            r->mode = 0;
            im_window_close(w);
            r->post_close_active_field = w->active;
            r->post_close_active_query = im_window_is_active(w);
            return false;
        }
    } else if (ev->kind == IM_TEXT_INPUT) {
        r->text_count++;
        r->last_codepoint = ev->codepoint;
    }
    return false;
}

typedef struct fake_app_ctx {
    DWORD light_theme;
    int fail_reads;
} fake_app_ctx;

static LONG fake_reg_get(void *user, HKEY key, LPCWSTR subkey, LPCWSTR value,
                         DWORD flags, LPDWORD type, PVOID data, LPDWORD pcb) {
    (void)key; (void)flags;
    fake_app_ctx *ctx = (fake_app_ctx *)user;
    if (ctx->fail_reads > 0) {
        ctx->fail_reads--;
        return ERROR_FILE_NOT_FOUND;
    }
    if (subkey && value && wcs_contains(value, L"AppsUseLightTheme")) {
        if (type) *type = REG_DWORD;
        if (data && pcb && *pcb >= sizeof(DWORD)) {
            *(DWORD *)data = ctx->light_theme;
            *pcb = sizeof(DWORD);
        }
        return ERROR_SUCCESS;
    }
    if (subkey && value && wcs_contains(value, L"EnableTransparency")) {
        if (type) *type = REG_DWORD;
        if (data && pcb && *pcb >= sizeof(DWORD)) {
            *(DWORD *)data = 1u;
            *pcb = sizeof(DWORD);
        }
        return ERROR_SUCCESS;
    }
    if (subkey && value && wcs_contains(value, L"AccentPalette")) {
        static const uint8_t pal[32] = {
            0x99,0xEB,0xFF,0xFF, 0x60,0xCD,0xFF,0xFF, 0x00,0x9F,0xE3,0xFF, 0x00,0x78,0xD4,0xFF,
            0x00,0x5A,0x9E,0xFF, 0x00,0x42,0x75,0xFF, 0x00,0x2B,0x4E,0xFF, 0x00,0x19,0x2E,0xFF,
        };
        if (type) *type = REG_BINARY;
        if (data && pcb && *pcb >= sizeof(pal)) {
            for (size_t i = 0; i < sizeof(pal); i++) ((uint8_t *)data)[i] = pal[i];
            *pcb = (DWORD)sizeof(pal);
        }
        return ERROR_SUCCESS;
    }
    if (subkey && wcs_contains(subkey, L"Colors")) {
        static const wchar_t rgb[] = L"0 0 0";
        if (type) *type = REG_SZ;
        if (data && pcb && *pcb >= sizeof(rgb)) {
            for (size_t i = 0; i < sizeof(rgb) / sizeof(rgb[0]); i++) ((wchar_t *)data)[i] = rgb[i];
            *pcb = (DWORD)sizeof(rgb);
        }
        return ERROR_SUCCESS;
    }
    if (subkey && value && wcs_contains(value, L"Flags")) {
        static const wchar_t fl[] = L"126";
        if (type) *type = REG_SZ;
        if (data && pcb && *pcb >= sizeof(fl)) {
            for (size_t i = 0; i < sizeof(fl) / sizeof(fl[0]); i++) ((wchar_t *)data)[i] = fl[i];
            *pcb = (DWORD)sizeof(fl);
        }
        return ERROR_SUCCESS;
    }
    if (subkey && value && wcs_contains(value, L"TextScaleFactor")) {
        if (type) *type = REG_DWORD;
        if (data && pcb && *pcb >= sizeof(DWORD)) {
            *(DWORD *)data = 100u;
            *pcb = sizeof(DWORD);
        }
        return ERROR_SUCCESS;
    }
    return ERROR_FILE_NOT_FOUND;
}

static BOOL fake_spi(void *user, UINT action, UINT param, PVOID pv, UINT win_ini) {
    (void)user; (void)param; (void)win_ini;
    if (action == SPI_GETHIGHCONTRAST && pv) {
        HIGHCONTRASTW *hc = (HIGHCONTRASTW *)pv;
        hc->dwFlags = 0;
        return TRUE;
    }
    if (action == SPI_GETCLIENTAREAANIMATION && pv) {
        *(BOOL *)pv = TRUE;
        return TRUE;
    }
    if (action == SPI_GETWHEELSCROLLLINES && pv) {
        *(UINT *)pv = 3u;
        return TRUE;
    }
    return FALSE;
}

static UINT fake_blink(void *u) { (void)u; return 530u; }
static UINT fake_dblclk(void *u) { (void)u; return 500u; }

typedef struct popup_act_rec {
    int move_count; bool move_active;
    int down_count; bool down_active;
    int up_count; bool up_active;
    int cancel_count; bool cancel_active;
    int wheel_count; bool wheel_active;
    int paint_count;
    int dismiss_count;
    bool dismiss_saw_owner_active;
    im_window *owner;
    im_window *peer_to_close;
    im_popup_handle sibling_to_close;
    im_popup_handle spawned_replacement;
    int dismiss_action; /* 0=none, 1=close owner, 2=invalidate/backdrop/set_state on closing owner,
                           3=reactivate + spawn replacement + pump dismissed paint + send high surrogate,
                           4=close sibling_to_close + spawn replacement (slot reuse),
                           5=duplicate WA_INACTIVE, 6=inactive->active->inactive,
                           7=duplicate SIZE_MINIMIZED, 8=restore owner on minimize,
                           9=set_title_bar_height on teardown, 10=trigger external WA_INACTIVE on move */
    bool api_inval_res;
    bool api_invals_res;
    bool api_backdrop_res;
    bool api_state_res;
    im_window_error api_state_err;
    HWND self_hwnd;
    bool enlarge_in_paint;
    bool did_enlarge;
    uint32_t last_pixel;
    int last_w;
} popup_act_rec;

static void popup_act_paint(im_popup_handle h, void *user, im_canvas *c) {
    popup_act_rec *pr = (popup_act_rec *)user;
    if (!pr) return;
    pr->paint_count++;
    pr->last_w = c->width;
    if (c->pixels && c->width > 0 && c->height > 0) {
        uint32_t col = pr->did_enlarge ? 0x00ABCDEFu : 0x00123456u;
        for (int i = 0; i < c->width * c->height; i++) c->pixels[i] = col;
        pr->last_pixel = c->pixels[c->width * c->height - 1];
    }
    if (pr->enlarge_in_paint && !pr->did_enlarge) {
        pr->did_enlarge = true;
        im_popup_bounds anc = {10, 10, 30, 30};
        im_popup_move(h, anc, 140, 90, IM_POPUP_EDGE_BELOW, true);
        HWND ph = im_win_popup_hwnd(h);
        if (ph) SendMessageW(ph, WM_PAINT, 0, 0);
        /* Touch outer canvas pixels after nested enlargement to prove buffer remained live. */
        if (c->pixels && c->width > 0 && c->height > 0) {
            c->pixels[0] = 0x00654321u;
        }
    }
}

static bool popup_act_event(im_popup_handle h, void *user, const im_event *ev) {
    popup_act_rec *pr = (popup_act_rec *)user;
    if (!pr) return false;
    if (ev->kind == IM_POINTER_MOVE) {
        pr->move_count++; pr->move_active = ev->active;
        if (pr->dismiss_action == 10 && pr->owner && pr->owner->state && pr->owner->state->native) {
            pr->dismiss_action = 3;
            SendMessageW(pr->owner->state->native, WM_ACTIVATE, WA_INACTIVE, 0);
        } else if (pr->dismiss_action == 11 && pr->peer_to_close) {
            /* Close run target, validate surviving owner/popup, and drain initial IM_MSG_LOOP_WAKE so only popup_proc exit wakes GetMessageW. */
            pr->dismiss_action = 0;
            im_window_close(pr->peer_to_close);
            if (pr->owner && pr->owner->state && pr->owner->state->native) SendMessageW(pr->owner->state->native, WM_PAINT, 0, 0);
            if (pr->self_hwnd) SendMessageW(pr->self_hwnd, WM_PAINT, 0, 0);
            MSG drained = {0};
            for (int di = 0; di < 64 && PeekMessageW(&drained, NULL, WM_APP, WM_APP + 0x100, PM_REMOVE); di++) {}
        }
    } else if (ev->kind == IM_POINTER_DOWN) {
        pr->down_count++; pr->down_active = ev->active;
    } else if (ev->kind == IM_POINTER_UP) {
        pr->up_count++; pr->up_active = ev->active;
    } else if (ev->kind == IM_POINTER_CANCEL) {
        pr->cancel_count++; pr->cancel_active = ev->active;
        if (pr->sibling_to_close) {
            im_popup_handle target = pr->sibling_to_close;
            pr->sibling_to_close = 0;
            im_popup_close(target);
        }
    } else if (ev->kind == IM_POINTER_WHEEL) {
        pr->wheel_count++; pr->wheel_active = ev->active;
    }
    (void)h;
    return false;
}

static void popup_act_dismiss(im_popup_handle h, void *user) {
    (void)h;
    popup_act_rec *pr = (popup_act_rec *)user;
    if (!pr) return;
    pr->dismiss_count++;
    pr->dismiss_saw_owner_active = pr->owner ? (pr->owner->active || im_window_is_active(pr->owner)) : false;
    if (pr->dismiss_action == 1 && pr->owner) {
        im_window_close(pr->owner);
    } else if (pr->dismiss_action == 2 && pr->owner) {
        im_dirty_rect dr = {0, 0, 10, 10};
        pr->api_inval_res = im_window_invalidate(pr->owner, 0, 0, 10, 10);
        pr->api_invals_res = im_window_invalidate_rects(pr->owner, &dr, 1);
        pr->api_backdrop_res = im_window_set_backdrop(pr->owner, IM_BACKDROP_MICA);
        pr->api_state_res = im_window_set_state(pr->owner, IM_WINDOW_NORMAL);
        pr->api_state_err = im_window_last_error(pr->owner);
    } else if (pr->dismiss_action == 3 && pr->owner && pr->owner->state && pr->owner->state->native) {
        pr->dismiss_action = 0;
        HWND oh = pr->owner->state->native;
        SendMessageW(oh, WM_ACTIVATE, WA_ACTIVE, 0);
        im_popup_config rep = {
            .anchor = {20, 20, 40, 40}, .width_dip = 60, .height_dip = 40,
            .placement = IM_POPUP_EDGE_BELOW, .anchor_is_client_dip = true,
        };
        pr->spawned_replacement = im_popup_open(pr->owner, &rep);
        if (pr->self_hwnd) {
            InvalidateRect(pr->self_hwnd, NULL, FALSE);
            SendMessageW(pr->self_hwnd, WM_PAINT, 0, 0);
        }
        /* Deliver UTF-16 high surrogate U+D83D (for U+1F600) during nested reactivation. */
        SendMessageW(oh, WM_CHAR, (WPARAM)0xD83Du, 0);
    } else if (pr->dismiss_action == 4 && pr->owner && pr->owner->state && pr->owner->state->native) {
        pr->dismiss_action = 0;
        if (pr->sibling_to_close) {
            im_popup_close(pr->sibling_to_close);
            pr->sibling_to_close = 0;
        }
        im_popup_config rep = {
            .anchor = {25, 25, 45, 45}, .width_dip = 60, .height_dip = 40,
            .placement = IM_POPUP_EDGE_BELOW, .anchor_is_client_dip = true,
        };
        pr->spawned_replacement = im_popup_open(pr->owner, &rep);
    } else if (pr->dismiss_action == 5 && pr->owner && pr->owner->state && pr->owner->state->native) {
        pr->dismiss_action = 0;
        SendMessageW(pr->owner->state->native, WM_ACTIVATE, WA_INACTIVE, 0);
    } else if (pr->dismiss_action == 6 && pr->owner && pr->owner->state && pr->owner->state->native) {
        pr->dismiss_action = 0;
        HWND oh = pr->owner->state->native;
        SendMessageW(oh, WM_ACTIVATE, WA_ACTIVE, 0);
        SendMessageW(oh, WM_ACTIVATE, WA_INACTIVE, 0);
    } else if (pr->dismiss_action == 7 && pr->owner && pr->owner->state && pr->owner->state->native) {
        pr->dismiss_action = 0;
        SendMessageW(pr->owner->state->native, WM_SIZE, SIZE_MINIMIZED, 0);
    } else if (pr->dismiss_action == 8 && pr->owner && pr->owner->state && pr->owner->state->native) {
        pr->dismiss_action = 0;
        SendMessageW(pr->owner->state->native, WM_ACTIVATE, WA_ACTIVE, 0);
    } else if (pr->dismiss_action == 9 && pr->owner) {
        im_window_set_title_bar_height(pr->owner, 24);
    }
}

typedef struct after_show_ctx {
    int kind; /* 0=assert WS_MINIMIZE, 1=assert !WS_VISIBLE, 2=paint+activate+deactivate reversal,
                 3=paint+resize unchanged active, 4=popup+fail_next_draw+paint, 5=close+reopen,
                 6=fail invalidate+post, 7=minimize, 8=hide, 9=0x0 resize, 10=opening suppression,
                 11=recursive im_window_run_loop and im_window_run */
    bool verified;
    fake_app_ctx *fctx;
    popup_act_rec *prec;
    bool rec_loop_res;
    bool rec_run_res;
    im_window_error rec_run_err;
    im_window *sib;
} after_show_ctx;

static void test_after_show_cb(im_window *w, HWND hwnd, void *user) {
    after_show_ctx *ctx = (after_show_ctx *)user;
    if (!ctx) return;
    LONG_PTR st = GetWindowLongPtrW(hwnd, GWL_STYLE);
    if (ctx->kind == 0) {
        /* Win32 NtUserShowWindow ignores STARTUPINFO.wShowWindow on SW_SHOWNOACTIVATE; enforce minimized style here. */
        if ((st & WS_MINIMIZE) == 0) {
            ShowWindow(hwnd, SW_SHOWMINNOACTIVE);
            st = GetWindowLongPtrW(hwnd, GWL_STYLE);
        }
        ctx->verified = ((st & WS_MINIMIZE) != 0);
    } else if (ctx->kind == 1) {
        if ((st & WS_VISIBLE) != 0) {
            ShowWindow(hwnd, SW_HIDE);
            st = GetWindowLongPtrW(hwnd, GWL_STYLE);
        }
        ctx->verified = ((st & WS_VISIBLE) == 0);
    } else if (ctx->kind == 2) {
        SendMessageW(hwnd, WM_PAINT, 0, 0);
        SendMessageW(hwnd, WM_ACTIVATE, WA_ACTIVE, 0);
        SendMessageW(hwnd, WM_ACTIVATE, WA_INACTIVE, 0);
        ctx->verified = true;
    } else if (ctx->kind == 3) {
        SendMessageW(hwnd, WM_PAINT, 0, 0);
        SetWindowPos(hwnd, NULL, 0, 0, 320, 220, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        ctx->verified = true;
    } else if (ctx->kind == 4) {
        if (ctx->prec) {
            im_popup_config dcfg = {
                .anchor = {10, 10, 30, 30}, .width_dip = 60, .height_dip = 40,
                .placement = IM_POPUP_EDGE_BELOW, .anchor_is_client_dip = true,
                .user = ctx->prec, .on_dismiss = popup_act_dismiss,
            };
            (void)im_popup_open(w, &dcfg);
        }
        im_win_test_fail_next_draw(1);
        SendMessageW(hwnd, WM_PAINT, 0, 0);
        ctx->verified = true;
    } else if (ctx->kind == 5) {
        im_window_close(w);
        im_window_open(w, false);
        ctx->verified = true;
    } else if (ctx->kind == 6) {
        /* Fail activation invalidation + PostMessageW -> terminal stalled retry in one_frame. */
        im_win_test_fail_next_invalidate(1);
        im_win_test_fail_next_post(1);
        SendMessageW(hwnd, WM_ACTIVATE, WA_ACTIVE, 0);
        ctx->verified = true;
    } else if (ctx->kind == 7) {
        /* Mid-loop minimize before settlement -> terminal failure in one_frame. */
        ShowWindow(hwnd, SW_MINIMIZE);
        ctx->verified = true;
    } else if (ctx->kind == 8) {
        /* Mid-loop hide before settlement -> terminal failure in one_frame. */
        ShowWindow(hwnd, SW_HIDE);
        ctx->verified = true;
    } else if (ctx->kind == 9) {
        /* Resize to 0x0 empty client area before settlement -> terminal failure in one_frame. */
        SetWindowPos(hwnd, NULL, 0, 0, 1, 1, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        ctx->verified = true;
    } else if (ctx->kind == 10) {
        if (ctx->fctx) ctx->fctx->light_theme = 1u;
        SendMessageW(hwnd, WM_KILLFOCUS, 0, 0);
        SendMessageW(hwnd, WM_KEYDOWN, 'Z', 0);
        SendMessageW(hwnd, WM_SETTINGCHANGE, 0, 0);
        ctx->verified = true;
    } else if (ctx->kind == 11) {
        ctx->rec_loop_res = im_window_run_loop();
        im_window tmp = {.title = L"RecSub", .width = 120, .height = 80, .paint = act_paint};
        ctx->rec_run_res = im_window_run(&tmp, false);
        ctx->rec_run_err = im_window_last_error(&tmp);
        ctx->verified = true;
    } else if (ctx->kind == 12) {
        if (ctx->sib && ctx->sib->state && ctx->sib->state->native) {
            act_rec *sr = (act_rec *)ctx->sib->user;
            if (sr && sr->peer_recursive_loop_on_deactivate) {
                SendMessageW(ctx->sib->state->native, WM_ACTIVATE, WA_INACTIVE, 0);
            }
        }
        ctx->verified = true;
    }
}

static int run_minimized_startup_mode(void) {
    act_rec r = {0};
    im_window w = {.title = L"MinStart", .width = 200, .height = 140, .user = &r, .paint = act_paint, .event = act_event};
    CHECK(im_window_open(&w, true), "min-start open");
    CHECK(r.event_count == 0, "min-start zero pre-return events");
    CHECK(im_window_get_state(&w) == IM_WINDOW_MINIMIZED, "min-start is IM_WINDOW_MINIMIZED");
    CHECK(!w.active && !im_window_is_active(&w), "min-start inactive while minimized");
    CHECK(im_window_set_state(&w, IM_WINDOW_NORMAL), "min-start restore");
    CHECK(w.active == native_active_oracle(&w), "min-start active matches native after restore");
    SendMessageW(w.state->native, WM_PAINT, 0, 0);
    CHECK(r.paint_count >= 1 && r.last_paint_active == native_active_oracle(&w), "min-start first visible paint");
    CHECK(im_window_close(&w), "min-start close");
    write_str("test-windows minimized-startup OK\n");
    return 0;
}

static int run_one_frame_startup_mode(int kind, const char *marker) {
    after_show_ctx hook = {.kind = kind};
    act_rec r = {0};
    im_window w = {.title = L"OneFrameStart", .width = 200, .height = 140, .user = &r, .paint = act_paint, .event = act_event};
    im_win_test_set_after_show_hook(test_after_show_cb, &hook);
    CHECK(im_window_run(&w, true), "one-frame startup completed without external restore");
    CHECK(hook.verified, "one-frame startup observed pre-restore minimized/hidden style");
    CHECK(r.paint_count >= 1 && r.last_full_redraw, "one-frame startup painted full visible frame");
    write_str(marker);
    return 0;
}

static int test_activation_and_redraw(void) {
    /* 1. NULL and closed queries + close active -> reopen inactive struct reuse. */
    CHECK(!im_window_is_active(NULL), "NULL window is inactive");
    act_rec ra = {0}, rb = {0};
    im_window wa = {.title = L"ActA", .width = 240, .height = 160, .user = &ra, .paint = act_paint, .event = act_event};
    im_window wb = {.title = L"ActB", .width = 240, .height = 160, .user = &rb, .paint = act_paint, .event = act_event};
    CHECK(!im_window_is_active(&wa) && !wa.active, "unopened window is inactive");

    CHECK(im_window_open(&wa, true), "open ActA active");
    CHECK(ra.event_count == 0, "no pre-return event() during im_window_open");
    CHECK(wa.active == native_active_oracle(&wa) && im_window_is_active(&wa) == wa.active, "ActA initial active matches oracle");
    SendMessageW(wa.state->native, WM_PAINT, 0, 0);
    CHECK(ra.paint_count == 1 && ra.first_paint_active == wa.active, "ActA first paint saw true active state");
    CHECK(im_window_close(&wa), "close ActA");
    CHECK(!wa.active && !im_window_is_active(&wa), "closed ActA resets active=false");

    /* Reopen same struct without activation. */
    ra = (act_rec){0};
    CHECK(im_window_open(&wa, false), "reopen ActA inactive");
    CHECK(!wa.active && !im_window_is_active(&wa), "reopened ActA starts inactive");
    SendMessageW(wa.state->native, WM_PAINT, 0, 0);
    CHECK(ra.paint_count == 1 && !ra.first_paint_active, "reopened ActA first paint inactive");
    CHECK(im_window_close(&wa), "close reopened ActA");

    /* 2. Real Tier-1 activation switch between two owners + WA_ACTIVE/WA_CLICKACTIVE/WA_INACTIVE(0) + minimized suppress. */
    ra = (act_rec){0}; rb = (act_rec){0};
    CHECK(im_window_open(&wa, true), "open ActA");
    CHECK(im_window_open(&wb, false), "open ActB inactive");
    HWND ha = wa.state->native, hb = wb.state->native;
    ShowWindow(ha, SW_SHOW);
    SendMessageW(ha, WM_ACTIVATE, WA_ACTIVE, 0);
    CHECK(wa.active && im_window_is_active(&wa), "ActA active");

    /* Owned-popup native predicate branch check. */
    popup_act_rec pa = {.owner = &wa};
    im_popup_config pcfg = {
        .anchor = {10, 10, 30, 30}, .width_dip = 80, .height_dip = 50,
        .placement = IM_POPUP_EDGE_BELOW, .anchor_is_client_dip = true,
        .user = &pa, .paint = popup_act_paint, .event = popup_act_event, .on_dismiss = popup_act_dismiss,
    };
    im_popup_handle ph = im_popup_open(&wa, &pcfg);
    CHECK(ph != 0, "open owned popup on ActA");
    HWND phwnd = im_win_popup_hwnd(ph);
    CHECK(im_win_test_native_active_for_hwnd(&wa, phwnd), "owned popup HWND satisfies native active predicate");
    CHECK(!im_win_test_native_active_for_hwnd(&wb, phwnd), "foreign popup HWND fails native active predicate");

    /* Directed WM_ACTIVATE(WA_INACTIVE, popup_hwnd): owner stays active, popup stays open, zero events/invalidations, surrogate intact. */
    wa.state->pending_high_surrogate = 0xD83Du;
    im_win_test_reset_full_invalidates(&wa);
    int fl_before = ra.focus_lost_count, ac_before = ra.active_changed_count;
    SendMessageW(ha, WM_ACTIVATE, WA_INACTIVE, (LPARAM)phwnd);
    CHECK(wa.active && im_popup_is_open(ph), "owned popup deactivate keeps owner active and popup open");
    CHECK(ra.focus_lost_count == fl_before && ra.active_changed_count == ac_before, "owned popup deactivate emits zero events");
    CHECK(wa.state->pending_high_surrogate == 0xD83Du, "owned popup deactivate preserves pending_high_surrogate");
    CHECK(im_win_test_full_invalidates(&wa) == 0, "owned popup deactivate triggers zero full invalidations");
    wa.state->pending_high_surrogate = 0u;

    /* All 5 popup event callback sites in BOTH active==true and active==false states. */
    SendMessageW(phwnd, WM_MOUSEMOVE, 0, MAKELPARAM(5, 5));
    SendMessageW(phwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(5, 5));
    SendMessageW(phwnd, WM_CAPTURECHANGED, 0, 0);
    SendMessageW(phwnd, WM_LBUTTONUP, 0, MAKELPARAM(5, 5));
    SendMessageW(phwnd, WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), MAKELPARAM(5, 5));
    CHECK(pa.move_count == 1 && pa.move_active && pa.down_count == 1 && pa.down_active &&
          pa.up_count == 1 && pa.up_active && pa.cancel_count == 1 && pa.cancel_active &&
          pa.wheel_count == 1 && pa.wheel_active, "all 5 popup event sites saw active==true");

    /* Activation-driven popup enlargement during live popup paint. */
    pa.enlarge_in_paint = true;
    SendMessageW(phwnd, WM_PAINT, 0, 0);
    drain_thread_messages(16);
    CHECK(pa.did_enlarge && pa.last_pixel == 0x00ABCDEFu && pa.last_w > 80, "nested popup enlargement preserved canvas and coherent pixels");
    pa.enlarge_in_paint = false;

    /* lParam == 0 NULL-destination cross-process WA_INACTIVE: publishes active=false BEFORE on_dismiss & focus_lost, dismisses popup, full redraw. */
    SendMessageW(ha, WM_PAINT, 0, 0);
    im_win_test_reset_full_invalidates(&wa);
    fl_before = ra.focus_lost_count; ac_before = ra.active_changed_count;
    SendMessageW(ha, WM_ACTIVATE, WA_INACTIVE, 0);
    CHECK(!wa.active && !im_window_is_active(&wa) && !im_popup_is_open(ph), "NULL-dest WA_INACTIVE deactivated and dismissed popup");
    CHECK(!pa.dismiss_saw_owner_active, "on_dismiss saw active==false already published");
    CHECK(ra.focus_lost_count == fl_before + 1 && !ra.last_focus_lost_active, "focus_lost delivered with active==false");
    CHECK(ra.active_changed_count == ac_before + 1 && !ra.last_active_event, "active_changed delivered once with active==false");
    CHECK(im_win_test_full_invalidates(&wa) >= 1, "NULL-dest WA_INACTIVE scheduled full native invalidation");

    /* Popup events in inactive owner state (open popup on inactive owner wb). */
    popup_act_rec pb = {.owner = &wb};
    im_popup_config pcfg_b = pcfg;
    pcfg_b.user = &pb;
    im_popup_handle phb = im_popup_open(&wb, &pcfg_b);
    CHECK(phb != 0, "open popup on inactive ActB");
    HWND phb_hwnd = im_win_popup_hwnd(phb);
    SendMessageW(phb_hwnd, WM_MOUSEMOVE, 0, MAKELPARAM(5, 5));
    SendMessageW(phb_hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(5, 5));
    SendMessageW(phb_hwnd, WM_CAPTURECHANGED, 0, 0);
    SendMessageW(phb_hwnd, WM_LBUTTONUP, 0, MAKELPARAM(5, 5));
    SendMessageW(phb_hwnd, WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), MAKELPARAM(5, 5));
    CHECK(pb.move_count == 1 && !pb.move_active && pb.down_count == 1 && !pb.down_active &&
          pb.up_count == 1 && !pb.up_active && pb.cancel_count == 1 && !pb.cancel_active &&
          pb.wheel_count == 1 && !pb.wheel_active, "all 5 popup event sites saw active==false");

    /* Capture-transfer dismissal in popup WM_LBUTTONDOWN: previous capture owner's IM_POINTER_CANCEL dismisses receiving popup. */
    popup_act_rec pc = {.owner = &wb};
    im_popup_config pcfg_c = pcfg_b;
    pcfg_c.user = &pc;
    im_popup_handle phc = im_popup_open(&wb, &pcfg_c);
    CHECK(phc != 0, "open second popup for capture-transfer dismissal");
    pb.sibling_to_close = phc;
    SendMessageW(phb_hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(5, 5)); /* pb captures */
    SendMessageW(im_win_popup_hwnd(phc), WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(5, 5)); /* transfers capture -> pb cancel closes phc */
    CHECK(!im_popup_is_open(phc) && pc.down_count == 0, "capture-transfer dismissal suppressed IM_POINTER_DOWN on dismissed popup");
    im_popup_close(phb);

    /* Minimized WA_ACTIVE and WA_CLICKACTIVE (HIWORD != 0) suppressed; WA_CLICKACTIVE (HIWORD == 0) activates. */
    im_win_test_reset_full_invalidates(&wa);
    ac_before = ra.active_changed_count;
    SendMessageW(ha, WM_ACTIVATE, MAKEWPARAM(WA_ACTIVE, 1), 0);
    SendMessageW(ha, WM_ACTIVATE, MAKEWPARAM(WA_CLICKACTIVE, 1), 0);
    CHECK(!wa.active && ra.active_changed_count == ac_before && im_win_test_full_invalidates(&wa) == 0,
          "minimized WA_ACTIVE and WA_CLICKACTIVE suppressed");
    SendMessageW(ha, WM_ACTIVATE, MAKEWPARAM(WA_CLICKACTIVE, 0), 0);
    CHECK(wa.active && ra.active_changed_count == ac_before + 1 && ra.last_active_event &&
          im_win_test_full_invalidates(&wa) >= 1, "WA_CLICKACTIVE activated and scheduled full redraw");
    /* Duplicate WA_ACTIVE suppressed. */
    SendMessageW(ha, WM_ACTIVATE, WA_ACTIVE, 0);
    CHECK(ra.active_changed_count == ac_before + 1, "duplicate WA_ACTIVE deduplicated");

    /* Independent WM_KILLFOCUS retains window->active. */
    fl_before = ra.focus_lost_count; ac_before = ra.active_changed_count;
    SendMessageW(ha, WM_KILLFOCUS, 0, 0);
    CHECK(wa.active && ra.focus_lost_count == fl_before + 1 && ra.last_focus_lost_active &&
          ra.active_changed_count == ac_before, "independent WM_KILLFOCUS kept active==true");

    /* Ordinary pointer, key, and IM_THEME_CHANGED events agree in BOTH active==true and active==false. */
    fake_app_ctx fctx = {.light_theme = 1u, .fail_reads = 0};
    im_win_appearance_ops fops = {
        .reg_get_value = fake_reg_get, .system_parameters_info = fake_spi,
        .get_caret_blink_time = fake_blink, .get_double_click_time = fake_dblclk, .user = &fctx,
    };
    im_win_set_appearance_ops(&fops);
    SendMessageW(ha, WM_MOUSEMOVE, 0, MAKELPARAM(4, 4));
    SendMessageW(ha, WM_KEYDOWN, 'A', 0);
    fctx.light_theme = 1u;
    SendMessageW(ha, WM_SETTINGCHANGE, 0, 0);
    fctx.light_theme = 0u;
    SendMessageW(ha, WM_SETTINGCHANGE, 0, 0);
    CHECK(ra.pointer_count >= 1 && ra.last_pointer_active, "pointer event reported active==true");
    CHECK(ra.key_count >= 1 && ra.last_key_active, "key event reported active==true");
    CHECK(ra.theme_count >= 1, "theme event delivered on WM_SETTINGCHANGE");
    CHECK(ra.last_theme_active, "theme event reported active==true");
    SendMessageW(ha, WM_ACTIVATE, WA_INACTIVE, (LPARAM)hb);
    SendMessageW(ha, WM_MOUSEMOVE, 0, MAKELPARAM(4, 4));
    SendMessageW(ha, WM_KEYDOWN, 'B', 0);
    fctx.light_theme = 1u;
    SendMessageW(ha, WM_SETTINGCHANGE, 0, 0);
    CHECK(!ra.last_pointer_active && !ra.last_key_active && !ra.last_theme_active && !ra.mismatch_seen,
          "pointer/key/theme events reported active==false with zero mismatches");
    im_win_set_appearance_ops(NULL);

    /* Full-client redraw on BOTH edges for NULL, false-returning (with pre-queued opposite corners),
       opposite-corner partial true, and interior-only partial true handlers. */
    for (int hmode = 0; hmode < 4; hmode++) {
        act_rec rm = {.mode = (hmode == 2 ? 1 : (hmode == 3 ? 2 : 0))};
        im_window wm = {.title = L"RedrawM", .width = 200, .height = 120, .user = &rm,
                        .paint = act_paint, .event = (hmode == 0 ? NULL : act_event)};
        CHECK(im_window_open(&wm, true), "open RedrawM");
        HWND hm = wm.state->native;
        SendMessageW(hm, WM_ACTIVATE, WA_ACTIVE, 0);
        SendMessageW(hm, WM_PAINT, 0, 0); /* drain prior paint */
        int cw = wm.last_width, ch = wm.last_height;
        if (hmode <= 1) {
            /* Pre-queue opposite-corner damage for NULL and false-returning handlers. */
            im_window_invalidate(&wm, 0, 0, 8, 8);
            im_window_invalidate(&wm, cw - 8, ch - 8, cw, ch);
        }
        im_win_test_reset_full_invalidates(&wm);
        SendMessageW(hm, WM_ACTIVATE, WA_INACTIVE, 0);
        CHECK(im_win_test_full_invalidates(&wm) >= 1, "deactivate called full InvalidateRect");
        SendMessageW(hm, WM_PAINT, 0, 0);
        CHECK(rm.last_full_redraw && rm.last_dirty_count == 1 &&
              rm.last_dirty0.left == 0 && rm.last_dirty0.top == 0 &&
              rm.last_dirty0.right == cw && rm.last_dirty0.bottom == ch,
              "deactivate produced single full-client dirty rect");
        if (hmode <= 1) {
            im_window_invalidate(&wm, 0, 0, 8, 8);
            im_window_invalidate(&wm, cw - 8, ch - 8, cw, ch);
        }
        im_win_test_reset_full_invalidates(&wm);
        SendMessageW(hm, WM_ACTIVATE, WA_ACTIVE, 0);
        CHECK(im_win_test_full_invalidates(&wm) >= 1, "reactivate called full InvalidateRect");
        SendMessageW(hm, WM_PAINT, 0, 0);
        CHECK(rm.last_full_redraw && rm.last_dirty_count == 1 &&
              rm.last_dirty0.left == 0 && rm.last_dirty0.top == 0 &&
              rm.last_dirty0.right == cw && rm.last_dirty0.bottom == ch,
              "reactivate produced single full-client dirty rect");
        CHECK(im_window_close(&wm), "close RedrawM");
    }

    /* Minimize via WM_SIZE(SIZE_MINIMIZED) without WA_INACTIVE + nested duplicate minimize + nested restore + SIZE_RESTORED/SIZE_MAXIMIZED. */
    SendMessageW(ha, WM_ACTIVATE, WA_ACTIVE, 0);
    {
        popup_act_rec pm = {.owner = &wa, .dismiss_action = 7}; /* nested duplicate SIZE_MINIMIZED */
        im_popup_config mcfg = pcfg; mcfg.user = &pm;
        im_popup_handle mph = im_popup_open(&wa, &mcfg);
        CHECK(mph != 0, "open popup for SIZE_MINIMIZED test");
        ac_before = ra.active_changed_count;
        SendMessageW(ha, WM_SIZE, SIZE_MINIMIZED, 0);
        CHECK(!wa.active && !pm.dismiss_saw_owner_active && ra.active_changed_count == ac_before + 1,
              "SIZE_MINIMIZED published active=false before on_dismiss and deduplicated nested duplicate minimize");
    }
    SendMessageW(ha, WM_ACTIVATE, WA_ACTIVE, 0);
    {
        popup_act_rec pm2 = {.owner = &wa, .dismiss_action = 8}; /* nested restore on minimize */
        im_popup_config mcfg = pcfg; mcfg.user = &pm2;
        im_popup_handle mph2 = im_popup_open(&wa, &mcfg);
        CHECK(mph2 != 0, "open popup for nested restore on minimize");
        SendMessageW(ha, WM_SIZE, SIZE_MINIMIZED, 0);
        CHECK(wa.active && ra.last_active_event, "nested restore superseded outer SIZE_MINIMIZED");
    }
    /* Real minimize and restore to NORMAL (SIZE_RESTORED) and MAXIMIZED (SIZE_MAXIMIZED). */
    CHECK(im_window_set_state(&wa, IM_WINDOW_MINIMIZED), "minimize ActA");
    CHECK(!wa.active, "minimized ActA is inactive");
    CHECK(im_window_set_state(&wa, IM_WINDOW_NORMAL), "restore ActA to NORMAL");
    CHECK(wa.active == native_active_oracle(&wa), "NORMAL restore matches native oracle");
    CHECK(im_window_set_state(&wa, IM_WINDOW_MINIMIZED), "minimize ActA again");
    CHECK(im_window_set_state(&wa, IM_WINDOW_MAXIMIZED), "restore ActA to MAXIMIZED");
    CHECK(wa.active == native_active_oracle(&wa), "MAXIMIZED restore matches native oracle");
    CHECK(im_window_set_state(&wa, IM_WINDOW_NORMAL), "back to NORMAL");

    /* Nested reactivation inside on_dismiss (triggered from popup 1 event callback so slot 0 stays occupied):
       popup 2 dismissed once, replacement survives, dismissed popup 1 paint suppressed, UTF-16 surrogate survives,
       focus_lost once with active==true, zero stale inactive event. */
    SendMessageW(ha, WM_ACTIVATE, WA_ACTIVE, 0);
    {
        popup_act_rec p1 = {.owner = &wa, .dismiss_action = 10};
        popup_act_rec p2 = {.owner = &wa};
        im_popup_config c1 = pcfg, c2 = pcfg;
        c1.user = &p1; c2.user = &p2;
        im_popup_handle h1 = im_popup_open(&wa, &c1);
        im_popup_handle h2 = im_popup_open(&wa, &c2);
        CHECK(h1 && h2, "open two popups for nested reactivation");
        p1.self_hwnd = im_win_popup_hwnd(h1);
        fl_before = ra.focus_lost_count;
        int p1_paints_before = p1.paint_count;
        SendMessageW(p1.self_hwnd, WM_MOUSEMOVE, 0, MAKELPARAM(5, 5));
        CHECK(p1.dismiss_count == 1 && p2.dismiss_count == 1, "both original popups dismissed once");
        CHECK(p1.paint_count == p1_paints_before, "dismissed popup 1 suppressed WM_PAINT during deferred teardown");
        CHECK(p1.spawned_replacement && im_popup_is_open(p1.spawned_replacement), "replacement popup survived higher-slot allocation");
        CHECK(wa.active && ra.last_active_event, "nested reactivation kept active==true with no stale inactive event");
        CHECK(ra.focus_lost_count == fl_before + 1 && ra.last_focus_lost_active, "focus_lost delivered once with active==true");
        /* Send matching low surrogate U+DE00 -> must decode U+1F600 (proves outer unwind did not clear surrogate). */
        int tc_before = ra.text_count;
        SendMessageW(ha, WM_CHAR, (WPARAM)0xDE00u, 0);
        CHECK(ra.text_count == tc_before + 1 && ra.last_codepoint == 0x1F600u, "UTF-16 surrogate pair survived nested reactivation");
        im_popup_close(p1.spawned_replacement);
    }

    /* Slot-reuse generation variant: popup 1 on_dismiss closes popup 2 and reuses popup 2's slot with new generation. */
    SendMessageW(ha, WM_ACTIVATE, WA_ACTIVE, 0);
    {
        popup_act_rec p1 = {.owner = &wa, .dismiss_action = 4};
        popup_act_rec p2 = {.owner = &wa};
        im_popup_config c1 = pcfg, c2 = pcfg;
        c1.user = &p1; c2.user = &p2;
        im_popup_handle h1 = im_popup_open(&wa, &c1);
        im_popup_handle h2 = im_popup_open(&wa, &c2);
        CHECK(h1 && h2, "open two popups for slot-reuse generation variant");
        p1.sibling_to_close = h2;
        SendMessageW(ha, WM_ACTIVATE, WA_INACTIVE, 0);
        CHECK(p1.dismiss_count == 1 && p2.dismiss_count == 1, "slot-reuse variant dismissed both originals once");
        CHECK(p1.spawned_replacement && im_popup_is_open(p1.spawned_replacement), "slot-reuse replacement survived generation check");
        im_popup_close(p1.spawned_replacement);
    }

    /* Nested reactivation inside IM_WINDOW_FOCUS_LOST (focus_lost sees active==false, final active==true). */
    SendMessageW(ha, WM_ACTIVATE, WA_ACTIVE, 0);
    ra.mode = 6;
    fl_before = ra.focus_lost_count;
    SendMessageW(ha, WM_ACTIVATE, WA_INACTIVE, 0);
    CHECK(ra.focus_lost_count == fl_before + 1 && !ra.last_focus_lost_active && wa.active && ra.last_active_event,
          "nested reactivation inside focus_lost finished active with zero stale inactive event");

    /* Nested duplicate WA_INACTIVE inside on_dismiss (1 focus_lost, 1 inactive change) + nested inactive->active->inactive (2 focus_lost). */
    SendMessageW(ha, WM_ACTIVATE, WA_ACTIVE, 0);
    {
        popup_act_rec pd = {.owner = &wa, .dismiss_action = 5};
        im_popup_config cd = pcfg; cd.user = &pd;
        im_popup_open(&wa, &cd);
        fl_before = ra.focus_lost_count; ac_before = ra.active_changed_count;
        SendMessageW(ha, WM_ACTIVATE, WA_INACTIVE, 0);
        CHECK(ra.focus_lost_count == fl_before + 1 && ra.active_changed_count == ac_before + 1 && !wa.active,
              "nested duplicate WA_INACTIVE coalesced focus_lost and kept 1 inactive change");
    }
    SendMessageW(ha, WM_ACTIVATE, WA_ACTIVE, 0);
    {
        popup_act_rec pi = {.owner = &wa, .dismiss_action = 6};
        im_popup_config ci = pcfg; ci.user = &pi;
        im_popup_open(&wa, &ci);
        fl_before = ra.focus_lost_count;
        SendMessageW(ha, WM_ACTIVATE, WA_INACTIVE, 0);
        CHECK(ra.focus_lost_count == fl_before + 2 && !wa.active && !ra.last_active_event,
              "nested inactive->active->inactive delivered both genuine focus_lost events");
    }

    /* Nested activation inside IM_THEME_CHANGED palette retry supersedes outer activation. */
    {
        fake_app_ctx pctx = {.light_theme = 1u, .fail_reads = 10};
        im_win_appearance_ops pops = {
            .reg_get_value = fake_reg_get, .system_parameters_info = fake_spi,
            .get_caret_blink_time = fake_blink, .get_double_click_time = fake_dblclk, .user = &pctx,
        };
        im_win_set_appearance_ops(&pops);
        SendMessageW(ha, WM_SETTINGCHANGE, 0, 0); /* arms palette_retry_pending */
        CHECK(wa.state->palette_retry_pending, "palette_retry_pending armed after failed read");
        pctx.fail_reads = 0;
        pctx.light_theme = 0u;
        ra.mode = 11; /* IM_THEME_CHANGED sends WA_INACTIVE */
        SendMessageW(ha, WM_ACTIVATE, WA_ACTIVE, 0);
        CHECK(!wa.active && !ra.last_active_event, "palette-retry nested deactivation superseded outer WA_ACTIVE");
        im_win_set_appearance_ops(NULL);
    }

    /* Two-popup re-entrant close during external deactivate: popup 2 gets on_dismiss, public invalidation/backdrop/set_state all fail,
       closing_invalidates == 0, surviving sibling wb unaffected. */
    {
        act_rec rc = {0};
        im_window wc = {.title = L"TwoPopClose", .width = 200, .height = 120, .user = &rc, .paint = act_paint, .event = act_event};
        CHECK(im_window_open(&wc, true), "open TwoPopClose");
        SendMessageW(wc.state->native, WM_ACTIVATE, WA_ACTIVE, 0);
        popup_act_rec q1 = {.owner = &wc, .dismiss_action = 1};
        popup_act_rec q2 = {.owner = &wc, .dismiss_action = 2};
        im_popup_config qc1 = pcfg, qc2 = pcfg;
        qc1.user = &q1; qc2.user = &q2;
        CHECK(im_popup_open(&wc, &qc1) && im_popup_open(&wc, &qc2), "open two popups for close test");
        im_win_test_reset_closing_invalidates();
        int ev_before = rc.event_count, pt_before = rc.paint_count;
        bool wb_act_before = wb.active;
        SendMessageW(wc.state->native, WM_ACTIVATE, WA_INACTIVE, 0);
        CHECK(q1.dismiss_count == 1 && q2.dismiss_count == 1, "popup 2 still got mandatory on_dismiss");
        CHECK(!q2.api_inval_res && !q2.api_invals_res && !q2.api_backdrop_res &&
              !q2.api_state_res && q2.api_state_err == IM_WINDOW_ERR_NOT_OPEN,
              "closing owner rejected invalidate/invalidate_rects/set_backdrop/set_state");
        CHECK(rc.event_count == ev_before && rc.paint_count == pt_before, "closing owner got zero follow-up events/paints");
        CHECK(im_win_test_closing_invalidates() == 0 && wb.active == wb_act_before, "zero closing invalidates and sibling untouched");
    }

    /* Two independent closing-frame nested-drain runs (0ms IM_MSG_FRAME_WAKE and 10ms WM_TIMER). */
    for (int fcase = 0; fcase < 2; fcase++) {
        act_rec rf = {.mode = 8};
        im_window wf = {.title = L"CloseFrame", .width = 180, .height = 110, .user = &rf,
                        .paint = act_paint, .event = act_event, .tick = act_tick};
        CHECK(im_window_open(&wf, true), "open CloseFrame");
        SendMessageW(wf.state->native, WM_ACTIVATE, WA_ACTIVE, 0);
        im_window_invalidate(&wf, 0, 0, 20, 20); /* outstanding update region */
        CHECK(im_window_request_frame(&wf, fcase == 0 ? 0u : 10u), "arm closing frame");
        if (fcase == 1) {
            /* Deliver WM_TIMER directly with matching token while closing inside drain. */
            PostMessageW(wf.state->native, WM_TIMER, (WPARAM)wf.frame_token, 0);
        }
        int pt_before = rf.paint_count;
        SendMessageW(wf.state->native, WM_ACTIVATE, WA_INACTIVE, 0);
        CHECK(wf.state == NULL && rf.paint_count == pt_before && rf.tick_count == 0,
              "closing frame drain validated WM_PAINT with zero paint and zero tick callbacks");
    }

    /* Re-entrant close from im_window_set_state + sibling deactivate closing/reopening/recursive-loop during ShowWindow
       + im_win_test_fail_next_draw during ShowWindow preserving IM_WINDOW_ERR_DRAW_FAILED across popup teardown. */
    {
        act_rec rs = {.mode = 3};
        im_window ws = {.title = L"SetStateClose", .width = 180, .height = 110, .user = &rs, .paint = act_paint, .event = act_event};
        CHECK(im_window_open(&ws, false), "open SetStateClose");
        CHECK(im_window_set_state(&ws, IM_WINDOW_MINIMIZED), "minimize SetStateClose");
        CHECK(!im_window_set_state(&ws, IM_WINDOW_NORMAL) && im_window_last_error(&ws) == IM_WINDOW_ERR_NOT_OPEN && !ws.active,
              "re-entrant close during im_window_set_state returned false with IM_WINDOW_ERR_NOT_OPEN");

        /* Sibling deactivate closes newly opening window during ShowWindow. */
        act_rec rnew = {0};
        im_window wnew = {.title = L"SibClose", .width = 180, .height = 110, .user = &rnew, .paint = act_paint, .event = act_event};
        SendMessageW(ha, WM_ACTIVATE, WA_ACTIVE, 0);
        ra.peer = &wnew; ra.peer_close_on_deactivate = true;
        bool opened = im_window_open(&wnew, true);
        if (ra.peer_close_on_deactivate) {
            /* If headless desktop did not send WA_INACTIVE on ShowWindow, clean up and exercise via after_show_hook. */
            ra.peer_close_on_deactivate = false;
            im_window_close(&wnew);
            after_show_ctx h5 = {.kind = 5};
            im_win_test_set_after_show_hook(test_after_show_cb, &h5);
            CHECK(!im_window_open(&wnew, false), "close-and-reopen during ShowWindow returned false");
            CHECK(wnew.state != NULL && im_window_close(&wnew), "replacement window survived close-and-reopen");
        } else {
            CHECK(!opened && !wnew.active && im_window_last_error(&wnew) == IM_WINDOW_ERR_NOT_OPEN,
                  "sibling close during ShowWindow returned false with IM_WINDOW_ERR_NOT_OPEN");
        }
        ra.peer = NULL;

        /* Draw failure during ShowWindow with live owned pop-up whose on_dismiss calls im_window_set_title_bar_height
           must preserve IM_WINDOW_ERR_DRAW_FAILED and expose owner->active == false inside on_dismiss. */
        act_rec rdraw = {0};
        im_window wdraw = {.title = L"DrawFail", .width = 180, .height = 110, .user = &rdraw, .paint = act_paint, .event = act_event};
        popup_act_rec pdraw = {.owner = &wdraw, .dismiss_action = 9, .dismiss_saw_owner_active = true};
        after_show_ctx h4 = {.kind = 4, .prec = &pdraw};
        im_win_test_set_after_show_hook(test_after_show_cb, &h4);
        CHECK(!im_window_open(&wdraw, false) && h4.verified && pdraw.dismiss_count == 1 && !pdraw.dismiss_saw_owner_active &&
              im_window_last_error(&wdraw) == IM_WINDOW_ERR_DRAW_FAILED,
              "re-entrant draw failure during ShowWindow ran popup on_dismiss with active=false and preserved IM_WINDOW_ERR_DRAW_FAILED");

        /* Draw failure during im_window_set_state with live owned pop-up whose on_dismiss calls im_window_set_title_bar_height. */
        act_rec rds = {.mode = 16};
        im_window wds = {.title = L"SetStateDrawFail", .width = 180, .height = 110, .user = &rds, .paint = act_paint, .event = act_event};
        CHECK(im_window_open(&wds, false), "open SetStateDrawFail");
        CHECK(im_window_set_state(&wds, IM_WINDOW_MINIMIZED), "minimize SetStateDrawFail");
        popup_act_rec pds = {.owner = &wds, .dismiss_action = 9, .dismiss_saw_owner_active = true};
        im_popup_config cds = pcfg; cds.user = &pds;
        CHECK(im_popup_open(&wds, &cds) != 0, "open popup on SetStateDrawFail");
        CHECK(!im_window_set_state(&wds, IM_WINDOW_NORMAL) && pds.dismiss_count == 1 && !pds.dismiss_saw_owner_active &&
              im_window_last_error(&wds) == IM_WINDOW_ERR_DRAW_FAILED && !wds.active,
              "re-entrant draw failure during im_window_set_state ran popup on_dismiss with active=false and preserved IM_WINDOW_ERR_DRAW_FAILED");

        /* Opening suppression: WM_KILLFOCUS, WM_KEYDOWN, and WM_SETTINGCHANGE pumped while st->opening == true
           must deliver zero event callbacks before im_window_open returns. */
        fake_app_ctx octx = {.light_theme = 0u};
        im_win_appearance_ops oops = {
            .reg_get_value = fake_reg_get, .system_parameters_info = fake_spi,
            .get_caret_blink_time = fake_blink, .get_double_click_time = fake_dblclk, .user = &octx,
        };
        im_win_set_appearance_ops(&oops);
        act_rec ropen = {0};
        im_window wopen = {.title = L"OpenSupp", .width = 180, .height = 110, .user = &ropen, .paint = act_paint, .event = act_event};
        after_show_ctx h10 = {.kind = 10, .fctx = &octx};
        im_win_test_set_after_show_hook(test_after_show_cb, &h10);
        CHECK(im_window_open(&wopen, false) && h10.verified, "open OpenSupp with opening-suppression hook");
        CHECK(ropen.event_count == 0 && ropen.focus_lost_count == 0 && ropen.key_count == 0 && ropen.theme_count == 0,
              "zero callbacks delivered during opening for WM_KILLFOCUS, WM_KEYDOWN, and WM_SETTINGCHANGE");
        im_win_set_appearance_ops(NULL);
        CHECK(im_window_close(&wopen), "close OpenSupp");

        /* Re-entrant im_window_close during active event handler with owned pop-up:
           both on_dismiss and the event handler immediately after im_window_close must see window->active == false
           and im_window_is_active(window) == false. */
        act_rec rrc = {.mode = 15, .post_close_active_field = true, .post_close_active_query = true};
        im_window wrc = {.title = L"ReentClose", .width = 180, .height = 110, .user = &rrc, .paint = act_paint, .event = act_event};
        CHECK(im_window_open(&wrc, true), "open ReentClose");
        SendMessageW(wrc.state->native, WM_ACTIVATE, WA_ACTIVE, 0);
        CHECK(wrc.active && im_window_is_active(&wrc), "ReentClose is active before re-entrant close");
        popup_act_rec prc = {.owner = &wrc, .dismiss_saw_owner_active = true};
        im_popup_config crc = pcfg; crc.user = &prc;
        CHECK(im_popup_open(&wrc, &crc) != 0, "open popup on ReentClose");
        SendMessageW(wrc.state->native, WM_KEYDOWN, 'Q', 0);
        CHECK(prc.dismiss_count == 1 && !prc.dismiss_saw_owner_active,
              "popup on_dismiss during re-entrant close saw window->active == false and im_window_is_active == false");
        CHECK(!rrc.post_close_active_field && !rrc.post_close_active_query,
              "event handler immediately after re-entrant im_window_close saw active == false on field and query");
        CHECK(wrc.state == NULL && !wrc.active && !im_window_is_active(&wrc),
              "ReentClose finished closed and inactive");
    }

    /* Failed InvalidateRect retry tests: direct self-scheduled PostMessageW retry, exhaustion + recovery,
       PostMessageW failure fallback + opposite-corner/interior survival, and set_state invalidate_fail_seq. */
    {
        act_rec rr = {0};
        im_window wr = {.title = L"RetryW", .width = 200, .height = 120, .user = &rr, .paint = act_paint, .event = act_event};
        CHECK(im_window_open(&wr, true), "open RetryW");
        HWND hr = wr.state->native;
        SendMessageW(hr, WM_ACTIVATE, WA_ACTIVE, 0);
        SendMessageW(hr, WM_PAINT, 0, 0);
        /* (a) Direct activation with fail_next_invalidate(1) recovers via self-scheduled IM_MSG_REDRAW_RETRY. */
        im_win_test_reset_full_invalidates(&wr);
        im_win_test_fail_next_invalidate(1);
        SendMessageW(hr, WM_ACTIVATE, WA_INACTIVE, 0);
        CHECK(im_window_last_error(&wr) == IM_WINDOW_ERR_DRAW_FAILED && wr.state->redraw_retry_pending,
              "failed activation invalidate armed redraw_retry_pending");
        drain_thread_messages(16);
        CHECK(!wr.state->redraw_retry_pending && im_win_test_full_invalidates(&wr) >= 1,
              "self-scheduled PostMessageW retry completed full invalidation");

        /* (b) Exhaustion (bounded 4 attempts, pending retained) + subsequent message recovers.
           Keep invalidation failing across any stray OS messages during drain_thread_messages(32),
           then clear the fault right before the explicit recovery WM_MOUSEMOVE. */
        im_win_test_fail_next_invalidate(64);
        SendMessageW(hr, WM_ACTIVATE, WA_ACTIVE, 0);
        drain_thread_messages(32);
        CHECK(wr.state->redraw_retry_pending && im_window_last_error(&wr) == IM_WINDOW_ERR_DRAW_FAILED,
              "retry exhaustion stopped after bounded attempts and kept redraw_retry_pending");
        im_win_test_fail_next_invalidate(0);
        SendMessageW(hr, WM_MOUSEMOVE, 0, MAKELPARAM(1, 1));
        CHECK(!wr.state->redraw_retry_pending, "subsequent message recovered after exhaustion");

        /* (c) PostMessageW failure fallback + partial paint + post-partial-paint opposite-corner damage survival. */
        SendMessageW(hr, WM_PAINT, 0, 0);
        int cw = wr.last_width, ch = wr.last_height;
        im_win_test_fail_next_invalidate(1);
        im_win_test_fail_next_post(1);
        SendMessageW(hr, WM_ACTIVATE, WA_INACTIVE, 0);
        CHECK(wr.state->redraw_retry_pending && !wr.state->redraw_retry_posted, "PostMessageW failure left fallback armed");
        im_window_invalidate(&wr, 16, 16, 48, 48);
        /* Fail the trailing retry inside paint() too so we verify partial paint does not discharge redraw_retry_pending. */
        im_win_test_fail_next_invalidate(1);
        im_win_test_fail_next_post(1);
        SendMessageW(hr, WM_PAINT, 0, 0);
        CHECK(wr.state->redraw_retry_pending, "intervening partial paint did not discharge redraw_retry_pending");
        /* Queue opposite corners AFTER intervening partial paint; recovery must still clear pending_count and produce full_redraw. */
        im_window_invalidate(&wr, 0, 0, 8, 8);
        im_window_invalidate(&wr, cw - 8, ch - 8, cw, ch);
        im_win_test_reset_full_invalidates(&wr);
        SendMessageW(hr, WM_MOUSEMOVE, 0, MAKELPARAM(2, 2));
        CHECK(!wr.state->redraw_retry_pending && im_win_test_full_invalidates(&wr) >= 1, "fallback recovered with full invalidation");
        SendMessageW(hr, WM_PAINT, 0, 0);
        CHECK(rr.last_full_redraw && rr.last_dirty_count == 1 &&
              rr.last_dirty0.right == cw && rr.last_dirty0.bottom == ch,
              "post-partial-paint opposite-corner retry produced full-client repaint");

        /* (d) im_window_set_state with fail_next_invalidate(1) + nested im_window_set_title_bar_height preserves error via invalidate_fail_seq. */
        rr.mode = 7;
        im_win_test_fail_next_invalidate(1);
        CHECK(!im_window_set_state(&wr, IM_WINDOW_MAXIMIZED) && im_window_last_error(&wr) == IM_WINDOW_ERR_DRAW_FAILED,
              "im_window_set_state preserved nested invalidate failure despite setter overwriting last_error");
        drain_thread_messages(16);
        CHECK(im_window_close(&wr), "close RetryW");
    }

    /* Nested paint regressions (activation + resize in paint, and unchanged-activation partial paint coherence). */
    {
        act_rec rn = {.mode = 9};
        im_window wn = {.title = L"NestedPaint", .width = 200, .height = 120, .user = &rn, .paint = act_paint, .event = act_event};
        CHECK(im_window_open(&wn, true), "open NestedPaint");
        SendMessageW(wn.state->native, WM_ACTIVATE, WA_ACTIVE, 0);
        SendMessageW(wn.state->native, WM_PAINT, 0, 0);
        CHECK(!wn.painted, "superseded outer paint left painted=false");
        SendMessageW(wn.state->native, WM_PAINT, 0, 0);
        CHECK(wn.painted && rn.last_full_redraw && rn.last_paint_active == wn.active,
              "settled repaint completed after nested activation+resize");

        rn.mode = 10; rn.did_nested_paint_action = false; rn.paint_fill_color = 0x00224466u;
        im_window_invalidate(&wn, 0, 0, 40, 40);
        SendMessageW(wn.state->native, WM_PAINT, 0, 0);
        SendMessageW(wn.state->native, WM_PAINT, 0, 0);
        CHECK(rn.did_nested_paint_action && wn.buffer && wn.buffer[0] == 0x00224466u && rn.last_full_redraw,
              "nested partial paint kept persistent buffer coherent");

        /* Independent nested resize-only paint (no activation change) + outer canvas write after nested paint returns. */
        SendMessageW(wn.state->native, WM_ACTIVATE, native_active_oracle(&wn) ? WA_ACTIVE : WA_INACTIVE, 0);
        int prev_w = wn.last_width;
        bool prev_act = wn.active;
        rn.mode = 25; rn.did_nested_paint_action = false; rn.paint_fill_color = 0x00335577u;
        im_window_invalidate(&wn, 0, 0, wn.last_width, wn.last_height);
        SendMessageW(wn.state->native, WM_PAINT, 0, 0);
        CHECK(rn.did_nested_paint_action && wn.active == prev_act && !wn.painted,
              "nested resize-only paint left outer paint unsettled without changing activation");
        rn.mode = 0; rn.paint_fill_color = 0x00778899u;
        SendMessageW(wn.state->native, WM_PAINT, 0, 0);
        CHECK(wn.painted && wn.last_width != prev_w && wn.buffer && wn.buffer[0] == 0x00778899u,
              "settled repaint after nested resize-only paint completed with new geometry");

        /* Unrecognized WM_ACTIVATE low word (99) must not activate an inactive window. */
        SendMessageW(wn.state->native, WM_ACTIVATE, WA_INACTIVE, 0);
        int ac_unrec = rn.active_changed_count;
        SendMessageW(wn.state->native, WM_ACTIVATE, MAKEWPARAM(99, 0), 0);
        CHECK(!wn.active && rn.active_changed_count == ac_unrec,
              "unrecognized WM_ACTIVATE low word did not activate window");

        CHECK(im_window_close(&wn), "close NestedPaint");
    }

    /* Close ActA and ActB before im_window_run one-frame & external WM_QUIT regressions. */
    CHECK(im_window_close(&wa) && im_window_close(&wb), "close ActA and ActB");

    /* One-frame runner: inactive->active->inactive opening reversal + resize after opening paint + terminal exhaustion/post-fail. */
    {
        after_show_ctx h2 = {.kind = 2};
        act_rec r1 = {0};
        im_window w1 = {.title = L"OneFRev", .width = 200, .height = 120, .user = &r1, .paint = act_paint, .event = act_event};
        im_win_test_set_after_show_hook(test_after_show_cb, &h2);
        CHECK(im_window_run(&w1, true) && h2.verified && r1.paint_count >= 2,
              "one-frame runner waited for corrective repaint after inactive->active->inactive opening reversal");

        after_show_ctx h3 = {.kind = 3};
        act_rec r2 = {0};
        im_window w2 = {.title = L"OneFRes", .width = 200, .height = 120, .user = &r2, .paint = act_paint, .event = act_event};
        im_win_test_set_after_show_hook(test_after_show_cb, &h3);
        CHECK(im_window_run(&w2, true) && h3.verified && r2.paint_count >= 2,
              "one-frame runner waited for repaint at resized geometry");

        /* Terminal failures in one-frame mode (triggered mid-loop during first paint, no external wake needed):
           12=stalled PostMessageW failure, 13=mid-loop minimize, 14=mid-loop hide,
           16=retry exhaustion (4 bounded retries), 18=0x0 empty client resize. */
        const int tmodes[] = {12, 13, 14, 16, 18};
        for (size_t ti = 0; ti < sizeof(tmodes) / sizeof(tmodes[0]); ti++) {
            int tmode = tmodes[ti];
            act_rec r3 = {.mode = tmode};
            im_window w3 = {.title = L"OneFFail", .width = 200, .height = 120, .user = &r3, .paint = act_paint, .event = act_event};
            bool res = im_window_run(&w3, true);
            im_win_test_fail_next_invalidate(0);
            im_win_test_fail_next_post(0);
            if (!(!res && r3.did_nested_paint_action && im_window_last_error(&w3) == IM_WINDOW_ERR_DRAW_FAILED)) {
                write_str("FAIL: one-frame terminal tmode=");
                char d[2] = {(char)('0' + (tmode - 10)), 0};
                write_str(d);
                write_str(res ? " res=true" : " res=false");
                write_str(r3.did_nested_paint_action ? " ran=1" : " ran=0");
                write_str(" err=");
                write_str(im_window_error_name(im_window_last_error(&w3)));
                write_str("\n");
                return 1;
            }
        }

        /* Failed partial invalidation during first paint in one-frame mode recovers via bounded full retry and settles. */
        act_rec rpi = {.mode = 20};
        im_window wpi = {.title = L"OneFPartFail", .width = 200, .height = 120, .user = &rpi, .paint = act_paint, .event = act_event};
        CHECK(im_window_run(&wpi, true) && rpi.did_nested_paint_action && rpi.paint_count >= 2,
              "one-frame runner recovered from failed partial invalidation during first paint");

        /* Close during corrective repaint in one-frame mode returns false. */
        act_rec rclose = {.mode = 17};
        im_window wclose = {.title = L"OneFClose", .width = 200, .height = 120, .user = &rclose, .paint = act_paint, .event = act_event};
        CHECK(!im_window_run(&wclose, true) && rclose.did_nested_paint_action && wclose.state == NULL,
              "one-frame runner returned false when closed during corrective repaint");

        /* Failed original replaced mid-loop by a cleanly painted replacement: original run MUST still return false,
           replacement stays open, and replacement schedules a frame and delivers its tick in im_window_run_loop. */
        act_rec rsib_fail = {.mode = 24}, rfr = {.mode = 21};
        im_window wsib_fail = {.title = L"RunFailSib", .width = 180, .height = 110, .user = &rsib_fail, .paint = act_paint, .event = act_event};
        im_window wfr = {.title = L"RunFailRep", .width = 180, .height = 110, .user = &rfr, .paint = act_paint, .event = act_event, .tick = act_tick};
        CHECK(im_window_open(&wsib_fail, false), "open RunFailSib");
        rsib_fail.peer = &wfr;
        rfr.peer = &wsib_fail;
        CHECK(!im_window_run(&wfr, false) && rfr.did_nested_paint_action && rsib_fail.mode == 0 &&
              wfr.state != NULL && wfr.painted && !wfr.failed,
              "im_window_run preserved failed-original false result after clean replacement paint");
        rfr.close_on_tick = true;
        CHECK(im_window_request_frame(&wfr, 0u), "schedule frame on replacement window");
        CHECK(im_window_run_loop() && rfr.tick_count >= 1 && wfr.state == NULL && wsib_fail.state == NULL,
              "replacement window delivered scheduled frame tick and completed subsequent im_window_run_loop cleanly");

        /* Nested sibling owner-exit wake: sibling callback closes run target and drains initial IM_MSG_LOOP_WAKE,
           so only procedure-exit im_win_maybe_wake_loop() posts a fresh IM_MSG_LOOP_WAKE (WM_APP + 3). */
        act_rec rsib_w = {.mode = 21}, rw_own = {.mode = 27};
        im_window wsib_w = {.title = L"WakeOwnSib", .width = 180, .height = 110, .user = &rsib_w, .paint = act_paint, .event = act_event};
        im_window ww_own = {.title = L"WakeOwnTgt", .width = 180, .height = 110, .user = &rw_own, .paint = act_paint, .event = act_event};
        CHECK(im_window_open(&wsib_w, false), "open WakeOwnSib");
        SendMessageW(wsib_w.state->native, WM_PAINT, 0, 0);
        drain_thread_messages(32);
        rsib_w.peer = &ww_own;
        rw_own.target_hwnd = wsib_w.state->native;
        CHECK(!im_window_run(&ww_own, false) && rw_own.did_nested_paint_action && rsib_w.mode == 0 &&
              rw_own.exit_wake_seen && ww_own.state == NULL,
              "procedure-exit im_win_maybe_wake_loop posted fresh IM_MSG_LOOP_WAKE after sibling drained initial wake");
        CHECK(im_window_close(&wsib_w), "close WakeOwnSib");

        /* Nested popup-exit wake: popup callback closes run target and drains initial IM_MSG_LOOP_WAKE,
           so only popup_proc-exit im_win_maybe_wake_loop() posts a fresh IM_MSG_LOOP_WAKE (WM_APP + 3). */
        act_rec rsib_p = {0}, rw_pop = {.mode = 27};
        im_window wsib_p = {.title = L"WakePopSib", .width = 180, .height = 110, .user = &rsib_p, .paint = act_paint, .event = act_event};
        im_window ww_pop = {.title = L"WakePopTgt", .width = 180, .height = 110, .user = &rw_pop, .paint = act_paint, .event = act_event};
        CHECK(im_window_open(&wsib_p, false), "open WakePopSib");
        popup_act_rec pw_rec = {.owner = &wsib_p, .peer_to_close = &ww_pop, .dismiss_action = 11};
        im_popup_config cpw = pcfg; cpw.user = &pw_rec;
        im_popup_handle hpw = im_popup_open(&wsib_p, &cpw);
        CHECK(hpw != 0, "open WakePop popup");
        pw_rec.self_hwnd = im_win_popup_hwnd(hpw);
        SendMessageW(wsib_p.state->native, WM_PAINT, 0, 0);
        SendMessageW(im_win_popup_hwnd(hpw), WM_PAINT, 0, 0);
        drain_thread_messages(32);
        rw_pop.target_hwnd = im_win_popup_hwnd(hpw);
        CHECK(!im_window_run(&ww_pop, false) && rw_pop.did_nested_paint_action && pw_rec.dismiss_action == 0 &&
              rw_pop.exit_wake_seen && ww_pop.state == NULL,
              "popup_proc-exit im_win_maybe_wake_loop posted fresh IM_MSG_LOOP_WAKE after popup drained initial wake");
        CHECK(im_window_close(&wsib_p), "close WakePopSib");

        /* Synchronous sibling deactivation during im_window_run ShowWindow attempts recursive runner entry. */
        act_rec rsib_rec = {.recursive_loop_res = true, .recursive_run_res = true};
        act_rec rrec_sib = {.mode = 28};
        im_window wsib_rec = {.title = L"RecSib", .width = 180, .height = 110, .user = &rsib_rec, .paint = act_paint, .event = act_event};
        im_window wrec_sib = {.title = L"RecTgt", .width = 180, .height = 110, .user = &rrec_sib, .paint = act_paint, .event = act_event};
        CHECK(im_window_open(&wsib_rec, true), "open RecSib");
        SendMessageW(wsib_rec.state->native, WM_ACTIVATE, WA_ACTIVE, 0);
        rsib_rec.peer = &wrec_sib;
        rsib_rec.peer_recursive_loop_on_deactivate = true;
        after_show_ctx hrec_sib = {.kind = 12, .sib = &wsib_rec};
        im_win_test_set_after_show_hook(test_after_show_cb, &hrec_sib);
        CHECK(im_window_run(&wrec_sib, false) && !rsib_rec.peer_recursive_loop_on_deactivate &&
              !rsib_rec.recursive_loop_res && !rsib_rec.recursive_run_res &&
              rsib_rec.recursive_run_err == IM_WINDOW_ERR_LOOP_ACTIVE,
              "synchronous sibling deactivation during im_window_run ShowWindow rejected recursive runner entry");
        CHECK(im_window_close(&wsib_rec), "close RecSib");

        /* Replacement window during im_window_run (both ShowWindow and mid-loop): original run returns false/true
           for the original instance without closing the replacement window. */
        act_rec rrep1 = {0};
        im_window wrep1 = {.title = L"RunRepOpen", .width = 180, .height = 110, .user = &rrep1, .paint = act_paint, .event = act_event};
        after_show_ctx hrep = {.kind = 5};
        im_win_test_set_after_show_hook(test_after_show_cb, &hrep);
        CHECK(!im_window_run(&wrep1, true) && hrep.verified && wrep1.state != NULL,
              "im_window_run returned false when replaced during ShowWindow and left replacement open");
        CHECK(im_window_close(&wrep1), "close replacement from ShowWindow");

        act_rec rsib_rep = {0}, rrep2 = {.mode = 19};
        im_window wsib_rep = {.title = L"RunRepSib", .width = 180, .height = 110, .user = &rsib_rep, .paint = act_paint, .event = act_event};
        im_window wrep2 = {.title = L"RunRepLoop", .width = 180, .height = 110, .user = &rrep2, .paint = act_paint, .event = act_event};
        CHECK(im_window_open(&wsib_rep, false), "open RunRepSib");
        rsib_rep.peer = &wrep2;
        rrep2.peer = &wsib_rep;
        CHECK(im_window_run(&wrep2, false) && rrep2.did_nested_paint_action && !rsib_rep.peer_reopen_on_deactivate &&
              wrep2.state != NULL,
              "im_window_run returned true for painted original when replaced mid-loop and left replacement open");
        CHECK(im_window_close(&wrep2) && im_window_close(&wsib_rep), "close mid-loop replacement and sibling");

        /* Recursive im_window_run_loop / im_window_run during im_window_run fails with IM_WINDOW_ERR_LOOP_ACTIVE. */
        act_rec rrec = {0};
        im_window wrec = {.title = L"RunRec", .width = 180, .height = 110, .user = &rrec, .paint = act_paint, .event = act_event};
        after_show_ctx hrec = {.kind = 11, .rec_loop_res = true, .rec_run_res = true};
        im_win_test_set_after_show_hook(test_after_show_cb, &hrec);
        CHECK(im_window_run(&wrec, true) && hrec.verified && !hrec.rec_loop_res &&
              !hrec.rec_run_res && hrec.rec_run_err == IM_WINDOW_ERR_LOOP_ACTIVE,
              "recursive im_window_run_loop and im_window_run rejected with IM_WINDOW_ERR_LOOP_ACTIVE");
    }

    /* Wake-up consumption with surviving sibling + external WM_QUIT preservation (zero & nonzero) + queue cleanliness. */
    {
        /* Closing one sibling posts IM_MSG_LOOP_WAKE which is consumed while the surviving sibling stays open,
           then closing the surviving sibling exits im_window_run_loop with true and zero stray WM_QUIT. */
        act_rec rs1 = {0}, rs2 = {0};
        im_window ws1 = {.title = L"WakeSib1", .width = 160, .height = 100, .user = &rs1, .paint = act_paint, .event = act_event};
        im_window ws2 = {.title = L"WakeSib2", .width = 160, .height = 100, .user = &rs2, .paint = act_paint, .event = act_event};
        CHECK(im_window_open(&ws1, false) && im_window_open(&ws2, false), "open WakeSib1 and WakeSib2");
        PostMessageW(ws1.state->native, WM_CLOSE, 0, 0);
        PostMessageW(ws2.state->native, WM_CLOSE, 0, 0);
        CHECK(im_window_run_loop() && ws1.state == NULL && ws2.state == NULL,
              "im_window_run_loop consumed sibling wake and exited cleanly only after both siblings closed");
        MSG qcheck = {0};
        CHECK(!PeekMessageW(&qcheck, NULL, WM_QUIT, WM_QUIT, PM_NOREMOVE),
              "normal SDK teardown left zero stray WM_QUIT in thread queue");

        /* External WM_QUIT zero (returns true) and nonzero (returns false) in im_window_run_loop. */
        act_rec rq0 = {0};
        im_window wq0 = {.title = L"QuitZero", .width = 160, .height = 100, .user = &rq0, .paint = act_paint};
        CHECK(im_window_open(&wq0, false), "open QuitZero");
        PostQuitMessage(0);
        CHECK(im_window_run_loop(), "im_window_run_loop returned true on zero external WM_QUIT");
        CHECK(im_window_close(&wq0), "close QuitZero");

        act_rec rq = {0};
        im_window wq = {.title = L"QuitTest", .width = 160, .height = 100, .user = &rq, .paint = act_paint};
        CHECK(im_window_open(&wq, false), "open QuitTest");
        PostQuitMessage(7);
        CHECK(!im_window_run_loop(), "im_window_run_loop returned false on nonzero external WM_QUIT");
        CHECK(im_window_close(&wq), "close QuitTest");

        /* External WM_QUIT (both 0 and 42) posted before last-window teardown survives teardown AND reopening with exact exit code. */
        const int qcodes[2] = {0, 42};
        for (int qidx = 0; qidx < 2; qidx++) {
            act_rec rqp = {0};
            im_window wqp = {.title = L"QuitPres", .width = 160, .height = 100, .user = &rqp, .paint = act_paint};
            CHECK(im_window_open(&wqp, false), "open QuitPres");
            PostQuitMessage(qcodes[qidx]);
            CHECK(im_window_close(&wqp), "close QuitPres (last window teardown)");
            CHECK(im_window_open(&wqp, false), "reopen QuitPres");
            MSG qpres = {0};
            bool found_quit = false;
            WPARAM quit_code = (WPARAM)-1;
            for (int qi = 0; qi < 64 && PeekMessageW(&qpres, NULL, 0, 0, PM_REMOVE); qi++) {
                if (qpres.message == WM_QUIT) {
                    found_quit = true;
                    quit_code = qpres.wParam;
                    break;
                }
            }
            CHECK(found_quit && quit_code == (WPARAM)qcodes[qidx],
                  "external WM_QUIT (zero and nonzero) survived last-window teardown and reopen");
            CHECK(im_window_close(&wqp), "close reopened QuitPres");
        }

        /* External WM_QUIT (0 and 7) posted BETWEEN activation change and corrective repaint in one-frame mode. */
        act_rec rqc0 = {.mode = 22};
        im_window wqc0 = {.title = L"QuitCorr0", .width = 180, .height = 110, .user = &rqc0, .paint = act_paint, .event = act_event};
        CHECK(!im_window_run(&wqc0, true) && rqc0.did_nested_paint_action && rqc0.paint_count == 1 && wqc0.state == NULL,
              "external WM_QUIT(0) between activation and corrective repaint cancelled one-frame runner");

        act_rec rqc7 = {.mode = 23};
        im_window wqc7 = {.title = L"QuitCorr7", .width = 180, .height = 110, .user = &rqc7, .paint = act_paint, .event = act_event};
        CHECK(!im_window_run(&wqc7, true) && rqc7.did_nested_paint_action && rqc7.paint_count == 1 && wqc7.state == NULL,
              "external WM_QUIT(7) between activation and corrective repaint cancelled one-frame runner");

        /* External WM_QUIT zero and nonzero in im_window_run(..., true) both cancel before settlement. */
        act_rec rqf0 = {0};
        im_window wqf0 = {.title = L"QuitOF0", .width = 160, .height = 100, .user = &rqf0, .paint = act_paint};
        PostQuitMessage(0);
        CHECK(!im_window_run(&wqf0, true) && wqf0.state == NULL,
              "im_window_run one-frame returned false on zero external WM_QUIT before settlement");

        act_rec rqf7 = {0};
        im_window wqf7 = {.title = L"QuitOF7", .width = 160, .height = 100, .user = &rqf7, .paint = act_paint};
        PostQuitMessage(7);
        CHECK(!im_window_run(&wqf7, true) && wqf7.state == NULL,
              "im_window_run one-frame returned false on nonzero external WM_QUIT before settlement");
    }

    CHECK(im_window_open_count() == 0, "0 windows open after activation suite");
    return 0;
}

typedef struct tme_spy {
    int arm_calls;
    int cancel_calls;
    int fail_next_arms;
    DWORD last_cb_size;
    DWORD last_flags;
    HWND last_hwnd;
} tme_spy;

static BOOL tme_spy_hook(LPTRACKMOUSEEVENT tme, void *user) {
    tme_spy *s = (tme_spy *)user;
    if (!tme) return FALSE;
    s->last_cb_size = tme->cbSize;
    s->last_flags = tme->dwFlags;
    s->last_hwnd = tme->hwndTrack;
    if ((tme->dwFlags & TME_CANCEL) != 0u) {
        s->cancel_calls++;
        return TRUE;
    }
    s->arm_calls++;
    if (s->fail_next_arms > 0) {
        s->fail_next_arms--;
        return FALSE;
    }
    return TRUE;
}

typedef struct pl_ptr_fake {
    bool ok;
    bool set_pen_kind_on_fail;
    im_win_pointer_sample sample;
    int32_t offset_x;
    int32_t offset_y;
} pl_ptr_fake;

static bool pl_fake_query(void *user, uint32_t pid, im_win_pointer_sample *out) {
    pl_ptr_fake *f = (pl_ptr_fake *)user;
    if (!f->ok) {
        if (f->set_pen_kind_on_fail) out->kind = IM_POINTER_KIND_PEN;
        return false;
    }
    *out = f->sample;
    out->pointer_id = pid;
    return true;
}

static bool pl_fake_s2c(void *user, void *hwnd, int32_t *x, int32_t *y) {
    pl_ptr_fake *f = (pl_ptr_fake *)user;
    (void)hwnd;
    *x -= f->offset_x;
    *y -= f->offset_y;
    return true;
}

static uint32_t pl_fake_now(void *user) {
    (void)user;
    return 7777u;
}

typedef struct pl_rec {
    int move_count;
    int down_count;
    int up_count;
    int cancel_count;
    int touch_cancel_count;
    int leave_count;
    int paint_count;
    int event_seq;
    int last_up_seq;
    int last_leave_seq;
    im_event last_leave;
    bool return_true_on_leave;
    bool close_on_leave;
    bool close_on_up;
    HWND transfer_capture_on_up;
} pl_rec;

static void pl_paint(im_window *w, im_canvas *c) {
    pl_rec *r = (pl_rec *)w->user;
    if (r) r->paint_count++;
    if (c && c->pixels && c->width > 0 && c->height > 0) {
        c->pixels[0] = 0x00224466u;
    }
}

static bool pl_event(im_window *w, const im_event *ev) {
    pl_rec *r = (pl_rec *)w->user;
    if (!r || !ev) return false;
    if (ev->kind == IM_POINTER_MOVE) { r->move_count++; return false; }
    if (ev->kind == IM_POINTER_DOWN) { r->down_count++; return false; }
    if (ev->kind == IM_POINTER_UP) {
        r->up_count++;
        r->last_up_seq = ++r->event_seq;
        if (r->transfer_capture_on_up) {
            SendMessageW(r->transfer_capture_on_up, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(15, 15));
        }
        if (r->close_on_up) {
            im_window_close(w);
        }
        return false;
    }
    if (ev->kind == IM_POINTER_CANCEL) { r->cancel_count++; return false; }
    if (ev->kind == IM_TOUCH_CANCEL) { r->touch_cancel_count++; return false; }
    if (ev->kind == IM_POINTER_LEAVE) {
        r->leave_count++;
        r->last_leave_seq = ++r->event_seq;
        r->last_leave = *ev;
        if (r->close_on_leave) {
            im_window_close(w);
            return false;
        }
        return r->return_true_on_leave;
    }
    return false;
}

static void pl_pump(HWND h) {
    MSG m = {0};
    for (int i = 0; i < 64 && PeekMessageW(&m, h, 0, 0, PM_REMOVE); i++) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
}

static bool pl_pop_quit(WPARAM *out_code) {
    MSG qm = {0};
    for (int i = 0; i < 64 && PeekMessageW(&qm, NULL, 0, 0, PM_REMOVE); i++) {
        if (qm.message == WM_QUIT) {
            if (out_code) *out_code = qm.wParam;
            return true;
        }
    }
    return false;
}

typedef struct pl_drain_ctx {
    int mode; /* 1=swap leave->quit between peeks, 2=transfer capture on phase 1, 3=close window on phase 1, 4=sync WM_MOUSELEAVE on phase 1, 5=nested WM_MOUSEMOVE then sync WM_MOUSELEAVE on phase 1 */
    int quit_code;
    bool fired;
    im_window *close_target;
    HWND capture_target;
} pl_drain_ctx;

static void pl_drain_hook_fn(HWND hwnd, int phase, void *user) {
    pl_drain_ctx *c = (pl_drain_ctx *)user;
    if (!c || c->fired) return;
    if (c->mode == 1 && phase == 0) {
        c->fired = true;
        MSG drop = {0};
        (void)PeekMessageW(&drop, hwnd, WM_MOUSELEAVE, WM_MOUSELEAVE, PM_REMOVE);
        PostQuitMessage(c->quit_code);
    } else if (c->mode == 2 && phase == 1 && c->capture_target) {
        c->fired = true;
        SendMessageW(c->capture_target, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(10, 10));
    } else if (c->mode == 3 && phase == 1 && c->close_target) {
        c->fired = true;
        im_window_close(c->close_target);
    } else if (c->mode == 4 && phase == 1) {
        c->fired = true;
        SendMessageW(hwnd, WM_MOUSELEAVE, 0, 0);
    } else if (c->mode == 5 && phase == 1) {
        c->fired = true;
        SendMessageW(hwnd, WM_MOUSEMOVE, 0, MAKELPARAM(44, 44));
        SendMessageW(hwnd, WM_MOUSELEAVE, 0, 0);
    }
}

static bool pl_popup_event(im_popup_handle handle, void *user, const im_event *ev) {
    (void)handle;
    int *cancels = (int *)user;
    if (cancels && ev && ev->kind == IM_POINTER_CANCEL) (*cancels)++;
    return false;
}

static int test_pointer_leave(void) {
    tme_spy spy = {0};
    im_win_test_set_track_mouse_event_hook(tme_spy_hook, &spy);

    /* Case A & B: one-shot arming, WM_MOUSELEAVE payload, repaint on true, re-arming, duplicate suppression. */
    pl_rec r1 = {.return_true_on_leave = true};
    im_window w1 = {.title = L"PL1", .width = 200, .height = 140, .user = &r1, .paint = pl_paint, .event = pl_event};
    CHECK(im_window_open(&w1, true), "open PL1");
    HWND h1 = w1.state->native;
    pl_pump(h1);
    spy = (tme_spy){0};
    w1.state->mouse_leave_armed = false;
    w1.state->mouse_inside = false;
    r1.leave_count = 0;
    int paints_before = r1.paint_count;

    SendMessageW(h1, WM_MOUSEMOVE, 0, MAKELPARAM(20, 20));
    CHECK(spy.arm_calls == 1 && spy.last_cb_size == sizeof(TRACKMOUSEEVENT) &&
          spy.last_flags == TME_LEAVE && spy.last_hwnd == h1,
          "first WM_MOUSEMOVE armed TrackMouseEvent with exact TME_LEAVE fields");
    SendMessageW(h1, WM_MOUSEMOVE, 0, MAKELPARAM(24, 24));
    CHECK(spy.arm_calls == 1, "second WM_MOUSEMOVE did not redundantly re-arm while already armed");

    SendMessageW(h1, WM_MOUSELEAVE, 0, 0);
    pl_pump(h1);
    CHECK(r1.leave_count == 1 && r1.last_leave.kind == IM_POINTER_LEAVE &&
          r1.last_leave.x == 0 && r1.last_leave.y == 0 &&
          r1.last_leave.pointer_id == 0u && r1.last_leave.pointer_kind == IM_POINTER_KIND_MOUSE &&
          r1.last_leave.timestamp_ms != 0u && r1.last_leave.active == w1.active &&
          r1.paint_count > paints_before,
          "WM_MOUSELEAVE delivered IM_POINTER_LEAVE with exact mouse payload and triggered repaint");

    /* Duplicate WM_MOUSELEAVE while already outside is suppressed. */
    SendMessageW(h1, WM_MOUSELEAVE, 0, 0);
    CHECK(r1.leave_count == 1, "duplicate WM_MOUSELEAVE while outside was suppressed");

    /* Re-entry re-arms TrackMouseEvent and second leave fires. */
    SendMessageW(h1, WM_MOUSEMOVE, 0, MAKELPARAM(30, 30));
    CHECK(spy.arm_calls == 2, "re-entry WM_MOUSEMOVE re-armed TrackMouseEvent");
    SendMessageW(h1, WM_MOUSELEAVE, 0, 0);
    CHECK(r1.leave_count == 2, "second WM_MOUSELEAVE delivered second IM_POINTER_LEAVE");

    /* Case C: TrackMouseEvent failure leaves unarmed and retries on next WM_MOUSEMOVE. */
    spy.fail_next_arms = 1;
    SendMessageW(h1, WM_MOUSEMOVE, 0, MAKELPARAM(32, 32));
    CHECK(spy.arm_calls == 3 && !w1.state->mouse_leave_armed, "failed TrackMouseEvent left mouse_leave_armed false");
    SendMessageW(h1, WM_MOUSEMOVE, 0, MAKELPARAM(34, 34));
    CHECK(spy.arm_calls == 4 && w1.state->mouse_leave_armed, "next WM_MOUSEMOVE retried TrackMouseEvent and armed");
    SendMessageW(h1, WM_MOUSELEAVE, 0, 0);
    CHECK(r1.leave_count == 3, "WM_MOUSELEAVE after retry delivered IM_POINTER_LEAVE");

    /* Case D: delayed queued WM_MOUSELEAVE drained on re-entry (both while outside AND rapid re-entry while mouse_inside is still true), preserving external WM_QUIT (0 and 7). */
    PostMessageW(h1, WM_MOUSELEAVE, 0, 0);
    SendMessageW(h1, WM_MOUSEMOVE, 0, MAKELPARAM(40, 40));
    pl_pump(h1);
    CHECK(r1.leave_count == 3 && w1.state->mouse_leave_armed,
          "re-entry WM_MOUSEMOVE drained stale queued WM_MOUSELEAVE without false leave");

    /* Rapid exit + re-entry while mouse_inside and mouse_leave_armed are BOTH still true. */
    int arms_before_rapid = spy.arm_calls;
    PostMessageW(h1, WM_MOUSELEAVE, 0, 0);
    SendMessageW(h1, WM_MOUSEMOVE, 0, MAKELPARAM(42, 42));
    pl_pump(h1);
    CHECK(r1.leave_count == 3 && w1.state->mouse_leave_armed && spy.arm_calls == arms_before_rapid + 1,
          "rapid re-entry while mouse_inside==true drained stale WM_MOUSELEAVE and re-armed TrackMouseEvent");
    SendMessageW(h1, WM_MOUSELEAVE, 0, 0);
    CHECK(r1.leave_count == 4, "fresh WM_MOUSELEAVE after rapid re-entry delivered IM_POINTER_LEAVE");

    int qcodes_pl[2] = {0, 7};
    for (int qi = 0; qi < 2; qi++) {
        /* 1) WM_QUIT already queued before PM_NOREMOVE. */
        PostQuitMessage(qcodes_pl[qi]);
        SendMessageW(h1, WM_MOUSEMOVE, 0, MAKELPARAM(41, 41));
        WPARAM got_q = (WPARAM)-1;
        CHECK(pl_pop_quit(&got_q) && got_q == (WPARAM)qcodes_pl[qi],
              "drain_stale_mouse_leave preserved external WM_QUIT (0 and 7) before PM_NOREMOVE");
        SendMessageW(h1, WM_MOUSELEAVE, 0, 0);
        r1.leave_count--; /* keep baseline count 4 for subsequent assertions */

        /* 2) WM_QUIT posted BETWEEN PM_NOREMOVE and PM_REMOVE (exercises the PostQuitMessage repost branch). */
        pl_drain_ctx qctx = {.mode = 1, .quit_code = qcodes_pl[qi]};
        im_win_test_set_drain_hook(pl_drain_hook_fn, &qctx);
        PostMessageW(h1, WM_MOUSELEAVE, 0, 0);
        SendMessageW(h1, WM_MOUSEMOVE, 0, MAKELPARAM(41, 41));
        im_win_test_set_drain_hook(NULL, NULL);
        WPARAM got_q2 = (WPARAM)-1;
        CHECK(qctx.fired && pl_pop_quit(&got_q2) && got_q2 == (WPARAM)qcodes_pl[qi],
              "drain_stale_mouse_leave reposted WM_QUIT (0 and 7) retrieved by PM_REMOVE");
        SendMessageW(h1, WM_MOUSELEAVE, 0, 0);
        r1.leave_count--;
    }

    /* Case E: held-pointer drag, outside move, synthetic WM_MOUSELEAVE while captured, re-entry, inside release. */
    SendMessageW(h1, WM_MOUSEMOVE, 0, MAKELPARAM(45, 45));
    int cancels_before = spy.cancel_calls;
    SendMessageW(h1, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(45, 45));
    CHECK(spy.cancel_calls == cancels_before + 1 && w1.state->mouse_captured && !w1.state->mouse_leave_armed,
          "WM_LBUTTONDOWN cancelled TME_LEAVE and acquired capture");
    SendMessageW(h1, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(-20, -20));
    SendMessageW(h1, WM_MOUSELEAVE, 0, 0);
    CHECK(r1.leave_count == 4 && r1.cancel_count == 0 && w1.state->mouse_captured,
          "WM_MOUSELEAVE while captured was suppressed and preserved held drag capture");
    SendMessageW(h1, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(50, 50));
    PostMessageW(h1, WM_MOUSELEAVE, 0, 0); /* stale delayed leave before inside release */
    int arms_before_up = spy.arm_calls;
    SendMessageW(h1, WM_LBUTTONUP, 0, MAKELPARAM(50, 50));
    pl_pump(h1);
    CHECK(r1.up_count == 1 && !w1.state->mouse_captured && spy.arm_calls == arms_before_up + 1 &&
          w1.state->mouse_leave_armed && r1.leave_count == 4,
          "inside WM_LBUTTONUP released capture, drained stale leave, and re-armed tracking");
    SendMessageW(h1, WM_MOUSELEAVE, 0, 0);
    CHECK(r1.leave_count == 5, "WM_MOUSELEAVE after inside drag release delivered IM_POINTER_LEAVE");

    /* Case F: held-pointer drag released OUTSIDE client (negative, exact right, exact bottom, HTCAPTION strip). */
    RECT rc1 = {0};
    CHECK(GetClientRect(h1, &rc1) && rc1.right > 0 && rc1.bottom > 0, "GetClientRect PL1");
    CHECK(im_window_set_title_bar_height(&w1, 32), "set title_bar_height 32");
    int out_pts[4][2] = {
        {-5, 50},
        {(int)rc1.right, 50},
        {50, (int)rc1.bottom},
        {50, 4} /* inside 32-DIP HTCAPTION strip */
    };
    for (int oi = 0; oi < 4; oi++) {
        int prev_ups = r1.up_count;
        int prev_leaves = r1.leave_count;
        int prev_seq = r1.event_seq;
        SendMessageW(h1, WM_MOUSEMOVE, 0, MAKELPARAM(60, 60));
        SendMessageW(h1, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(60, 60));
        PostMessageW(h1, WM_MOUSELEAVE, 0, 0);
        SendMessageW(h1, WM_LBUTTONUP, 0, MAKELPARAM((short)out_pts[oi][0], (short)out_pts[oi][1]));
        pl_pump(h1);
        CHECK(r1.up_count == prev_ups + 1 && r1.leave_count == prev_leaves + 1 && r1.cancel_count == 0 &&
              r1.last_up_seq > prev_seq && r1.last_leave_seq > r1.last_up_seq &&
              r1.last_leave.x == out_pts[oi][0] && r1.last_leave.y == out_pts[oi][1] &&
              r1.last_leave.pointer_id == 0u && r1.last_leave.pointer_kind == IM_POINTER_KIND_MOUSE &&
              r1.last_leave.timestamp_ms != 0u,
              "outside/boundary/HTCAPTION WM_LBUTTONUP emitted fresh IM_POINTER_UP strictly before single IM_POINTER_LEAVE with release coords");
        SendMessageW(h1, WM_MOUSELEAVE, 0, 0);
        CHECK(r1.leave_count == prev_leaves + 1, "trailing WM_MOUSELEAVE after outside release suppressed");
    }
    CHECK(im_window_set_title_bar_height(&w1, 0), "clear title_bar_height");

    /* Client-rectangle lookup failure during captured release conservatively emits IM_POINTER_UP then IM_POINTER_LEAVE without re-arming. */
    {
        int prev_ups = r1.up_count;
        int prev_leaves = r1.leave_count;
        int prev_seq = r1.event_seq;
        SendMessageW(h1, WM_MOUSEMOVE, 0, MAKELPARAM(50, 50));
        SendMessageW(h1, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(50, 50));
        int arms_before_fail_rc = spy.arm_calls;
        im_win_test_fail_next_client_rect(1);
        SendMessageW(h1, WM_LBUTTONUP, 0, MAKELPARAM(50, 50));
        CHECK(r1.up_count == prev_ups + 1 && r1.leave_count == prev_leaves + 1 &&
              r1.last_up_seq > prev_seq && r1.last_leave_seq > r1.last_up_seq &&
              spy.arm_calls == arms_before_fail_rc && !w1.state->mouse_leave_armed,
              "GetClientRect failure on captured release emitted IM_POINTER_UP then IM_POINTER_LEAVE without re-arming");
    }

    /* Case G: unmatched WM_LBUTTONUP and callback-driven capture transfer / close. */
    pl_rec r2 = {0};
    im_window w2 = {.title = L"PL2", .width = 160, .height = 120, .user = &r2, .paint = pl_paint, .event = pl_event};
    CHECK(im_window_open(&w2, false), "open PL2");
    HWND h2 = w2.state->native;
    SendMessageW(h2, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(20, 20));
    CHECK(w2.state->mouse_captured && r2.cancel_count == 0, "PL2 acquired capture");
    int leaves_unmatched = r1.leave_count;
    SendMessageW(h1, WM_LBUTTONUP, 0, MAKELPARAM(-10, -10));
    CHECK(w2.state->mouse_captured && r2.cancel_count == 0 && r1.leave_count == leaves_unmatched,
          "unmatched WM_LBUTTONUP preserved sibling capture and emitted zero IM_POINTER_LEAVE");
    SendMessageW(h2, WM_LBUTTONUP, 0, MAKELPARAM(20, 20));

    /* Capture transfer inside IM_POINTER_UP callback. */
    SendMessageW(h1, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(40, 40));
    r1.transfer_capture_on_up = h2;
    int leaves_xfer = r1.leave_count;
    SendMessageW(h1, WM_LBUTTONUP, 0, MAKELPARAM(-10, -10));
    r1.transfer_capture_on_up = NULL;
    CHECK(w2.state->mouse_captured && r2.cancel_count == 0 && r1.leave_count == leaves_xfer && !w1.state->mouse_captured,
          "capture transfer during IM_POINTER_UP preserved new capture owner and emitted zero IM_POINTER_LEAVE");
    SendMessageW(h2, WM_LBUTTONUP, 0, MAKELPARAM(15, 15));

    /* Same-window nested WM_LBUTTONDOWN inside IM_POINTER_UP preserves the new drag's capture generation. */
    SendMessageW(h1, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(40, 40));
    r1.transfer_capture_on_up = h1;
    int leaves_reacq = r1.leave_count;
    int cancels_reacq = r1.cancel_count;
    SendMessageW(h1, WM_LBUTTONUP, 0, MAKELPARAM(-10, -10));
    r1.transfer_capture_on_up = NULL;
    CHECK(w1.state->mouse_captured && r1.leave_count == leaves_reacq && r1.cancel_count == cancels_reacq,
          "same-window nested WM_LBUTTONDOWN during IM_POINTER_UP kept new drag capture with zero spurious leave or cancel");
    SendMessageW(h1, WM_LBUTTONUP, 0, MAKELPARAM(40, 40));
    CHECK(!w1.state->mouse_captured, "second drag released capture cleanly on its own WM_LBUTTONUP");

    /* Secondary buttons (right/middle) move + leave preserve existing semantics. */
    int leaves_sec = r1.leave_count;
    SendMessageW(h1, WM_MOUSEMOVE, MK_RBUTTON | MK_MBUTTON, MAKELPARAM(40, 40));
    SendMessageW(h1, WM_MOUSELEAVE, 0, 0);
    CHECK(r1.leave_count == leaves_sec + 1 && !w1.state->mouse_captured,
          "secondary buttons move + leave emitted IM_POINTER_LEAVE without altering capture");

    /* Focus loss / deactivation do not break subsequent move + leave. */
    SendMessageW(h1, WM_KILLFOCUS, 0, 0);
    SendMessageW(h1, WM_ACTIVATE, WA_INACTIVE, (LPARAM)h2);
    SendMessageW(h1, WM_MOUSEMOVE, 0, MAKELPARAM(42, 42));
    SendMessageW(h1, WM_MOUSELEAVE, 0, 0);
    CHECK(r1.leave_count == leaves_sec + 2 && !r1.last_leave.active,
          "WM_MOUSELEAVE after deactivation delivered IM_POINTER_LEAVE with active=false");
    SendMessageW(h1, WM_ACTIVATE, WA_ACTIVE, 0);

    /* Case I: entering owned popup clears owner hover without disturbing popup capture. */
    int pop_cancels = 0;
    im_popup_config pcfg = {
        .anchor = {10, 10, 40, 40},
        .width_dip = 80,
        .height_dip = 60,
        .placement = IM_POPUP_EDGE_BELOW,
        .anchor_is_client_dip = true,
        .user = &pop_cancels,
        .paint = NULL,
        .event = pl_popup_event
    };
    im_popup_handle ph = im_popup_open(&w1, &pcfg);
    CHECK(ph != 0u, "open owned popup for PL1");
    HWND phwnd = im_win_popup_hwnd(ph);
    CHECK(phwnd != NULL, "popup hwnd valid");
    SendMessageW(h1, WM_MOUSEMOVE, 0, MAKELPARAM(44, 44));
    SendMessageW(phwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(5, 5));
    int leaves_pop = r1.leave_count;
    SendMessageW(h1, WM_MOUSELEAVE, 0, 0);
    CHECK(r1.leave_count == leaves_pop + 1 && im_popup_is_open(ph) && pop_cancels == 0,
          "owner WM_MOUSELEAVE cleared owner hover without disturbing owned popup or its capture");
    SendMessageW(phwnd, WM_LBUTTONUP, 0, MAKELPARAM(5, 5));

    /* Drain-triggered popup capture takeover during owner WM_LBUTTONUP preserves popup capture and suppresses owner re-arm/leave. */
    SendMessageW(h1, WM_MOUSEMOVE, 0, MAKELPARAM(44, 44));
    SendMessageW(h1, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(44, 44));
    {
        pl_drain_ctx dpop = {.mode = 2, .capture_target = phwnd};
        int arms_dpop = spy.arm_calls;
        int leaves_dpop = r1.leave_count;
        im_win_test_set_drain_hook(pl_drain_hook_fn, &dpop);
        SendMessageW(h1, WM_LBUTTONUP, 0, MAKELPARAM(44, 44));
        im_win_test_set_drain_hook(NULL, NULL);
        CHECK(dpop.fired && im_popup_is_open(ph) && pop_cancels == 0 &&
              spy.arm_calls == arms_dpop && r1.leave_count == leaves_dpop,
              "drain-triggered popup capture takeover preserved popup capture with no owner re-arm or leave");
        SendMessageW(phwnd, WM_LBUTTONUP, 0, MAKELPARAM(5, 5));
    }
    CHECK(im_popup_close(ph), "close owned popup");

    /* Synchronous WM_MOUSELEAVE injected during release drain: zero false leave on inside release, single leave on outside release. */
    {
        int leaves_si = r1.leave_count;
        SendMessageW(h1, WM_MOUSEMOVE, 0, MAKELPARAM(44, 44));
        SendMessageW(h1, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(44, 44));
        pl_drain_ctx dsync_in = {.mode = 4};
        im_win_test_set_drain_hook(pl_drain_hook_fn, &dsync_in);
        SendMessageW(h1, WM_LBUTTONUP, 0, MAKELPARAM(44, 44));
        im_win_test_set_drain_hook(NULL, NULL);
        CHECK(dsync_in.fired && r1.leave_count == leaves_si && w1.state->mouse_leave_armed,
              "synchronous WM_MOUSELEAVE during inside release drain produced zero false leave and re-armed");

        int leaves_so = r1.leave_count;
        SendMessageW(h1, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(44, 44));
        pl_drain_ctx dsync_out = {.mode = 4};
        im_win_test_set_drain_hook(pl_drain_hook_fn, &dsync_out);
        SendMessageW(h1, WM_LBUTTONUP, 0, MAKELPARAM(-12, 44));
        im_win_test_set_drain_hook(NULL, NULL);
        CHECK(dsync_out.fired && r1.leave_count == leaves_so + 1 && !w1.state->mouse_leave_armed,
              "synchronous WM_MOUSELEAVE during outside release drain produced exactly one IM_POINTER_LEAVE");

        /* Nested WM_MOUSEMOVE + synchronous WM_MOUSELEAVE inside outer release drain preserves suppression for both inside and outside release. */
        int leaves_ni = r1.leave_count;
        SendMessageW(h1, WM_MOUSEMOVE, 0, MAKELPARAM(44, 44));
        SendMessageW(h1, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(44, 44));
        pl_drain_ctx dnest_in = {.mode = 5};
        im_win_test_set_drain_hook(pl_drain_hook_fn, &dnest_in);
        SendMessageW(h1, WM_LBUTTONUP, 0, MAKELPARAM(44, 44));
        im_win_test_set_drain_hook(NULL, NULL);
        CHECK(dnest_in.fired && r1.leave_count == leaves_ni && w1.state->mouse_leave_armed,
              "nested WM_MOUSEMOVE + WM_MOUSELEAVE during inside release drain kept outer suppression");

        int leaves_no = r1.leave_count;
        SendMessageW(h1, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(44, 44));
        pl_drain_ctx dnest_out = {.mode = 5};
        im_win_test_set_drain_hook(pl_drain_hook_fn, &dnest_out);
        SendMessageW(h1, WM_LBUTTONUP, 0, MAKELPARAM(-12, 44));
        im_win_test_set_drain_hook(NULL, NULL);
        CHECK(dnest_out.fired && r1.leave_count == leaves_no + 1 && !w1.state->mouse_leave_armed,
              "nested WM_MOUSEMOVE + WM_MOUSELEAVE during outside release drain emitted exactly one IM_POINTER_LEAVE");
    }

    /* Case H: WM_POINTERLEAVE (0x024A) pen proximity, in-contact, cancel precedence, touch/mouse/failed-query suppression. */
    pl_ptr_fake fake = {.ok = true, .offset_x = 100, .offset_y = 200};
    im_win_pointer_ops pops = {
        .query_pointer = pl_fake_query,
        .screen_to_client = pl_fake_s2c,
        .now_ms = pl_fake_now,
        .user = &fake
    };
    im_win_set_pointer_ops(&pops);
    SendMessageW(h1, WM_MOUSEMOVE, 0, MAKELPARAM(46, 46));
    CHECK(w1.state->mouse_leave_armed, "mouse tracking armed before pen proximity tests");

    /* Hovering pen 41 leaves proximity -> IM_POINTER_LEAVE (IM_POINTER_KIND_PEN) + metadata. */
    fake.ok = true;
    fake.sample = (im_win_pointer_sample){
        .kind = IM_POINTER_KIND_PEN, .screen_x = 155, .screen_y = 266, .timestamp_ms = 9001u,
        .valid_mask = IM_POINTER_HAS_PRESSURE | IM_POINTER_HAS_TILT_X | IM_POINTER_HAS_TILT_Y | IM_POINTER_HAS_PEN_FLAGS,
        .pressure = 0u, .tilt_x = 15, .tilt_y = -20, .pen_flags = IM_PEN_FLAG_BARREL,
        .canceled = false, .in_contact = false
    };
    int leaves_pen = r1.leave_count;
    SendMessageW(h1, 0x024Au /* WM_POINTERLEAVE */, MAKEWPARAM(41, 0), MAKELPARAM(155, 266));
    CHECK(r1.leave_count == leaves_pen + 1 && r1.last_leave.pointer_kind == IM_POINTER_KIND_PEN &&
          r1.last_leave.pointer_id == 41u && r1.last_leave.x == 55 && r1.last_leave.y == 66 &&
          r1.last_leave.tilt_x == 15 && r1.last_leave.tilt_y == -20 &&
          r1.last_leave.pen_flags == IM_PEN_FLAG_BARREL && r1.last_leave.timestamp_ms == 9001u &&
          w1.state->mouse_leave_armed,
          "hovering pen WM_POINTERLEAVE delivered IM_POINTER_LEAVE with pen metadata and left mouse armed");

    /* Independent pen 42 leaves proximity. */
    SendMessageW(h1, 0x024Au, MAKEWPARAM(42, 0), MAKELPARAM(160, 270));
    CHECK(r1.leave_count == leaves_pen + 2 && r1.last_leave.pointer_id == 42u,
          "second independent pen pointer_id delivered its own IM_POINTER_LEAVE");

    /* In-contact pen (via sample.in_contact and via wParam flag) suppressed. */
    fake.sample.in_contact = true;
    SendMessageW(h1, 0x024Au, MAKEWPARAM(41, 0), MAKELPARAM(155, 266));
    fake.sample.in_contact = false;
    SendMessageW(h1, 0x024Au, MAKEWPARAM(41, 0x0004u /* POINTER_MESSAGE_FLAG_INCONTACT */), MAKELPARAM(155, 266));
    CHECK(r1.leave_count == leaves_pen + 2 && r1.touch_cancel_count == 0,
          "in-contact WM_POINTERLEAVE from either sample or wParam suppressed");

    /* Canceled + in-contact -> IM_TOUCH_CANCEL (both sample-based and wParam-based with unavailable details). */
    fake.sample.in_contact = true;
    fake.sample.canceled = true;
    SendMessageW(h1, 0x024Au, MAKEWPARAM(41, 0x0004u), MAKELPARAM(155, 266));
    CHECK(r1.touch_cancel_count == 1 && r1.leave_count == leaves_pen + 2,
          "canceled+in-contact WM_POINTERLEAVE (sample) emitted IM_TOUCH_CANCEL");
    fake.sample.in_contact = false;
    fake.sample.canceled = false;

    fake.ok = false;
    fake.set_pen_kind_on_fail = false;
    SendMessageW(h1, 0x024Au, MAKEWPARAM(44, 0x8000u | 0x0004u /* CANCELED | INCONTACT */), MAKELPARAM(155, 266));
    CHECK(r1.touch_cancel_count == 2 && r1.leave_count == leaves_pen + 2,
          "wParam-canceled+in-contact WM_POINTERLEAVE with unavailable details emitted IM_TOUCH_CANCEL");
    fake.ok = true;

    /* Touch termination and mouse-originated WM_POINTERLEAVE suppressed. */
    fake.sample.kind = IM_POINTER_KIND_TOUCH;
    SendMessageW(h1, 0x024Au, MAKEWPARAM(51, 0), MAKELPARAM(155, 266));
    fake.sample.kind = IM_POINTER_KIND_MOUSE;
    SendMessageW(h1, 0x024Au, MAKEWPARAM(1, 0), MAKELPARAM(155, 266));
    CHECK(r1.leave_count == leaves_pen + 2,
          "touch-termination and mouse-originated WM_POINTERLEAVE did not emit IM_POINTER_LEAVE");

    /* Failed pointer query (invalid ID) suppressed and does not disturb mouse hover. */
    fake.ok = false;
    fake.set_pen_kind_on_fail = false;
    SendMessageW(h1, 0x024Au, MAKEWPARAM(999, 0), MAKELPARAM(155, 266));
    CHECK(r1.leave_count == leaves_pen + 2 && w1.state->mouse_leave_armed,
          "failed pointer query on WM_POINTERLEAVE was suppressed");

    /* Known pen with unavailable detail queries falls back to lParam client coords, valid_mask=0, nonzero timestamp. */
    fake.ok = false;
    fake.set_pen_kind_on_fail = true;
    SendMessageW(h1, 0x024Au, MAKEWPARAM(43, 0), MAKELPARAM(170, 280));
    CHECK(r1.leave_count == leaves_pen + 3 && r1.last_leave.pointer_kind == IM_POINTER_KIND_PEN &&
          r1.last_leave.pointer_id == 43u && r1.last_leave.x == 70 && r1.last_leave.y == 80 &&
          r1.last_leave.pointer_valid_mask == 0u && r1.last_leave.timestamp_ms == 7777u,
          "known pen with unavailable detail queries fell back to lParam coords and emitted IM_POINTER_LEAVE");
    fake.set_pen_kind_on_fail = false;
    im_win_set_pointer_ops(NULL);

    /* Portable input translator returns false for IM_POINTER_LEAVE (scoped to top-level im_window). */
    im_input_event translated = {0};
    im_event leave_ev = {.kind = IM_POINTER_LEAVE, .pointer_kind = IM_POINTER_KIND_MOUSE};
    CHECK(!im_win_event_to_input(&leave_ev, &translated),
          "im_win_event_to_input returns false for IM_POINTER_LEAVE");

    /* Drain-triggered capture transfer during WM_LBUTTONUP preserves new owner's capture and does not re-arm or emit leave. */
    SendMessageW(h1, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(40, 40));
    {
        pl_drain_ctx dcap = {.mode = 2, .capture_target = h2};
        int arms_dcap = spy.arm_calls;
        int leaves_dcap = r1.leave_count;
        im_win_test_set_drain_hook(pl_drain_hook_fn, &dcap);
        SendMessageW(h1, WM_LBUTTONUP, 0, MAKELPARAM(40, 40));
        im_win_test_set_drain_hook(NULL, NULL);
        CHECK(dcap.fired && w2.state->mouse_captured && r2.cancel_count == 0 &&
              spy.arm_calls == arms_dcap && r1.leave_count == leaves_dcap,
              "drain-triggered capture transfer preserved sibling capture with no stale re-arm or leave");
        SendMessageW(h2, WM_LBUTTONUP, 0, MAKELPARAM(10, 10));
    }

    /* Drain-triggered window closure during WM_MOUSEMOVE produces zero post-close events and zero re-arming. */
    {
        pl_rec r3 = {0};
        im_window w3 = {.title = L"PL3", .width = 140, .height = 100, .user = &r3, .paint = pl_paint, .event = pl_event};
        CHECK(im_window_open(&w3, false), "open PL3 for drain-close test");
        HWND h3 = w3.state->native;
        pl_drain_ctx dclose = {.mode = 3, .close_target = &w3};
        int arms_dclose = spy.arm_calls;
        im_win_test_set_drain_hook(pl_drain_hook_fn, &dclose);
        SendMessageW(h3, WM_MOUSEMOVE, 0, MAKELPARAM(20, 20));
        im_win_test_set_drain_hook(NULL, NULL);
        CHECK(dclose.fired && w3.state == NULL && r3.move_count == 0 && r3.leave_count == 0 &&
              spy.arm_calls == arms_dclose,
              "drain-triggered closure during WM_MOUSEMOVE produced zero post-close delivery or re-arming");
    }

    /* Re-entrant im_window_close inside IM_POINTER_UP and IM_POINTER_LEAVE. */
    SendMessageW(h1, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(40, 40));
    r1.close_on_up = true;
    SendMessageW(h1, WM_LBUTTONUP, 0, MAKELPARAM(-10, -10));
    CHECK(w1.state == NULL && im_window_open_count() == 1,
          "re-entrant im_window_close in IM_POINTER_UP tore down cleanly");

    SendMessageW(h2, WM_MOUSEMOVE, 0, MAKELPARAM(20, 20));
    r2.close_on_leave = true;
    SendMessageW(h2, WM_MOUSELEAVE, 0, 0);
    CHECK(w2.state == NULL && r2.leave_count == 1 && im_window_open_count() == 0,
          "re-entrant im_window_close in IM_POINTER_LEAVE tore down cleanly with zero follow-up events");

    im_win_test_set_track_mouse_event_hook(NULL, NULL);
    return 0;
}

typedef struct dpi_rec {
    int paint_count;
    int dpi_events;
    int last_dpi;
    bool close_on_dpi;
} dpi_rec;

static void dpi_paint(im_window *w, im_canvas *c) {
    dpi_rec *r = (dpi_rec *)w->user;
    if (r) r->paint_count++;
    if (c && c->pixels && c->width > 0 && c->height > 0) {
        c->pixels[0] = 0x00224466u;
    }
}

static void dpi_popup_supersede_dpi(im_popup_handle p, void *user) {
    (void)p;
    im_window *owner = (im_window *)user;
    if (owner && owner->state && owner->state->native) {
        RECT r192 = {160, 160, 160 + 800, 160 + 1000};
        SendMessageW(owner->state->native, WM_DPICHANGED, MAKEWPARAM(192, 192), (LPARAM)&r192);
    }
}

static bool dpi_event_cb(im_window *w, const im_event *ev) {
    dpi_rec *r = (dpi_rec *)w->user;
    if (r && ev && ev->kind == IM_DPI_CHANGED) {
        r->dpi_events++;
        r->last_dpi = ev->dpi;
        if (r->close_on_dpi) im_window_close(w);
    }
    return false;
}

static void dpi_popup_paint(im_popup_handle p, void *user, im_canvas *c) {
    (void)p;
    (void)user;
    if (c && c->pixels && c->width > 0 && c->height > 0) c->pixels[0] = 0x00112233u;
}

static void dpi_popup_close_owner(im_popup_handle p, void *user) {
    (void)p;
    im_window *owner = (im_window *)user;
    if (owner) im_window_close(owner);
}

static void dpi_popup_maximize_owner(im_popup_handle p, void *user) {
    (void)p;
    im_window *owner = (im_window *)user;
    if (owner) (void)im_window_set_state(owner, IM_WINDOW_MAXIMIZED);
}

typedef struct real_mon_list {
    HMONITOR mons[16];
    RECT works[16];
    int count;
    bool failed;
} real_mon_list;

static BOOL CALLBACK real_mon_enum_cb(HMONITOR mon, HDC hdc, LPRECT lprc, LPARAM data) {
    (void)hdc;
    (void)lprc;
    real_mon_list *ml = (real_mon_list *)data;
    if (!ml) return FALSE;
    if (ml->count >= 16) {
        ml->failed = true;
        return FALSE;
    }
    MONITORINFO mi = {.cbSize = sizeof(mi)};
    if (!GetMonitorInfoW(mon, &mi)) {
        ml->failed = true;
        return FALSE;
    }
    ml->mons[ml->count] = mon;
    ml->works[ml->count] = mi.rcWork;
    ml->count++;
    return TRUE;
}

static int test_dpi_logical_client_size(void) {
    /* 0. Opening fails cleanly when initial GetWindowRect, GetClientRect, or SetWindowPos fails. */
    for (int fmode = 0; fmode < 3; fmode++) {
        dpi_rec rf = {0};
        im_window wf = {.title = L"DpiOpenFail", .width = 427, .height = 541, .user = &rf, .paint = dpi_paint, .event = dpi_event_cb};
        im_win_test_set_dpi_fit_faults(fmode == 0 ? 1 : 0, fmode == 1 ? 1 : 0, fmode == 2 ? 1 : 0, 0);
        CHECK(!im_window_open(&wf, false) && wf.last_error == IM_WINDOW_ERR_CREATE_FAILED &&
              wf.state == NULL && im_window_open_count() == 0,
              "im_window_open tore down cleanly on initial fit failure");
    }
    im_win_test_set_dpi_fit_faults(0, 0, 0, 0);

    /* 1. Odd logical DIP size (427x441, odd on both axes and fits 1024x768 CI at 144 DPI) rounds to 641x662 (not truncated 640x661). */
    dpi_rec r = {0};
    im_window w = {.title = L"DpiSize", .width = 427, .height = 441, .user = &r, .paint = dpi_paint, .event = dpi_event_cb};
    im_win_test_set_dpi_override(144);
    CHECK(im_window_open(&w, false), "open DpiSize at 144 DPI");
    im_win_test_set_dpi_override(0);
    HWND h = w.state->native;
    InvalidateRect(h, NULL, FALSE);
    pl_pump(h);
    CHECK(r.paint_count > 0, "DpiSize painted cleanly with dpi_paint");
    RECT rc = {0};
    RECT outer = {0};
    CHECK(GetClientRect(h, &rc) && rc.right == 641 && rc.bottom == 662,
          "initial 144-DPI client size rounded 427x441 -> 641x662");

    /* 2. Move 144 -> 96 -> 144 DPI with a deliberately shrunk suggested outer rect (simulating Windows' 425x439 drift),
          pass-0 frame thickness shift (8 px), and top-left anchor verification. */
    RECT shrunk_96 = {120, 60, 120 + 425, 60 + 439};
    im_win_test_set_dpi_fit_faults(0, 0, 0, 8);
    SendMessageW(h, WM_DPICHANGED, MAKEWPARAM(96, 96), (LPARAM)&shrunk_96);
    CHECK(GetClientRect(h, &rc) && rc.right == 427 && rc.bottom == 441 &&
          GetWindowRect(h, &outer) && outer.left == shrunk_96.left && outer.top == shrunk_96.top &&
          r.dpi_events == 1 && r.last_dpi == 96,
          "144 -> 96 DPI preserved exact 427x441 client size, top-left anchor, and two-pass frame correction");

    RECT shrunk_144 = {140, 40, 140 + 640, 40 + 661};
    SendMessageW(h, WM_DPICHANGED, MAKEWPARAM(144, 144), (LPARAM)&shrunk_144);
    CHECK(GetClientRect(h, &rc) && rc.right == 641 && rc.bottom == 662 &&
          GetWindowRect(h, &outer) && outer.left == shrunk_144.left && outer.top == shrunk_144.top &&
          r.dpi_events == 2 && r.last_dpi == 144,
          "96 -> 144 DPI restored exact 641x662 client size and top-left anchor with zero drift");

    /* 2b. Maximized at 144 DPI -> move to 96 DPI -> restore must land at exact 427x441 (never overwritten by 641x662 restore pixels). */
    CHECK(im_window_set_state(&w, IM_WINDOW_MAXIMIZED), "maximize DpiSize at 144 DPI");
    SendMessageW(h, WM_DPICHANGED, MAKEWPARAM(96, 96), (LPARAM)&shrunk_96);
    CHECK(im_window_get_state(&w) == IM_WINDOW_MAXIMIZED, "maximized DpiSize stayed maximized across 144 -> 96 DPI");
    CHECK(im_window_set_state(&w, IM_WINDOW_NORMAL), "restore DpiSize at 96 DPI");
    CHECK(im_window_get_state(&w) == IM_WINDOW_NORMAL && GetClientRect(h, &rc) &&
          rc.right == 427 && rc.bottom == 441,
          "restored window after maximized 144 -> 96 DPI move landed at exact 427x441");

    /* 3. Physical user resizes at 144 DPI distinguish inverse px_to_dip rounding from truncation:
          503x417 px @ 144 DPI -> 335x278 DIP; 505x421 px @ 144 DPI -> 337x281 DIP (truncation would give 336x280). */
    SendMessageW(h, WM_DPICHANGED, MAKEWPARAM(144, 144), (LPARAM)&shrunk_144);
    CHECK(GetWindowRect(h, &outer) && GetClientRect(h, &rc), "rect before 144-DPI user resize");
    int fw = (outer.right - outer.left) - rc.right;
    int fh = (outer.bottom - outer.top) - rc.bottom;
    SetWindowPos(h, NULL, 0, 0, 503 + fw, 417 + fh, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    CHECK(GetClientRect(h, &rc) && rc.right == 503 && rc.bottom == 417, "144-DPI user resize landed at 503x417 px");
    SendMessageW(h, WM_DPICHANGED, MAKEWPARAM(96, 96), (LPARAM)&shrunk_96);
    CHECK(GetClientRect(h, &rc) && rc.right == 335 && rc.bottom == 278,
          "503x417 px @ 144 DPI rounded to 335x278 DIP at 96 DPI");
    SendMessageW(h, WM_DPICHANGED, MAKEWPARAM(144, 144), (LPARAM)&shrunk_144);
    SetWindowPos(h, NULL, 0, 0, 505 + fw, 421 + fh, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    CHECK(GetClientRect(h, &rc) && rc.right == 505 && rc.bottom == 421, "144-DPI user resize landed at 505x421 px");
    SendMessageW(h, WM_DPICHANGED, MAKEWPARAM(96, 96), (LPARAM)&shrunk_96);
    CHECK(GetClientRect(h, &rc) && rc.right == 337 && rc.bottom == 281,
          "505x421 px @ 144 DPI rounded half-up to 337x281 DIP at 96 DPI");

    /* 4. Compound state transitions: maximized -> minimized -> DPI1(144) -> maximized -> DPI2(96) -> restore -> user resize. */
    CHECK(im_window_set_state(&w, IM_WINDOW_MAXIMIZED), "compound: maximize");
    CHECK(im_window_set_state(&w, IM_WINDOW_MINIMIZED), "compound: minimize from maximized");
    SendMessageW(h, WM_DPICHANGED, MAKEWPARAM(144, 144), (LPARAM)&shrunk_144);
    CHECK(im_window_get_state(&w) == IM_WINDOW_MINIMIZED, "compound: stayed minimized on DPI1");
    CHECK(im_window_set_state(&w, IM_WINDOW_MAXIMIZED), "compound: return to maximized");
    SendMessageW(h, WM_DPICHANGED, MAKEWPARAM(96, 96), (LPARAM)&shrunk_96);
    CHECK(im_window_get_state(&w) == IM_WINDOW_MAXIMIZED, "compound: stayed maximized on DPI2");
    CHECK(im_window_set_state(&w, IM_WINDOW_NORMAL), "compound: restore to normal at 96 DPI");
    CHECK(im_window_get_state(&w) == IM_WINDOW_NORMAL && GetClientRect(h, &rc) &&
          rc.right == 337 && rc.bottom == 281 && !w.state->pending_dpi_fit_on_restore,
          "compound: restore consumed latest DPI once and landed at exact 337x281");
    SetWindowPos(h, NULL, 0, 0, 403 + fw, 417 + fh, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    CHECK(GetClientRect(h, &rc) && rc.right == 403 && rc.bottom == 417 &&
          w.state->logical_width == 403 && w.state->logical_height == 417,
          "compound: next genuine user resize replaced saved logical extent");

    /* 4a. Direct minimized -> WM_DPICHANGED(144) -> normal restore (distinct DPI from minimized state). */
    CHECK(im_window_set_state(&w, IM_WINDOW_MINIMIZED), "direct minimize at 96 DPI");
    SendMessageW(h, WM_DPICHANGED, MAKEWPARAM(144, 144), (LPARAM)&shrunk_144);
    CHECK(im_window_get_state(&w) == IM_WINDOW_MINIMIZED && w.state->pending_dpi_fit_on_restore,
          "direct minimize stayed minimized with pending fit on 96 -> 144 DPI");
    CHECK(im_window_set_state(&w, IM_WINDOW_NORMAL), "direct restore from minimized at 144 DPI");
    CHECK(im_window_get_state(&w) == IM_WINDOW_NORMAL && GetClientRect(h, &rc) &&
          rc.right == 605 && rc.bottom == 626 &&
          w.state->logical_width == 403 && w.state->logical_height == 417 && !w.state->pending_dpi_fit_on_restore,
          "direct minimized->normal at 144 DPI landed at exact 605x626, kept 403x417 logical, and cleared pending flag");

    /* 4b. Destination-DPI minimum size (single constrained axis + WM_GETMINMAXINFO + restore below minimum + normal-window setter at 144 DPI). */
    CHECK(im_window_set_state(&w, IM_WINDOW_MAXIMIZED), "maximize before min-size DPI move");
    CHECK(im_window_set_min_size(&w, 450, 0), "set single-axis min_width=450 DIP while maximized");
    SendMessageW(h, WM_DPICHANGED, MAKEWPARAM(144, 144), (LPARAM)&shrunk_144);
    MINMAXINFO mmi = {0};
    SendMessageW(h, WM_GETMINMAXINFO, 0, (LPARAM)&mmi);
    CHECK(GetWindowRect(h, &outer) && GetClientRect(h, &rc), "rect for mmi check");
    int cur_fw = (outer.right - outer.left) - rc.right;
    CHECK(mmi.ptMinTrackSize.x == 675 + cur_fw && mmi.ptMinTrackSize.y == 0,
          "WM_GETMINMAXINFO observed destination 144 DPI with single constrained axis and frame overhead");
    CHECK(im_window_set_state(&w, IM_WINDOW_NORMAL), "restore below min_width at 144 DPI");
    CHECK(GetClientRect(h, &rc) && rc.right == 675 && rc.bottom == 626,
          "restore at 144 DPI enforced min_width=675 while preserving unconstrained height=626");
    CHECK(im_window_set_min_size(&w, 460, 0), "raise min_width to 460 DIP on normal window at 144 DPI");
    CHECK(GetClientRect(h, &rc) && rc.right == 690 && rc.bottom == 626,
          "im_window_set_min_size observed destination 144 DPI immediately on normal window (460 -> 690)");
    CHECK(im_window_set_min_size(&w, 0, 0), "clear min size");
    /* Restore logical size back to 403x417 at 96 DPI for 4c. */
    SendMessageW(h, WM_DPICHANGED, MAKEWPARAM(96, 96), (LPARAM)&shrunk_96);
    SetWindowPos(h, NULL, 0, 0, 403 + fw, 417 + fh, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    CHECK(w.state->logical_width == 403 && w.state->logical_height == 417, "reset logical size to 403x417");

    /* 4c. Failed GetWindowRect / GetClientRect / SetWindowPos preserve logical size, unwind depth guard, retain pending retry, and recover. */
    int events_before_fail = r.dpi_events;
    im_win_test_set_dpi_fit_faults(1, 0, 0, 0);
    SendMessageW(h, WM_DPICHANGED, MAKEWPARAM(96, 96), (LPARAM)&shrunk_96);
    CHECK(w.state->dpi_change_depth == 0 && w.state->logical_width == 403 && w.state->logical_height == 417 &&
          w.state->pending_dpi_fit_on_restore && r.dpi_events == events_before_fail + 1,
          "GetWindowRect failure unwound depth guard, preserved logical size, kept pending retry, and delivered IM_DPI_CHANGED");
    im_win_test_set_dpi_fit_faults(0, 1, 0, 0);
    SendMessageW(h, WM_DPICHANGED, MAKEWPARAM(96, 96), (LPARAM)&shrunk_96);
    CHECK(w.state->dpi_change_depth == 0 && w.state->logical_width == 403 && w.state->logical_height == 417 &&
          w.state->pending_dpi_fit_on_restore,
          "GetClientRect failure unwound depth guard, preserved logical size, and kept pending retry");
    im_win_test_set_dpi_fit_faults(0, 0, 1, 0);
    SendMessageW(h, WM_DPICHANGED, MAKEWPARAM(96, 96), (LPARAM)&shrunk_96);
    CHECK(w.state->dpi_change_depth == 0 && w.state->logical_width == 403 && w.state->logical_height == 417 &&
          w.state->pending_dpi_fit_on_restore,
          "SetWindowPos failure unwound depth guard, preserved logical size, and kept pending retry");
    /* Recovery on next clean WM_DPICHANGED lands at exact 403x417, clears pending_dpi_fit_on_restore, and next user resize sticks. */
    SendMessageW(h, WM_DPICHANGED, MAKEWPARAM(96, 96), (LPARAM)&shrunk_96);
    CHECK(GetClientRect(h, &rc) && rc.right == 403 && rc.bottom == 417 &&
          w.state->dpi_change_depth == 0 && !w.state->pending_dpi_fit_on_restore,
          "recovery after injected fit failures landed at exact 403x417 and cleared pending retry flag");
    SetWindowPos(h, NULL, 0, 0, 460 + fw, 480 + fh, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    CHECK(GetClientRect(h, &rc) && rc.right == 460 && rc.bottom == 480 &&
          w.state->logical_width == 460 && w.state->logical_height == 480,
          "genuine user resize after recovery was not reversed by stale pending flag");

    /* 5. Re-entrant close inside IM_DPI_CHANGED tears down cleanly. */
    r.close_on_dpi = true;
    SendMessageW(h, WM_DPICHANGED, MAKEWPARAM(96, 96), (LPARAM)&shrunk_96);
    CHECK(w.state == NULL && im_window_open_count() == 0, "re-entrant close inside IM_DPI_CHANGED tore down cleanly");

    /* 6. Re-entrant close via owned pop-up on_dismiss during WM_DPICHANGED resize tears down cleanly. */
    dpi_rec r2 = {0};
    im_window w2 = {.title = L"DpiPopupClose", .width = 427, .height = 441, .user = &r2, .paint = dpi_paint, .event = dpi_event_cb};
    CHECK(im_window_open(&w2, false), "open DpiPopupClose");
    im_popup_config pop_cfg = {
        .anchor = {10, 10, 40, 30}, .width_dip = 120, .height_dip = 80,
        .placement = IM_POPUP_EDGE_BELOW, .anchor_is_client_dip = true,
        .user = &w2, .paint = dpi_popup_paint, .on_dismiss = dpi_popup_close_owner
    };
    CHECK(im_popup_open(&w2, &pop_cfg) != 0, "open owned popup on DpiPopupClose");
    HWND h2 = w2.state->native;
    SendMessageW(h2, WM_DPICHANGED, MAKEWPARAM(144, 144), (LPARAM)&shrunk_144);
    CHECK(w2.state == NULL && im_window_open_count() == 0, "re-entrant close via popup on_dismiss during WM_DPICHANGED tore down cleanly");

    /* 6b. Re-entrant maximize via owned pop-up on_dismiss during pass 0 stops pass 1 and preserves logical size on restore. */
    dpi_rec r3 = {0};
    im_window w3 = {.title = L"DpiPopupMax", .width = 427, .height = 441, .user = &r3, .paint = dpi_paint, .event = dpi_event_cb};
    CHECK(im_window_open(&w3, false), "open DpiPopupMax");
    im_popup_config max_cfg = {
        .anchor = {10, 10, 40, 30}, .width_dip = 120, .height_dip = 80,
        .placement = IM_POPUP_EDGE_BELOW, .anchor_is_client_dip = true,
        .user = &w3, .paint = dpi_popup_paint, .on_dismiss = dpi_popup_maximize_owner
    };
    CHECK(im_popup_open(&w3, &max_cfg) != 0, "open owned popup on DpiPopupMax");
    HWND h3 = w3.state->native;
    SendMessageW(h3, WM_DPICHANGED, MAKEWPARAM(144, 144), (LPARAM)&shrunk_144);
    CHECK(im_window_get_state(&w3) == IM_WINDOW_MAXIMIZED && w3.state->pending_dpi_fit_on_restore,
          "popup on_dismiss maximizing owner stopped pass 1 and preserved maximized state with pending restore fit");
    CHECK(im_window_set_state(&w3, IM_WINDOW_NORMAL), "restore DpiPopupMax at 144 DPI");
    CHECK(GetClientRect(h3, &rc) && rc.right == 641 && rc.bottom == 662,
          "restored DpiPopupMax landed at exact preserved 641x662");
    CHECK(im_window_close(&w3) && im_window_open_count() == 0, "close DpiPopupMax");

    /* 6c. Re-entrant superseding WM_DPICHANGED(192) during WM_DPICHANGED(144) suppresses obsolete 144 notification. */
    dpi_rec r4 = {0};
    im_window w4 = {.title = L"DpiSupersede", .width = 300, .height = 200, .user = &r4, .paint = dpi_paint, .event = dpi_event_cb};
    CHECK(im_window_open(&w4, false), "open DpiSupersede");
    im_popup_config sup_cfg = {
        .anchor = {10, 10, 40, 30}, .width_dip = 120, .height_dip = 80,
        .placement = IM_POPUP_EDGE_BELOW, .anchor_is_client_dip = true,
        .user = &w4, .paint = dpi_popup_paint, .on_dismiss = dpi_popup_supersede_dpi
    };
    CHECK(im_popup_open(&w4, &sup_cfg) != 0, "open owned popup on DpiSupersede");
    HWND h4 = w4.state->native;
    SendMessageW(h4, WM_DPICHANGED, MAKEWPARAM(144, 144), (LPARAM)&shrunk_144);
    CHECK(r4.dpi_events == 1 && r4.last_dpi == 192 && w4.state->current_dpi == 192 &&
          GetClientRect(h4, &rc) && rc.right == 600 && rc.bottom == 400,
          "superseded outer WM_DPICHANGED(144) did not publish obsolete DPI over nested WM_DPICHANGED(192)");
    CHECK(im_window_close(&w4) && im_window_open_count() == 0, "close DpiSupersede");
    im_win_test_set_dpi_fit_faults(0, 0, 0, 0);

    /* 7. Real multi-monitor cross-DPI move (exercised on mixed-DPI hosts, skipped only when enumeration proves single-DPI). */
    {
        real_mon_list ml = {0};
        CHECK(EnumDisplayMonitors(NULL, NULL, real_mon_enum_cb, (LPARAM)&ml) && !ml.failed && ml.count >= 1,
              "EnumDisplayMonitors succeeded completely for real multi-monitor DPI check");
        int mon_dpis[16] = {0};
        int idx_a = -1, idx_b = -1;
        if (ml.count >= 2) {
            im_window wprobe = {.title = L"DpiProbe", .width = 160, .height = 120, .paint = dpi_paint};
            CHECK(im_window_open(&wprobe, true), "open DpiProbe for monitor DPI discovery");
            HWND hp = wprobe.state->native;
            for (int i = 0; i < ml.count; i++) {
                CHECK(SetWindowPos(hp, NULL, ml.works[i].left + 24, ml.works[i].top + 24, 0, 0,
                                   SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE),
                      "DpiProbe SetWindowPos onto monitor");
                pl_pump(hp);
                CHECK(MonitorFromWindow(hp, MONITOR_DEFAULTTONEAREST) == ml.mons[i],
                      "DpiProbe confirmed on target monitor");
                mon_dpis[i] = (int)GetDpiForWindow(hp);
                CHECK(mon_dpis[i] > 0, "DpiProbe returned nonzero monitor DPI");
            }
            CHECK(im_window_close(&wprobe), "close DpiProbe");
            for (int i = 0; i < ml.count && idx_b < 0; i++) {
                for (int j = i + 1; j < ml.count; j++) {
                    if (mon_dpis[i] > 0 && mon_dpis[j] > 0 && mon_dpis[i] != mon_dpis[j]) {
                        idx_a = i;
                        idx_b = j;
                        break;
                    }
                }
            }
        }
        if (idx_a >= 0 && idx_b >= 0) {
            const int log_w = 320, log_h = 240;
            const int dpi_a = mon_dpis[idx_a], dpi_b = mon_dpis[idx_b];
            const int want_wa = (log_w * dpi_a + 48) / 96;
            const int want_ha = (log_h * dpi_a + 48) / 96;
            const int want_wb = (log_w * dpi_b + 48) / 96;
            const int want_hb = (log_h * dpi_b + 48) / 96;
            dpi_rec rreal = {0};
            im_window wreal = {.title = L"RealDpiMove", .width = log_w, .height = log_h, .user = &rreal,
                               .paint = dpi_paint, .event = dpi_event_cb};
            CHECK(im_window_open(&wreal, true), "open RealDpiMove");
            HWND hr = wreal.state->native;
            /* Position on monitor A and settle. */
            SetWindowPos(hr, NULL, ml.works[idx_a].left + 40, ml.works[idx_a].top + 40, 0, 0,
                         SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            pl_pump(hr);
            CHECK(MonitorFromWindow(hr, MONITOR_DEFAULTTONEAREST) == ml.mons[idx_a] &&
                  (int)GetDpiForWindow(hr) == dpi_a &&
                  GetClientRect(hr, &rc) && rc.right == want_wa && rc.bottom == want_ha,
                  "RealDpiMove settled on monitor A with exact rounded client dimensions");

            /* Move A -> B. */
            int ev_before = rreal.dpi_events;
            SetWindowPos(hr, NULL, ml.works[idx_b].left + 40, ml.works[idx_b].top + 40, 0, 0,
                         SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            pl_pump(hr);
            CHECK(MonitorFromWindow(hr, MONITOR_DEFAULTTONEAREST) == ml.mons[idx_b] &&
                  (int)GetDpiForWindow(hr) == dpi_b &&
                  rreal.dpi_events > ev_before &&
                  GetClientRect(hr, &rc) && rc.right == want_wb && rc.bottom == want_hb,
                  "RealDpiMove A->B landed on monitor B with WM_DPICHANGED and exact rounded client size");

            /* Move B -> A and verify zero logical-size drift on return. */
            ev_before = rreal.dpi_events;
            SetWindowPos(hr, NULL, ml.works[idx_a].left + 40, ml.works[idx_a].top + 40, 0, 0,
                         SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            pl_pump(hr);
            CHECK(MonitorFromWindow(hr, MONITOR_DEFAULTTONEAREST) == ml.mons[idx_a] &&
                  (int)GetDpiForWindow(hr) == dpi_a &&
                  rreal.dpi_events > ev_before &&
                  GetClientRect(hr, &rc) && rc.right == want_wa && rc.bottom == want_ha &&
                  wreal.state->logical_width == log_w && wreal.state->logical_height == log_h,
                  "RealDpiMove B->A returned with zero logical-size drift");
            CHECK(im_window_close(&wreal) && im_window_open_count() == 0, "close RealDpiMove");
            write_str("real-dpi-move: ran\n");
        } else {
            write_str("real-dpi-move: skipped (single-dpi host)\n");
        }
    }
    return 0;
}

typedef struct resize_rec {
    int paint_count;
    int last_w;
    int last_h;
    bool last_full_redraw;
} resize_rec;

static void resize_paint(im_window *w, im_canvas *c) {
    resize_rec *r = (resize_rec *)w->user;
    if (r && c) {
        r->paint_count++;
        r->last_w = c->width;
        r->last_h = c->height;
        r->last_full_redraw = c->full_redraw;
    }
    if (c && c->pixels && c->width > 0 && c->height > 0) {
        c->pixels[0] = 0x00335577u;
    }
}

static void resize_popup_nested_resize(im_popup_handle p, void *user) {
    (void)p;
    im_window *owner = (im_window *)user;
    if (owner) (void)im_window_set_client_size(owner, 360, 382);
}

static void resize_popup_failed_nested_resize(im_popup_handle p, void *user) {
    (void)p;
    im_window *owner = (im_window *)user;
    if (owner) (void)im_window_set_client_size(owner, 1, 1);
}

static int test_live_client_resize(void) {
    /* 1. NULL and unopened window refusals. */
    CHECK(!im_window_set_client_size(NULL, 320, 481), "NULL window refused");
    resize_rec r = {0};
    im_window w = {.title = L"LiveResize", .width = 320, .height = 481, .user = &r, .paint = resize_paint};
    CHECK(!im_window_set_client_size(&w, 474, 528) && im_window_last_error(&w) == IM_WINDOW_ERR_NOT_OPEN,
          "unopened window refused with IM_WINDOW_ERR_NOT_OPEN");

    /* 2. Calculator page switches at 96 DPI: Standard 320x481 -> Scientific 474x528 -> Standard 320x481 -> Date 360x352 -> 360x382. */
    im_win_test_set_dpi_override(96);
    CHECK(im_window_open(&w, false), "open LiveResize at 96 DPI");
    im_win_test_set_dpi_override(0);
    HWND h = w.state->native;
    RECT rc = {0}, outer0 = {0}, outer1 = {0};
    CHECK(GetClientRect(h, &rc) && rc.right == 320 && rc.bottom == 481, "initial 320x481 at 96 DPI");
    CHECK(GetWindowRect(h, &outer0), "initial outer rect");
    pl_pump(h);

    CHECK(im_window_set_client_size(&w, 474, 528) && im_window_last_error(&w) == IM_WINDOW_OK,
          "Standard 320x481 -> Scientific 474x528");
    pl_pump(h);
    CHECK(GetClientRect(h, &rc) && rc.right == 474 && rc.bottom == 528 &&
          GetWindowRect(h, &outer1) && outer1.left == outer0.left && outer1.top == outer0.top &&
          r.last_w == 474 && r.last_h == 528 && r.last_full_redraw,
          "Scientific 474x528 client rect, top-left anchor, and full redraw paint");

    CHECK(im_window_set_client_size(&w, 320, 481) && GetClientRect(h, &rc) && rc.right == 320 && rc.bottom == 481,
          "Scientific -> Standard 320x481");
    CHECK(im_window_set_client_size(&w, 360, 352) && GetClientRect(h, &rc) && rc.right == 360 && rc.bottom == 352,
          "Standard -> Date 360x352");
    CHECK(im_window_set_client_size(&w, 360, 382) && GetClientRect(h, &rc) && rc.right == 360 && rc.bottom == 382,
          "Date 360x352 -> 360x382");

    /* 3. Isolated same-size call after draining paints must still trigger a fresh full-client paint. */
    pl_pump(h);
    int paints_before_same = r.paint_count;
    r.last_full_redraw = false;
    CHECK(im_window_set_client_size(&w, 360, 382) && im_window_last_error(&w) == IM_WINDOW_OK,
          "same-size 360x382 call succeeded");
    pl_pump(h);
    CHECK(r.paint_count > paints_before_same && r.last_full_redraw && r.last_w == 360 && r.last_h == 382,
          "same-size call triggered fresh full-client repaint");

    /* 4. DPI-aware resizing at 144 DPI (with top-left position, full-client paint, and public width/height assertions) and 192 DPI
          using heights that stay within a 1024x768 CI virtual display's SM_CYMAXTRACK (~740 px client). */
    RECT sug_144 = {120, 40, 120 + 500, 40 + 500};
    SendMessageW(h, WM_DPICHANGED, MAKEWPARAM(144, 144), (LPARAM)&sug_144);
    CHECK(im_window_set_client_size(&w, 320, 441) && GetClientRect(h, &rc) && rc.right == 480 && rc.bottom == 662 &&
          w.width == 320 && w.height == 441,
          "144 DPI 320x441 -> 480x662");
    pl_pump(h);
    RECT outer0_144 = {0}, outer1_144 = {0};
    CHECK(GetWindowRect(h, &outer0_144), "144 DPI outer rect before Scientific");
    int paints_144 = r.paint_count;
    r.last_full_redraw = false;
    CHECK(im_window_set_client_size(&w, 474, 428) && GetClientRect(h, &rc) && rc.right == 711 && rc.bottom == 642 &&
          w.width == 474 && w.height == 428,
          "144 DPI 474x428 -> 711x642");
    pl_pump(h);
    CHECK(GetWindowRect(h, &outer1_144) && outer1_144.left == outer0_144.left && outer1_144.top == outer0_144.top &&
          r.paint_count > paints_144 && r.last_full_redraw && r.last_w == 711 && r.last_h == 642,
          "144 DPI Scientific preserved top-left position and delivered full-client paint");
    CHECK(im_window_set_client_size(&w, 320, 441) && GetClientRect(h, &rc) && rc.right == 480 && rc.bottom == 662 &&
          w.width == 320 && w.height == 441,
          "144 DPI return 320x441 -> 480x662");
    CHECK(im_window_set_client_size(&w, 360, 352) && GetClientRect(h, &rc) && rc.right == 540 && rc.bottom == 528,
          "144 DPI Date 360x352 -> 540x528");
    CHECK(im_window_set_client_size(&w, 360, 382) && GetClientRect(h, &rc) && rc.right == 540 && rc.bottom == 573,
          "144 DPI Date 360x382 -> 540x573");

    RECT sug_192 = {120, 40, 120 + 600, 40 + 600};
    SendMessageW(h, WM_DPICHANGED, MAKEWPARAM(192, 192), (LPARAM)&sug_192);
    CHECK(im_window_set_client_size(&w, 320, 301) && GetClientRect(h, &rc) && rc.right == 640 && rc.bottom == 602,
          "192 DPI 320x301 -> 640x602");
    RECT sug_96 = {120, 40, 120 + 300, 40 + 400};
    SendMessageW(h, WM_DPICHANGED, MAKEWPARAM(96, 96), (LPARAM)&sug_96);
    CHECK(GetClientRect(h, &rc) && rc.right == 320 && rc.bottom == 301,
          "post-resize WM_DPICHANGED 192 -> 96 preserved logical 320x301");
    CHECK(im_window_set_client_size(&w, 320, 481) && GetClientRect(h, &rc) && rc.right == 320 && rc.bottom == 481,
          "return to 320x481 at 96 DPI");

    /* 5. Refusals leave client rect, logical size, and invalidation count completely unchanged. */
    int inv_ref = w.state->full_invalidate_count;
    CHECK(!im_window_set_client_size(&w, 0, 481) && im_window_last_error(&w) == IM_WINDOW_ERR_INVALID_SIZE, "zero width refused");
    CHECK(!im_window_set_client_size(&w, 320, -5) && im_window_last_error(&w) == IM_WINDOW_ERR_INVALID_SIZE, "negative height refused");
    CHECK(!im_window_set_client_size(&w, 32768, 481) && im_window_last_error(&w) == IM_WINDOW_ERR_INVALID_SIZE, ">32767 width refused");
    CHECK(GetClientRect(h, &rc) && rc.right == 320 && rc.bottom == 481 &&
          w.state->logical_width == 320 && w.state->logical_height == 481 && w.state->full_invalidate_count == inv_ref,
          "invalid dimension refusals left window unchanged");

    /* Native tracking constraint refusal (1x1 DIP is below Windows minimum track width). */
    CHECK(!im_window_set_client_size(&w, 1, 1) && im_window_last_error(&w) == IM_WINDOW_ERR_INVALID_SIZE &&
          GetClientRect(h, &rc) && rc.right == 320 && rc.bottom == 481 &&
          w.state->logical_width == 320 && w.state->logical_height == 481,
          "native constraint refusal (1x1) rolled back and left window unchanged");

    /* Min-size refusal must reject before touching native sizing or invalidation. */
    CHECK(im_window_set_min_size(&w, 320, 400), "set min size 320x400");
    int inv_before_min = w.state->full_invalidate_count;
    CHECK(!im_window_set_client_size(&w, 300, 481) && im_window_last_error(&w) == IM_WINDOW_ERR_INVALID_SIZE &&
          !im_window_set_client_size(&w, 320, 350) && im_window_last_error(&w) == IM_WINDOW_ERR_INVALID_SIZE &&
          GetClientRect(h, &rc) && rc.right == 320 && rc.bottom == 481 &&
          w.state->logical_width == 320 && w.state->logical_height == 481 &&
          w.state->full_invalidate_count == inv_before_min,
          "below min_width/min_height refused before native sizing or invalidation");
    CHECK(im_window_set_min_size(&w, 0, 0), "clear min size");

    /* Maximized and minimized refusals must reject before fitting or setting pending_dpi_fit_on_restore. */
    CHECK(im_window_set_state(&w, IM_WINDOW_MAXIMIZED), "maximize LiveResize");
    CHECK(!im_window_set_client_size(&w, 474, 528) && im_window_last_error(&w) == IM_WINDOW_ERR_INVALID_SIZE &&
          im_window_get_state(&w) == IM_WINDOW_MAXIMIZED && !w.state->pending_dpi_fit_on_restore &&
          w.state->logical_width == 320 && w.state->logical_height == 481,
          "maximized window refused without mutation");
    CHECK(im_window_set_state(&w, IM_WINDOW_MINIMIZED), "minimize LiveResize");
    CHECK(!im_window_set_client_size(&w, 474, 528) && im_window_last_error(&w) == IM_WINDOW_ERR_INVALID_SIZE &&
          im_window_get_state(&w) == IM_WINDOW_MINIMIZED && !w.state->pending_dpi_fit_on_restore &&
          w.state->logical_width == 320 && w.state->logical_height == 481,
          "minimized window refused without mutation");
    CHECK(im_window_set_state(&w, IM_WINDOW_NORMAL) && GetClientRect(h, &rc) && rc.right == 320 && rc.bottom == 481,
          "restore LiveResize back to 320x481");

    /* 6. Pass-1 native failure, final GetClientRect failure, and rollback failure all report IM_WINDOW_ERR_DRAW_FAILED cleanly. */
    im_win_test_set_dpi_fit_faults(0, -1, 0, 8);
    CHECK(!im_window_set_client_size(&w, 474, 528) && im_window_last_error(&w) == IM_WINDOW_ERR_DRAW_FAILED &&
          GetClientRect(h, &rc) && rc.right == 320 && rc.bottom == 481 &&
          w.width == 320 && w.height == 481 &&
          w.state->logical_width == 320 && w.state->logical_height == 481 && w.state->dpi_change_depth == 0,
          "pass-1 GetClientRect failure rolled back native, logical, and public dimensions");
    im_win_test_set_dpi_fit_faults(0, 0, -1, 8);
    CHECK(!im_window_set_client_size(&w, 474, 528) && im_window_last_error(&w) == IM_WINDOW_ERR_DRAW_FAILED &&
          GetClientRect(h, &rc) && rc.right == 320 && rc.bottom == 481 &&
          w.width == 320 && w.height == 481 &&
          w.state->logical_width == 320 && w.state->logical_height == 481 && w.state->dpi_change_depth == 0,
          "pass-1 SetWindowPos failure rolled back native, logical, and public dimensions");
    im_win_test_set_dpi_fit_faults(0, -2, 0, 0);
    CHECK(!im_window_set_client_size(&w, 474, 528) && im_window_last_error(&w) == IM_WINDOW_ERR_DRAW_FAILED &&
          GetClientRect(h, &rc) && rc.right == 320 && rc.bottom == 481 &&
          w.width == 320 && w.height == 481 &&
          w.state->logical_width == 320 && w.state->logical_height == 481,
          "final GetClientRect failure rolled back and reported IM_WINDOW_ERR_DRAW_FAILED");
    /* Rollback SetWindowPos failure on constrained 1x1 request reports IM_WINDOW_ERR_DRAW_FAILED (not IM_WINDOW_ERR_INVALID_SIZE). */
    im_win_test_set_dpi_fit_faults(0, 0, -2, 0);
    CHECK(!im_window_set_client_size(&w, 1, 1) && im_window_last_error(&w) == IM_WINDOW_ERR_DRAW_FAILED &&
          w.width == 320 && w.height == 481 && w.state->pending_dpi_fit_on_restore,
          "rollback SetWindowPos failure reported IM_WINDOW_ERR_DRAW_FAILED and set pending retry");
    im_win_test_set_dpi_fit_faults(0, 0, 0, 0);
    CHECK(im_window_set_client_size(&w, 320, 481) && GetClientRect(h, &rc) && rc.right == 320 && rc.bottom == 481 &&
          !w.state->pending_dpi_fit_on_restore,
          "recovered cleanly to 320x481 after rollback failure");

    /* 7. Redraw failure (InvalidateRect) rolls back on both dimension-changing and same-size calls. */
    im_win_test_fail_next_invalidate(1);
    CHECK(!im_window_set_client_size(&w, 474, 528) && im_window_last_error(&w) == IM_WINDOW_ERR_DRAW_FAILED &&
          GetClientRect(h, &rc) && rc.right == 320 && rc.bottom == 481 &&
          w.state->logical_width == 320 && w.state->logical_height == 481,
          "InvalidateRect failure during resize rolled back geometry and reported IM_WINDOW_ERR_DRAW_FAILED");
    im_win_test_fail_next_invalidate(1);
    CHECK(!im_window_set_client_size(&w, 320, 481) && im_window_last_error(&w) == IM_WINDOW_ERR_DRAW_FAILED &&
          GetClientRect(h, &rc) && rc.right == 320 && rc.bottom == 481,
          "InvalidateRect failure during same-size call reported IM_WINDOW_ERR_DRAW_FAILED");
    im_win_test_fail_next_invalidate(0);

    /* 8a. Failed nested resize (1x1) during outer resize (474x528) rolls outer resize back to 320x481. */
    im_popup_config fail_nest_cfg = {
        .anchor = {10, 10, 40, 30}, .width_dip = 100, .height_dip = 60,
        .placement = IM_POPUP_EDGE_BELOW, .anchor_is_client_dip = true,
        .user = &w, .paint = dpi_popup_paint, .on_dismiss = resize_popup_failed_nested_resize
    };
    CHECK(im_popup_open(&w, &fail_nest_cfg) != 0, "open popup for failed nested resize");
    CHECK(!im_window_set_client_size(&w, 474, 528) &&
          GetClientRect(h, &rc) && rc.right == 320 && rc.bottom == 481 &&
          w.width == 320 && w.height == 481 &&
          w.state->logical_width == 320 && w.state->logical_height == 481,
          "failed nested resize (1x1) rolled outer resize back cleanly to 320x481");

    /* 8. Re-entrant superseding nested resize, superseding DPI, maximize, and close via popup on_dismiss. */
    im_popup_config nest_cfg = {
        .anchor = {10, 10, 40, 30}, .width_dip = 100, .height_dip = 60,
        .placement = IM_POPUP_EDGE_BELOW, .anchor_is_client_dip = true,
        .user = &w, .paint = dpi_popup_paint, .on_dismiss = resize_popup_nested_resize
    };
    CHECK(im_popup_open(&w, &nest_cfg) != 0, "open popup for nested resize");
    CHECK(!im_window_set_client_size(&w, 474, 528) &&
          GetClientRect(h, &rc) && rc.right == 360 && rc.bottom == 382 &&
          w.state->logical_width == 360 && w.state->logical_height == 382,
          "superseding nested resize (360x382) preserved over outer resize (474x528)");

    CHECK(im_window_set_client_size(&w, 300, 280), "shrink to 300x280 so 192 DPI (600x560) fits 1024x768 CI");
    im_popup_config sup_dpi_cfg = {
        .anchor = {10, 10, 40, 30}, .width_dip = 100, .height_dip = 60,
        .placement = IM_POPUP_EDGE_BELOW, .anchor_is_client_dip = true,
        .user = &w, .paint = dpi_popup_paint, .on_dismiss = dpi_popup_supersede_dpi
    };
    CHECK(im_popup_open(&w, &sup_dpi_cfg) != 0, "open popup for superseding DPI");
    CHECK(!im_window_set_client_size(&w, 474, 528) &&
          w.state->current_dpi == 192 && w.state->logical_width == 300 && w.state->logical_height == 280 &&
          GetClientRect(h, &rc) && rc.right == 600 && rc.bottom == 560,
          "superseding WM_DPICHANGED(192) preserved over outer resize");
    SendMessageW(h, WM_DPICHANGED, MAKEWPARAM(96, 96), (LPARAM)&sug_96);

    im_popup_config max_cfg = {
        .anchor = {10, 10, 40, 30}, .width_dip = 100, .height_dip = 60,
        .placement = IM_POPUP_EDGE_BELOW, .anchor_is_client_dip = true,
        .user = &w, .paint = dpi_popup_paint, .on_dismiss = dpi_popup_maximize_owner
    };
    CHECK(im_popup_open(&w, &max_cfg) != 0, "open popup for re-entrant maximize");
    CHECK(!im_window_set_client_size(&w, 474, 528) &&
          im_window_get_state(&w) == IM_WINDOW_MAXIMIZED &&
          w.state->logical_width == 300 && w.state->logical_height == 280,
          "re-entrant maximize preserved maximized state and prior logical size");
    CHECK(im_window_set_state(&w, IM_WINDOW_NORMAL) && GetClientRect(h, &rc) && rc.right == 300 && rc.bottom == 280,
          "restore after re-entrant maximize landed at 300x280");

    im_popup_config close_cfg = {
        .anchor = {10, 10, 40, 30}, .width_dip = 100, .height_dip = 60,
        .placement = IM_POPUP_EDGE_BELOW, .anchor_is_client_dip = true,
        .user = &w, .paint = dpi_popup_paint, .on_dismiss = dpi_popup_close_owner
    };
    CHECK(im_popup_open(&w, &close_cfg) != 0, "open popup for re-entrant close");
    CHECK(!im_window_set_client_size(&w, 474, 528) && im_window_last_error(&w) == IM_WINDOW_ERR_NOT_OPEN &&
          w.state == NULL && im_window_open_count() == 0,
          "re-entrant close during resize tore down cleanly with IM_WINDOW_ERR_NOT_OPEN");

    /* Closed window refusal. */
    CHECK(!im_window_set_client_size(&w, 320, 481) && im_window_last_error(&w) == IM_WINDOW_ERR_NOT_OPEN,
          "closed window refused with IM_WINDOW_ERR_NOT_OPEN");
    return 0;
}

typedef struct close_rec {
    int paint_count;
    int on_close_calls;
    int popup_dismiss_calls;
    bool allow_close;
    bool send_nested_wm_close;
    bool call_explicit_close;
    bool handle_alt_f4;
    bool send_wm_close_on_dismiss;
} close_rec;

static void close_paint(im_window *w, im_canvas *c) {
    close_rec *r = (close_rec *)w->user;
    if (r) r->paint_count++;
    if (c && c->pixels && c->width > 0 && c->height > 0) c->pixels[0] = 0x00446688u;
}

static bool close_event(im_window *w, const im_event *ev) {
    close_rec *r = (close_rec *)w->user;
    if (r && ev && ev->kind == IM_KEY_DOWN && ev->key == VK_F4) {
        return r->handle_alt_f4;
    }
    return false;
}

static bool close_cb(im_window *w) {
    close_rec *r = (close_rec *)w->user;
    if (!r) return true;
    r->on_close_calls++;
    if (r->send_nested_wm_close && w->state && w->state->native) {
        r->send_nested_wm_close = false;
        SendMessageW(w->state->native, WM_CLOSE, 0, 0);
    }
    if (r->call_explicit_close) {
        im_window_close(w);
    }
    return r->allow_close;
}

static void close_popup_dismiss(im_popup_handle p, void *user) {
    (void)p;
    im_window *owner = (im_window *)user;
    close_rec *r = owner ? (close_rec *)owner->user : NULL;
    if (r) {
        r->popup_dismiss_calls++;
        if (r->send_wm_close_on_dismiss && owner->state && owner->state->native) {
            r->send_wm_close_on_dismiss = false;
            SendMessageW(owner->state->native, WM_CLOSE, 0, 0);
        }
    }
}

static int test_on_close_callback(void) {
    /* 1. Same-window veto (WM_CLOSE, WM_SYSCOMMAND(SC_CLOSE), Alt+F4 handled & unhandled) -> retry -> allow. */
    close_rec r = {0};
    r.allow_close = false;
    r.send_nested_wm_close = true;
    im_window w = {
        .title = L"CloseVeto", .width = 320, .height = 240, .user = &r,
        .paint = close_paint, .event = close_event, .on_close = close_cb
    };
    CHECK(im_window_open(&w, true), "open CloseVeto");
    HWND h = w.state->native;
    im_popup_config pcfg = {
        .anchor = {10, 10, 40, 30}, .width_dip = 100, .height_dip = 60,
        .placement = IM_POPUP_EDGE_BELOW, .anchor_is_client_dip = true,
        .user = &w, .paint = dpi_popup_paint, .on_dismiss = close_popup_dismiss
    };
    im_popup_handle pop = im_popup_open(&w, &pcfg);
    CHECK(pop != 0, "open owned popup on CloseVeto");

    /* WM_CLOSE veto with nested WM_CLOSE inside on_close -> called once, stays live, paintable, popup intact. */
    SendMessageW(h, WM_CLOSE, 0, 0);
    CHECK(r.on_close_calls == 1 && w.state != NULL && im_window_open_count() == 1 && im_popup_is_open(pop),
          "WM_CLOSE veto kept window live and popup intact and suppressed nested WM_CLOSE re-entry");
    int paints_before = r.paint_count;
    InvalidateRect(h, NULL, FALSE);
    SendMessageW(h, WM_PAINT, 0, 0);
    CHECK(r.paint_count > paints_before, "vetoed window remained paintable and responsive");

    /* WM_SYSCOMMAND(SC_CLOSE) (title-bar close / system menu) reaches on_close and respects veto. */
    SendMessageW(h, WM_SYSCOMMAND, SC_CLOSE, 0);
    CHECK(r.on_close_calls == 2 && w.state != NULL && im_window_open_count() == 1 &&
          im_popup_is_open(pop) && r.popup_dismiss_calls == 0,
          "WM_SYSCOMMAND(SC_CLOSE) reached on_close and respected veto with popup intact");

    /* Handled Alt+F4 (WM_SYSKEYDOWN VK_F4 with Alt context bit) suppresses close without calling on_close. */
    r.handle_alt_f4 = true;
    SendMessageW(h, WM_SYSKEYDOWN, VK_F4, (LPARAM)((1u << 29) | (0x3Eu << 16) | 1u));
    pl_pump(h);
    CHECK(r.on_close_calls == 2 && w.state != NULL && im_window_open_count() == 1 &&
          im_popup_is_open(pop) && r.popup_dismiss_calls == 0,
          "handled Alt+F4 did not invoke on_close and kept popup intact");

    /* Unhandled Alt+F4 dispatches through DefWindowProcW -> posted WM_SYSCOMMAND(SC_CLOSE) -> WM_CLOSE -> on_close once. */
    r.handle_alt_f4 = false;
    SendMessageW(h, WM_SYSKEYDOWN, VK_F4, (LPARAM)((1u << 29) | (0x3Eu << 16) | 1u));
    pl_pump(h);
    CHECK(r.on_close_calls == 3 && w.state != NULL && im_window_open_count() == 1 &&
          im_popup_is_open(pop) && r.popup_dismiss_calls == 0,
          "unhandled Alt+F4 reached on_close once and respected veto with popup intact");

    /* Same-window retry after clearing veto (allow_close = true) closes cleanly. */
    r.allow_close = true;
    SendMessageW(h, WM_CLOSE, 0, 0);
    CHECK(r.on_close_calls == 4 && w.state == NULL && im_window_open_count() == 0 &&
          r.popup_dismiss_calls == 1 && im_window_last_error(&w) == IM_WINDOW_OK,
          "same-window retry after veto closed cleanly with single popup dismissal");

    /* 2. on_close calling explicit im_window_close(window) directly, returning both false and true. */
    for (int ret_allow = 0; ret_allow <= 1; ret_allow++) {
        close_rec re = {.allow_close = (ret_allow != 0), .call_explicit_close = true};
        im_window we = {
            .title = L"CloseExplicitInCb", .width = 300, .height = 200, .user = &re,
            .paint = close_paint, .on_close = close_cb
        };
        CHECK(im_window_open(&we, false), "open CloseExplicitInCb");
        im_popup_config ecfg = {
            .anchor = {10, 10, 40, 30}, .width_dip = 80, .height_dip = 50,
            .placement = IM_POPUP_EDGE_BELOW, .anchor_is_client_dip = true,
            .user = &we, .paint = dpi_popup_paint, .on_dismiss = close_popup_dismiss
        };
        CHECK(im_popup_open(&we, &ecfg) != 0, "open popup on CloseExplicitInCb");
        SendMessageW(we.state->native, WM_CLOSE, 0, 0);
        CHECK(re.on_close_calls == 1 && we.state == NULL && im_window_open_count() == 0 &&
              re.popup_dismiss_calls == 1 && im_window_last_error(&we) == IM_WINDOW_OK,
              "explicit im_window_close inside on_close took precedence with single teardown and IM_WINDOW_OK");
    }

    /* 3. NULL on_close default behavior closes on WM_CLOSE as before. */
    close_rec rn = {0};
    im_window wn = {.title = L"CloseDefault", .width = 300, .height = 200, .user = &rn, .paint = close_paint};
    CHECK(wn.on_close == NULL, "omitted on_close zero-initialized to NULL");
    CHECK(im_window_open(&wn, false), "open CloseDefault");
    SendMessageW(wn.state->native, WM_CLOSE, 0, 0);
    CHECK(wn.state == NULL && im_window_open_count() == 0, "NULL on_close closed normally on WM_CLOSE");

    /* 4. Explicit programmatic im_window_close bypasses on_close (even when vetoing) and suppresses WM_CLOSE from popup on_dismiss. */
    close_rec rp = {.allow_close = false, .send_wm_close_on_dismiss = true};
    im_window wp = {.title = L"CloseProg", .width = 300, .height = 200, .user = &rp, .paint = close_paint, .on_close = close_cb};
    CHECK(im_window_open(&wp, false), "open CloseProg");
    im_popup_config dcfg = {
        .anchor = {10, 10, 40, 30}, .width_dip = 80, .height_dip = 50,
        .placement = IM_POPUP_EDGE_BELOW, .anchor_is_client_dip = true,
        .user = &wp, .paint = dpi_popup_paint, .on_dismiss = close_popup_dismiss
    };
    CHECK(im_popup_open(&wp, &dcfg) != 0, "open popup on CloseProg");
    CHECK(im_window_close(&wp) && wp.state == NULL && im_window_open_count() == 0 &&
          rp.on_close_calls == 0 && rp.popup_dismiss_calls == 1 && im_window_last_error(&wp) == IM_WINDOW_OK,
          "programmatic im_window_close bypassed on_close and suppressed WM_CLOSE during teardown");

    /* 5. WM_CLOSE while close_pending is set (e.g. draw failure) suppresses on_close and preserves last_error. */
    close_rec rf = {.allow_close = false};
    im_window wf = {.title = L"ClosePending", .width = 300, .height = 200, .user = &rf, .paint = close_paint, .on_close = close_cb};
    CHECK(im_window_open(&wf, false), "open ClosePending");
    wf.failed = true;
    wf.last_error = IM_WINDOW_ERR_DRAW_FAILED;
    wf.state->close_pending = true;
    SendMessageW(wf.state->native, WM_CLOSE, 0, 0);
    CHECK(rf.on_close_calls == 0 && im_window_last_error(&wf) == IM_WINDOW_ERR_DRAW_FAILED &&
          wf.state == NULL && im_window_open_count() == 0,
          "WM_CLOSE suppressed on_close while close_pending, preserved IM_WINDOW_ERR_DRAW_FAILED, and finished pending teardown");
    return 0;
}

typedef struct cc_rec {
    int down_calls;
    int up_calls;
    int move_calls;
    int cancel_calls;
    int leave_calls;
    int pen_down_calls;
    int pen_move_calls;
    int pen_up_calls;
    int pen_cancel_calls;
    int touch_down_calls;
    int touch_move_calls;
    int touch_up_calls;
    int touch_cancel_calls;
} cc_rec;

static void cc_paint(im_window *w, im_canvas *c) {
    (void)w; (void)c;
}

static bool cc_event(im_window *w, const im_event *ev) {
    cc_rec *r = (cc_rec *)w->user;
    if (!r || !ev) return false;
    if (ev->kind == IM_POINTER_DOWN) {
        r->down_calls++;
    } else if (ev->kind == IM_TOUCH_DOWN) {
        if (ev->pointer_kind == IM_POINTER_KIND_PEN) r->pen_down_calls++;
        else r->touch_down_calls++;
    } else if (ev->kind == IM_POINTER_UP) {
        r->up_calls++;
    } else if (ev->kind == IM_TOUCH_UP) {
        if (ev->pointer_kind == IM_POINTER_KIND_PEN) r->pen_up_calls++;
        else r->touch_up_calls++;
    } else if (ev->kind == IM_POINTER_MOVE) {
        r->move_calls++;
    } else if (ev->kind == IM_TOUCH_MOVE) {
        if (ev->pointer_kind == IM_POINTER_KIND_PEN) r->pen_move_calls++;
        else r->touch_move_calls++;
    } else if (ev->kind == IM_POINTER_CANCEL) {
        r->cancel_calls++;
    } else if (ev->kind == IM_TOUCH_CANCEL) {
        if (ev->pointer_kind == IM_POINTER_KIND_PEN) r->pen_cancel_calls++;
        else r->touch_cancel_calls++;
    } else if (ev->kind == IM_POINTER_LEAVE) {
        r->leave_calls++;
    }
    return false;
}

typedef struct cc_fake_ptr_state {
    im_pointer_kind kind;
    int32_t x, y;
} cc_fake_ptr_state;

static bool cc_fake_query_pointer(IM_CONTEXT void *user, uint32_t id, im_win_pointer_sample *out) {
    cc_fake_ptr_state *s = (cc_fake_ptr_state *)user;
    for (size_t i = 0; i < sizeof(*out); i++) ((uint8_t *)out)[i] = 0;
    out->kind = s->kind;
    out->pointer_id = id;
    out->screen_x = s->x;
    out->screen_y = s->y;
    out->timestamp_ms = 100u;
    out->pressure = 512u;
    out->in_contact = true;
    return true;
}

static bool cc_fake_screen_to_client(IM_CONTEXT void *user, IM_CONTEXT void *hwnd, int32_t *x, int32_t *y) {
    (void)user; (void)hwnd; (void)x; (void)y;
    return true;
}

static LRESULT cc_send_ptr(HWND h, UINT m, WPARAM w, LPARAM l) {
    /* Invoke the window's WNDPROC directly so win32k never drops synthetic WM_POINTER* IDs. */
    WNDPROC wp = (WNDPROC)GetWindowLongPtrW(h, GWLP_WNDPROC);
    return wp ? wp(h, m, w, l) : 0;
}

static int test_cancel_capture(void) {
    /* 1. NULL and unopened windows return false cleanly. */
    if (im_window_cancel_capture(NULL)) {
        write_str("cancel_capture: NULL returned true\n");
        return 1;
    }
    im_window unopened = {.title = L"Unopened", .width = 240, .height = 180, .paint = cc_paint, .last_error = IM_WINDOW_ERR_INVALID_SIZE};
    if (im_window_cancel_capture(&unopened) || unopened.last_error != IM_WINDOW_ERR_NOT_OPEN) {
        write_str("cancel_capture: unopened window failed contract\n");
        return 1;
    }

    cc_rec r1 = {0}, r2 = {0};
    im_window w1 = {.title = L"CancelCap1", .width = 260, .height = 200, .user = &r1, .paint = cc_paint, .event = cc_event};
    im_window w2 = {.title = L"CancelCap2", .width = 260, .height = 200, .user = &r2, .paint = cc_paint, .event = cc_event};
    if (!im_window_open(&w1, true) || !im_window_open(&w2, false)) {
        write_str("cancel_capture: open failed\n");
        im_window_close(&w2);
        im_window_close(&w1);
        return 1;
    }
    HWND h1 = w1.state->native;
    HWND h2 = w2.state->native;
    pl_pump(h1);
    pl_pump(h2);

    /* 2. Uncaptured window returns false with IM_WINDOW_OK. */
    if (im_window_cancel_capture(&w1) || w1.last_error != IM_WINDOW_OK) {
        write_str("cancel_capture: uncaptured window failed\n");
        im_window_close(&w2); im_window_close(&w1);
        return 1;
    }

    /* 3. Real Win32 capture on w1: explicit cancel releases capture with zero spurious IM_POINTER_CANCEL. */
    SendMessageW(h1, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(40, 40));
    if (GetCapture() != h1 || !w1.state->mouse_captured) {
        write_str("cancel_capture: w1 did not acquire native capture\n");
        im_window_close(&w2); im_window_close(&w1);
        return 1;
    }
    r1.cancel_calls = 0;
    if (!im_window_cancel_capture(&w1) || w1.last_error != IM_WINDOW_OK ||
        GetCapture() != NULL || w1.state->mouse_captured || r1.cancel_calls != 0) {
        write_str("cancel_capture: explicit release failed or emitted spurious IM_POINTER_CANCEL\n");
        im_window_close(&w2); im_window_close(&w1);
        return 1;
    }

    /* 4. Subsequent external capture loss still emits exactly one IM_POINTER_CANCEL. */
    SendMessageW(h1, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(40, 40));
    r1.cancel_calls = 0;
    ReleaseCapture();
    pl_pump(h1);
    if (r1.cancel_calls != 1) {
        write_str("cancel_capture: external capture loss did not emit 1 IM_POINTER_CANCEL\n");
        im_window_close(&w2); im_window_close(&w1);
        return 1;
    }

    /* 5. Ownership isolation: sibling window w2 holds capture -> cancel on w1 must NOT steal it. */
    SendMessageW(h2, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(30, 30));
    if (GetCapture() != h2) {
        write_str("cancel_capture: w2 did not acquire capture\n");
        im_window_close(&w2); im_window_close(&w1);
        return 1;
    }
    if (im_window_cancel_capture(&w1) || GetCapture() != h2 || !w2.state->mouse_captured) {
        write_str("cancel_capture: w1 stole sibling w2 capture\n");
        ReleaseCapture();
        im_window_close(&w2); im_window_close(&w1);
        return 1;
    }
    SendMessageW(h2, WM_LBUTTONUP, 0, MAKELPARAM(30, 30));

    /* 6. Ownership isolation: owned pop-up holds capture -> cancel on owner w1 must NOT steal it. */
    im_popup_config pcfg = {
        .anchor = {10, 10, 80, 40}, .width_dip = 120, .height_dip = 60,
        .placement = IM_POPUP_EDGE_BELOW, .anchor_is_client_dip = true
    };
    im_popup_handle pop = im_popup_open(&w1, &pcfg);
    if (!pop) {
        write_str("cancel_capture: popup open failed\n");
        im_window_close(&w2); im_window_close(&w1);
        return 1;
    }
    HWND hpop = im_win_popup_hwnd(pop);
    SendMessageW(hpop, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(10, 10));
    if (GetCapture() != hpop) {
        write_str("cancel_capture: popup did not acquire capture\n");
        im_popup_close(pop); im_window_close(&w2); im_window_close(&w1);
        return 1;
    }
    if (im_window_cancel_capture(&w1) || GetCapture() != hpop) {
        write_str("cancel_capture: owner w1 stole owned popup capture\n");
        ReleaseCapture();
        im_popup_close(pop); im_window_close(&w2); im_window_close(&w1);
        return 1;
    }
    SendMessageW(hpop, WM_LBUTTONUP, 0, MAKELPARAM(10, 10));
    im_popup_close(pop);

    /* 7. Ownership isolation: independently acquired raw SetCapture(h1) without SDK mouse_captured -> not touched. */
    SetCapture(h1);
    if (GetCapture() == h1) {
        if (im_window_cancel_capture(&w1) || GetCapture() != h1) {
            write_str("cancel_capture: touched independently acquired raw capture\n");
            ReleaseCapture();
            im_window_close(&w2); im_window_close(&w1);
            return 1;
        }
        ReleaseCapture();
    }

    /* 8. Queued stale WM_LBUTTONUP protection: post old up, cancel, re-acquire synchronously, pump queue. */
    SendMessageW(h1, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(40, 40));
    PostMessageW(h1, WM_LBUTTONUP, 0, MAKELPARAM(40, 40));
    if (!im_window_cancel_capture(&w1)) {
        write_str("cancel_capture: queued-up cancel failed\n");
        im_window_close(&w2); im_window_close(&w1);
        return 1;
    }
    r1.up_calls = 0;
    SendMessageW(h1, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(45, 45));
    pl_pump(h1);
    if (GetCapture() != h1 || !w1.state->mouse_captured || r1.up_calls != 0) {
        write_str("cancel_capture: stale queued WM_LBUTTONUP released re-acquired capture\n");
        im_window_close(&w2); im_window_close(&w1);
        return 1;
    }
    SendMessageW(h1, WM_LBUTTONUP, 0, MAKELPARAM(45, 45));
    if (GetCapture() != NULL || w1.state->mouse_captured || r1.up_calls != 1) {
        write_str("cancel_capture: genuine release after re-acquire failed\n");
        im_window_close(&w2); im_window_close(&w1);
        return 1;
    }

    /* 8b. Queued UP, DOWN, UP sequence: cancel drains ONLY the stale leading UP and preserves the next click's DOWN + UP. */
    SendMessageW(h1, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(40, 40));
    PostMessageW(h1, WM_LBUTTONUP, 0, MAKELPARAM(40, 40));
    PostMessageW(h1, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(55, 55));
    PostMessageW(h1, WM_LBUTTONUP, 0, MAKELPARAM(55, 55));
    r1.down_calls = 0; r1.up_calls = 0;
    if (!im_window_cancel_capture(&w1)) {
        write_str("cancel_capture: UP-DOWN-UP cancel failed\n");
        im_window_close(&w2); im_window_close(&w1);
        return 1;
    }
    pl_pump(h1);
    if (r1.down_calls != 1 || r1.up_calls != 1 || GetCapture() != NULL || w1.state->mouse_captured) {
        write_str("cancel_capture: UP-DOWN-UP drain discarded next click's release or left capture stuck\n");
        im_window_close(&w2); im_window_close(&w1);
        return 1;
    }

    /* 8c. Nonzero WM_QUIT posted during captured drag survives im_window_cancel_capture with exact exit code. */
    SendMessageW(h1, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(40, 40));
    PostMessageW(h1, WM_LBUTTONUP, 0, MAKELPARAM(40, 40));
    PostQuitMessage(42);
    if (!im_window_cancel_capture(&w1)) {
        write_str("cancel_capture: cancel with WM_QUIT failed\n");
        im_window_close(&w2); im_window_close(&w1);
        return 1;
    }
    WPARAM qcode = 0;
    if (!pl_pop_quit(&qcode) || qcode != 42u) {
        write_str("cancel_capture: WM_QUIT was swallowed or corrupted by release drain\n");
        im_window_close(&w2); im_window_close(&w1);
        return 1;
    }

    /* 8d. Stale SDK mouse_captured without native ownership (GetCapture() != handle) must NOT report success. */
    SendMessageW(h1, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(40, 40));
    w1.state->releasing_capture = true;
    ReleaseCapture();
    w1.state->releasing_capture = false;
    if (im_window_cancel_capture(&w1)) {
        write_str("cancel_capture: reported success without native Win32 capture ownership\n");
        w1.state->mouse_captured = false;
        im_window_close(&w2); im_window_close(&w1);
        return 1;
    }
    w1.state->mouse_captured = false;

    /* 9. ReleaseCapture failure rollback preserves SDK and native ownership and sets IM_WINDOW_ERR_DRAW_FAILED. */
    SendMessageW(h1, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(40, 40));
    im_win_test_set_cancel_capture_faults(true, false);
    if (im_window_cancel_capture(&w1) || w1.last_error != IM_WINDOW_ERR_DRAW_FAILED ||
        GetCapture() != h1 || !w1.state->mouse_captured) {
        write_str("cancel_capture: ReleaseCapture failure rollback broken\n");
        im_win_test_set_cancel_capture_faults(false, false);
        ReleaseCapture();
        im_window_close(&w2); im_window_close(&w1);
        return 1;
    }
    im_win_test_set_cancel_capture_faults(false, false);
    if (!im_window_cancel_capture(&w1) || GetCapture() != NULL || w1.state->mouse_captured) {
        write_str("cancel_capture: recovery after ReleaseCapture fault failed\n");
        im_window_close(&w2); im_window_close(&w1);
        return 1;
    }

    /* 10. Cursor-query failure when mouse_inside was true emits IM_POINTER_LEAVE once (not stuck). */
    SendMessageW(h1, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(40, 40));
    w1.state->mouse_inside = true;
    r1.leave_calls = 0;
    im_win_test_set_cancel_capture_faults(false, true);
    if (!im_window_cancel_capture(&w1) || r1.leave_calls != 1 || w1.state->mouse_inside) {
        write_str("cancel_capture: cursor-query failure leave reconciliation broken\n");
        im_win_test_set_cancel_capture_faults(false, false);
        im_window_close(&w2); im_window_close(&w1);
        return 1;
    }
    im_win_test_set_cancel_capture_faults(false, false);

    /* 11. Pen and multi-touch active contact cancellation suppresses stale moves/ups/capture-change until new contact down. */
    cc_fake_ptr_state fptr = {.kind = IM_POINTER_KIND_PEN, .x = 50, .y = 50};
    im_win_pointer_ops fops = {
        .query_pointer = cc_fake_query_pointer,
        .screen_to_client = cc_fake_screen_to_client,
        .user = &fptr
    };
    im_win_set_pointer_ops(&fops);
    r1.pen_down_calls = 0; r1.pen_move_calls = 0; r1.pen_up_calls = 0; r1.pen_cancel_calls = 0;
    cc_send_ptr(h1, 0x0246u /* WM_POINTERDOWN */, MAKEWPARAM(77u, 0), 0);
    if (w1.state->active_pointer_count != 1u || r1.pen_down_calls != 1) {
        write_str("cancel_capture: WM_POINTERDOWN did not record active pen pointer\n");
        im_win_set_pointer_ops(NULL);
        im_window_close(&w2); im_window_close(&w1);
        return 1;
    }
    if (!im_window_cancel_capture(&w1) || w1.last_error != IM_WINDOW_OK) {
        write_str("cancel_capture: pen active contact cancel failed\n");
        im_win_set_pointer_ops(NULL);
        im_window_close(&w2); im_window_close(&w1);
        return 1;
    }
    cc_send_ptr(h1, 0x0245u /* WM_POINTERUPDATE */, MAKEWPARAM(77u, 0), 0);
    cc_send_ptr(h1, 0x0247u /* WM_POINTERUP */, MAKEWPARAM(77u, 0), 0);
    cc_send_ptr(h1, 0x024Cu /* WM_POINTERCAPTURECHANGED */, MAKEWPARAM(77u, 0), 0);
    if (r1.pen_move_calls != 0 || r1.pen_up_calls != 0 || r1.pen_cancel_calls != 0) {
        write_str("cancel_capture: stale pen update/up/capture-changed was not suppressed\n");
        im_win_set_pointer_ops(NULL);
        im_window_close(&w2); im_window_close(&w1);
        return 1;
    }
    /* Positive pen delivery after ID reuse via new WM_POINTERDOWN (including subsequent WM_POINTERCAPTURECHANGED). */
    cc_send_ptr(h1, 0x0246u, MAKEWPARAM(77u, 0), 0);
    cc_send_ptr(h1, 0x0245u, MAKEWPARAM(77u, 0), 0);
    cc_send_ptr(h1, 0x0247u, MAKEWPARAM(77u, 0), 0);
    cc_send_ptr(h1, 0x024Cu, MAKEWPARAM(77u, 0), 0);
    if (r1.pen_down_calls != 2 || r1.pen_move_calls != 1 || r1.pen_up_calls != 1 || r1.pen_cancel_calls != 1) {
        write_str("cancel_capture: subsequent pen contact after cancel did not deliver positively\n");
        im_win_set_pointer_ops(NULL);
        im_window_close(&w2); im_window_close(&w1);
        return 1;
    }
    fptr.kind = IM_POINTER_KIND_TOUCH;
    r1.touch_down_calls = 0; r1.touch_move_calls = 0; r1.touch_up_calls = 0; r1.touch_cancel_calls = 0;
    cc_send_ptr(h1, 0x0246u, MAKEWPARAM(101u, 0), 0);
    cc_send_ptr(h1, 0x0246u, MAKEWPARAM(102u, 0), 0);
    if (r1.touch_down_calls != 2 || !im_window_cancel_capture(&w1)) {
        write_str("cancel_capture: concurrent touch cancel failed\n");
        im_win_set_pointer_ops(NULL);
        im_window_close(&w2); im_window_close(&w1);
        return 1;
    }
    cc_send_ptr(h1, 0x0245u, MAKEWPARAM(101u, 0), 0);
    cc_send_ptr(h1, 0x0247u, MAKEWPARAM(101u, 0), 0);
    cc_send_ptr(h1, 0x024Cu, MAKEWPARAM(101u, 0), 0);
    cc_send_ptr(h1, 0x0245u, MAKEWPARAM(102u, 0), 0);
    cc_send_ptr(h1, 0x0247u, MAKEWPARAM(102u, 0), 0);
    if (r1.touch_move_calls != 0 || r1.touch_up_calls != 0 || r1.touch_cancel_calls != 0) {
        write_str("cancel_capture: stale concurrent touch updates/ups/cancel were not suppressed\n");
        im_win_set_pointer_ops(NULL);
        im_window_close(&w2); im_window_close(&w1);
        return 1;
    }
    cc_send_ptr(h1, 0x0246u, MAKEWPARAM(101u, 0), 0);
    cc_send_ptr(h1, 0x0247u, MAKEWPARAM(101u, 0), 0);
    if (r1.touch_down_calls != 3 || r1.touch_up_calls != 1) {
        write_str("cancel_capture: subsequent touch contact after cancel failed\n");
        im_win_set_pointer_ops(NULL);
        im_window_close(&w2); im_window_close(&w1);
        return 1;
    }
    /* 11b. Contact overflow (>256 simultaneous contacts) rejects excess contact without evicting contact #1. */
    r1.touch_down_calls = 0; r1.touch_move_calls = 0;
    for (uint32_t pid = 1000u; pid < 1256u; pid++) {
        cc_send_ptr(h1, 0x0246u, MAKEWPARAM((WORD)pid, 0), 0);
    }
    cc_send_ptr(h1, 0x0246u, MAKEWPARAM(1256u, 0), 0); /* 257th contact must be rejected */
    if (r1.touch_down_calls != 256 || w1.state->active_pointer_count != 256u || !im_window_cancel_capture(&w1)) {
        write_str("cancel_capture: 256-contact limit or overflow rejection failed\n");
        im_win_set_pointer_ops(NULL);
        im_window_close(&w2); im_window_close(&w1);
        return 1;
    }
    cc_send_ptr(h1, 0x0245u, MAKEWPARAM(1000u, 0), 0); /* first contact must still be suppressed */
    if (r1.touch_move_calls != 0) {
        write_str("cancel_capture: first contact was evicted on overflow\n");
        im_win_set_pointer_ops(NULL);
        im_window_close(&w2); im_window_close(&w1);
        return 1;
    }
    im_win_set_pointer_ops(NULL);

    /* 12. Closing / close_pending window preserves prior fatal error and returns false. */
    w1.last_error = IM_WINDOW_ERR_DRAW_FAILED;
    w1.state->close_pending = true;
    if (im_window_cancel_capture(&w1) || w1.last_error != IM_WINDOW_ERR_DRAW_FAILED) {
        write_str("cancel_capture: close_pending did not preserve prior fatal error\n");
        w1.state->close_pending = false;
        im_window_close(&w2); im_window_close(&w1);
        return 1;
    }
    w1.state->close_pending = false;

    im_window_close(&w2);
    im_window_close(&w1);
    if (im_window_cancel_capture(&w1) || w1.last_error != IM_WINDOW_ERR_NOT_OPEN) {
        write_str("cancel_capture: closed window failed contract\n");
        return 1;
    }
    return 0;
}

typedef HRESULT (WINAPI *dwm_get_attr_fn)(HWND, DWORD, PVOID, DWORD);

static bool read_dwm_dark_attr(HWND hwnd, BOOL *out_val) {
    static bool probed = false;
    static dwm_get_attr_fn get_attr = NULL;
    if (!probed) {
        probed = true;
        HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
        if (dwm) get_attr = (dwm_get_attr_fn)(void *)GetProcAddress(dwm, "DwmGetWindowAttribute");
    }
    if (!get_attr || !hwnd || !out_val) return false;
    BOOL val = (BOOL)0x5A5A5A5A;
    HRESULT hr = get_attr(hwnd, 20u /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &val, sizeof(val));
    if (!SUCCEEDED(hr)) return false;
    if (val != FALSE && val != TRUE) return false;
    *out_val = val;
    return true;
}

typedef struct theme_mode_app_ctx {
    DWORD accent_caption;
    DWORD light_theme;
    bool high_contrast;
    bool fail_accent;
    bool fail_accent_palette_only;
    bool fail_colors;
    bool fail_all;
} theme_mode_app_ctx;

static LONG tm_fake_reg_get(void *user, HKEY key, LPCWSTR subkey, LPCWSTR value,
                            DWORD flags, LPDWORD type, PVOID data, LPDWORD pcb) {
    (void)key; (void)flags;
    theme_mode_app_ctx *ctx = (theme_mode_app_ctx *)user;
    if (!ctx || !value || !pcb) return ERROR_FILE_NOT_FOUND;
    if (ctx->fail_all) return ERROR_FILE_NOT_FOUND;
    if (wcs_contains(value, L"ColorPrevalence") && subkey && wcs_contains(subkey, L"DWM")) {
        if (type) *type = REG_DWORD;
        if (data && *pcb >= sizeof(DWORD)) *(DWORD *)data = ctx->accent_caption;
        *pcb = sizeof(DWORD);
        return ERROR_SUCCESS;
    }
    if (value[0] == L'A' && value[1] == L'p') { /* AppsUseLightTheme */
        if (type) *type = REG_DWORD;
        if (data && *pcb >= sizeof(DWORD)) *(DWORD *)data = ctx->light_theme;
        *pcb = sizeof(DWORD);
        return ERROR_SUCCESS;
    }
    if (value[0] == L'E' && value[1] == L'n') { /* EnableTransparency */
        if (type) *type = REG_DWORD;
        if (data && *pcb >= sizeof(DWORD)) *(DWORD *)data = 1u;
        *pcb = sizeof(DWORD);
        return ERROR_SUCCESS;
    }
    if (value[0] == L'T' && value[1] == L'e') { /* TextScaleFactor */
        if (type) *type = REG_DWORD;
        if (data && *pcb >= sizeof(DWORD)) *(DWORD *)data = 100u;
        *pcb = sizeof(DWORD);
        return ERROR_SUCCESS;
    }
    if (value[0] == L'F' && value[1] == L'l') { /* HighContrast Flags */
        const wchar_t *s = ctx->high_contrast ? L"127" : L"126";
        DWORD bytes = 4u * (DWORD)sizeof(wchar_t);
        if (type) *type = REG_SZ;
        if (data && *pcb >= bytes) {
            wchar_t *dst = (wchar_t *)data;
            for (int i = 0; i < 4; i++) dst[i] = s[i];
        }
        *pcb = bytes;
        return ERROR_SUCCESS;
    }
    if (subkey && subkey[0] == L'C' && subkey[14] == L'C') { /* Control Panel\Colors */
        if (ctx->fail_colors) return ERROR_FILE_NOT_FOUND;
        const wchar_t *s = L"10 20 30";
        DWORD bytes = 9u * (DWORD)sizeof(wchar_t);
        if (type) *type = REG_SZ;
        if (data && *pcb >= bytes) {
            wchar_t *dst = (wchar_t *)data;
            for (int i = 0; i < 9; i++) dst[i] = s[i];
        }
        *pcb = bytes;
        return ERROR_SUCCESS;
    }
    if (value[0] == L'A' && value[1] == L'c' && value[6] == L'P') { /* AccentPalette */
        if (ctx->fail_accent || ctx->fail_accent_palette_only) return ERROR_FILE_NOT_FOUND;
        if (type) *type = REG_BINARY;
        if (data && *pcb >= 32u) {
            uint8_t *b = (uint8_t *)data;
            for (int i = 0; i < 32; i++) b[i] = (uint8_t)(0x20 + i);
        }
        *pcb = 32u;
        return ERROR_SUCCESS;
    }
    if (value[0] == L'A' && value[1] == L'c' && value[6] == L'C') { /* AccentColor fallback */
        if (ctx->fail_accent) return ERROR_FILE_NOT_FOUND;
        if (type) *type = REG_DWORD;
        if (data && *pcb >= sizeof(DWORD)) *(DWORD *)data = 0xFF336699u;
        *pcb = sizeof(DWORD);
        return ERROR_SUCCESS;
    }
    return ERROR_FILE_NOT_FOUND;
}

static BOOL tm_fake_spi(void *user, UINT action, UINT param, PVOID pv, UINT win_ini) {
    (void)param; (void)win_ini;
    theme_mode_app_ctx *ctx = (theme_mode_app_ctx *)user;
    if (!ctx) return FALSE;
    if (action == SPI_GETHIGHCONTRAST && pv) {
        HIGHCONTRASTW *hc = (HIGHCONTRASTW *)pv;
        hc->dwFlags = ctx->high_contrast ? HCF_HIGHCONTRASTON : 0u;
        return TRUE;
    }
    if (action == SPI_GETCLIENTAREAANIMATION && pv) {
        *(BOOL *)pv = TRUE;
        return TRUE;
    }
    if (action == SPI_GETWHEELSCROLLLINES && pv) {
        *(UINT *)pv = 3u;
        return TRUE;
    }
    return FALSE;
}

static UINT tm_fake_blink(void *user) { (void)user; return 530u; }
static UINT tm_fake_dblclk(void *user) { (void)user; return 500u; }

typedef struct before_show_obs {
    bool called;
    bool was_hidden;
    bool read_ok;
    BOOL dark_val;
} before_show_obs;

static void tm_before_show_hook(im_window *w, HWND hwnd, void *user) {
    (void)w;
    before_show_obs *obs = (before_show_obs *)user;
    obs->called = true;
    obs->was_hidden = ((GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_VISIBLE) == 0);
    obs->read_ok = read_dwm_dark_attr(hwnd, &obs->dark_val);
}

static void tm_paint(im_window *w, im_canvas *c) {
    (void)w;
    if (c && c->pixels && c->width > 0 && c->height > 0) {
        c->pixels[0] = 0x00224466u;
    }
}

typedef struct tm_event_ctx {
    int theme_events;
    bool return_handled;
    bool set_light_on_theme;
    bool replace_on_theme;
    bool set_result;
    im_window *replacement;
    bool replace_opened;
} tm_event_ctx;

static bool tm_event(im_window *w, const im_event *ev) {
    tm_event_ctx *ctx = (tm_event_ctx *)w->user;
    if (!ctx || !ev) return false;
    if (ev->kind == IM_THEME_CHANGED) {
        ctx->theme_events++;
        if (ctx->set_light_on_theme) {
            ctx->set_light_on_theme = false;
            ctx->set_result = im_window_set_theme_mode(w, IM_WINDOW_THEME_LIGHT);
        } else if (ctx->replace_on_theme && ctx->replacement) {
            ctx->replace_on_theme = false;
            im_window_close(w);
            ctx->replace_opened = im_window_open(ctx->replacement, false);
        }
    }
    return ctx->return_handled;
}

typedef struct tm_worker_args {
    im_window *win;
    bool result;
} tm_worker_args;

static DWORD WINAPI tm_worker_thread(LPVOID param) {
    tm_worker_args *a = (tm_worker_args *)param;
    a->result = im_window_set_theme_mode(a->win, IM_WINDOW_THEME_DARK);
    return 0;
}

static int test_native_frame_theme_mode(void) {
    theme_mode_app_ctx app = {.light_theme = 1u, .high_contrast = false, .fail_accent = false, .fail_all = false};
    im_win_appearance_ops ops = {
        .reg_get_value = tm_fake_reg_get,
        .system_parameters_info = tm_fake_spi,
        .get_caret_blink_time = tm_fake_blink,
        .get_double_click_time = tm_fake_dblclk,
        .user = &app,
    };
    im_win_set_appearance_ops(&ops);

    /* 1. Zero-init, NULL, invalid enum, and pre-open configuration. */
    im_window w = {.title = L"ThemeMode", .width = 200, .height = 140, .paint = tm_paint};
    if (w.theme_mode != IM_WINDOW_THEME_AUTO) {
        write_str("theme_mode: zero-init not AUTO\n");
        im_win_set_appearance_ops(NULL);
        return 1;
    }
    if (im_window_set_theme_mode(NULL, IM_WINDOW_THEME_DARK)) {
        write_str("theme_mode: NULL accepted\n");
        im_win_set_appearance_ops(NULL);
        return 1;
    }
    if (im_window_set_theme_mode(&w, (im_window_theme_mode)99) ||
        im_window_set_theme_mode(&w, (im_window_theme_mode)-1) ||
        w.theme_mode != IM_WINDOW_THEME_AUTO) {
        write_str("theme_mode: invalid enum accepted or mutated state\n");
        im_win_set_appearance_ops(NULL);
        return 1;
    }
    if (!im_window_set_theme_mode(&w, IM_WINDOW_THEME_DARK) ||
        w.theme_mode != IM_WINDOW_THEME_DARK || w.last_error != IM_WINDOW_OK) {
        write_str("theme_mode: pre-open DARK failed\n");
        im_win_set_appearance_ops(NULL);
        return 1;
    }

    /* 2. Before-show first-frame checks (activating + non-activating) for forced DARK and AUTO dark. */
    for (int act = 0; act < 2; act++) {
        app.light_theme = 1u;
        before_show_obs obs = {0};
        im_win_test_set_before_show_hook(tm_before_show_hook, &obs);
        if (!im_window_open(&w, act != 0)) {
            write_str("theme_mode: open preconfigured DARK failed\n");
            im_win_set_appearance_ops(NULL);
            return 1;
        }
        if (!obs.called || !obs.was_hidden || !obs.read_ok || obs.dark_val != TRUE) {
            write_str("theme_mode: preconfigured DARK not applied before ShowWindow\n");
            im_window_close(&w);
            im_win_set_appearance_ops(NULL);
            return 1;
        }
        im_window_close(&w);
    }

    for (int act = 0; act < 2; act++) {
        app.light_theme = 0u;
        w.theme_mode = IM_WINDOW_THEME_AUTO;
        before_show_obs obs = {0};
        im_win_test_set_before_show_hook(tm_before_show_hook, &obs);
        if (!im_window_open(&w, act != 0)) {
            write_str("theme_mode: open AUTO dark failed\n");
            im_win_set_appearance_ops(NULL);
            return 1;
        }
        if (!obs.called || !obs.was_hidden || !obs.read_ok || obs.dark_val != TRUE) {
            write_str("theme_mode: AUTO dark not applied before ShowWindow\n");
            im_window_close(&w);
            im_win_set_appearance_ops(NULL);
            return 1;
        }
        im_window_close(&w);
    }

    /* Direct invalid theme_mode field before open degrades to AUTO cleanly. */
    app.light_theme = 0u;
    w.theme_mode = (im_window_theme_mode)77;
    if (!im_window_open(&w, false)) {
        write_str("theme_mode: direct invalid field failed open\n");
        im_win_set_appearance_ops(NULL);
        return 1;
    }
    BOOL val = FALSE;
    if (!read_dwm_dark_attr(w.state->native, &val) || val != TRUE) {
        write_str("theme_mode: direct invalid field did not behave as AUTO\n");
        im_window_close(&w);
        im_win_set_appearance_ops(NULL);
        return 1;
    }
    im_window_close(&w);

    /* 3. Live forced-light <-> forced-dark <-> AUTO reversal (unchanged cached appearance). */
    app.light_theme = 1u;
    w.theme_mode = IM_WINDOW_THEME_AUTO;
    if (!im_window_open(&w, false)) {
        write_str("theme_mode: open live light failed\n");
        im_win_set_appearance_ops(NULL);
        return 1;
    }
    HWND hw = w.state->native;
    for (int i = 1; i >= 0; --i) {
        app.accent_caption = (DWORD)i;
        SendMessageW(hw, WM_SETTINGCHANGE, 0, 0);
        if (w.state->last_appearance.accent_title_bars != (i != 0)) {
            write_str("theme_mode: live caption accent setting lost\n");
            im_window_close(&w);
            im_win_set_appearance_ops(NULL);
            return 1;
        }
    }
    if (!read_dwm_dark_attr(hw, &val) || val != FALSE) {
        write_str("theme_mode: initial AUTO light not FALSE\n");
        im_window_close(&w); im_win_set_appearance_ops(NULL); return 1;
    }
    if (!im_window_set_theme_mode(&w, IM_WINDOW_THEME_DARK) ||
        !read_dwm_dark_attr(hw, &val) || val != TRUE) {
        write_str("theme_mode: live forced DARK failed under light system\n");
        im_window_close(&w); im_win_set_appearance_ops(NULL); return 1;
    }
    if (!im_window_set_theme_mode(&w, IM_WINDOW_THEME_LIGHT) ||
        !read_dwm_dark_attr(hw, &val) || val != FALSE) {
        write_str("theme_mode: live forced LIGHT did not clear after DARK\n");
        im_window_close(&w); im_win_set_appearance_ops(NULL); return 1;
    }
    if (!im_window_set_theme_mode(&w, IM_WINDOW_THEME_DARK) ||
        !read_dwm_dark_attr(hw, &val) || val != TRUE) {
        write_str("theme_mode: live forced DARK second pass failed\n");
        im_window_close(&w); im_win_set_appearance_ops(NULL); return 1;
    }
    if (!im_window_set_theme_mode(&w, IM_WINDOW_THEME_AUTO) ||
        !read_dwm_dark_attr(hw, &val) || val != FALSE) {
        write_str("theme_mode: live AUTO restoration failed under unchanged light appearance\n");
        im_window_close(&w); im_win_set_appearance_ops(NULL); return 1;
    }

    /* 4. Live WM_SETTINGCHANGE with NULL, false-returning, and true-returning event handlers,
          plus override retention across system flips. */
    for (int hmode = 0; hmode < 3; hmode++) {
        tm_event_ctx ectx = {.return_handled = (hmode == 2)};
        w.user = &ectx;
        w.event = (hmode == 0) ? NULL : tm_event;
        app.light_theme = 0u;
        SendMessageW(hw, WM_SETTINGCHANGE, 0, 0);
        if (!read_dwm_dark_attr(hw, &val) || val != TRUE) {
            write_str("theme_mode: WM_SETTINGCHANGE to dark failed\n");
            im_window_close(&w); im_win_set_appearance_ops(NULL); return 1;
        }
        /* Under cached dark appearance: forced LIGHT -> AUTO must immediately restore TRUE. */
        if (!im_window_set_theme_mode(&w, IM_WINDOW_THEME_LIGHT) ||
            !read_dwm_dark_attr(hw, &val) || val != FALSE ||
            !im_window_set_theme_mode(&w, IM_WINDOW_THEME_AUTO) ||
            !read_dwm_dark_attr(hw, &val) || val != TRUE) {
            write_str("theme_mode: live AUTO restoration failed under unchanged dark appearance\n");
            im_window_close(&w); im_win_set_appearance_ops(NULL); return 1;
        }
        app.light_theme = 1u;
        SendMessageW(hw, WM_SETTINGCHANGE, 0, 0);
        if (!read_dwm_dark_attr(hw, &val) || val != FALSE) {
            write_str("theme_mode: WM_SETTINGCHANGE back to light failed\n");
            im_window_close(&w); im_win_set_appearance_ops(NULL); return 1;
        }
    }
    w.event = NULL;
    w.user = NULL;

    /* Override retention across system light <-> dark flips. */
    if (!im_window_set_theme_mode(&w, IM_WINDOW_THEME_DARK) ||
        !read_dwm_dark_attr(hw, &val) || val != TRUE) {
        write_str("theme_mode: set DARK for retention failed\n");
        im_window_close(&w); im_win_set_appearance_ops(NULL); return 1;
    }
    app.light_theme = 0u;
    SendMessageW(hw, WM_SETTINGCHANGE, 0, 0);
    app.light_theme = 1u;
    SendMessageW(hw, WM_SETTINGCHANGE, 0, 0);
    if (!read_dwm_dark_attr(hw, &val) || val != TRUE) {
        write_str("theme_mode: explicit DARK override lost across system flip\n");
        im_window_close(&w); im_win_set_appearance_ops(NULL); return 1;
    }

    /* 5. High contrast clears forced DARK (complete read AND accent-fallback read) and restores on exit. */
    app.high_contrast = true;
    SendMessageW(hw, WM_SETTINGCHANGE, 0, 0);
    if (!read_dwm_dark_attr(hw, &val) || val != FALSE) {
        write_str("theme_mode: high contrast did not clear forced DARK\n");
        im_window_close(&w); im_win_set_appearance_ops(NULL); return 1;
    }
    app.high_contrast = false;
    app.light_theme = 1u;
    SendMessageW(hw, WM_SETTINGCHANGE, 0, 0);
    if (!read_dwm_dark_attr(hw, &val) || val != TRUE) {
        write_str("theme_mode: contrast exit did not restore forced DARK\n");
        im_window_close(&w); im_win_set_appearance_ops(NULL); return 1;
    }

    /* Accent-fallback dark -> contrast -> equal-snapshot dark recovery. */
    if (!im_window_set_theme_mode(&w, IM_WINDOW_THEME_AUTO)) {
        write_str("theme_mode: set AUTO failed\n");
        im_window_close(&w); im_win_set_appearance_ops(NULL); return 1;
    }
    app.light_theme = 0u;
    app.high_contrast = false;
    app.fail_accent = false;
    SendMessageW(hw, WM_SETTINGCHANGE, 0, 0);
    if (!read_dwm_dark_attr(hw, &val) || val != TRUE) {
        write_str("theme_mode: setup dark before accent-fallback contrast failed\n");
        im_window_close(&w); im_win_set_appearance_ops(NULL); return 1;
    }
    app.high_contrast = true;
    app.fail_accent = true;
    SendMessageW(hw, WM_SETTINGCHANGE, 0, 0);
    if (!read_dwm_dark_attr(hw, &val) || val != FALSE) {
        write_str("theme_mode: accent-fallback high contrast left dark frame active\n");
        im_window_close(&w); im_win_set_appearance_ops(NULL); return 1;
    }
    /* Explicit DARK during accent-fallback contrast must still stay FALSE. */
    if (!im_window_set_theme_mode(&w, IM_WINDOW_THEME_DARK) ||
        !read_dwm_dark_attr(hw, &val) || val != FALSE) {
        write_str("theme_mode: explicit DARK overrode accent-fallback contrast\n");
        im_window_close(&w); im_win_set_appearance_ops(NULL); return 1;
    }
    /* Recovery back to equal dark snapshot must restore TRUE. */
    app.high_contrast = false;
    app.fail_accent = false;
    app.light_theme = 0u;
    SendMessageW(hw, WM_SETTINGCHANGE, 0, 0);
    if (!read_dwm_dark_attr(hw, &val) || val != TRUE) {
        write_str("theme_mode: equal-snapshot recovery after accent-fallback contrast did not restore dark\n");
        im_window_close(&w); im_win_set_appearance_ops(NULL); return 1;
    }

    /* Round 1 #2: persistent accent fallback (AccentPalette missing, AccentColor readable) through contrast exit. */
    app.high_contrast = true;
    app.fail_accent_palette_only = true;
    SendMessageW(hw, WM_SETTINGCHANGE, 0, 0);
    if (!read_dwm_dark_attr(hw, &val) || val != FALSE) {
        write_str("theme_mode: persistent accent-fallback contrast entry did not clear dark\n");
        im_window_close(&w); im_win_set_appearance_ops(NULL); return 1;
    }
    app.high_contrast = false;
    app.light_theme = 1u;
    SendMessageW(hw, WM_SETTINGCHANGE, 0, 0);
    if (!read_dwm_dark_attr(hw, &val) || val != TRUE) {
        write_str("theme_mode: persistent accent-fallback contrast exit did not restore forced DARK\n");
        im_window_close(&w); im_win_set_appearance_ops(NULL); return 1;
    }
    app.fail_accent_palette_only = false;

    /* Round 1 #1: unavailable colour slot (complete appearance read fails) with readable enabled HighContrast
       must still clear attribute 20 both on live sync and on initial open. */
    app.high_contrast = true;
    app.fail_colors = true;
    SendMessageW(hw, WM_SETTINGCHANGE, 0, 0);
    if (!read_dwm_dark_attr(hw, &val) || val != FALSE) {
        write_str("theme_mode: failed colour read with active high contrast did not clear dark on live sync\n");
        im_window_close(&w); im_win_set_appearance_ops(NULL); return 1;
    }
    im_window hc_open = {.title = L"ThemeHCOpen", .width = 180, .height = 120, .paint = tm_paint, .theme_mode = IM_WINDOW_THEME_DARK};
    if (!im_window_open(&hc_open, false) || !read_dwm_dark_attr(hc_open.state->native, &val) || val != FALSE) {
        write_str("theme_mode: failed colour read with active high contrast did not clear dark on open\n");
        if (hc_open.state) im_window_close(&hc_open);
        im_window_close(&w); im_win_set_appearance_ops(NULL); return 1;
    }
    /* Calling im_window_set_theme_mode(DARK) while open with has_palette == false and active high contrast
       must still respect IM_CONTRAST and keep attribute 20 FALSE. */
    if (!im_window_set_theme_mode(&hc_open, IM_WINDOW_THEME_DARK) ||
        !read_dwm_dark_attr(hc_open.state->native, &val) || val != FALSE) {
        write_str("theme_mode: setter while open with failed palette and active high contrast set dark\n");
        im_window_close(&hc_open);
        im_window_close(&w); im_win_set_appearance_ops(NULL); return 1;
    }
    im_window_close(&hc_open);
    app.high_contrast = false;
    app.fail_colors = false;
    app.light_theme = 0u;
    SendMessageW(hw, WM_SETTINGCHANGE, 0, 0);

    /* 6. Sibling isolation, wrong-thread refusal, closing refusal, and reopen persistence. */
    app.light_theme = 1u;
    SendMessageW(hw, WM_SETTINGCHANGE, 0, 0);
    im_window sib = {.title = L"ThemeSib", .width = 180, .height = 120, .paint = tm_paint};
    if (!im_window_open(&sib, false)) {
        write_str("theme_mode: open sibling failed\n");
        im_window_close(&w); im_win_set_appearance_ops(NULL); return 1;
    }
    if (!read_dwm_dark_attr(sib.state->native, &val) || val != FALSE ||
        !read_dwm_dark_attr(hw, &val) || val != TRUE) {
        write_str("theme_mode: sibling isolation failed\n");
        im_window_close(&sib); im_window_close(&w); im_win_set_appearance_ops(NULL); return 1;
    }
    tm_worker_args wargs = {.win = &sib, .result = true};
    HANDLE th = CreateThread(NULL, 0, tm_worker_thread, &wargs, 0, NULL);
    if (!th) {
        write_str("theme_mode: CreateThread failed\n");
        im_window_close(&sib); im_window_close(&w); im_win_set_appearance_ops(NULL); return 1;
    }
    WaitForSingleObject(th, INFINITE);
    CloseHandle(th);
    if (wargs.result || sib.theme_mode != IM_WINDOW_THEME_AUTO) {
        write_str("theme_mode: worker thread was allowed to set theme mode\n");
        im_window_close(&sib); im_window_close(&w); im_win_set_appearance_ops(NULL); return 1;
    }
    sib.last_error = IM_WINDOW_ERR_DRAW_FAILED;
    sib.state->close_pending = true;
    if (im_window_set_theme_mode(&sib, IM_WINDOW_THEME_DARK) ||
        sib.theme_mode != IM_WINDOW_THEME_AUTO ||
        sib.last_error != IM_WINDOW_ERR_DRAW_FAILED) {
        write_str("theme_mode: closing window did not refuse setter without mutating state\n");
        sib.state->close_pending = false;
        im_window_close(&sib); im_window_close(&w); im_win_set_appearance_ops(NULL); return 1;
    }
    sib.state->close_pending = false;
    im_window_close(&sib);

    /* Re-entrancy: nested im_window_set_theme_mode inside IM_THEME_CHANGED + close/reopen replacement. */
    tm_event_ctx rctx = {.set_light_on_theme = true};
    w.user = &rctx;
    w.event = tm_event;
    if (!im_window_set_theme_mode(&w, IM_WINDOW_THEME_AUTO)) {
        write_str("theme_mode: reset AUTO before nested test failed\n");
        im_window_close(&w); im_win_set_appearance_ops(NULL); return 1;
    }
    app.light_theme = 0u;
    SendMessageW(hw, WM_SETTINGCHANGE, 0, 0);
    if (!rctx.set_result || w.theme_mode != IM_WINDOW_THEME_LIGHT ||
        !read_dwm_dark_attr(hw, &val) || val != FALSE) {
        write_str("theme_mode: nested setter inside IM_THEME_CHANGED did not win\n");
        im_window_close(&w); im_win_set_appearance_ops(NULL); return 1;
    }
    im_window rep = {.title = L"ThemeRep", .width = 180, .height = 120, .paint = tm_paint, .theme_mode = IM_WINDOW_THEME_DARK};
    rctx.replacement = &rep;
    rctx.replace_on_theme = true;
    app.light_theme = 1u;
    SendMessageW(hw, WM_SETTINGCHANGE, 0, 0);
    if (!rctx.replace_opened || w.state != NULL || !rep.state || !rep.state->native ||
        !read_dwm_dark_attr(rep.state->native, &val) || val != TRUE) {
        write_str("theme_mode: replacement window during IM_THEME_CHANGED failed\n");
        if (rep.state) im_window_close(&rep);
        if (w.state) im_window_close(&w);
        im_win_set_appearance_ops(NULL); return 1;
    }
    im_window_close(&rep);
    w.event = NULL;
    w.user = NULL;

    /* Reopen persistence: DARK retained across close and reopen. */
    if (!im_window_set_theme_mode(&w, IM_WINDOW_THEME_DARK)) {
        write_str("theme_mode: set DARK before reopen failed\n");
        im_win_set_appearance_ops(NULL); return 1;
    }
    app.light_theme = 1u;
    if (!im_window_open(&w, false) || !read_dwm_dark_attr(w.state->native, &val) || val != TRUE) {
        write_str("theme_mode: DARK not persisted across reopen\n");
        if (w.state) im_window_close(&w);
        im_win_set_appearance_ops(NULL); return 1;
    }
    im_window_close(&w);

    /* 7. Failed initial appearance read still applies explicit DARK; injected DWM failures degrade cleanly. */
    app.fail_all = true;
    w.theme_mode = IM_WINDOW_THEME_DARK;
    if (!im_window_open(&w, false) || !read_dwm_dark_attr(w.state->native, &val) || val != TRUE) {
        write_str("theme_mode: explicit DARK not applied when initial appearance read failed\n");
        if (w.state) im_window_close(&w);
        im_win_set_appearance_ops(NULL); return 1;
    }
    im_window_close(&w);
    app.fail_all = false;

    for (int fmode = 1; fmode <= 3; fmode++) {
        int fault_calls = 0;
        im_win_test_set_dwm_dark_fault(fmode, &fault_calls);
        w.theme_mode = IM_WINDOW_THEME_DARK;
        if (!im_window_open(&w, false) || w.last_error != IM_WINDOW_OK ||
            !im_window_set_theme_mode(&w, IM_WINDOW_THEME_LIGHT) || w.last_error != IM_WINDOW_OK ||
            fault_calls < 1) {
            write_str("theme_mode: injected DWM failure did not exercise boundary or degrade cleanly\n");
            im_win_test_set_dwm_dark_fault(0, NULL);
            if (w.state) im_window_close(&w);
            im_win_set_appearance_ops(NULL); return 1;
        }
        im_window_close(&w);
    }
    im_win_test_set_dwm_dark_fault(0, NULL);
    im_win_set_appearance_ops(NULL);

    /* 8. Real live Windows theme (no fake appearance ops): forced DARK vs forced LIGHT read-back
          and rendered non-client caption pixel comparison via PrintWindow. */
    im_appearance live_app;
    bool live_fb = false;
    if (!im_win_read_appearance_with_ops(NULL, &live_app, &live_fb)) {
        write_str("theme_mode: live Windows appearance read failed\n");
        return 1;
    }
    bool in_ci = GetEnvironmentVariableW(L"CI", NULL, 0) > 0 ||
                 GetEnvironmentVariableW(L"GITHUB_ACTIONS", NULL, 0) > 0;
    if (in_ci && live_app.palette.theme != IM_LIGHT) {
        write_str("theme_mode: live forced-dark visual proof in CI requires a confirmed IM_LIGHT Windows desktop\n");
        return 1;
    }
    if (live_app.palette.theme != IM_CONTRAST) {
        im_window w_light = {.title = L"LiveLight", .width = 240, .height = 140, .paint = tm_paint, .theme_mode = IM_WINDOW_THEME_LIGHT};
        im_window w_dark = {.title = L"LiveDark", .width = 240, .height = 140, .paint = tm_paint, .theme_mode = IM_WINDOW_THEME_DARK};
        if (!im_window_open(&w_light, true) || !im_window_open(&w_dark, true)) {
            write_str("theme_mode: open live light/dark comparison windows failed\n");
            if (w_dark.state) im_window_close(&w_dark);
            if (w_light.state) im_window_close(&w_light);
            return 1;
        }
        HWND hl = w_light.state->native;
        HWND hd = w_dark.state->native;
        for (int p = 0; p < 4; p++) {
            MSG pm;
            while (PeekMessageW(&pm, NULL, 0, 0, PM_REMOVE)) {
                TranslateMessage(&pm);
                DispatchMessageW(&pm);
            }
        }
        BOOL lv = TRUE, dv = FALSE;
        bool ok_live = read_dwm_dark_attr(hl, &lv) && lv == FALSE &&
                       read_dwm_dark_attr(hd, &dv) && dv == TRUE;
        /* Sample non-client title bar strip via PrintWindow (PW_RENDERFULLCONTENT = 2) when DWM renders it. */
        typedef BOOL (WINAPI *print_win_fn)(HWND, HDC, UINT);
        typedef HDC (WINAPI *get_dc_fn)(HWND);
        typedef int (WINAPI *rel_dc_fn)(HWND, HDC);
        typedef HDC (WINAPI *create_cdc_fn)(HDC);
        typedef HBITMAP (WINAPI *create_dib_fn)(HDC, const BITMAPINFO *, UINT, void **, HANDLE, DWORD);
        typedef HGDIOBJ (WINAPI *sel_obj_fn)(HDC, HGDIOBJ);
        typedef BOOL (WINAPI *del_obj_fn)(HGDIOBJ);
        typedef BOOL (WINAPI *del_dc_fn)(HDC);
        HMODULE u32_pw = LoadLibraryW(L"user32.dll");
        HMODULE g32_pw = LoadLibraryW(L"gdi32.dll");
        print_win_fn p_print_win = u32_pw ? (print_win_fn)(void *)GetProcAddress(u32_pw, "PrintWindow") : NULL;
        get_dc_fn p_get_dc = u32_pw ? (get_dc_fn)(void *)GetProcAddress(u32_pw, "GetDC") : NULL;
        rel_dc_fn p_rel_dc = u32_pw ? (rel_dc_fn)(void *)GetProcAddress(u32_pw, "ReleaseDC") : NULL;
        create_cdc_fn p_create_cdc = g32_pw ? (create_cdc_fn)(void *)GetProcAddress(g32_pw, "CreateCompatibleDC") : NULL;
        create_dib_fn p_create_dib = g32_pw ? (create_dib_fn)(void *)GetProcAddress(g32_pw, "CreateDIBSection") : NULL;
        sel_obj_fn p_sel_obj = g32_pw ? (sel_obj_fn)(void *)GetProcAddress(g32_pw, "SelectObject") : NULL;
        del_obj_fn p_del_obj = g32_pw ? (del_obj_fn)(void *)GetProcAddress(g32_pw, "DeleteObject") : NULL;
        del_dc_fn p_del_dc = g32_pw ? (del_dc_fn)(void *)GetProcAddress(g32_pw, "DeleteDC") : NULL;
        bool visual_checked = false;
        uint64_t light_luma = 0u, dark_luma = 0u;
        if (ok_live && p_print_win && p_get_dc && p_rel_dc && p_create_cdc && p_create_dib &&
            p_sel_obj && p_del_obj && p_del_dc) {
            HWND pair[2] = {hl, hd};
            uint64_t lumas[2] = {0u, 0u};
            bool both_ok = true;
            for (int k = 0; k < 2; k++) {
                RECT wr = {0}, cr = {0};
                POINT cp = {0, 0};
                if (!GetWindowRect(pair[k], &wr) || !GetClientRect(pair[k], &cr) || !ClientToScreen(pair[k], &cp)) {
                    both_ok = false; break;
                }
                int ww = wr.right - wr.left;
                int wh = wr.bottom - wr.top;
                int cap_h = cp.y - wr.top;
                if (ww < 120 || wh < 60 || cap_h < 12) {
                    both_ok = false; break;
                }
                HDC sdc = p_get_dc(NULL);
                HDC mdc = sdc ? p_create_cdc(sdc) : NULL;
                BITMAPINFO bi = {0};
                bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
                bi.bmiHeader.biWidth = ww;
                bi.bmiHeader.biHeight = -wh;
                bi.bmiHeader.biPlanes = 1;
                bi.bmiHeader.biBitCount = 32;
                bi.bmiHeader.biCompression = BI_RGB;
                uint32_t *bits = NULL;
                HBITMAP bmp = mdc ? p_create_dib(mdc, &bi, DIB_RGB_COLORS, (void **)&bits, NULL, 0) : NULL;
                if (bmp && bits) {
                    HGDIOBJ old = p_sel_obj(mdc, bmp);
                    BOOL pw_ok = p_print_win(pair[k], mdc, 2u);
                    if (!pw_ok) pw_ok = p_print_win(pair[k], mdc, 0u);
                    if (pw_ok) {
                        int x0 = ww / 3;
                        int x1 = (ww * 2) / 3;
                        int y0 = 4;
                        int y1 = cap_h - 4;
                        uint64_t sum = 0u, cnt = 0u;
                        for (int y = y0; y < y1; y++) {
                            for (int x = x0; x < x1; x++) {
                                uint32_t px = bits[y * ww + x];
                                uint64_t r = (px >> 16) & 0xFFu;
                                uint64_t g = (px >> 8) & 0xFFu;
                                uint64_t b = px & 0xFFu;
                                sum += (r * 299u + g * 587u + b * 114u) / 1000u;
                                cnt++;
                            }
                        }
                        if (cnt > 0u) lumas[k] = sum / cnt;
                        else both_ok = false;
                    } else {
                        both_ok = false;
                    }
                    p_sel_obj(mdc, old);
                    p_del_obj(bmp);
                } else {
                    both_ok = false;
                }
                if (mdc) p_del_dc(mdc);
                if (sdc) p_rel_dc(NULL, sdc);
            }
            if (both_ok) {
                light_luma = lumas[0];
                dark_luma = lumas[1];
                visual_checked = true;
            }
        }
        im_window_close(&w_dark);
        im_window_close(&w_light);
        if (!ok_live) {
            write_str("theme_mode: live Windows host forced light/dark readback mismatch\n");
            return 1;
        }
        if (!visual_checked || !(dark_luma < light_luma)) {
            write_str("theme_mode: live forced dark title bar caption not darker than forced light\n");
            return 1;
        }
        {
            char msg[96];
            size_t pos = 0u;
            const char *prefix = live_app.palette.theme == IM_LIGHT
                ? "theme_mode: live system=LIGHT light_luma="
                : "theme_mode: live system=DARK light_luma=";
            while (prefix[pos] && pos < sizeof(msg) - 1u) { msg[pos] = prefix[pos]; pos++; }
            uint64_t vals[2] = {light_luma, dark_luma};
            const char *sep = " dark_luma=";
            for (int v = 0; v < 2; v++) {
                if (v == 1) {
                    for (size_t s = 0u; sep[s] && pos < sizeof(msg) - 1u; s++) msg[pos++] = sep[s];
                }
                char dig[24];
                int dn = 0;
                uint64_t x = vals[v];
                do { dig[dn++] = (char)('0' + (x % 10u)); x /= 10u; } while (x > 0u && dn < 23);
                while (dn > 0 && pos < sizeof(msg) - 1u) msg[pos++] = dig[--dn];
            }
            if (pos < sizeof(msg) - 2u) msg[pos++] = '\n';
            msg[pos] = '\0';
            write_str(msg);
        }
    }
    return 0;
}

typedef struct mb_rec {
    int count;
    int down_count;
    int up_count;
    int move_count;
    int cancel_count;
    int wheel_count;
    int leave_count;
    bool recapture_on_up;
    bool transfer_capture_on_up;
    bool close_on_up;
    HWND self_hwnd;
    HWND transfer_hwnd;
    im_event last;
} mb_rec;

static void mb_paint(im_window *w, im_canvas *c) {
    (void)w;
    if (c && c->pixels && c->width > 0 && c->height > 0) c->pixels[0] = 0x00112233u;
}

static bool mb_event(im_window *w, const im_event *ev) {
    mb_rec *r = (mb_rec *)w->user;
    if (!r || !ev) return false;
    r->count++;
    r->last = *ev;
    if (ev->kind == IM_POINTER_DOWN) r->down_count++;
    else if (ev->kind == IM_POINTER_UP) {
        r->up_count++;
        if (r->recapture_on_up && r->self_hwnd) {
            r->recapture_on_up = false;
            SendMessageW(r->self_hwnd, WM_RBUTTONDOWN, MK_RBUTTON, MAKELPARAM(20, 20));
        } else if (r->transfer_capture_on_up && r->transfer_hwnd) {
            r->transfer_capture_on_up = false;
            SetCapture(r->transfer_hwnd);
        } else if (r->close_on_up) {
            r->close_on_up = false;
            im_window_close(w);
        }
    }
    else if (ev->kind == IM_POINTER_MOVE) r->move_count++;
    else if (ev->kind == IM_POINTER_CANCEL) r->cancel_count++;
    else if (ev->kind == IM_POINTER_WHEEL) r->wheel_count++;
    else if (ev->kind == IM_POINTER_LEAVE) r->leave_count++;
    return true;
}

static int test_mouse_buttons_and_double_click(void) {
    mb_rec r1 = {0}, r2 = {0};
    im_window w1 = {.title = L"MB1", .width = 200, .height = 140, .user = &r1, .paint = mb_paint, .event = mb_event};
    im_window w2 = {.title = L"MB2", .width = 200, .height = 140, .user = &r2, .paint = mb_paint, .event = mb_event};
    if (!im_window_open(&w1, true) || !im_window_open(&w2, false)) {
        write_str("mouse_buttons: open failed\n");
        if (w2.state) im_window_close(&w2);
        if (w1.state) im_window_close(&w1);
        return 1;
    }
    HWND h1 = w1.state->native;
    HWND h2 = w2.state->native;

    /* 1. Verify CS_DBLCLKS is registered on the window class. */
    typedef ULONG_PTR (WINAPI *get_cls_long_fn)(HWND, int);
    HMODULE u32 = LoadLibraryW(L"user32.dll");
    get_cls_long_fn gcl = u32 ? (get_cls_long_fn)(void *)GetProcAddress(u32, "GetClassLongPtrW") : NULL;
    if (!gcl || (gcl(h1, GCL_STYLE) & CS_DBLCLKS) == 0u) {
        write_str("mouse_buttons: window class missing CS_DBLCLKS\n");
        im_window_close(&w2); im_window_close(&w1); return 1;
    }

    /* 2. Single click + double click for primary, secondary, middle; no is_double_click leak on move/up. */
    struct {
        UINT down_msg, dbl_msg, up_msg;
        WPARAM wdown;
        im_mouse_button btn;
        uint32_t mask;
    } cases[3] = {
        {WM_LBUTTONDOWN, WM_LBUTTONDBLCLK, WM_LBUTTONUP, MK_LBUTTON, IM_MOUSE_BUTTON_PRIMARY, IM_MOUSE_BUTTON_MASK_PRIMARY},
        {WM_RBUTTONDOWN, WM_RBUTTONDBLCLK, WM_RBUTTONUP, MK_RBUTTON, IM_MOUSE_BUTTON_SECONDARY, IM_MOUSE_BUTTON_MASK_SECONDARY},
        {WM_MBUTTONDOWN, WM_MBUTTONDBLCLK, WM_MBUTTONUP, MK_MBUTTON, IM_MOUSE_BUTTON_MIDDLE, IM_MOUSE_BUTTON_MASK_MIDDLE},
    };
    for (int i = 0; i < 3; i++) {
        SendMessageW(h1, cases[i].down_msg, cases[i].wdown, MAKELPARAM(20, 20));
        if (r1.last.kind != IM_POINTER_DOWN || r1.last.mouse_button != cases[i].btn ||
            r1.last.mouse_buttons != cases[i].mask || r1.last.is_double_click || GetCapture() != h1) {
            write_str("mouse_buttons: single down mismatch\n");
            im_window_close(&w2); im_window_close(&w1); return 1;
        }
        SendMessageW(h1, cases[i].up_msg, 0, MAKELPARAM(20, 20));
        if (r1.last.kind != IM_POINTER_UP || r1.last.mouse_button != cases[i].btn ||
            r1.last.mouse_buttons != 0u || r1.last.is_double_click || GetCapture() != NULL) {
            write_str("mouse_buttons: single up mismatch\n");
            im_window_close(&w2); im_window_close(&w1); return 1;
        }
        SendMessageW(h1, cases[i].dbl_msg, cases[i].wdown, MAKELPARAM(20, 20));
        if (r1.last.kind != IM_POINTER_DOWN || r1.last.mouse_button != cases[i].btn ||
            r1.last.mouse_buttons != cases[i].mask || !r1.last.is_double_click || GetCapture() != h1) {
            write_str("mouse_buttons: double-click down mismatch\n");
            im_window_close(&w2); im_window_close(&w1); return 1;
        }
        SendMessageW(h1, WM_MOUSEMOVE, cases[i].wdown, MAKELPARAM(25, 25));
        if (r1.last.kind != IM_POINTER_MOVE || r1.last.mouse_button != IM_MOUSE_BUTTON_NONE ||
            r1.last.mouse_buttons != cases[i].mask || r1.last.is_double_click) {
            write_str("mouse_buttons: move after dblclk leaked flag or wrong mask\n");
            im_window_close(&w2); im_window_close(&w1); return 1;
        }
        SendMessageW(h1, cases[i].up_msg, 0, MAKELPARAM(25, 25));
        if (r1.last.kind != IM_POINTER_UP || r1.last.mouse_button != cases[i].btn ||
            r1.last.mouse_buttons != 0u || r1.last.is_double_click || GetCapture() != NULL) {
            write_str("mouse_buttons: up after dblclk mismatch\n");
            im_window_close(&w2); im_window_close(&w1); return 1;
        }
    }

    /* 3. Simultaneous chords: all 4 L/R press x release permutations + 3-button L+M+R overlap. */
    struct {
        UINT d1, d2, u1, u2;
        uint32_t m1, m2, mu1;
        im_mouse_button b1, b2, bu1, bu2;
    } chords[4] = {
        {WM_LBUTTONDOWN, WM_RBUTTONDOWN, WM_LBUTTONUP, WM_RBUTTONUP,
         IM_MOUSE_BUTTON_MASK_PRIMARY, IM_MOUSE_BUTTON_MASK_PRIMARY | IM_MOUSE_BUTTON_MASK_SECONDARY, IM_MOUSE_BUTTON_MASK_SECONDARY,
         IM_MOUSE_BUTTON_PRIMARY, IM_MOUSE_BUTTON_SECONDARY, IM_MOUSE_BUTTON_PRIMARY, IM_MOUSE_BUTTON_SECONDARY},
        {WM_LBUTTONDOWN, WM_RBUTTONDOWN, WM_RBUTTONUP, WM_LBUTTONUP,
         IM_MOUSE_BUTTON_MASK_PRIMARY, IM_MOUSE_BUTTON_MASK_PRIMARY | IM_MOUSE_BUTTON_MASK_SECONDARY, IM_MOUSE_BUTTON_MASK_PRIMARY,
         IM_MOUSE_BUTTON_PRIMARY, IM_MOUSE_BUTTON_SECONDARY, IM_MOUSE_BUTTON_SECONDARY, IM_MOUSE_BUTTON_PRIMARY},
        {WM_RBUTTONDOWN, WM_LBUTTONDOWN, WM_LBUTTONUP, WM_RBUTTONUP,
         IM_MOUSE_BUTTON_MASK_SECONDARY, IM_MOUSE_BUTTON_MASK_PRIMARY | IM_MOUSE_BUTTON_MASK_SECONDARY, IM_MOUSE_BUTTON_MASK_SECONDARY,
         IM_MOUSE_BUTTON_SECONDARY, IM_MOUSE_BUTTON_PRIMARY, IM_MOUSE_BUTTON_PRIMARY, IM_MOUSE_BUTTON_SECONDARY},
        {WM_RBUTTONDOWN, WM_LBUTTONDOWN, WM_RBUTTONUP, WM_LBUTTONUP,
         IM_MOUSE_BUTTON_MASK_SECONDARY, IM_MOUSE_BUTTON_MASK_PRIMARY | IM_MOUSE_BUTTON_MASK_SECONDARY, IM_MOUSE_BUTTON_MASK_PRIMARY,
         IM_MOUSE_BUTTON_SECONDARY, IM_MOUSE_BUTTON_PRIMARY, IM_MOUSE_BUTTON_SECONDARY, IM_MOUSE_BUTTON_PRIMARY},
    };
    for (int i = 0; i < 4; i++) {
        SendMessageW(h1, chords[i].d1, 0, MAKELPARAM(30, 30));
        if (r1.last.mouse_button != chords[i].b1 || r1.last.mouse_buttons != chords[i].m1 || GetCapture() != h1) {
            write_str("mouse_buttons: chord d1 mismatch\n");
            im_window_close(&w2); im_window_close(&w1); return 1;
        }
        SendMessageW(h1, chords[i].d2, 0, MAKELPARAM(30, 30));
        if (r1.last.mouse_button != chords[i].b2 || r1.last.mouse_buttons != chords[i].m2 || GetCapture() != h1) {
            write_str("mouse_buttons: chord d2 mismatch\n");
            im_window_close(&w2); im_window_close(&w1); return 1;
        }
        SendMessageW(h1, chords[i].u1, 0, MAKELPARAM(30, 30));
        if (r1.last.mouse_button != chords[i].bu1 || r1.last.mouse_buttons != chords[i].mu1 || GetCapture() != h1) {
            write_str("mouse_buttons: chord u1 released capture prematurely or wrong mask\n");
            im_window_close(&w2); im_window_close(&w1); return 1;
        }
        SendMessageW(h1, chords[i].u2, 0, MAKELPARAM(30, 30));
        if (r1.last.mouse_button != chords[i].bu2 || r1.last.mouse_buttons != 0u || GetCapture() != NULL) {
            write_str("mouse_buttons: chord u2 did not release capture or wrong mask\n");
            im_window_close(&w2); im_window_close(&w1); return 1;
        }
    }

    /* 3-button L+M+R chord. */
    SendMessageW(h1, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(30, 30));
    SendMessageW(h1, WM_MBUTTONDOWN, MK_LBUTTON | MK_MBUTTON, MAKELPARAM(30, 30));
    SendMessageW(h1, WM_RBUTTONDOWN, MK_LBUTTON | MK_MBUTTON | MK_RBUTTON, MAKELPARAM(30, 30));
    if (r1.last.mouse_buttons != (IM_MOUSE_BUTTON_MASK_PRIMARY | IM_MOUSE_BUTTON_MASK_MIDDLE | IM_MOUSE_BUTTON_MASK_SECONDARY) ||
        GetCapture() != h1) {
        write_str("mouse_buttons: 3-button chord mask failed\n");
        im_window_close(&w2); im_window_close(&w1); return 1;
    }
    SendMessageW(h1, WM_MBUTTONUP, MK_LBUTTON | MK_RBUTTON, MAKELPARAM(30, 30));
    if (r1.last.mouse_buttons != (IM_MOUSE_BUTTON_MASK_PRIMARY | IM_MOUSE_BUTTON_MASK_SECONDARY) || GetCapture() != h1) {
        write_str("mouse_buttons: 3-button M-up failed\n");
        im_window_close(&w2); im_window_close(&w1); return 1;
    }
    SendMessageW(h1, WM_LBUTTONUP, MK_RBUTTON, MAKELPARAM(30, 30));
    if (r1.last.mouse_buttons != IM_MOUSE_BUTTON_MASK_SECONDARY || GetCapture() != h1) {
        write_str("mouse_buttons: 3-button L-up failed\n");
        im_window_close(&w2); im_window_close(&w1); return 1;
    }
    SendMessageW(h1, WM_RBUTTONUP, 0, MAKELPARAM(30, 30));
    if (r1.last.mouse_buttons != 0u || GetCapture() != NULL) {
        write_str("mouse_buttons: 3-button R-up failed\n");
        im_window_close(&w2); im_window_close(&w1); return 1;
    }

    /* 4. Unexpected WM_CAPTURECHANGED during chord clears w1, drains stale releases, and preserves w2's capture. */
    SendMessageW(h1, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(30, 30));
    SendMessageW(h1, WM_RBUTTONDOWN, MK_LBUTTON | MK_RBUTTON, MAKELPARAM(30, 30));
    PostMessageW(h1, WM_RBUTTONUP, 0, MAKELPARAM(30, 30));
    PostMessageW(h1, WM_LBUTTONUP, 0, MAKELPARAM(30, 30));
    PostMessageW(h1, WM_RBUTTONDOWN, MK_RBUTTON, MAKELPARAM(35, 35));
    PostMessageW(h1, WM_RBUTTONUP, 0, MAKELPARAM(35, 35));
    int cancels_before = r1.cancel_count;
    int ups_pre_loss = r1.up_count;
    int downs_pre_loss = r1.down_count;
    SetCapture(h2);
    if (r1.cancel_count != cancels_before + 1 || r1.last.kind != IM_POINTER_CANCEL ||
        r1.last.mouse_buttons != 0u || w1.state->held_mouse_buttons != 0u || GetCapture() != h2) {
        write_str("mouse_buttons: unexpected capture loss corrupted state or released successor capture\n");
        ReleaseCapture();
        im_window_close(&w2); im_window_close(&w1); return 1;
    }
    ReleaseCapture();
    {
        MSG ml;
        while (PeekMessageW(&ml, h1, WM_LBUTTONDOWN, WM_MBUTTONDBLCLK, PM_REMOVE)) {
            DispatchMessageW(&ml);
        }
    }
    if (r1.down_count != downs_pre_loss + 1 || r1.up_count != ups_pre_loss + 1 ||
        r1.last.mouse_button != IM_MOUSE_BUTTON_SECONDARY) {
        write_str("mouse_buttons: unexpected capture loss did not drain stale releases or lost fresh click\n");
        im_window_close(&w2); im_window_close(&w1); return 1;
    }

    /* Mixed-button unmatched release + callback recapture + callback capture transfer + outside-release pointer leave. */
    int ups_before_unmatched = r1.up_count;
    r1.last = (im_event){0};
    SendMessageW(h1, WM_RBUTTONUP, 0, MAKELPARAM(20, 20));
    if (r1.up_count != ups_before_unmatched + 1 || r1.last.kind != IM_POINTER_UP ||
        r1.last.mouse_button != IM_MOUSE_BUTTON_SECONDARY || r1.last.mouse_buttons != 0u ||
        GetCapture() != NULL) {
        write_str("mouse_buttons: unmatched secondary release failed\n");
        im_window_close(&w2); im_window_close(&w1); return 1;
    }
    r1.self_hwnd = h1;
    r1.recapture_on_up = true;
    SendMessageW(h1, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(20, 20));
    SendMessageW(h1, WM_LBUTTONUP, 0, MAKELPARAM(20, 20));
    if (GetCapture() != h1 || w1.state->held_mouse_buttons != IM_MOUSE_BUTTON_MASK_SECONDARY) {
        write_str("mouse_buttons: callback recapture during L-up was prematurely released\n");
        im_window_close(&w2); im_window_close(&w1); return 1;
    }
    SendMessageW(h1, WM_RBUTTONUP, 0, MAKELPARAM(20, 20));
    if (GetCapture() != NULL || w1.state->held_mouse_buttons != 0u) {
        write_str("mouse_buttons: release after callback recapture failed\n");
        im_window_close(&w2); im_window_close(&w1); return 1;
    }
    /* Callback transfers capture to h2 during intermediate primary release of a chord: h2 must retain capture. */
    r1.transfer_hwnd = h2;
    r1.transfer_capture_on_up = true;
    SendMessageW(h1, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(20, 20));
    SendMessageW(h1, WM_RBUTTONDOWN, MK_LBUTTON | MK_RBUTTON, MAKELPARAM(20, 20));
    SendMessageW(h1, WM_LBUTTONUP, MK_RBUTTON, MAKELPARAM(20, 20));
    if (GetCapture() != h2) {
        write_str("mouse_buttons: callback capture transfer during mixed chord release was lost\n");
        ReleaseCapture();
        im_window_close(&w2); im_window_close(&w1); return 1;
    }
    ReleaseCapture();
    /* Outside-client chord release: intermediate release suppresses IM_POINTER_LEAVE; final release emits it once. */
    SendMessageW(h1, WM_MOUSEMOVE, 0, MAKELPARAM(20, 20));
    int leaves_before = r1.leave_count;
    SendMessageW(h1, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(20, 20));
    SendMessageW(h1, WM_RBUTTONDOWN, MK_LBUTTON | MK_RBUTTON, MAKELPARAM(20, 20));
    SendMessageW(h1, WM_LBUTTONUP, MK_RBUTTON, MAKELPARAM(-25, -25));
    if (r1.leave_count != leaves_before || GetCapture() != h1) {
        write_str("mouse_buttons: intermediate outside-client chord release prematurely emitted leave\n");
        ReleaseCapture();
        im_window_close(&w2); im_window_close(&w1); return 1;
    }
    SendMessageW(h1, WM_RBUTTONUP, 0, MAKELPARAM(-25, -25));
    if (r1.leave_count != leaves_before + 1 || GetCapture() != NULL) {
        write_str("mouse_buttons: final outside-client chord release did not emit IM_POINTER_LEAVE\n");
        im_window_close(&w2); im_window_close(&w1); return 1;
    }

    /* 5. Explicit im_window_cancel_capture on chord: rollback on failure + multi-button stale-up drain. */
    SendMessageW(h1, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(30, 30));
    SendMessageW(h1, WM_RBUTTONDOWN, MK_LBUTTON | MK_RBUTTON, MAKELPARAM(30, 30));
    im_win_test_set_cancel_capture_faults(true, false);
    cancels_before = r1.cancel_count;
    if (im_window_cancel_capture(&w1) ||
        w1.state->held_mouse_buttons != (IM_MOUSE_BUTTON_MASK_PRIMARY | IM_MOUSE_BUTTON_MASK_SECONDARY) ||
        GetCapture() != h1 || r1.cancel_count != cancels_before) {
        write_str("mouse_buttons: failed cancel_capture corrupted chord mask or emitted cancel\n");
        im_win_test_set_cancel_capture_faults(false, false);
        im_window_close(&w2); im_window_close(&w1); return 1;
    }
    im_win_test_set_cancel_capture_faults(false, false);

    PostMessageW(h1, WM_RBUTTONUP, 0, MAKELPARAM(30, 30));
    PostMessageW(h1, WM_MBUTTONUP, 0, MAKELPARAM(30, 30));
    PostMessageW(h1, WM_LBUTTONUP, 0, MAKELPARAM(30, 30));
    PostMessageW(h1, WM_RBUTTONDOWN, MK_RBUTTON, MAKELPARAM(40, 40));
    PostMessageW(h1, WM_RBUTTONUP, 0, MAKELPARAM(40, 40));
    if (!im_window_cancel_capture(&w1) || w1.state->held_mouse_buttons != 0u ||
        GetCapture() != NULL || r1.cancel_count != cancels_before) {
        write_str("mouse_buttons: cancel_capture on chord failed\n");
        im_window_close(&w2); im_window_close(&w1); return 1;
    }
    int downs_before = r1.down_count, ups_before = r1.up_count;
    MSG m;
    while (PeekMessageW(&m, h1, WM_LBUTTONDOWN, WM_MBUTTONDBLCLK, PM_REMOVE)) {
        DispatchMessageW(&m);
    }
    if (r1.down_count != downs_before + 1 || r1.up_count != ups_before + 1 ||
        r1.last.mouse_button != IM_MOUSE_BUTTON_SECONDARY) {
        write_str("mouse_buttons: multi-button stale-up drain did not preserve fresh right click\n");
        im_window_close(&w2); im_window_close(&w1); return 1;
    }

    /* 6. Touch/pen-synthesized mouse message filtering (MI_WP_SIGNATURE) + near-miss + genuine mouse. */
    SendMessageW(h1, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(15, 15));
    int count_before = r1.count;
    LPARAM synth_vals[3] = {(LPARAM)0xFF515780u, (LPARAM)0xFF515700u, (LPARAM)0xFF5157A5u};
    for (int i = 0; i < 3; i++) {
        im_win_test_set_message_extra_info(true, synth_vals[i]);
        SendMessageW(h1, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(16, 16));
        SendMessageW(h1, WM_RBUTTONDOWN, MK_LBUTTON | MK_RBUTTON, MAKELPARAM(16, 16));
        SendMessageW(h1, WM_LBUTTONDBLCLK, MK_LBUTTON, MAKELPARAM(16, 16));
        SendMessageW(h1, WM_LBUTTONUP, 0, MAKELPARAM(16, 16));
        SendMessageW(h1, WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), MAKELPARAM(16, 16));
    }
    if (r1.count != count_before || w1.state->held_mouse_buttons != IM_MOUSE_BUTTON_MASK_PRIMARY || GetCapture() != h1) {
        write_str("mouse_buttons: synthesized touch/pen mouse message was not filtered\n");
        im_win_test_set_message_extra_info(false, 0);
        im_window_close(&w2); im_window_close(&w1); return 1;
    }
    /* Near-miss signature must NOT be filtered. */
    im_win_test_set_message_extra_info(true, (LPARAM)0xFF515600u);
    SendMessageW(h1, WM_LBUTTONUP, 0, MAKELPARAM(15, 15));
    im_win_test_set_message_extra_info(false, 0);
    if (r1.count != count_before + 1 || r1.last.kind != IM_POINTER_UP || GetCapture() != NULL) {
        write_str("mouse_buttons: near-miss extra info signature was wrongly filtered\n");
        im_window_close(&w2); im_window_close(&w1); return 1;
    }

    /* Round 1 #4: cross-window synthesized press on h1 while h2 owns capture must not steal capture. */
    SendMessageW(h2, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(12, 12));
    int c1_before = r1.count, c2_before = r2.count;
    im_win_test_set_message_extra_info(true, (LPARAM)0xFF515780u);
    SendMessageW(h1, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(10, 10));
    SendMessageW(h1, WM_RBUTTONDOWN, MK_RBUTTON, MAKELPARAM(10, 10));
    SendMessageW(h1, WM_MBUTTONDOWN, MK_MBUTTON, MAKELPARAM(10, 10));
    im_win_test_set_message_extra_info(false, 0);
    if (GetCapture() != h2 || w2.state->held_mouse_buttons != IM_MOUSE_BUTTON_MASK_PRIMARY ||
        w1.state->held_mouse_buttons != 0u || r1.count != c1_before || r2.count != c2_before) {
        write_str("mouse_buttons: synthesized press on sibling stole capture or mutated state\n");
        SendMessageW(h2, WM_LBUTTONUP, 0, MAKELPARAM(12, 12));
        im_window_close(&w2); im_window_close(&w1); return 1;
    }
    SendMessageW(h2, WM_LBUTTONUP, 0, MAKELPARAM(12, 12));

    /* Callback close during secondary release must close cleanly without crashing or touching capture. */
    r2.close_on_up = true;
    SendMessageW(h2, WM_RBUTTONDOWN, MK_RBUTTON, MAKELPARAM(10, 10));
    SendMessageW(h2, WM_RBUTTONUP, 0, MAKELPARAM(10, 10));
    if (w2.state != NULL) {
        write_str("mouse_buttons: callback close on secondary release did not finish teardown\n");
        im_window_close(&w2); im_window_close(&w1); return 1;
    }

    /* 7. im_win_event_to_input adapter compatibility: secondary and middle do NOT activate controls. */
    im_input_event inp;
    im_event ev_sec_dn = {.kind = IM_POINTER_DOWN, .pointer_kind = IM_POINTER_KIND_MOUSE, .mouse_button = IM_MOUSE_BUTTON_SECONDARY};
    im_event ev_sec_up = {.kind = IM_POINTER_UP, .pointer_kind = IM_POINTER_KIND_MOUSE, .mouse_button = IM_MOUSE_BUTTON_SECONDARY};
    im_event ev_mid_dn = {.kind = IM_POINTER_DOWN, .pointer_kind = IM_POINTER_KIND_MOUSE, .mouse_button = IM_MOUSE_BUTTON_MIDDLE};
    im_event ev_mid_up = {.kind = IM_POINTER_UP, .pointer_kind = IM_POINTER_KIND_MOUSE, .mouse_button = IM_MOUSE_BUTTON_MIDDLE};
    im_event ev_pri_dn = {.kind = IM_POINTER_DOWN, .pointer_kind = IM_POINTER_KIND_MOUSE, .mouse_button = IM_MOUSE_BUTTON_PRIMARY};
    im_event ev_leg_dn = {.kind = IM_POINTER_DOWN, .pointer_kind = IM_POINTER_KIND_MOUSE};
    if (im_win_event_to_input(&ev_sec_dn, &inp) || im_win_event_to_input(&ev_sec_up, &inp) ||
        im_win_event_to_input(&ev_mid_dn, &inp) || im_win_event_to_input(&ev_mid_up, &inp) ||
        !im_win_event_to_input(&ev_pri_dn, &inp) || inp.kind != IM_INPUT_POINTER_DOWN ||
        !im_win_event_to_input(&ev_leg_dn, &inp) || inp.kind != IM_INPUT_POINTER_DOWN) {
        write_str("mouse_buttons: im_win_event_to_input failed primary-only compatibility\n");
        im_window_close(&w2); im_window_close(&w1); return 1;
    }

    ev_sec_up.x = 52;
    ev_sec_up.y = 43;
    im_event apps = {.kind=IM_KEY_DOWN, .key=VK_APPS};
    im_event shift_f10 = {.kind=IM_KEY_DOWN, .key=VK_F10, .mods=IM_INPUT_MOD_SHIFT};
    im_event touch = {.kind=IM_TOUCH_DOWN, .pointer_id=7, .timestamp_ms=120};
    im_event far_touch = {.kind=IM_TOUCH_DOWN, .x=32768, .y=22};
    im_event far_mouse = {.kind=IM_POINTER_MOVE, .x=0, .y=-32769};
    if (im_win_event_to_menu_input(&far_touch, &inp) || im_win_event_to_menu_input(&far_mouse, &inp) ||
        !im_win_event_to_menu_input(&ev_sec_dn, &inp) || inp.kind != IM_INPUT_SECONDARY_DOWN ||
        !im_win_event_to_menu_input(&ev_sec_up, &inp) || inp.kind != IM_INPUT_SECONDARY_UP ||
        inp.dev_x != 52*IM_ONE || inp.dev_y != 43*IM_ONE ||
        im_win_event_to_menu_input(&ev_mid_dn, &inp) ||
        !im_win_event_to_menu_input(&apps, &inp) || inp.kind != IM_INPUT_KEY_DOWN || inp.key != VK_APPS ||
        !im_win_event_to_menu_input(&shift_f10, &inp) || inp.key != VK_F10 || !(inp.mods & IM_INPUT_MOD_SHIFT) ||
        !im_win_event_to_menu_input(&touch, &inp) || inp.device != IM_DEVICE_TOUCH ||
        inp.pointer_id != 7 || inp.timestamp_ms != 120) {
        write_str("mouse_buttons: menu input translation failed\n");
        im_window_close(&w1); return 1;
    }

    if (w2.state) im_window_close(&w2);
    im_window_close(&w1);
    return 0;
}

typedef struct kr_rec {
    int count;
    im_event events[32];
} kr_rec;

static bool kr_on_event(im_window *w, const im_event *ev) {
    kr_rec *r = (kr_rec *)w->user;
    if (r && ev && (ev->kind == IM_KEY_DOWN || ev->kind == IM_KEY_UP) && r->count < 32) {
        r->events[r->count++] = *ev;
        return true;
    }
    return false;
}

static int test_key_repeat_delivery(void) {
    kr_rec rec = {0};
    im_window w = {.title = L"KeyRepeat", .width = 200, .height = 120, .paint = tm_paint, .event = kr_on_event, .user = &rec};
    if (!im_window_open(&w, false)) {
        write_str("key_repeat: open failed\n");
        return 1;
    }
    HWND h = w.state->native;
    const WPARAM keys[4] = { (WPARAM)'F', VK_F2, VK_SPACE, VK_RETURN };
    const LPARAM l_fresh = (LPARAM)0x00000001L;
    const LPARAM l_repeat = (LPARAM)(0x00000001L | (1L << 30));
    const LPARAM l_sys_fresh = (LPARAM)(0x00000001L | (1L << 29));
    const LPARAM l_sys_repeat = (LPARAM)(0x00000001L | (1L << 29) | (1L << 30));
    const LPARAM l_up = (LPARAM)(0x00000001L | (1L << 30) | (1L << 31));

    for (int i = 0; i < 4; i++) {
        rec.count = 0;
        SendMessageW(h, WM_KEYDOWN, keys[i], l_fresh);
        SendMessageW(h, WM_KEYDOWN, keys[i], l_repeat);
        /* Focus loss and regain while key stays held -> next message has bit 30 set. */
        SendMessageW(h, WM_KILLFOCUS, 0, 0);
        SendMessageW(h, WM_SETFOCUS, 0, 0);
        SendMessageW(h, WM_KEYDOWN, keys[i], l_repeat);
        /* Focus loss, key released elsewhere, regain -> fresh press has bit 30 clear. */
        SendMessageW(h, WM_KILLFOCUS, 0, 0);
        SendMessageW(h, WM_SETFOCUS, 0, 0);
        SendMessageW(h, WM_KEYDOWN, keys[i], l_fresh);
        SendMessageW(h, WM_KEYUP, keys[i], l_up);
        if (rec.count != 5 ||
            rec.events[0].kind != IM_KEY_DOWN || rec.events[0].key != (int)keys[i] || rec.events[0].key_repeat != false ||
            rec.events[1].kind != IM_KEY_DOWN || rec.events[1].key != (int)keys[i] || rec.events[1].key_repeat != true ||
            rec.events[2].kind != IM_KEY_DOWN || rec.events[2].key != (int)keys[i] || rec.events[2].key_repeat != true ||
            rec.events[3].kind != IM_KEY_DOWN || rec.events[3].key != (int)keys[i] || rec.events[3].key_repeat != false ||
            rec.events[4].kind != IM_KEY_UP   || rec.events[4].key != (int)keys[i] || rec.events[4].key_repeat != false) {
            write_str("key_repeat: WM_KEYDOWN/WM_KEYUP focus-change repeat mismatch\n");
            im_window_close(&w);
            return 1;
        }
    }

    rec.count = 0;
    SendMessageW(h, WM_SYSKEYDOWN, VK_F2, l_sys_fresh);
    SendMessageW(h, WM_SYSKEYDOWN, VK_F2, l_sys_repeat);
    SendMessageW(h, WM_SYSKEYUP, VK_F2, l_up | (1L << 29));
    if (rec.count != 3 ||
        rec.events[0].kind != IM_KEY_DOWN || rec.events[0].key_repeat != false || (rec.events[0].mods & IM_MOD_ALT) == 0 ||
        rec.events[1].kind != IM_KEY_DOWN || rec.events[1].key_repeat != true  || (rec.events[1].mods & IM_MOD_ALT) == 0 ||
        rec.events[2].kind != IM_KEY_UP   || rec.events[2].key_repeat != false || (rec.events[2].mods & IM_MOD_ALT) == 0) {
        write_str("key_repeat: WM_SYSKEYDOWN/WM_SYSKEYUP repeat mismatch\n");
        im_window_close(&w);
        return 1;
    }

    im_input_event inp;
    im_event e_fresh = {.kind = IM_KEY_DOWN, .key = (int)'F', .key_repeat = false};
    im_event e_rep = {.kind = IM_KEY_DOWN, .key = (int)'F', .key_repeat = true};
    im_event e_up = {.kind = IM_KEY_UP, .key = (int)'F', .key_repeat = true};
    if (!im_win_event_to_input(&e_fresh, &inp) || inp.kind != IM_INPUT_KEY_DOWN || inp.key_repeat != false ||
        !im_win_event_to_input(&e_rep, &inp)   || inp.kind != IM_INPUT_KEY_DOWN || inp.key_repeat != true ||
        !im_win_event_to_input(&e_up, &inp)    || inp.kind != IM_INPUT_KEY_UP   || inp.key_repeat != false) {
        write_str("key_repeat: im_win_event_to_input translation mismatch\n");
        im_window_close(&w);
        return 1;
    }

    im_window_close(&w);
    return 0;
}

typedef struct ms_rec {
    im_event events[64];
    int count;
    int popup_events;
    int popup_dismisses;
    bool close_on_min;
    bool close_on_sess;
    bool restore_on_dismiss;
    bool unlock_on_dismiss;
    bool restore_on_theme;
    bool unlock_on_theme;
    HWND target_hwnd;
} ms_rec;

static bool ms_on_event(im_window *w, const im_event *ev) {
    ms_rec *r = (ms_rec *)w->user;
    if (!r || !ev) return false;
    if (r->count < 64) r->events[r->count++] = *ev;
    if (r->restore_on_theme && ev->kind == IM_THEME_CHANGED && r->target_hwnd) {
        r->restore_on_theme = false;
        SendMessageW(r->target_hwnd, WM_SIZE, SIZE_RESTORED, MAKELPARAM(200, 120));
    }
    if (r->unlock_on_theme && ev->kind == IM_THEME_CHANGED && r->target_hwnd) {
        r->unlock_on_theme = false;
        SendMessageW(r->target_hwnd, 0x02B1u, 0x8u, 0);
    }
    if (r->close_on_min && ev->kind == IM_WINDOW_MINIMIZED_CHANGED) {
        r->close_on_min = false;
        im_window_close(w);
    }
    if (r->close_on_sess && ev->kind == IM_SESSION_LOCK_CHANGED) {
        r->close_on_sess = false;
        im_window_close(w);
    }
    return false;
}

static bool ms_popup_event(im_popup_handle handle, void *user, const im_event *ev) {
    (void)handle;
    ms_rec *r = (ms_rec *)user;
    if (r && ev && (ev->kind == IM_WINDOW_MINIMIZED_CHANGED || ev->kind == IM_SESSION_LOCK_CHANGED)) {
        r->popup_events++;
    }
    return false;
}

static void ms_popup_dismiss(im_popup_handle handle, void *user) {
    (void)handle;
    ms_rec *r = (ms_rec *)user;
    if (!r) return;
    r->popup_dismisses++;
    if (r->restore_on_dismiss && r->target_hwnd) {
        r->restore_on_dismiss = false;
        SendMessageW(r->target_hwnd, WM_SIZE, SIZE_RESTORED, MAKELPARAM(200, 120));
    }
    if (r->unlock_on_dismiss && r->target_hwnd) {
        r->unlock_on_dismiss = false;
        SendMessageW(r->target_hwnd, 0x02B1u, 0x8u, 0);
    }
}

static void ms_before_show_minimize(im_window *window, HWND hwnd, void *user) {
    (void)window;
    (void)user;
    ShowWindow(hwnd, SW_SHOWMINNOACTIVE);
}

static int ms_count_kind(const ms_rec *r, im_event_kind kind) {
    int c = 0;
    for (int i = 0; i < r->count; i++) {
        if (r->events[i].kind == kind) c++;
    }
    return c;
}

static int test_minimize_and_session_lock_events(void) {
    /* 1. Real Windows WTS registration on open and single unregister on normal close. */
    im_win_test_set_wts_fault(0, 0, 0u);
    im_win_test_reset_wts_stats();
    ms_rec rec = {0};
    im_window w = {.title = L"MinSess1", .width = 200, .height = 120, .paint = tm_paint, .event = ms_on_event, .user = &rec};
    if (!im_window_open(&w, true)) {
        write_str("min_sess: open 1 failed\n");
        return 1;
    }
    HWND h = w.state->native;
    im_win_wts_stats st = {0};
    im_win_test_get_wts_stats(&st);
    if (!im_win_test_is_wts_registered(&w) || st.register_calls != 1 || st.register_ok != 1 ||
        st.last_register_hwnd != h || st.last_register_flags != 0u || st.unregister_calls != 0) {
        write_str("min_sess: real WTS registration mismatch on open\n");
        im_window_close(&w);
        return 1;
    }

    /* 2. Ordinary resize, maximize, restore-from-maximize, SIZE_MAXHIDE, SIZE_MAXSHOW emit zero minimize events. */
    rec.count = 0;
    SendMessageW(h, WM_SIZE, SIZE_RESTORED, MAKELPARAM(240, 140));
    SendMessageW(h, WM_SIZE, SIZE_MAXIMIZED, MAKELPARAM(800, 600));
    SendMessageW(h, WM_SIZE, SIZE_RESTORED, MAKELPARAM(200, 120));
    SendMessageW(h, WM_SIZE, SIZE_MAXHIDE, 0);
    SendMessageW(h, WM_SIZE, SIZE_MAXSHOW, 0);
    if (ms_count_kind(&rec, IM_WINDOW_MINIMIZED_CHANGED) != 0 ||
        ms_count_kind(&rec, IM_SESSION_LOCK_CHANGED) != 0) {
        write_str("min_sess: ordinary size/maxhide/maxshow emitted spurious minimize/session event\n");
        im_window_close(&w);
        return 1;
    }

    /* 3. Active minimize dismisses owned pop-up without leaking event into pop-up, emits active=false + minimized=true. */
    w.active = true;
    im_popup_config pcfg = {
        .anchor = {10, 10, 60, 30},
        .width_dip = 80,
        .height_dip = 40,
        .placement = IM_POPUP_EDGE_BELOW,
        .anchor_is_client_dip = true,
        .user = &rec,
        .event = ms_popup_event,
        .on_dismiss = ms_popup_dismiss
    };
    im_popup_handle pop = im_popup_open(&w, &pcfg);
    if (pop == 0u) {
        write_str("min_sess: popup open 1 failed\n");
        im_window_close(&w);
        return 1;
    }
    rec.count = 0;
    rec.popup_events = 0;
    rec.popup_dismisses = 0;
    SendMessageW(h, WM_SIZE, SIZE_MINIMIZED, 0);
    if (rec.popup_dismisses != 1 || rec.popup_events != 0 || im_popup_is_open(pop) ||
        ms_count_kind(&rec, IM_WINDOW_ACTIVE_CHANGED) != 1 ||
        ms_count_kind(&rec, IM_WINDOW_MINIMIZED_CHANGED) != 1 ||
        ms_count_kind(&rec, IM_SESSION_LOCK_CHANGED) != 0) {
        write_str("min_sess: active minimize event/popup mismatch\n");
        im_window_close(&w);
        return 1;
    }
    bool saw_min_true = false;
    for (int i = 0; i < rec.count; i++) {
        if (rec.events[i].kind == IM_WINDOW_MINIMIZED_CHANGED) {
            saw_min_true = (rec.events[i].minimized == true && rec.events[i].active == false);
        }
    }
    if (!saw_min_true) {
        write_str("min_sess: active minimize payload mismatch\n");
        im_window_close(&w);
        return 1;
    }

    /* 4. Duplicate SIZE_MINIMIZED while already minimized is deduplicated. */
    rec.count = 0;
    SendMessageW(h, WM_SIZE, SIZE_MINIMIZED, 0);
    if (ms_count_kind(&rec, IM_WINDOW_MINIMIZED_CHANGED) != 0) {
        write_str("min_sess: duplicate SIZE_MINIMIZED was not deduplicated\n");
        im_window_close(&w);
        return 1;
    }

    /* 5. Restore to normal emits exactly one IM_WINDOW_MINIMIZED_CHANGED(minimized=false). */
    rec.count = 0;
    SendMessageW(h, WM_SIZE, SIZE_RESTORED, MAKELPARAM(200, 120));
    if (ms_count_kind(&rec, IM_WINDOW_MINIMIZED_CHANGED) != 1) {
        write_str("min_sess: restore to normal count mismatch\n");
        im_window_close(&w);
        return 1;
    }
    for (int i = 0; i < rec.count; i++) {
        if (rec.events[i].kind == IM_WINDOW_MINIMIZED_CHANGED && rec.events[i].minimized != false) {
            write_str("min_sess: restore to normal minimized flag mismatch\n");
            im_window_close(&w);
            return 1;
        }
    }

    /* 6. Ordinary deactivation emits focus-lost + active=false, ZERO minimize or session-lock events. */
    w.active = true;
    rec.count = 0;
    SendMessageW(h, WM_ACTIVATE, MAKEWPARAM(WA_INACTIVE, 0), 0);
    if (w.active != false || ms_count_kind(&rec, IM_WINDOW_ACTIVE_CHANGED) != 1 ||
        ms_count_kind(&rec, IM_WINDOW_FOCUS_LOST) != 1 ||
        ms_count_kind(&rec, IM_WINDOW_MINIMIZED_CHANGED) != 0 ||
        ms_count_kind(&rec, IM_SESSION_LOCK_CHANGED) != 0) {
        write_str("min_sess: ordinary deactivation conflated minimize or session lock\n");
        im_window_close(&w);
        return 1;
    }

    /* 7. Inactive minimize (window->active ALREADY false) emits IM_WINDOW_MINIMIZED_CHANGED(true) with ZERO IM_WINDOW_ACTIVE_CHANGED. */
    rec.count = 0;
    SendMessageW(h, WM_SIZE, SIZE_MINIMIZED, 0);
    if (ms_count_kind(&rec, IM_WINDOW_ACTIVE_CHANGED) != 0 ||
        ms_count_kind(&rec, IM_WINDOW_MINIMIZED_CHANGED) != 1 ||
        rec.events[0].kind != IM_WINDOW_MINIMIZED_CHANGED || rec.events[0].minimized != true || rec.events[0].active != false) {
        write_str("min_sess: inactive minimize failed to emit distinct minimized=true\n");
        im_window_close(&w);
        return 1;
    }

    /* 8. Restore to maximized from minimized emits exactly one IM_WINDOW_MINIMIZED_CHANGED(minimized=false). */
    rec.count = 0;
    SendMessageW(h, WM_SIZE, SIZE_MAXIMIZED, MAKELPARAM(800, 600));
    if (ms_count_kind(&rec, IM_WINDOW_MINIMIZED_CHANGED) != 1) {
        write_str("min_sess: restore to maximized count mismatch\n");
        im_window_close(&w);
        return 1;
    }
    for (int i = 0; i < rec.count; i++) {
        if (rec.events[i].kind == IM_WINDOW_MINIMIZED_CHANGED && rec.events[i].minimized != false) {
            write_str("min_sess: restore to maximized payload mismatch\n");
            im_window_close(&w);
            return 1;
        }
    }

    /* 9. Re-entrant supersession on inactive minimize: pop-up on_dismiss restores owner -> final event is minimized=false, never stale minimized=true. */
    w.active = false;
    rec.target_hwnd = h;
    rec.restore_on_dismiss = true;
    rec.count = 0;
    rec.popup_dismisses = 0;
    im_popup_handle pop2 = im_popup_open(&w, &pcfg);
    if (pop2 == 0u) {
        write_str("min_sess: popup open 2 failed\n");
        im_window_close(&w);
        return 1;
    }
    SendMessageW(h, WM_SIZE, SIZE_MINIMIZED, 0);
    if (rec.popup_dismisses != 1 || ms_count_kind(&rec, IM_WINDOW_MINIMIZED_CHANGED) != 1 ||
        rec.events[rec.count - 1].kind != IM_WINDOW_MINIMIZED_CHANGED || rec.events[rec.count - 1].minimized != false) {
        write_str("min_sess: re-entrant restore during minimize published stale minimized=true\n");
        im_window_close(&w);
        return 1;
    }

    /* 10. Session lock & unlock while active, inactive, and minimized: never alters active, dismisses pop-up, ignores other WTS codes, delivers initial unlock. */
    /* Initial unlock on a window that never received lock (opened while locked), plus consecutive unlock dedup. */
    rec.count = 0;
    w.active = true;
    SendMessageW(h, 0x02B1u, 0x8u /* WTS_SESSION_UNLOCK */, 0);
    SendMessageW(h, 0x02B1u, 0x8u /* duplicate unlock */, 0);
    if (rec.count != 1 || rec.events[0].kind != IM_SESSION_LOCK_CHANGED ||
        rec.events[0].session_locked != false || w.active != true) {
        write_str("min_sess: initial WTS_SESSION_UNLOCK dropped, duplicated, or altered active\n");
        im_window_close(&w);
        return 1;
    }
    /* Active lock with open pop-up + unrelated WTS codes + consecutive lock dedup. */
    im_popup_handle pop3 = im_popup_open(&w, &pcfg);
    if (pop3 == 0u) {
        write_str("min_sess: popup open 3 failed\n");
        im_window_close(&w);
        return 1;
    }
    rec.count = 0;
    rec.popup_dismisses = 0;
    rec.popup_events = 0;
    SendMessageW(h, 0x02B1u, 0x1u /* WTS_CONSOLE_CONNECT */, 0);
    SendMessageW(h, 0x02B1u, 0x5u /* WTS_SESSION_LOGON */, 0);
    SendMessageW(h, 0x02B1u, 0x6u /* WTS_SESSION_LOGOFF */, 0);
    SendMessageW(h, 0x02B1u, 0x7u /* WTS_SESSION_LOCK */, 0);
    SendMessageW(h, 0x02B1u, 0x7u /* duplicate lock */, 0);
    if (rec.count != 1 || rec.events[0].kind != IM_SESSION_LOCK_CHANGED ||
        rec.events[0].session_locked != true || w.active != true ||
        rec.popup_dismisses != 1 || rec.popup_events != 0 || im_popup_is_open(pop3)) {
        write_str("min_sess: active session lock mismatch\n");
        im_window_close(&w);
        return 1;
    }
    /* Inactive unlock + lock. */
    w.active = false;
    rec.count = 0;
    SendMessageW(h, 0x02B1u, 0x8u, 0);
    SendMessageW(h, 0x02B1u, 0x7u, 0);
    if (rec.count != 2 ||
        rec.events[0].kind != IM_SESSION_LOCK_CHANGED || rec.events[0].session_locked != false ||
        rec.events[1].kind != IM_SESSION_LOCK_CHANGED || rec.events[1].session_locked != true ||
        w.active != false) {
        write_str("min_sess: inactive session lock/unlock mismatch\n");
        im_window_close(&w);
        return 1;
    }
    /* Minimized lock/unlock. */
    SendMessageW(h, WM_SIZE, SIZE_MINIMIZED, 0);
    rec.count = 0;
    SendMessageW(h, 0x02B1u, 0x8u, 0);
    SendMessageW(h, 0x02B1u, 0x7u, 0);
    if (rec.count != 2 ||
        rec.events[0].kind != IM_SESSION_LOCK_CHANGED || rec.events[0].session_locked != false ||
        rec.events[1].kind != IM_SESSION_LOCK_CHANGED || rec.events[1].session_locked != true) {
        write_str("min_sess: minimized session lock/unlock mismatch\n");
        im_window_close(&w);
        return 1;
    }
    SendMessageW(h, WM_SIZE, SIZE_RESTORED, MAKELPARAM(200, 120));

    /* 11. Re-entrant supersession on session lock: pop-up on_dismiss sends nested WTS_SESSION_UNLOCK -> no stale lock after unlock. */
    SendMessageW(h, 0x02B1u, 0x8u, 0); /* ensure unlocked before testing lock */
    rec.count = 0;
    rec.target_hwnd = h;
    rec.unlock_on_dismiss = true;
    im_popup_handle pop4 = im_popup_open(&w, &pcfg);
    if (pop4 == 0u) {
        write_str("min_sess: popup open 4 failed\n");
        im_window_close(&w);
        return 1;
    }
    SendMessageW(h, 0x02B1u, 0x7u, 0);
    if (rec.count != 1 || rec.events[0].kind != IM_SESSION_LOCK_CHANGED || rec.events[0].session_locked != false) {
        write_str("min_sess: re-entrant unlock during session lock published stale lock\n");
        im_window_close(&w);
        return 1;
    }

    /* 11b. Palette re-entry inside send(): pending palette retry triggers IM_THEME_CHANGED which restores or unlocks -> outer stale event suppressed. */
    w.active = false;
    w.state->palette_retry_pending = true;
    w.state->last_appearance.palette.theme = (w.state->last_appearance.palette.theme == IM_DARK) ? IM_LIGHT : IM_DARK;
    rec.count = 0;
    rec.target_hwnd = h;
    rec.restore_on_theme = true;
    SendMessageW(h, WM_SIZE, SIZE_MINIMIZED, 0);
    if (ms_count_kind(&rec, IM_THEME_CHANGED) != 1 ||
        ms_count_kind(&rec, IM_WINDOW_MINIMIZED_CHANGED) != 1 ||
        rec.events[rec.count - 1].kind != IM_WINDOW_MINIMIZED_CHANGED ||
        rec.events[rec.count - 1].minimized != false) {
        write_str("min_sess: palette re-entry restore during minimize published stale minimized=true\n");
        im_window_close(&w);
        return 1;
    }
    w.state->palette_retry_pending = true;
    w.state->last_appearance.palette.theme = (w.state->last_appearance.palette.theme == IM_DARK) ? IM_LIGHT : IM_DARK;
    rec.count = 0;
    rec.target_hwnd = h;
    rec.unlock_on_theme = true;
    SendMessageW(h, 0x02B1u, 0x7u, 0);
    if (ms_count_kind(&rec, IM_THEME_CHANGED) != 1 ||
        ms_count_kind(&rec, IM_SESSION_LOCK_CHANGED) != 1 ||
        rec.events[rec.count - 1].kind != IM_SESSION_LOCK_CHANGED ||
        rec.events[rec.count - 1].session_locked != false) {
        write_str("min_sess: palette re-entry unlock during session lock published stale lock=true\n");
        im_window_close(&w);
        return 1;
    }

    /* Normal close unregisters WTS exactly once. */
    im_window_close(&w);
    im_win_test_get_wts_stats(&st);
    if (st.unregister_calls != 1 || st.last_unregister_hwnd != h) {
        write_str("min_sess: normal close did not unregister WTS once\n");
        return 1;
    }

    /* 12. Minimized startup: zero pre-return events during open, first restore to normal OR maximized emits minimized=false once. */
    ms_rec rec_min = {0};
    im_window w_min = {.title = L"MinStart", .width = 200, .height = 120, .paint = tm_paint, .event = ms_on_event, .user = &rec_min};
    im_win_test_set_after_show_hook(ms_before_show_minimize, NULL);
    if (!im_window_open(&w_min, false)) {
        write_str("min_sess: minimized startup open failed\n");
        return 1;
    }
    if (rec_min.count != 0 || im_window_get_state(&w_min) != IM_WINDOW_MINIMIZED) {
        write_str("min_sess: minimized startup emitted pre-return event or wrong state\n");
        im_window_close(&w_min);
        return 1;
    }
    SendMessageW(w_min.state->native, WM_SIZE, SIZE_RESTORED, MAKELPARAM(200, 120));
    if (ms_count_kind(&rec_min, IM_WINDOW_MINIMIZED_CHANGED) != 1 ||
        rec_min.events[rec_min.count - 1].minimized != false) {
        write_str("min_sess: minimized startup first restore to normal failed\n");
        im_window_close(&w_min);
        return 1;
    }
    im_window_close(&w_min);

    ms_rec rec_min_max = {0};
    im_window w_min_max = {.title = L"MinStartMax", .width = 200, .height = 120, .paint = tm_paint, .event = ms_on_event, .user = &rec_min_max};
    im_win_test_set_after_show_hook(ms_before_show_minimize, NULL);
    if (!im_window_open(&w_min_max, false)) {
        write_str("min_sess: minimized startup max open failed\n");
        return 1;
    }
    if (rec_min_max.count != 0 || im_window_get_state(&w_min_max) != IM_WINDOW_MINIMIZED) {
        write_str("min_sess: minimized startup max emitted pre-return event or wrong state\n");
        im_window_close(&w_min_max);
        return 1;
    }
    SendMessageW(w_min_max.state->native, WM_SIZE, SIZE_MAXIMIZED, MAKELPARAM(800, 600));
    if (ms_count_kind(&rec_min_max, IM_WINDOW_MINIMIZED_CHANGED) != 1 ||
        rec_min_max.events[rec_min_max.count - 1].minimized != false) {
        write_str("min_sess: minimized startup first restore to maximized failed\n");
        im_window_close(&w_min_max);
        return 1;
    }
    im_window_close(&w_min_max);

    /* 13. Deferred close from inside minimize callback and session-lock callback unregisters once with zero follow-up events. */
    im_win_test_reset_wts_stats();
    ms_rec rec_dc = {.close_on_min = true};
    im_window w_dc = {.title = L"DefCloseMin", .width = 200, .height = 120, .paint = tm_paint, .event = ms_on_event, .user = &rec_dc};
    if (!im_window_open(&w_dc, false)) return 1;
    HWND h_dc = w_dc.state->native;
    SendMessageW(h_dc, WM_SIZE, SIZE_MINIMIZED, 0);
    im_win_test_get_wts_stats(&st);
    if (w_dc.state != NULL || st.register_calls != 1 || st.unregister_calls != 1 || st.last_unregister_hwnd != h_dc) {
        write_str("min_sess: deferred close in minimize callback failed WTS unregister\n");
        return 1;
    }

    im_win_test_reset_wts_stats();
    ms_rec rec_ds = {.close_on_sess = true};
    im_window w_ds = {.title = L"DefCloseSess", .width = 200, .height = 120, .paint = tm_paint, .event = ms_on_event, .user = &rec_ds};
    if (!im_window_open(&w_ds, false)) return 1;
    HWND h_ds = w_ds.state->native;
    SendMessageW(h_ds, 0x02B1u, 0x7u, 0);
    im_win_test_get_wts_stats(&st);
    if (w_ds.state != NULL || st.register_calls != 1 || st.unregister_calls != 1 || st.last_unregister_hwnd != h_ds) {
        write_str("min_sess: deferred close in session callback failed WTS unregister\n");
        return 1;
    }

    /* 14. Failed open after registration (fit_client_for_dpi fault) unregisters once cleanly. */
    im_win_test_reset_wts_stats();
    im_win_test_set_dpi_fit_faults(1, 0, 0, 0);
    im_window w_fail = {.title = L"FailOpen", .width = 200, .height = 120, .paint = tm_paint};
    if (im_window_open(&w_fail, false)) {
        write_str("min_sess: expected failed open\n");
        im_window_close(&w_fail);
        return 1;
    }
    im_win_test_set_dpi_fit_faults(0, 0, 0, 0);
    im_win_test_get_wts_stats(&st);
    if (st.register_calls != 1 || st.unregister_calls != 1) {
        write_str("min_sess: failed open leaked WTS registration\n");
        return 1;
    }

    /* 15. External DestroyWindow unregisters once cleanly via WM_DESTROY. */
    im_win_test_reset_wts_stats();
    im_window w_ext = {.title = L"ExtDestroy", .width = 200, .height = 120, .paint = tm_paint};
    if (!im_window_open(&w_ext, false)) return 1;
    HWND h_ext = w_ext.state->native;
    DestroyWindow(h_ext);
    im_win_test_get_wts_stats(&st);
    if (w_ext.state != NULL || st.register_calls != 1 || st.unregister_calls != 1 || st.last_unregister_hwnd != h_ext) {
        write_str("min_sess: external DestroyWindow failed WTS unregister\n");
        return 1;
    }

    /* 16. Permanent WTS unavailability (modes 1, 2, 3: missing DLL, missing register, missing unregister) degrades cleanly. */
    for (int mode = 1; mode <= 3; mode++) {
        im_win_test_set_wts_fault(mode, 0, 0u);
        im_win_test_reset_wts_stats();
        im_window w_un = {.title = L"WtsUnavail", .width = 200, .height = 120, .paint = tm_paint};
        if (!im_window_open(&w_un, false)) {
            write_str("min_sess: unavailable WTS mode failed window open\n");
            im_win_test_set_wts_fault(0, 0, 0u);
            return 1;
        }
        if (im_win_test_is_wts_registered(&w_un)) {
            write_str("min_sess: unavailable WTS mode falsely marked registered\n");
            im_window_close(&w_un);
            im_win_test_set_wts_fault(0, 0, 0u);
            return 1;
        }
        im_window_close(&w_un);
        im_win_test_get_wts_stats(&st);
        if (st.register_calls != 0 || st.unregister_calls != 0) {
            write_str("min_sess: unavailable WTS mode invoked register/unregister\n");
            im_win_test_set_wts_fault(0, 0, 0u);
            return 1;
        }
    }

    /* 17. Transient WTS registration failure (mode 4, fail first 2 calls, 10ms retry) recovers via timer and delivers lock. */
    im_win_test_set_wts_fault(4, 2, 10u);
    im_win_test_reset_wts_stats();
    ms_rec rec_recov = {0};
    im_window w_recov = {.title = L"WtsRecov", .width = 200, .height = 120, .paint = tm_paint, .event = ms_on_event, .user = &rec_recov};
    if (!im_window_open(&w_recov, false)) {
        write_str("min_sess: transient WTS open failed\n");
        im_win_test_set_wts_fault(0, 0, 0u);
        return 1;
    }
    if (im_win_test_is_wts_registered(&w_recov)) {
        write_str("min_sess: transient WTS should not be registered on initial attempt\n");
        im_window_close(&w_recov);
        im_win_test_set_wts_fault(0, 0, 0u);
        return 1;
    }
    LARGE_INTEGER freq = {0}, t0 = {0}, t1 = {0};
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);
    MSG msg;
    while (!im_win_test_is_wts_registered(&w_recov)) {
        QueryPerformanceCounter(&t1);
        if (freq.QuadPart > 0 && ((t1.QuadPart - t0.QuadPart) * 1000LL / freq.QuadPart) >= 2000LL) break;
        if (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        } else {
            Sleep(5);
        }
    }
    im_win_test_get_wts_stats(&st);
    if (!im_win_test_is_wts_registered(&w_recov) || st.register_calls != 3 || st.register_ok != 1) {
        write_str("min_sess: transient WTS recovery did not complete in 3 attempts\n");
        im_window_close(&w_recov);
        im_win_test_set_wts_fault(0, 0, 0u);
        return 1;
    }
    SendMessageW(w_recov.state->native, 0x02B1u, 0x7u, 0);
    if (ms_count_kind(&rec_recov, IM_SESSION_LOCK_CHANGED) != 1 || !rec_recov.events[rec_recov.count - 1].session_locked) {
        write_str("min_sess: recovered window did not deliver session lock\n");
        im_window_close(&w_recov);
        im_win_test_set_wts_fault(0, 0, 0u);
        return 1;
    }
    im_window_close(&w_recov);
    im_win_test_get_wts_stats(&st);
    if (st.unregister_calls != 1) {
        write_str("min_sess: recovered window did not unregister once on close\n");
        im_win_test_set_wts_fault(0, 0, 0u);
        return 1;
    }

    /* 18. Permanent registration failure (mode 5) pumps through bounded exhaustion (9 attempts = 1 + 8 retries),
       ignores unsolicited WM_TIMER after exhaustion, and closes cleanly with zero unregisters. */
    im_win_test_set_wts_fault(5, 0, 5u);
    im_win_test_reset_wts_stats();
    im_window w_perm = {.title = L"WtsPermFail", .width = 200, .height = 120, .paint = tm_paint};
    if (!im_window_open(&w_perm, false)) {
        write_str("min_sess: permanent WTS failure blocked window open\n");
        im_win_test_set_wts_fault(0, 0, 0u);
        return 1;
    }
    QueryPerformanceCounter(&t0);
    while (w_perm.state && w_perm.state->wts_retry_timer_active) {
        QueryPerformanceCounter(&t1);
        if (freq.QuadPart > 0 && ((t1.QuadPart - t0.QuadPart) * 1000LL / freq.QuadPart) >= 2000LL) break;
        if (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        } else {
            Sleep(5);
        }
    }
    im_win_test_get_wts_stats(&st);
    if ((w_perm.state && w_perm.state->wts_retry_timer_active) || st.register_calls != 9 || st.register_ok != 0) {
        write_str("min_sess: permanent WTS failure did not exhaust at exact bounded attempt count 9\n");
        im_window_close(&w_perm);
        im_win_test_set_wts_fault(0, 0, 0u);
        return 1;
    }
    /* Unsolicited WM_TIMER for the retry ID after exhaustion must not trigger another attempt. */
    SendMessageW(w_perm.state->native, WM_TIMER, (WPARAM)((UINT_PTR)0x100000001ULL), 0);
    im_win_test_get_wts_stats(&st);
    if (st.register_calls != 9) {
        write_str("min_sess: unsolicited WM_TIMER bypassed WTS retry bound\n");
        im_window_close(&w_perm);
        im_win_test_set_wts_fault(0, 0, 0u);
        return 1;
    }
    im_window_close(&w_perm);
    im_win_test_get_wts_stats(&st);
    if (st.register_ok != 0 || st.unregister_calls != 0) {
        write_str("min_sess: permanent WTS failure had unexpected stats\n");
        im_win_test_set_wts_fault(0, 0, 0u);
        return 1;
    }
    im_win_test_set_wts_fault(0, 0, 0u);

    /* 19. im_win_event_to_input returns false for both new top-level events. */
    im_input_event inp = {0};
    im_event e_min = {.kind = IM_WINDOW_MINIMIZED_CHANGED, .minimized = true};
    im_event e_sess = {.kind = IM_SESSION_LOCK_CHANGED, .session_locked = true};
    if (im_win_event_to_input(&e_min, &inp) || im_win_event_to_input(&e_sess, &inp)) {
        write_str("min_sess: im_win_event_to_input must reject minimize and session lock events\n");
        return 1;
    }

    return 0;
}

typedef struct wpl_rec {
    im_event events[32];
    int count;
    int popup_events;
    bool close_on_moved;
} wpl_rec;

static bool wpl_on_event(im_window *w, const im_event *ev) {
    wpl_rec *r = (wpl_rec *)w->user;
    if (!r || !ev) return false;
    if (ev->kind == IM_WINDOW_MOVED && r->count < 32) {
        r->events[r->count++] = *ev;
    }
    if (r->close_on_moved && ev->kind == IM_WINDOW_MOVED) {
        r->close_on_moved = false;
        im_window_close(w);
    }
    return false;
}

static bool wpl_popup_event(im_popup_handle handle, void *user, const im_event *ev) {
    (void)handle;
    wpl_rec *r = (wpl_rec *)user;
    if (r && ev && ev->kind == IM_WINDOW_MOVED) r->popup_events++;
    return false;
}

typedef struct pl_fake_monitors {
    RECT works[4];
    int count;
    bool fail_enum;
} pl_fake_monitors;

static BOOL pl_fake_enum(void *user, MONITORENUMPROC proc, LPARAM data) {
    pl_fake_monitors *m = (pl_fake_monitors *)user;
    if (!m || m->fail_enum) return FALSE;
    for (int i = 0; i < m->count; i++) {
        HMONITOR h = (HMONITOR)(uintptr_t)(i + 1);
        RECT r = m->works[i];
        if (!proc(h, NULL, &r, data)) break;
    }
    return TRUE;
}

static BOOL pl_fake_info(void *user, HMONITOR mon, LPMONITORINFO info) {
    pl_fake_monitors *m = (pl_fake_monitors *)user;
    int idx = (int)(uintptr_t)mon - 1;
    if (!m || idx < 0 || idx >= m->count || !info) return FALSE;
    info->rcMonitor = m->works[idx];
    info->rcWork = m->works[idx];
    info->dwFlags = (idx == 0) ? MONITORINFOF_PRIMARY : 0u;
    return TRUE;
}

static int test_window_placement_and_moved(void) {
    /* 1. Pure 4-edge clamping, cross-DPI scaling (both directions), small-display min-size precedence,
       negative virtual-screen coordinates, and IM_WINDOW_MINIMIZED normalization. */
    RECT work100 = {0, 0, 1280, 720};
    im_window_placement req_off = {.left = 4000, .top = -500, .width = 600, .height = 450, .dpi = 144, .state = IM_WINDOW_NORMAL};
    im_window_placement out = {0};
    if (!im_win_clamp_placement_to_work(&req_off, &work100, 96, 0, 0, &out) ||
        out.width != 400 || out.height != 300 ||
        out.left != 880 || out.top != 0 ||
        out.left < work100.left || out.left + out.width > work100.right ||
        out.top < work100.top || out.top + out.height > work100.bottom ||
        out.dpi != 96 || out.state != IM_WINDOW_NORMAL) {
        write_str("placement: 150->100 DPI off-screen clamp mismatch\n");
        return 1;
    }
    /* 100% -> 150% scale up on negative-origin secondary monitor. */
    RECT work_neg = {-1920, 40, 0, 1080};
    im_window_placement req_up = {.left = -2100, .top = 900, .width = 400, .height = 300, .dpi = 96, .state = IM_WINDOW_MINIMIZED};
    if (!im_win_clamp_placement_to_work(&req_up, &work_neg, 144, 0, 0, &out) ||
        out.width != 600 || out.height != 450 ||
        out.left != -1920 || out.top != 630 ||
        out.state != IM_WINDOW_NORMAL || out.dpi != 144) {
        write_str("placement: 100->150 negative-origin minimized-normalize clamp mismatch\n");
        return 1;
    }
    /* Small display work area takes precedence over larger min_outer_w/h. */
    RECT tiny = {100, 50, 420, 290};
    im_window_placement req_big = {.left = 0, .top = 0, .width = 900, .height = 700, .dpi = 96, .state = IM_WINDOW_MAXIMIZED};
    if (!im_win_clamp_placement_to_work(&req_big, &tiny, 96, 500, 400, &out) ||
        out.left != 100 || out.top != 50 || out.width != 320 || out.height != 240 ||
        out.state != IM_WINDOW_MAXIMIZED) {
        write_str("placement: small-display work-area precedence mismatch\n");
        return 1;
    }

    /* 2. Validation and pre-open configuration/clearing/retention without mutating prior config. */
    im_window w = {.title = L"Place1", .width = 300, .height = 200, .paint = tm_paint};
    im_window_placement got = {0};
    if (im_window_get_placement(NULL, &got) || im_window_get_placement(&w, NULL) || im_window_get_placement(&w, &got)) {
        write_str("placement: get_placement must fail on NULL or closed window\n");
        return 1;
    }
    im_window_placement bad_w = {.left = 10, .top = 10, .width = 0, .height = 200, .dpi = 96, .state = IM_WINDOW_NORMAL};
    im_window_placement bad_dpi = {.left = 10, .top = 10, .width = 300, .height = 200, .dpi = 48, .state = IM_WINDOW_NORMAL};
    im_window_placement bad_st = {.left = 10, .top = 10, .width = 300, .height = 200, .dpi = 96, .state = (im_window_state_kind)9};
    if (im_window_set_placement(NULL, &bad_w) ||
        im_window_set_placement(&w, &bad_w) || w.has_initial_placement ||
        im_window_set_placement(&w, &bad_dpi) || w.has_initial_placement ||
        im_window_set_placement(&w, &bad_st) || w.has_initial_placement) {
        write_str("placement: invalid pre-open placement accepted\n");
        return 1;
    }
    /* Off-screen initial placement clamped onto surviving monitor on open. */
    im_window_placement offscreen = {.left = 99999, .top = 99999, .width = 360, .height = 260, .dpi = 96, .state = IM_WINDOW_NORMAL};
    if (!im_window_set_placement(&w, &offscreen) || !w.has_initial_placement) {
        write_str("placement: pre-open set_placement failed\n");
        return 1;
    }
    /* Invalid update preserves prior valid initial_placement. */
    if (im_window_set_placement(&w, &bad_w) || !w.has_initial_placement || w.initial_placement.left != 99999) {
        write_str("placement: invalid update clobbered prior initial_placement\n");
        return 1;
    }
    /* NULL clears pre-open placement; re-set offscreen for open test. */
    if (!im_window_set_placement(&w, NULL) || w.has_initial_placement) {
        write_str("placement: NULL failed to clear pre-open placement\n");
        return 1;
    }
    if (!im_window_set_placement(&w, &offscreen)) return 1;

    wpl_rec rec = {0};
    w.event = wpl_on_event;
    w.user = &rec;
    if (!im_window_open(&w, false)) {
        write_str("placement: open with off-screen initial placement failed\n");
        return 1;
    }
    if (rec.count != 0) {
        write_str("placement: im_window_open emitted spurious IM_WINDOW_MOVED\n");
        im_window_close(&w);
        return 1;
    }
    RECT live_rc = {0};
    GetWindowRect(w.state->native, &live_rc);
    HMONITOR mon = MonitorFromWindow(w.state->native, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi = {.cbSize = sizeof(mi)};
    GetMonitorInfoW(mon, &mi);
    if (live_rc.left < mi.rcWork.left || live_rc.right > mi.rcWork.right ||
        live_rc.top < mi.rcWork.top || live_rc.bottom > mi.rcWork.bottom) {
        write_str("placement: opened off-screen window was not clamped inside surviving work area\n");
        im_window_close(&w);
        return 1;
    }
    /* Read normal placement back, maximize and minimize -> preserved normal rect stays intact and zero IM_WINDOW_MOVED fires. */
    im_window_placement saved = {0};
    if (!im_window_get_placement(&w, &saved) || saved.state != IM_WINDOW_NORMAL ||
        saved.left != (int)live_rc.left || saved.top != (int)live_rc.top ||
        saved.width != (int)(live_rc.right - live_rc.left) || saved.height != (int)(live_rc.bottom - live_rc.top)) {
        write_str("placement: normal get_placement mismatch\n");
        im_window_close(&w);
        return 1;
    }
    rec.count = 0;
    if (!im_window_set_state(&w, IM_WINDOW_MAXIMIZED)) {
        im_window_close(&w);
        return 1;
    }
    im_window_placement max_p = {0};
    if (!im_window_get_placement(&w, &max_p) || max_p.state != IM_WINDOW_MAXIMIZED ||
        max_p.left != saved.left || max_p.top != saved.top ||
        max_p.width != saved.width || max_p.height != saved.height || rec.count != 0) {
        write_str("placement: maximized get_placement lost normal rect or emitted move\n");
        im_window_close(&w);
        return 1;
    }
    if (!im_window_set_state(&w, IM_WINDOW_MINIMIZED)) {
        im_window_close(&w);
        return 1;
    }
    im_window_placement min_p = {0};
    if (!im_window_get_placement(&w, &min_p) || min_p.state != IM_WINDOW_MINIMIZED ||
        min_p.left != saved.left || min_p.top != saved.top ||
        min_p.width != saved.width || min_p.height != saved.height || rec.count != 0) {
        write_str("placement: minimized get_placement lost normal rect or emitted move\n");
        im_window_close(&w);
        return 1;
    }
    if (!im_window_set_state(&w, IM_WINDOW_NORMAL) || rec.count != 0) {
        write_str("placement: restore from minimized emitted spurious move\n");
        im_window_close(&w);
        return 1;
    }
    /* Size-only resize via im_window_set_client_size updates cached normal_rect before maximize. */
    if (!im_window_set_client_size(&w, 280, 190)) {
        write_str("placement: im_window_set_client_size failed\n");
        im_window_close(&w);
        return 1;
    }
    im_window_placement resized_norm = {0};
    if (!im_window_get_placement(&w, &resized_norm)) {
        im_window_close(&w);
        return 1;
    }
    if (!im_window_set_state(&w, IM_WINDOW_MAXIMIZED)) {
        im_window_close(&w);
        return 1;
    }
    im_window_placement resized_max = {0};
    if (!im_window_get_placement(&w, &resized_max) ||
        resized_max.width != resized_norm.width || resized_max.height != resized_norm.height) {
        write_str("placement: size-only resize left stale normal_rect when maximized\n");
        im_window_close(&w);
        return 1;
    }
    if (!im_window_set_state(&w, IM_WINDOW_NORMAL)) {
        im_window_close(&w);
        return 1;
    }

    /* 3. Live set_placement refuses NULL and rolls back on 2nd SetWindowPos failure preserving exact geometry & state. */
    if (im_window_set_placement(&w, NULL) || w.last_error != IM_WINDOW_ERR_ALREADY_OPEN) {
        write_str("placement: live NULL set_placement must fail ALREADY_OPEN\n");
        im_window_close(&w);
        return 1;
    }
    im_window_placement live_target = {
        .left = (int)mi.rcWork.left + 40,
        .top = (int)mi.rcWork.top + 35,
        .width = 340,
        .height = 240,
        .dpi = saved.dpi,
        .state = IM_WINDOW_NORMAL
    };
    im_window_placement before_fail = {0};
    if (!im_window_get_placement(&w, &before_fail)) {
        im_window_close(&w);
        return 1;
    }
    im_win_test_fail_next_placement_pos(-1); /* step 1 probe succeeds, step 2 final SetWindowPos fails -> full rollback */
    if (im_window_set_placement(&w, &live_target)) {
        write_str("placement: injected 2nd SetWindowPos failure should fail live set_placement\n");
        im_window_close(&w);
        return 1;
    }
    im_win_test_fail_next_placement_pos(0);
    im_window_placement after_fail = {0};
    if (!im_window_get_placement(&w, &after_fail) ||
        after_fail.left != before_fail.left || after_fail.top != before_fail.top ||
        after_fail.width != before_fail.width || after_fail.height != before_fail.height ||
        after_fail.state != IM_WINDOW_NORMAL) {
        write_str("placement: rollback after 2nd SetWindowPos failure did not restore exact prior placement\n");
        im_window_close(&w);
        return 1;
    }
    rec.count = 0;
    if (!im_window_set_placement(&w, &live_target) || rec.count != 0) {
        write_str("placement: live set_placement failed or emitted spurious move\n");
        im_window_close(&w);
        return 1;
    }
    im_window_placement after_live = {0};
    if (!im_window_get_placement(&w, &after_live) || after_live.left != live_target.left || after_live.top != live_target.top) {
        write_str("placement: live set_placement did not move window to target\n");
        im_window_close(&w);
        return 1;
    }

    /* 4. Interactive move: WM_ENTERSIZEMOVE -> intermediate moves suppressed -> WM_EXITSIZEMOVE emits ONE IM_WINDOW_MOVED
       with outer coordinates; unchanged exit emits ZERO; outside-drag move emits ONE; pop-ups isolated. */
    im_popup_config pcfg = {
        .anchor = {10, 10, 50, 30},
        .width_dip = 60,
        .height_dip = 30,
        .placement = IM_POPUP_EDGE_BELOW,
        .anchor_is_client_dip = true,
        .user = &rec,
        .event = wpl_popup_event
    };
    im_popup_handle pop = im_popup_open(&w, &pcfg);
    HWND h = w.state->native;
    rec.count = 0;
    rec.popup_events = 0;
    SendMessageW(h, WM_ENTERSIZEMOVE, 0, 0);
    SetWindowPos(h, NULL, after_live.left + 15, after_live.top + 10, 0, 0, SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOSIZE);
    SetWindowPos(h, NULL, after_live.left + 30, after_live.top + 20, 0, 0, SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOSIZE);
    if (rec.count != 0) {
        write_str("placement: intermediate WM_MOVE during drag was not suppressed\n");
        im_window_close(&w);
        return 1;
    }
    SendMessageW(h, WM_EXITSIZEMOVE, 0, 0);
    if (rec.count != 1 || rec.events[0].kind != IM_WINDOW_MOVED ||
        rec.events[0].x != after_live.left + 30 || rec.events[0].y != after_live.top + 20 ||
        rec.popup_events != 0 || (pop != 0u && im_popup_is_open(pop))) {
        write_str("placement: WM_EXITSIZEMOVE did not emit exact outer-frame IM_WINDOW_MOVED once\n");
        im_window_close(&w);
        return 1;
    }
    /* Unchanged-position WM_ENTERSIZEMOVE / WM_EXITSIZEMOVE emits zero moves. */
    rec.count = 0;
    SendMessageW(h, WM_ENTERSIZEMOVE, 0, 0);
    SendMessageW(h, WM_EXITSIZEMOVE, 0, 0);
    if (rec.count != 0) {
        write_str("placement: unchanged WM_EXITSIZEMOVE emitted spurious move\n");
        im_window_close(&w);
        return 1;
    }
    /* Outside-drag move (e.g. Aero Snap) emits one IM_WINDOW_MOVED. */
    rec.count = 0;
    SetWindowPos(h, NULL, after_live.left + 45, after_live.top + 25, 0, 0, SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOSIZE);
    if (rec.count != 1 || rec.events[0].kind != IM_WINDOW_MOVED ||
        rec.events[0].x != after_live.left + 45 || rec.events[0].y != after_live.top + 25) {
        write_str("placement: outside-drag move did not emit IM_WINDOW_MOVED\n");
        im_window_close(&w);
        return 1;
    }
    /* Re-entrant close inside IM_WINDOW_MOVED tears down cleanly. */
    rec.close_on_moved = true;
    SetWindowPos(h, NULL, after_live.left + 55, after_live.top + 35, 0, 0, SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOSIZE);
    if (w.state != NULL) {
        write_str("placement: re-entrant close in IM_WINDOW_MOVED failed\n");
        im_window_close(&w);
        return 1;
    }

    /* 5. Real save-close-reopen round trip using actual saved placement, plus competing 2-monitor selection,
       both public-API DPI scaling directions (100->150 and 150->100), non-activating maximized open,
       tiny-monitor min_width precedence in WM_GETMINMAXINFO, and enumeration-failure fallback. */
    im_window w_rt = {.title = L"PlaceRoundTrip", .width = 240, .height = 180, .paint = tm_paint};
    if (!im_window_set_placement(&w_rt, &after_live) || !im_window_open(&w_rt, false)) {
        write_str("placement: save-close-reopen round trip open failed\n");
        return 1;
    }
    im_window_placement rt_read = {0};
    if (!im_window_get_placement(&w_rt, &rt_read) ||
        rt_read.left != after_live.left || rt_read.top != after_live.top ||
        rt_read.width != after_live.width || rt_read.height != after_live.height) {
        write_str("placement: save-close-reopen round trip read-back mismatch\n");
        im_window_close(&w_rt);
        return 1;
    }
    im_window_close(&w_rt);

    /* Competing 2-monitor selection + 100% -> 150% DPI scaling with exact scaled dimensions + non-activating maximize. */
    pl_fake_monitors fm2 = {
        .works = {
            { (LONG)mi.rcWork.left, (LONG)mi.rcWork.top, (LONG)mi.rcWork.left + 400, (LONG)mi.rcWork.top + 300 },
            { (LONG)mi.rcWork.left + 400, (LONG)mi.rcWork.top, (LONG)mi.rcWork.left + 1000, (LONG)mi.rcWork.top + 500 }
        },
        .count = 2,
        .fail_enum = false
    };
    im_win_popup_monitor_ops mops = {.enum_monitors = pl_fake_enum, .get_monitor_info = pl_fake_info, .user = &fm2};
    im_win_test_set_placement_monitor_ops(&mops);
    im_win_test_set_placement_dpi_override(144);
    im_window w2 = {.title = L"PlaceMax", .width = 200, .height = 150, .paint = tm_paint};
    im_window_placement req_up_api = {
        .left = (int)fm2.works[1].left + 20, .top = (int)fm2.works[1].top + 20,
        .width = 300, .height = 200, .dpi = 96, .state = IM_WINDOW_MAXIMIZED
    };
    if (!im_window_set_placement(&w2, &req_up_api) || !im_window_open(&w2, false)) {
        im_win_test_set_placement_monitor_ops(NULL);
        im_win_test_set_placement_dpi_override(0);
        write_str("placement: maximized non-activating open failed\n");
        return 1;
    }
    im_win_test_set_placement_monitor_ops(NULL);
    im_win_test_set_placement_dpi_override(0);
    im_window_placement max_read = {0};
    if (!im_window_get_placement(&w2, &max_read) || max_read.state != IM_WINDOW_MAXIMIZED ||
        im_window_is_active(&w2) ||
        max_read.dpi != 144 || max_read.width != 450 || max_read.height != 300 ||
        max_read.left < fm2.works[1].left || max_read.left + max_read.width > fm2.works[1].right ||
        max_read.top < fm2.works[1].top || max_read.top + max_read.height > fm2.works[1].bottom) {
        write_str("placement: 100->150 maximized non-activating scaled normal rect mismatch\n");
        im_window_close(&w2);
        return 1;
    }
    im_window_close(&w2);

    /* Unconstrained reverse public-API DPI scaling (150% -> 100%): 450x300 @ 144 DPI -> exact 300x200 @ 96 DPI. */
    pl_fake_monitors fm_down = {
        .works = {{ (LONG)mi.rcWork.left + 10, (LONG)mi.rcWork.top + 10, (LONG)mi.rcWork.left + 650, (LONG)mi.rcWork.top + 490 }},
        .count = 1,
        .fail_enum = false
    };
    im_win_popup_monitor_ops mops_down = {.enum_monitors = pl_fake_enum, .get_monitor_info = pl_fake_info, .user = &fm_down};
    im_win_test_set_placement_monitor_ops(&mops_down);
    im_win_test_set_placement_dpi_override(96);
    im_window w3_down = {.title = L"PlaceDownExact", .width = 200, .height = 150, .paint = tm_paint};
    im_window_placement req_down_exact = {
        .left = (int)fm_down.works[0].left + 20, .top = (int)fm_down.works[0].top + 20,
        .width = 450, .height = 300, .dpi = 144, .state = IM_WINDOW_NORMAL
    };
    if (!im_window_set_placement(&w3_down, &req_down_exact) || !im_window_open(&w3_down, false)) {
        im_win_test_set_placement_monitor_ops(NULL);
        im_win_test_set_placement_dpi_override(0);
        write_str("placement: unconstrained 150->100 open failed\n");
        return 1;
    }
    im_win_test_set_placement_monitor_ops(NULL);
    im_win_test_set_placement_dpi_override(0);
    im_window_placement down_read = {0};
    if (!im_window_get_placement(&w3_down, &down_read) ||
        down_read.dpi != 96 || down_read.width != 300 || down_read.height != 200) {
        write_str("placement: unconstrained 150->100 exact 300x200 dimension mismatch\n");
        im_window_close(&w3_down);
        return 1;
    }
    im_window_close(&w3_down);

    /* Reverse public-API DPI scaling (150% -> 100%) + tiny monitor overriding larger min_width/min_height in WM_GETMINMAXINFO. */
    pl_fake_monitors fm_tiny = {
        .works = {{ (LONG)mi.rcWork.left + 10, (LONG)mi.rcWork.top + 10, (LONG)mi.rcWork.left + 330, (LONG)mi.rcWork.top + 250 }},
        .count = 1,
        .fail_enum = false
    };
    im_win_popup_monitor_ops mops_tiny = {.enum_monitors = pl_fake_enum, .get_monitor_info = pl_fake_info, .user = &fm_tiny};
    im_win_test_set_placement_monitor_ops(&mops_tiny);
    im_win_test_set_placement_dpi_override(96);
    im_window w3 = {.title = L"PlaceDown", .width = 200, .height = 150, .min_width = 500, .min_height = 400, .paint = tm_paint};
    im_window_placement req_down_api = {.left = 9999, .top = 9999, .width = 450, .height = 300, .dpi = 144, .state = IM_WINDOW_NORMAL};
    if (!im_window_set_placement(&w3, &req_down_api) || !im_window_open(&w3, false)) {
        im_win_test_set_placement_monitor_ops(NULL);
        im_win_test_set_placement_dpi_override(0);
        write_str("placement: 150->100 tiny-monitor open failed\n");
        return 1;
    }
    im_win_test_set_placement_monitor_ops(NULL);
    im_win_test_set_placement_dpi_override(0);
    RECT tiny_actual = {0};
    GetWindowRect(w3.state->native, &tiny_actual);
    if (tiny_actual.left < fm_tiny.works[0].left || tiny_actual.right > fm_tiny.works[0].right ||
        tiny_actual.top < fm_tiny.works[0].top || tiny_actual.bottom > fm_tiny.works[0].bottom) {
        write_str("placement: WM_GETMINMAXINFO violated tiny surviving work area\n");
        im_window_close(&w3);
        return 1;
    }
    im_window_close(&w3);

    /* Monitor enumeration failure degrades cleanly on open without failing window creation. */
    fm_tiny.fail_enum = true;
    im_win_test_set_placement_monitor_ops(&mops_tiny);
    im_window w4 = {.title = L"PlaceEnumFail", .width = 200, .height = 150, .paint = tm_paint};
    if (!im_window_set_placement(&w4, &req_down_api) || !im_window_open(&w4, false)) {
        im_win_test_set_placement_monitor_ops(NULL);
        write_str("placement: monitor enum failure should degrade cleanly on open\n");
        return 1;
    }
    im_win_test_set_placement_monitor_ops(NULL);
    im_window_close(&w4);

    /* 6. im_win_event_to_input rejects IM_WINDOW_MOVED. */
    im_input_event inp = {0};
    im_event e_mv = {.kind = IM_WINDOW_MOVED, .x = 100, .y = 100};
    if (im_win_event_to_input(&e_mv, &inp)) {
        write_str("placement: im_win_event_to_input must reject IM_WINDOW_MOVED\n");
        return 1;
    }

    return 0;
}

int im_main(void) {
    const wchar_t *cmdline = GetCommandLineW();
    if (wcs_contains(cmdline, L"--minimized-startup")) return run_minimized_startup_mode();
    if (wcs_contains(cmdline, L"--minimized-one-frame")) return run_one_frame_startup_mode(0, "test-windows minimized-one-frame OK\n");
    if (wcs_contains(cmdline, L"--hidden-one-frame")) return run_one_frame_startup_mode(1, "test-windows hidden-one-frame OK\n");
    if (wcs_contains(cmdline, L"--only-pointer-leave")) return test_pointer_leave() != 0 ? 8 : 0;
    if (wcs_contains(cmdline, L"--only-dpi-logical-client-size")) return test_dpi_logical_client_size() != 0 ? 9 : 0;
    if (wcs_contains(cmdline, L"--only-live-client-resize")) return test_live_client_resize() != 0 ? 10 : 0;
    if (wcs_contains(cmdline, L"--only-on-close-callback")) return test_on_close_callback() != 0 ? 11 : 0;
    if (wcs_contains(cmdline, L"--only-cancel-capture")) return test_cancel_capture() != 0 ? 12 : 0;
    if (wcs_contains(cmdline, L"--only-theme-mode")) return test_native_frame_theme_mode() != 0 ? 13 : 0;
    if (wcs_contains(cmdline, L"--only-caption")) return test_frame_and_icons() != 0 ? 4 : 0;
    if (wcs_contains(cmdline, L"--only-mouse-buttons")) return test_mouse_buttons_and_double_click() != 0 ? 14 : 0;
    if (wcs_contains(cmdline, L"--only-key-repeat")) return test_key_repeat_delivery() != 0 ? 15 : 0;
    if (wcs_contains(cmdline, L"--only-minimize-session")) return test_minimize_and_session_lock_events() != 0 ? 16 : 0;
    if (wcs_contains(cmdline, L"--only-placement")) return test_window_placement_and_moved() != 0 ? 17 : 0;

    if (test_popup_placement_oracle() != 0) return 1;
    if (test_native_monitor_collection() != 0) return 5;
    if (test_native_cross_monitor_dpi_move() != 0) return 6;
    if (test_multi_window_and_errors() != 0) return 2;
    if (test_native_popups() != 0) return 3;
    if (test_frame_and_icons() != 0) return 4;
    if (test_activation_and_redraw() != 0) return 7;
    if (test_pointer_leave() != 0) return 8;
    if (test_dpi_logical_client_size() != 0) return 9;
    if (test_live_client_resize() != 0) return 10;
    if (test_on_close_callback() != 0) return 11;
    if (test_cancel_capture() != 0) return 12;
    if (test_native_frame_theme_mode() != 0) return 13;
    if (test_mouse_buttons_and_double_click() != 0) return 14;
    if (test_key_repeat_delivery() != 0) return 15;
    if (test_minimize_and_session_lock_events() != 0) return 16;
    if (test_window_placement_and_moved() != 0) return 17;
    write_str("test-windows OK\n");
    return 0;
}
