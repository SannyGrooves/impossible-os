/* Impossible UI: portable UAX #9 bidirectional text resolution, per-line reordering, and bracket mirroring. Portable. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "engine.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Paragraph base direction policy matching UAX #9 P2/P3 and WinUI FlowDirection. */
typedef enum im_bidi_base_dir {
    IM_BIDI_BASE_LTR = 0,   /* explicit left-to-right base level (0) */
    IM_BIDI_BASE_RTL = 1,   /* explicit right-to-left base level (1) */
    IM_BIDI_BASE_AUTO = -1  /* infer base level from first strong character (UAX #9 P2/P3) */
} im_bidi_base_dir;

/* Resolved UAX #9 paragraph state over decoded UTF-8 codepoints. */
typedef struct im_bidi_para {
    uint32_t *cps;          /* decoded codepoints (maximal-subpart U+FFFD on invalid UTF-8) */
    uint32_t *byte_offsets; /* start UTF-8 byte offset of each codepoint */
    uint8_t *byte_lens;     /* UTF-8 byte length (1..4) of each codepoint */
    uint8_t *levels;        /* resolved UAX #9 embedding level (0..126) per codepoint */
    uint32_t cp_count;      /* number of decoded codepoints */
    uint8_t resolved_base;  /* resolved base paragraph level: 0 (LTR) or 1 (RTL) */
    bool has_rtl;           /* true if resolved_base == 1 or any codepoint has an odd level */
} im_bidi_para;

/* One contiguous visual directional run on a wrapped line, ordered left-to-right visually. */
typedef struct im_bidi_line_run {
    uint32_t cp_start;   /* inclusive logical codepoint index in paragraph */
    uint32_t cp_end;     /* exclusive logical codepoint index in paragraph */
    uint32_t byte_start; /* inclusive UTF-8 byte offset in paragraph */
    uint32_t byte_end;   /* exclusive UTF-8 byte offset in paragraph */
    uint8_t level;       /* post-L1 UAX #9 embedding level for this run */
    bool is_rtl;         /* true when (level & 1) != 0 */
} im_bidi_line_run;

/* Return true if dir is one of IM_BIDI_BASE_LTR, IM_BIDI_BASE_RTL, or IM_BIDI_BASE_AUTO. */
bool im_bidi_is_valid_base_dir(im_bidi_base_dir dir);

/* Return true if codepoint cp is a UAX #9 directional formatting control that renders invisible and zero-width. */
bool im_bidi_is_format_control(uint32_t cp);

/* Return the Bidi_Mirroring_Glyph of cp when level is odd (RTL) and a mirror exists, otherwise return cp unchanged. */
uint32_t im_bidi_mirror_cp(uint32_t cp, uint8_t level);

/* Decode utf8[0..utf8_len-1] with maximal-subpart U+FFFD replacement and resolve UAX #9 embedding levels via parts/unicode.
   Returns false (leaving *out zeroed with zero leaks) on invalid arguments, invalid base_dir, or allocation failure. */
bool im_bidi_para_resolve(im_allocator alloc, const char *utf8, size_t utf8_len,
                          im_bidi_base_dir base_dir, im_bidi_para *out);

/* Free all buffers owned by *para and zero the struct. Safe on zeroed or NULL para. */
void im_bidi_para_free(im_allocator alloc, im_bidi_para *para);

/* Map a UTF-8 byte offset in para to the first codepoint index whose byte_offset >= byte_off (or para->cp_count). */
uint32_t im_bidi_cp_index_for_byte(const im_bidi_para *para, uint32_t byte_off);

/* Apply UAX #9 rules L1 and L2 to wrapped line codepoints [line_cp_start, line_cp_end) via parts/unicode.
   line_levels_out and visual_order_out must each hold at least (line_cp_end - line_cp_start) entries.
   visual_order_out receives paragraph-relative logical codepoint indices in left-to-right visual order. */
bool im_bidi_reorder_line(const im_bidi_para *para, uint32_t line_cp_start, uint32_t line_cp_end,
                          uint8_t *line_levels_out, size_t *visual_order_out);

/* Group a reordered line [line_cp_start, line_cp_end) into left-to-right visual directional runs.
   Always writes the required run count to *out_count. Pass out_runs == NULL to query the count.
   Returns false if out_runs != NULL and cap < required, without writing past cap. */
bool im_bidi_line_runs(const im_bidi_para *para, uint32_t line_cp_start, uint32_t line_cp_end,
                       const uint8_t *line_levels, const size_t *visual_order,
                       im_bidi_line_run *out_runs, uint32_t cap, uint32_t *out_count);

#ifdef __cplusplus
}
#endif
