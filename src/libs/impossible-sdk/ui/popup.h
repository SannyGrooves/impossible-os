/* Impossible UI: portable integer multi-monitor pop-up placement, flyout stack and light dismissal. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "draw.h"
#include "peer.h"
#include "shadow.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Forward declaration of host callback table (defined in ui/host.h). */
struct im_host;

/* An integer device-pixel rectangle [left, right) x [top, bottom), signed for multi-monitor coordinates. */
typedef struct im_popup_rect {
    int32_t left, top, right, bottom;
} im_popup_rect;

/* One monitor's usable work area in screen device pixels and its DPI (96 = 100%, 144 = 150%, 192 = 200%). */
typedef struct im_popup_monitor {
    im_popup_rect work_area;
    int32_t dpi;
} im_popup_monitor;

/* Preferred placement of a pop-up relative to its anchor rectangle. */
typedef enum im_popup_placement {
    IM_POPUP_BELOW = 0,
    IM_POPUP_ABOVE,
    IM_POPUP_RIGHT,
    IM_POPUP_LEFT,
    IM_POPUP_AT_POINT
} im_popup_placement;

/* Scale a positive 96-DPI logical dimension to integer device pixels using round-to-nearest (minimum 1 px). */
int32_t im_popup_scale_dip(int32_t dip, int32_t dpi);

/* Choose the destination monitor index for anchor: largest positive overlap area (tie-broken by center containment),
   else monitor containing anchor center, else nearest work area. */
int32_t im_popup_select_monitor(im_popup_rect anchor, const im_popup_monitor *monitors, int32_t monitor_count);

/* Place a pop-up of size (width_dip, height_dip) relative to screen-pixel anchor across monitors with mixed DPI.
   Flips to the opposite side when overflowing, clamps oversized dimensions to the destination monitor work area,
   and guarantees the returned rectangle lies wholly inside the destination monitor work area. */
bool im_popup_place(im_popup_rect anchor, int32_t width_dip, int32_t height_dip,
                    im_popup_placement preferred,
                    const im_popup_monitor *monitors, int32_t monitor_count,
                    im_popup_rect *out_rect, int32_t *out_dpi);

/* Maximum simultaneously open nested pop-ups in one manager. */
#define IM_POPUP_MAX_OPEN 16u

/* WinUI flyout opening motion duration in milliseconds (167 ms fast-out slow-in). */
#define IM_POPUP_OPEN_DURATION_MS 167u

/* Opaque non-zero pop-up instance handle (0 = none). */
typedef uint32_t im_popup_id;
#define IM_POPUP_NONE ((im_popup_id)0u)

/* Whether a pop-up renders inside the owner window or in its own unclipped top-level window. */
typedef enum im_popup_host_mode {
    IM_POPUP_HOST_OVER_PAGE = 0,
    IM_POPUP_HOST_OWN_WINDOW = 1
} im_popup_host_mode;

/* How outside pointer presses behave when dismissing a light-dismiss pop-up. */
typedef enum im_light_dismiss_mode {
    IM_LIGHT_DISMISS_NONE = 0,
    IM_LIGHT_DISMISS_SWALLOW = 1,
    IM_LIGHT_DISMISS_PASS_THROUGH = 2
} im_light_dismiss_mode;

/* Reason a pop-up closed. */
typedef enum im_popup_close_reason {
    IM_POPUP_CLOSE_PROGRAMMATIC = 0,
    IM_POPUP_CLOSE_OUTSIDE_PRESS,
    IM_POPUP_CLOSE_ESCAPE,
    IM_POPUP_CLOSE_FOCUS_LOSS,
    IM_POPUP_CLOSE_SCROLL,
    IM_POPUP_CLOSE_PARENT_CLOSED,
    IM_POPUP_CLOSE_AUTOMATION
} im_popup_close_reason;

/* Paint callback for pop-up interior content (receives animated popup bounds in device pixels). */
typedef void (*im_popup_paint_fn)(im_surface *surface, im_rect bounds, im_fixed open_progress, IM_CONTEXT void *ctx);

/* Notification callback invoked when a pop-up closes. */
typedef void (*im_popup_closed_fn)(im_popup_id id, im_popup_close_reason reason, IM_CONTEXT void *ctx);

/* Descriptor for opening a pop-up or flyout. */
typedef struct im_popup_desc {
    im_popup_id parent_popup;
    im_popup_host_mode host_mode;
    im_light_dismiss_mode light_dismiss;
    bool dismiss_on_escape;
    bool dismiss_on_focus_loss;
    bool dismiss_on_scroll;
    bool modal;
    bool trap_focus;
    bool move_focus_in;
    bool draw_overlay;
    bool use_acrylic;
    im_rect bounds;                 /* placed pop-up bounds in 16.16 DIPs */
    im_fixed elevation_z;           /* WinUI ThemeShadow elevation (default 32 DIPs when 0) */
    im_fixed corner_radius;         /* corner radius in 16.16 DIPs (default 8 DIPs when 0) */
    im_peer_id initial_focus_peer;  /* optional peer to receive focus when move_focus_in is true */
    const char *title_utf8;         /* optional accessible name for the Window automation peer */
    im_popup_paint_fn paint_content;
    im_popup_closed_fn on_closed;
    IM_CONTEXT void *user_ctx;
    bool reduced_motion;             /* This popup can also opt out independently of the owner. */
    im_peer_id return_focus_peer;   /* Optional owner when replacing a focus-taking sibling. */
    im_peer_id fallback_focus_peer;
    bool (*request_close)(IM_CONTEXT void *ctx); /* True only when the requested close completed. */
} im_popup_desc;

