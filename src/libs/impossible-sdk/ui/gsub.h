/* Impossible UI: portable OpenType GSUB glyph substitution and GDEF ligature carets. Portable. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "font.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Pack four ASCII bytes into a big-endian OpenType 32-bit tag (e.g. IM_OT_TAG('t','n','u','m')). */
#define IM_OT_TAG(a, b, c, d) \
    (((uint32_t)(uint8_t)(a) << 24) | ((uint32_t)(uint8_t)(b) << 16) | \
     ((uint32_t)(uint8_t)(c) << 8)  | ((uint32_t)(uint8_t)(d)))

/* GDEF GlyphClassDef values defined by the OpenType specification. */
enum {
    IM_GDEF_CLASS_UNKNOWN   = 0u,
    IM_GDEF_CLASS_BASE      = 1u,
    IM_GDEF_CLASS_LIGATURE  = 2u,
    IM_GDEF_CLASS_MARK      = 3u,
    IM_GDEF_CLASS_COMPONENT = 4u
};

/* Hard safety bounds for untrusted GSUB tables. */
enum {
    IM_GSUB_MAX_RECURSION = 8u,
    IM_GSUB_MIN_OP_BUDGET = 65536u,
    IM_GSUB_MAX_EXPANSION_PAD = 64u,
    IM_GSUB_MAX_ACTIVE_LOOKUPS = 512u,
    IM_GSUB_MAX_COMPONENTS = 32u
};

/* Caller-supplied OpenType feature override.
   value == 0 disables the feature; value >= 1 enables it (and picks the 1-based alternate for LookupType 3). */
typedef struct im_opentype_feature {
    uint32_t tag;
    uint32_t value;
} im_opentype_feature;

/* One glyph in a GSUB shaping stream with its source UTF-8 cluster span and ligature component metadata. */
typedef struct im_gsub_glyph {
    uint16_t glyph_id;
    uint16_t ligature_components; /* 1 for ordinary glyphs, N >= 2 for an N-component ligature */
    uint16_t ligature_id;         /* 0 = none; non-zero links a ligature with marks retained from its components */
    uint16_t ligature_component;  /* 0-based component index within ligature_id for retained component marks */
    uint32_t byte_offset;         /* inclusive UTF-8 byte offset in source text */
    uint32_t byte_len;            /* UTF-8 byte length of the source cluster covered by this glyph */
    uint32_t run_index;           /* caller-preserved run index */
    uint32_t flags;               /* caller-preserved flags (e.g. space marker) */
} im_gsub_glyph;

/* Allocator-owned glyph stream mutated in place by im_gsub_shape. */
typedef struct im_gsub_buffer {
    im_gsub_glyph *items;
    size_t count;
    size_t capacity;
    uint32_t ops_executed;
    bool budget_exhausted;
} im_gsub_buffer;

/* Release memory owned by buf using alloc and zero the buffer struct. */
void im_gsub_buffer_destroy(im_gsub_buffer *buf, im_allocator alloc);

/* Copy count initial glyph items into buf using alloc. Returns false on allocation failure or invalid arguments. */
bool im_gsub_buffer_init_from_glyphs(im_gsub_buffer *buf, im_allocator alloc,
                                     const im_gsub_glyph *items, size_t count);

/* Return the GDEF GlyphClassDef class (0..4) for glyph_id, or IM_GDEF_CLASS_UNKNOWN when absent or invalid. */
uint16_t im_gdef_glyph_class(const im_font *font, uint16_t glyph_id);

/* Return the OpenType 4-byte script tag for a Unicode scalar value (e.g. 'latn', 'arab', 'deva', 'DFLT'). */
uint32_t im_gsub_detect_script(uint32_t codepoint);

/* Execute OpenType GSUB lookups for (script_tag, lang_tag) with default features
   (ccmp, locl, rvrn, rlig, rclt, liga, clig, calt) and caller overrides on buf in ascending LookupList order.
   Returns true when shaping succeeds (including fonts without GSUB or deterministic cap exhaustion, which
   atomically restores buf to its original input glyphs with buf->budget_exhausted = true); returns false
   only on invalid arguments or allocator failure (leaving buf untouched on OOM). */
bool im_gsub_shape(const im_font *font, uint32_t script_tag, uint32_t lang_tag,
                   const im_opentype_feature *features, uint32_t feature_count,
                   im_allocator alloc, im_gsub_buffer *buf);

/* Compute the horizontal caret offset (16.16 px from glyph origin) for interior component_index (1..component_count-1)
   of a ligature glyph using GDEF LigCaretList when present, falling back to equal division of glyph_advance. */
bool im_gsub_ligature_caret_x(const im_font *font, uint16_t glyph_id, im_fixed size_px,
                              im_fixed glyph_advance, uint32_t component_index,
                              uint32_t component_count, im_fixed *out_x);

#ifdef __cplusplus
}
#endif
