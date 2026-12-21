/* Impossible UI: portable touch/pen gesture recognizer and scroll inertia with bounce. Portable. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "draw.h"
#include "input.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Maximum simultaneous contacts tracked by im_gesture_recognizer. */
#define IM_GESTURE_MAX_CONTACTS 16

/* Recognised touch/pen gesture event kind. */
typedef enum im_gesture_kind {
    IM_GESTURE_NONE = 0,
    IM_GESTURE_TAP,
    IM_GESTURE_DOUBLE_TAP,
    IM_GESTURE_HOLD_START,
    IM_GESTURE_HOLD_END,
    IM_GESTURE_HOLD_CANCEL,
    IM_GESTURE_DRAG_START,
    IM_GESTURE_DRAG_DELTA,
    IM_GESTURE_DRAG_END,
    IM_GESTURE_PINCH_START,
    IM_GESTURE_PINCH_DELTA,
    IM_GESTURE_PINCH_END,
    IM_GESTURE_CANCEL
} im_gesture_kind;

/* One gesture event emitted by im_gesture_recognizer. All coordinates and deltas are 16.16 DIPs. */
typedef struct im_gesture_event {
    im_gesture_kind kind;
    uint32_t pointer_id;    /* primary contact id */
    uint32_t secondary_id;  /* second contact id for IM_GESTURE_PINCH_* */
    im_fixed x;             /* focal or contact X in 16.16 DIPs */
    im_fixed y;             /* focal or contact Y in 16.16 DIPs */
    im_fixed dx;            /* incremental X translation in 16.16 DIPs */
    im_fixed dy;            /* incremental Y translation in 16.16 DIPs */
    im_fixed total_dx;      /* cumulative X translation in 16.16 DIPs */
    im_fixed total_dy;      /* cumulative Y translation in 16.16 DIPs */
    im_fixed scale;         /* cumulative pinch scale in 16.16 (IM_ONE = 1.0) */
    im_fixed delta_scale;   /* incremental pinch scale ratio in 16.16 (IM_ONE = 1.0) */
    im_fixed velocity_x;    /* estimated X velocity in 16.16 DIPs/sec at drag end */
    im_fixed velocity_y;    /* estimated Y velocity in 16.16 DIPs/sec at drag end */
    uint32_t timestamp_ms;  /* event timestamp in ms */
} im_gesture_event;

/* Optional callback invoked for each recognised gesture event. */
typedef void (*im_gesture_fn)(const im_gesture_event *ev, IM_CONTEXT void *ctx);

/* Optional host frame-request callback (e.g. im_window_request_frame) invoked by the recognizer
   to schedule stationary hold deadlines and scroll-inertia animation frames. */
typedef bool (*im_gesture_request_frame_fn)(IM_CONTEXT void *ctx, uint32_t delay_ms);

/* Portable fixed-point scroll inertia and over-scroll bounce state (no floating point). */
typedef struct im_scroll_inertia {
    bool active;
    im_fixed pos;              /* current scroll offset in 16.16 DIPs */
    im_fixed velocity;         /* current velocity in 16.16 DIPs/sec */
    im_fixed min_offset;       /* minimum clamped bound in 16.16 DIPs */
    im_fixed max_offset;       /* maximum clamped bound in 16.16 DIPs */
    uint32_t start_ms;         /* start timestamp in ms */
    uint32_t last_ms;          /* most recently simulated timestamp in ms */
    bool bounced;              /* true if trajectory entered over-scroll beyond [min_offset, max_offset] */
} im_scroll_inertia;

/* Per-contact tracking state inside im_gesture_recognizer. */
typedef struct im_gesture_contact {
    bool active;
    bool consumed;          /* true once contact entered hold, drag, or pinch (suppresses click) */
    bool holding;           /* true while IM_GESTURE_HOLD_START is active */
    bool dragging;          /* true while IM_GESTURE_DRAG_* is active */
    im_pointer_device device;
    uint32_t pointer_id;
    im_fixed start_x;
    im_fixed start_y;
    im_fixed last_x;
    im_fixed last_y;
    im_fixed vel_x;         /* smoothed velocity in 16.16 DIPs/sec */
    im_fixed vel_y;
    uint32_t down_ms;
    uint32_t last_ms;
} im_gesture_contact;

