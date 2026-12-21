#include <impossible/pointer.h>
#include <impossible/settings.h>
#include <impossible/window.h>
#include "window_state.h"
#include "monitor_lookup.h"
#include <windows.h>
#include <windowsx.h>

#define IM_CLASS L"ImpossibleSDK.Window"
#define IM_MSG_FRAME_WAKE (WM_APP + 1)
#define IM_MSG_REDRAW_RETRY (WM_APP + 2)
#define IM_MSG_LOOP_WAKE (WM_APP + 3)
#define IM_MAX_REDRAW_RETRIES 4u
#define IM_PARENT_TIMER_ID ((UINT_PTR)0x100000003ULL)

/* Only the specialized open functions link these operations. A framed window
   uses neither foreign handles nor foreground and pointer control. */
typedef struct im_window_host_ops {
    bool (*parent_valid)(HWND parent, HWND handle, bool preview);
    bool (*activate)(im_window_state *st, HWND handle);
    void (*cursor)(im_window_state *st);
} im_window_host_ops;

/* Single-UI-thread window bookkeeping (plain statics avoid emitting a native TLS directory). */
static int g_open_windows = 0;
static DWORD g_ui_thread_id = 0u;
static bool g_in_run_loop = false;
static uint64_t g_next_instance_id = 1u;
static im_window *g_run_window = NULL;
static im_window_state *g_run_state = NULL;
static im_window_state *g_capture_owner = NULL;
static uint64_t g_run_id = 0u;
static bool g_run_one_frame = false;
static bool *g_run_orig_painted = NULL;
static bool *g_run_orig_failed = NULL;
static int g_fail_next_create = 0;
static int g_activation_result = -1;
void im_win_test_activation_result(int result) {
    g_activation_result = result;
}
static int g_fail_next_draw = 0;
static bool g_fail_next_present;
static int g_closing_invalidates = 0;
static int g_fail_next_invalidate = 0;
static int g_fail_next_post = 0;
static void (*g_before_show_hook)(im_window *window, HWND hwnd, void *user) = NULL;
static void *g_before_show_user = NULL;
static void (*g_after_show_hook)(im_window *window, HWND hwnd, void *user) = NULL;
static void *g_after_show_user = NULL;
static int g_dwm_dark_fault = 0;
static int *g_dwm_dark_fault_calls = NULL;
static BOOL (*g_track_mouse_event_hook)(LPTRACKMOUSEEVENT tme, void *user) = NULL;
static void *g_track_mouse_event_user = NULL;
static void (*g_drain_hook)(HWND hwnd, int phase, void *user) = NULL;
static void *g_drain_user = NULL;
static int g_fail_next_client_rect = 0;
static int g_dpi_override = 0;
static int g_dpi_fit_fail_window_rect = 0;
static int g_dpi_fit_fail_client_rect = 0;
static int g_dpi_fit_fail_set_window_pos = 0;
static int g_dpi_fit_frame_delta_pass0 = 0;
static bool g_test_fail_release_capture = false;
static bool g_test_fail_cursor_pos = false;
static bool g_override_extra_info = false;
static LPARAM g_override_extra_info_val = 0;

void im_win_test_set_cancel_capture_faults(bool fail_release, bool fail_cursor) {
    g_test_fail_release_capture = fail_release;
    g_test_fail_cursor_pos = fail_cursor;
}

void im_win_test_set_message_extra_info(bool override, LPARAM value) {
    g_override_extra_info = override;
    g_override_extra_info_val = value;
}

static bool is_synthesized_mouse_message(void) {
    LPARAM extra = g_override_extra_info ? g_override_extra_info_val : GetMessageExtraInfo();
    return (((uintptr_t)extra) & 0xFFFFFF00u) == 0xFF515700u;
}

static uint32_t win_mouse_mask_from_wparam(WPARAM wide) {
    uint32_t mask = 0u;
    if ((wide & MK_LBUTTON) != 0) mask |= IM_MOUSE_BUTTON_MASK_PRIMARY;
    if ((wide & MK_RBUTTON) != 0) mask |= IM_MOUSE_BUTTON_MASK_SECONDARY;
    if ((wide & MK_MBUTTON) != 0) mask |= IM_MOUSE_BUTTON_MASK_MIDDLE;
    if ((wide & MK_XBUTTON1) != 0) mask |= IM_MOUSE_BUTTON_MASK_X1;
    if ((wide & MK_XBUTTON2) != 0) mask |= IM_MOUSE_BUTTON_MASK_X2;
    return mask;
}

/* Drain only leading stale button-up messages across all five buttons
   ahead of any subsequent click's button-down or double-click, preserving WM_QUIT and click ordering. */
static void drain_leading_stale_mouse_ups(im_window *window, HWND handle, im_window_state *st, uint64_t sid) {
    for (;;) {
        MSG peek;
        if (!PeekMessageW(&peek, handle, WM_LBUTTONDOWN, WM_XBUTTONDBLCLK, PM_NOREMOVE)) break;
        if (window->state != st || st->instance_id != sid || st->closing || st->close_pending) break;
        if (peek.message == WM_QUIT) break;
        if (peek.message != WM_LBUTTONUP && peek.message != WM_RBUTTONUP && peek.message != WM_MBUTTONUP &&
            peek.message != WM_XBUTTONUP) break;
        MSG drop;
        if (!PeekMessageW(&drop, handle, peek.message, peek.message, PM_REMOVE)) break;
        if (drop.message == WM_QUIT) {
            PostQuitMessage((int)drop.wParam);
            break;
        }
        if (window->state != st || st->instance_id != sid || st->closing || st->close_pending) break;
    }
}

static bool pointer_id_list_has(const uint32_t *ids, uint16_t count, uint32_t id) {
    for (uint16_t i = 0u; i < count; i++) {
        if (ids[i] == id) return true;
    }
    return false;
}

static bool pointer_id_list_add(uint32_t *ids, uint16_t *count, uint32_t id) {
    if (id == 0u) return false;
    if (pointer_id_list_has(ids, *count, id)) return true;
    if (*count >= IM_WIN_MAX_TRACKED_POINTERS) return false;
    ids[*count] = id;
    (*count)++;
    return true;
}

static void pointer_id_list_add_fifo(uint32_t *ids, uint16_t *count, uint32_t id) {
    if (id == 0u || pointer_id_list_has(ids, *count, id)) return;
    if (*count < IM_WIN_MAX_TRACKED_POINTERS) {
        ids[*count] = id;
        (*count)++;
    } else {
        for (uint16_t i = 1u; i < IM_WIN_MAX_TRACKED_POINTERS; i++) ids[i - 1u] = ids[i];
        ids[IM_WIN_MAX_TRACKED_POINTERS - 1u] = id;
    }
}

static bool pointer_id_list_remove(uint32_t *ids, uint16_t *count, uint32_t id) {
    for (uint16_t i = 0u; i < *count; i++) {
        if (ids[i] == id) {
            for (uint16_t j = (uint16_t)(i + 1u); j < *count; j++) ids[j - 1u] = ids[j];
            (*count)--;
            return true;
        }
    }
    return false;
}

void im_win_test_fail_next_create(int fail_flag) {
    g_fail_next_create = fail_flag;
}

void im_win_test_fail_next_present(void) {
    g_fail_next_present = true;
}

void im_win_test_fail_next_draw(int fail_flag) {
    g_fail_next_draw = fail_flag;
}

void im_win_test_reset_closing_invalidates(void) {
    g_closing_invalidates = 0;
}

int im_win_test_closing_invalidates(void) {
    return g_closing_invalidates;
}

void im_win_test_reset_full_invalidates(im_window *window) {
    if (window && window->state) window->state->full_invalidate_count = 0;
}

int im_win_test_full_invalidates(const im_window *window) {
    return (window && window->state) ? window->state->full_invalidate_count : 0;
}

void im_win_test_fail_next_invalidate(int fail_count) {
    g_fail_next_invalidate = fail_count;
}

void im_win_test_fail_next_post(int fail_count) {
    g_fail_next_post = fail_count;
}

void im_win_test_set_before_show_hook(void (*hook)(im_window *window, HWND hwnd, void *user), void *user) {
    g_before_show_hook = hook;
    g_before_show_user = user;
}

void im_win_test_set_after_show_hook(void (*hook)(im_window *window, HWND hwnd, void *user), void *user) {
    g_after_show_hook = hook;
    g_after_show_user = user;
}

typedef HRESULT (WINAPI *dwm_set_attr_fn)(HWND, DWORD, LPCVOID, DWORD);
typedef struct dwm_margins { int left, right, top, bottom; } dwm_margins; /* MARGINS */
typedef HRESULT (WINAPI *dwm_extend_fn)(HWND, const dwm_margins *);

typedef BOOL (WINAPI *dwm_proc_fn)(HWND, UINT, WPARAM, LPARAM, LRESULT *);
typedef HRESULT (WINAPI *dwm_get_attr_fn)(HWND, DWORD, PVOID, DWORD);
static dwm_proc_fn g_dwm_proc;
static dwm_get_attr_fn g_dwm_get_attr;
static bool g_dwm_probed = false;
static dwm_set_attr_fn g_dwm_set_attr = NULL;
static dwm_extend_fn g_dwm_extend = NULL;

#define IM_WM_WTSSESSION_CHANGE 0x02B1u
#define IM_WTS_SESSION_LOCK 0x7u
#define IM_WTS_SESSION_UNLOCK 0x8u
#define IM_NOTIFY_FOR_THIS_SESSION 0u
#define IM_WTS_RETRY_TIMER_ID ((UINT_PTR)0x100000001ULL)
#define IM_WTS_MAX_RETRIES 8u

typedef BOOL (WINAPI *wts_register_fn)(HWND, DWORD);
typedef BOOL (WINAPI *wts_unregister_fn)(HWND);

static bool g_wts_probed = false;
static wts_register_fn g_wts_register = NULL;
static wts_unregister_fn g_wts_unregister = NULL;
static int g_wts_test_fault = 0;
static int g_wts_test_fail_remaining = 0;
static uint32_t g_wts_test_retry_ms = 0u;
static im_win_wts_stats g_wts_stats = {0};

/* Loads "<System32>\\<dll_name>" from the already-loaded kernel32.dll directory so LoadLibraryW
   never searches the executable directory or current directory. Self-contained with no helper calls
   so tests/test_seed.py verifies its entire body verbatim alongside literal-basename call sites. */
static HMODULE im_win_load_system_dll(const wchar_t *dll_name) {
    wchar_t path[512];
    if (!dll_name) return NULL;
    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    if (!k32) return NULL;
    uint32_t len = GetModuleFileNameW(k32, path, 512u);
    if (len == 0u || len >= 512u) return NULL;
    size_t slash = (size_t)-1;
    for (size_t i = 0u; i < (size_t)len; i++) {
        if (path[i] == L'\\' || path[i] == L'/') slash = i;
    }
    if (slash == (size_t)-1) return NULL;
    size_t pos = slash + 1u;
    size_t n = 0u;
    while (dll_name[n] != L'\0') n++;
    if (pos + n + 1u > 512u) return NULL;
    for (size_t i = 0u; i <= n; i++) path[pos + i] = dll_name[i];
    return LoadLibraryW(path);
}

static void wts_probe_once(void) {
    if (g_wts_probed) return;
    g_wts_probed = true;
    if (g_wts_test_fault == 1) {
        g_wts_register = NULL;
        g_wts_unregister = NULL;
        return;
    }
    HMODULE wts = im_win_load_system_dll(L"wtsapi32.dll");
    if (wts) {
        g_wts_register = (wts_register_fn)(void *)GetProcAddress(wts, "WTSRegisterSessionNotification");
        g_wts_unregister = (wts_unregister_fn)(void *)GetProcAddress(wts, "WTSUnRegisterSessionNotification");
    }
    if (g_wts_test_fault == 2) g_wts_register = NULL;
    if (g_wts_test_fault == 3) g_wts_unregister = NULL;
    /* Require both exports before allowing registration so a window can always unregister cleanly. */
    if (!g_wts_register || !g_wts_unregister) {
        g_wts_register = NULL;
        g_wts_unregister = NULL;
    }
}

static void wts_register_window(im_window *window, HWND handle) {
    if (!window || !window->state || !handle) return;
    im_window_state *st = window->state;
    if (st->wts_registered || st->closing || st->close_pending) return;
    if (st->wts_attempt_count >= 1u + IM_WTS_MAX_RETRIES) return;
    wts_probe_once();
    if (!g_wts_register || !g_wts_unregister) return;
    st->wts_attempt_count++;
    g_wts_stats.register_calls++;
    g_wts_stats.last_register_hwnd = handle;
    g_wts_stats.last_register_flags = IM_NOTIFY_FOR_THIS_SESSION;
    BOOL ok = FALSE;
    if (g_wts_test_fault == 5) {
        ok = FALSE;
    } else if (g_wts_test_fault == 4 && g_wts_test_fail_remaining > 0) {
        g_wts_test_fail_remaining--;
        ok = FALSE;
    } else {
        ok = g_wts_register(handle, IM_NOTIFY_FOR_THIS_SESSION);
    }
    if (ok) {
        st->wts_registered = true;
        g_wts_stats.register_ok++;
        if (st->wts_retry_timer_active) {
            st->wts_retry_timer_active = false;
            KillTimer(handle, IM_WTS_RETRY_TIMER_ID);
        }
        return;
    }
    if (st->wts_retry_count < IM_WTS_MAX_RETRIES) {
        uint32_t delay = g_wts_test_retry_ms;
        if (delay == 0u) {
            delay = st->wts_retry_count == 0u ? 250u : (st->wts_retry_count == 1u ? 500u : 1000u);
        }
        st->wts_retry_count++;
        if (SetTimer(handle, IM_WTS_RETRY_TIMER_ID, delay, NULL) != 0) {
            st->wts_retry_timer_active = true;
        }
    }
}

static void wts_unregister_window(im_window *window, HWND handle) {
    if (!window || !window->state) return;
    im_window_state *st = window->state;
    HWND target = handle ? handle : st->native;
    if (st->wts_retry_timer_active) {
        st->wts_retry_timer_active = false;
        if (target) KillTimer(target, IM_WTS_RETRY_TIMER_ID);
    }
    if (st->wts_registered) {
        st->wts_registered = false;
        if (target && g_wts_unregister) {
            g_wts_stats.unregister_calls++;
            g_wts_stats.last_unregister_hwnd = target;
            (void)g_wts_unregister(target);
        }
    }
}

void im_win_test_set_wts_fault(int mode, int fail_count, uint32_t retry_ms) {
    g_wts_test_fault = mode;
    g_wts_test_fail_remaining = fail_count > 0 ? fail_count : 0;
    g_wts_test_retry_ms = retry_ms;
    g_wts_probed = false;
    g_wts_register = NULL;
    g_wts_unregister = NULL;
}

void im_win_test_reset_wts_stats(void) {
    g_wts_stats = (im_win_wts_stats){0};
}

void im_win_test_get_wts_stats(im_win_wts_stats *out) {
    if (out) *out = g_wts_stats;
}

bool im_win_test_is_wts_registered(const im_window *window) {
    return (window && window->state) ? window->state->wts_registered : false;
}

static const im_win_popup_monitor_ops *g_placement_monitor_ops = NULL;
static int g_placement_dpi_override = 0;
static int g_fail_next_placement_pos = 0;

void im_win_test_set_placement_monitor_ops(const im_win_popup_monitor_ops *ops) {
    g_placement_monitor_ops = ops;
}

void im_win_test_set_placement_dpi_override(int dpi) {
    g_placement_dpi_override = dpi;
}

void im_win_test_fail_next_placement_pos(int fail_count) {
    g_fail_next_placement_pos = fail_count;
}

static bool placement_is_valid(const im_window_placement *p) {
    if (!p) return false;
    if (p->width <= 0 || p->width > 32767 || p->height <= 0 || p->height > 32767) return false;
    if (p->dpi < 0 || (p->dpi > 0 && (p->dpi < 96 || p->dpi > 480))) return false;
    if (p->state != IM_WINDOW_NORMAL && p->state != IM_WINDOW_MINIMIZED && p->state != IM_WINDOW_MAXIMIZED) {
        return false;
    }
    return true;
}

bool im_win_clamp_placement_to_work(const im_window_placement *req, const RECT *work, int target_dpi,
                                    int min_outer_w, int min_outer_h, im_window_placement *out) {
    if (!placement_is_valid(req) || !work || !out) return false;
    int64_t work_w = (int64_t)work->right - (int64_t)work->left;
    int64_t work_h = (int64_t)work->bottom - (int64_t)work->top;
    if (work_w <= 0 || work_h <= 0) return false;
    int eff_dpi = target_dpi > 0 ? target_dpi : (req->dpi > 0 ? req->dpi : 96);
    int64_t w = (int64_t)req->width;
    int64_t h = (int64_t)req->height;
    if (req->dpi > 0 && eff_dpi > 0 && req->dpi != eff_dpi) {
        w = (w * (int64_t)eff_dpi + (int64_t)(req->dpi / 2)) / (int64_t)req->dpi;
        h = (h * (int64_t)eff_dpi + (int64_t)(req->dpi / 2)) / (int64_t)req->dpi;
    }
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    if (min_outer_w > 0 && w < (int64_t)min_outer_w) w = (int64_t)min_outer_w;
    if (min_outer_h > 0 && h < (int64_t)min_outer_h) h = (int64_t)min_outer_h;
    /* Work-area size takes precedence over minimum size when a surviving display is smaller. */
    if (w > work_w) w = work_w;
    if (h > work_h) h = work_h;
    if (w > 32767) w = 32767;
    if (h > 32767) h = 32767;
    int64_t left = (int64_t)req->left;
    int64_t top = (int64_t)req->top;
    if (left + w > (int64_t)work->right) left = (int64_t)work->right - w;
    if (left < (int64_t)work->left) left = (int64_t)work->left;
    if (top + h > (int64_t)work->bottom) top = (int64_t)work->bottom - h;
    if (top < (int64_t)work->top) top = (int64_t)work->top;
    out->left = (int)left;
    out->top = (int)top;
    out->width = (int)w;
    out->height = (int)h;
    out->dpi = eff_dpi;
    out->state = (req->state == IM_WINDOW_MINIMIZED) ? IM_WINDOW_NORMAL : req->state;
    return true;
}

static bool consume_dpi_fit_fault(int *counter);

static bool placement_set_window_pos(HWND handle, int left, int top, int width, int height, UINT flags) {
    if (consume_dpi_fit_fault(&g_fail_next_placement_pos)) {
        return false;
    }
    return SetWindowPos(handle, NULL, left, top, width, height, flags) != 0;
}

static bool window_is_live(const im_window *window);
static int effective_window_dpi(const im_window *window, HWND handle);
static int dip_to_px(int dip, int dpi);
static int px_to_dip(int px, int dpi);

static void record_normal_rect_if_normal(im_window *window, HWND handle) {
    if (!window_is_live(window) || !handle) return;
    LONG_PTR style = GetWindowLongPtrW(handle, GWL_STYLE);
    if ((style & (WS_MINIMIZE | WS_MAXIMIZE)) != 0) return;
    RECT rc = {0};
    if (!GetWindowRect(handle, &rc)) return;
    if (rc.right <= rc.left || rc.bottom <= rc.top) return;
    window->state->normal_rect = rc;
    window->state->has_normal_rect = true;
    window->state->normal_dpi = effective_window_dpi(window, handle);
}

static void sync_logical_size_from_client(im_window *window, HWND handle, int dpi) {
    if (!window_is_live(window) || !handle) return;
    RECT cr = {0};
    if (!GetClientRect(handle, &cr)) return;
    int cw = cr.right - cr.left;
    int ch = cr.bottom - cr.top;
    if (cw > 0 && ch > 0) {
        window->state->logical_width = px_to_dip(cw, dpi);
        window->state->logical_height = px_to_dip(ch, dpi);
        window->width = window->state->logical_width;
        window->height = window->state->logical_height;
    }
}

/* A maximized caption has a top resize inset and a minimized window has
   no useful client rectangle. Neither describes the restored frame. */
static SIZE restored_frame(const im_window *window, HWND handle, int dpi) {
    DWORD style = (DWORD)GetWindowLongPtrW(handle, GWL_STYLE) & ~(WS_MAXIMIZE | WS_MINIMIZE);
    DWORD ex = (DWORD)GetWindowLongPtrW(handle, GWL_EXSTYLE);
    RECT frame = {0};
    if (!AdjustWindowRectExForDpi(&frame, style, FALSE, ex, (UINT)dpi)) return (SIZE){0};
    if (window->state && window->state->caption_test && !window->state->caption_fullscreen) frame.top = 0;
    return (SIZE){frame.right - frame.left, frame.bottom - frame.top};
}

