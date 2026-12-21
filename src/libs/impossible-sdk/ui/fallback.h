/* Impossible UI: portable script/coverage font fallback, JSON order parser, and missing-glyph hex box. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "font.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Forward declaration of the portable font set defined in ui/fontset.h. */
struct im_fontset;

/* Hard safety bounds for fallback.json parsing and fallback chains. */
#define IM_FALLBACK_MAX_JSON_BYTES 65536u
#define IM_FALLBACK_MAX_RULES      256u
#define IM_FALLBACK_MAX_DEPTH      8u

/* One ordered fallback family rule parsed from fonts/fallback.json or added programmatically. */
typedef struct im_fallback_rule {
    uint16_t script_id; /* 0 = default/any script; otherwise im_unicode_script(cp) id */
    char family[64];    /* NUL-terminated UTF-8 family name */
} im_fallback_rule;

/* Caller-allocator backed ordered fallback configuration (parsed from fonts/fallback.json). */
typedef struct im_fallback_list {
    im_allocator alloc;
    im_fallback_rule *rules;
    uint32_t count;
    uint32_t capacity;
} im_fallback_list;

/* One resolved entry in a runtime font fallback chain. */
typedef struct im_fallback_entry {
    uint16_t script_id;  /* 0 = default/any script; otherwise im_unicode_script(cp) id */
    const im_font *font; /* stable pointer (either caller-owned or in fb->owned_fonts) */
    char family[64];     /* optional NUL-terminated family label for diagnostics/matching */
} im_fallback_entry;

/* Singly-linked pointer-stable node for im_font structs owned by an im_font_fallback chain. */
typedef struct im_fallback_owned_font {
    im_font font;
    struct im_fallback_owned_font *next;
} im_fallback_owned_font;

/* Runtime font fallback chain. Caller must keep the chain and all backing font buffers alive
   while any im_text_layout or im_paragraph built with it is drawn or edited, and must destroy
   or rebuild any retained layouts/paragraphs before replacing (im_font_fallback_build_from_fontset
   or im_win_fonts_load_fallback) or destroying the chain. Growing an existing chain via
   im_font_fallback_add / im_font_fallback_add_owned preserves existing font pointers. */
typedef struct im_font_fallback {
    im_allocator alloc;
    im_fallback_entry *entries;
    uint32_t count;
    uint32_t capacity;
    im_fallback_owned_font *owned_fonts;
    uint64_t generation;
} im_font_fallback;

/* One resolved fallback run over UTF-8 byte range [byte_start, byte_end).
   When font == NULL, no primary or fallback font covered the grapheme cluster; first_missing_cp
   holds the first uncovered rendering scalar for drawing the hex missing-glyph box. */
typedef struct im_fallback_run {
    uint32_t byte_start;
    uint32_t byte_end;
    const im_font *font;
    uint16_t script;
    uint32_t first_missing_cp;
} im_fallback_run;

/* Look up the Unicode script identifier for a UCD script name (ASCII case-insensitive, e.g. "Latin",
   "Greek", "Han", "Common"). Returns 0 if unknown. */
uint16_t im_fallback_script_from_name(const char *name);

/* Return true when cp is a control, formatting, or default-ignorable scalar that should not
   trigger font fallback or a missing-glyph box on its own. */
bool im_fallback_is_non_rendering(uint32_t cp);

/* Initialize an empty fallback rule list backed by alloc. */
void im_fallback_list_init(im_fallback_list *list, im_allocator alloc);

/* Release all storage owned by list and zero the struct. */
void im_fallback_list_destroy(im_fallback_list *list);

/* Append one (script_id, family) rule to list. Returns false on invalid arguments, limit exceeded, or OOM. */
bool im_fallback_list_add_rule(im_fallback_list *list, uint16_t script_id, const char *family);

/* Parse fonts/fallback.json bytes into *list atomically (schema version 1; rejects duplicate keys,
   unknown scripts, embedded NULs, lone surrogates, nesting > IM_FALLBACK_MAX_DEPTH, or > 64 KiB).
   On failure, any previously valid contents of *list are left untouched. */
bool im_fallback_list_parse_json(im_fallback_list *list, im_allocator alloc,
                                 const char *json, size_t len);

/* Initialize an empty runtime font fallback chain backed by alloc. */
void im_font_fallback_init(im_font_fallback *fb, im_allocator alloc);

/* Release all storage owned by fb (including owned_fonts nodes) and zero the struct. */
void im_font_fallback_destroy(im_font_fallback *fb);

/* Append a caller-owned font to fb (script_id == 0 for default fallback, or a specific script id).
   The caller must keep *font and its backing bytes valid for the lifetime of fb and its layouts. */
bool im_font_fallback_add(im_font_fallback *fb, uint16_t script_id, const char *family, const im_font *font);

/* Copy *font into a pointer-stable node owned by fb and append it to the chain.
   The caller must still keep font->data[0..font->size-1] valid for the lifetime of fb and its layouts. */
bool im_font_fallback_add_owned(im_font_fallback *fb, uint16_t script_id, const char *family, const im_font *font);

/* Build a runtime fallback chain atomically from list and fs using strict exact-family WWS matching
   (never substituting an unrelated family when a configured family is absent or damaged).
   Deduplicates faces sharing identical (data, size, face_index). Leaves *fb untouched on failure. */
bool im_font_fallback_build_from_fontset(im_font_fallback *fb, im_allocator alloc,
                                         const im_fallback_list *list, const struct im_fontset *fs,
                                         uint16_t weight, uint8_t stretch, uint8_t slope);

/* Resolve one grapheme cluster cps[0..cp_count-1] against primary and fb for script_id, keeping
   the entire cluster atomically in a single font. Returns NULL and writes *out_missing_cp when no
   font covers the cluster's base rendering scalar. */
const im_font *im_fallback_resolve_cluster(const im_font *primary, const im_font_fallback *fb,
                                           const uint32_t *cps, size_t cp_count,
                                           uint16_t script_id, uint32_t *out_missing_cp);

/* Split UTF-8 text into grapheme-atomic fallback runs ordered by coverage and script.
   Allocates *out_runs using alloc (caller frees *out_runs with (*out_count) * sizeof(im_fallback_run)).
   Adjacent uncovered clusters (font == NULL) are never coalesced so each keeps its own missing codepoint. */
bool im_fallback_split_runs(const im_font *primary, const im_font_fallback *fb,
                            const char *utf8, size_t utf8_len, im_allocator alloc,
                            im_fallback_run **out_runs, uint32_t *out_count);

/* Return the deterministic 16.16 horizontal advance for a missing-glyph hex box at font_size. */
im_fixed im_fallback_missing_glyph_advance(im_fixed font_size, uint32_t cp);

/* Draw a framed missing-glyph box containing the 4-digit (BMP) or 6-digit (supplementary) uppercase
   hex codepoint at baseline origin (x, y) and font_size with straight 0xAARRGGBB color argb. */
bool im_fallback_draw_missing_glyph(im_surface *surface, im_fixed x, im_fixed y,
                                    im_fixed font_size, uint32_t argb, uint32_t cp);

#ifdef __cplusplus
}
#endif
