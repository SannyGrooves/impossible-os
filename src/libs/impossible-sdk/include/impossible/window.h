/* Impossible SDK: one window whose program paints every pixel. Tier 1. */
#pragma once
#include <impossible/base.h>

#ifdef __cplusplus
extern "C" {
#endif

/* An integer device-pixel update rectangle [left, right) x [top, bottom). */
typedef struct im_dirty_rect {
    int left, top, right, bottom;
} im_dirty_rect;

/* Maximum number of individual dirty rectangles preserved across invalidations before paint. */
#define IM_WINDOW_MAX_DIRTY_RECTS 16

/* The pixels of a window while it is painted. */
typedef struct im_canvas {
    uint32_t *pixels; /* 0x00RRGGBB, top row first, width pixels per row; while the window's backdrop_active is
                         true, 0xAARRGGBB premultiplied: alpha 0 shows the system backdrop, 255 is opaque */
    int width, height;
    float scale; /* 1.0 at 96 DPI */
    im_dirty_rect dirty; /* bounding update rectangle from Windows WM_PAINT */
    const im_dirty_rect *dirty_rects; /* individual disjoint dirty rectangles (at least 1) */
    int dirty_count;
    bool full_redraw; /* true on first paint, resize, scale change, or full-client invalidation */
} im_canvas;

/* Modifier key bitmask carried on im_event.mods. */
#define IM_MOD_SHIFT 0x01u
#define IM_MOD_CTRL  0x02u
#define IM_MOD_ALT   0x04u

/* Pointer device kind carried on im_event.pointer_kind. */
typedef enum im_pointer_kind {
    IM_POINTER_KIND_MOUSE = 0,
    IM_POINTER_KIND_TOUCH = 1,
    IM_POINTER_KIND_PEN   = 2
} im_pointer_kind;

/* Which mouse button changed state on IM_POINTER_DOWN / IM_POINTER_UP. */
typedef enum im_mouse_button {
    IM_MOUSE_BUTTON_NONE      = 0,
    IM_MOUSE_BUTTON_PRIMARY   = 1,
    IM_MOUSE_BUTTON_SECONDARY = 2,
    IM_MOUSE_BUTTON_MIDDLE    = 3,
    IM_MOUSE_BUTTON_X1        = 4,
    IM_MOUSE_BUTTON_X2        = 5
} im_mouse_button;

/* Held mouse button bitmask carried on im_event.mouse_buttons. */
#define IM_MOUSE_BUTTON_MASK_PRIMARY   0x01u
#define IM_MOUSE_BUTTON_MASK_SECONDARY 0x02u
#define IM_MOUSE_BUTTON_MASK_MIDDLE    0x04u
#define IM_MOUSE_BUTTON_MASK_X1        0x08u
#define IM_MOUSE_BUTTON_MASK_X2        0x10u

/* Field validity bitmask carried on im_event.pointer_valid_mask. */
#ifndef IM_POINTER_HAS_PRESSURE
#define IM_POINTER_HAS_PRESSURE  0x01u
#define IM_POINTER_HAS_TILT_X    0x02u
#define IM_POINTER_HAS_TILT_Y    0x04u
#define IM_POINTER_HAS_PEN_FLAGS 0x08u
#endif

/* Pen state flags carried on im_event.pen_flags. */
#ifndef IM_PEN_FLAG_BARREL
#define IM_PEN_FLAG_BARREL     0x01u
#define IM_PEN_FLAG_INVERTED   0x02u
#define IM_PEN_FLAG_ERASER     0x04u
#define IM_PEN_FLAG_IN_CONTACT 0x08u
#endif

/* What the user or system did (existing enum values preserved at 0..4; new kinds appended). */
typedef enum im_event_kind {
    IM_POINTER_MOVE,
    IM_POINTER_DOWN,
    IM_POINTER_UP,
    IM_KEY_DOWN,
    IM_THEME_CHANGED,
    IM_POINTER_CANCEL,
    IM_POINTER_WHEEL,
    IM_TOUCH_DOWN,
    IM_TOUCH_MOVE,
    IM_TOUCH_UP,
    IM_TOUCH_CANCEL,
    IM_KEY_UP,
    IM_TEXT_INPUT,
    IM_DPI_CHANGED,
    IM_WINDOW_FOCUS_LOST,
    IM_WINDOW_ACTIVE_CHANGED,
    IM_POINTER_LEAVE, /* client-area mouse exit or pen proximity exit (never cancels held drag capture) */
    IM_WINDOW_MINIMIZED_CHANGED, /* top-level window entered or left minimized state (delivered even when already inactive) */
    IM_SESSION_LOCK_CHANGED,     /* Windows session locked or unlocked (WM_WTSSESSION_CHANGE; top-level windows only) */
    IM_WINDOW_MOVED,             /* top-level window completed a move; x and y carry outer frame origin in virtual-screen device pixels */
    IM_NUMBER_FORMAT_CHANGED,    /* Windows regional number formatting settings changed (WM_SETTINGCHANGE "intl") */
    IM_DISPLAYS_CHANGED,         /* Requery monitor bounds and refresh after display changes. */
    IM_SESSION_END_QUERY,        /* Windows is asking applications to prepare for shutdown or sign-out. */
    IM_SESSION_END_CANCELLED,    /* The session will continue. */
    IM_SESSION_ENDED,            /* Windows confirmed shutdown or sign-out. */
    IM_WINDOW_FAILED             /* Drawing or host tracking failed. The window is closing. */
} im_event_kind;

/* One thing the user did, where, or with which key or text scalar.
   Existing positional fields (kind, x, y, key) stay first; new fields are appended. */
typedef struct im_event {
    im_event_kind kind;
    int x, y;            /* client device pixels (outer frame virtual-screen device pixels for IM_WINDOW_MOVED) */
    int key;             /* Windows virtual key, for IM_KEY_DOWN / IM_KEY_UP */
    int dx, dy;          /* signed wheel delta (120 per detent; sub-120 for precision touchpad) for IM_POINTER_WHEEL */
    uint32_t codepoint;  /* Unicode scalar value, for IM_TEXT_INPUT */
    uint32_t pointer_id; /* 0 for mouse, contact id for touch and pen */
    uint32_t mods;       /* IM_MOD_* bitmask */
    int dpi;             /* new DPI (e.g. 96, 144, 192) for IM_DPI_CHANGED */
    float scale;         /* dpi / 96.0f for IM_DPI_CHANGED */
    uint32_t timestamp_ms; /* monotonic event timestamp in ms (non-zero for pointer/touch/pen/wheel) */
    im_pointer_kind pointer_kind; /* IM_POINTER_KIND_MOUSE / TOUCH / PEN */
    uint32_t pointer_valid_mask;  /* IM_POINTER_HAS_* validity bits for pressure, tilt, and pen_flags */
    uint32_t pressure;            /* 0..1024 normalized pressure when IM_POINTER_HAS_PRESSURE is set */
    int32_t tilt_x;               /* -90..90 degrees X tilt when IM_POINTER_HAS_TILT_X is set */
    int32_t tilt_y;               /* -90..90 degrees Y tilt when IM_POINTER_HAS_TILT_Y is set */
    uint32_t pen_flags;           /* IM_PEN_FLAG_* bitmask when IM_POINTER_HAS_PEN_FLAGS is set */
    bool wheel_is_precise;        /* true for high-resolution wheel or precision touchpad sub-detent deltas */
    bool active;                  /* true while this window (or one of its owned pop-ups) is the active window */
    im_mouse_button mouse_button; /* changed button on mouse IM_POINTER_DOWN / IM_POINTER_UP; IM_MOUSE_BUTTON_NONE otherwise */
    uint32_t mouse_buttons;       /* IM_MOUSE_BUTTON_MASK_* bitmask of mouse buttons held after this transition */
    bool is_double_click;         /* true only on system double-click IM_POINTER_DOWN (CS_DBLCLKS / WM_*BUTTONDBLCLK) */
    bool key_repeat;              /* true on IM_KEY_DOWN when the key was already down before the message (Windows lParam bit 30) */
    bool minimized;               /* true when minimized on IM_WINDOW_MINIMIZED_CHANGED; false when restored/unminimized */
    bool session_locked;          /* true when locked on IM_SESSION_LOCK_CHANGED; false when unlocked */
} im_event;

/* System backdrop material requested for a top-level window (Windows 11 DWMWA_SYSTEMBACKDROP_TYPE). */
typedef enum im_backdrop_kind {
    IM_BACKDROP_NONE = 0,
    IM_BACKDROP_MICA,
    IM_BACKDROP_MICA_ALT,
    IM_BACKDROP_ACRYLIC
} im_backdrop_kind;

/* Native window title-bar and frame theme override (DWMWA_USE_IMMERSIVE_DARK_MODE). */
typedef enum im_window_theme_mode {
    IM_WINDOW_THEME_AUTO = 0,
    IM_WINDOW_THEME_LIGHT = 1,
    IM_WINDOW_THEME_DARK = 2
} im_window_theme_mode;

/* Named error codes reported when a window or pop-up operation fails. */
typedef enum im_window_error {
    IM_WINDOW_OK = 0,
    IM_WINDOW_ERR_NULL_WINDOW,
    IM_WINDOW_ERR_INVALID_SIZE,
    IM_WINDOW_ERR_MISSING_PAINT,
    IM_WINDOW_ERR_ALREADY_OPEN,
    IM_WINDOW_ERR_CLASS_REGISTER,
    IM_WINDOW_ERR_OUT_OF_MEMORY,
    IM_WINDOW_ERR_CREATE_FAILED,
    IM_WINDOW_ERR_DRAW_FAILED,
    IM_WINDOW_ERR_NOT_OPEN,
    IM_WINDOW_ERR_OWNER_NOT_OPEN,
    IM_WINDOW_ERR_LOOP_ACTIVE
} im_window_error;

/* Top-level window display state (normal, minimized, or maximized). */
typedef enum im_window_state_kind {
    IM_WINDOW_NORMAL = 0,
    IM_WINDOW_MINIMIZED,
    IM_WINDOW_MAXIMIZED
} im_window_state_kind;

/* Saved or requested top-level window placement in virtual-screen device pixels plus source DPI. */
typedef struct im_window_placement {
    int left;                   /* outer frame left in virtual-screen device pixels */
    int top;                    /* outer frame top in virtual-screen device pixels */
    int width;                  /* outer frame width in device pixels (1..32767) */
    int height;                 /* outer frame height in device pixels (1..32767) */
    int dpi;                    /* DPI at which placement was recorded (0 = use target DPI; otherwise 96..480) */
    im_window_state_kind state; /* IM_WINDOW_NORMAL, IM_WINDOW_MINIMIZED, or IM_WINDOW_MAXIMIZED */
} im_window_placement;

/* Opaque host-owned window state allocated while im_window_run is active and NULL when closed. */
struct im_window_state;

/* Fill in from title to event (and optional on_close at the end); the rest belongs to the kit and starts as zero. */
typedef struct im_window {
    const wchar_t *title;
    int width, height; /* client size at 96 DPI, 1 to 32767 */
    IM_CONTEXT void *user;
    void (*paint)(struct im_window *window, im_canvas *canvas);
    bool (*event)(struct im_window *window, const im_event *event); /* true repaints; may be NULL */
    void (*tick)(struct im_window *window); /* one-shot frame timer callback; may be NULL */
    im_backdrop_kind backdrop; /* requested backdrop material (applied on open or via im_window_set_backdrop) */
    im_backdrop_kind applied_backdrop; /* backdrop currently active on the native window */
    bool backdrop_active; /* true when the host accepted the requested backdrop; false means draw fallback */
    struct im_window_state *state; /* opaque host state while open; NULL before open and after close */
    int cursor_kind; /* requested portable im_cursor value (0 = arrow), retained across open/reopen */
    uint32_t *buffer;
    size_t capacity;
    int last_width, last_height;
    float last_scale;
    im_dirty_rect pending_rects[IM_WINDOW_MAX_DIRTY_RECTS];
    int pending_count;
    bool pending_overflow;
    bool event_damaged;
    bool frame_timer_active;
    bool frame_timer_is_posted;
    uint32_t frame_token;
    bool painted; /* a frame has reached the screen */
    bool failed;
    int min_width, min_height; /* optional minimum client size at 96 DPI (0 = unconstrained) */
    int title_bar_height; /* optional custom title-bar drag strip at 96 DPI (0 = standard OS title bar) */
    im_window_error last_error; /* named error from the most recent operation on this window */
    bool active; /* true while this window (or one of its owned pop-ups) is the active window; false when closed */
    bool (*on_close)(struct im_window *window); /* optional user close-request callback (WM_CLOSE from title bar, system menu, or unhandled Alt+F4; false vetoes close, NULL or true closes; does not intercept WM_QUERYENDSESSION logoff/shutdown) */
    im_window_theme_mode theme_mode; /* native title-bar/frame theme override (0 = AUTO follows system dark/light; high contrast always leaves frame to the system) */
    bool has_initial_placement; /* true when initial_placement was configured via im_window_set_placement before open (appending these fields grew sizeof(im_window) to 440 bytes; callers must rebuild) */
    im_window_placement initial_placement; /* saved outer placement applied and clamped to surviving monitor work areas on open */
} im_window;

/* A monitor snapshot in virtual-screen device pixels. Zero refresh_hz means driver default. */
typedef struct im_monitor {
    int x, y, width, height;
    unsigned refresh_hz;
    bool primary;
} im_monitor;

/* Read the primary monitor at index zero, then the other monitors until false. Leaves out unchanged on failure. */
bool im_window_monitor(unsigned index, im_monitor *out);

/* Read a pointer position in signed virtual-screen device pixels. Both outputs stay unchanged on failure. */
bool im_window_pointer_position(int *x, int *y);

/* Open focused and topmost across a monitor. Paint once before showing. Size comes from the monitor. */
bool im_window_open_fullscreen(im_window *window, unsigned index);

/* Open a passive child of a native parent, sized to its client. Pump the window loop to follow resizes. */
bool im_window_open_child(im_window *window, uintptr_t parent);

/* Open an ordinary settings window owned by the specified native top-level window. */
bool im_window_open_owned(im_window *window, uintptr_t owner);

/* Retain cursor suppression over this open fullscreen window only. Pass false to restore its current cursor. */
bool im_window_hide_cursor(im_window *window, bool hide);

/* Return true while window is open and either window or one of its owned pop-ups is the active window (false when NULL or closed). */
bool im_window_is_active(const im_window *window);

/* Release only this window's active mouse, pen, or touch capture (for example on a page or mode transition).
   Coordinates capture generation, drains stale queued releases, suppresses spurious IM_POINTER_CANCEL callbacks
   for the explicit release, and reconciles hover/leave tracking without stealing another window's or pop-up's capture.
   Returns true when this window owned capture and released it; false when NULL, not open, uncaptured, or on release failure. */
bool im_window_cancel_capture(im_window *window);

/* Return a stable ASCII name for an im_window_error code (never NULL). */
const char *im_window_error_name(im_window_error error);

/* Return the last error recorded on window, or IM_WINDOW_ERR_NULL_WINDOW when window is NULL. */
im_window_error im_window_last_error(const im_window *window);

/* Opens one top-level window on the current thread without blocking. Returns false and sets window->last_error on failure. */
bool im_window_open(im_window *window, bool activate);

/* Closes an open top-level window and dismisses its owned pop-ups; safe to call from paint, event, or tick callbacks. */
bool im_window_close(im_window *window);

/* Runs the shared message loop on the current thread until every open top-level window on this thread closes.
   Returns false when called with no open windows, recursively, on a message-loop error, or on non-zero external quit. */
bool im_window_run_loop(void);

/* Returns the number of currently open top-level windows on the current thread. */
int im_window_open_count(void);

/* Opens the window and runs it until it closes. False when it could not be
   opened or drawn. With one_frame it closes itself after the first frame. */
bool im_window_run(im_window *window, bool one_frame);

/* Invalidates one device-pixel rectangle on an open window without erasing background.
   Returns false before the window opens, after it closes, or if the rectangle is empty. */
bool im_window_invalidate(im_window *window, int left, int top, int right, int bottom);

/* Invalidates a list of device-pixel rectangles on an open window. Returns true if at least one succeeded. */
bool im_window_invalidate_rects(im_window *window, const im_dirty_rect *rects, int count);

/* Arms a one-shot frame wake-up for an open window (delay_ms == 0 posts an immediate wake-up). */
bool im_window_request_frame(im_window *window, uint32_t delay_ms);

/* Cancels any pending one-shot frame wake-up on an open window. Returns false if window is not open. */
bool im_window_cancel_frame(im_window *window);

/* Request or clear a native system backdrop (Mica, Mica Alt, Acrylic, or None) on a window.
   Valid before open (deferred until creation) and while open; returns false on invalid kind or host failure
   without corrupting the previously active backdrop state. */
bool im_window_set_backdrop(im_window *window, im_backdrop_kind backdrop);

/* Set the native title-bar and frame theme override (auto, light, or dark) for a window.
   Valid before open (retained across open and reopen) and while open on the UI thread.
   High contrast always leaves the native frame to the system; unsupported hosts ignore the attribute cleanly.
   Returns false without mutating theme_mode when window is NULL, mode is invalid, called from a non-UI thread
   while open, or called while the window is closing. */
bool im_window_set_theme_mode(im_window *window, im_window_theme_mode mode);

/* Set per-window minimum client size at 96 DPI (0 clears that axis). Valid before open or while open. */
bool im_window_set_min_size(im_window *window, int min_width_dip, int min_height_dip);

/* Resize an open normal top-level window's client area to logical 96-DPI DIP dimensions (1..32767) at its current DPI.
   Returns false and leaves the window unchanged (setting window->last_error) if window is NULL, not open,
   minimized or maximized, dimensions are out of range or below min_width/min_height, or native sizing/redraw fails. */
bool im_window_set_client_size(im_window *window, int width_dip, int height_dip);

/* Request normal, minimized, or maximized state on an open window. Returns false if not open or invalid. */
bool im_window_set_state(im_window *window, im_window_state_kind state);

/* Read the current native display state (normal, minimized, or maximized) of a window. */
im_window_state_kind im_window_get_state(const im_window *window);

/* Read the window's normal outer placement (virtual-screen device pixels and DPI) together with its current state.
   When minimized or maximized, returns the preserved normal rectangle and DPI alongside IM_WINDOW_MINIMIZED / IM_WINDOW_MAXIMIZED.
   Returns false without modifying out if window or out is NULL, window is not open, or called from a non-UI thread. */
bool im_window_get_placement(const im_window *window, im_window_placement *out);

/* Configure initial placement before open (retained across open and reopen; pass NULL before open to clear)
   or apply a clamped placement while open on the UI thread. Scales across DPI changes, clamps all four edges
   inside the surviving monitor work area, and normalizes IM_WINDOW_MINIMIZED restore requests to IM_WINDOW_NORMAL.
   Returns false without mutating prior configuration or live state on invalid arguments, wrong thread, or native failure. */
bool im_window_set_placement(im_window *window, const im_window_placement *placement);

/* The app classifies the client portion of an extended caption. Native buttons and resize borders take priority. */
typedef enum im_caption_hit {
    IM_CAPTION_DRAG, IM_CAPTION_CLIENT, IM_CAPTION_ICON
} im_caption_hit;

/* Read-only hit test on the UI thread. Coordinates are client device pixels. Do not dispatch messages or mutate window. */
typedef im_caption_hit (*im_caption_test)(const im_window *window, int x, int y, unsigned dpi);

/* Device-pixel reservations for the native caption buttons. */
typedef struct im_caption_metrics {
    int left_inset, right_inset;
    unsigned dpi;
} im_caption_metrics;

/* Extend the top-level frame into the client, retaining native caption buttons. Pass zero and NULL to restore it.
   On failure the previous hit test remains installed. Retry even with the previous arguments to repair the frame. */
bool im_window_set_caption(im_window *window, int height_dip, im_caption_test test);

/* Present a normal captioned window across its monitor. Pass false to restore its frame and bounds. */
bool im_window_set_caption_fullscreen(im_window *window, bool enabled);

/* Query the current native insets for an extended caption after layout, activation or a DPI change. */
bool im_window_caption_metrics(const im_window *window, im_caption_metrics *out);

/* Set per-window custom title-bar drag strip height in 96-DPI client DIPs (0 disables and restores default hit testing). */
bool im_window_set_title_bar_height(im_window *window, int height_dip);

/* Set or clear an open window's small and large icon from straight 0xAARRGGBB pixels (1..256 px per side).
   Pass argb_pixels=NULL, width=0, height=0 to clear back to the default window icon. Preserves prior icon on failure. */
bool im_window_set_icon_rgba(im_window *window, const uint32_t *argb_pixels, int width, int height);

/* Opaque generational handle for an owned non-activating pop-up window (0 means invalid or dismissed). */
typedef uint64_t im_popup_handle;

/* Preferred edge of an owned pop-up relative to its anchor rectangle. */
typedef enum im_popup_edge {
    IM_POPUP_EDGE_BELOW = 0,
    IM_POPUP_EDGE_ABOVE,
    IM_POPUP_EDGE_RIGHT,
    IM_POPUP_EDGE_LEFT,
    IM_POPUP_EDGE_AT_POINT
} im_popup_edge;

/* Signed integer rectangle [left, right) x [top, bottom) for pop-up anchors and placed bounds. */
typedef struct im_popup_bounds {
    int left, top, right, bottom;
} im_popup_bounds;

/* Configuration for opening an owned non-activating pop-up window. */
typedef struct im_popup_config {
    im_popup_bounds anchor; /* screen device pixels, or owner client DIPs when anchor_is_client_dip is true */
    int width_dip;          /* requested logical width in 96-DPI DIPs (> 0) */
    int height_dip;         /* requested logical height in 96-DPI DIPs (> 0) */
    im_popup_edge placement;
    bool anchor_is_client_dip;
    IM_CONTEXT void *user;
    void (*paint)(im_popup_handle handle, IM_CONTEXT void *user, im_canvas *canvas); /* may be NULL */
    bool (*event)(im_popup_handle handle, IM_CONTEXT void *user, const im_event *event); /* may be NULL */
    void (*on_dismiss)(im_popup_handle handle, IM_CONTEXT void *user); /* called once when dismissed; may be NULL */
} im_popup_config;

/* Open an owned non-activating pop-up above owner, placed whole inside the destination monitor work area.
   Returns 0 on failure (and sets owner->last_error when owner is non-NULL). */
im_popup_handle im_popup_open(im_window *owner, const im_popup_config *config);

/* Reposition or resize an open pop-up without activating it. Returns false if handle is stale, closed, or invalid. */
bool im_popup_move(im_popup_handle handle, im_popup_bounds anchor, int width_dip, int height_dip,
                   im_popup_edge placement, bool anchor_is_client_dip);

/* Close an open pop-up and fire its on_dismiss callback once. Returns false if handle is stale or already closed. */
bool im_popup_close(im_popup_handle handle);

/* Return true if handle refers to a currently open pop-up (false for 0, closed, or stale handles). */
bool im_popup_is_open(im_popup_handle handle);

/* Read the current screen device-pixel bounds of an open pop-up. Returns false if handle is not open or out_bounds is NULL. */
bool im_popup_get_bounds(im_popup_handle handle, im_popup_bounds *out_bounds);

/* Return the number of currently open pop-ups owned by owner (0 if owner is NULL or closed). */
int im_popup_open_count(const im_window *owner);

#ifdef __cplusplus
}
#endif