static int window_min_outer_px(int min_dip, int dpi, int frame) {
    if (min_dip <= 0) return 0;
    int min_client = dip_to_px(min_dip, dpi);
    int64_t total = (int64_t)min_client + (int64_t)frame;
    return total > 32767 ? 32767 : (int)total;
}

static bool apply_clamped_placement_to_hwnd(im_window *window, HWND handle, const im_window_placement *req,
                                            bool is_initial, RECT *out_work, im_window_state_kind *out_state) {
    if (!window_is_live(window) || !handle || !placement_is_valid(req)) return false;
    im_window_state *st = window->state;
    uint64_t sid = st->instance_id;
    int64_t right64 = (int64_t)req->left + (int64_t)req->width;
    int64_t bottom64 = (int64_t)req->top + (int64_t)req->height;
    int32_t r32 = right64 > 2147483647LL ? 2147483647 : (right64 < -2147483647LL ? -2147483647 : (int32_t)right64);
    int32_t b32 = bottom64 > 2147483647LL ? 2147483647 : (bottom64 < -2147483647LL ? -2147483647 : (int32_t)bottom64);
    HMONITOR target_mon = NULL;
    RECT work = {0};
    if (!im_win_popup_select_native_monitor(g_placement_monitor_ops, req->left, req->top, r32, b32, &target_mon, &work)) {
        return false;
    }
    st->programmatic_move_depth++;
    st->placement_work_active = true;
    st->placement_active_work = work;
    int64_t work_w = (int64_t)work.right - (int64_t)work.left;
    int64_t work_h = (int64_t)work.bottom - (int64_t)work.top;
    int probe_w = req->width;
    int probe_h = req->height;
    if ((int64_t)probe_w > work_w) probe_w = (int)work_w;
    if ((int64_t)probe_h > work_h) probe_h = (int)work_h;
    if (probe_w < 1) probe_w = 1;
    if (probe_h < 1) probe_h = 1;
    /* Step 1: place probe rectangle wholly inside target monitor work area so GetDpiForWindow measures target_mon. */
    bool ok = placement_set_window_pos(handle, (int)work.left, (int)work.top, probe_w, probe_h,
                                       SWP_NOACTIVATE | SWP_NOZORDER);
    if (!ok || window->state != st || st->instance_id != sid || st->closing || st->close_pending) {
        if (window->state == st && st->instance_id == sid) {
            st->placement_work_active = false;
            if (st->programmatic_move_depth > 0) st->programmatic_move_depth--;
        }
        return false;
    }
    int target_dpi = 0;
    if (g_placement_dpi_override > 0) {
        target_dpi = g_placement_dpi_override;
    } else if (g_placement_monitor_ops == NULL && target_mon != NULL) {
        HMONITOR actual_mon = MonitorFromWindow(handle, MONITOR_DEFAULTTONEAREST);
        if (actual_mon == target_mon) {
            target_dpi = (int)GetDpiForWindow(handle);
        } else {
            /* Probe landed on a different monitor; keep target_mon's work area and avoid mixing wrong-monitor DPI. */
            target_dpi = req->dpi > 0 ? req->dpi : 96;
        }
    } else {
        target_dpi = (int)GetDpiForWindow(handle);
    }
    if (target_dpi <= 0) target_dpi = 96;
    SIZE frame = restored_frame(window, handle, target_dpi);
    int min_ow = window_min_outer_px(window->min_width, target_dpi, frame.cx);
    int min_oh = window_min_outer_px(window->min_height, target_dpi, frame.cy);
    im_window_placement clamped = {0};
    if (!im_win_clamp_placement_to_work(req, &work, target_dpi, min_ow, min_oh, &clamped)) {
        st->placement_work_active = false;
        st->programmatic_move_depth--;
        return false;
    }
    /* Step 2: apply clamped outer rectangle at destination DPI. */
    ok = placement_set_window_pos(handle, clamped.left, clamped.top, clamped.width, clamped.height,
                                  SWP_NOACTIVATE | SWP_NOZORDER);
    if (!ok || window->state != st || st->instance_id != sid || st->closing || st->close_pending) {
        if (window->state == st && st->instance_id == sid) {
            st->placement_work_active = false;
            if (st->programmatic_move_depth > 0) st->programmatic_move_depth--;
        }
        return false;
    }
    st->placement_work_active = false;
    st->current_dpi = target_dpi;
    RECT actual = {0};
    if (GetWindowRect(handle, &actual) && actual.right > actual.left && actual.bottom > actual.top) {
        st->normal_rect = actual;
        st->has_normal_rect = true;
        st->normal_dpi = target_dpi;
        st->has_notified_pos = true;
        st->last_notified_left = (int)actual.left;
        st->last_notified_top = (int)actual.top;
    }
    sync_logical_size_from_client(window, handle, target_dpi);
    st->pending_dpi_fit_on_restore = false;
    if (is_initial) st->skip_initial_dpi_fit = true;
    st->programmatic_move_depth--;
    if (out_work) *out_work = work;
    if (out_state) *out_state = clamped.state;
    return true;
}

void im_win_test_set_dwm_dark_fault(int mode, int *out_calls) {
    g_dwm_dark_fault = mode;
    g_dwm_dark_fault_calls = out_calls;
    g_dwm_probed = false;
    g_dwm_set_attr = NULL;
    g_dwm_extend = NULL;
}

void im_win_test_set_track_mouse_event_hook(BOOL (*hook)(LPTRACKMOUSEEVENT tme, void *user), void *user) {
    g_track_mouse_event_hook = hook;
    g_track_mouse_event_user = user;
}

void im_win_test_set_drain_hook(void (*hook)(HWND hwnd, int phase, void *user), void *user) {
    g_drain_hook = hook;
    g_drain_user = user;
}

void im_win_test_fail_next_client_rect(int fail_count) {
    g_fail_next_client_rect = fail_count;
}

void im_win_test_set_dpi_override(int dpi) {
    g_dpi_override = dpi;
}

void im_win_test_set_dpi_fit_faults(int fail_window_rect, int fail_client_rect,
                                    int fail_set_window_pos, int frame_delta_pass0) {
    g_dpi_fit_fail_window_rect = fail_window_rect;
    g_dpi_fit_fail_client_rect = fail_client_rect;
    g_dpi_fit_fail_set_window_pos = fail_set_window_pos;
    g_dpi_fit_frame_delta_pass0 = frame_delta_pass0;
}

static int effective_window_dpi(const im_window *window, HWND handle) {
    if (window && window->state && window->state->current_dpi > 0) {
        return window->state->current_dpi;
    }
    if (g_dpi_override > 0) return g_dpi_override;
    int dpi = handle ? (int)GetDpiForWindow(handle) : 96;
    return dpi > 0 ? dpi : 96;
}

static int dip_to_px(int dip, int dpi) {
    if (dip <= 0) return 0;
    if (dpi <= 0) dpi = 96;
    int64_t px = ((int64_t)dip * (int64_t)dpi + 48) / 96;
    if (px < 1) px = 1;
    if (px > 2147483647LL) px = 2147483647LL;
    return (int)px;
}

static int px_to_dip(int px, int dpi) {
    if (px <= 0) return 0;
    if (dpi <= 0) dpi = 96;
    int64_t dip = ((int64_t)px * 96 + (int64_t)(dpi / 2)) / (int64_t)dpi;
    if (dip < 1) dip = 1;
    if (dip > 32767) dip = 32767;
    return (int)dip;
}

static bool consume_dpi_fit_fault(int *counter) {
    if (*counter > 0) {
        (*counter)--;
        return true;
    }
    if (*counter < 0) {
        (*counter)++;
        if (*counter == 0) *counter = 1;
        return false;
    }
    return false;
}

static bool fit_client_for_dpi(im_window *window, HWND handle, int logical_w, int logical_h,
                               int dpi, const RECT *anchor_outer, uint32_t expected_gen) {
    if (!window || !handle || !window->state) return false;
    im_window_state *st = window->state;
    if (st->skip_initial_dpi_fit) {
        st->skip_initial_dpi_fit = false;
        return true;
    }
    uint64_t sid = st->instance_id;
    if (dpi <= 0) dpi = effective_window_dpi(window, handle);
    int target_cw = dip_to_px(logical_w, dpi);
    int target_ch = dip_to_px(logical_h, dpi);
    if (window->min_width > 0) {
        int min_cw = dip_to_px(window->min_width, dpi);
        if (target_cw < min_cw) target_cw = min_cw;
    }
    if (window->min_height > 0) {
        int min_ch = dip_to_px(window->min_height, dpi);
        if (target_ch < min_ch) target_ch = min_ch;
    }
    if (target_cw < 1) target_cw = 1;
    if (target_ch < 1) target_ch = 1;

    uint32_t my_gen = expected_gen != 0u ? expected_gen : ++st->dpi_fit_gen;
    bool ok = true;
    st->dpi_change_depth++;
    for (int pass = 0; pass < 2; pass++) {
        if (window->state != st || st->instance_id != sid || st->closing || st->close_pending ||
            st->dpi_fit_gen != my_gen) {
            break;
        }
        if ((GetWindowLongPtrW(handle, GWL_STYLE) & (WS_MAXIMIZE | WS_MINIMIZE)) != 0) {
            st->pending_dpi_fit_on_restore = true;
            break;
        }
        RECT outer = {0, 0, 0, 0}, inner = {0, 0, 0, 0};
        BOOL got_outer = consume_dpi_fit_fault(&g_dpi_fit_fail_window_rect) ? FALSE : GetWindowRect(handle, &outer);
        BOOL got_inner = FALSE;
        if (got_outer) {
            got_inner = consume_dpi_fit_fault(&g_dpi_fit_fail_client_rect) ? FALSE : GetClientRect(handle, &inner);
        }
        if (!got_outer || !got_inner) {
            ok = false;
            break;
        }
        int fw = (outer.right - outer.left) - inner.right;
        int fh = (outer.bottom - outer.top) - inner.bottom;
        if (pass == 0 && g_dpi_fit_frame_delta_pass0 != 0) {
            int delta = g_dpi_fit_frame_delta_pass0;
            g_dpi_fit_frame_delta_pass0 = 0;
            fw -= delta;
            fh -= delta;
        }
        if (fw < 0) fw = 0;
        if (fh < 0) fh = 0;
        if (pass == 1 && inner.right == target_cw && inner.bottom == target_ch) break;
        UINT flags = SWP_NOZORDER | SWP_NOACTIVATE;
        int x = 0, y = 0;
        if (pass == 0 && anchor_outer) {
            x = anchor_outer->left;
            y = anchor_outer->top;
        } else {
            flags |= SWP_NOMOVE;
        }
        BOOL moved = consume_dpi_fit_fault(&g_dpi_fit_fail_set_window_pos)
            ? FALSE
            : SetWindowPos(handle, NULL, x, y, target_cw + fw, target_ch + fh, flags);
        if (!moved) {
            ok = false;
            break;
        }
    }
    if (window->state == st && st->instance_id == sid && st->dpi_change_depth > 0) {
        st->dpi_change_depth--;
    }
    return ok;
}

static bool window_is_live(const im_window *window) {
    return window && window->state && window->state->native &&
           !window->state->closing && !window->state->close_pending;
}

static BOOL CALLBACK find_monitor(HMONITOR monitor, HDC dc, LPRECT bounds, LPARAM context) {
    (void)dc;
    (void)bounds;
    monitor_lookup *query = (monitor_lookup *)context;
    MONITORINFOEXW info = {.cbSize = sizeof info};
    if (!GetMonitorInfoW(monitor, (MONITORINFO *)&info)) return FALSE;
    bool primary = (info.dwFlags & MONITORINFOF_PRIMARY) != 0;
    if (!im_monitor_select(query, primary)) return TRUE;
    RECT r = info.rcMonitor;
    DEVMODEW mode = {.dmSize = sizeof mode};
    unsigned hz = 0;
    if (EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode))
        hz = mode.dmDisplayFrequency;
    im_monitor_bounds(query, r.left, r.top, r.right, r.bottom, hz);
    return FALSE;
}

bool im_window_monitor(unsigned index, im_monitor *out) {
    if (!out) return false;
    monitor_lookup query = {.index = index};
    EnumDisplayMonitors(NULL, NULL, find_monitor, (LPARAM)&query);
    if (query.result.width <= 0 || query.result.height <= 0) return false;
    *out = query.result;
    return true;
}

static POINT g_pointer_sample;
static bool g_have_pointer_sample;
void im_win_test_pointer_sample(const POINT *point) {
    g_have_pointer_sample = point != NULL;
    if (point) g_pointer_sample = *point;
}

bool im_window_pointer_position(int *x, int *y) {
    POINT pt;
    if (!x || !y || g_test_fail_cursor_pos) return false;
    if (g_have_pointer_sample) pt = g_pointer_sample;
    else if (!GetCursorPos(&pt)) return false;
    *x = pt.x;
    *y = pt.y;
    return true;
}

static void apply_fullscreen_cursor(im_window_state *st) {
    POINT pt;
    if (GetCursorPos(&pt) && WindowFromPoint(pt) == st->native)
        SetCursor(st->hide_cursor ? NULL : st->cursor);
}

bool im_window_hide_cursor(im_window *window, bool hide) {
    if (!window_is_live(window) || !window->state->fullscreen || GetCurrentThreadId() != g_ui_thread_id)
        return false;
    window->state->hide_cursor = hide;
    window->state->host_ops->cursor(window->state);
    return true;
}

static BOOL call_track_mouse_event(LPTRACKMOUSEEVENT tme) {
    if (g_track_mouse_event_hook) return g_track_mouse_event_hook(tme, g_track_mouse_event_user);
    return TrackMouseEvent(tme);
}

static bool drain_stale_mouse_leave(HWND handle) {
    MSG stale;
    bool drained = false;
    while (PeekMessageW(&stale, handle, WM_MOUSELEAVE, WM_MOUSELEAVE, PM_NOREMOVE)) {
        if (stale.message != WM_MOUSELEAVE) break;
        if (g_drain_hook) g_drain_hook(handle, 0, g_drain_user);
        if (!PeekMessageW(&stale, handle, WM_MOUSELEAVE, WM_MOUSELEAVE, PM_REMOVE)) break;
        if (stale.message == WM_QUIT) {
            PostQuitMessage((int)stale.wParam);
            break;
        }
        drained = true;
    }
    if (g_drain_hook) g_drain_hook(handle, 1, g_drain_user);
    return drained;
}

static void arm_mouse_leave(im_window *window, HWND handle) {
    if (!window_is_live(window) || window->state->mouse_leave_armed || window->state->mouse_captured) return;
    TRACKMOUSEEVENT tme = {
        .cbSize = sizeof(tme),
        .dwFlags = TME_LEAVE,
        .hwndTrack = handle,
        .dwHoverTime = 0
    };
    if (call_track_mouse_event(&tme) && window_is_live(window)) {
        window->state->mouse_leave_armed = true;
    }
}

static void cancel_mouse_leave(im_window *window, HWND handle) {
    if (!window_is_live(window) || !window->state->mouse_leave_armed) return;
    TRACKMOUSEEVENT tme = {
        .cbSize = sizeof(tme),
        .dwFlags = TME_LEAVE | TME_CANCEL,
        .hwndTrack = handle,
        .dwHoverTime = 0
    };
    (void)call_track_mouse_event(&tme);
    if (window_is_live(window)) {
        window->state->mouse_leave_armed = false;
    }
}

/* DWM includes a transparent margin around the three buttons. Use their
   accessibility bounds to reserve only the actual controls horizontally. */
static bool caption_strip(HWND handle, RECT *strip) {
    RECT outer;
    POINT origin = {0};
    if (!g_dwm_get_attr || FAILED(g_dwm_get_attr(handle, 5u, strip, sizeof(*strip))) ||
        strip->right <= strip->left || strip->bottom <= strip->top ||
        !GetWindowRect(handle, &outer) || !ClientToScreen(handle, &origin)) return false;
    TITLEBARINFOEX info = {.cbSize = sizeof(info)};
    DefWindowProcW(handle, WM_GETTITLEBARINFOEX, 0, (LPARAM)&info);
    RECT first = info.rgrect[2], last = info.rgrect[5];
    strip->left += outer.left - origin.x;
    strip->right += outer.left - origin.x;
    strip->top += outer.top - origin.y;
    strip->bottom += outer.top - origin.y;
    if (first.right > first.left && last.right > last.left) {
        int left = (first.left < last.left ? first.left : last.left) - origin.x;
        int right = (first.right > last.right ? first.right : last.right) - origin.x;
        if (left >= strip->left && right <= strip->right) {
            strip->left = left;
            strip->right = right;
        }
    }
    return true;
}

/* DWM can decline a hit on a desktop without composition. Use the frame's
   accessibility rectangles in screen coordinates before consulting the app. */
static int native_button_at(HWND handle, POINT point) {
    TITLEBARINFOEX info = {.cbSize = sizeof(info)};
    DefWindowProcW(handle, WM_GETTITLEBARINFOEX, 0, (LPARAM)&info);
    /* On extended frames the accessibility rectangles can end above
       the glyph centers. DWM supplies the composed strip in window space.
       Keep each accessible button's horizontal bounds and identity. */
    RECT strip, outer;
    bool composed = g_dwm_get_attr && SUCCEEDED(g_dwm_get_attr(handle, 5u, &strip, sizeof(strip))) &&
                    strip.right > strip.left && strip.bottom > strip.top && GetWindowRect(handle, &outer);
    if (composed && (point.x < outer.left + strip.left || point.x >= outer.left + strip.right))
        return HTNOWHERE;
    for (int i = 2; i <= 5; ++i) {
        RECT r = info.rgrect[i];
        if (composed) {
            r.top = outer.top + strip.top;
            r.bottom = outer.top + strip.bottom;
        }
        if (point.x >= r.left && point.x < r.right && point.y >= r.top && point.y < r.bottom) {
            if (i == 2) return HTMINBUTTON;
            if (i == 3) return HTMAXBUTTON;
            if (i == 5) return HTCLOSE;
        }
    }
    return HTNOWHERE;
}

static LRESULT caption_hit(const im_window *window, HWND handle, int x, int y) {
    if (x < 0 || y < 0) return HTCLIENT;
    im_window_state *st = window->state;
    int dpi = (int)GetDpiForWindow(handle);
    if (dpi <= 0) dpi = 96;
    if (!st || !st->caption_test)
        return y < dip_to_px(window->title_bar_height, dpi) ? HTCAPTION : HTCLIENT;
    if (y >= dip_to_px(st->caption_height, dpi)) return HTCLIENT;
    switch (st->caption_test(window, x, y, (unsigned)dpi)) {
    case IM_CAPTION_ICON: return HTSYSMENU;
    case IM_CAPTION_CLIENT: return HTCLIENT;
    case IM_CAPTION_DRAG: return HTCAPTION;
    default: return HTCLIENT;
    }
}

static bool point_in_interactive_client(const im_window *window, HWND handle, int x, int y) {
    if (g_fail_next_client_rect > 0) {
        g_fail_next_client_rect--;
        return false;
    }
    RECT rc = {0};
    if (!GetClientRect(handle, &rc) || rc.right <= 0 || rc.bottom <= 0) return false;
    return x >= 0 && x < rc.right && y >= 0 && y < rc.bottom && caption_hit(window, handle, x, y) == HTCLIENT;
}

static bool native_is_active_for_hwnd(const im_window *window, HWND handle, HWND active_hwnd) {
    if (!handle || !active_hwnd) return false;
    bool match = (active_hwnd == handle) || im_win_popup_is_owned_hwnd(window, active_hwnd);
    if (!match) return false;
    return (GetWindowLongPtrW(handle, GWL_STYLE) & WS_MINIMIZE) == 0;
}

static bool native_window_is_active(const im_window *window, HWND handle) {
    return native_is_active_for_hwnd(window, handle, GetActiveWindow());
}

bool im_win_test_native_active_for_hwnd(const im_window *window, HWND active_hwnd) {
    if (!window_is_live(window)) return false;
    return native_is_active_for_hwnd(window, window->state->native, active_hwnd);
}

bool im_window_is_active(const im_window *window) {
    return window_is_live(window) && window->active;
}

