/* Impossible UI: multi-run fixed-point paragraph layout, alignment, trimming, decorations, and incremental edits. Portable. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "font.h"
#include "fallback.h"
#include "gsub.h"
#include "bidi.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Horizontal alignment of laid-out paragraph lines. */
typedef enum im_para_align {
    IM_PARA_ALIGN_LEFT = 0,
    IM_PARA_ALIGN_CENTER = 1,
    IM_PARA_ALIGN_RIGHT = 2,
    IM_PARA_ALIGN_JUSTIFY = 3
} im_para_align;

/* Line wrapping policy matching WinUI TextWrapping. */
typedef enum im_para_wrap {
    IM_PARA_NO_WRAP = 0,
    IM_PARA_WRAP = 1,
    IM_PARA_WRAP_WHOLE_WORDS = 2
} im_para_wrap;

/* Line trimming policy matching WinUI TextTrimming. */
typedef enum im_para_trim {
    IM_PARA_TRIM_NONE = 0,
    IM_PARA_TRIM_CHAR_ELLIPSIS = 1,
    IM_PARA_TRIM_WORD_ELLIPSIS = 2
} im_para_trim;

/* White-space handling policy for paragraph layout. */
typedef enum im_para_whitespace {
    IM_PARA_WS_PRESERVE = 0,        /* keep spaces and tabs, break on explicit newlines */
    IM_PARA_WS_COLLAPSE = 1,        /* collapse runs of spaces/tabs/newlines to one space, trim ends */
    IM_PARA_WS_PRESERVE_NOWRAP = 2  /* keep spaces and tabs, honor hard breaks, suppress soft wrap */
} im_para_whitespace;

/* Bitmask flags for run text decorations. */
enum {
    IM_PARA_DEC_NONE = 0u,
    IM_PARA_DEC_UNDERLINE = 1u << 0,
    IM_PARA_DEC_STRIKETHROUGH = 1u << 1,
    IM_PARA_DEC_HIGHLIGHT = 1u << 2
};

/* Decoration rectangle kind. */
typedef enum im_para_decor_kind {
    IM_PARA_DECOR_HIGHLIGHT = 0,
    IM_PARA_DECOR_UNDERLINE = 1,
    IM_PARA_DECOR_STRIKETHROUGH = 2
} im_para_decor_kind;

/* One styled byte range [byte_start, byte_end) in the source UTF-8 text. */
typedef struct im_para_run {
    uint32_t byte_start;      /* inclusive UTF-8 byte offset */
    uint32_t byte_end;        /* exclusive UTF-8 byte offset */
    const im_font *font;      /* caller-owned font (must stay alive while paragraph is used) */
    im_fixed font_size;       /* 16.16 pixels (> 0) */
    uint32_t color;           /* straight 0xAARRGGBB foreground color */
    uint32_t highlight_color; /* straight 0xAARRGGBB background highlight color */
    uint32_t decorations;                 /* bitmask of IM_PARA_DEC_* */
    bool kerning;                         /* enable pair kerning within same (font, font_size) */
    im_fixed letter_spacing;              /* 16.16 pixel inter-glyph tracking (0 = none) */
    const im_opentype_feature *features;  /* optional OpenType feature overrides, or NULL (deep-copied) */
    uint32_t feature_count;               /* number of entries in features */
    uint32_t script_tag;                  /* explicit OpenType script tag, or 0 for auto-detect */
    uint32_t lang_tag;                    /* explicit OpenType language tag, or 0 for default */
    const im_font_fallback *fallback;     /* optional borrowed font fallback chain, or NULL */
} im_para_run;

/* Paragraph-wide layout parameters. */
typedef struct im_para_style {
    im_fixed max_width;            /* 16.16 pixels; <= 0 means unbounded */
    im_fixed line_height;          /* 16.16 pixels; <= 0 uses natural per-line max font height */
    uint32_t max_lines;            /* 0 means unlimited */
    im_para_align align;
    im_para_wrap wrap;
    im_para_trim trim;
    im_para_whitespace whitespace;
    const im_fixed *tab_stops;     /* strictly increasing 16.16 x positions, or NULL */
    uint32_t tab_stop_count;
    im_fixed default_tab_width;    /* 16.16 pixels; <= 0 defaults to 4 * space advance of run 0 */
    im_bidi_base_dir base_dir;     /* paragraph base direction (0 = LTR, 1 = RTL, -1 = AUTO) */
} im_para_style;

