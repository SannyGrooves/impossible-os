/* Impossible UI: portable fixed-point OpenType variable font support (fvar, avar, gvar, HVAR). */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "font.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Standard OpenType variation axis tags (big-endian 4-byte tags). */
#define IM_FONT_AXIS_WGHT 0x77676874u /* 'wght' */
#define IM_FONT_AXIS_WDTH 0x77647468u /* 'wdth' */
#define IM_FONT_AXIS_OPSZ 0x6F70737Au /* 'opsz' */
#define IM_FONT_AXIS_SLNT 0x736C6E74u /* 'slnt' */
#define IM_FONT_AXIS_ITAL 0x6974616Cu /* 'ital' */

/* Description of one variation axis read from the font's fvar table (16.16 design units). */
typedef struct im_font_axis {
    uint32_t tag;
    im_fixed min_value;
    im_fixed default_value;
    im_fixed max_value;
    uint16_t flags;
} im_font_axis;

/* Caller-supplied design-space coordinate for one variation axis (16.16 design units). */
typedef struct im_font_axis_value {
    uint32_t tag;
    im_fixed value;
} im_font_axis_value;

/* Return the number of variation axes declared in the font's fvar table (0 for static fonts). */
uint16_t im_font_axis_count(const im_font *font);

/* Read axis metadata at index in [0, im_font_axis_count(font)). Returns false and zeroes *out on invalid input. */
bool im_font_get_axis(const im_font *font, uint16_t index, im_font_axis *out);

/* Return true if the font's fvar table declares a variation axis with the given 4-byte tag. */
bool im_font_has_axis(const im_font *font, uint32_t tag);

/* Reset all variation axes to their fvar defaults and restore base_face_id. Returns false if font is NULL. */
bool im_font_reset_variations(im_font *font);

/* Replace the active variation state with design-space coordinates axes[0..count-1], normalizing via fvar and avar
   and updating face_id. Unspecified axes reset to their fvar defaults; values outside [min, max] are clamped;
   duplicate tags use last-write-wins; unknown tags are ignored (so an unknown-only call resets to defaults).
   Leaves *font unchanged on malformed variation tables or NULL arguments. */
bool im_font_set_variations(im_font *font, const im_font_axis_value *axes, size_t count);

/* Set the 'opsz' axis from a logical text size in 16.16 DIPs (converted to points at 72/96 = 3/4,
   matching DirectWrite optical sizing), preserving all other active axes.
   Returns false without mutating *font if the font has no 'opsz' axis or text_size <= 0. */
bool im_font_set_optical_size(im_font *font, im_fixed text_size_dip);

/* Evaluate the HVAR ItemVariationStore horizontal advance-width and optional LSB deltas in font design units.
   Returns true when HVAR is present and valid (writing *out_adv_delta and optional *out_lsb_delta);
   returns false when HVAR is absent or malformed. */
bool im_font_hvar_metrics_delta(const im_font *font, uint16_t glyph_id, int32_t *out_adv_delta, int32_t *out_lsb_delta);

/* Initialize variable-font axis metadata and defaults from fvar; returns false if fvar is malformed. */
bool im_font_var_init(im_font *font);

/* Apply gvar tuple deltas and exact contour IUP to a simple TrueType glyph's Q14 points and phantom points. */
bool im_font_gvar_apply_simple(const im_font *font, uint16_t glyph_id,
                               int64_t *pts_x, int64_t *pts_y, uint32_t npts,
                               const uint16_t *end_pts, uint16_t ncontours,
                               int64_t phantom_x[4], int64_t phantom_y[4],
                               uint32_t *tuple_budget, uint32_t *work_budget);

/* Evaluate gvar component translation and phantom-point Q14 deltas for a composite TrueType glyph. */
bool im_font_gvar_composite_deltas(const im_font *font, uint16_t glyph_id,
                                   uint32_t comp_count,
                                   int64_t *out_dx, int64_t *out_dy,
                                   int64_t phantom_dx[4], int64_t phantom_dy[4],
                                   uint32_t *tuple_budget, uint32_t *work_budget);

/* Evaluate gvar phantom-point advance-width and LSB deltas in font design units when HVAR is absent. */
bool im_font_gvar_phantom_deltas(const im_font *font, uint16_t glyph_id,
                                 uint32_t point_count,
                                 int32_t *out_adv_delta, int32_t *out_lsb_delta);

#ifdef __cplusplus
}
#endif
