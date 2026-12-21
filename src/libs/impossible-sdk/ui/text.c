/* Impossible UI: single-style fixed-point UTF-8 text layout wrapper over ui/paragraph.c. Portable. */
#include "text.h"
#include "font_variable.h"
#include "paragraph.h"
#include "theme.h"

static void zero_bytes(void *p, size_t n) {
    uint8_t *b = (uint8_t *)p;
    for (size_t i = 0; i < n; ++i) b[i] = 0;
}

static im_fixed clamp_fx(int64_t v) {
    if (v > INT32_MAX) return INT32_MAX;
    if (v < INT32_MIN) return INT32_MIN;
    return (im_fixed)v;
}

/* WHATWG / Unicode maximal subpart UTF-8 decoder: invalid bytes emit U+FFFD and consume
   only the invalid prefix so any immediately following valid byte sequence survives. */
size_t im_utf8_decode(const char *src, size_t len, uint32_t *out_cp) {
    if (!src || len == 0) {
        if (out_cp) *out_cp = 0xFFFDu;
        return 0;
    }
    uint8_t b0 = (uint8_t)src[0];
    if (b0 < 0x80u) {
        if (out_cp) *out_cp = b0;
        return 1u;
    }
    if (b0 >= 0xC2u && b0 <= 0xDFu) {
        if (len >= 2u) {
            uint8_t b1 = (uint8_t)src[1];
            if ((b1 & 0xC0u) == 0x80u) {
                if (out_cp) *out_cp = (((uint32_t)b0 & 0x1Fu) << 6) | ((uint32_t)b1 & 0x3Fu);
                return 2u;
            }
        }
        if (out_cp) *out_cp = 0xFFFDu;
        return 1u;
    }
    if (b0 >= 0xE0u && b0 <= 0xEFu) {
        uint8_t lo = (b0 == 0xE0u) ? 0xA0u : 0x80u;
        uint8_t hi = (b0 == 0xEDu) ? 0x9Fu : 0xBFu;
        if (len >= 2u) {
            uint8_t b1 = (uint8_t)src[1];
            if (b1 >= lo && b1 <= hi) {
                if (len >= 3u) {
                    uint8_t b2 = (uint8_t)src[2];
                    if ((b2 & 0xC0u) == 0x80u) {
                        if (out_cp) {
                            *out_cp = (((uint32_t)b0 & 0x0Fu) << 12) |
                                      (((uint32_t)b1 & 0x3Fu) << 6) |
                                      ((uint32_t)b2 & 0x3Fu);
                        }
                        return 3u;
                    }
                }
                if (out_cp) *out_cp = 0xFFFDu;
                return 2u;
            }
        }
        if (out_cp) *out_cp = 0xFFFDu;
        return 1u;
    }
    if (b0 >= 0xF0u && b0 <= 0xF4u) {
        uint8_t lo = (b0 == 0xF0u) ? 0x90u : 0x80u;
        uint8_t hi = (b0 == 0xF4u) ? 0x8Fu : 0xBFu;
        if (len >= 2u) {
            uint8_t b1 = (uint8_t)src[1];
            if (b1 >= lo && b1 <= hi) {
                if (len >= 3u) {
                    uint8_t b2 = (uint8_t)src[2];
                    if ((b2 & 0xC0u) == 0x80u) {
                        if (len >= 4u) {
                            uint8_t b3 = (uint8_t)src[3];
                            if ((b3 & 0xC0u) == 0x80u) {
                                if (out_cp) {
                                    *out_cp = (((uint32_t)b0 & 0x07u) << 18) |
                                              (((uint32_t)b1 & 0x3Fu) << 12) |
                                              (((uint32_t)b2 & 0x3Fu) << 6) |
                                              ((uint32_t)b3 & 0x3Fu);
                                }
                                return 4u;
                            }
                        }
                        if (out_cp) *out_cp = 0xFFFDu;
                        return 3u;
                    }
                }
                if (out_cp) *out_cp = 0xFFFDu;
                return 2u;
            }
        }
        if (out_cp) *out_cp = 0xFFFDu;
        return 1u;
    }
    if (out_cp) *out_cp = 0xFFFDu;
    return 1u;
}