/* One positioned glyph in a laid-out paragraph. X and Y use 64-bit 48.16 fixed-point pixels so
   tall documents (>32,767 px) and long NoWrap lines (>32,767 px) never saturate. */
typedef struct im_para_glyph {
    uint16_t glyph_id;
    uint16_t ligature_components; /* 1 for ordinary glyphs, N >= 2 for an N-component ligature */
    uint32_t run_index;   /* index into retained paragraph runs */
    uint32_t byte_offset; /* UTF-8 byte offset in source text (or trimmed boundary for ellipsis) */
    uint32_t byte_len;    /* UTF-8 byte length (0 for synthetic ellipsis glyphs) */
    int64_t x;            /* 48.16 horizontal pen origin relative to paragraph origin */
    int64_t y;            /* 48.16 baseline Y relative to paragraph origin */
    im_fixed x_offset;    /* 16.16 GPOS horizontal placement offset (+right, draw-time only) */
    im_fixed y_offset;    /* 16.16 GPOS vertical placement offset (+up OpenType Y-up, draw-time only) */
    im_fixed advance;     /* 16.16 positioned advance (nominal + GPOS/kern + justify delta) */
    im_fixed nominal_adv; /* 16.16 nominal advance (with GPOS x_advance applied) */
    bool is_ellipsis;     /* true for synthetic trimming ellipsis glyphs */
    bool is_space;        /* true for normalized ASCII space (0x20) eligible for justification */
    const im_font *font;  /* resolved font for this glyph (NULL when missing_cp != 0) */
    uint32_t missing_cp;  /* non-zero when no primary or fallback font covered the cluster */
    uint8_t bidi_level;   /* resolved post-L1 UAX #9 embedding level (even = LTR, odd = RTL) */
} im_para_glyph;

/* One emitted decoration rectangle (highlight, underline, or strikethrough). */
typedef struct im_para_decor_rect {
    int64_t x;            /* 48.16 horizontal origin */
    int64_t y;            /* 48.16 vertical origin */
    int64_t width;        /* 48.16 width */
    im_fixed height;      /* 16.16 height */
    uint32_t color;       /* straight 0xAARRGGBB */
    im_para_decor_kind kind;
    uint32_t line_index;
    uint32_t run_index;
} im_para_decor_rect;

/* One laid-out line of text in a paragraph. */
typedef struct im_para_line {
    uint32_t byte_start;   /* inclusive UTF-8 byte offset in source text */
    uint32_t byte_end;     /* exclusive UTF-8 byte offset (excluding consumed hard break) */
    uint32_t glyph_start;  /* index into paragraph->glyphs */
    uint32_t glyph_count;
    uint32_t decor_start;  /* index into paragraph->decors */
    uint32_t decor_count;
    int64_t x;             /* 48.16 aligned horizontal origin */
    int64_t y;             /* 48.16 top of line box */
    int64_t width;         /* 48.16 visible width excluding trailing whitespace */
    int64_t full_width;    /* 48.16 width including trailing whitespace */
    im_fixed height;       /* 16.16 line box height */
    im_fixed baseline;     /* 16.16 baseline offset from line top */
    bool trimmed;          /* true if this line was trimmed with an ellipsis */
    bool hard_break_after; /* true if this line ends at an explicit hard break or end of text */
    uint8_t base_level;    /* resolved paragraph base level (0 = LTR, 1 = RTL) */
} im_para_line;

