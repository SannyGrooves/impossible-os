/* Impossible UI: compiled WinUI Button and RepeatButton control. Portable.
   Behaviour ported from pinned microsoft-ui-xaml (MIT):
   - controls/dev/CommonStyles/Button_themeresources.xaml
   - controls/dev/CommonStyles/RepeatButton_themeresources.xaml
   - dxaml/xcp/dxaml/lib/ButtonBase_Partial.cpp
   - dxaml/xcp/dxaml/lib/RepeatButton_Partial.cpp */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "../button.h"
#include "engine.h"
#include "font.h"
#include "peer.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Source-qualified inventory identifier for Button (inventory.json). */
#define IM_BUTTON_INVENTORY_ID "controls:Button"

/* Default RepeatButton timings matching WinUI RepeatButton (250 ms delay, 33 ms interval). */
#define IM_BUTTON_DEFAULT_REPEAT_DELAY_MS    250u
#define IM_BUTTON_DEFAULT_REPEAT_INTERVAL_MS 33u

/* WinUI ClickMode governing when a Button raises its click callback. */
typedef enum im_button_click_mode {
    IM_CLICK_RELEASE = 0,
    IM_CLICK_PRESS,
    IM_CLICK_HOVER
} im_button_click_mode;

/* Stateful Button / RepeatButton driven by compiled IM_TEMPLATE_BUTTON* tables. */
typedef struct im_button {
    im_button_style style;
    im_button_click_mode click_mode;
    bool is_repeat;
    bool is_enabled;
    uint32_t repeat_delay_ms;
    uint32_t repeat_interval_ms;

    im_engine_state sm;
    im_node *node;
    const im_font *font;
    const char *label;
    size_t label_len;

    bool pointer_over;
    bool pointer_pressed;
    bool pointer_inside_press;
    bool space_pressed;
    uint32_t active_pointer_id;

    bool repeat_armed;
    bool repeat_paused;
    uint32_t repeat_next_ms;

    void (*on_click)(struct im_button *btn, IM_CONTEXT void *ctx);
    IM_CONTEXT void *on_click_ctx;
    bool *in_callback_destroyed;
    im_peer_tree *peer_tree;
    im_peer_id peer_id;
} im_button;

/* Initialize a Button control on its compiled WinUI template (Default, Accent, or Subtle). */
void im_button_init(im_button *btn, im_button_style style, const im_palette *palette);

/* Tear down a Button control, cancelling active capture, Space press, and repeat timers safely. */
void im_button_destroy(im_button *btn);

/* Attach an im_node and window palette so visual states resolve per-subtree resources and focus state. */
void im_button_attach_node(im_button *btn, im_node *node, const im_palette *window_palette);

/* Set the button's UTF-8 content label and font (caller retains ownership of utf8 and font). */
void im_button_set_label(im_button *btn, const im_font *font, const char *utf8, size_t len);

/* Enable or disable the button, cancelling any active press or repeat when disabled. */
void im_button_set_enabled(im_button *btn, bool enabled, uint32_t now_ms);

/* Configure RepeatButton mode with initial delay_ms and repeat interval_ms (0 uses WinUI defaults). */
void im_button_set_repeat(im_button *btn, bool is_repeat, uint32_t delay_ms, uint32_t interval_ms);

/* Set the button's WinUI ClickMode (Release, Press, or Hover). */
void im_button_set_click_mode(im_button *btn, im_button_click_mode mode);

/* Refresh the button's palette after a window theme or accent change. */
bool im_button_refresh_theme(im_button *btn, const im_palette *window_palette, uint32_t now_ms);

/* Cancel active keyboard/pointer press and repeat when focus moves to another control. */
void im_button_on_focus_lost(im_button *btn, uint32_t now_ms);

/* Clear or set pointer hover state when the pointer moves to another control. */
bool im_button_set_hover(im_button *btn, bool hovered, uint32_t now_ms);

/* Process one portable input event for the button; returns true if the event was consumed. */
bool im_button_handle_event(im_button *btn, const im_input_event *ev, im_rect bounds, im_fixed scale,
                            im_focus_manager *focus, uint32_t now_ms, bool *out_repaint);

/* Advance RepeatButton timer at now_ms; returns true if one or more repeat clicks fired. */
bool im_button_step_repeat(im_button *btn, uint32_t now_ms, bool *out_repaint);

/* Query remaining ms until the next repeat fire or active visual transition wake, if any. */
bool im_button_next_delay_ms(const im_button *btn, uint32_t now_ms, uint32_t *out_delay_ms);

/* Return the button's current logical visual state (Normal, PointerOver, Pressed, Disabled). */
im_button_state im_button_visual_state(const im_button *btn);

/* Draw the button using its compiled template state machine, label text, and keyboard focus visual. */
void im_button_draw(const im_button *btn, im_surface *surface, im_rect bounds,
                    im_allocator alloc, uint32_t now_ms);

/* Create an on-demand automation peer for btn bound to IM_ROLE_BUTTON, IM_BUTTON_INVENTORY_ID, and InvokePattern. */
im_peer_result im_button_create_peer(im_button *btn, im_peer_tree *tree, im_peer_id parent, im_peer_id *out_id);

#ifdef __cplusplus
}
#endif
