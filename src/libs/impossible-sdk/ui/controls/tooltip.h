/* Impossible UI: compiled WinUI ToolTip control and ToolTipService timing/placement. Portable.
   Behaviour ported from pinned microsoft-ui-xaml (MIT):
   - controls/dev/CommonStyles/ToolTip_themeresources.xaml
   - dxaml/xcp/dxaml/lib/ToolTip_Partial.cpp
   - dxaml/xcp/dxaml/lib/ToolTipService_Partial.cpp */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "draw.h"
#include "engine.h"
#include "font.h"
#include "peer.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Source-qualified inventory identifier for ToolTip (inventory.json). */
#define IM_TOOLTIP_INVENTORY_ID "controls:ToolTip"
#define IM_TOOLTIP_TEMPLATE_KEY "DefaultToolTipStyle"
#define IM_TOOLTIP_STATES "Closed,Opened"
/* Compatibility with consumers of the original ToolTip-only contract. */
#define IM_CONTROL_TEMPLATE_KEY IM_TOOLTIP_TEMPLATE_KEY
#define IM_CONTROL_STATES IM_TOOLTIP_STATES
#define IM_THEME_HIGH_CONTRAST 2
#define IM_DENSITY_STANDARD 0
#define IM_DENSITY_COMPACT 1

/* Minimum touch target dimension in DIPs (control contract point 5). */
#ifndef IM_TOUCH_MIN_DIP
#define IM_TOUCH_MIN_DIP 40
#endif

/* WinUI ToolTipService default timings in milliseconds. */
#define IM_TOOLTIP_DEFAULT_INITIAL_DELAY_MS    1000u
#define IM_TOOLTIP_DEFAULT_RESHOW_WINDOW_MS     400u
#define IM_TOOLTIP_DEFAULT_AUTO_CLOSE_MS       5000u
#define IM_TOOLTIP_DEFAULT_MAX_WIDTH_DIP        320
#define IM_TOOLTIP_DEFAULT_POINTER_OFFSET_DIP    20
#define IM_TOOLTIP_DEFAULT_ELEMENT_OFFSET_DIP     4

/* Preferred ToolTip placement mode (WinUI PlacementMode subset for ToolTip). */
typedef enum im_tooltip_placement {
    IM_TOOLTIP_PLACE_TOP = 0,
    IM_TOOLTIP_PLACE_BOTTOM,
    IM_TOOLTIP_PLACE_LEFT,
    IM_TOOLTIP_PLACE_RIGHT,
    IM_TOOLTIP_PLACE_MOUSE
} im_tooltip_placement;

/* Shared ToolTipService state tracking consecutive tooltip shows for instant reshow. */
typedef struct im_tooltip_service {
    uint32_t initial_delay_ms;
    uint32_t reshow_window_ms;
    uint32_t auto_close_ms;
    bool has_recent_show;
    uint32_t last_close_ms;
} im_tooltip_service;

/* Stateful compiled-template ToolTip control. */
typedef struct im_tooltip {
    im_engine_state sm;
    const im_font *font;
    const char *text;
    size_t text_len;
    im_tooltip_placement placement;
    im_rect owner_rect;
    im_rect work_area;
    im_rect placed_rect;
    im_fixed pointer_x;
    im_fixed pointer_y;
    im_fixed max_width_dip;
    im_fixed text_scale;
    int density;
    bool is_enabled;
    bool is_open;
    bool is_pending;
    bool opened_by_keyboard;
    bool pointer_over_owner;
    bool pointer_over_tip;
    bool flow_rtl;
    bool reduced_motion;
    bool is_auto_trimmed;
    bool has_explicit_text;
    bool owns_owner_help_text;
    uint32_t pending_since_ms;
    uint32_t opened_ms;
    im_allocator alloc;
    im_tooltip_service *service;
    im_peer_tree *peer_tree;
    im_peer_id peer_id;
    im_peer_id owner_peer_id;
    char *prev_owner_help_heap;
    size_t prev_owner_help_cap;
    char prev_owner_help[256];
    size_t prev_owner_help_len;
} im_tooltip;

/* Return the compiled WinUI template key in im_templates[] ("DefaultToolTipStyle"). */
const char *im_template_tooltip(void);

/* Initialize a ToolTipService with WinUI default timings (1000 ms delay, 400 ms reshow, 5000 ms auto-close). */
void im_tooltip_service_init(im_tooltip_service *svc);

/* Initialize a ToolTip control with palette and optional shared service (may be NULL). */
void im_tooltip_init(im_tooltip *ctl, const im_palette *palette, im_tooltip_service *svc);

/* Destroy a ToolTip control and detach any bound automation peer cleanly. */
void im_tooltip_destroy(im_tooltip *tt);

/* Set ToolTip text content and font; syncs peer content and owner peer HelpText when attached. */
void im_tooltip_set_text(im_tooltip *tt, const im_font *font, const char *utf8, size_t len);

