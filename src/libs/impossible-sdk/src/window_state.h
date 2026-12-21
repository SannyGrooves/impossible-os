/* Impossible SDK: private Windows state for im_window (never installed or included from include/). */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <windows.h>
#include <impossible/window.h>
#include "../ui/host.h"
#include "../ui/theme.h"

#define IM_WIN_MAX_TRACKED_POINTERS 256u
#define IM_MSG_WORKER_RESULT (WM_APP + 4)
#define IM_WORKER_RETRY_TIMER_ID ((UINT_PTR)0x100000002ULL)

typedef struct im_window_state {
    HWND native;
    HCURSOR cursor;
    im_caption_test caption_test;
    int caption_height;
    bool changing_caption, caption_repair, caption_fullscreen;
    RECT caption_restore_bounds;
    LONG_PTR caption_restore_style;
    unsigned caption_faults; /* Per-window test injection. */
    HWND host_parent;
    const struct im_window_host_ops *host_ops;
    bool preview, fullscreen, hide_cursor;
    HICON icon;
    bool mouse_captured;
    bool releasing_capture;
    uint32_t held_mouse_buttons;
    uint32_t capture_gen;
    uint32_t active_pointer_ids[IM_WIN_MAX_TRACKED_POINTERS];
    uint16_t active_pointer_count;
    uint32_t suppressed_pointer_ids[IM_WIN_MAX_TRACKED_POINTERS];
    uint16_t suppressed_pointer_count;
    bool mouse_inside;
    bool mouse_leave_armed;
    int drain_mouse_leave_depth;
    int logical_width;
    int logical_height;
    int current_dpi;
    int dpi_change_depth;
    uint32_t dpi_fit_gen;
    uint32_t dpi_commit_gen;
    bool pending_dpi_fit_on_restore;
    bool registered_open;
    bool opening;
    bool closing;
    bool close_pending;
    bool in_on_close;
    int dispatch_depth;
    int paint_depth;
    bool nested_paint_occurred;
    uint64_t instance_id;
    uint32_t activation_epoch;
    bool is_minimized;
    uint32_t minimize_epoch;
    bool has_session_lock_state;
    bool session_locked;
    uint32_t session_lock_epoch;
    bool wts_registered;
    bool wts_retry_timer_active;
    uint32_t wts_retry_count;
    uint32_t wts_attempt_count;
    bool has_normal_rect;
    RECT normal_rect;
    int normal_dpi;
    bool in_size_move;
    int size_move_start_left;
    int size_move_start_top;
    int programmatic_move_depth;
    bool has_notified_pos;
    int last_notified_left;
    int last_notified_top;
    bool skip_initial_dpi_fit;
    bool placement_work_active;
    RECT placement_active_work;
    void (*worker_drain_fn)(void *ctx);
    void (*worker_detach_fn)(void *ctx);
    void *worker_ctx;
    LRESULT (*uia_getobject_fn)(void *ctx, HWND hwnd, WPARAM wparam, LPARAM lparam, bool *out_handled);
    LRESULT (*uia_dispatch_fn)(void *ctx, HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);
    void (*uia_detach_fn)(void *ctx);
    void *uia_ctx;
    uint32_t painted_epoch;
    bool has_full_paint;
    bool painted_active;
    bool partial_active_dirty;
    bool focus_loss_in_flight;
    uint32_t focus_loss_epoch;
    bool redraw_retry_pending;
    bool redraw_retry_posted;
    uint32_t redraw_retry_attempts;
    uint32_t invalidate_fail_seq;
    int full_invalidate_count;
    uint16_t pending_high_surrogate;
    bool has_palette;
    bool has_frame_system_theme;
    bool palette_retry_pending;
    bool last_accent_fallback;
    bool last_transparency;
    im_theme last_frame_system_theme;
    im_palette last_palette;
    im_appearance last_appearance;
    bool has_number_format;
    bool number_format_retry_pending;
    im_number_format last_number_format;
} im_window_state;

/* Shared private Windows resolver from portable im_cursor kind (ui/host.h) to HCURSOR. */
HCURSOR im_win_cursor_for_kind(int kind);

/* Dismiss every open pop-up owned by owner (defined in src/popup.c, called on owner move/size/deactivate/close). */
void im_win_popup_dismiss_for_owner(im_window *owner);