static bool post_msg_checked(HWND handle, UINT msg, WPARAM w, LPARAM l) {
    if (g_fail_next_post > 0) {
        g_fail_next_post--;
        return false;
    }
    return PostMessageW(handle, msg, w, l) != 0;
}

static bool one_frame_is_settled(const im_window *window, const im_window_state *st) {
    if (!window || !st || !st->native || st->closing || st->close_pending || window->failed) return false;
    if ((GetWindowLongPtrW(st->native, GWL_STYLE) & (WS_MINIMIZE | WS_VISIBLE)) != WS_VISIBLE) return false;
    if (!window->painted || st->redraw_retry_pending || st->partial_active_dirty || !st->has_full_paint) return false;
    if (st->painted_epoch != st->activation_epoch || st->painted_active != window->active) return false;
    RECT rc = {0, 0, 0, 0};
    if (!GetClientRect(st->native, &rc) || rc.right <= 0 || rc.bottom <= 0) return false;
    float scale = (float)GetDpiForWindow(st->native) / 96.0f;
    return rc.right == window->last_width && rc.bottom == window->last_height && scale == window->last_scale;
}

static bool one_frame_is_terminal(const im_window *window, const im_window_state *st) {
    if (!window || !st || !st->native || st->closing || st->close_pending || window->failed) return true;
    if (st->redraw_retry_pending && !st->redraw_retry_posted) return true;
    if ((GetWindowLongPtrW(st->native, GWL_STYLE) & (WS_MINIMIZE | WS_VISIBLE)) != WS_VISIBLE) return true;
    RECT rc = {0, 0, 0, 0};
    if (!GetClientRect(st->native, &rc) || rc.right <= 0 || rc.bottom <= 0) return true;
    return false;
}

void im_win_maybe_wake_loop(void) {
    if (!g_in_run_loop) return;
    bool should_wake = (g_open_windows == 0);
    if (!should_wake && g_run_window) {
        if (g_run_window->state != g_run_state || !g_run_state || g_run_state->instance_id != g_run_id ||
            g_run_state->closing || g_run_state->close_pending || g_run_window->failed) {
            should_wake = true;
        } else if (g_run_one_frame &&
                   (one_frame_is_settled(g_run_window, g_run_state) ||
                    one_frame_is_terminal(g_run_window, g_run_state))) {
            should_wake = true;
        }
    }
    if (should_wake) {
        (void)PostMessageW(NULL, IM_MSG_LOOP_WAKE, 0, 0);
    }
}

/* Sole owner-side InvalidateRect call site in src/window.c: enforces closing-owner rejection and bounded retry. */
static bool window_invalidate_native(im_window *window, HWND handle, const RECT *rect) {
    if (!window || !window->state || window->state->closing || window->state->close_pending) {
        g_closing_invalidates++;
        return false;
    }
    bool ok = false;
    if (g_fail_next_invalidate > 0) {
        g_fail_next_invalidate--;
    } else {
        ok = InvalidateRect(handle, rect, FALSE) != 0;
    }
    if (ok) {
        if (!rect) {
            window->state->full_invalidate_count++;
            window->state->redraw_retry_pending = false;
            window->state->redraw_retry_posted = false;
            window->state->redraw_retry_attempts = 0u;
        }
        return true;
    }
    window->last_error = IM_WINDOW_ERR_DRAW_FAILED;
    window->state->invalidate_fail_seq++;
    window->pending_count = 0;
    window->pending_overflow = true;
    window->state->redraw_retry_pending = true;
    if (!window->state->redraw_retry_posted && window->state->redraw_retry_attempts < IM_MAX_REDRAW_RETRIES) {
        window->state->redraw_retry_attempts++;
        window->state->redraw_retry_posted = post_msg_checked(handle, IM_MSG_REDRAW_RETRY, 0, 0);
    }
    return false;
}

static bool window_invalidate_full(im_window *window, HWND handle) {
    if (!handle || !window || !window->state || window->state->closing || window->state->close_pending) return false;
    window->pending_count = 0;
    window->pending_overflow = true;
    return window_invalidate_native(window, handle, NULL);
}

static void retry_pending_full_redraw(im_window *window, HWND handle) {
    if (window_is_live(window) && window->state->redraw_retry_pending && !window->state->redraw_retry_posted) {
        (void)window_invalidate_full(window, handle);
    }
}

const char *im_window_error_name(im_window_error error) {
    switch (error) {
    case IM_WINDOW_OK: return "ok";
    case IM_WINDOW_ERR_NULL_WINDOW: return "null_window";
    case IM_WINDOW_ERR_INVALID_SIZE: return "invalid_size";
    case IM_WINDOW_ERR_MISSING_PAINT: return "missing_paint";
    case IM_WINDOW_ERR_ALREADY_OPEN: return "already_open";
    case IM_WINDOW_ERR_CLASS_REGISTER: return "class_register";
    case IM_WINDOW_ERR_OUT_OF_MEMORY: return "out_of_memory";
    case IM_WINDOW_ERR_CREATE_FAILED: return "create_failed";
    case IM_WINDOW_ERR_DRAW_FAILED: return "draw_failed";
    case IM_WINDOW_ERR_NOT_OPEN: return "not_open";
    case IM_WINDOW_ERR_OWNER_NOT_OPEN: return "owner_not_open";
    case IM_WINDOW_ERR_LOOP_ACTIVE: return "loop_active";
    default: return "unknown";
    }
}

im_window_error im_window_last_error(const im_window *window) {
    return window ? window->last_error : IM_WINDOW_ERR_NULL_WINDOW;
}

int im_window_open_count(void) {
    if (g_open_windows <= 0 || GetCurrentThreadId() != g_ui_thread_id) return 0;
    return g_open_windows;
}

static void fail(im_window *window) {
    window->failed = true;
    window->active = false;
    window->last_error = IM_WINDOW_ERR_DRAW_FAILED;
    if (window->state) {
        window->state->close_pending = true;
    }
}

static void detach_window_worker(im_window_state *st) {
    if (!st || !st->worker_detach_fn) return;
    if (st->native) KillTimer(st->native, IM_WORKER_RETRY_TIMER_ID);
    void (*fn)(void *) = st->worker_detach_fn;
    void *ctx = st->worker_ctx;
    st->worker_drain_fn = NULL;
    st->worker_detach_fn = NULL;
    st->worker_ctx = NULL;
    fn(ctx);
}

static void detach_window_uia(im_window_state *st) {
    if (!st || !st->uia_detach_fn) return;
    void (*fn)(void *) = st->uia_detach_fn;
    void *ctx = st->uia_ctx;
    st->uia_getobject_fn = NULL;
    st->uia_dispatch_fn = NULL;
    st->uia_detach_fn = NULL;
    st->uia_ctx = NULL;
    fn(ctx);
}

bool im_win_is_ui_thread(void) {
    return g_ui_thread_id == 0u || GetCurrentThreadId() == g_ui_thread_id;
}

static void finish_window_teardown(im_window *window) {
    if (!window) return;
    im_window_state *st = window->state;
    bool was_failed = window->failed;
    if (st && g_run_window == window && g_run_state == st && st->instance_id == g_run_id) {
        if (g_run_orig_painted) *g_run_orig_painted = window->painted;
        if (g_run_orig_failed) *g_run_orig_failed = window->failed;
    }
    if (st) {
        if (g_capture_owner == st) g_capture_owner = NULL;
        st->closing = true;
        window->active = false;
        if (window->failed && !st->opening && window->event) {
            st->dispatch_depth++;
            window->event(window, &(im_event){.kind = IM_WINDOW_FAILED});
            st->dispatch_depth--;
        }
        detach_window_worker(st);
        detach_window_uia(st);
        st->dispatch_depth++;
        im_win_popup_dismiss_for_owner(window);
        st->dispatch_depth--;
        HWND native = st->native;
        if (native) {
            if (st->hide_cursor) {
                st->hide_cursor = false;
                st->host_ops->cursor(st);
            }
            if (st->host_parent) KillTimer(native, IM_PARENT_TIMER_ID);
            wts_unregister_window(window, native);
            st->native = NULL;
            SetWindowLongPtrW(native, GWLP_USERDATA, 0);
            DestroyWindow(native);
        } else {
            wts_unregister_window(window, NULL);
        }
        if (st->icon) {
            DestroyIcon(st->icon);
            st->icon = NULL;
        }
        if (st->registered_open) {
            st->registered_open = false;
            if (g_open_windows > 0) g_open_windows--;
            if (g_open_windows == 0) {
                g_ui_thread_id = 0u;
            }
            if (g_in_run_loop) {
                (void)PostMessageW(NULL, IM_MSG_LOOP_WAKE, 0, 0);
            }
        }
        window->state = NULL;
        HeapFree(GetProcessHeap(), 0, st);
    }
    window->active = false;
    window->applied_backdrop = IM_BACKDROP_NONE;
    window->backdrop_active = false;
    window->frame_timer_active = false;
    window->frame_timer_is_posted = false;
    window->pending_count = 0;
    window->pending_overflow = false;
    if (window->buffer) VirtualFree(window->buffer, 0, MEM_RELEASE);
    window->buffer = NULL;
    window->capacity = 0;
    if (was_failed || window->failed) {
        window->failed = true;
        window->last_error = IM_WINDOW_ERR_DRAW_FAILED;
    }
}

static bool blit_rect(HDC screen, const im_canvas *canvas, im_dirty_rect r) {
    int rw = r.right - r.left;
    int rh = r.bottom - r.top;
    if (rw <= 0 || rh <= 0) return true;
    BITMAPINFO format = {.bmiHeader = {.biSize = sizeof(BITMAPINFOHEADER), .biWidth = canvas->width,
                                       .biHeight = -rh, .biPlanes = 1, .biBitCount = 32, .biCompression = BI_RGB}};
    const uint32_t *band = canvas->pixels + (size_t)r.top * (size_t)canvas->width;
    if (g_fail_next_present) {
        g_fail_next_present = false;
        return false;
    }
    int rows = SetDIBitsToDevice(screen, r.left, r.top, (DWORD)rw, (DWORD)rh,
                                 r.left, 0, 0, (UINT)rh, band, &format, DIB_RGB_COLORS);
    return rows == rh;
}

static bool send(im_window *window, HWND handle, im_event event);
static void apply_native_frame_theme(const im_window *window, HWND handle, im_theme system_theme);

static bool sync_window_number_format(im_window *window, HWND handle, bool notify_if_changed) {
    if (!window || !window->state) return false;
    im_window_state *st = window->state;
    im_number_format fresh;
    if (!im_number_format_read(&fresh)) {
        st->number_format_retry_pending = true;
        return false;
    }
    st->number_format_retry_pending = false;
    im_number_format prev;
    if (st->has_number_format) {
        prev = st->last_number_format;
    } else {
        im_number_format_default(&prev);
    }
    bool changed = !im_win_number_format_equal(&prev, &fresh);
    st->last_number_format = fresh;
    st->has_number_format = true;
    if (notify_if_changed && changed && !st->opening && !st->closing && !st->close_pending) {
        im_event nev = {.kind = IM_NUMBER_FORMAT_CHANGED, .active = window->active};
        send(window, handle, nev);
    }
    return true;
}

static bool settingchange_is_intl(LPARAM lparam) {
    if (lparam == 0) return true;
    const wchar_t *s = (const wchar_t *)lparam;
    const wchar_t target[5] = { L'i', L'n', L't', L'l', L'\0' };
    for (int i = 0; i < 5; i++) {
        wchar_t c = s[i];
        if (c >= L'A' && c <= L'Z') c = (wchar_t)(c + (L'a' - L'A'));
        if (c != target[i]) return false;
    }
    return true;
}

static bool sync_window_palette(im_window *window, HWND handle, bool notify_if_changed) {
    if (!window || !window->state) return false;
    im_appearance fresh;
    bool accent_fb = false;
    if (!im_win_read_appearance_with_ops(NULL, &fresh, &accent_fb)) {
        window->state->palette_retry_pending = true;
        bool hc = false;
        if (im_win_is_high_contrast_with_ops(NULL, &hc) && hc) {
            window->state->last_frame_system_theme = IM_CONTRAST;
            window->state->has_frame_system_theme = true;
            if (handle) apply_native_frame_theme(window, handle, IM_CONTRAST);
        } else if (!window->state->has_palette && handle) {
            window->state->last_frame_system_theme = IM_LIGHT;
            window->state->has_frame_system_theme = true;
            apply_native_frame_theme(window, handle, IM_LIGHT);
        }
        return false;
    }
    window->state->palette_retry_pending = accent_fb;
    if (accent_fb && window->state->has_palette && !window->state->last_accent_fallback) {
        /* Retain the whole last complete published snapshot until retry recovers a complete read;
           never publish a mixed snapshot combining new mode/contrast with old accent slots.
           Still keep the independent native frame theme synchronized on both contrast entry and exit. */
        window->state->last_frame_system_theme = fresh.palette.theme;
        window->state->has_frame_system_theme = true;
        if (handle) apply_native_frame_theme(window, handle, fresh.palette.theme);
        return false;
    }
    if (window->state->has_palette &&
        im_appearance_equal(&fresh, &window->state->last_appearance)) {
        /* An equal-value complete recovery must clear last_accent_fallback while keeping zero damage,
           and restore the native frame theme if a prior accent-fallback contrast read cleared it. */
        window->state->last_accent_fallback = accent_fb;
        window->state->last_frame_system_theme = fresh.palette.theme;
        window->state->has_frame_system_theme = true;
        if (handle) apply_native_frame_theme(window, handle, fresh.palette.theme);
        return false;
    }
    bool trans_changed = !window->state->has_palette ||
                         (fresh.transparency_enabled != window->state->last_transparency);
    window->state->last_appearance = fresh;
    window->state->last_palette = fresh.palette;
    window->state->last_transparency = fresh.transparency_enabled;
    window->state->last_accent_fallback = accent_fb;
    window->state->last_frame_system_theme = fresh.palette.theme;
    window->state->has_frame_system_theme = true;
    window->state->has_palette = true;
    if (handle) apply_native_frame_theme(window, handle, fresh.palette.theme);
    if (notify_if_changed && handle && window && window->state &&
        !window->state->closing && !window->state->close_pending && !window->state->opening) {
        im_window_state *st = window->state;
        uint64_t sid = st->instance_id;
        bool prev_damaged = window->event_damaged;
        window->event_damaged = false;
        im_event tev = {.kind = IM_THEME_CHANGED, .active = window->active};
        bool handled = window->event && window->event(window, &tev);
        bool damaged_by_handler = window->event_damaged;
        window->event_damaged = prev_damaged;
        if (window->state != st || st->instance_id != sid || st->closing || st->close_pending) {
            return true;
        }
        /* A transparency change affects the whole Mica/acrylic frame and always needs full-client
           invalidation independently of any partial control damage recorded by the handler; otherwise
           preserve precise handler damage and full-repaint only when the event was unhandled. */
        if (trans_changed || (!damaged_by_handler && !handled)) {
            (void)window_invalidate_full(window, handle);
        }
    }
    return true;
}