/* Portable gesture recognizer supporting tap, double tap, hold, drag, pinch, and clean cancel. */
typedef struct im_gesture_recognizer {
    im_gesture_contact contacts[IM_GESTURE_MAX_CONTACTS];
    uint32_t active_count;
    /* Pinch state when two contacts are paired. */
    bool pinch_active;
    uint32_t pinch_id_a;
    uint32_t pinch_id_b;
    im_fixed pinch_init_dist;
    im_fixed pinch_last_dist;
    im_fixed pinch_start_cx;
    im_fixed pinch_start_cy;
    im_fixed pinch_last_cx;
    im_fixed pinch_last_cy;
    im_fixed pinch_scale;
    /* Last completed tap for double-tap detection. */
    bool has_last_tap;
    im_fixed last_tap_x;
    im_fixed last_tap_y;
    uint32_t last_tap_ms;
    /* Configurable WinUI thresholds. */
    im_fixed tap_max_distance; /* default 8 DIPs */
    im_fixed drag_threshold;   /* default 8 DIPs */
    uint32_t hold_ms;          /* default 500 ms (matches WinUI 3 HoldingState.Started) */
    uint32_t double_tap_ms;    /* default 500 ms */
    /* Optional listener, frame requester, bound inertia, and attached router for hold/cancel arbitration. */
    im_gesture_fn callback;
    IM_CONTEXT void *callback_ctx;
    im_gesture_request_frame_fn request_frame;
    IM_CONTEXT void *request_frame_ctx;
    im_scroll_inertia *inertia_x;
    im_scroll_inertia *inertia_y;
    im_input_router *attached_router;
    void (*suppress_contact_fn)(im_input_router *router, uint32_t pointer_id);
} im_gesture_recognizer;

/* Initialize a gesture recognizer with WinUI defaults and double_tap_ms (0 uses 500 ms). */
void im_gesture_init(im_gesture_recognizer *rec, uint32_t double_tap_ms);

/* Install an optional gesture callback on rec. */
void im_gesture_set_callback(im_gesture_recognizer *rec, im_gesture_fn cb, IM_CONTEXT void *ctx);

/* Install an optional host frame requester (e.g. im_window_request_frame adapter) so stationary
   hold deadlines and bound scroll-inertia animations schedule host frames automatically. */
void im_gesture_set_frame_requester(im_gesture_recognizer *rec, im_gesture_request_frame_fn fn, IM_CONTEXT void *ctx);

/* Bind optional horizontal and/or vertical scroll inertia states to rec so fresh pointer down or
   cancel interrupts active inertia automatically and im_gesture_on_frame advances them. */
void im_gesture_bind_inertia(im_gesture_recognizer *rec, im_scroll_inertia *inertia_x, im_scroll_inertia *inertia_y);

/* Update the double-tap interval in milliseconds (e.g. from im_appearance.double_click_ms). */
void im_gesture_set_double_tap_ms(im_gesture_recognizer *rec, uint32_t double_tap_ms);

/* Feed one portable pointer event at dpi_scale (16.16) into rec.
   Returns true when the contact has been consumed by a hold, drag, or pinch gesture
   (so im_input_router suppresses ordinary click activation). */
bool im_gesture_process(im_gesture_recognizer *rec, const im_input_event *ev,
                        im_fixed dpi_scale, im_gesture_event *out_last);

/* Advance stationary hold timers to now_ms (call from host frame tick).
   Returns true if a hold gesture started. */
bool im_gesture_tick(im_gesture_recognizer *rec, uint32_t now_ms, im_gesture_event *out_last);

/* Handle one host frame callback at now_ms: advance pending hold timers, step any bound scroll
   inertia animations, and reschedule the host frame requester while any hold or inertia remains active.
   Returns true if a hold fired or any bound inertia animation stepped. */
bool im_gesture_on_frame(im_gesture_recognizer *rec, uint32_t now_ms, im_gesture_event *out_last);

/* Query the next pending hold deadline relative to now_ms so the host can schedule im_window_request_frame.
   Returns true and writes *out_delay_ms when a stationary contact is awaiting hold recognition. */
bool im_gesture_next_deadline_ms(const im_gesture_recognizer *rec, uint32_t now_ms, uint32_t *out_delay_ms);

/* Cancel one contact cleanly by pointer_id without disturbing unrelated simultaneous contacts.
   Returns true if pointer_id was active and cancelled. */
bool im_gesture_cancel_contact(im_gesture_recognizer *rec, uint32_t pointer_id,
                               uint32_t now_ms, im_gesture_event *out_last);

/* Return true if pointer_id is currently active and consumed by a hold, drag, or pinch. */
bool im_gesture_contact_consumed(const im_gesture_recognizer *rec, uint32_t pointer_id);

/* Attach rec to router so touch/pen hold, drag, and pinch gestures suppress ordinary click activation. */
void im_gesture_attach_router(im_gesture_recognizer *rec, im_input_router *router);

/* Start a scroll inertia animation from start_pos with initial velocity_px_per_sec (16.16 DIPs/sec)
   and bounds [min_offset, max_offset]. */
void im_scroll_inertia_start(im_scroll_inertia *in, im_fixed start_pos, im_fixed velocity_px_per_sec,
                             im_fixed min_offset, im_fixed max_offset, uint32_t start_ms);

/* Step scroll inertia forward to now_ms, writing the updated position to *out_pos.
   Returns true while still animating (caller schedules next frame), false when settled. */
bool im_scroll_inertia_step(im_scroll_inertia *in, uint32_t now_ms, im_fixed *out_pos);

/* Deterministically evaluate scroll inertia position at timestamp at_ms without mutating *in. */
im_fixed im_scroll_inertia_eval_at(const im_scroll_inertia *in, uint32_t at_ms);

/* Immediately stop an active scroll inertia animation (e.g. on fresh touch down or cancel). */
void im_scroll_inertia_stop(im_scroll_inertia *in);

#ifdef __cplusplus
}
#endif
