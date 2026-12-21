/* Impossible SDK: Windows host callback table initializer. Tier 1. */
#pragma once
#include <impossible/window.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Forward declaration of the portable host table defined in ui/host.h. */
struct im_host;

/* Forward declaration of the portable input event defined in ui/input.h. */
struct im_input_event;

/* Forward declaration of the portable gesture recognizer defined in ui/gesture.h. */
struct im_gesture_recognizer;

/* Fill a portable im_host table with the Windows Tier 0/1 memory, monotonic clock,
   and cursor callbacks bound to an optional im_window (retained across WM_SETCURSOR). */
void im_win_host_init(struct im_host *host, im_window *window);

/* Bind a portable im_gesture_recognizer to window's im_window_request_frame timer so stationary
   hold deadlines and bound scroll-inertia animations schedule host frames automatically. */
void im_win_gesture_bind_window(struct im_gesture_recognizer *rec, im_window *window);

/* Translate input for a menu owner before routing ordinary input. Secondary mouse
   events retain a distinct kind and never become primary control presses. */
bool im_win_event_to_menu_input(const im_event *wev, struct im_input_event *out);

/* Translate a Windows Tier 1 im_event into a portable ui/input.h im_input_event.
   Translates IM_THEME_CHANGED to IM_INPUT_APPEARANCE_CHANGED; returns false for unknown events or invalid pointers. */
bool im_win_event_to_input(const im_event *wev, struct im_input_event *out);

#ifdef __cplusplus
}
#endif
