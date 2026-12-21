/* Impossible UI: theme values. Portable: integers only, no system calls. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "theme_data.h"

#ifdef __cplusplus
extern "C" {
#endif

/* A number in 16.16 fixed point; IM_ONE is 1. */
typedef int32_t im_fixed;
#define IM_ONE 65536

/* Which set of values to draw with. */
typedef enum im_theme { IM_DARK, IM_LIGHT, IM_CONTRAST } im_theme;

/* How a brush gives its colour. */
typedef enum im_brush_kind {
    IM_SOLID,
    IM_GRADIENT,          /* runs down from the top; end is in 96 DPI units */
    IM_GRADIENT_FLIPPED,  /* the same from the bottom up */
    IM_GRADIENT_RELATIVE, /* end is a share of the height */
    IM_GRADIENT_RELATIVE_FLIPPED
} im_brush_kind;

/* One brush of the theme data. */
typedef struct im_brush {
    uint8_t kind, count;
    uint16_t first; /* in im_theme_stops */
    im_fixed end;
} im_brush;

/* One colour of a brush. */
typedef struct im_stop {
    im_fixed offset;
    int32_t slot; /* an im_color_slot, or -1 for argb */
    uint32_t argb;
    im_fixed opacity;
} im_stop;

/* The colours the user chooses: the accent family and the contrast theme. */
typedef struct im_palette {
    im_theme theme;
    uint32_t slot[IM_SLOT_COUNT];
} im_palette;

/* Bounds and sentinel constants for portable system appearance and user settings. */
#define IM_APPEARANCE_TEXT_SCALE_MIN 100u
#define IM_APPEARANCE_TEXT_SCALE_MAX 225u
#define IM_APPEARANCE_DEFAULT_CARET_BLINK_MS 530u
#define IM_APPEARANCE_DEFAULT_DOUBLE_CLICK_MS 500u
#define IM_APPEARANCE_DEFAULT_SCROLL_LINES 3u
#define IM_APPEARANCE_CARET_STEADY 0xFFFFFFFFu
#define IM_APPEARANCE_SCROLL_PAGE  0xFFFFFFFFu

/* Complete system appearance and user settings snapshot read at startup and on live OS changes. */
typedef struct im_appearance {
    im_palette palette;        /* theme (Light, Dark, Contrast), 7 accent shades, and 8 system colors */
    bool transparency_enabled; /* user transparency effects preference */
    bool accent_title_bars;    /* use the system accent on active captions outside high contrast */
    uint32_t text_scale_percent; /* Ease of Access text scale factor in percent, clamped to [100, 225] */
    bool reduced_animation;    /* true when client-area animations are disabled */
    uint32_t caret_blink_ms;   /* caret blink period in ms; 0 or IM_APPEARANCE_CARET_STEADY means steady */
    uint32_t double_click_ms;  /* maximum interval in ms between clicks of a double-click */
    uint32_t scroll_lines;     /* wheel scroll lines per detent; 0 = off, IM_APPEARANCE_SCROLL_PAGE = page */
} im_appearance;

/* Fill out with deterministic host-independent defaults (Dark theme, 100% text, animations on, 530ms caret, 500ms dblclick, 3 lines). */
void im_appearance_defaults(im_appearance *out);

/* Return true when a and b have identical palette and user-setting fields. */
bool im_appearance_equal(const im_appearance *a, const im_appearance *b);

/* Scale a 16.16 fixed-point text size by text_scale_percent (clamped to [100, 225]).
   Returns 0 when base_size <= 0. Single canonical integer round-to-nearest implementation. */
im_fixed im_scale_text_size(im_fixed base_size, uint32_t text_scale_percent);

/* One WinUI Fluent type ramp style: size and line height in 16.16 DIPs, weight 100..900. */
typedef struct im_type_ramp_style {
    const char *name;
    im_fixed font_size;
    im_fixed line_height;
    uint16_t font_weight;
    uint8_t trim_side_bearings;
} im_type_ramp_style;

/* The theme data, generated from WinUI. Use im_brush_over, im_value and im_type_ramp. */
extern const im_brush im_theme_brushes[3][IM_BRUSH_COUNT];
extern const im_stop im_theme_stops[];
extern const int32_t im_theme_values[3][IM_VALUE_COUNT][4];
extern const im_type_ramp_style im_theme_type_ramp[IM_TYPE_RAMP_COUNT];

/* The colour of a brush at y pixels below the top of a shape; y and height are
   16.16, and scale is 16.16 with 1.0 at 96 DPI. */
uint32_t im_brush_over(const im_palette *palette, enum im_brush_id id, int64_t y, int64_t height, im_fixed scale);

/* One number, or the left, top, right, bottom of a thickness or the four corners of a radius. */
static inline const im_fixed *im_value(const im_palette *palette, enum im_value_id id) {
    return im_theme_values[palette->theme][id];
}

/* Return one of the 8 WinUI Fluent type ramp styles (Caption through Display). */
static inline const im_type_ramp_style *im_type_ramp(enum im_type_ramp_id id) {
    return (id < IM_TYPE_RAMP_COUNT) ? &im_theme_type_ramp[id] : &im_theme_type_ramp[IM_TYPE_BODY];
}

#ifdef __cplusplus
}
#endif