/* True when hwnd is a live pop-up owned by owner (defined in src/popup.c). */
bool im_win_popup_is_owned_hwnd(const im_window *owner, HWND hwnd);

/* True when any open SDK pop-up currently holds mouse capture (defined in src/popup.c). */
bool im_win_popup_any_captured(void);

/* True when handle refers to an open pop-up owned by owner (defined in src/popup.c). */
bool im_win_popup_owned_by(im_popup_handle handle, const im_window *owner);

/* Return the native HWND of an open pop-up handle, or NULL if closed/stale (defined in src/popup.c). */
HWND im_win_popup_hwnd(im_popup_handle handle);

/* Internal monitor-enumeration seam for native pop-up placement (defined in src/popup.c). */
typedef struct im_win_popup_monitor_ops {
    BOOL (*enum_monitors)(void *user, MONITORENUMPROC proc, LPARAM data);
    BOOL (*get_monitor_info)(void *user, HMONITOR mon, LPMONITORINFO info);
    void *user;
} im_win_popup_monitor_ops;

/* Internal locale-query seam for regional number formatting tests (defined in src/settings.c). */
typedef struct im_win_locale_ops {
    int (*get_locale_info_ex)(void *user, LPCWSTR locale, LCTYPE lctype, LPWSTR buf, int cch);
    void *user;
} im_win_locale_ops;

void im_win_set_locale_ops(const im_win_locale_ops *ops);
bool im_win_number_format_equal(const im_number_format *a, const im_number_format *b);

/* Enumerate every monitor via ops (or real Win32 when ops is NULL) and select the target work area.
   Returns false if enumeration or any GetMonitorInfoW call fails or no monitors exist. */
bool im_win_popup_select_native_monitor(const im_win_popup_monitor_ops *ops,
                                        int32_t anchor_left, int32_t anchor_top,
                                        int32_t anchor_right, int32_t anchor_bottom,
                                        HMONITOR *out_mon, RECT *out_work);

/* Internal placement seam for native pop-up cross-monitor DPI probing and rollback (defined in src/popup.c). */
typedef struct im_win_popup_place_ops {
    im_win_popup_monitor_ops monitor;
    BOOL (*get_window_rect)(void *user, HWND hwnd, LPRECT rect);
    HMONITOR (*monitor_from_window)(void *user, HWND hwnd, DWORD flags);
    UINT (*get_dpi_for_window)(void *user, HWND hwnd);
    BOOL (*set_window_pos)(void *user, HWND hwnd, HWND insert_after, int x, int y, int cx, int cy, UINT flags);
    void *user;
} im_win_popup_place_ops;

/* Place or move popup_hwnd via ops (or real Win32 when ops is NULL). */
bool im_win_popup_place_with_ops(const im_win_popup_place_ops *ops,
                                 HWND popup_hwnd, HWND owner_hwnd,
                                 int32_t anchor_left, int32_t anchor_top,
                                 int32_t anchor_right, int32_t anchor_bottom,
                                 int width_dip, int height_dip, im_popup_edge placement,
                                 bool initial_hidden, im_popup_bounds *out_bounds, bool *out_needs_repaint);

/* Wake an active SDK message loop when its exit condition is met (defined in src/window.c, called from window/popup proc exit). */
void im_win_maybe_wake_loop(void);

/* True when called on the active window UI thread (or before any window is open). */
bool im_win_is_ui_thread(void);

/* Test-only fault-injection and observation hooks for window lifecycle, activation, and invalidation. */
void im_win_test_pointer_sample(const POINT *point);
void im_win_test_activation_result(int result);
void im_win_test_fail_next_create(int fail_flag);
void im_win_test_fail_next_draw(int fail_flag);
void im_win_test_fail_next_present(void);

typedef struct im_win_wts_stats {
    int register_calls;
    int register_ok;
    int unregister_calls;
    HWND last_register_hwnd;
    DWORD last_register_flags;
    HWND last_unregister_hwnd;
} im_win_wts_stats;

/* WTS session-notification test seam (0=normal, 1=missing DLL, 2=missing register export,
   3=missing unregister export, 4=fail first fail_count register calls then succeed, 5=fail all). */
void im_win_test_set_wts_fault(int mode, int fail_count, uint32_t retry_ms);
void im_win_test_reset_wts_stats(void);
void im_win_test_get_wts_stats(im_win_wts_stats *out);
bool im_win_test_is_wts_registered(const im_window *window);