/* Internal per-hard-paragraph block record enabling incremental re-layout on edits. */
typedef struct im_para_block {
    uint32_t byte_start;     /* inclusive byte start in owned UTF-8 text */
    uint32_t byte_end;       /* exclusive byte end excluding trailing hard separator */
    uint32_t byte_next;      /* byte offset of next block (after trailing hard separator) */
    uint32_t line_start;     /* index into paragraph->lines */
    uint32_t line_count;
    uint32_t glyph_start;    /* index into paragraph->glyphs */
    uint32_t glyph_count;
    uint32_t decor_start;    /* index into paragraph->decors */
    uint32_t decor_count;
    int64_t y_start;         /* 48.16 top of first line in this block */
    int64_t height;          /* 48.16 total height of this block */
    int64_t max_line_width;  /* 48.16 widest visible line in this block */
    int64_t widest_token_w;  /* 48.16 widest unbreakable token in this block (for WrapWholeWords) */
    bool has_hard_break;     /* true if terminated by explicit hard separator */
    uint8_t base_level;      /* resolved paragraph base level (0 = LTR, 1 = RTL) */
} im_para_block;

/* Caller-allocator backed multi-run paragraph layout with owned copies of text, runs, and tab stops.
   The caller must keep every referenced im_font alive for the lifetime of the paragraph. */
typedef struct im_paragraph {
    im_allocator alloc;
    char *text;
    uint32_t text_len;
    uint32_t text_cap;
    im_para_run *runs;
    uint32_t run_count;
    uint32_t run_cap;
    im_fixed *tab_stops;
    uint32_t tab_stop_count;
    im_para_style style;

    im_para_block *blocks;
    uint32_t block_count;
    uint32_t block_cap;
    im_para_line *lines;
    uint32_t line_count;
    uint32_t line_cap;
    im_para_glyph *glyphs;
    uint32_t glyph_count;
    uint32_t glyph_cap;
    im_para_decor_rect *decors;
    uint32_t decor_count;
    uint32_t decor_cap;

    int64_t width;
    int64_t height;
    int64_t effective_max_w;
    uint32_t last_measured_lines;  /* lines measured by the most recent build or edit */
    uint32_t last_measured_tokens; /* WrapWholeWords tokens scanned by the most recent build or edit */
} im_paragraph;

/* Build a multi-run paragraph layout into *para, copying utf8, runs, and tab_stops into alloc.
   Caller must pass an uninitialized or previously destroyed *para. Returns false and zeroes *para on error/OOM. */
bool im_paragraph_build(im_paragraph *para, im_allocator alloc,
                        const char *utf8, size_t utf8_len,
                        const im_para_run *runs, uint32_t run_count,
                        const im_para_style *style);

/* Replace UTF-8 byte range [byte_start, byte_end) in *para with new_utf8[0..new_len-1] and optional
   replacement runs (local byte offsets in [0, new_len); pass NULL/0 to inherit the style at byte_start).
   Re-measures only the affected hard paragraphs unless global effective width or line-limit visibility changes.
   Atomic on error or OOM: returns false and leaves the previous *para intact, drawable, and editable. */
bool im_paragraph_edit(im_paragraph *para, uint32_t byte_start, uint32_t byte_end,
                       const char *new_utf8, size_t new_len,
                       const im_para_run *new_runs, uint32_t new_run_count);

/* Release all memory owned by *para and zero the struct. */
void im_paragraph_destroy(im_paragraph *para);

/* Copy base_runs and base_style into out_runs and out_style with font_size and explicit line_height > 0
   scaled from the unscaled base values by text_scale_percent ([100, 225]). Non-compounding across repeated calls. */
void im_paragraph_apply_text_scale(const im_para_run *base_runs, im_para_run *out_runs, uint32_t run_count,
                                   const im_para_style *base_style, im_para_style *out_style,
                                   uint32_t text_scale_percent);

/* Measure the natural width (48.16) and height (48.16) of a styled paragraph without retaining the layout. */
bool im_paragraph_measure(im_allocator alloc, const char *utf8, size_t utf8_len,
                          const im_para_run *runs, uint32_t run_count,
                          const im_para_style *style,
                          int64_t *out_width, int64_t *out_height);

/* Draw all visible highlights, glyphs, underlines, and strikethroughs in *para at 48.16 origin (origin_x, origin_y).
   Lines outside the surface vertical viewport are skipped without saturating 16.16 glyph coordinates. */
bool im_paragraph_draw(im_surface *surface, im_allocator alloc,
                       const im_paragraph *para, int64_t origin_x, int64_t origin_y);

#ifdef __cplusplus
}
#endif