/* Automatically configure a ToolTip for a trimmed text block: shows full text when trimmed, none when whole. */
bool im_tooltip_configure_for_trimmed_text(im_tooltip *tt, const im_font *font,
                                           const char *full_utf8, size_t full_len,
                                           im_fixed full_width_dip, im_fixed available_width_dip,
                                           bool is_trimmed);

/* Set RTL mirroring preference on a ToolTip control. */
void im_tooltip_set_rtl(im_tooltip *tt, bool rtl);

/* Set standard or compact density on a ToolTip control. */
void im_tooltip_set_density(im_tooltip *tt, int density);

/* Set reduced-animation preference on a ToolTip control. */
void im_tooltip_set_reduced_motion(im_tooltip *tt, bool reduced);

/* Compute WinUI ToolTip placement relative to pointer (MOUSE) or owner_rect (TOP/BOTTOM/LEFT/RIGHT)
   wholly inside work_area (all in 16.16 DIPs), with flipping, sliding, and RTL mirroring. */
bool im_tooltip_place(im_rect owner_rect, im_fixed pointer_x, im_fixed pointer_y,
                      im_fixed tip_w, im_fixed tip_h,
                      im_tooltip_placement preferred, bool flow_rtl,
                      im_rect work_area, im_rect *out_rect);

/* Set optional allocator used by im_tooltip_paint for glyph rasterisation via im_font_draw_glyph. */
void im_tooltip_set_allocator(im_tooltip *tt, im_allocator alloc);

/* Set independent text-size scale factor in 16.16 fixed point (default IM_ONE). */
void im_tooltip_set_text_scale(im_tooltip *tt, im_fixed scale);

/* Measure full_utf8 with font (or fallback advance when font is NULL) and automatically configure or clear
   the trimmed-text tooltip without overwriting explicit caller-set tooltip text. */
bool im_tooltip_sync_from_text_layout(im_tooltip *tt, const im_font *font,
                                      const char *full_utf8, size_t full_len,
                                      im_fixed available_width_dip);

/* Pointer move over/near owner and tooltip (keeps tooltip open while pointer is over owner or tooltip). */
bool im_tooltip_on_pointer_move(im_tooltip *tt, im_fixed x, im_fixed y, uint32_t now_ms);

/* Pointer press/capture on owner; cancels pending or open tooltip immediately. */
bool im_tooltip_on_pointer_press(im_tooltip *tt, uint32_t now_ms);

/* Pointer leave from window/control; closes pending or open pointer tooltip unless pointer entered tooltip. */
bool im_tooltip_on_pointer_leave(im_tooltip *tt, uint32_t now_ms);

/* Touch press-and-hold within the 40x40 DIP minimum touch target around owner_rect opens the tooltip. */
bool im_tooltip_on_touch_hold(im_tooltip *tt, im_fixed x, im_fixed y, uint32_t now_ms);

/* Pen hover over owner/tooltip routes identically to pointer hover. */
bool im_tooltip_on_pen_hover(im_tooltip *tt, im_fixed x, im_fixed y, uint32_t now_ms);

/* Pen proximity leave cancels pending or open pen tooltip. */
bool im_tooltip_on_pen_leave(im_tooltip *tt, uint32_t now_ms);

/* Return 16.16 open-animation progress in [0, IM_ONE] at now_ms (IM_ONE immediately when reduced_motion is true). */
im_fixed im_tooltip_open_progress(const im_tooltip *tt, uint32_t now_ms);

/* Keyboard focus on owner: opens tooltip on focus gain, closes on focus loss. */
bool im_tooltip_on_owner_focus(im_tooltip *tt, bool focused, uint32_t now_ms);

/* Keyboard key-down: Escape (0x1B) or Ctrl (0x11/0xA2/0xA3) closes an open or pending tooltip. */
bool im_tooltip_on_key_down(im_tooltip *tt, int32_t vk, uint32_t now_ms);

/* Advance pending open delay and auto-close timer at now_ms. Returns true when open state changed. */
bool im_tooltip_step_timers(im_tooltip *tt, uint32_t now_ms);

/* Measure ToolTip box size in 16.16 DIPs using WinUI ToolTipBorderPadding (9,6,9,8) and ToolTipMaxWidth (320). */
void im_tooltip_measure(const im_tooltip *tt, im_fixed *out_w, im_fixed *out_h);

/* Paint an open ToolTip onto surface using compiled theme resources (Light, Dark, HighContrast). */
void im_tooltip_paint(const im_tooltip *tt, im_surface *surface, uint32_t now_ms);

/* Create or return the ToolTip automation peer (IM_ROLE_TOOLTIP, IM_TOOLTIP_INVENTORY_ID) and sync owner HelpText. */
im_peer_result im_tooltip_create_peer(im_tooltip *tt, im_peer_tree *tree, im_peer_id parent,
                                      im_peer_id owner_peer, im_peer_id *out_id);

/* Activate the tooltip (contract helper; opens via owner focus and returns 1 on open). */
int im_tooltip_activate(im_tooltip *ctl);

#ifdef __cplusplus
}
#endif