static void paint(im_window *window, HWND handle) {
    if (!window_is_live(window)) {
        PAINTSTRUCT dummy;
        HDC hdc = BeginPaint(handle, &dummy);
        if (hdc) EndPaint(handle, &dummy);
        return;
    }
    im_window_state *st = window->state;
    uint64_t sid = st->instance_id;
    if (st->palette_retry_pending) {
        sync_window_palette(window, handle, true);
        if (window->state != st || st->instance_id != sid || st->closing || st->close_pending) {
            PAINTSTRUCT dummy;
            HDC hdc = BeginPaint(handle, &dummy);
            if (hdc) EndPaint(handle, &dummy);
            return;
        }
    }
    if (st->opening) {
        bool nat_active = native_window_is_active(window, handle);
        if (window->active != nat_active) {
            window->active = nat_active;
            st->activation_epoch++;
        }
    }
    PAINTSTRUCT state;
    RECT area;
    HDC screen = BeginPaint(handle, &state);
    if (!screen) {
        fail(window);
        return;
    }
    GetClientRect(handle, &area);
    float scale = (float)GetDpiForWindow(handle) / 96.0f;
    bool is_nested = st->paint_depth > 0;
    if (is_nested) {
        st->nested_paint_occurred = true;
    }
    bool resized_or_new = (is_nested || !window->buffer || area.right != window->last_width ||
                           area.bottom != window->last_height || scale != window->last_scale);
    int dl = state.rcPaint.left < 0 ? 0 : state.rcPaint.left;
    int dt = state.rcPaint.top < 0 ? 0 : state.rcPaint.top;
    int dr = state.rcPaint.right > area.right ? area.right : state.rcPaint.right;
    int db = state.rcPaint.bottom > area.bottom ? area.bottom : state.rcPaint.bottom;
    if (resized_or_new) {
        dl = 0; dt = 0; dr = area.right; db = area.bottom;
    }

    im_dirty_rect local_rects[IM_WINDOW_MAX_DIRTY_RECTS];
    int local_count = 0;
    bool use_pending = (!resized_or_new && !window->pending_overflow && window->pending_count > 0);
    if (use_pending) {
        int ul = area.right, ut = area.bottom, ur = 0, ub = 0;
        for (int i = 0; i < window->pending_count; i++) {
            im_dirty_rect r = window->pending_rects[i];
            if (r.left < 0) r.left = 0;
            if (r.top < 0) r.top = 0;
            if (r.right > area.right) r.right = area.right;
            if (r.bottom > area.bottom) r.bottom = area.bottom;
            if (r.left < r.right && r.top < r.bottom) {
                local_rects[local_count++] = r;
                if (r.left < ul) ul = r.left;
                if (r.top < ut) ut = r.top;
                if (r.right > ur) ur = r.right;
                if (r.bottom > ub) ub = r.bottom;
            }
        }
        /* If Windows reported external exposure outside our queued rects, fall back to rcPaint. */
        if (local_count == 0 || dl < ul || dt < ut || dr > ur || db > ub) {
            use_pending = false;
            local_count = 0;
        }
    }
    if (!is_nested) {
        window->pending_count = 0;
        window->pending_overflow = false;
    }

    im_dirty_rect single_rect = {dl, dt, dr, db};
    const im_dirty_rect *rects_ptr = use_pending ? local_rects : &single_rect;
    int rects_cnt = use_pending ? local_count : 1;

    bool full = resized_or_new;
    if (!full && !use_pending && dl <= 0 && dt <= 0 && dr >= area.right && db >= area.bottom) {
        full = true;
    } else if (!full && use_pending) {
        for (int i = 0; i < rects_cnt; i++) {
            if (rects_ptr[i].left <= 0 && rects_ptr[i].top <= 0 &&
                rects_ptr[i].right >= area.right && rects_ptr[i].bottom >= area.bottom) {
                full = true;
                break;
            }
        }
    }

    im_canvas canvas = {
        .width = area.right, .height = area.bottom, .scale = scale,
        .dirty = single_rect, .dirty_rects = rects_ptr, .dirty_count = rects_cnt,
        .full_redraw = full
    };
    size_t need = (size_t)canvas.width * (size_t)canvas.height * sizeof(uint32_t);
    uint32_t *temp_buf = NULL;
    uint32_t *target_buf = NULL;
    if (need > 0u) {
        if (is_nested) {
            temp_buf = (uint32_t *)VirtualAlloc(NULL, need, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
            target_buf = temp_buf;
        } else {
            if (need > window->capacity) {
                if (window->buffer) VirtualFree(window->buffer, 0, MEM_RELEASE);
                window->buffer = VirtualAlloc(NULL, need, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
                window->capacity = window->buffer ? need : 0;
            }
            target_buf = window->buffer;
        }
    }
    bool need_post_full_inval = false;
    if (need && !target_buf) {
        fail(window);
    } else if (g_fail_next_draw > 0) {
        g_fail_next_draw--;
        fail(window);
    } else if (need && dr > dl && db > dt) {
        bool paint_active = window->active;
        uint32_t paint_epoch = st->activation_epoch;
        uint32_t paint_fail_seq = st->invalidate_fail_seq;
        bool prev_nested_flag = st->nested_paint_occurred;
        if (!is_nested) st->nested_paint_occurred = false;
        st->paint_depth++;
        canvas.pixels = target_buf;
        if (window->paint) window->paint(window, &canvas);
        bool same_live = (window->state == st && st->instance_id == sid && !st->closing && !st->close_pending);
        if (window->state == st && st->instance_id == sid && st->paint_depth > 0) {
            st->paint_depth--;
        }
        if (!same_live) {
            if (temp_buf) VirtualFree(temp_buf, 0, MEM_RELEASE);
            EndPaint(handle, &state);
            return;
        }
        RECT cur_area = {0, 0, 0, 0};
        GetClientRect(handle, &cur_area);
        float cur_scale = (float)GetDpiForWindow(handle) / 96.0f;
        bool geom_changed = (cur_area.right != canvas.width || cur_area.bottom != canvas.height ||
                             cur_scale != canvas.scale);
        bool nested_happened = (!is_nested && st->nested_paint_occurred);
        if (!is_nested) st->nested_paint_occurred = prev_nested_flag;
        bool epoch_changed = (st->activation_epoch != paint_epoch);
        bool fail_changed = (st->invalidate_fail_seq != paint_fail_seq);
        if (!is_nested && (nested_happened || epoch_changed || geom_changed)) {
            /* Outer paint is superseded by a nested paint, activation change, or resize:
               skip overwriting the screen with stale pixels, leave painted=false, and schedule a settled repaint. */
            window->painted = false;
            st->partial_active_dirty = true;
            need_post_full_inval = true;
        } else {
            /* DWM reads alpha in the glass strip. Ordinary canvases supply
               BGRX, while backdrop canvases already supply premultiplied BGRA. */
            if (!st->caption_fullscreen && st->caption_test) {
                int glass = dip_to_px(st->caption_height, GetDpiForWindow(handle));
                RECT strip;
                bool native = caption_strip(handle, &strip);
                for (int y = single_rect.top; y < single_rect.bottom && y < glass; ++y) {
                    uint32_t *row = canvas.pixels + (size_t)y * canvas.width;
                    for (int x = single_rect.left; x < single_rect.right; ++x) {
                        if (native && y >= strip.top && y < strip.bottom && x >= strip.left && x < strip.right)
                            row[x] = 0;
                        else if (!window->backdrop_active) row[x] |= 0xff000000u;
                    }
                }
            }
            bool ok = blit_rect(screen, &canvas, single_rect);
            if (!ok) {
                fail(window);
            } else if (!is_nested) {
                window->last_width = canvas.width;
                window->last_height = canvas.height;
                window->last_scale = scale;
                window->painted = true;
                if (full && !fail_changed && !st->redraw_retry_pending) {
                    st->has_full_paint = true;
                    st->painted_active = paint_active;
                    st->painted_epoch = paint_epoch;
                    st->partial_active_dirty = false;
                } else if (!full && (!st->has_full_paint || paint_active != st->painted_active)) {
                    st->partial_active_dirty = true;
                }
            }
        }
    }
    if (temp_buf) VirtualFree(temp_buf, 0, MEM_RELEASE);
    EndPaint(handle, &state);
    if (need_post_full_inval && window->state == st && st->instance_id == sid && !st->closing && !st->close_pending) {
        (void)window_invalidate_full(window, handle);
    } else if (window->state == st && st->instance_id == sid && !st->closing && !st->close_pending) {
        retry_pending_full_redraw(window, handle);
    }
}

static uint32_t win_event_now_ms(void) {
    LARGE_INTEGER freq, count;
    if (!QueryPerformanceFrequency(&freq) || freq.QuadPart <= 0) return 1u;
    if (!QueryPerformanceCounter(&count) || count.QuadPart < 0) return 1u;
    uint64_t c = (uint64_t)count.QuadPart;
    uint64_t f = (uint64_t)freq.QuadPart;
    uint32_t ms = (uint32_t)((c / f) * 1000ULL + ((c % f) * 1000ULL) / f);
    return ms ? ms : 1u;
}

static uint32_t current_mods(void) {
    uint32_t mods = 0u;
    if ((GetKeyState(VK_SHIFT) & 0x8000) != 0) mods |= IM_MOD_SHIFT;
    if ((GetKeyState(VK_CONTROL) & 0x8000) != 0) mods |= IM_MOD_CTRL;
    if ((GetKeyState(VK_MENU) & 0x8000) != 0) mods |= IM_MOD_ALT;
    return mods;
}

static bool send(im_window *window, HWND handle, im_event event) {
    if (!window_is_live(window) || window->state->opening) return false;
    im_window_state *st = window->state;
    uint64_t sid = st->instance_id;
    uint32_t entry_epoch = st->activation_epoch;
    uint32_t entry_min_epoch = st->minimize_epoch;
    uint32_t entry_sess_epoch = st->session_lock_epoch;
    if (event.kind != IM_THEME_CHANGED && st->palette_retry_pending) {
        sync_window_palette(window, handle, true);
        if (window->state != st || st->instance_id != sid || st->closing || st->close_pending) {
            return false;
        }
        if (event.kind == IM_WINDOW_ACTIVE_CHANGED && st->activation_epoch != entry_epoch) {
            return false;
        }
        if (event.kind == IM_WINDOW_MINIMIZED_CHANGED && st->minimize_epoch != entry_min_epoch) {
            return false;
        }
        if (event.kind == IM_SESSION_LOCK_CHANGED && st->session_lock_epoch != entry_sess_epoch) {
            return false;
        }
    }
    if (event.kind != IM_NUMBER_FORMAT_CHANGED && st->number_format_retry_pending) {
        sync_window_number_format(window, handle, true);
        if (window->state != st || st->instance_id != sid || st->closing || st->close_pending) {
            return false;
        }
        if (event.kind == IM_WINDOW_ACTIVE_CHANGED && st->activation_epoch != entry_epoch) {
            return false;
        }
        if (event.kind == IM_WINDOW_MINIMIZED_CHANGED && st->minimize_epoch != entry_min_epoch) {
            return false;
        }
        if (event.kind == IM_SESSION_LOCK_CHANGED && st->session_lock_epoch != entry_sess_epoch) {
            return false;
        }
    }
    event.active = window->active;
    bool prev_damaged = window->event_damaged;
    window->event_damaged = false;
    bool handled = window->event && window->event(window, &event);
    bool damaged_here = window->event_damaged;
    window->event_damaged = prev_damaged;
    if (window->state != st || st->instance_id != sid || st->closing || st->close_pending) return handled;
    if (handled && !damaged_here && event.kind != IM_WINDOW_ACTIVE_CHANGED) {
        (void)window_invalidate_full(window, handle);
    }
    return handled;
}

static void publish_activation_change(im_window *window, HWND handle, bool now_active, bool emit_event) {
    if (!window_is_live(window)) return;
    im_window_state *st = window->state;
    uint64_t sid = st->instance_id;
    if (window->active == now_active) return;
    window->active = now_active;
    st->activation_epoch++;
    if (st->opening || !emit_event) return;
    uint32_t epoch = st->activation_epoch;
    if (st->palette_retry_pending) {
        sync_window_palette(window, handle, true);
        if (window->state != st || st->instance_id != sid || st->closing || st->close_pending) return;
        if (st->activation_epoch != epoch) return;
    }
    send(window, handle, (im_event){.kind = IM_WINDOW_ACTIVE_CHANGED});
    if (window->state == st && st->instance_id == sid && !st->closing && !st->close_pending &&
        st->activation_epoch == epoch) {
        (void)window_invalidate_full(window, handle);
    }
}

static void track_host_parent(im_window *window, HWND handle, im_window_state *st) {
    RECT parent, client;
    if (!st->host_ops->parent_valid(st->host_parent, handle, st->preview)) {
        im_window_close(window);
    } else if (!st->preview) {
        return;
    } else if (!GetClientRect(st->host_parent, &parent) || !GetClientRect(handle, &client) ||
               ((client.right != parent.right || client.bottom != parent.bottom) &&
                !SetWindowPos(handle, NULL, 0, 0, parent.right, parent.bottom,
                              SWP_NOACTIVATE | SWP_NOZORDER))) {
        fail(window);
    }
}

static LRESULT CALLBACK procedure(HWND handle, UINT message, WPARAM wide, LPARAM longer) {
    if (message == WM_NCCREATE) {
        im_window *created = ((CREATESTRUCTW *)longer)->lpCreateParams;
        if (created && created->state) {
            created->state->native = handle;
        }
        SetWindowLongPtrW(handle, GWLP_USERDATA, (LONG_PTR)created);
    }
    im_window *window = (im_window *)GetWindowLongPtrW(handle, GWLP_USERDATA);
    if (!window) return DefWindowProcW(handle, message, wide, longer);

    im_window_state *st = window->state;
    uint64_t sid = st ? st->instance_id : 0u;
    if (st) st->dispatch_depth++;
    if (st && st->dispatch_depth == 1 &&
        message != WM_PAINT && message != IM_MSG_REDRAW_RETRY && message != WM_DESTROY && message != WM_NCDESTROY) {
        retry_pending_full_redraw(window, handle);
    }

    LRESULT result = 0;
    bool use_default = false;
    im_event event = {.x = GET_X_LPARAM(longer), .y = GET_Y_LPARAM(longer)};
    if (st && st->preview) {
        if (message == WM_MOUSEACTIVATE) result = MA_NOACTIVATEANDEAT;
        else if (message == WM_NCHITTEST) result = HTTRANSPARENT;
        else if (message == WM_SETCURSOR || (message >= WM_MOUSEFIRST && message <= WM_MOUSELAST) ||
                 (message >= WM_KEYFIRST && message <= WM_KEYLAST) ||
                 (message >= WM_POINTERUPDATE && message <= WM_POINTERLEAVE)) result = 0;
        else goto dispatch;
        goto done;
    }
dispatch:
    if (st && !st->caption_fullscreen && st->caption_test && g_dwm_proc &&
        (message == WM_NCHITTEST || message == WM_NCMOUSELEAVE ||
         (message >= WM_NCMOUSEMOVE && message <= WM_NCXBUTTONDBLCLK)) &&
        g_dwm_proc(handle, message, wide, longer, &result)) goto done;
    switch (message) {
    case WM_NCCALCSIZE: {
        if (!st || st->caption_fullscreen || !st->caption_test || !wide || !longer) {
            use_default = true;
            break;
        }
        /* AppWindow extends the restored client all the way to the top.
           Maximized windows still need the off-screen resize inset. */
        RECT *client = &((NCCALCSIZE_PARAMS *)longer)->rgrc[0];
        RECT outer = *client;
        DefWindowProcW(handle, message, wide, longer);
        client->top = outer.top;
        if (GetWindowLongPtrW(handle, GWL_STYLE) & WS_MAXIMIZE) client->top += client->left - outer.left;
        if (client->top > client->bottom) client->top = client->bottom;
        result = 0;
        break;
    }
    case WM_PAINT: paint(window, handle); break;
    case WM_DISPLAYCHANGE:
        send(window, handle, (im_event){.kind = IM_DISPLAYS_CHANGED});
        break;
    case WM_QUERYENDSESSION:
        send(window, handle, (im_event){.kind = IM_SESSION_END_QUERY});
        result = TRUE;
        break;
    case WM_ENDSESSION:
        send(window, handle, (im_event){.kind = wide ? IM_SESSION_ENDED : IM_SESSION_END_CANCELLED});
        break;
    case WM_ERASEBKGND: result = 1; break; /* every pixel is painted in WM_PAINT */
    case WM_ENTERSIZEMOVE:
        if (window_is_live(window)) {
            RECT rc = {0};
            st->in_size_move = true;
            if (GetWindowRect(handle, &rc)) {
                st->size_move_start_left = (int)rc.left;
                st->size_move_start_top = (int)rc.top;
            }
        }
        break;
    case WM_EXITSIZEMOVE:
        if (window_is_live(window)) {
            bool was_in_sm = st->in_size_move;
            st->in_size_move = false;
            if ((GetWindowLongPtrW(handle, GWL_STYLE) & (WS_MINIMIZE | WS_MAXIMIZE)) == 0) {
                RECT rc = {0};
                if (GetWindowRect(handle, &rc) && rc.right > rc.left && rc.bottom > rc.top) {
                    st->normal_rect = rc;
                    st->has_normal_rect = true;
                    st->normal_dpi = effective_window_dpi(window, handle);
                    if (was_in_sm && !st->opening && st->programmatic_move_depth == 0 && st->dpi_change_depth == 0 &&
                        ((int)rc.left != st->size_move_start_left || (int)rc.top != st->size_move_start_top) &&
                        (!st->has_notified_pos || (int)rc.left != st->last_notified_left || (int)rc.top != st->last_notified_top)) {
                        st->has_notified_pos = true;
                        st->last_notified_left = (int)rc.left;
                        st->last_notified_top = (int)rc.top;
                        send(window, handle, (im_event){.kind = IM_WINDOW_MOVED, .x = (int)rc.left, .y = (int)rc.top});
                    }
                }
            }
        }
        break;
    case WM_MOVE:
        im_win_popup_dismiss_for_owner(window);
        if (window->state != st || !st || st->instance_id != sid || st->closing || st->close_pending) break;
        if ((GetWindowLongPtrW(handle, GWL_STYLE) & (WS_MINIMIZE | WS_MAXIMIZE)) == 0) {
            RECT rc = {0};
            if (GetWindowRect(handle, &rc) && rc.right > rc.left && rc.bottom > rc.top) {
                st->normal_rect = rc;
                st->has_normal_rect = true;
                st->normal_dpi = effective_window_dpi(window, handle);
                if (!st->in_size_move && !st->opening && st->programmatic_move_depth == 0 && st->dpi_change_depth == 0) {
                    if (st->has_notified_pos &&
                        ((int)rc.left != st->last_notified_left || (int)rc.top != st->last_notified_top)) {
                        st->last_notified_left = (int)rc.left;
                        st->last_notified_top = (int)rc.top;
                        send(window, handle, (im_event){.kind = IM_WINDOW_MOVED, .x = (int)rc.left, .y = (int)rc.top});
                    } else if (!st->has_notified_pos) {
                        st->has_notified_pos = true;
                        st->last_notified_left = (int)rc.left;
                        st->last_notified_top = (int)rc.top;
                    }
                }
            }
        }
        break;
    case WM_SIZE:
        if (!window_is_live(window)) break;
        if (wide == SIZE_MINIMIZED) {
            bool changed = (window->active != false);
            if (changed) {
                window->active = false;
                st->activation_epoch++;
            }
            uint32_t epoch = st->activation_epoch;
            bool min_changed = !st->is_minimized;
            if (min_changed) {
                st->is_minimized = true;
                st->minimize_epoch++;
            }
            uint32_t m_epoch = st->minimize_epoch;
            im_win_popup_dismiss_for_owner(window);
            if (window->state != st || st->instance_id != sid || st->closing || st->close_pending) break;
            if (changed && !st->opening && st->activation_epoch == epoch) {
                if (st->palette_retry_pending) {
                    sync_window_palette(window, handle, true);
                    if (window->state != st || st->instance_id != sid || st->closing || st->close_pending) break;
                }
                if (st->activation_epoch == epoch) {
                    send(window, handle, (im_event){.kind = IM_WINDOW_ACTIVE_CHANGED});
                    if (window->state != st || st->instance_id != sid || st->closing || st->close_pending) break;
                }
            }
            if (min_changed && !st->opening && st->minimize_epoch == m_epoch) {
                send(window, handle, (im_event){.kind = IM_WINDOW_MINIMIZED_CHANGED, .minimized = true});
                if (window->state != st || st->instance_id != sid || st->closing || st->close_pending) break;
            }
            if (window->state == st && st->instance_id == sid && !st->closing && !st->close_pending) {
                (void)window_invalidate_full(window, handle);
            }
        } else {
            bool min_changed = false;
            uint32_t m_epoch = st->minimize_epoch;
            if ((wide == SIZE_RESTORED || wide == SIZE_MAXIMIZED) && st->is_minimized) {
                st->is_minimized = false;
                st->minimize_epoch++;
                min_changed = true;
                m_epoch = st->minimize_epoch;
            }
            if (wide == SIZE_RESTORED && !st->opening && st->dpi_change_depth == 0) {
                if (st->pending_dpi_fit_on_restore &&
                    (GetWindowLongPtrW(handle, GWL_STYLE) & (WS_MAXIMIZE | WS_MINIMIZE)) == 0) {
                    st->pending_dpi_fit_on_restore = false;
                    bool fitted = fit_client_for_dpi(window, handle, st->logical_width, st->logical_height,
                                                     effective_window_dpi(window, handle), NULL, 0u);
                    if (window->state != st || st->instance_id != sid || st->closing || st->close_pending) break;
                    if (!fitted) st->pending_dpi_fit_on_restore = true;
                } else {
                    int cw = (int)LOWORD(longer);
                    int ch = (int)HIWORD(longer);
                    if (cw > 0 && ch > 0) {
                        int dpi = effective_window_dpi(window, handle);
                        if (cw != dip_to_px(st->logical_width, dpi)) {
                            st->logical_width = px_to_dip(cw, dpi);
                        }
                        if (ch != dip_to_px(st->logical_height, dpi)) {
                            st->logical_height = px_to_dip(ch, dpi);
                        }
                    }
                }
                record_normal_rect_if_normal(window, handle);
            }
            im_win_popup_dismiss_for_owner(window);
            if (window->state != st || st->instance_id != sid || st->closing || st->close_pending) break;
            int inv_before = st->full_invalidate_count;
            if (wide == SIZE_RESTORED || wide == SIZE_MAXIMIZED) {
                bool now_active = native_window_is_active(window, handle);
                publish_activation_change(window, handle, now_active, true);
                if (window->state != st || st->instance_id != sid || st->closing || st->close_pending) break;
            }
            if (min_changed && !st->opening && st->minimize_epoch == m_epoch) {
                send(window, handle, (im_event){.kind = IM_WINDOW_MINIMIZED_CHANGED, .minimized = false});
                if (window->state != st || st->instance_id != sid || st->closing || st->close_pending) break;
            }
            if (st->full_invalidate_count == inv_before) {
                (void)window_invalidate_full(window, handle);
            }
        }
        break;
    case WM_ACTIVATE: {
        WORD act_state = LOWORD(wide);
        bool minimized = HIWORD(wide) != 0;
        if (act_state == WA_INACTIVE) {
            HWND next_hwnd = (HWND)longer;
            if (!im_win_popup_is_owned_hwnd(window, next_hwnd) && window_is_live(window)) {
                bool changed = (window->active != false);
                if (changed) {
                    window->active = false;
                    st->activation_epoch++;
                }
                uint32_t epoch = st->activation_epoch;
                st->pending_high_surrogate = 0u;
                bool dup_fl = (st->focus_loss_in_flight && st->focus_loss_epoch == epoch);
                bool prev_fl = st->focus_loss_in_flight;
                uint32_t prev_fl_epoch = st->focus_loss_epoch;
                if (!dup_fl) {
                    st->focus_loss_in_flight = true;
                    st->focus_loss_epoch = epoch;
                }
                im_win_popup_dismiss_for_owner(window);
                if (window->state != st || st->instance_id != sid || st->closing || st->close_pending) {
                    use_default = true;
                    break;
                }
                if (!dup_fl) {
                    st->focus_loss_in_flight = prev_fl;
                    st->focus_loss_epoch = prev_fl_epoch;
                    if (!st->opening) {
                        send(window, handle, (im_event){.kind = IM_WINDOW_FOCUS_LOST});
                        if (window->state != st || st->instance_id != sid || st->closing || st->close_pending) {
                            use_default = true;
                            break;
                        }
                    }
                }
                if (changed && !st->opening && st->activation_epoch == epoch) {
                    if (st->palette_retry_pending) {
                        sync_window_palette(window, handle, true);
                        if (window->state != st || st->instance_id != sid || st->closing || st->close_pending ||
                            st->activation_epoch != epoch) {
                            use_default = true;
                            break;
                        }
                    }
                    send(window, handle, (im_event){.kind = IM_WINDOW_ACTIVE_CHANGED});
                    if (window->state == st && st->instance_id == sid && !st->closing && !st->close_pending &&
                        st->activation_epoch == epoch) {
                        (void)window_invalidate_full(window, handle);
                    }
                }
            }
        } else if ((act_state == WA_ACTIVE || act_state == WA_CLICKACTIVE) && !minimized) {
            publish_activation_change(window, handle, true, true);
        }
        use_default = true;
        break;
    }
    case WM_GETMINMAXINFO: {
        MINMAXINFO *mmi = (MINMAXINFO *)longer;
        if (mmi && (window->min_width > 0 || window->min_height > 0)) {
            int dpi = effective_window_dpi(window, handle);
            /* Windows owns the physical frame even during a logical DPI transition. */
            int frame_dpi = (int)GetDpiForWindow(handle);
            SIZE frame = restored_frame(window, handle, frame_dpi > 0 ? frame_dpi : dpi);
            int cap_w = 0, cap_h = 0;
            if (window->state && window->state->placement_work_active) {
                cap_w = (int)(window->state->placement_active_work.right - window->state->placement_active_work.left);
                cap_h = (int)(window->state->placement_active_work.bottom - window->state->placement_active_work.top);
            } else {
                HMONITOR hm = MonitorFromWindow(handle, MONITOR_DEFAULTTONEAREST);
                MONITORINFO hmi = {.cbSize = sizeof(hmi)};
                if (hm && GetMonitorInfoW(hm, &hmi)) {
                    cap_w = (int)(hmi.rcWork.right - hmi.rcWork.left);
                    cap_h = (int)(hmi.rcWork.bottom - hmi.rcWork.top);
                }
            }
            if (window->min_width > 0) {
                int mw = dip_to_px(window->min_width, dpi) + frame.cx;
                if (cap_w > 0 && mw > cap_w) mw = cap_w;
                mmi->ptMinTrackSize.x = mw;
            }
            if (window->min_height > 0) {
                int mh = dip_to_px(window->min_height, dpi) + frame.cy;
                if (cap_h > 0 && mh > cap_h) mh = cap_h;
                mmi->ptMinTrackSize.y = mh;
            }
        }
        break;
    }
    case WM_NCLBUTTONDOWN:
    case WM_NCRBUTTONUP: {
        /* DefWindowProc sees the extended frame as client area. Recheck the
           current icon or drag slot before opening the native system menu. */
        int target = message == WM_NCLBUTTONDOWN ? HTSYSMENU : HTCAPTION;
        POINT pt = {GET_X_LPARAM(longer), GET_Y_LPARAM(longer)};
        if (st && !st->caption_fullscreen && st->caption_test && wide == (WPARAM)target &&
            ScreenToClient(handle, &pt) && caption_hit(window, handle, pt.x, pt.y) == target)
            result = DefWindowProcW(handle, WM_SYSCOMMAND, SC_KEYMENU, VK_SPACE);
        else use_default = true;
        break;
    }
    case WM_NCHITTEST: {
        LRESULT hit = DefWindowProcW(handle, message, wide, longer);
        if (hit == HTCLIENT && !(st && st->caption_fullscreen) && ((st && st->caption_test) || window->title_bar_height > 0)) {
            POINT pt = {GET_X_LPARAM(longer), GET_Y_LPARAM(longer)};
            int native = st && st->caption_test ? native_button_at(handle, pt) : HTNOWHERE;
            if (native != HTNOWHERE) hit = native;
            else if (ScreenToClient(handle, &pt)) {
                RECT outer;
                POINT origin = {0};
                LONG_PTR style = GetWindowLongPtrW(handle, GWL_STYLE);
                if (st && st->caption_test && (style & (WS_THICKFRAME | WS_MAXIMIZE)) == WS_THICKFRAME &&
                    GetWindowRect(handle, &outer) && ClientToScreen(handle, &origin) && pt.y < origin.x - outer.left)
                    hit = HTTOP;
                else hit = caption_hit(window, handle, pt.x, pt.y);
            }
        }
        result = hit;
        break;
    }
    case WM_CLOSE:
        if (!window_is_live(window) || st->in_on_close) break;
        if (window->on_close) {
            bool (*cb)(im_window *) = window->on_close;
            st->in_on_close = true;
            bool allow = cb(window);
            if (window->state != st || st->instance_id != sid || st->closing || st->close_pending) {
                break;
            }
            st->in_on_close = false;
            if (!allow) break;
        }
        im_window_close(window);
        break;
    case WM_TIMER:
        if (wide == IM_PARENT_TIMER_ID && st && st->host_parent) {
            track_host_parent(window, handle, st);
            break;
        }
        if (wide == IM_WORKER_RETRY_TIMER_ID) {
            KillTimer(handle, wide);
            if (window_is_live(window) && st->worker_drain_fn && st->worker_ctx) {
                void (*drain)(void *) = st->worker_drain_fn;
                void *ctx = st->worker_ctx;
                drain(ctx);
            }
            break;
        }
        if (wide == IM_WTS_RETRY_TIMER_ID) {
            if (window->state == st && st && st->instance_id == sid && st->wts_retry_timer_active) {
                KillTimer(handle, wide);
                st->wts_retry_timer_active = false;
                if (window_is_live(window) && !st->wts_registered) {
                    wts_register_window(window, handle);
                }
            }
            break;
        }
        KillTimer(handle, wide);
        if (window_is_live(window) && window->frame_timer_active && !window->frame_timer_is_posted &&
            wide == (WPARAM)window->frame_token) {
            window->frame_timer_active = false;
            if (window->tick) window->tick(window);
        }
        break;
    case IM_WM_WTSSESSION_CHANGE:
        if (window_is_live(window) && !st->opening &&
            (wide == IM_WTS_SESSION_LOCK || wide == IM_WTS_SESSION_UNLOCK)) {
            bool locked = (wide == IM_WTS_SESSION_LOCK);
            if (st->has_session_lock_state && st->session_locked == locked) {
                break;
            }
            st->has_session_lock_state = true;
            st->session_locked = locked;
            st->session_lock_epoch++;
            uint32_t s_epoch = st->session_lock_epoch;
            if (locked) {
                im_win_popup_dismiss_for_owner(window);
                if (window->state != st || st->instance_id != sid || st->closing || st->close_pending ||
                    st->session_lock_epoch != s_epoch) {
                    break;
                }
            }
            send(window, handle, (im_event){.kind = IM_SESSION_LOCK_CHANGED, .session_locked = locked});
        }
        break;
    case IM_MSG_FRAME_WAKE:
        /* A continuous stream of posted frames can starve WM_TIMER. */
        if (window_is_live(window) && st->host_parent) track_host_parent(window, handle, st);
        if (window_is_live(window) && window->frame_timer_active && window->frame_timer_is_posted &&
            wide == (WPARAM)window->frame_token) {
            window->frame_timer_active = false;
            window->frame_timer_is_posted = false;
            if (window->tick) window->tick(window);
        }
        break;
    case IM_MSG_REDRAW_RETRY:
        if (window_is_live(window)) {
            window->state->redraw_retry_posted = false;
            if (window->state->redraw_retry_pending) {
                (void)window_invalidate_full(window, handle);
            }
        }
        break;
    case IM_MSG_WORKER_RESULT:
        if (window_is_live(window) && st->worker_drain_fn && st->worker_ctx) {
            void (*drain)(void *) = st->worker_drain_fn;
            void *ctx = st->worker_ctx;
            drain(ctx);
        }
        break;
    case WM_GETOBJECT:
        if (window_is_live(window) && st->uia_getobject_fn && st->uia_ctx) {
            LRESULT (*fn)(void *, HWND, WPARAM, LPARAM, bool *) = st->uia_getobject_fn;
            void *ctx = st->uia_ctx;
            bool handled = false;
            LRESULT lr = fn(ctx, handle, wide, longer, &handled);
            if (handled) {
                st->dispatch_depth--;
                return lr;
            }
        }
        break;
    case (WM_APP + 5): /* IM_MSG_UIA_CALL */
    case (WM_APP + 6): /* IM_MSG_UIA_INVOKE */
    case (WM_APP + 7): /* IM_MSG_UIA_DEFERRED_DISCONNECT */
        if (st && st->uia_dispatch_fn && st->uia_ctx) {
            LRESULT (*fn)(void *, HWND, UINT, WPARAM, LPARAM) = st->uia_dispatch_fn;
            void *ctx = st->uia_ctx;
            LRESULT lr = fn(ctx, handle, message, wide, longer);
            st->dispatch_depth--;
            return lr;
        }
        break;
    case WM_SETCURSOR:
        if (st && st->fullscreen && (HWND)wide != handle) break;
        if (LOWORD(longer) == HTCLIENT) {
            HCURSOR active = (window->state && window->state->cursor)
                ? window->state->cursor
                : LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
            SetCursor(st && st->hide_cursor ? NULL : active);
            result = TRUE;
        } else {
            use_default = true;
        }
        break;
    case WM_MOUSEMOVE:
        if (is_synthesized_mouse_message()) break;
        if (window->state == st && st && st->instance_id == sid &&
            !st->closing && !st->close_pending && !st->mouse_captured &&
            g_capture_owner == NULL && !im_win_popup_any_captured()) {
            st->drain_mouse_leave_depth++;
            bool drained = drain_stale_mouse_leave(handle);
            if (window->state == st && st->instance_id == sid && st->drain_mouse_leave_depth > 0) {
                st->drain_mouse_leave_depth--;
            }
            if (window->state == st && st->instance_id == sid &&
                !st->closing && !st->close_pending && !st->mouse_captured &&
                g_capture_owner == NULL && !im_win_popup_any_captured()) {
                if (drained) st->mouse_leave_armed = false;
                st->mouse_inside = true;
                arm_mouse_leave(window, handle);
            }
        }
        if (window->state == st && st && st->instance_id == sid && !st->closing && !st->close_pending) {
            event.kind = IM_POINTER_MOVE;
            event.pointer_kind = IM_POINTER_KIND_MOUSE;
            event.mouse_button = IM_MOUSE_BUTTON_NONE;
            event.mouse_buttons = st->mouse_captured ? st->held_mouse_buttons : win_mouse_mask_from_wparam(wide);
            event.is_double_click = false;
            event.mods = current_mods();
            event.timestamp_ms = win_event_now_ms();
            send(window, handle, event);
        }
        break;
    case WM_MOUSELEAVE:
        if (window->state) window->state->mouse_leave_armed = false;
        if (window_is_live(window) && !window->state->mouse_captured &&
            window->state->drain_mouse_leave_depth == 0 && window->state->mouse_inside) {
            window->state->mouse_inside = false;
            send(window, handle, (im_event){
                .kind = IM_POINTER_LEAVE,
                .x = 0,
                .y = 0,
                .pointer_id = 0u,
                .mods = current_mods(),
                .timestamp_ms = win_event_now_ms(),
                .pointer_kind = IM_POINTER_KIND_MOUSE
            });
        }
        break;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
    case WM_RBUTTONDOWN:
    case WM_RBUTTONDBLCLK:
    case WM_MBUTTONDOWN:
    case WM_XBUTTONDOWN:
    case WM_XBUTTONDBLCLK:
    case WM_MBUTTONDBLCLK: {
        if (is_synthesized_mouse_message()) break;
        im_mouse_button btn = IM_MOUSE_BUTTON_PRIMARY;
        uint32_t btn_mask = IM_MOUSE_BUTTON_MASK_PRIMARY;
        bool is_dbl = (message == WM_LBUTTONDBLCLK || message == WM_RBUTTONDBLCLK || message == WM_MBUTTONDBLCLK);
        if (message == WM_XBUTTONDOWN || message == WM_XBUTTONDBLCLK) {
            bool first = GET_XBUTTON_WPARAM(wide) == XBUTTON1;
            btn = first ? IM_MOUSE_BUTTON_X1 : IM_MOUSE_BUTTON_X2;
            btn_mask = first ? IM_MOUSE_BUTTON_MASK_X1 : IM_MOUSE_BUTTON_MASK_X2;
            is_dbl = message == WM_XBUTTONDBLCLK;
            result = TRUE;
        } else if (message == WM_RBUTTONDOWN || message == WM_RBUTTONDBLCLK) {
            btn = IM_MOUSE_BUTTON_SECONDARY;
            btn_mask = IM_MOUSE_BUTTON_MASK_SECONDARY;
        } else if (message == WM_MBUTTONDOWN || message == WM_MBUTTONDBLCLK) {
            btn = IM_MOUSE_BUTTON_MIDDLE;
            btn_mask = IM_MOUSE_BUTTON_MASK_MIDDLE;
        }
        bool was_captured = window_is_live(window) && window->state->mouse_captured;
        if (window_is_live(window)) {
            window->state->held_mouse_buttons |= btn_mask;
            if (!was_captured) {
                cancel_mouse_leave(window, handle);
            }
        }
        if (!was_captured) {
            SetCapture(handle);
            if (window_is_live(window)) {
                window->state->mouse_captured = true;
                window->state->capture_gen++;
                g_capture_owner = window->state;
            }
        }
        event.kind = IM_POINTER_DOWN;
        event.pointer_kind = IM_POINTER_KIND_MOUSE;
        event.mouse_button = btn;
        event.mouse_buttons = window_is_live(window) ? window->state->held_mouse_buttons
                                                     : (win_mouse_mask_from_wparam(wide) | btn_mask);
        event.is_double_click = is_dbl;
        event.mods = current_mods();
        event.timestamp_ms = win_event_now_ms();
        send(window, handle, event);
        break;
    }
    case WM_LBUTTONUP:
    case WM_RBUTTONUP:
    case WM_XBUTTONUP:
    case WM_MBUTTONUP: {
        if (is_synthesized_mouse_message()) break;
        im_mouse_button btn = IM_MOUSE_BUTTON_PRIMARY;
        uint32_t btn_mask = IM_MOUSE_BUTTON_MASK_PRIMARY;
        if (message == WM_XBUTTONUP) {
            bool first = GET_XBUTTON_WPARAM(wide) == XBUTTON1;
            btn = first ? IM_MOUSE_BUTTON_X1 : IM_MOUSE_BUTTON_X2;
            btn_mask = first ? IM_MOUSE_BUTTON_MASK_X1 : IM_MOUSE_BUTTON_MASK_X2;
            result = TRUE;
        } else if (message == WM_RBUTTONUP) {
            btn = IM_MOUSE_BUTTON_SECONDARY;
            btn_mask = IM_MOUSE_BUTTON_MASK_SECONDARY;
        } else if (message == WM_MBUTTONUP) {
            btn = IM_MOUSE_BUTTON_MIDDLE;
            btn_mask = IM_MOUSE_BUTTON_MASK_MIDDLE;
        }
        bool had_capture = (window->state == st && st && st->instance_id == sid && st->mouse_captured);
        uint32_t saved_cap_gen = had_capture ? st->capture_gen : 0u;
        if (window->state == st && st && st->instance_id == sid) {
            st->held_mouse_buttons &= ~btn_mask;
        }
        event.kind = IM_POINTER_UP;
        event.pointer_kind = IM_POINTER_KIND_MOUSE;
        event.mouse_button = btn;
        event.mouse_buttons = (window->state == st && st && st->instance_id == sid)
            ? st->held_mouse_buttons
            : (win_mouse_mask_from_wparam(wide) & ~btn_mask);
        event.is_double_click = false;
        event.mods = current_mods();
        event.timestamp_ms = win_event_now_ms();
        send(window, handle, event);
        if (had_capture && window->state == st && st && st->instance_id == sid &&
            !st->closing && !st->close_pending && st->mouse_captured &&
            st->capture_gen == saved_cap_gen && st->held_mouse_buttons == 0u) {
            st->releasing_capture = true;
            st->mouse_captured = false;
            if (g_capture_owner == st) g_capture_owner = NULL;
            ReleaseCapture();
            if (window->state == st && st->instance_id == sid) {
                st->releasing_capture = false;
            }
            if (window->state == st && st->instance_id == sid &&
                !st->closing && !st->close_pending && !st->mouse_captured &&
                g_capture_owner == NULL && !im_win_popup_any_captured()) {
                st->mouse_leave_armed = false;
                bool inside = point_in_interactive_client(window, handle, event.x, event.y);
                st->drain_mouse_leave_depth++;
                drain_stale_mouse_leave(handle);
                if (window->state == st && st->instance_id == sid && st->drain_mouse_leave_depth > 0) {
                    st->drain_mouse_leave_depth--;
                }
                if (window->state == st && st->instance_id == sid &&
                    !st->closing && !st->close_pending && !st->mouse_captured &&
                    g_capture_owner == NULL && !im_win_popup_any_captured()) {
                    if (inside) {
                        st->mouse_inside = true;
                        arm_mouse_leave(window, handle);
                    } else {
                        st->mouse_inside = false;
                        send(window, handle, (im_event){
                            .kind = IM_POINTER_LEAVE,
                            .x = event.x,
                            .y = event.y,
                            .pointer_id = 0u,
                            .mods = current_mods(),
                            .timestamp_ms = win_event_now_ms(),
                            .pointer_kind = IM_POINTER_KIND_MOUSE
                        });
                    }
                }
            }
        }
        break;
    }
    case WM_CAPTURECHANGED:
        if (window->state && g_capture_owner == window->state) g_capture_owner = NULL;
        if (window->state && window->state->mouse_captured && !window->state->releasing_capture) {
            window->state->mouse_captured = false;
            window->state->held_mouse_buttons = 0u;
            window->state->mouse_leave_armed = false;
            drain_leading_stale_mouse_ups(window, handle, st, sid);
            if (window->state == st && st->instance_id == sid && !st->closing && !st->close_pending) {
                send(window, handle, (im_event){
                    .kind = IM_POINTER_CANCEL,
                    .mods = current_mods(),
                    .pointer_kind = IM_POINTER_KIND_MOUSE,
                    .mouse_button = IM_MOUSE_BUTTON_NONE,
                    .mouse_buttons = 0u
                });
            }
        }
        break;
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL:
        if (is_synthesized_mouse_message()) {
            result = 0;
            break;
        }
        /* fall through */
    case 0x0245: /* WM_POINTERUPDATE */
    case 0x0246: /* WM_POINTERDOWN */
    case 0x0247: /* WM_POINTERUP */
    case 0x024A: /* WM_POINTERLEAVE */
    case 0x024C: /* WM_POINTERCAPTURECHANGED */
    case 0x024E: /* WM_POINTERWHEEL */
    case 0x024F: /* WM_POINTERHWHEEL */ {
        im_event pev;
        if (im_win_pointer_decode_message(handle, message, (uintptr_t)wide, (intptr_t)longer, current_mods(), &pev)) {
            bool deliver = true;
            if (window_is_live(window) && pev.pointer_id != 0u &&
                (pev.pointer_kind == IM_POINTER_KIND_TOUCH || pev.pointer_kind == IM_POINTER_KIND_PEN)) {
                im_window_state *pst = window->state;
                if (pev.kind == IM_POINTER_DOWN || pev.kind == IM_TOUCH_DOWN) {
                    pointer_id_list_remove(pst->suppressed_pointer_ids, &pst->suppressed_pointer_count, pev.pointer_id);
                    if (!pointer_id_list_add(pst->active_pointer_ids, &pst->active_pointer_count, pev.pointer_id)) {
                        /* Reject excess contacts above IM_WIN_MAX_TRACKED_POINTERS rather than evicting live contacts. */
                        pointer_id_list_add_fifo(pst->suppressed_pointer_ids, &pst->suppressed_pointer_count, pev.pointer_id);
                        deliver = false;
                    }
                } else if (pev.kind == IM_POINTER_MOVE || pev.kind == IM_TOUCH_MOVE) {
                    if (pointer_id_list_has(pst->suppressed_pointer_ids, pst->suppressed_pointer_count, pev.pointer_id)) {
                        deliver = false;
                    }
                } else if (pev.kind == IM_POINTER_UP || pev.kind == IM_POINTER_CANCEL ||
                           pev.kind == IM_TOUCH_UP || pev.kind == IM_TOUCH_CANCEL) {
                    if (pointer_id_list_has(pst->suppressed_pointer_ids, pst->suppressed_pointer_count, pev.pointer_id)) {
                        /* Keep suppressed until a new WM_POINTERDOWN reuses this pointer ID (covers delayed WM_POINTERCAPTURECHANGED). */
                        deliver = false;
                    } else {
                        pointer_id_list_remove(pst->active_pointer_ids, &pst->active_pointer_count, pev.pointer_id);
                    }
                } else if (pev.kind == IM_POINTER_LEAVE) {
                    pointer_id_list_remove(pst->active_pointer_ids, &pst->active_pointer_count, pev.pointer_id);
                }
            }
            if (deliver) send(window, handle, pev);
        }
        result = 0;
        break;
    }
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN: {
        uint32_t mods = current_mods();
        if ((longer & (1L << 29)) != 0) mods |= IM_MOD_ALT;
        bool key_repeat = (((uint64_t)(uintptr_t)longer) & (1ULL << 30)) != 0u;
        bool handled = send(window, handle, (im_event){.kind = IM_KEY_DOWN, .key = (int)wide, .mods = mods, .key_repeat = key_repeat});
        if (message == WM_SYSKEYDOWN && !handled) use_default = true;
        break;
    }
    case WM_KEYUP:
    case WM_SYSKEYUP: {
        uint32_t mods = current_mods();
        if ((longer & (1L << 29)) != 0) mods |= IM_MOD_ALT;
        bool handled = send(window, handle, (im_event){.kind = IM_KEY_UP, .key = (int)wide, .mods = mods});
        if (message == WM_SYSKEYUP && !handled) use_default = true;
        break;
    }
    case WM_CHAR:
    case WM_SYSCHAR: {
        uint32_t mods = current_mods();
        if (message == WM_SYSCHAR && (longer & (1L << 29)) != 0) mods |= IM_MOD_ALT;
        uint32_t unit = (uint32_t)(wide & 0xFFFFu);
        uint16_t high = window->state ? window->state->pending_high_surrogate : 0u;
        if (unit >= 0xD800u && unit <= 0xDBFFu) {
            if (window->state) window->state->pending_high_surrogate = (uint16_t)unit;
            break;
        }
        if (unit >= 0xDC00u && unit <= 0xDFFFu) {
            if (window->state) window->state->pending_high_surrogate = 0u;
            if (high >= 0xD800u && high <= 0xDBFFu) {
                uint32_t cp = 0x10000u + (((uint32_t)(high - 0xD800u) << 10) | (uint32_t)(unit - 0xDC00u));
                bool handled = send(window, handle, (im_event){.kind = IM_TEXT_INPUT, .codepoint = cp, .mods = mods});
                if (message == WM_SYSCHAR && !handled) use_default = true;
            }
            break;
        }
        if (window->state) window->state->pending_high_surrogate = 0u;
        if (unit >= 0x20u && unit != 0x7Fu) {
            bool handled = send(window, handle, (im_event){.kind = IM_TEXT_INPUT, .codepoint = unit, .mods = mods});
            if (message == WM_SYSCHAR && !handled) use_default = true;
        } else if (message == WM_SYSCHAR) {
            use_default = true;
        }
        break;
    }
    case WM_UNICHAR: {
        if (wide == 0xFFFFu /* UNICODE_NOCHAR */) {
            result = TRUE;
            break;
        }
        if (window->state) window->state->pending_high_surrogate = 0u;
        uint32_t cp = (uint32_t)wide;
        if (cp >= 0x20u && cp != 0x7Fu && cp <= 0x10FFFFu && (cp < 0xD800u || cp > 0xDFFFu)) {
            send(window, handle, (im_event){.kind = IM_TEXT_INPUT, .codepoint = cp, .mods = current_mods()});
        }
        result = FALSE;
        break;
    }
    case WM_KILLFOCUS:
        if (window->state) window->state->pending_high_surrogate = 0u;
        send(window, handle, (im_event){.kind = IM_WINDOW_FOCUS_LOST});
        break;
    case WM_DPICHANGED: {
        if (st && (st->preview || st->fullscreen)) {
            st->current_dpi = (int)LOWORD(wide);
            window_invalidate_full(window, handle);
            break;
        }
        const RECT *best = (const RECT *)longer;
        int dpi = (int)LOWORD(wide);
        if (dpi <= 0) dpi = (int)GetDpiForWindow(handle);
        if (dpi <= 0) dpi = 96;
        uint32_t my_gen = 0u;
        if (window->state == st && st && st->instance_id == sid) {
            st->current_dpi = dpi;
            if (!st->caption_fullscreen && st->caption_test && !window->backdrop_active && g_dwm_extend) {
                dwm_margins margins = {0, 0, dip_to_px(st->caption_height, dpi), 0};
                (void)g_dwm_extend(handle, &margins);
                if (window->state != st || st->instance_id != sid || st->closing) break;
            }
            my_gen = ++st->dpi_fit_gen;
            st->dpi_commit_gen++;
        }
        DWORD style = (DWORD)GetWindowLongPtrW(handle, GWL_STYLE);
        if ((style & (WS_MAXIMIZE | WS_MINIMIZE)) != 0) {
            if (window->state == st && st && st->instance_id == sid) {
                st->pending_dpi_fit_on_restore = true;
            }
        } else if (window->state == st && st && st->instance_id == sid && !st->closing && !st->close_pending) {
            bool fitted = fit_client_for_dpi(window, handle, st->logical_width, st->logical_height, dpi, best, my_gen);
            if (window->state == st && st->instance_id == sid && !st->closing && !st->close_pending &&
                st->dpi_fit_gen == my_gen) {
                if (!fitted) {
                    st->pending_dpi_fit_on_restore = true;
                } else if ((GetWindowLongPtrW(handle, GWL_STYLE) & (WS_MAXIMIZE | WS_MINIMIZE)) == 0) {
                    st->pending_dpi_fit_on_restore = false;
                }
            }
        }
        if (window->state != st || !st || st->instance_id != sid || st->closing || st->close_pending ||
            st->dpi_fit_gen != my_gen) break;
        window->pending_count = 0;
        window->pending_overflow = true;
        send(window, handle, (im_event){.kind = IM_DPI_CHANGED, .dpi = dpi, .scale = (float)dpi / 96.0f});
        if (window->state == st && st && st->instance_id == sid && !st->closing && !st->close_pending) {
            (void)window_invalidate_full(window, handle);
        }
        break;
    }
    case WM_SETTINGCHANGE: {
        im_window_state *st = window->state;
        uint64_t sid = st ? st->instance_id : 0u;
        sync_window_palette(window, handle, true);
        if (st && window->state == st && st->instance_id == sid && !st->closing && !st->close_pending &&
            settingchange_is_intl(longer)) {
            sync_window_number_format(window, handle, true);
        }
        break;
    }
    case WM_SYSCOLORCHANGE:
    case 0x0320: /* WM_DWMCOLORIZATIONCOLORCHANGED */
        sync_window_palette(window, handle, true);
        break;
    case WM_DESTROY:
        if (window->state) {
            detach_window_worker(window->state);
            detach_window_uia(window->state);
            wts_unregister_window(window, handle);
            if (g_capture_owner == window->state) g_capture_owner = NULL;
            window->state->closing = true;
            window->active = false;
            window->state->pending_high_surrogate = 0u;
            window->state->close_pending = true;
        }
        window->active = false;
        im_win_popup_dismiss_for_owner(window);
        if (window->state) {
            if (window->state->registered_open) {
                window->state->registered_open = false;
                if (g_open_windows > 0) g_open_windows--;
                if (g_open_windows == 0) {
                    g_ui_thread_id = 0u;
                }
                if (g_in_run_loop) {
                    (void)PostMessageW(NULL, IM_MSG_LOOP_WAKE, 0, 0);
                }
            }
        }
        break;
    case WM_NCDESTROY:
        if (window->state) {
            window->state->native = NULL;
            window->state->close_pending = true;
        }
        SetWindowLongPtrW(handle, GWLP_USERDATA, 0);
        use_default = true;
        break;
    default:
        use_default = true;
        break;
    }

done:
    if (use_default) {
        result = DefWindowProcW(handle, message, wide, longer);
    }

    if (window->state && window->state == st && st->instance_id == sid) {
        if (st->dispatch_depth > 0) st->dispatch_depth--;
        if (st->dispatch_depth == 0 && st->close_pending) {
            finish_window_teardown(window);
        }
    }
    im_win_maybe_wake_loop();
    return result;
}

static HRESULT WINAPI dwm_fault_set_attr(HWND hwnd, DWORD attr, LPCVOID pv, DWORD cb) {
    (void)hwnd; (void)attr; (void)pv; (void)cb;
    if (g_dwm_dark_fault_calls) (*g_dwm_dark_fault_calls)++;
    return E_INVALIDARG;
}

static void dwm_apply_test_fault(void) {
    if (g_dwm_dark_fault == 1) {
        if (g_dwm_dark_fault_calls) (*g_dwm_dark_fault_calls)++;
        g_dwm_set_attr = NULL;
        g_dwm_extend = NULL;
    } else if (g_dwm_dark_fault == 2) {
        if (g_dwm_dark_fault_calls) (*g_dwm_dark_fault_calls)++;
        g_dwm_set_attr = NULL;
    } else if (g_dwm_dark_fault == 3) {
        g_dwm_set_attr = dwm_fault_set_attr;
    }
}

static void dwm_probe_once(void) {
    if (g_dwm_probed) return;
    g_dwm_probed = true;
    HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
    if (dwm) {
        g_dwm_set_attr = (dwm_set_attr_fn)(void *)GetProcAddress(dwm, "DwmSetWindowAttribute");
        g_dwm_proc = (dwm_proc_fn)(void *)GetProcAddress(dwm, "DwmDefWindowProc");
        g_dwm_get_attr = (dwm_get_attr_fn)(void *)GetProcAddress(dwm, "DwmGetWindowAttribute");
        g_dwm_extend = (dwm_extend_fn)(void *)GetProcAddress(dwm, "DwmExtendFrameIntoClientArea");
    }
    if (g_dwm_dark_fault != 0) dwm_apply_test_fault();
}

static void apply_native_frame_theme(const im_window *window, HWND handle, im_theme system_theme) {
    if (!window || !handle) return;
    dwm_probe_once();
    if (!g_dwm_set_attr) return;
    BOOL use_dark = FALSE;
    if (system_theme != IM_CONTRAST) {
        if (window->theme_mode == IM_WINDOW_THEME_DARK) {
            use_dark = TRUE;
        } else if (window->theme_mode == IM_WINDOW_THEME_LIGHT) {
            use_dark = FALSE;
        } else {
            use_dark = (system_theme == IM_DARK) ? TRUE : FALSE;
        }
    }
    (void)g_dwm_set_attr(handle, 20u /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &use_dark, sizeof(use_dark));
}

static dwm_margins caption_margins(HWND handle, int height, bool backdrop) {
    return backdrop ? (dwm_margins){-1, -1, -1, -1} :
        (dwm_margins){0, 0, dip_to_px(height, (int)GetDpiForWindow(handle)), 0};
}

static bool apply_native_backdrop(HWND handle, im_backdrop_kind backdrop, int caption_height) {
    dwm_probe_once();
    if (!g_dwm_set_attr || !g_dwm_extend) return false;
    DWORD val = 1u; /* DWMSBT_NONE */
    if (backdrop == IM_BACKDROP_MICA) val = 2u;          /* DWMSBT_MAINWINDOW */
    else if (backdrop == IM_BACKDROP_ACRYLIC) val = 3u;  /* DWMSBT_TRANSIENTWINDOW */
    else if (backdrop == IM_BACKDROP_MICA_ALT) val = 4u; /* DWMSBT_TABBEDWINDOW */
    HRESULT hr = g_dwm_set_attr(handle, 38u /* DWMWA_SYSTEMBACKDROP_TYPE */, &val, sizeof(val));
    if (!SUCCEEDED(hr)) return false;
    /* The backdrop shows through the client only where the frame reaches it: the whole client while one is set
       (the canvas then carries premultiplied alpha), none once cleared. */
    dwm_margins margins = caption_margins(handle, caption_height, backdrop != IM_BACKDROP_NONE);
    if (!SUCCEEDED(g_dwm_extend(handle, &margins))) {
        DWORD none = 1u;
        (void)g_dwm_set_attr(handle, 38u, &none, sizeof(none));
        return false;
    }
    return true;
}

bool im_window_set_theme_mode(im_window *window, im_window_theme_mode mode) {
    if (!window) return false;
    if (mode != IM_WINDOW_THEME_AUTO && mode != IM_WINDOW_THEME_LIGHT && mode != IM_WINDOW_THEME_DARK) {
        return false;
    }
    if (!window->state) {
        window->theme_mode = mode;
        window->last_error = IM_WINDOW_OK;
        return true;
    }
    if (g_open_windows > 0 && GetCurrentThreadId() != g_ui_thread_id) {
        return false;
    }
    if (!window_is_live(window)) {
        return false;
    }
    im_window_state *st = window->state;
    uint64_t sid = st->instance_id;
    HWND handle = st->native;
    window->theme_mode = mode;
    apply_native_frame_theme(window, handle, st->has_frame_system_theme ? st->last_frame_system_theme : IM_LIGHT);
    if (window->state == st && st->instance_id == sid && !st->closing && !st->close_pending) {
        window->last_error = IM_WINDOW_OK;
    }
    return true;
}

bool im_window_set_backdrop(im_window *window, im_backdrop_kind backdrop) {
    if (!window) return false;
    if (backdrop != IM_BACKDROP_NONE && backdrop != IM_BACKDROP_MICA &&
        backdrop != IM_BACKDROP_MICA_ALT && backdrop != IM_BACKDROP_ACRYLIC) {
        return false;
    }
    if (!window->state) {
        window->backdrop = backdrop;
        window->backdrop_active = false;
        window->applied_backdrop = IM_BACKDROP_NONE;
        return true;
    }
    if (!window_is_live(window)) {
        return false;
    }
    HWND handle = window->state->native;
    if (!apply_native_backdrop(handle, backdrop, window->state->caption_fullscreen ? 0 : window->state->caption_height)) {
        return false;
    }
    window->backdrop = backdrop;
    window->applied_backdrop = backdrop;
    window->backdrop_active = (backdrop != IM_BACKDROP_NONE);
    (void)window_invalidate_full(window, handle);
    return true;
}

static bool parent_valid(HWND parent, HWND handle, bool preview) {
    if (!IsWindow(parent)) return false;
    if (preview) return true;
    if (GetWindowLongPtrW(parent, GWL_STYLE) & WS_CHILD) return false;
    return !handle || GetWindow(handle, GW_OWNER) == parent;
}

static bool activate_fullscreen(im_window_state *st, HWND handle) {
    bool activated = SetForegroundWindow(handle) != 0;
    if (g_activation_result >= 0) activated = g_activation_result != 0;
    if (!st->close_pending) SetFocus(handle);
    return activated && !st->close_pending && GetFocus() == handle;
}

static const im_window_host_ops parent_ops = {.parent_valid = parent_valid};
static const im_window_host_ops fullscreen_ops = {.activate = activate_fullscreen, .cursor = apply_fullscreen_cursor};

static bool open_native(im_window *window, bool activate, HWND parent, bool preview,
                        const im_monitor *monitor, const im_window_host_ops *ops) {
    if (!window) return false;
    window->last_error = IM_WINDOW_OK;
    if (g_open_windows > 0 && GetCurrentThreadId() != g_ui_thread_id) {
        window->last_error = IM_WINDOW_ERR_LOOP_ACTIVE;
        return false;
    }
    if (window->state) {
        window->last_error = IM_WINDOW_ERR_ALREADY_OPEN;
        return false;
    }
    int x = CW_USEDEFAULT, y = CW_USEDEFAULT;
    int width = window->width, height = window->height;
    DWORD style = WS_OVERLAPPEDWINDOW, extended = 0;
    if (parent && !ops->parent_valid(parent, NULL, preview)) {
        window->last_error = IM_WINDOW_ERR_CREATE_FAILED;
        return false;
    }
    if (preview) {
        RECT client;
        if (!parent || !GetClientRect(parent, &client)) {
            window->last_error = IM_WINDOW_ERR_CREATE_FAILED;
            return false;
        }
        x = y = 0;
        width = client.right;
        height = client.bottom;
        style = WS_CHILD | WS_DISABLED;
        extended = WS_EX_NOACTIVATE | WS_EX_NOPARENTNOTIFY;
    } else if (monitor) {
        x = monitor->x;
        y = monitor->y;
        width = monitor->width;
        height = monitor->height;
        style = WS_POPUP;
        extended = WS_EX_TOPMOST;
    }
    if (width < 1 || height < 1 || width > 32767 || height > 32767) {
        window->last_error = IM_WINDOW_ERR_INVALID_SIZE;
        return false;
    }
    if (!window->paint) {
        window->last_error = IM_WINDOW_ERR_MISSING_PAINT;
        return false;
    }
    window->painted = window->failed = false;
    window->active = false;
    window->pending_count = 0;
    window->pending_overflow = false;
    window->frame_timer_active = false;
    window->frame_timer_is_posted = false;
    window->frame_token = 0u;
    window->applied_backdrop = IM_BACKDROP_NONE;
    window->backdrop_active = false;
    HINSTANCE self = GetModuleHandleW(NULL);
    WNDCLASSEXW type = {.cbSize = sizeof type, .style = CS_DBLCLKS, .lpfnWndProc = procedure, .hInstance = self,
                        .hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW), .lpszClassName = IM_CLASS};
    if (!RegisterClassExW(&type) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        window->last_error = IM_WINDOW_ERR_CLASS_REGISTER;
        return false;
    }
    HANDLE heap = GetProcessHeap();
    if (!heap) {
        window->last_error = IM_WINDOW_ERR_OUT_OF_MEMORY;
        return false;
    }
    im_window_state *st = (im_window_state *)HeapAlloc(heap, HEAP_ZERO_MEMORY, sizeof(*st));
    if (!st) {
        window->last_error = IM_WINDOW_ERR_OUT_OF_MEMORY;
        return false;
    }
    uint64_t saved_id = g_next_instance_id++;
    if (saved_id == 0u) saved_id = g_next_instance_id++;
    st->instance_id = saved_id;
    st->opening = true;
    st->preview = preview;
    st->fullscreen = monitor != NULL;
    st->host_parent = parent;
    st->host_ops = ops;
    st->logical_width = window->width;
    st->logical_height = window->height;
    st->cursor = im_win_cursor_for_kind(window->cursor_kind);
    window->state = st;
    HWND handle = NULL;
    if (g_fail_next_create > 0) {
        g_fail_next_create--;
    } else {
        st->dispatch_depth++;
        handle = CreateWindowExW(extended, IM_CLASS, window->title, style, x, y, width, height,
                                 parent, NULL, self, window);
        st->dispatch_depth--;
    }
    if (!handle || st->close_pending || (parent && !ops->parent_valid(parent, handle, preview))) {
        finish_window_teardown(window);
        window->last_error = IM_WINDOW_ERR_CREATE_FAILED;
        return false;
    }
    st->native = handle;
    st->registered_open = true;
    if (g_open_windows == 0) g_ui_thread_id = GetCurrentThreadId();
    g_open_windows++;
    if (!preview) wts_register_window(window, handle);
    if (!preview && !monitor && window->backdrop != IM_BACKDROP_NONE) {
        (void)im_window_set_backdrop(window, window->backdrop);
    }
    RECT initial_max_work = {0};
    im_window_state_kind initial_target_state = IM_WINDOW_NORMAL;
    bool applied_initial_placement = false;
    if (!monitor && !preview && window->has_initial_placement && placement_is_valid(&window->initial_placement)) {
        applied_initial_placement = apply_clamped_placement_to_hwnd(
            window, handle, &window->initial_placement, true, &initial_max_work, &initial_target_state);
    }
    sync_window_number_format(window, handle, false);
    sync_window_palette(window, handle, false);
    st->current_dpi = effective_window_dpi(window, handle);
    /* A cross-process owner can disappear without destroying our owned window. */
    if (parent && !SetTimer(handle, IM_PARENT_TIMER_ID, 50, NULL)) {
        finish_window_teardown(window);
        window->last_error = IM_WINDOW_ERR_CREATE_FAILED;
        return false;
    }
    if (monitor || preview) {
        st->dispatch_depth++;
        bool prepared = !consume_dpi_fit_fault(&g_dpi_fit_fail_set_window_pos) &&
                        SetWindowPos(handle, monitor ? HWND_TOPMOST : NULL, x, y, width, height,
                                     SWP_NOACTIVATE | (preview ? SWP_NOZORDER : 0)) &&
                        !st->close_pending && window_invalidate_full(window, handle);
        if (prepared) paint(window, handle);
        st->dispatch_depth--;
        if (!prepared || !window->painted || st->close_pending || (preview && !ops->parent_valid(parent, handle, preview))) {
            finish_window_teardown(window);
            if (!window->failed) window->last_error = IM_WINDOW_ERR_CREATE_FAILED;
            return false;
        }
    } else if (!fit_client_for_dpi(window, handle, st->logical_width, st->logical_height, st->current_dpi, NULL, 0u)) {
        if (window->state == st && st->instance_id == saved_id) {
            finish_window_teardown(window);
        }
        window->last_error = IM_WINDOW_ERR_CREATE_FAILED;
        return false;
    }
    if (g_before_show_hook && window->state == st && st->instance_id == saved_id && !st->closing && !st->close_pending) {
        void (*hook)(im_window *, HWND, void *) = g_before_show_hook;
        void *user = g_before_show_user;
        g_before_show_hook = NULL;
        g_before_show_user = NULL;
        hook(window, handle, user);
    }
    if (window->state != st || st->instance_id != saved_id || st->closing || st->close_pending) {
        if (!window->state) {
            window->active = false;
            if (!window->failed) window->last_error = IM_WINDOW_ERR_NOT_OPEN;
        }
        return false;
    }
    if ((monitor && (GetWindowLongPtrW(handle, GWL_STYLE) & WS_DISABLED)) ||
        (parent && !ops->parent_valid(parent, handle, preview))) {
        finish_window_teardown(window);
        window->last_error = IM_WINDOW_ERR_CREATE_FAILED;
        return false;
    }
    ShowWindow(handle, activate ? SW_SHOW : SW_SHOWNOACTIVATE);
    if (monitor && window->state == st && st->instance_id == saved_id) {
        st->dispatch_depth++;
        bool activated = ops->activate(st, handle);
        st->dispatch_depth--;
        if (!activated) {
            finish_window_teardown(window);
            if (!window->failed) window->last_error = IM_WINDOW_ERR_CREATE_FAILED;
            return false;
        }
    }
    if (applied_initial_placement && initial_target_state == IM_WINDOW_MAXIMIZED &&
        window->state == st && st->instance_id == saved_id && !st->closing && !st->close_pending &&
        (GetWindowLongPtrW(handle, GWL_STYLE) & WS_MINIMIZE) == 0) {
        st->programmatic_move_depth++;
        if (activate) {
            ShowWindow(handle, SW_SHOWMAXIMIZED);
        } else {
            LONG_PTR style = GetWindowLongPtrW(handle, GWL_STYLE);
            SetWindowLongPtrW(handle, GWL_STYLE, style | WS_MAXIMIZE);
            (void)SetWindowPos(handle, NULL, (int)initial_max_work.left, (int)initial_max_work.top,
                               (int)(initial_max_work.right - initial_max_work.left),
                               (int)(initial_max_work.bottom - initial_max_work.top),
                               SWP_NOACTIVATE | SWP_NOZORDER | SWP_FRAMECHANGED);
        }
        if (window->state == st && st->instance_id == saved_id && st->programmatic_move_depth > 0) {
            st->programmatic_move_depth--;
        }
    }
    if (window->state == st && st->instance_id == saved_id && !st->closing && !st->close_pending) {
        if (!st->has_normal_rect) {
            record_normal_rect_if_normal(window, handle);
        }
        if (!st->has_notified_pos && st->has_normal_rect) {
            st->has_notified_pos = true;
            st->last_notified_left = (int)st->normal_rect.left;
            st->last_notified_top = (int)st->normal_rect.top;
        }
    }
    if (g_after_show_hook && window->state == st && st->instance_id == saved_id && !st->closing && !st->close_pending) {
        void (*hook)(im_window *, HWND, void *) = g_after_show_hook;
        void *user = g_after_show_user;
        g_after_show_hook = NULL;
        g_after_show_user = NULL;
        hook(window, handle, user);
    }
    if (window->state != st || st->instance_id != saved_id) {
        if (!window->state) {
            window->active = false;
            if (!window->failed) window->last_error = IM_WINDOW_ERR_NOT_OPEN;
        }
        return false;
    }
    st->is_minimized = (GetWindowLongPtrW(handle, GWL_STYLE) & WS_MINIMIZE) != 0;
    st->opening = false;
    if (st->closing || st->close_pending) {
        window->active = false;
        if (!window->failed) window->last_error = IM_WINDOW_ERR_NOT_OPEN;
        return false;
    }
    bool nat_active = native_window_is_active(window, handle);
    if (window->active != nat_active) {
        window->active = nat_active;
        st->activation_epoch++;
    }
    if (window->painted &&
        (!st->has_full_paint || st->partial_active_dirty ||
         st->painted_epoch != st->activation_epoch || window->active != st->painted_active)) {
        window->painted = false;
        (void)window_invalidate_full(window, handle);
    }
    return true;
}

bool im_window_open(im_window *window, bool activate) {
    return open_native(window, activate, NULL, false, NULL, NULL);
}

bool im_window_open_owned(im_window *window, uintptr_t owner) {
    if (!owner) {
        if (window) window->last_error = IM_WINDOW_ERR_CREATE_FAILED;
        return false;
    }
    return open_native(window, true, (HWND)owner, false, NULL, &parent_ops);
}

bool im_window_open_child(im_window *window, uintptr_t parent) {
    return open_native(window, false, (HWND)parent, true, NULL, &parent_ops);
}

bool im_window_open_fullscreen(im_window *window, unsigned index) {
    im_monitor monitor;
    if (!im_window_monitor(index, &monitor)) {
        if (window) window->last_error = IM_WINDOW_ERR_CREATE_FAILED;
        return false;
    }
    return open_native(window, true, NULL, false, &monitor, &fullscreen_ops);
}

bool im_window_close(im_window *window) {
    if (!window) return false;
    if (!window->failed) window->last_error = IM_WINDOW_OK;
    if (!window->state || window->state->closing) {
        if (!window->failed) window->last_error = IM_WINDOW_ERR_NOT_OPEN;
        return false;
    }
    window->state->closing = true;
    window->active = false;
    detach_window_worker(window->state);
    window->state->dispatch_depth++;
    im_win_popup_dismiss_for_owner(window);
    window->state->dispatch_depth--;
    if (window->state->dispatch_depth > 0) {
        window->state->close_pending = true;
        return true;
    }
    detach_window_uia(window->state);
    finish_window_teardown(window);
    return true;
}

bool im_window_run_loop(void) {
    if (g_in_run_loop || g_open_windows <= 0 || GetCurrentThreadId() != g_ui_thread_id) return false;
    g_in_run_loop = true;
    MSG message;
    BOOL got = 1;
    bool external_error_quit = false;
    while (g_open_windows > 0 && (got = GetMessageW(&message, NULL, 0, 0)) > 0) {
        if (message.hwnd == NULL && message.message == IM_MSG_LOOP_WAKE) continue;
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    if (got == 0 && message.message == WM_QUIT && message.wParam != 0) {
        external_error_quit = true;
    }
    g_in_run_loop = false;
    return got >= 0 && !external_error_quit;
}

bool im_window_run(im_window *window, bool one_frame) {
    if (!window) return false;
    if (g_in_run_loop) {
        window->last_error = IM_WINDOW_ERR_LOOP_ACTIVE;
        return false;
    }
    g_in_run_loop = true;
    if (!im_window_open(window, !one_frame)) {
        g_in_run_loop = false;
        return false;
    }
    im_window_state *saved_st = window->state;
    uint64_t saved_id = saved_st ? saved_st->instance_id : 0u;
    bool orig_painted = window->painted;
    bool orig_failed = window->failed;
    bool one_frame_settled = false;
    bool external_error_quit = false;

    g_run_window = window;
    g_run_state = saved_st;
    g_run_id = saved_id;
    g_run_one_frame = one_frame;
    g_run_orig_painted = &orig_painted;
    g_run_orig_failed = &orig_failed;

    if (one_frame && window->state == saved_st && saved_st && saved_st->instance_id == saved_id &&
        !saved_st->closing && !saved_st->close_pending && saved_st->native) {
        if ((GetWindowLongPtrW(saved_st->native, GWL_STYLE) & (WS_MINIMIZE | WS_VISIBLE)) != WS_VISIBLE) {
            ShowWindow(saved_st->native, SW_SHOWNOACTIVATE);
        }
    }

    MSG message;
    BOOL got = 1;
    while (true) {
        bool same_live = (window->state == saved_st && saved_st && saved_st->instance_id == saved_id &&
                          !saved_st->closing && !saved_st->close_pending);
        if (same_live) {
            orig_painted = window->painted;
            orig_failed = window->failed;
            if (one_frame) {
                one_frame_settled = one_frame_is_settled(window, saved_st);
                if (one_frame_settled) break;
                if (one_frame_is_terminal(window, saved_st)) {
                    fail(window);
                    orig_failed = true;
                    break;
                }
            }
        }
        if (!same_live || orig_failed) break;
        got = GetMessageW(&message, NULL, 0, 0);
        if (got <= 0) {
            if (got == 0 && message.message == WM_QUIT && message.wParam != 0) {
                external_error_quit = true;
            }
            break;
        }
        if (message.hwnd == NULL && message.message == IM_MSG_LOOP_WAKE) continue;
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }

    g_run_window = NULL;
    g_run_state = NULL;
    g_run_id = 0u;
    g_run_one_frame = false;
    g_run_orig_painted = NULL;
    g_run_orig_failed = NULL;
    g_in_run_loop = false;

    if (window->state == saved_st && saved_st && saved_st->instance_id == saved_id) {
        orig_painted = window->painted;
        orig_failed = window->failed;
        if (one_frame && !one_frame_settled) {
            one_frame_settled = one_frame_is_settled(window, saved_st);
        }
        im_window_close(window);
    }
    return got >= 0 && !external_error_quit && (one_frame ? one_frame_settled : orig_painted) && !orig_failed;
}

bool im_window_set_min_size(im_window *window, int min_width_dip, int min_height_dip) {
    if (!window) return false;
    if (min_width_dip < 0 || min_height_dip < 0 || min_width_dip > 32767 || min_height_dip > 32767) {
        window->last_error = IM_WINDOW_ERR_INVALID_SIZE;
        return false;
    }
    window->min_width = min_width_dip;
    window->min_height = min_height_dip;
    window->last_error = IM_WINDOW_OK;
    if (window->state && window->state->native && (min_width_dip > 0 || min_height_dip > 0)) {
        HWND handle = window->state->native;
        int dpi = effective_window_dpi(window, handle);
        RECT outer, inner;
        if (GetWindowRect(handle, &outer) && GetClientRect(handle, &inner)) {
            int cw = inner.right - inner.left;
            int ch = inner.bottom - inner.top;
            int mw = min_width_dip > 0 ? dip_to_px(min_width_dip, dpi) : 0;
            int mh = min_height_dip > 0 ? dip_to_px(min_height_dip, dpi) : 0;
            if ((mw > 0 && cw < mw) || (mh > 0 && ch < mh)) {
                int fw = (outer.right - outer.left) - cw;
                int fh = (outer.bottom - outer.top) - ch;
                int nw = (mw > cw ? mw : cw) + fw;
                int nh = (mh > ch ? mh : ch) + fh;
                SetWindowPos(handle, NULL, 0, 0, nw, nh, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
            }
        }
    }
    return true;
}

static bool rollback_outer_size(im_window *window, HWND handle, im_window_state *st, uint64_t sid,
                                const RECT *prev_outer) {
    if (!window || !handle || !st || !prev_outer) return false;
    if (window->state != st || st->instance_id != sid || st->closing || st->close_pending) return false;
    if ((GetWindowLongPtrW(handle, GWL_STYLE) & (WS_MAXIMIZE | WS_MINIMIZE)) != 0) return false;
    int pw = prev_outer->right - prev_outer->left;
    int ph = prev_outer->bottom - prev_outer->top;
    if (pw <= 0 || ph <= 0) return false;
    st->dpi_change_depth++;
    BOOL moved = consume_dpi_fit_fault(&g_dpi_fit_fail_set_window_pos)
        ? FALSE
        : SetWindowPos(handle, NULL, 0, 0, pw, ph, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    if (window->state == st && st->instance_id == sid && st->dpi_change_depth > 0) {
        st->dpi_change_depth--;
    }
    if (!moved) return false;
    if (window->state != st || st->instance_id != sid || st->closing || st->close_pending) return false;
    RECT after = {0, 0, 0, 0};
    if (!GetWindowRect(handle, &after)) return false;
    return (after.right - after.left) == pw && (after.bottom - after.top) == ph;
}

bool im_window_set_client_size(im_window *window, int width_dip, int height_dip) {
    if (!window) return false;
    if (!window_is_live(window)) {
        window->last_error = IM_WINDOW_ERR_NOT_OPEN;
        return false;
    }
    if (width_dip < 1 || height_dip < 1 || width_dip > 32767 || height_dip > 32767) {
        window->last_error = IM_WINDOW_ERR_INVALID_SIZE;
        return false;
    }
    if ((window->min_width > 0 && width_dip < window->min_width) ||
        (window->min_height > 0 && height_dip < window->min_height)) {
        window->last_error = IM_WINDOW_ERR_INVALID_SIZE;
        return false;
    }
    im_window_state *st = window->state;
    uint64_t sid = st->instance_id;
    HWND handle = st->native;
    if ((GetWindowLongPtrW(handle, GWL_STYLE) & (WS_MAXIMIZE | WS_MINIMIZE)) != 0) {
        window->last_error = IM_WINDOW_ERR_INVALID_SIZE;
        return false;
    }
    RECT prev_outer = {0, 0, 0, 0};
    if (!GetWindowRect(handle, &prev_outer)) {
        window->last_error = IM_WINDOW_ERR_DRAW_FAILED;
        return false;
    }
    int dpi = effective_window_dpi(window, handle);
    int target_cw = dip_to_px(width_dip, dpi);
    int target_ch = dip_to_px(height_dip, dpi);
    uint32_t my_gen = ++st->dpi_fit_gen;
    uint32_t commit_before = st->dpi_commit_gen;
    int inv_before = st->full_invalidate_count;
    uint32_t fail_seq_before = st->invalidate_fail_seq;

    bool fitted = fit_client_for_dpi(window, handle, width_dip, height_dip, dpi, NULL, my_gen);
    if (window->state != st || st->instance_id != sid || st->closing || st->close_pending) {
        window->last_error = IM_WINDOW_ERR_NOT_OPEN;
        return false;
    }
    if ((GetWindowLongPtrW(handle, GWL_STYLE) & (WS_MAXIMIZE | WS_MINIMIZE)) != 0) {
        window->last_error = IM_WINDOW_ERR_INVALID_SIZE;
        return false;
    }
    if (st->dpi_fit_gen != my_gen) {
        if (st->dpi_commit_gen != commit_before) {
            window->last_error = IM_WINDOW_ERR_INVALID_SIZE;
            return false;
        }
        bool rb = rollback_outer_size(window, handle, st, sid, &prev_outer);
        if (window->state == st && st->instance_id == sid) {
            if (!rb) st->pending_dpi_fit_on_restore = true;
            window->last_error = rb ? IM_WINDOW_ERR_INVALID_SIZE : IM_WINDOW_ERR_DRAW_FAILED;
        }
        return false;
    }
    if (!fitted) {
        bool rb = rollback_outer_size(window, handle, st, sid, &prev_outer);
        if (window->state == st && st->instance_id == sid) {
            if (!rb) st->pending_dpi_fit_on_restore = true;
            window->last_error = IM_WINDOW_ERR_DRAW_FAILED;
        }
        return false;
    }
    RECT actual = {0, 0, 0, 0};
    BOOL got_actual = consume_dpi_fit_fault(&g_dpi_fit_fail_client_rect) ? FALSE : GetClientRect(handle, &actual);
    if (!got_actual) {
        bool rb = rollback_outer_size(window, handle, st, sid, &prev_outer);
        if (window->state == st && st->instance_id == sid) {
            if (!rb) st->pending_dpi_fit_on_restore = true;
            window->last_error = IM_WINDOW_ERR_DRAW_FAILED;
        }
        return false;
    }
    if (actual.right != target_cw || actual.bottom != target_ch) {
        bool rb = rollback_outer_size(window, handle, st, sid, &prev_outer);
        if (window->state == st && st->instance_id == sid) {
            if (!rb) st->pending_dpi_fit_on_restore = true;
            window->last_error = rb ? IM_WINDOW_ERR_INVALID_SIZE : IM_WINDOW_ERR_DRAW_FAILED;
        }
        return false;
    }
    if (st->full_invalidate_count == inv_before && st->invalidate_fail_seq == fail_seq_before) {
        (void)window_invalidate_full(window, handle);
    }
    if (window->state != st || st->instance_id != sid || st->closing || st->close_pending) {
        window->last_error = IM_WINDOW_ERR_NOT_OPEN;
        return false;
    }
    if (st->invalidate_fail_seq != fail_seq_before) {
        bool rb = rollback_outer_size(window, handle, st, sid, &prev_outer);
        if (window->state == st && st->instance_id == sid) {
            if (!rb) st->pending_dpi_fit_on_restore = true;
            window->last_error = IM_WINDOW_ERR_DRAW_FAILED;
        }
        return false;
    }
    st->logical_width = width_dip;
    st->logical_height = height_dip;
    st->pending_dpi_fit_on_restore = false;
    st->dpi_commit_gen++;
    window->width = width_dip;
    window->height = height_dip;
    record_normal_rect_if_normal(window, handle);
    window->last_error = IM_WINDOW_OK;
    return true;
}

bool im_window_set_state(im_window *window, im_window_state_kind state) {
    if (!window) return false;
    if (!window_is_live(window)) {
        window->last_error = IM_WINDOW_ERR_NOT_OPEN;
        return false;
    }
    int cmd = SW_SHOWNORMAL;
    if (state == IM_WINDOW_MINIMIZED) cmd = SW_MINIMIZE;
    else if (state == IM_WINDOW_MAXIMIZED) cmd = SW_MAXIMIZE;
    else if (state != IM_WINDOW_NORMAL) {
        window->last_error = IM_WINDOW_ERR_INVALID_SIZE;
        return false;
    }
    im_window_state *st = window->state;
    uint64_t saved_id = st->instance_id;
    uint32_t saved_fail_seq = st->invalidate_fail_seq;
    window->last_error = IM_WINDOW_OK;
    st->programmatic_move_depth++;
    ShowWindow(st->native, cmd);
    if (window->state == st && st->instance_id == saved_id && st->programmatic_move_depth > 0) {
        st->programmatic_move_depth--;
    }
    if (window->state != st || st->instance_id != saved_id) {
        if (!window->state) {
            window->active = false;
            if (!window->failed) window->last_error = IM_WINDOW_ERR_NOT_OPEN;
        }
        return false;
    }
    if (st->closing || st->close_pending) {
        window->active = false;
        if (!window->failed) window->last_error = IM_WINDOW_ERR_NOT_OPEN;
        return false;
    }
    if (st->invalidate_fail_seq != saved_fail_seq) {
        window->last_error = IM_WINDOW_ERR_DRAW_FAILED;
        return false;
    }
    window->last_error = IM_WINDOW_OK;
    return true;
}

im_window_state_kind im_window_get_state(const im_window *window) {
    if (!window || !window->state || !window->state->native) return IM_WINDOW_NORMAL;
    LONG_PTR style = GetWindowLongPtrW(window->state->native, GWL_STYLE);
    if ((style & WS_MINIMIZE) != 0) return IM_WINDOW_MINIMIZED;
    if ((style & WS_MAXIMIZE) != 0) return IM_WINDOW_MAXIMIZED;
    return IM_WINDOW_NORMAL;
}

bool im_window_get_placement(const im_window *window, im_window_placement *out) {
    if (!window || !out) return false;
    if (!window->state || !window->state->native || window->state->closing || window->state->close_pending) {
        return false;
    }
    if (g_ui_thread_id != 0u && GetCurrentThreadId() != g_ui_thread_id) {
        return false;
    }
    im_window_state *st = window->state;
    HWND handle = st->native;
    im_window_state_kind cur_state = im_window_get_state(window);
    if (cur_state == IM_WINDOW_NORMAL) {
        RECT rc = {0};
        if (!GetWindowRect(handle, &rc) || rc.right <= rc.left || rc.bottom <= rc.top) {
            return false;
        }
        int dpi = effective_window_dpi(window, handle);
        st->normal_rect = rc;
        st->has_normal_rect = true;
        st->normal_dpi = dpi;
        out->left = (int)rc.left;
        out->top = (int)rc.top;
        out->width = (int)(rc.right - rc.left);
        out->height = (int)(rc.bottom - rc.top);
        out->dpi = dpi;
        out->state = IM_WINDOW_NORMAL;
        return true;
    }
    if (!st->has_normal_rect) return false;
    out->left = (int)st->normal_rect.left;
    out->top = (int)st->normal_rect.top;
    out->width = (int)(st->normal_rect.right - st->normal_rect.left);
    out->height = (int)(st->normal_rect.bottom - st->normal_rect.top);
    out->dpi = st->normal_dpi > 0 ? st->normal_dpi : effective_window_dpi(window, handle);
    out->state = cur_state;
    return true;
}

bool im_window_set_placement(im_window *window, const im_window_placement *placement) {
    if (!window) return false;
    if (!window->state) {
        if (!placement) {
            window->has_initial_placement = false;
            window->initial_placement = (im_window_placement){0};
            window->last_error = IM_WINDOW_OK;
            return true;
        }
        if (!placement_is_valid(placement)) {
            window->last_error = IM_WINDOW_ERR_INVALID_SIZE;
            return false;
        }
        window->has_initial_placement = true;
        window->initial_placement = *placement;
        window->last_error = IM_WINDOW_OK;
        return true;
    }
    if (!placement) {
        window->last_error = IM_WINDOW_ERR_ALREADY_OPEN;
        return false;
    }
    if (!placement_is_valid(placement)) {
        window->last_error = IM_WINDOW_ERR_INVALID_SIZE;
        return false;
    }
    if (!window_is_live(window) || (g_ui_thread_id != 0u && GetCurrentThreadId() != g_ui_thread_id)) {
        window->last_error = IM_WINDOW_ERR_NOT_OPEN;
        return false;
    }
    im_window_state *st = window->state;
    uint64_t sid = st->instance_id;
    HWND handle = st->native;
    im_window_placement prev = {0};
    bool has_prev = im_window_get_placement(window, &prev);
    im_window_state_kind prev_state = im_window_get_state(window);
    RECT prev_normal_rect = st->normal_rect;
    bool prev_has_normal = st->has_normal_rect;
    int prev_normal_dpi = st->normal_dpi;
    int prev_logical_w = st->logical_width;
    int prev_logical_h = st->logical_height;
    int prev_current_dpi = st->current_dpi;
    int prev_win_w = window->width;
    int prev_win_h = window->height;
    uint32_t saved_fail_seq = st->invalidate_fail_seq;
    if (prev_state != IM_WINDOW_NORMAL) {
        st->programmatic_move_depth++;
        ShowWindow(handle, SW_RESTORE);
        if (window->state != st || st->instance_id != sid || st->closing || st->close_pending) {
            if (window->state == st && st->instance_id == sid && st->programmatic_move_depth > 0) {
                st->programmatic_move_depth--;
            }
            if (!window->failed) window->last_error = IM_WINDOW_ERR_NOT_OPEN;
            return false;
        }
        if (st->programmatic_move_depth > 0) st->programmatic_move_depth--;
    }
    RECT work = {0};
    im_window_state_kind target_state = IM_WINDOW_NORMAL;
    if (!apply_clamped_placement_to_hwnd(window, handle, placement, false, &work, &target_state)) {
        if (window->state == st && st->instance_id == sid && !st->closing && !st->close_pending && has_prev) {
            st->programmatic_move_depth++;
            (void)SetWindowPos(handle, NULL, prev.left, prev.top, prev.width, prev.height,
                               SWP_NOACTIVATE | SWP_NOZORDER);
            if (window->state == st && st->instance_id == sid && !st->closing && !st->close_pending) {
                if (prev_state == IM_WINDOW_MAXIMIZED) ShowWindow(handle, SW_MAXIMIZE);
                else if (prev_state == IM_WINDOW_MINIMIZED) ShowWindow(handle, SW_MINIMIZE);
            }
            if (window->state == st && st->instance_id == sid) {
                st->normal_rect = prev_normal_rect;
                st->has_normal_rect = prev_has_normal;
                st->normal_dpi = prev_normal_dpi;
                st->logical_width = prev_logical_w;
                st->logical_height = prev_logical_h;
                st->current_dpi = prev_current_dpi;
                window->width = prev_win_w;
                window->height = prev_win_h;
                if (st->programmatic_move_depth > 0) st->programmatic_move_depth--;
            }
        }
        if (window->state == st && st->instance_id == sid) {
            window->last_error = IM_WINDOW_ERR_DRAW_FAILED;
        }
        return false;
    }
    if (target_state == IM_WINDOW_MAXIMIZED && window->state == st && st->instance_id == sid && !st->closing && !st->close_pending) {
        st->programmatic_move_depth++;
        ShowWindow(handle, SW_MAXIMIZE);
        if (window->state != st || st->instance_id != sid || st->closing || st->close_pending) {
            if (window->state == st && st->instance_id == sid && st->programmatic_move_depth > 0) {
                st->programmatic_move_depth--;
            }
            if (!window->state) window->active = false;
            if (!window->failed) window->last_error = IM_WINDOW_ERR_NOT_OPEN;
            return false;
        }
        if (st->programmatic_move_depth > 0) st->programmatic_move_depth--;
    }
    if (window->state != st || st->instance_id != sid || st->closing || st->close_pending) {
        if (!window->state) window->active = false;
        if (!window->failed) window->last_error = IM_WINDOW_ERR_NOT_OPEN;
        return false;
    }
    if (st->invalidate_fail_seq != saved_fail_seq) {
        window->last_error = IM_WINDOW_ERR_DRAW_FAILED;
        return false;
    }
    window->last_error = IM_WINDOW_OK;
    return true;
}

bool im_window_caption_metrics(const im_window *window, im_caption_metrics *out) {
    if (!out || !im_win_is_ui_thread() || !window_is_live(window) || !window->state->caption_test ||
        window->state->caption_fullscreen) return false;
    HWND handle = window->state->native;
    RECT buttons, client;
    if (!caption_strip(handle, &buttons) || !GetClientRect(handle, &client)) return false;
    int left = buttons.left, right = buttons.right;
    if (right <= 0 || left >= client.right) return false;
    im_caption_metrics metrics = {.dpi = GetDpiForWindow(handle)};
    if (left < client.right - right) metrics.left_inset = right < client.right ? right : client.right;
    else metrics.right_inset = left > 0 ? client.right - left : client.right;
    if (!metrics.dpi) return false;
    *out = metrics;
    return true;
}

bool im_window_set_caption(im_window *window, int height_dip, im_caption_test test) {
    if (!im_win_is_ui_thread() || !window_is_live(window) || height_dip < 0 || height_dip > 32767 ||
        ((test == NULL) != (height_dip == 0))) return false;
    im_window_state *st = window->state;
    if (st->fullscreen || st->preview || st->changing_caption || st->caption_fullscreen) return false;
    if (!st->caption_repair && st->caption_test == test && st->caption_height == height_dip) return true;
    HWND handle = st->native;
    uint64_t sid = st->instance_id;
    dwm_probe_once();
    if (!g_dwm_proc || !g_dwm_extend || !g_dwm_get_attr) return false;
    int old_height = st->caption_height;
    im_caption_test old_test = st->caption_test;
    dwm_margins margins = caption_margins(handle, height_dip, window->backdrop_active);
    st->changing_caption = true;
    unsigned faults = st->caption_faults;
    st->caption_faults = 0;
    bool extended = !(faults & IM_FAIL_EXTEND) && SUCCEEDED(g_dwm_extend(handle, &margins));
    if (!window_is_live(window) || window->state != st || st->instance_id != sid) return false;
    if (!extended) {
        st->changing_caption = false;
        window->last_error = IM_WINDOW_ERR_DRAW_FAILED;
        return false;
    }
    st->caption_test = test;
    st->caption_height = height_dip;
    UINT flags = SWP_NOSIZE | SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED;
    uint32_t seq = st->invalidate_fail_seq;
    bool ok = SetWindowPos(handle, NULL, 0, 0, 0, 0, flags) != 0 && !(faults & IM_FAIL_FRAME);
    if (!window_is_live(window) || window->state != st || st->instance_id != sid) return false;
    ok = ok && seq == st->invalidate_fail_seq && window_invalidate_full(window, handle);
    st->caption_repair = false;
    if (!ok) {
        /* A frame change can already have sent WM_NCCALCSIZE. Recalculate
           the old client area even when restoring the glass margins fails. */
        st->caption_test = old_test;
        st->caption_height = old_height;
        margins = caption_margins(handle, old_height, window->backdrop_active);
        bool restored = !(faults & IM_FAIL_RESTORE) && SUCCEEDED(g_dwm_extend(handle, &margins));
        if (!window_is_live(window) || window->state != st || st->instance_id != sid) return false;
        bool resized = SetWindowPos(handle, NULL, 0, 0, 0, 0, flags) != 0;
        if (!window_is_live(window) || window->state != st || st->instance_id != sid) return false;
        bool repainted = window_invalidate_full(window, handle);
        st->caption_repair = !restored || !resized || !repainted;
    }
    st->changing_caption = false;
    window->last_error = ok ? IM_WINDOW_OK : IM_WINDOW_ERR_DRAW_FAILED;
    return ok;
}

bool im_window_set_caption_fullscreen(im_window *window, bool enabled) {
    if (!im_win_is_ui_thread() || !window_is_live(window)) return false;
    im_window_state *st = window->state;
    if (!st->caption_test || st->changing_caption || st->caption_repair) return false;
    if (enabled == st->caption_fullscreen) return true;
    HWND handle = st->native;
    uint64_t sid = st->instance_id;
    LONG_PTR style = GetWindowLongPtrW(handle, GWL_STYLE);
    RECT before;
    if ((style & (WS_MINIMIZE | WS_MAXIMIZE)) || !GetWindowRect(handle, &before)) return false;
    RECT target = st->caption_restore_bounds;
    LONG_PTR next = st->caption_restore_style;
    if (enabled) {
        MONITORINFO monitor = {.cbSize = sizeof(monitor)};
        if (!GetMonitorInfoW(MonitorFromWindow(handle, MONITOR_DEFAULTTONEAREST), &monitor)) return false;
        st->caption_restore_bounds = before;
        st->caption_restore_style = style;
        target = monitor.rcMonitor;
        next = (style & ~WS_OVERLAPPEDWINDOW) | WS_POPUP;
    }
    st->changing_caption = true;
    bool ok = false;
    for (int attempt = 0; attempt < 2; ++attempt) {
        bool full = attempt ? !enabled : enabled;
        RECT r = attempt ? before : target;
        st->caption_fullscreen = full;
        dwm_margins margins = caption_margins(handle, full ? 0 : st->caption_height, window->backdrop_active);
        bool frame = SUCCEEDED(g_dwm_extend(handle, &margins));
        if (!window_is_live(window) || window->state != st || st->instance_id != sid) return false;
        bool styled = SetWindowLongPtrW(handle, GWL_STYLE, attempt ? style : next) != 0;
        if (!window_is_live(window) || window->state != st || st->instance_id != sid) return false;
        bool placed = SetWindowPos(handle, NULL, r.left, r.top, r.right-r.left, r.bottom-r.top,
                                   SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOACTIVATE) != 0;
        if (!window_is_live(window) || window->state != st || st->instance_id != sid) return false;
        if (frame && styled && placed && window_invalidate_full(window, handle)) {
            ok = attempt == 0;
            break;
        }
    }
    st->changing_caption = false;
    window->last_error = ok ? IM_WINDOW_OK : IM_WINDOW_ERR_DRAW_FAILED;
    return ok;
}

bool im_window_set_title_bar_height(im_window *window, int height_dip) {
    if (!window) return false;
    if (height_dip < 0 || height_dip > 32767) {
        window->last_error = IM_WINDOW_ERR_INVALID_SIZE;
        return false;
    }
    window->title_bar_height = height_dip;
    window->last_error = IM_WINDOW_OK;
    return true;
}

bool im_window_set_icon_rgba(im_window *window, const uint32_t *argb_pixels, int width, int height) {
    if (!window) return false;
    if (!window->state || !window->state->native) {
        window->last_error = IM_WINDOW_ERR_NOT_OPEN;
        return false;
    }
    HWND handle = window->state->native;
    if (!argb_pixels && width == 0 && height == 0) {
        SendMessageW(handle, WM_SETICON, ICON_SMALL, 0);
        SendMessageW(handle, WM_SETICON, ICON_BIG, 0);
        if (window->state->icon) {
            DestroyIcon(window->state->icon);
            window->state->icon = NULL;
        }
        window->last_error = IM_WINDOW_OK;
        return true;
    }
    if (!argb_pixels || width < 1 || width > 256 || height < 1 || height > 256) {
        window->last_error = IM_WINDOW_ERR_INVALID_SIZE;
        return false;
    }
    size_t mask_stride = (size_t)(((width + 15) / 16) * 2);
    size_t mask_bytes = mask_stride * (size_t)height;
    HANDLE heap = GetProcessHeap();
    void *mask_bits = heap ? HeapAlloc(heap, HEAP_ZERO_MEMORY, mask_bytes) : NULL;
    if (!mask_bits) {
        window->last_error = IM_WINDOW_ERR_OUT_OF_MEMORY;
        return false;
    }
    HBITMAP color_bmp = CreateBitmap(width, height, 1, 32, argb_pixels);
    HBITMAP mask_bmp = CreateBitmap(width, height, 1, 1, mask_bits);
    HeapFree(heap, 0, mask_bits);
    if (!color_bmp || !mask_bmp) {
        if (color_bmp) DeleteObject(color_bmp);
        if (mask_bmp) DeleteObject(mask_bmp);
        window->last_error = IM_WINDOW_ERR_CREATE_FAILED;
        return false;
    }
    ICONINFO ii = {.fIcon = TRUE, .xHotspot = 0, .yHotspot = 0, .hbmMask = mask_bmp, .hbmColor = color_bmp};
    HICON new_icon = CreateIconIndirect(&ii);
    DeleteObject(color_bmp);
    DeleteObject(mask_bmp);
    if (!new_icon) {
        window->last_error = IM_WINDOW_ERR_CREATE_FAILED;
        return false;
    }
    SendMessageW(handle, WM_SETICON, ICON_SMALL, (LPARAM)new_icon);
    SendMessageW(handle, WM_SETICON, ICON_BIG, (LPARAM)new_icon);
    if (window->state->icon) {
        DestroyIcon(window->state->icon);
    }
    window->state->icon = new_icon;
    window->last_error = IM_WINDOW_OK;
    return true;
}

bool im_window_invalidate(im_window *window, int left, int top, int right, int bottom) {
    if (!window_is_live(window) || left >= right || top >= bottom) return false;
    RECT r = {left, top, right, bottom};
    if (!window_invalidate_native(window, window->state->native, &r)) return false;
    if (!window->pending_overflow) {
        if (window->pending_count < IM_WINDOW_MAX_DIRTY_RECTS) {
            window->pending_rects[window->pending_count++] = (im_dirty_rect){left, top, right, bottom};
        } else {
            window->pending_overflow = true;
        }
    }
    window->event_damaged = true;
    return true;
}

bool im_window_invalidate_rects(im_window *window, const im_dirty_rect *rects, int count) {
    if (!window_is_live(window) || !rects || count <= 0) return false;
    bool any = false;
    for (int i = 0; i < count; i++) {
        if (im_window_invalidate(window, rects[i].left, rects[i].top, rects[i].right, rects[i].bottom)) {
            any = true;
        }
    }
    return any;
}

static uint32_t next_frame_token(im_window *window) {
    window->frame_token++;
    if (window->frame_token == 0u) window->frame_token = 1u;
    return window->frame_token;
}

bool im_window_request_frame(im_window *window, uint32_t delay_ms) {
    if (!window_is_live(window)) return false;
    if (window->frame_timer_active && !window->frame_timer_is_posted) {
        KillTimer(window->state->native, (UINT_PTR)window->frame_token);
    }
    uint32_t tok = next_frame_token(window);
    if (delay_ms == 0u) {
        if (!PostMessageW(window->state->native, IM_MSG_FRAME_WAKE, (WPARAM)tok, 0)) {
            window->frame_timer_active = false;
            window->frame_timer_is_posted = false;
            return false;
        }
        window->frame_timer_active = true;
        window->frame_timer_is_posted = true;
        return true;
    }
    if (!SetTimer(window->state->native, (UINT_PTR)tok, (UINT)delay_ms, NULL)) {
        window->frame_timer_active = false;
        window->frame_timer_is_posted = false;
        return false;
    }
    window->frame_timer_active = true;
    window->frame_timer_is_posted = false;
    return true;
}

bool im_window_cancel_frame(im_window *window) {
    if (!window || !window->state || !window->state->native) return false;
    if (window->frame_timer_active && !window->frame_timer_is_posted) {
        KillTimer(window->state->native, (UINT_PTR)window->frame_token);
    }
    next_frame_token(window);
    window->frame_timer_active = false;
    window->frame_timer_is_posted = false;
    return true;
}

bool im_window_cancel_capture(im_window *window) {
    if (!window) return false;
    if (!window->state || !window->state->native) {
        window->last_error = IM_WINDOW_ERR_NOT_OPEN;
        return false;
    }
    im_window_state *st = window->state;
    if (st->closing || st->close_pending) {
        if (window->last_error == IM_WINDOW_OK) window->last_error = IM_WINDOW_ERR_NOT_OPEN;
        return false;
    }
    HWND handle = st->native;
    if (GetCurrentThreadId() != g_ui_thread_id) {
        return false;
    }

    uint64_t sid = st->instance_id;
    bool own_mouse = (st->mouse_captured && g_capture_owner == st && GetCapture() == handle);
    bool had_pointers = (st->active_pointer_count > 0u);

    if (!own_mouse && !had_pointers) {
        window->last_error = IM_WINDOW_OK;
        return false;
    }

    st->dispatch_depth++;
    bool result = false;

    if (own_mouse) {
        st->releasing_capture = true;
        BOOL released = g_test_fail_release_capture ? FALSE : ReleaseCapture();
        if (window->state != st || st->instance_id != sid) {
            return false;
        }
        st->releasing_capture = false;
        if (st->closing || st->close_pending) {
            goto done;
        }
        if (!released && GetCapture() == handle) {
            st->mouse_captured = true;
            g_capture_owner = st;
            window->last_error = IM_WINDOW_ERR_DRAW_FAILED;
            goto done;
        }
    }

    if (had_pointers) {
        for (uint16_t i = 0u; i < st->active_pointer_count; i++) {
            pointer_id_list_add_fifo(st->suppressed_pointer_ids, &st->suppressed_pointer_count, st->active_pointer_ids[i]);
        }
        st->active_pointer_count = 0u;
    }

    if (own_mouse) {
        st->mouse_captured = false;
        st->held_mouse_buttons = 0u;
        if (g_capture_owner == st) g_capture_owner = NULL;
        st->capture_gen++;
        drain_leading_stale_mouse_ups(window, handle, st, sid);
    }

    /* Reconcile mouse hover/leave tracking after releasing mouse capture. */
    if (own_mouse && window->state == st && st->instance_id == sid &&
        !st->closing && !st->close_pending && !st->mouse_captured &&
        g_capture_owner == NULL && !im_win_popup_any_captured()) {
        st->mouse_leave_armed = false;
        st->drain_mouse_leave_depth++;
        drain_stale_mouse_leave(handle);
        if (window->state == st && st->instance_id == sid && st->drain_mouse_leave_depth > 0) {
            st->drain_mouse_leave_depth--;
        }
        if (window->state == st && st->instance_id == sid &&
            !st->closing && !st->close_pending && !st->mouse_captured &&
            g_capture_owner == NULL && !im_win_popup_any_captured()) {
            POINT pt;
            bool have_cursor = !g_test_fail_cursor_pos && GetCursorPos(&pt) && ScreenToClient(handle, &pt);
            bool inside = have_cursor && point_in_interactive_client(window, handle, pt.x, pt.y);
            if (inside) {
                st->mouse_inside = true;
                arm_mouse_leave(window, handle);
            } else if (st->mouse_inside) {
                st->mouse_inside = false;
                send(window, handle, (im_event){
                    .kind = IM_POINTER_LEAVE,
                    .x = have_cursor ? pt.x : 0,
                    .y = have_cursor ? pt.y : 0,
                    .pointer_id = 0u,
                    .mods = current_mods(),
                    .timestamp_ms = win_event_now_ms(),
                    .pointer_kind = IM_POINTER_KIND_MOUSE
                });
            }
        }
    }

    result = true;
    if (window->state == st && st->instance_id == sid && !st->closing && !st->close_pending) {
        window->last_error = IM_WINDOW_OK;
    }

done:
    if (window->state == st && st->instance_id == sid) {
        if (st->dispatch_depth > 0) st->dispatch_depth--;
        if (st->dispatch_depth == 0 && st->close_pending) {
            finish_window_teardown(window);
        }
    }
    return result;
}