/* Pure integer placement clamping helper and test seams for monitor/DPI/SetWindowPos simulation. */
bool im_win_clamp_placement_to_work(const im_window_placement *req, const RECT *work, int target_dpi,
                                    int min_outer_w, int min_outer_h, im_window_placement *out);
void im_win_test_set_placement_monitor_ops(const im_win_popup_monitor_ops *ops);
void im_win_test_set_placement_dpi_override(int dpi);
void im_win_test_fail_next_placement_pos(int fail_count);
void im_win_test_reset_closing_invalidates(void);
int im_win_test_closing_invalidates(void);
void im_win_test_reset_full_invalidates(im_window *window);
int im_win_test_full_invalidates(const im_window *window);
enum { IM_FAIL_EXTEND = 1, IM_FAIL_FRAME = 2, IM_FAIL_RESTORE = 4 };
void im_win_test_fail_next_invalidate(int fail_count);
void im_win_test_fail_next_post(int fail_count);
void im_win_test_set_before_show_hook(void (*hook)(im_window *window, HWND hwnd, void *user), void *user);
void im_win_test_set_after_show_hook(void (*hook)(im_window *window, HWND hwnd, void *user), void *user);
void im_win_test_set_dwm_dark_fault(int mode, int *out_calls);
void im_win_test_set_track_mouse_event_hook(BOOL (*hook)(LPTRACKMOUSEEVENT tme, void *user), void *user);
void im_win_test_set_drain_hook(void (*hook)(HWND hwnd, int phase, void *user), void *user);
void im_win_test_fail_next_client_rect(int fail_count);
void im_win_test_set_dpi_override(int dpi);
void im_win_test_set_dpi_fit_faults(int fail_window_rect, int fail_client_rect,
                                    int fail_set_window_pos, int frame_delta_pass0);
void im_win_test_set_cancel_capture_faults(bool fail_release, bool fail_cursor);
void im_win_test_set_message_extra_info(bool override, LPARAM value);
bool im_win_test_native_active_for_hwnd(const im_window *window, HWND active_hwnd);

/* Test-only fault-injection hook for multi-format clipboard copy (1=prep, 2=first SetClipboardData, 3=second). */
void im_win_clipboard_test_fail_stage(int stage);

/* Injectable low-level Windows settings seam for src/appearance.c tests (NULL members fall back to Win32). */
typedef struct im_win_appearance_ops {
    LONG (*reg_get_value)(void *user, HKEY key, LPCWSTR subkey, LPCWSTR value,
                          DWORD flags, LPDWORD type, PVOID data, LPDWORD pcb);
    BOOL (*system_parameters_info)(void *user, UINT action, UINT param, PVOID pv, UINT win_ini);
    UINT (*get_caret_blink_time)(void *user);
    UINT (*get_double_click_time)(void *user);
    void *user;
} im_win_appearance_ops;

/* Install or clear (NULL) the active test appearance seam used by im_win_read_appearance_with_ops(NULL, ...). */
void im_win_set_appearance_ops(const im_win_appearance_ops *ops);

/* Read ONLY the Windows High Contrast flag using ops (or active/Win32 when NULL),
   so native frame contrast clearing still succeeds even when an unrelated appearance setting fails. */
bool im_win_is_high_contrast_with_ops(const im_win_appearance_ops *ops, bool *out_hc);

/* Read a complete Windows appearance and user settings snapshot using ops (or active/Win32 when NULL). */
bool im_win_read_appearance_with_ops(const im_win_appearance_ops *ops,
                                     im_appearance *out, bool *out_accent_fallback);

/* Read a complete Windows theme/accent/high-contrast palette snapshot and transparency preference;
   false on read failure. Sets *out_accent_fallback when 7-slot AccentPalette was unavailable. */
bool im_win_read_system_settings(im_palette *out_palette, bool *out_transparency, bool *out_accent_fallback);

/* Compare two im_palette snapshots for exact theme and slot equality. */
static inline bool im_palette_equal(const im_palette *a, const im_palette *b) {
    if (!a || !b) return false;
    if (a->theme != b->theme) return false;
    for (int i = 0; i < IM_SLOT_COUNT; i++) {
        if (a->slot[i] != b->slot[i]) return false;
    }
    return true;
}
