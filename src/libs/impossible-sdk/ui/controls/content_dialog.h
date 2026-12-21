/* ContentDialog shows a modal question and delivers one result per window. */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "peer.h"
#include "engine.h"
#include "font.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Inventory identity, template key and complete pinned state list. */
#define IM_CONTENT_DIALOG_INVENTORY_ID "controls:ContentDialog"
#define IM_CONTENT_DIALOG_TEMPLATE_KEY "DefaultContentDialogStyle"
#define IM_CONTENT_DIALOG_STATES "DialogHidden,DialogShowing,DialogShowingWithoutSmokeLayer,DefaultDialogSizing,FullDialogSizing,AllVisible,NoneVisible,PrimaryVisible,SecondaryVisible,CloseVisible,PrimaryAndSecondaryVisible,PrimaryAndCloseVisible,SecondaryAndCloseVisible,NoDefaultButton,PrimaryAsDefaultButton,SecondaryAsDefaultButton,CloseAsDefaultButton,NoBorder,AccentColorBorder"
#ifndef IM_TOUCH_MIN_DIP
/* Minimum height of each touch target in DIPs. */
#define IM_TOUCH_MIN_DIP 40
#endif
/* Palette index for system contrast colours. */
#define IM_THEME_HIGH_CONTRAST 2

/* One slot per window. Its storage outlives the active show and callbacks. */
typedef struct im_dialog_window {
    struct im_content_dialog *current;
    struct im_popup_manager *manager;
} im_dialog_window;

/* Focus targets, default action, show status and notification contract. */
typedef enum im_dialog_button { IM_DIALOG_PRIMARY, IM_DIALOG_SECONDARY, IM_DIALOG_CLOSE, IM_DIALOG_CONTENT, IM_DIALOG_ROOT } im_dialog_button;
typedef enum im_dialog_default {
    IM_DIALOG_DEFAULT_NONE, IM_DIALOG_DEFAULT_PRIMARY, IM_DIALOG_DEFAULT_SECONDARY, IM_DIALOG_DEFAULT_CLOSE
} im_dialog_default;
typedef enum im_dialog_result { IM_DIALOG_RESULT_NONE, IM_DIALOG_RESULT_PRIMARY, IM_DIALOG_RESULT_SECONDARY } im_dialog_result;
typedef enum im_dialog_status { IM_DIALOG_OK, IM_DIALOG_ALREADY_OPEN, IM_DIALOG_INVALID, IM_DIALOG_FAILED } im_dialog_status;
typedef enum im_dialog_event { IM_DIALOG_OPENED, IM_DIALOG_CLICK, IM_DIALOG_CLOSING, IM_DIALOG_CLOSED } im_dialog_event;
typedef enum im_dialog_response { IM_DIALOG_ALLOW, IM_DIALOG_CANCEL, IM_DIALOG_DEFER } im_dialog_response;

/* A missing or empty label hides this action. The caller owns the command and its parameter. */
typedef struct im_dialog_action {
    const char *label;
    struct im_command *command;
    IM_CONTEXT void *parameter;
    bool disabled;
    uint32_t access_key; /* One Unicode scalar, or zero for no Alt shortcut. */
} im_dialog_action;

/* Text and callback storage must remain valid through the Closed notification. */
typedef struct im_dialog_options {
    const char *title, *content, *accessible_name;
    im_dialog_action buttons[3];
    const struct im_dialog_measure *measure; /* Initial size for a popup-backed window. */
    bool reduced_motion, in_place, accent_border;
    im_dialog_default default_button;
    bool content_focusable, rtl;
    bool external_smoke; /* A separate popup layer already covers the owner. */
    im_dialog_response (*notify)(struct im_content_dialog *, im_dialog_event, im_dialog_result,
                                 uint64_t token, IM_CONTEXT void *ctx);
    IM_CONTEXT void *ctx;
} im_dialog_options;

/* Logical owner size and desired sizes of the measured children, in 16.16 DIPs. */
typedef struct im_dialog_measure {
    im_palette palette;
    im_fixed scale, width, height, desired_width, title_height, content_height, button_height;
    bool full;
    bool density_compact;
    im_fixed title_width; /* Natural width, or zero to use the available line. */
} im_dialog_measure;

/* Arranged rectangles in owner DIPs and the largest content scroll offset. */
typedef struct im_dialog_layout {
    im_rect bounds, title, content, commands, buttons[3];
    im_fixed scale, limit;
    bool full;
} im_dialog_layout;

/* Stable storage from initialization through the last callback, including reentrant destruction. */
typedef struct im_content_dialog {
    im_dialog_window *owner;
    im_dialog_layout layout;
    im_dialog_measure measured;
    unsigned text_scale;
    uint32_t last_frame;
    bool painted, hiding;
    const char *showing_state;
    uint32_t popup, observers[3];
    im_peer_id peer, actions[3];
    im_peer_tree *tree;
    im_fixed offset;
    im_dialog_options options;
    uint64_t generation, token;
    im_dialog_event stage;
    im_dialog_button button, focus, hover, pressed;
    int64_t drag_y;
    uint32_t pointer;
    bool captured, space_pressed;
    im_dialog_result result;
    bool deferred, busy, updating_actions, arranging;
} im_content_dialog;

/* The generated template registry key for the pinned dialog. */
const char *im_template_content_dialog(void);

/* Initialize once before the first show. Reuse the same storage after closing. */
void im_content_dialog_init(im_content_dialog *dialog);

/* Open a modal dialog, leaving an existing dialog on this window unchanged. */
im_dialog_status im_content_dialog_show(im_content_dialog *dialog, im_dialog_window *window,
                                       const im_dialog_options *options);

/* Arrange measured children without changing the current viewport if sizing fails. */
bool im_content_dialog_arrange(im_content_dialog *dialog, const im_dialog_measure *measure);

/* Typography and temporary storage supplied by the host. Text scale is a percentage from 100 to 300. */
typedef struct im_dialog_paint {
    im_allocator alloc;
    const im_font *body, *semibold;
    unsigned text_scale;
    bool keyboard_focus;
} im_dialog_paint;

/* Paint with milliseconds since show. Keep drawing while hiding until Closed releases the owner. */
bool im_content_dialog_draw(im_content_dialog *dialog, im_surface *surface, const im_dialog_paint *paint,
                            uint32_t elapsed);

/* Synchronize a hosted popup with its newly arranged dialog bounds. */
bool im_content_dialog_resize_popup(im_content_dialog *dialog);

/* Route modal input after the content has first refusal. An open dialog consumes owner shortcuts. */
bool im_content_dialog_input(im_content_dialog *dialog, const im_input_event *event, bool content_handled);

/* Query a visible action and its command on the owning UI thread. */
bool im_content_dialog_enabled(im_content_dialog *dialog, im_dialog_button button);

/* Request a button action. Click and Closing may each independently defer or cancel. */
bool im_content_dialog_activate(im_content_dialog *dialog, im_dialog_button button);

/* Dismiss without invoking an action. Closing can still cancel or defer. */
bool im_content_dialog_hide(im_content_dialog *dialog);

/* Resolve exactly one deferred stage on the owning UI thread using its notification token. */
bool im_content_dialog_complete(im_content_dialog *dialog, uint64_t token, bool allow);

/* Abort pending work and deliver None once when the host goes away. */
void im_content_dialog_destroy(im_content_dialog *dialog);

#ifdef __cplusplus
}
#endif
