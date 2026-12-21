/* Impossible UI: portable font collection, metadata parser, and DirectWrite-compatible face matching. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "font.h"
#include "tree.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Font slope matching DirectWrite DWRITE_FONT_STYLE values. */
typedef enum im_font_slope {
    IM_FONT_SLOPE_NORMAL  = 0,
    IM_FONT_SLOPE_OBLIQUE = 1,
    IM_FONT_SLOPE_ITALIC  = 2
} im_font_slope;

/* Font stretch matching OpenType OS/2 usWidthClass and DirectWrite DWRITE_FONT_STRETCH (1..9). */
typedef enum im_font_stretch {
    IM_FONT_STRETCH_ULTRA_CONDENSED = 1,
    IM_FONT_STRETCH_EXTRA_CONDENSED = 2,
    IM_FONT_STRETCH_CONDENSED       = 3,
    IM_FONT_STRETCH_SEMI_CONDENSED  = 4,
    IM_FONT_STRETCH_NORMAL          = 5,
    IM_FONT_STRETCH_SEMI_EXPANDED   = 6,
    IM_FONT_STRETCH_EXPANDED        = 7,
    IM_FONT_STRETCH_EXTRA_EXPANDED  = 8,
    IM_FONT_STRETCH_ULTRA_EXPANDED  = 9
} im_font_stretch;

/* Metadata for one validated font face in an im_fontset. */
typedef struct im_font_face_info {
    char family[64];
    char legacy_family[64];
    uint16_t weight;         /* 1..999 (400 = Regular, 600 = SemiBold, 700 = Bold) */
    uint8_t stretch;         /* 1..9 (5 = Normal) */
    im_font_slope slope;     /* Normal, Oblique, Italic */
    uint32_t face_index;     /* Face index within a TTC, or 0 for single-face SFNT */
    const uint8_t *data;     /* Caller-owned font bytes */
    size_t size;             /* Byte length of data */
    uint32_t user_id;        /* Caller-assigned identifier */
    bool valid;
} im_font_face_info;

/* Portable in-memory font set holding validated faces and a designated fallback face. */
typedef struct im_fontset {
    im_allocator alloc;
    im_font_face_info *faces;
    uint32_t count;
    uint32_t capacity;
    int32_t fallback_index;
} im_fontset;

/* Initialize an empty font set backed by alloc. */
void im_fontset_init(im_fontset *fs, im_allocator alloc);

/* Release face table storage owned by fs (caller-owned font buffers are not freed). */
void im_fontset_destroy(im_fontset *fs);

/* Return the number of faces in data[0..size-1] (1 for single SFNT, N for TTC, 0 if invalid header). */
uint32_t im_fontset_face_count(const uint8_t *data, size_t size);

/* Validate and check whether face_index in data[0..size-1] matches family_utf8 in any localized WWS,
   typographic, or legacy family name record (ASCII case-insensitive, exact UTF-8 for non-ASCII). */
bool im_fontset_face_has_family(const uint8_t *data, size_t size, uint32_t face_index, const char *family_utf8);

/* Validate and parse metadata (family, weight, stretch, slope) for one face in data[0..size-1].
   Returns false and zeroes *out on any truncated, corrupt, or unsupported font. */
bool im_fontset_inspect_face(const uint8_t *data, size_t size, uint32_t face_index, im_font_face_info *out);

/* Validate and register all faces in data[0..size-1] (single SFNT or TTC).
   Refuses damaged faces without crashing. Returns number of valid faces added. */
uint32_t im_fontset_add_memory(im_fontset *fs, const uint8_t *data, size_t size, uint32_t user_id);

/* Set the fallback face slot returned when a requested family is absent or a face is damaged. */
bool im_fontset_set_fallback(im_fontset *fs, uint32_t slot);

/* Match (family, weight, stretch, slope) using DirectWrite's WWS matching rules.
   Returns a face slot index in [0, fs->count), or -1 if fs has no valid faces. */
int32_t im_fontset_match(const im_fontset *fs, const char *family, uint16_t weight,
                         uint8_t stretch, im_font_slope slope);

/* Open a face by slot into out_font, falling back to the designated fallback or next valid face
   if the requested slot is invalid or damaged. Returns false only if no valid face exists. */
bool im_fontset_open(const im_fontset *fs, int32_t slot, im_font *out_font);

/* Match (family, weight, stretch, slope) and open the winning face into out_font (or fallback). */
bool im_fontset_open_match(const im_fontset *fs, const char *family, uint16_t weight,
                           uint8_t stretch, im_font_slope slope, im_font *out_font, int32_t *out_slot);

/* Match (family, weight, stretch, slope) strictly within faces matching family (no fallback substitution).
   Returns a face slot index in [0, fs->count), or -1 if family is absent or invalid. */
int32_t im_fontset_match_exact(const im_fontset *fs, const char *family, uint16_t weight,
                               uint8_t stretch, im_font_slope slope);

/* Strictly match family using WWS scoring and open only that matched face (never substituting another family).
   Returns false if family is absent or the matched face cannot be initialized. */
bool im_fontset_open_exact(const im_fontset *fs, const char *family, uint16_t weight,
                           uint8_t stretch, im_font_slope slope, im_font *out_font, int32_t *out_slot);

#ifdef __cplusplus
}
#endif
