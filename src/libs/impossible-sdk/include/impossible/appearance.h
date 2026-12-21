/* Impossible SDK: Windows system appearance and user settings reader. Tier 1. */
#pragma once
#include <stdbool.h>
#include <impossible/window.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Forward declaration of the portable appearance snapshot defined in ui/theme.h. */
struct im_appearance;

/* Read the current Windows appearance and user settings snapshot (theme, accent, high contrast,
   transparency, text scale 100..225, reduced animation, caret blink rate, double-click time,
   and wheel scroll lines). Returns false and fills deterministic defaults on read failure. */
bool im_appearance_read(struct im_appearance *out);

/* Read the published appearance snapshot for an open window (consistent with IM_THEME_CHANGED),
   or fall back to a live read when window is NULL or closed. Returns false on read failure. */
bool im_appearance_read_window(const im_window *window, struct im_appearance *out);

#ifdef __cplusplus
}
#endif
