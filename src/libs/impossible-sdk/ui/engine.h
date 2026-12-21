/* Impossible UI: standalone host engine interface for portable controls.
   Controls include this header instead of any kit engine header (tree, layout,
   states, resources, focus, input, host, or frame), so the same control object
   files run unchanged on this kit's engine on Windows and on Impossible OS's
   own engine there. Zero OS calls, zero floating point, zero libc. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "draw.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Opaque host-owned element tree node handle. Controls never dereference its layout. */
typedef struct im_node im_node;

/* Opaque host-owned keyboard focus manager handle. */
typedef struct im_focus_manager im_focus_manager;

/* Opaque host-owned system services callback table handle. */
typedef struct im_host im_host;

/* Forward declarations for optional frame/dirty integration pointers. */
struct im_frame_scheduler;
struct im_dirty_list;

/* Opaque aligned byte storage for a host engine's per-control visual state machine.
   Size (7680 bytes) and 8-byte alignment are part of the abi/engine.json contract;
   both the kit engine and replacement engines validate compatibility at compile time
   and via im_engine_state_validate.
   Lifetime contract:
   - Initialization: callers must initialize via im_engine_states_init before any read or transition.
   - Ownership & destruction: im_engine_state owns no heap memory and requires no separate destroy call.
   - Copying / relocation: trivially byte-copyable; callers that relocate a control bound to a node
     must re-bind resource context via im_engine_states_set_resource_context.
   - Typed access: providers read and write the opaque unsigned char buffer through byte copies
     (never strict-aliasing pointer casts across incompatible struct types). */
#define IM_ENGINE_STATE_WORDS 960u
#define IM_ENGINE_STATE_BYTES (IM_ENGINE_STATE_WORDS * sizeof(uint64_t))
#define IM_ENGINE_STATE_ALIGN 8u

/* Opaque per-control visual state storage embedded by value in control structs. */
typedef struct im_engine_state {
#ifdef __cplusplus
    alignas(IM_ENGINE_STATE_ALIGN) unsigned char opaque[IM_ENGINE_STATE_BYTES];
#else
    _Alignas(IM_ENGINE_STATE_ALIGN) unsigned char opaque[IM_ENGINE_STATE_BYTES];
#endif
} im_engine_state;

/* Focus acquisition kind matching WinUI FocusState. */
typedef enum im_focus_state {
    IM_FOCUS_UNFOCUSED = 0,
    IM_FOCUS_POINTER = 1,
    IM_FOCUS_PROGRAMMATIC = 2,
    IM_FOCUS_KEYBOARD = 3
} im_focus_state;

/* Compiled control template identifiers shared between controls and the host engine. */
typedef enum im_engine_template_id {
    IM_ENGINE_TEMPLATE_BUTTON = 0,
    IM_ENGINE_TEMPLATE_BUTTON_ACCENT = 1,
    IM_ENGINE_TEMPLATE_BUTTON_SUBTLE = 2,
    IM_ENGINE_TEMPLATE_TOGGLE_SWITCH = 4,
    IM_ENGINE_TEMPLATE_TEXT_BOX = 6,
    IM_ENGINE_TEMPLATE_LIST_VIEW = 9,
    IM_ENGINE_TEMPLATE_LIST_VIEW_ITEM = 10,
    IM_ENGINE_TEMPLATE_LIST_VIEW_ITEM_EXPANDED = 11,
    IM_ENGINE_TEMPLATE_TOOL_TIP = 12,
    IM_ENGINE_TEMPLATE_TITLE_BAR = 13,
    IM_ENGINE_TEMPLATE_MENU_ITEM = 14,
    IM_ENGINE_TEMPLATE_MENU_TOGGLE = 15,
    IM_ENGINE_TEMPLATE_MENU_SUB_ITEM = 16,
    IM_ENGINE_TEMPLATE_MENU_SPLIT = 18,
    IM_ENGINE_TEMPLATE_MENU_SEPARATOR = 19,
    IM_ENGINE_TEMPLATE_MENU_PRESENTER = 20,
    IM_ENGINE_TEMPLATE_MENU_RADIO = 21,
    IM_ENGINE_TEMPLATE_CONTENT_DIALOG = 23
} im_engine_template_id;

/* Default WinUI/Windows caret blink period in milliseconds when host does not supply caret_blink_ms. */
#define IM_HOST_DEFAULT_CARET_BLINK_MS 530u

/* Result status returned by host service callbacks and engine host wrappers. */
typedef enum im_host_result {
    IM_HOST_OK = 0,
    IM_HOST_UNSUPPORTED,
    IM_HOST_INVALID,
    IM_HOST_FAILED,
    IM_HOST_CANCELLED
} im_host_result;

/* Host callback invoked when a frame must be scheduled (delay_ms == 0 means immediate).
   Returns true if the host accepted the wake-up request, or false on failure. */
typedef bool (*im_frame_request_fn)(IM_CONTEXT void *ctx, uint32_t delay_ms);

