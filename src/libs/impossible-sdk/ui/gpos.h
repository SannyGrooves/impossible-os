/* Impossible UI: portable OpenType GPOS glyph positioning and legacy kern fallback. Portable. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "font.h"
#include "gsub.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Hard safety bounds for untrusted GPOS, GDEF, and kern tables. */
enum {
    IM_GPOS_MAX_RECURSION      = 8u,
    IM_GPOS_MIN_OP_BUDGET      = 65536u,
    IM_GPOS_MAX_OP_BUDGET      = 262144u,
    IM_GPOS_MAX_ACTIVE_LOOKUPS = 512u,
    IM_GPOS_MAX_ATTACH_DEPTH   = 32u
};

/* Per-glyph positioning result in font design units (OpenType Y-up coordinates). */
typedef struct im_gpos_pos {
    int32_t x_placement;   /* horizontal offset in font design units (+right) */
    int32_t y_placement;   /* vertical offset in font design units (+up, OpenType Y-up) */
    int32_t x_advance;     /* horizontal advance delta in font design units */
    int32_t y_advance;     /* vertical advance delta in font design units */
    bool is_attached_mark; /* true when attached to a base, ligature, or mark */
} im_gpos_pos;

/* Compute OpenType GPOS positioning (LookupTypes 1..9, GDEF filtering, FeatureVariations,
   VariationIndex/Device adjustments, mark/cursive attachment resolution) or legacy TrueType
   kern (Format 0/2) fallback in font design units for glyphs[0..count-1].
   Default enabled features: mark, mkmk, curs, dist, abvm, blwm, plus kern when enable_kerning
   is true. Caller features override defaults (value == 0 disables, >= 1 enables); disabled
   enable_kerning suppresses both GPOS kern and legacy kern. Legacy kern runs only when
   enable_kerning is true, kern is not disabled by features, and GPOS has no active kern lookup.
   Returns true on success (including fonts without GPOS/kern or deterministic cap exhaustion,
   which atomically zeros out_pos and sets *out_budget_exhausted = true without legacy fallback);
   returns false only on invalid arguments or allocator failure. */
bool im_gpos_shape(const im_font *font, uint32_t script_tag, uint32_t lang_tag,
                   const im_opentype_feature *features, uint32_t feature_count,
                   bool enable_kerning, im_fixed font_size_px, im_allocator alloc,
                   const im_gsub_glyph *glyphs, size_t count,
                   im_gpos_pos *out_pos, uint32_t *out_ops, bool *out_budget_exhausted);

#ifdef __cplusplus
}
#endif