bool im_text_layout_build(im_text_layout *layout, im_allocator alloc,
                          const char *utf8, size_t utf8_len, const im_text_style *style) {
    if (!layout) return false;
    zero_bytes(layout, sizeof(*layout));
    if (!style || !style->font || !style->font->data || style->font_size <= 0) return false;
    if (!alloc.alloc || !alloc.realloc || !alloc.free) return false;
    if (!utf8 && utf8_len > 0) return false;
    if (utf8_len > (size_t)(UINT32_MAX - 1u)) return false;

    im_para_run run;
    zero_bytes(&run, sizeof(run));
    run.byte_start = 0;
    run.byte_end = (uint32_t)utf8_len;
    run.font = style->font;
    run.font_size = style->font_size;
    run.color = style->color;
    run.kerning = style->kerning;
    run.letter_spacing = style->letter_spacing;
    run.features = style->features;
    run.feature_count = style->feature_count;
    run.script_tag = style->script_tag;
    run.lang_tag = style->lang_tag;
    run.fallback = style->fallback;

    im_para_style ps;
    zero_bytes(&ps, sizeof(ps));
    ps.max_width = style->max_width;
    ps.line_height = style->line_height;
    ps.align = (im_para_align)style->align;
    ps.wrap = (im_para_wrap)style->wrap;
    ps.trim = IM_PARA_TRIM_NONE;
    ps.whitespace = IM_PARA_WS_PRESERVE;
    ps.base_dir = style->base_dir;

    im_paragraph para;
    if (!im_paragraph_build(&para, alloc, utf8, utf8_len, &run, 1u, &ps)) {
        return false;
    }

    im_text_line *lines = NULL;
    im_text_glyph *glyphs = NULL;
    if (para.line_count > 0) {
        lines = (im_text_line *)alloc.alloc(alloc.ctx, (size_t)para.line_count * sizeof(im_text_line));
        if (!lines) {
            im_paragraph_destroy(&para);
            return false;
        }
    }
    if (para.glyph_count > 0) {
        glyphs = (im_text_glyph *)alloc.alloc(alloc.ctx, (size_t)para.glyph_count * sizeof(im_text_glyph));
        if (!glyphs) {
            if (lines) alloc.free(alloc.ctx, lines, (size_t)para.line_count * sizeof(im_text_line));
            im_paragraph_destroy(&para);
            return false;
        }
    }

    for (uint32_t i = 0; i < para.line_count; ++i) {
        const im_para_line *pl = &para.lines[i];
        lines[i].byte_start = pl->byte_start;
        lines[i].byte_end = pl->byte_end;
        lines[i].glyph_start = pl->glyph_start;
        lines[i].glyph_count = pl->glyph_count;
        lines[i].x = clamp_fx(pl->x);
        lines[i].y = clamp_fx(pl->y);
        lines[i].width = clamp_fx(pl->width);
        lines[i].full_width = clamp_fx(pl->full_width);
        lines[i].height = pl->height;
        lines[i].baseline = pl->baseline;
    }
    for (uint32_t i = 0; i < para.glyph_count; ++i) {
        const im_para_glyph *pg = &para.glyphs[i];
        glyphs[i].glyph_id = pg->glyph_id;
        glyphs[i].ligature_components = pg->ligature_components;
        glyphs[i].byte_offset = pg->byte_offset;
        glyphs[i].byte_len = pg->byte_len;
        glyphs[i].x = clamp_fx(pg->x);
        glyphs[i].y = clamp_fx(pg->y);
        glyphs[i].x_offset = pg->x_offset;
        glyphs[i].y_offset = pg->y_offset;
        glyphs[i].advance = pg->advance;
        glyphs[i].nominal_adv = pg->nominal_adv;
        glyphs[i].font = pg->font;
        glyphs[i].missing_cp = pg->missing_cp;
    }

    layout->alloc = alloc;
    layout->lines = lines;
    layout->line_count = para.line_count;
    layout->line_cap = para.line_count;
    layout->glyphs = glyphs;
    layout->glyph_count = para.glyph_count;
    layout->glyph_cap = para.glyph_count;
    layout->width = clamp_fx(para.width);
    layout->height = clamp_fx(para.height);

    im_paragraph_destroy(&para);
    return true;
}

void im_text_layout_destroy(im_text_layout *layout) {
    if (!layout) return;
    if (layout->alloc.free) {
        if (layout->lines) layout->alloc.free(layout->alloc.ctx, layout->lines, (size_t)layout->line_cap * sizeof(im_text_line));
        if (layout->glyphs) layout->alloc.free(layout->alloc.ctx, layout->glyphs, (size_t)layout->glyph_cap * sizeof(im_text_glyph));
    }
    zero_bytes(layout, sizeof(*layout));
}

bool im_text_layout_measure(im_allocator alloc, const char *utf8, size_t utf8_len,
                            const im_text_style *style, im_fixed *out_width, im_fixed *out_height) {
    im_text_layout tmp;
    if (!im_text_layout_build(&tmp, alloc, utf8, utf8_len, style)) return false;
    if (out_width) *out_width = tmp.width;
    if (out_height) *out_height = tmp.height;
    im_text_layout_destroy(&tmp);
    return true;
}

bool im_text_layout_draw(im_surface *surface, im_allocator alloc,
                         const im_text_layout *layout, const im_text_style *style,
                         im_fixed x, im_fixed y) {
    if (!surface || !layout || !style || !style->font) return false;
    const im_font *cached_src = NULL;
    im_font cached_var;
    const im_font *cached_use = NULL;
    for (uint32_t i = 0; i < layout->glyph_count; ++i) {
        const im_text_glyph *g = &layout->glyphs[i];
        im_fixed gx = clamp_fx((int64_t)x + (int64_t)g->x + (int64_t)g->x_offset);
        im_fixed gy = clamp_fx((int64_t)y + (int64_t)g->y - (int64_t)g->y_offset);
        if (g->missing_cp != 0u) {
            if (!im_fallback_draw_missing_glyph(surface, gx, gy, style->font_size, style->color, g->missing_cp)) {
                return false;
            }
            continue;
        }
        if (!g->font) {
            /* Suppressed non-rendering scalar or trailing scalar of an already-boxed uncovered cluster. */
            continue;
        }
        if (g->font != cached_src) {
            cached_src = g->font;
            cached_use = g->font;
            if (g->font->var_axis_count > 0u && !g->font->var_opsz_explicit && style->font_size > 0 &&
                im_font_has_axis(g->font, IM_FONT_AXIS_OPSZ)) {
                cached_var = *g->font;
                if (!im_font_set_optical_size(&cached_var, style->font_size)) return false;
                cached_use = &cached_var;
            }
        }
        if (!im_font_draw_glyph(surface, alloc, cached_use, g->glyph_id, gx, gy, style->font_size, style->color)) {
            return false;
        }
    }
    return true;
}

im_text_style im_text_style_scaled(const im_text_style *base, uint32_t text_scale_percent) {
    im_text_style out = {0};
    if (!base) return out;
    out = *base;
    out.font_size = im_scale_text_size(base->font_size, text_scale_percent);
    if (base->line_height > 0) {
        out.line_height = im_scale_text_size(base->line_height, text_scale_percent);
    }
    return out;
}


