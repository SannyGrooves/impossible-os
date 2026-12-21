#include "theme.h"

static uint32_t stop_color(const im_palette *palette, const im_stop *stop) {
    uint32_t argb = stop->slot < 0 ? stop->argb : palette->slot[stop->slot];
    uint32_t alpha = (uint32_t)(((uint64_t)(argb >> 24) * (uint32_t)stop->opacity + IM_ONE / 2) >> 16);
    return alpha << 24 | (argb & 0xFFFFFF);
}

static uint32_t mix(uint32_t a, uint32_t b, im_fixed part) {
    uint32_t out = 0;
    for (int shift = 0; shift < 32; shift += 8) {
        int from = (int)(a >> shift & 255), to = (int)(b >> shift & 255);
        out |= (uint32_t)(((int64_t)from * (IM_ONE - part) + (int64_t)to * part + IM_ONE / 2) >> 16) << shift;
    }
    return out;
}

uint32_t im_brush_over(const im_palette *palette, enum im_brush_id id, int64_t y, int64_t height, im_fixed scale) {
    const im_brush *brush = &im_theme_brushes[palette->theme][id];
    const im_stop *stop = &im_theme_stops[brush->first];
    if (brush->kind == IM_SOLID || brush->count == 1) return stop_color(palette, stop);
    bool relative = brush->kind == IM_GRADIENT_RELATIVE || brush->kind == IM_GRADIENT_RELATIVE_FLIPPED;
    if (brush->kind == IM_GRADIENT_FLIPPED || brush->kind == IM_GRADIENT_RELATIVE_FLIPPED) y = height - y;
    int64_t length = relative ? ((int64_t)brush->end * height) >> 16 : ((int64_t)brush->end * scale) >> 16;
    if (length <= 0) return stop_color(palette, stop + brush->count - 1);
    int64_t place = y * IM_ONE / length;
    if (place <= stop[0].offset) return stop_color(palette, stop);
    for (int i = 1; i < brush->count; i++) {
        if (place > stop[i].offset) continue;
        int64_t span = stop[i].offset - stop[i - 1].offset;
        im_fixed part = span ? (im_fixed)((place - stop[i - 1].offset) * IM_ONE / span) : IM_ONE;
        return mix(stop_color(palette, stop + i - 1), stop_color(palette, stop + i), part);
    }
    return stop_color(palette, stop + brush->count - 1);
}

void im_appearance_defaults(im_appearance *out) {
    if (!out) return;
    out->palette.theme = IM_DARK;
    for (int i = 0; i < IM_SLOT_COUNT; i++) {
        out->palette.slot[i] = 0u;
    }
    /* Standard Windows 11 default blue (#0078D4) accent family (keeps theme.c independent of accent.c). */
    out->palette.slot[IM_SLOT_ACCENT_COLOR_LIGHT_3] = 0xFF99EBFFu;
    out->palette.slot[IM_SLOT_ACCENT_COLOR_LIGHT_2] = 0xFF60CDFFu;
    out->palette.slot[IM_SLOT_ACCENT_COLOR_LIGHT_1] = 0xFF0091F8u;
    out->palette.slot[IM_SLOT_ACCENT]               = 0xFF0078D4u;
    out->palette.slot[IM_SLOT_ACCENT_COLOR_DARK_1]  = 0xFF0067C0u;
    out->palette.slot[IM_SLOT_ACCENT_COLOR_DARK_2]  = 0xFF003E92u;
    out->palette.slot[IM_SLOT_ACCENT_COLOR_DARK_3]  = 0xFF001A68u;
    out->palette.slot[IM_SLOT_COLOR_WINDOW_TEXT]    = 0xFFFFFFFFu;
    out->palette.slot[IM_SLOT_COLOR_WINDOW]         = 0xFF202020u;
    out->palette.slot[IM_SLOT_COLOR_BUTTON_FACE]    = 0xFF202020u;
    out->palette.slot[IM_SLOT_COLOR_BUTTON_TEXT]    = 0xFFFFFFFFu;
    out->palette.slot[IM_SLOT_COLOR_HIGHLIGHT]      = 0xFF0078D4u;
    out->palette.slot[IM_SLOT_COLOR_HIGHLIGHT_TEXT] = 0xFFFFFFFFu;
    out->palette.slot[IM_SLOT_COLOR_HOTLIGHT]       = 0xFF60CDFFu;
    out->palette.slot[IM_SLOT_COLOR_GRAY_TEXT]      = 0xFFA6A6A6u;
    out->palette.slot[IM_SLOT_COLOR_DISABLED_TEXT]  = 0xFFA6A6A6u;
    out->palette.slot[IM_SLOT_COLOR_CONTROL_ACCENT] = 0xFF0078D4u;
    out->transparency_enabled = true;
    out->accent_title_bars = false;
    out->text_scale_percent = IM_APPEARANCE_TEXT_SCALE_MIN;
    out->reduced_animation = false;
    out->caret_blink_ms = IM_APPEARANCE_DEFAULT_CARET_BLINK_MS;
    out->double_click_ms = IM_APPEARANCE_DEFAULT_DOUBLE_CLICK_MS;
    out->scroll_lines = IM_APPEARANCE_DEFAULT_SCROLL_LINES;
}

bool im_appearance_equal(const im_appearance *a, const im_appearance *b) {
    if (!a || !b) return false;
    if (a->palette.theme != b->palette.theme) return false;
    for (int i = 0; i < IM_SLOT_COUNT; i++) {
        if (a->palette.slot[i] != b->palette.slot[i]) return false;
    }
    return a->transparency_enabled == b->transparency_enabled &&
           a->accent_title_bars == b->accent_title_bars &&
           a->text_scale_percent == b->text_scale_percent &&
           a->reduced_animation == b->reduced_animation &&
           a->caret_blink_ms == b->caret_blink_ms &&
           a->double_click_ms == b->double_click_ms &&
           a->scroll_lines == b->scroll_lines;
}

im_fixed im_scale_text_size(im_fixed base_size, uint32_t text_scale_percent) {
    if (base_size <= 0) return 0;
    uint32_t pct = text_scale_percent;
    if (pct < IM_APPEARANCE_TEXT_SCALE_MIN) pct = IM_APPEARANCE_TEXT_SCALE_MIN;
    if (pct > IM_APPEARANCE_TEXT_SCALE_MAX) pct = IM_APPEARANCE_TEXT_SCALE_MAX;
    if (pct == 100u) return base_size;
    int64_t scaled = ((int64_t)base_size * (int64_t)pct + 50) / 100;
    if (scaled > INT32_MAX) return INT32_MAX;
    if (scaled < 1) return 1;
    return (im_fixed)scaled;
}
