/* Impossible UI: compiled WinUI ToggleSwitch control with pointer drag and keyboard rules. Portable.
   Behaviour ported from pinned microsoft-ui-xaml (MIT):
   - controls/dev/CommonStyles/ToggleSwitch_themeresources.xaml
   - dxaml/xcp/dxaml/lib/ToggleSwitch_Partial.cpp */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "engine.h"
#include "font.h"
#include "peer.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Source-qualified inventory identifier for ToggleSwitch (inventory.json). */
#define IM_TOGGLE_INVENTORY_ID "controls:ToggleSwitch"

/* WinUI ToggleSwitch track and knob constants in logical DIPs. */
#define IM_TOGGLE_TRACK_WIDTH_DIP    40
#define IM_TOGGLE_TRACK_HEIGHT_DIP   20
#define IM_TOGGLE_KNOB_TRAVEL_DIP    20
#define IM_TOGGLE_MIDPOINT_DIP       10
#define IM_TOGGLE_DRAG_THRESHOLD_DIP 4

/* Stateful ToggleSwitch driven by compiled IM_TEMPLATE_TOGGLE_SWITCH. */
typedef struct im_toggle {
    bool is_on;
    bool is_enabled;
    bool rtl;

    im_engine_state sm;
    im_node *node;
    const im_font *font;
    const char *header;
    size_t header_len;
    const char *on_content;
    size_t on_content_len;
    const char *off_content;
    size_t off_content_len;

    bool pointer_over;
    bool pointer_pressed;
    bool dragging;
    bool space_pressed;
    uint32_t active_pointer_id;
    im_fixed press_logical_x;
    im_fixed drag_start_offset; /* 0 (Off) or 20*IM_ONE (On) */
    im_fixed drag_offset;       /* clamped [0, 20*IM_ONE] */

    void (*on_toggled)(struct im_toggle *toggle, bool is_on, IM_CONTEXT void *ctx);
    IM_CONTEXT void *on_toggled_ctx;
    bool *in_callback_destroyed;
    im_peer_tree *peer_tree;
    im_peer_id peer_id;
} im_toggle;

/* Initialize a ToggleSwitch control on compiled IM_TEMPLATE_TOGGLE_SWITCH. */
void im_toggle_init(im_toggle *t, const im_palette *palette);

/* Tear down a ToggleSwitch control, cancelling active drag, capture, and Space press safely. */
void im_toggle_destroy(im_toggle *t);

/* Attach an im_node and window palette so visual states resolve per-subtree resources and focus state. */
void im_toggle_attach_node(im_toggle *t, im_node *node, const im_palette *window_palette);

/* Set optional Header, OnContent (default "On"), and OffContent (default "Off") labels. */
void im_toggle_set_labels(im_toggle *t, const im_font *font,
                          const char *header, size_t header_len,
                          const char *on_text, size_t on_len,
                          const char *off_text, size_t off_len);

/* Set the toggle's On/Off state programmatically (does not fire on_toggled). */
void im_toggle_set_on(im_toggle *t, bool is_on, uint32_t now_ms);

/* Enable or disable the toggle switch, cancelling any active drag or press when disabled. */
void im_toggle_set_enabled(im_toggle *t, bool enabled, uint32_t now_ms);

/* Set right-to-left layout direction (mirrors knob travel direction). */
void im_toggle_set_rtl(im_toggle *t, bool rtl);

/* Refresh the toggle's palette after a window theme or accent change. */
bool im_toggle_refresh_theme(im_toggle *t, const im_palette *window_palette, uint32_t now_ms);

/* Cancel active keyboard/pointer press and drag when focus moves to another control. */
void im_toggle_on_focus_lost(im_toggle *t, uint32_t now_ms);

/* Clear or set pointer hover state when the pointer moves to another control. */
bool im_toggle_set_hover(im_toggle *t, bool hovered, uint32_t now_ms);

/* Process one portable input event for the toggle switch; returns true if consumed. */
bool im_toggle_handle_event(im_toggle *t, const im_input_event *ev, im_rect bounds, im_fixed scale,
                            im_focus_manager *focus, uint32_t now_ms, bool *out_repaint);

/* Query remaining ms until the next animation frame wake, if any. */
bool im_toggle_next_delay_ms(const im_toggle *t, uint32_t now_ms, uint32_t *out_delay_ms);

/* Return the current effective knob travel offset in logical 16.16 DIPs [0, 20*IM_ONE]. */
im_fixed im_toggle_knob_offset(const im_toggle *t, uint32_t now_ms);

/* Draw the toggle switch pill, knob, content label, and keyboard focus visual. */
void im_toggle_draw(const im_toggle *t, im_surface *surface, im_rect bounds,
                    im_allocator alloc, uint32_t now_ms);

/* Create an on-demand automation peer for t bound to IM_ROLE_TOGGLESWITCH, IM_TOGGLE_INVENTORY_ID, and TogglePattern. */
im_peer_result im_toggle_create_peer(im_toggle *t, im_peer_tree *tree, im_peer_id parent, im_peer_id *out_id);

#ifdef __cplusplus
}
#endif