/* One live pop-up slot inside an im_popup_manager. */
typedef struct im_popup_entry {
    bool open;
    im_popup_id id;
    im_popup_desc desc;
    uint32_t opened_ms;
    im_peer_id prev_focus_peer;
    im_peer_id peer_id;
    uint64_t host_popup_handle;
    im_fixed host_scale;
} im_popup_entry;

/* Portable pop-up stack, light-dismiss controller, shared shadow cache, and Window peer bridge. */
typedef struct im_popup_manager {
    im_popup_entry stack[IM_POPUP_MAX_OPEN];
    uint32_t count;
    uint32_t next_id;
    im_shadow_cache shadow_cache;
    bool shadow_cache_ready;
    im_peer_tree *peer_tree;
    im_peer_id peer_parent;
    const struct im_host *host;
    bool reduced_motion;
    bool owner_clipped_override;
    bool destroying;
} im_popup_manager;

/* Initialize a pop-up manager with caller-supplied allocator (for its single shared im_shadow_cache)
   and optional automation peer tree (may be NULL). */
void im_popup_manager_init(im_popup_manager *mgr, im_allocator alloc, size_t shadow_cache_bytes,
                           im_peer_tree *peer_tree, im_peer_id peer_parent);

/* Close all open pop-ups and destroy the shared shadow cache. */
void im_popup_manager_destroy(im_popup_manager *mgr);

/* Bind an optional host vtable so IM_POPUP_HOST_OWN_WINDOW opens, moves, and closes native pop-up windows. */
void im_popup_mgr_set_host(im_popup_manager *mgr, const struct im_host *host);

/* Synchronize manager state when the native host closes a pop-up externally (e.g. OS focus loss). */
bool im_popup_mgr_on_host_closed(im_popup_manager *mgr, uint64_t host_popup_handle, im_popup_close_reason reason);

/* Open a new pop-up (optionally nested under desc->parent_popup). Returns false if full or invalid. */
bool im_popup_mgr_open(im_popup_manager *mgr, const im_popup_desc *desc, uint32_t now_ms, im_popup_id *out_id);

/* Close a pop-up and any nested descendants above it, returning focus as appropriate. */
bool im_popup_mgr_close(im_popup_manager *mgr, im_popup_id id, im_popup_close_reason reason);

/* Return true when id is currently open in mgr. */
bool im_popup_mgr_is_open(const im_popup_manager *mgr, im_popup_id id);

/* Resize an over-page popup and its automation peer after a content change. */
bool im_popup_mgr_set_overlay_bounds(im_popup_manager *mgr, im_popup_id id, im_rect bounds);

/* Return the effective clipped or unclipped visual bounds for an open pop-up given owner_bounds.
   IM_POPUP_HOST_OWN_WINDOW returns the full unclipped bounds even when larger than owner_bounds. */
bool im_popup_effective_bounds(const im_popup_manager *mgr, im_popup_id id, im_rect owner_bounds, im_rect *out_bounds);

/* Return opening motion progress in [0, IM_ONE] at now_ms (IM_ONE immediately when reduced_motion is true). */
im_fixed im_popup_open_progress(const im_popup_manager *mgr, im_popup_id id, uint32_t now_ms);

/* Route an outside/inside pointer press in 16.16 DIPs. Returns true if any pop-up was dismissed;
   sets *out_swallow_press to true when the dismissing pop-up swallows the press. */
bool im_popup_handle_pointer_down(im_popup_manager *mgr, im_fixed x, im_fixed y, bool *out_swallow_press);

/* Route a key-down virtual key (VK_ESCAPE = 0x1B closes one top-most light-dismiss pop-up;
   VK_TAB = 0x09 is trapped when the top-most pop-up sets trap_focus). Returns true if consumed. */
bool im_popup_handle_key_down(im_popup_manager *mgr, int32_t vk);

/* Dismiss open pop-ups that opt into dismiss_on_focus_loss. Returns count closed. */
uint32_t im_popup_handle_focus_loss(im_popup_manager *mgr);

/* Dismiss open pop-ups that opt into dismiss_on_scroll. Returns count closed. */
uint32_t im_popup_handle_scroll(im_popup_manager *mgr);

/* Paint all open pop-ups (optional LightDismissOverlay, shared im_shadow_cache elevation shadow,
   Acrylic/surface background, WinUI border, opening motion, and interior content) onto surface. */
bool im_popup_manager_paint(im_popup_manager *mgr, im_surface *surface, im_rect owner_bounds, uint32_t now_ms);

#ifdef __cplusplus
}
#endif
