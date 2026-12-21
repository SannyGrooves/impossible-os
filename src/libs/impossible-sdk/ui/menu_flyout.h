/* MenuFlyout bridge for command subscriptions, window-owned popups and focus. */
#pragma once
#include "controls/menu.h"
#include "command.h"
#include "access_key.h"
#include "accelerator.h"
#include "popup.h"
#include "gesture.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Bind an item in the immutable source tree to a command with an application parameter. */
typedef struct im_menu_binding {
    const im_menu_item *item;
    im_command *command;
    IM_CONTEXT void *parameter;
} im_menu_binding;

/* Stable storage for one level. Work area, anchor and popup bounds are in logical DIPs. */
typedef struct im_menu_level {
    im_menu menu;
    im_accelerator_table accelerators;
    im_access_key_manager access;
    size_t selected;
    struct im_menu_flyout *owner;
    im_popup_id popup;
    im_rect bounds;
    const im_menu_item *source;
    im_menu_item *items;
    im_menu_row *rows;
    size_t count;
    size_t depth;
    bool painted, departing;
    im_input_event next_hover;
    uint32_t close_due, access_echo;
} im_menu_level;

/* Keep the instance and source tree alive through the last callback. Initialize to zero.
   Bindings are borrowed. Destruction while subscribed clears the command in the binding.
   Unbind a closed menu before freeing a command it references.
   Each invocation of an unbound action goes to the application's fallback handler. */
typedef struct im_menu_flyout {
    /* Keep callbacks at stable addresses while staging a replacement sibling. */
    im_menu_level storage[IM_POPUP_MAX_OPEN+1];
    im_menu_level *levels[IM_POPUP_MAX_OPEN], *spare;
    im_popup_manager *manager;
    im_menu_options options;
    im_rect work;
    const im_menu_item *source;
    size_t count;
    im_menu_binding *bindings;
    size_t binding_count;
    im_menu_handler fallback;
    IM_CONTEXT void *ctx;
    struct im_menu_link *links;
    uint64_t generation;
    uint32_t now_ms;
    size_t depth;
    bool preparing;
} im_menu_flyout;

/* Origin of a context request, before placement adjusts its logical anchor. */
typedef enum im_menu_trigger {
    IM_MENU_RIGHT_CLICK, IM_MENU_HOLD, IM_MENU_KEY, IM_MENU_SHIFT_F10
} im_menu_trigger;

/* Per-owner context gesture state. Bind gestures to the host frame requester for stationary holds. */
typedef struct im_menu_context {
    im_menu_flyout *flyout;
    im_gesture_recognizer gestures;
    im_rect keyboard_anchor;
    /* Return true to consume this request without opening the associated flyout. */
    bool (*on_requested)(im_menu_trigger origin, im_rect anchor, IM_CONTEXT void *ctx);
    IM_CONTEXT void *ctx;
    bool secondary, requesting;
    uint64_t requests;
} im_menu_context;

/* Associate a menu and keyboard anchor in logical DIPs with an owner. */
void im_menu_context_init(im_menu_context *context, im_menu_flyout *flyout, im_rect anchor);

/* Send translated owner input before primary routing. Returns true when consumed. */
bool im_menu_context_input(im_menu_context *context, const im_input_event *event, im_fixed scale);

/* Advance the gesture recognizer when the window receives a scheduled frame. */
bool im_menu_context_frame(im_menu_context *context, uint32_t now_ms);

/* Open an attached menu. The anchor and work area share the popup manager's coordinate system. */
bool im_menu_flyout_open(im_menu_flyout *flyout, im_rect anchor, uint32_t now_ms);

/* Dismiss all descendants, restore owner focus and unsubscribe command observers. */
void im_menu_flyout_close(im_menu_flyout *flyout);

/* Dispatch device input relative to the popup owner, including outside presses. */
bool im_menu_flyout_input(im_menu_flyout *flyout, const im_input_event *event, im_fixed scale);

/* Advance a timer only for the popup instance that scheduled it. */
bool im_menu_flyout_tick(im_menu_flyout *flyout, im_popup_id popup, uint32_t now_ms);

#ifdef __cplusplus
}
#endif