/* Host callback invoked when an idle window cancels any previously armed frame timer. */
typedef void (*im_frame_cancel_fn)(IM_CONTEXT void *ctx);

/* Keyboard modifier bitmask for portable input events. */
#define IM_INPUT_MOD_SHIFT  0x01u
#define IM_INPUT_MOD_CTRL   0x02u
#define IM_INPUT_MOD_ALT    0x04u
#define IM_INPUT_MOD_TURKIC 0x08u

/* Portable virtual key constants matching Windows VK_* codes for core navigation keys. */
#define IM_VK_TAB    0x09
#define IM_VK_RETURN 0x0D
#define IM_VK_MENU   0x12
#define IM_VK_ESCAPE 0x1B
#define IM_VK_SPACE  0x20
#define IM_VK_LEFT   0x25
#define IM_VK_UP     0x26
#define IM_VK_RIGHT  0x27
#define IM_VK_DOWN   0x28

/* Portable pointer device kind. */
typedef enum im_pointer_device {
    IM_DEVICE_MOUSE = 0,
    IM_DEVICE_TOUCH = 1,
    IM_DEVICE_PEN   = 2
} im_pointer_device;

/* Field validity bitmask carried on im_input_event.pointer_valid_mask and im_event.pointer_valid_mask. */
#ifndef IM_POINTER_HAS_PRESSURE
#define IM_POINTER_HAS_PRESSURE  0x01u
#define IM_POINTER_HAS_TILT_X    0x02u
#define IM_POINTER_HAS_TILT_Y    0x04u
#define IM_POINTER_HAS_PEN_FLAGS 0x08u
#endif

/* Pen state flags carried on im_input_event.pen_flags and im_event.pen_flags. */
#ifndef IM_PEN_FLAG_BARREL
#define IM_PEN_FLAG_BARREL     0x01u
#define IM_PEN_FLAG_INVERTED   0x02u
#define IM_PEN_FLAG_ERASER     0x04u
#define IM_PEN_FLAG_IN_CONTACT 0x08u
#endif

/* Portable input event kind routed to controls and the host engine. */
typedef enum im_input_event_kind {
    IM_INPUT_POINTER_MOVE = 0,
    IM_INPUT_POINTER_DOWN,
    IM_INPUT_POINTER_UP,
    IM_INPUT_POINTER_CANCEL,
    IM_INPUT_POINTER_WHEEL,
    IM_INPUT_KEY_DOWN,
    IM_INPUT_KEY_UP,
    IM_INPUT_TEXT,
    IM_INPUT_DPI_CHANGED,
    IM_INPUT_APPEARANCE_CHANGED,
    IM_INPUT_FOCUS_LOST,
    IM_INPUT_NUMBER_FORMAT_CHANGED,
    IM_INPUT_SECONDARY_DOWN,
    IM_INPUT_SECONDARY_UP,
    IM_INPUT_POINTER_LEAVE
} im_input_event_kind;

/* Portable input event delivered to controls and the host engine. */
typedef struct im_input_event {
    im_input_event_kind kind;
    im_pointer_device device;
    uint32_t pointer_id;  /* 0 for mouse, Windows pointerId for touch */
    im_fixed dev_x;       /* device pixels in 16.16 fixed point */
    im_fixed dev_y;       /* device pixels in 16.16 fixed point */
    int32_t wheel_dx;     /* signed horizontal wheel delta (120 per detent) */
    int32_t wheel_dy;     /* signed vertical wheel delta (120 per detent) */
    int32_t key;          /* virtual key code for KEY_DOWN / KEY_UP */
    uint32_t codepoint;   /* Unicode scalar for IM_INPUT_TEXT */
    uint32_t mods;        /* IM_INPUT_MOD_* bitmask */
    im_fixed new_scale;   /* new DPI scale in 16.16 for IM_INPUT_DPI_CHANGED */
    uint32_t timestamp_ms; /* monotonic event timestamp in ms for double-click detection (0 = unset) */
    uint32_t pointer_valid_mask; /* IM_POINTER_HAS_* validity bits for pressure, tilt, and pen_flags */
    uint32_t pressure;           /* 0..1024 normalized pressure when IM_POINTER_HAS_PRESSURE is set */
    int32_t tilt_x;              /* -90..90 degrees X tilt when IM_POINTER_HAS_TILT_X is set */
    int32_t tilt_y;              /* -90..90 degrees Y tilt when IM_POINTER_HAS_TILT_Y is set */
    uint32_t pen_flags;          /* IM_PEN_FLAG_* bitmask when IM_POINTER_HAS_PEN_FLAGS is set */
    bool wheel_is_precise;       /* true for high-resolution wheel or precision touchpad sub-detent deltas */
    bool key_repeat;             /* true on IM_INPUT_KEY_DOWN when the key was already down before the message */
} im_input_event;

/* Validate that an opaque state buffer of storage_bytes with storage_align satisfies the active engine. */
bool im_engine_state_validate(size_t storage_bytes, size_t storage_align);

