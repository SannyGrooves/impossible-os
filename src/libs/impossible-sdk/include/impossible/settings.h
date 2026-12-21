/* Impossible SDK: Windows live user regional number formatting settings reader. Tier 1. */
#pragma once
#include <stdbool.h>
#include <impossible/window.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Forward declaration of the portable number-format snapshot defined in ui/host.h. */
struct im_number_format;

/* Read the current Windows user regional number formatting settings via GetLocaleInfoEx
   (decimal mark, grouping separator, primary/secondary grouping sizes, digit set, digit
   substitution mode, and negative sign). Returns false and fills deterministic defaults on failure. */
bool im_number_format_read(struct im_number_format *out);

/* Read the published regional number formatting snapshot for an open window (consistent with
   IM_NUMBER_FORMAT_CHANGED), or fall back to a live read when window is NULL or closed.
   Returns false on read failure. */
bool im_number_format_read_window(const im_window *window, struct im_number_format *out);

#ifdef __cplusplus
}
#endif