/* Configure a node's tab-stop and system focus-visual flags. No-op when node is NULL. */
void im_engine_node_configure_focusable(im_node *node, bool is_tab_stop, bool use_system_focus_visuals);

/* Set a node's local enabled flag. No-op when node is NULL. */
void im_engine_node_set_enabled(im_node *node, bool enabled);

/* Return true when node is non-NULL and node plus all its ancestors are enabled. */
bool im_engine_node_is_effectively_enabled(const im_node *node);

/* Return true when node currently has keyboard focus and system focus visuals enabled. */
bool im_engine_node_shows_focus_visual(const im_node *node);

/* Return true when node's effective flow direction is right-to-left. */
bool im_engine_node_is_rtl(const im_node *node);

/* Move keyboard/pointer/programmatic focus to node (or clear focus when node is NULL). */
bool im_engine_focus_set(im_focus_manager *focus, im_node *node, im_focus_state state);

/* Draw the WinUI system focus visual for node using its arranged bounds and focus-visual styling. */
bool im_engine_input_draw_focus_visual(im_surface *surface, const im_node *node);

/* Draw the WinUI system focus visual at logical_rect using node's focus-visual styling (e.g. a virtualized ListView row). */
bool im_engine_input_draw_focus_visual_rect(im_surface *surface, const im_node *node, im_rect logical_rect);

/* Draw the shared keyboard focus visual for a virtual button. */
bool im_engine_input_draw_button_focus(im_surface *surface, im_rect logical_rect);

/* Resolve a 4-component numeric/thickness/radius value for node and window_palette into out[4]. */
void im_engine_resources_resolve_value(const im_node *node, const im_palette *window_palette,
                                       enum im_value_id id, im_fixed out[4]);

/* Initialize an opaque per-control visual state machine for template id and palette. */
void im_engine_states_init(im_engine_state *sm, im_engine_template_id id, const im_palette *palette);

/* Bind optional subtree resource context (node and window palette) to a visual state machine. */
void im_engine_states_set_resource_context(im_engine_state *sm, const im_node *node,
                                           const im_palette *window_palette);

/* Enable or disable reduced motion on a visual state machine, snapping active transitions when enabled. */
void im_engine_states_set_reduced_motion(im_engine_state *sm, bool reduced_motion, uint32_t now_ms);

/* Transition a visual state machine to state_name at now_ms; returns true if the state changed. */
bool im_engine_states_go_to(im_engine_state *sm, const char *state_name, uint32_t now_ms);

/* Return true while any visual transition on sm is still animating at now_ms. */
bool im_engine_states_is_animating(const im_engine_state *sm, uint32_t now_ms);

/* Refresh a visual state machine's effective palette after a theme or accent change. */
bool im_engine_states_refresh_theme(im_engine_state *sm, const im_palette *window_palette, uint32_t now_ms);

/* Sample a color property on target from sm at now_ms, returning fallback_argb if absent. */
uint32_t im_engine_states_sample_color(const im_engine_state *sm, const char *target,
                                       const char *property, uint32_t now_ms, uint32_t fallback_argb);

/* Sample a 16.16 fixed-point property on target from sm at now_ms, returning fallback_val if absent. */
im_fixed im_engine_states_sample_fixed(const im_engine_state *sm, const char *target,
                                       const char *property, uint32_t now_ms, im_fixed fallback_val);

/* Set a named 16.16 fixed-point template binding value on sm (e.g. KnobTranslateX). */
bool im_engine_states_set_binding_fixed(im_engine_state *sm, const char *name, im_fixed value);

/* Copy sm's current effective palette into *out_palette; returns false when sm is NULL, uninitialized, or out_palette is NULL. */
bool im_engine_states_palette(const im_engine_state *sm, im_palette *out_palette);

/* Draw a button's background and border from its visual state machine at now_ms. */
void im_engine_states_draw_button(const im_engine_state *sm, im_surface *surface,
                                  im_rect bounds, uint32_t now_ms);

/* Resolve a nested template identifier on a named element's property inside template id.
   Returns true and writes *out_nested_id when found, or false otherwise. */
bool im_engine_template_resolve_nested(im_engine_template_id id, const char *element_name,
                                       const char *prop_name, im_engine_template_id *out_nested_id);

/* Read UTF-8 text from the host clipboard into buf (or query required byte length when buf is NULL). */
im_host_result im_engine_host_clipboard_get_utf8(const im_host *host, char *buf, size_t cap, size_t *out_len);

/* Write UTF-8 text of length len to the host clipboard. */
im_host_result im_engine_host_clipboard_set_utf8(const im_host *host, const char *utf8, size_t len);

/* Query the host's caret blink period in milliseconds (returns IM_HOST_INVALID when host or out_ms is NULL). */
im_host_result im_engine_host_caret_blink_ms(const im_host *host, uint32_t *out_ms);

#ifdef __cplusplus
}
#endif
