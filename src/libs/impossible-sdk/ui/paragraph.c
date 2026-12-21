/* Impossible UI: multi-run fixed-point paragraph layout, alignment, trimming, decorations, and incremental edits. Portable. */
#include "paragraph.h"
#include "font_variable.h"
#include "gpos.h"
#include "breaks.h"
#include "fallback.h"
#include "theme.h"
#include "text.h"
#include "unicode.h"

static void zero_bytes(void *p, size_t n) {
    uint8_t *b = (uint8_t *)p;
    for (size_t i = 0; i < n; ++i) b[i] = 0;
}

static void copy_bytes(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0; i < n; ++i) d[i] = s[i];
}

static im_fixed sat_add_fx(im_fixed a, im_fixed b) {
    int64_t s = (int64_t)a + (int64_t)b;
    if (s > INT32_MAX) return INT32_MAX;
    if (s < INT32_MIN) return INT32_MIN;
    return (im_fixed)s;
}

static im_fixed clamp_fx(int64_t v) {
    if (v > INT32_MAX) return INT32_MAX;
    if (v < INT32_MIN) return INT32_MIN;
    return (im_fixed)v;
}

static bool is_trailing_space_cp(uint32_t cp) {
    return cp == 0x0020u || cp == 0x0009u || cp == 0x2000u || cp == 0x2001u ||
           cp == 0x2002u || cp == 0x2003u || cp == 0x2004u || cp == 0x2005u ||
           cp == 0x2006u || cp == 0x2008u || cp == 0x2009u || cp == 0x200Au ||
           cp == 0x3000u;
}

static bool is_ascii_ws(uint32_t cp) {
    return cp == 0x0020u || cp == 0x0009u || cp == 0x000Au || cp == 0x000Du;
}

/* Check whether byte_off lies on a UTF-8 scalar boundary in text[0..len-1]. */
static bool is_utf8_boundary(const char *text, uint32_t len, uint32_t byte_off) {
    if (byte_off == 0 || byte_off == len) return true;
    if (byte_off > len) return false;
    uint32_t off = 0;
    while (off < byte_off) {
        uint32_t cp = 0;
        size_t n = im_utf8_decode(text + off, (size_t)(len - off), &cp);
        if (n == 0) return false;
        off += (uint32_t)n;
    }
    return off == byte_off;
}

static bool validate_runs(const char *utf8, uint32_t utf8_len,
                          const im_para_run *runs, uint32_t run_count) {
    if (!runs || run_count == 0) return false;
    uint32_t scan_off = 0;
    for (uint32_t i = 0; i < run_count; ++i) {
        if (!runs[i].font || !runs[i].font->data || runs[i].font_size <= 0) return false;
        if (runs[i].feature_count > 0u && !runs[i].features) return false;
        if (runs[i].byte_start > runs[i].byte_end || runs[i].byte_end > utf8_len) return false;
        if (i == 0) {
            if (runs[i].byte_start != 0) return false;
        } else {
            if (runs[i].byte_start != runs[i - 1u].byte_end) return false;
        }
        if (utf8_len > 0) {
            while (scan_off < runs[i].byte_start) {
                uint32_t cp = 0;
                size_t n = im_utf8_decode(utf8 + scan_off, (size_t)(utf8_len - scan_off), &cp);
                if (n == 0) return false;
                scan_off += (uint32_t)n;
            }
            if (scan_off != runs[i].byte_start) return false;
        }
    }
    if (runs[run_count - 1u].byte_end != utf8_len) return false;
    return true;
}

static bool validate_style(const im_para_style *style) {
    if (!style) return false;
    if (!im_bidi_is_valid_base_dir(style->base_dir)) return false;
    if (style->tab_stop_count > 0) {
        if (!style->tab_stops) return false;
        for (uint32_t i = 0; i < style->tab_stop_count; ++i) {
            if (style->tab_stops[i] <= 0) return false;
            if (i > 0 && style->tab_stops[i] <= style->tab_stops[i - 1u]) return false;
        }
    }
    return true;
}

static bool para_resolve_var_font(const im_font *font, im_fixed font_size, im_font *scratch, const im_font **out_font) {
    *out_font = font;
    if (!font || font->var_axis_count == 0u || font->var_opsz_explicit || font_size <= 0) return true;
    if (!im_font_has_axis(font, IM_FONT_AXIS_OPSZ)) return true;
    *scratch = *font;
    if (!im_font_set_optical_size(scratch, font_size)) return false;
    *out_font = scratch;
    return true;
}

static im_fixed resolve_default_tab(const im_para_style *style, const im_para_run *run0) {
    if (style->default_tab_width > 0) return style->default_tab_width;
    im_font vf;
    const im_font *f0 = run0->font;
    (void)para_resolve_var_font(run0->font, run0->font_size, &vf, &f0);
    uint16_t sp_gid = im_font_glyph_index(f0, 0x0020u);
    im_glyph_metrics gm;
    im_fixed sp_adv = 0;
    if (im_font_glyph_metrics(f0, sp_gid, &gm) && gm.advance_width > 0) {
        sp_adv = im_font_scale_units(f0, (int32_t)gm.advance_width, run0->font_size);
    }
    if (sp_adv <= 0) sp_adv = run0->font_size / 2;
    if (sp_adv <= 0) sp_adv = IM_ONE;
    return clamp_fx((int64_t)sp_adv * 4);
}

static int64_t next_tab_stop(int64_t pen, const im_para_style *style, im_fixed def_tab) {
    for (uint32_t i = 0; i < style->tab_stop_count; ++i) {
        if ((int64_t)style->tab_stops[i] > pen) {
            return (int64_t)style->tab_stops[i];
        }
    }
    int64_t step = (def_tab > 0) ? (int64_t)def_tab : (int64_t)IM_ONE;
    if (pen < 0) return 0;
    return ((pen / step) + 1) * step;
}

static void free_run_features(im_allocator alloc, im_para_run *runs, uint32_t run_count) {
    if (!runs || !alloc.free) return;
    for (uint32_t i = 0; i < run_count; ++i) {
        if (runs[i].features && runs[i].feature_count > 0u) {
            alloc.free(alloc.ctx, (void *)runs[i].features,
                       (size_t)runs[i].feature_count * sizeof(im_opentype_feature));
        }
        runs[i].features = NULL;
        runs[i].feature_count = 0u;
    }
}

static bool clone_run_features(im_allocator alloc, im_para_run *runs, uint32_t run_count) {
    for (uint32_t i = 0; i < run_count; ++i) {
        if (runs[i].feature_count > 0u) {
            size_t sz = (size_t)runs[i].feature_count * sizeof(im_opentype_feature);
            im_opentype_feature *copy = (im_opentype_feature *)alloc.alloc(alloc.ctx, sz);
            if (!copy) {
                for (uint32_t j = 0; j < i; ++j) {
                    if (runs[j].features && runs[j].feature_count > 0u) {
                        alloc.free(alloc.ctx, (void *)runs[j].features,
                                   (size_t)runs[j].feature_count * sizeof(im_opentype_feature));
                    }
                    runs[j].features = NULL;
                    runs[j].feature_count = 0u;
                }
                for (uint32_t j = i; j < run_count; ++j) {
                    runs[j].features = NULL;
                    runs[j].feature_count = 0u;
                }
                return false;
            }
            copy_bytes(copy, runs[i].features, sz);
            runs[i].features = copy;
        } else {
            runs[i].features = NULL;
        }
    }
    return true;
}

static uint32_t find_run_for_byte(const im_para_run *runs, uint32_t run_count, uint32_t byte_off) {
    uint32_t lo = 0, hi = run_count;
    while (lo + 1u < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if (runs[mid].byte_start <= byte_off) lo = mid;
        else hi = mid;
    }
    while (lo + 1u < run_count && runs[lo].byte_end <= byte_off) ++lo;
    return lo;
}

typedef struct span_item {
    uint32_t cp;
    uint32_t run_idx;
    uint32_t byte_off;
    uint32_t byte_len;
    uint16_t glyph_id;
    uint16_t ligature_components;
    uint16_t ligature_id;
    uint16_t ligature_component;
    im_fixed nominal_adv;
    im_fixed gpos_x_advance;
    im_fixed x_offset;
    im_fixed y_offset;
    const im_font *font;
    uint32_t missing_cp;
    bool is_suppressed;
    bool is_attached_mark;
    bool gpos_positioned;
    bool is_bidi_ctrl;
    uint8_t bidi_level;
    uint8_t para_base_level;
} span_item;

/* Growable vectors backed by caller allocator. */
typedef struct block_vec {
    im_allocator alloc;
    im_para_block *data;
    uint32_t count;
    uint32_t cap;
} block_vec;

typedef struct line_vec {
    im_allocator alloc;
    im_para_line *data;
    uint32_t count;
    uint32_t cap;
} line_vec;

typedef struct glyph_vec {
    im_allocator alloc;
    im_para_glyph *data;
    uint32_t count;
    uint32_t cap;
} glyph_vec;

typedef struct decor_vec {
    im_allocator alloc;
    im_para_decor_rect *data;
    uint32_t count;
    uint32_t cap;
} decor_vec;

static bool block_vec_push(block_vec *v, im_para_block b) {
    if (v->count == v->cap) {
        uint32_t ncap = v->cap ? v->cap * 2u : 8u;
        im_para_block *nd = (im_para_block *)v->alloc.realloc(
            v->alloc.ctx, v->data,
            (size_t)v->cap * sizeof(im_para_block),
            (size_t)ncap * sizeof(im_para_block));
        if (!nd) return false;
        v->data = nd;
        v->cap = ncap;
    }
    v->data[v->count++] = b;
    return true;
}

static bool line_vec_push(line_vec *v, im_para_line ln) {
    if (v->count == v->cap) {
        uint32_t ncap = v->cap ? v->cap * 2u : 8u;
        im_para_line *nd = (im_para_line *)v->alloc.realloc(
            v->alloc.ctx, v->data,
            (size_t)v->cap * sizeof(im_para_line),
            (size_t)ncap * sizeof(im_para_line));
        if (!nd) return false;
        v->data = nd;
        v->cap = ncap;
    }
    v->data[v->count++] = ln;
    return true;
}

static bool glyph_vec_push(glyph_vec *v, im_para_glyph g) {
    if (v->count == v->cap) {
        uint32_t ncap = v->cap ? v->cap * 2u : 32u;
        im_para_glyph *nd = (im_para_glyph *)v->alloc.realloc(
            v->alloc.ctx, v->data,
            (size_t)v->cap * sizeof(im_para_glyph),
            (size_t)ncap * sizeof(im_para_glyph));
        if (!nd) return false;
        v->data = nd;
        v->cap = ncap;
    }
    v->data[v->count++] = g;
    return true;
}

static bool decor_vec_push(decor_vec *v, im_para_decor_rect d) {
    if (v->count == v->cap) {
        uint32_t ncap = v->cap ? v->cap * 2u : 16u;
        im_para_decor_rect *nd = (im_para_decor_rect *)v->alloc.realloc(
            v->alloc.ctx, v->data,
            (size_t)v->cap * sizeof(im_para_decor_rect),
            (size_t)ncap * sizeof(im_para_decor_rect));
        if (!nd) return false;
        v->data = nd;
        v->cap = ncap;
    }
    v->data[v->count++] = d;
    return true;
}

static void free_vecs(block_vec *bv, line_vec *lv, glyph_vec *gv, decor_vec *dv) {
    if (bv && bv->data) bv->alloc.free(bv->alloc.ctx, bv->data, (size_t)bv->cap * sizeof(im_para_block));
    if (lv && lv->data) lv->alloc.free(lv->alloc.ctx, lv->data, (size_t)lv->cap * sizeof(im_para_line));
    if (gv && gv->data) gv->alloc.free(gv->alloc.ctx, gv->data, (size_t)gv->cap * sizeof(im_para_glyph));
    if (dv && dv->data) dv->alloc.free(dv->alloc.ctx, dv->data, (size_t)dv->cap * sizeof(im_para_decor_rect));
}

/* Compute pair kerning between adjacent items; splits shaping when resolved font, font_size, or bidi level differs. */
static im_fixed pair_kern(const span_item *a, const span_item *b, const im_para_run *runs) {
    if (a->cp == 0x00ADu || b->cp == 0x00ADu || a->cp == 0x0009u || b->cp == 0x0009u) return 0;
    if (a->is_bidi_ctrl || b->is_bidi_ctrl || a->bidi_level != b->bidi_level) return 0;
    const im_para_run *ra = &runs[a->run_idx];
    const im_para_run *rb = &runs[b->run_idx];
    if (!ra->kerning || !rb->kerning) return 0;
    const im_font *fa = a->font;
    const im_font *fb = b->font;
    if (!fa || !fb || fa != fb || ra->font_size != rb->font_size) return 0;
    int32_t k = im_font_kerning(fa, a->glyph_id, b->glyph_id);
    return (k != 0) ? im_font_scale_units(fa, k, ra->font_size) : 0;
}

/* Single authoritative step-advance helper combining nominal advance, pair kerning, and inter-glyph
   letter_spacing. Clamped at >= 0 so extreme negative tracking never produces backward pen progression
   or inverted line widths / caret rects. */
static int64_t glyph_step_advance(const span_item *a, const span_item *next_or_null,
                                  const im_para_run *runs) {
    if (a->is_suppressed || a->is_bidi_ctrl) return 0;
    int64_t adv = (int64_t)a->nominal_adv;
    if (a->gpos_positioned) {
        adv += (int64_t)a->gpos_x_advance;
    }
    if (next_or_null && !next_or_null->is_bidi_ctrl && next_or_null->bidi_level == a->bidi_level) {
        if (!a->gpos_positioned && !next_or_null->gpos_positioned) {
            adv += (int64_t)pair_kern(a, next_or_null, runs);
        }
        if (next_or_null->cp != 0x0009u && next_or_null->cp != 0x00ADu &&
            !next_or_null->is_suppressed && !next_or_null->is_attached_mark) {
            adv += (int64_t)runs[a->run_idx].letter_spacing;
        }
    }
    if (adv < 0) adv = 0;
    if (adv > INT32_MAX) adv = INT32_MAX;
    return adv;
}

/* Incremental delta added to the previous visible glyph when appending cur immediately after prev. */
static int64_t inter_glyph_delta(const span_item *prev, const span_item *cur,
                                 const im_para_run *runs) {
    return glyph_step_advance(prev, cur, runs) - glyph_step_advance(prev, NULL, runs);
}

/* Return the next non-soft-hyphen item in items[i+1..end), or NULL if none. */
static const span_item *next_non_shy(const span_item *items, uint32_t i, uint32_t end) {
    for (uint32_t k = i + 1u; k < end; ++k) {
        if (items[k].cp != 0x00ADu) return &items[k];
    }
    return NULL;
}

static void font_line_metrics(const im_font *font, im_fixed font_size, im_fixed *out_asc, im_fixed *out_below) {
    im_font_metrics fm = im_font_get_metrics(font);
    im_fixed asc = im_font_scale_units(font, fm.ascent, font_size);
    im_fixed below = im_font_scale_units(font, -(int32_t)fm.descent + (int32_t)fm.line_gap, font_size);
    if ((int64_t)asc + (int64_t)below <= 0) {
        asc = font_size;
        below = 0;
    }
    *out_asc = asc;
    *out_below = below;
}

static void run_line_metrics(const im_para_run *r, im_fixed *out_asc, im_fixed *out_below) {
    font_line_metrics(r->font, r->font_size, out_asc, out_below);
}

static void compute_line_box(const span_item *items, uint32_t start, uint32_t end,
                             const im_para_run *runs, uint32_t fallback_run,
                             const im_para_style *style,
                             im_fixed *out_height, im_fixed *out_baseline) {
    im_fixed max_asc = 0, max_below = 0;
    if (start == end) {
        run_line_metrics(&runs[fallback_run], &max_asc, &max_below);
    } else {
        bool any_active = false;
        for (uint32_t i = start; i < end; ++i) {
            if (items[i].is_suppressed) continue;
            im_fixed a = 0, b = 0;
            const im_para_run *ri = &runs[items[i].run_idx];
            const im_font *f = items[i].font ? items[i].font : ri->font;
            font_line_metrics(f, ri->font_size, &a, &b);
            if (!any_active || a > max_asc) max_asc = a;
            if (!any_active || b > max_below) max_below = b;
            any_active = true;
        }
        if (!any_active) {
            run_line_metrics(&runs[fallback_run], &max_asc, &max_below);
        }
    }
    im_fixed nat_h = sat_add_fx(max_asc, max_below);
    if (nat_h <= 0) nat_h = runs[fallback_run].font_size;
    *out_baseline = max_asc;
    *out_height = (style->line_height > 0) ? style->line_height : nat_h;
}

/* Measure visible and full width of items[start..end), honouring tab stops, kerning, and letter_spacing. */
static void measure_range(const span_item *items, uint32_t start, uint32_t end,
                          const im_para_run *runs, const im_para_style *style, im_fixed def_tab,
                          int64_t *out_visible, int64_t *out_full) {
    uint32_t vis_end = end;
    while (vis_end > start && is_trailing_space_cp(items[vis_end - 1u].cp)) {
        --vis_end;
    }
    int64_t pen = 0;
    int64_t vis_w = 0;
    for (uint32_t i = start; i < end; ++i) {
        if (items[i].cp == 0x00ADu) continue;
        int64_t adv = 0;
        if (items[i].cp == 0x0009u) {
            int64_t ns = next_tab_stop(pen, style, def_tab);
            adv = ns - pen;
        } else {
            const span_item *nxt = next_non_shy(items, i, end);
            adv = glyph_step_advance(&items[i], nxt, runs);
        }
        if (i < vis_end) {
            int64_t vadv = (items[i].cp == 0x0009u)
                ? adv
                : glyph_step_advance(&items[i], next_non_shy(items, i, vis_end), runs);
            vis_w = pen + vadv;
        }
        pen += adv;
    }
    if (vis_w < 0) vis_w = 0;
    if (pen < 0) pen = 0;
    *out_visible = vis_w;
    *out_full = pen;
}

/* Compute ellipsis glyph IDs (1x U+2026 or 3x '.') and total width for a run. */
static uint32_t ellipsis_glyphs(const im_para_run *run, uint16_t out_gids[3],
                                im_fixed out_advs[3], im_fixed *out_total_w) {
    im_font vf;
    const im_font *rf = run->font;
    (void)para_resolve_var_font(run->font, run->font_size, &vf, &rf);
    uint16_t ell = im_font_glyph_index(rf, 0x2026u);
    im_glyph_metrics gm;
    if (ell != 0 && im_font_glyph_metrics(rf, ell, &gm)) {
        out_gids[0] = ell;
        out_advs[0] = im_font_scale_units(rf, (int32_t)gm.advance_width, run->font_size);
        *out_total_w = out_advs[0];
        return 1u;
    }
    uint16_t dot = im_font_glyph_index(rf, (uint32_t)'.');
    im_fixed dot_adv = 0;
    if (im_font_glyph_metrics(rf, dot, &gm)) {
        dot_adv = im_font_scale_units(rf, (int32_t)gm.advance_width, run->font_size);
    }
    for (uint32_t i = 0; i < 3u; ++i) {
        out_gids[i] = dot;
        out_advs[i] = dot_adv;
    }
    *out_total_w = clamp_fx((int64_t)dot_adv * 3);
    return 3u;
}

/* Resolve UAX #9 paragraph levels over [src, src+len), normalizing ASCII whitespace when collapse is active. */
static bool resolve_para_bidi_normalized(im_allocator alloc, const char *src, size_t len,
                                         bool collapse, im_bidi_base_dir base_dir, im_bidi_para *out) {
    if (!collapse || len == 0u) {
        return im_bidi_para_resolve(alloc, src, len, base_dir, out);
    }
    char *norm = (char *)alloc.alloc(alloc.ctx, len);
    if (!norm) return false;
    for (size_t k = 0u; k < len; ++k) {
        char ch = src[k];
        norm[k] = (ch == '\n' || ch == '\r' || ch == '\t') ? ' ' : ch;
    }
    bool ok = im_bidi_para_resolve(alloc, norm, len, base_dir, out);
    alloc.free(alloc.ctx, norm, len);
    return ok;
}

/* Reorder glyphs on a finalized line per UAX #9 L1/L2 (keeping para->glyphs in logical order)
   and optionally return the visual glyph index permutation for decoration emission. */
static bool reorder_line_glyphs(im_allocator alloc, const char *text, size_t text_len,
                                im_para_line *ln, im_para_glyph *glyphs,
                                uint32_t **out_vis_order, uint32_t *out_vis_cap) {
    *out_vis_order = NULL;
    *out_vis_cap = 0;
    uint32_t n = ln->glyph_count;
    if (n == 0u) return true;

    bool any_bidi = (ln->base_level != 0u);
    for (uint32_t i = 0; i < n && !any_bidi; ++i) {
        if (glyphs[ln->glyph_start + i].bidi_level != 0u) any_bidi = true;
    }
    if (!any_bidi) return true;

    uint32_t *cl_start = (uint32_t *)alloc.alloc(alloc.ctx, (size_t)n * sizeof(uint32_t));
    uint32_t *cl_end = (uint32_t *)alloc.alloc(alloc.ctx, (size_t)n * sizeof(uint32_t));
    uint32_t *cl_cp = (uint32_t *)alloc.alloc(alloc.ctx, (size_t)n * sizeof(uint32_t));
    uint8_t *cl_lvl = (uint8_t *)alloc.alloc(alloc.ctx, (size_t)n * sizeof(uint8_t));
    uint8_t *post_lvl = (uint8_t *)alloc.alloc(alloc.ctx, (size_t)n * sizeof(uint8_t));
    size_t *vis_cl = (size_t *)alloc.alloc(alloc.ctx, (size_t)n * sizeof(size_t));
    uint32_t *vis_order = (uint32_t *)alloc.alloc(alloc.ctx, (size_t)n * sizeof(uint32_t));
    if (!cl_start || !cl_end || !cl_cp || !cl_lvl || !post_lvl || !vis_cl || !vis_order) {
        if (cl_start) alloc.free(alloc.ctx, cl_start, (size_t)n * sizeof(uint32_t));
        if (cl_end) alloc.free(alloc.ctx, cl_end, (size_t)n * sizeof(uint32_t));
        if (cl_cp) alloc.free(alloc.ctx, cl_cp, (size_t)n * sizeof(uint32_t));
        if (cl_lvl) alloc.free(alloc.ctx, cl_lvl, (size_t)n * sizeof(uint8_t));
        if (post_lvl) alloc.free(alloc.ctx, post_lvl, (size_t)n * sizeof(uint8_t));
        if (vis_cl) alloc.free(alloc.ctx, vis_cl, (size_t)n * sizeof(size_t));
        if (vis_order) alloc.free(alloc.ctx, vis_order, (size_t)n * sizeof(uint32_t));
        return false;
    }

    uint32_t cc = 0u;
    uint32_t i = 0u;
    while (i < n) {
        const im_para_glyph *g0 = &glyphs[ln->glyph_start + i];
        uint32_t cs = i;
        uint32_t ce = i + 1u;
        if (g0->is_ellipsis) {
            while (ce < n && glyphs[ln->glyph_start + ce].is_ellipsis) ++ce;
        } else {
            size_t next_gr = (size_t)g0->byte_offset + (size_t)g0->byte_len;
            if (text && g0->byte_offset < text_len) {
                size_t line_lim = (ln->byte_end <= text_len && ln->byte_end > g0->byte_offset)
                    ? (size_t)ln->byte_end : text_len;
                size_t rem = line_lim - (size_t)g0->byte_offset;
                next_gr = (size_t)g0->byte_offset + im_breaks_next_grapheme(text + g0->byte_offset, rem, 0u);
            }
            while (ce < n) {
                const im_para_glyph *gc = &glyphs[ln->glyph_start + ce];
                if (gc->is_ellipsis || gc->bidi_level != g0->bidi_level) break;
                bool same_cluster = (gc->byte_offset == g0->byte_offset) ||
                                    ((size_t)gc->byte_offset < next_gr);
                if (!same_cluster) break;
                ++ce;
            }
        }
        uint32_t cp = 0xFFFDu;
        if (g0->is_ellipsis) {
            cp = 0x2026u;
        } else if (g0->is_space) {
            cp = 0x0020u;
        } else if (text && g0->byte_offset < text_len) {
            uint32_t dec = 0;
            if (im_utf8_decode(text + g0->byte_offset, text_len - (size_t)g0->byte_offset, &dec) > 0u) {
                cp = dec;
            }
        }
        cl_start[cc] = cs;
        cl_end[cc] = ce;
        cl_cp[cc] = cp;
        cl_lvl[cc] = g0->bidi_level;
        ++cc;
        i = ce;
    }

    bool ok = (im_unicode_bidi_reorder_line(cl_cp, cl_lvl, (size_t)cc, (int8_t)ln->base_level,
                                            0u, (size_t)cc, post_lvl, (size_t)cc,
                                            vis_cl, (size_t)cc) == IM_UNICODE_OK);
    if (ok) {
        for (uint32_t c = 0u; c < cc; ++c) {
            for (uint32_t gi = cl_start[c]; gi < cl_end[c]; ++gi) {
                glyphs[ln->glyph_start + gi].bidi_level = post_lvl[c];
            }
        }
        int64_t trailing_w = 0;
        if (!ln->trimmed && ln->base_level == 1u) {
            uint32_t c = cc;
            while (c > 0u && is_trailing_space_cp(cl_cp[c - 1u])) {
                --c;
                for (uint32_t gi = cl_start[c]; gi < cl_end[c]; ++gi) {
                    trailing_w += (int64_t)glyphs[ln->glyph_start + gi].advance;
                }
            }
        }
        int64_t pen = ln->x - trailing_w;
        uint32_t vo_i = 0u;
        for (uint32_t v = 0u; v < cc; ++v) {
            size_t c = vis_cl[v];
            for (uint32_t gi = cl_start[c]; gi < cl_end[c]; ++gi) {
                im_para_glyph *g = &glyphs[ln->glyph_start + gi];
                g->x = pen;
                pen += (int64_t)g->advance;
                vis_order[vo_i++] = gi;
            }
        }
    }

    alloc.free(alloc.ctx, cl_start, (size_t)n * sizeof(uint32_t));
    alloc.free(alloc.ctx, cl_end, (size_t)n * sizeof(uint32_t));
    alloc.free(alloc.ctx, cl_cp, (size_t)n * sizeof(uint32_t));
    alloc.free(alloc.ctx, cl_lvl, (size_t)n * sizeof(uint8_t));
    alloc.free(alloc.ctx, post_lvl, (size_t)n * sizeof(uint8_t));
    alloc.free(alloc.ctx, vis_cl, (size_t)n * sizeof(size_t));
    if (!ok) {
        alloc.free(alloc.ctx, vis_order, (size_t)n * sizeof(uint32_t));
        return false;
    }
    *out_vis_order = vis_order;
    *out_vis_cap = n;
    return true;
}

/* Emit decoration rectangles for a finalized line (after alignment, justification, and bidi visual reordering). */
static bool emit_line_decors(decor_vec *dvec, const im_para_line *ln, uint32_t line_idx,
                             const im_para_glyph *glyphs, const uint32_t *vis_order,
                             const im_para_run *runs) {
    uint32_t i = 0;
    while (i < ln->glyph_count) {
        uint32_t gi0 = vis_order ? vis_order[i] : i;
        uint32_t ridx = glyphs[ln->glyph_start + gi0].run_index;
        const im_para_run *r = &runs[ridx];
        uint32_t j = i + 1u;
        while (j < ln->glyph_count &&
               glyphs[ln->glyph_start + (vis_order ? vis_order[j] : j)].run_index == ridx) {
            ++j;
        }
        if (r->decorations != IM_PARA_DEC_NONE) {
            int64_t x0 = glyphs[ln->glyph_start + gi0].x;
            uint32_t gi1 = vis_order ? vis_order[j - 1u] : (j - 1u);
            const im_para_glyph *last_g = &glyphs[ln->glyph_start + gi1];
            int64_t x1 = last_g->x + (int64_t)last_g->advance;
            int64_t w = x1 - x0;
            if (w > 0) {
                im_font_metrics fm = im_font_get_metrics(r->font);
                int64_t baseline_y = ln->y + (int64_t)ln->baseline;
                if (r->decorations & IM_PARA_DEC_HIGHLIGHT) {
                    im_para_decor_rect d;
                    d.x = x0;
                    d.y = ln->y;
                    d.width = w;
                    d.height = ln->height;
                    d.color = r->highlight_color;
                    d.kind = IM_PARA_DECOR_HIGHLIGHT;
                    d.line_index = line_idx;
                    d.run_index = ridx;
                    if (!decor_vec_push(dvec, d)) return false;
                }
                if (r->decorations & IM_PARA_DEC_UNDERLINE) {
                    im_fixed u_pos = im_font_scale_units(r->font, fm.underline_position, r->font_size);
                    im_fixed u_thick = im_font_scale_units(r->font, fm.underline_thickness, r->font_size);
                    if (u_thick <= 0) u_thick = 1;
                    im_para_decor_rect d;
                    d.x = x0;
                    d.y = baseline_y - (int64_t)u_pos;
                    d.width = w;
                    d.height = u_thick;
                    d.color = r->color;
                    d.kind = IM_PARA_DECOR_UNDERLINE;
                    d.line_index = line_idx;
                    d.run_index = ridx;
                    if (!decor_vec_push(dvec, d)) return false;
                }
                if (r->decorations & IM_PARA_DEC_STRIKETHROUGH) {
                    im_fixed s_pos = im_font_scale_units(r->font, fm.strikeout_position, r->font_size);
                    im_fixed s_size = im_font_scale_units(r->font, fm.strikeout_size, r->font_size);
                    if (s_size <= 0) s_size = 1;
                    im_para_decor_rect d;
                    d.x = x0;
                    d.y = baseline_y - (int64_t)s_pos;
                    d.width = w;
                    d.height = s_size;
                    d.color = r->color;
                    d.kind = IM_PARA_DECOR_STRIKETHROUGH;
                    d.line_index = line_idx;
                    d.run_index = ridx;
                    if (!decor_vec_push(dvec, d)) return false;
                }
            }
        }
        i = j;
    }
    return true;
}

static bool emit_line(line_vec *lvec, glyph_vec *gvec,
                      const span_item *items, uint32_t start, uint32_t end,
                      uint32_t byte_start, uint32_t byte_end,
                      const im_para_run *runs, uint32_t fallback_run,
                      const im_para_style *style, im_fixed def_tab,
                      int64_t y, uint8_t base_level, bool hard_break_after, bool add_ellipsis,
                      uint32_t ell_run_idx, uint32_t ell_byte_off) {
    im_fixed line_h = 0, baseline = 0;
    compute_line_box(items, start, end, runs, fallback_run, style, &line_h, &baseline);
    if (add_ellipsis) {
        im_fixed ea = 0, eb = 0;
        run_line_metrics(&runs[ell_run_idx], &ea, &eb);
        if (ea > baseline) baseline = ea;
        if (style->line_height <= 0) {
            im_fixed eh = sat_add_fx(baseline, eb);
            if (eh > line_h) line_h = eh;
        }
    }

    int64_t vis_w = 0, full_w = 0;
    measure_range(items, start, end, runs, style, def_tab, &vis_w, &full_w);

    uint32_t gstart = gvec->count;
    int64_t pen = 0;
    for (uint32_t i = start; i < end; ++i) {
        if (items[i].cp == 0x00ADu) continue;
        im_fixed adv = 0;
        if (items[i].cp == 0x0009u) {
            int64_t ns = next_tab_stop(pen, style, def_tab);
            adv = clamp_fx(ns - pen);
        } else {
            const span_item *nxt = next_non_shy(items, i, end);
            adv = clamp_fx(glyph_step_advance(&items[i], nxt, runs));
        }
        im_para_glyph g;
        g.glyph_id = items[i].glyph_id;
        g.ligature_components = (items[i].ligature_components > 0u) ? items[i].ligature_components : 1u;
        g.run_index = items[i].run_idx;
        g.byte_offset = items[i].byte_off;
        g.byte_len = items[i].byte_len;
        g.x = pen;
        g.y = y + (int64_t)baseline;
        g.x_offset = items[i].x_offset;
        g.y_offset = items[i].y_offset;
        g.advance = adv;
        g.nominal_adv = (items[i].cp == 0x0009u) ? adv : items[i].nominal_adv;
        g.is_ellipsis = false;
        g.is_space = (items[i].cp == 0x0020u);
        g.font = items[i].font;
        g.missing_cp = items[i].missing_cp;
        g.bidi_level = items[i].bidi_level;
        if (!glyph_vec_push(gvec, g)) return false;
        pen += (int64_t)adv;
    }

    if (add_ellipsis) {
        uint16_t egids[3];
        im_fixed eadvs[3];
        im_fixed ew = 0;
        uint32_t ec = ellipsis_glyphs(&runs[ell_run_idx], egids, eadvs, &ew);
        for (uint32_t e = 0; e < ec; ++e) {
            im_para_glyph g;
            g.glyph_id = egids[e];
            g.ligature_components = 1u;
            g.run_index = ell_run_idx;
            g.byte_offset = ell_byte_off;
            g.byte_len = 0;
            g.x = pen;
            g.y = y + (int64_t)baseline;
            g.x_offset = 0;
            g.y_offset = 0;
            g.advance = eadvs[e];
            g.nominal_adv = eadvs[e];
            g.is_ellipsis = true;
            g.is_space = false;
            g.font = runs[ell_run_idx].font;
            g.missing_cp = 0u;
            g.bidi_level = base_level;
            if (!glyph_vec_push(gvec, g)) return false;
            pen += (int64_t)eadvs[e];
        }
        vis_w = pen;
        full_w = vis_w;
    }

    im_para_line ln;
    ln.byte_start = byte_start;
    ln.byte_end = byte_end;
    ln.glyph_start = gstart;
    ln.glyph_count = gvec->count - gstart;
    ln.decor_start = 0;
    ln.decor_count = 0;
    ln.x = 0;
    ln.y = y;
    ln.width = vis_w;
    ln.full_width = full_w;
    ln.height = line_h;
    ln.baseline = baseline;
    ln.trimmed = add_ellipsis;
    ln.hard_break_after = hard_break_after;
    ln.base_level = base_level;
    return line_vec_push(lvec, ln);
}

/* Compute trimmed cut index in [start, end] in O(N) using the actual marker origin pen,
   guaranteeing emitted prefix + ellipsis right edge <= max_w. */
static uint32_t compute_trim_cut(const span_item *items, uint32_t start, uint32_t end,
                                 const uint8_t *lbreaks, const uint8_t *gbreaks,
                                 const im_para_run *runs, const im_para_style *style,
                                 im_fixed def_tab, int64_t max_w, uint32_t *out_ell_run) {
    uint32_t ell_run = (end > start) ? items[start].run_idx : 0;
    uint16_t egids[3];
    im_fixed eadvs[3];
    im_fixed ew = 0;
    uint32_t best_cut = start;

    int64_t pen = 0;
    int64_t last_nonspace_pen = 0;
    uint32_t last_nonspace_idx = start;
    uint32_t prev_vis_idx = UINT32_MAX;

    for (uint32_t i = start; i < end; ++i) {
        if (items[i].cp == 0x0009u) {
            int64_t ns = next_tab_stop(pen, style, def_tab);
            pen = ns;
            prev_vis_idx = i;
        } else if (items[i].cp != 0x00ADu) {
            if (prev_vis_idx != UINT32_MAX && items[prev_vis_idx].cp != 0x0009u) {
                pen += inter_glyph_delta(&items[prev_vis_idx], &items[i], runs);
            }
            pen += glyph_step_advance(&items[i], NULL, runs);
            prev_vis_idx = i;
        }

        uint32_t cand = i + 1u;
        if (!is_trailing_space_cp(items[i].cp)) {
            last_nonspace_pen = pen;
            last_nonspace_idx = cand;
        }

        bool valid = (style->trim == IM_PARA_TRIM_CHAR_ELLIPSIS)
            ? ((cand == end) || (gbreaks[cand] != IM_BREAK_NONE))
            : ((cand == end) || (lbreaks[cand] != IM_BREAK_NONE));
        if (!valid) continue;

        /* WinUI 3 strips trailing spaces before the ellipsis in both CharacterEllipsis and WordEllipsis. */
        uint32_t cut_idx = last_nonspace_idx;
        int64_t cut_pen = last_nonspace_pen;
        uint32_t ridx = (cut_idx > start) ? items[cut_idx - 1u].run_idx : items[start].run_idx;
        ellipsis_glyphs(&runs[ridx], egids, eadvs, &ew);

        if (cut_pen + (int64_t)ew <= max_w) {
            best_cut = cut_idx;
            ell_run = ridx;
        } else if (cut_idx > start) {
            break;
        }
    }
    *out_ell_run = ell_run;
    return best_cut;
}

/* Apply alignment (Left/Center/Right/Justify) to a single line and its glyphs. */
static void align_line(im_para_line *ln, im_para_glyph *glyphs,
                       const char *text, size_t text_len,
                       const im_para_style *style, int64_t align_w) {
    if (style->align == IM_PARA_ALIGN_JUSTIFY &&
        !ln->hard_break_after && !ln->trimmed &&
        style->max_width > 0 && ln->width < align_w && ln->glyph_count > 1u) {
        /* Find visible end (excluding trailing spaces) and count eligible interior spaces. */
        uint32_t vis_end = ln->glyph_count;
        while (vis_end > 0 && glyphs[ln->glyph_start + vis_end - 1u].is_space) --vis_end;
        uint32_t first_vis = 0;
        while (first_vis < vis_end && glyphs[ln->glyph_start + first_vis].is_space) ++first_vis;
        uint32_t gaps = 0;
        for (uint32_t i = first_vis; i < vis_end; ++i) {
            const im_para_glyph *g = &glyphs[ln->glyph_start + i];
            if (!g->is_ellipsis && g->is_space) ++gaps;
        }
        if (gaps > 0) {
            int64_t extra = align_w - ln->width;
            /* WinUI 3 / LineServices two-tier justification:
               Tier 1 adds up to +1.0x nominal advance per inter-word space (up to 2.0x total per space,
               water-filled so mixed font-size spaces never exceed their individual nominal_adv cap);
               Tier 2 distributes any remaining deficit across non-space inter-character gaps. */
            int64_t max_space_total = 0;
            uint32_t char_gaps = 0;
            for (uint32_t i = first_vis; i < vis_end; ++i) {
                const im_para_glyph *g = &glyphs[ln->glyph_start + i];
                if (!g->is_ellipsis && g->is_space) {
                    max_space_total += (int64_t)g->nominal_adv;
                } else if (i + 1u < vis_end) {
                    const im_para_glyph *gn = &glyphs[ln->glyph_start + i + 1u];
                    size_t next_g = (text && g->byte_offset < text_len)
                        ? im_breaks_next_grapheme(text, text_len, g->byte_offset) : (size_t)gn->byte_offset;
                    if ((size_t)gn->byte_offset >= next_g) ++char_gaps;
                }
            }
            int64_t space_budget = (extra <= max_space_total) ? extra : max_space_total;
            int64_t char_budget = extra - space_budget;
            if (char_gaps == 0) {
                space_budget = extra;
                char_budget = 0;
            }

            /* Water-fill Tier 1 per-space cap: settle every space with cap_i <= q and record settled_thresh = q
               so every remaining active space satisfies cap_i >= q + 1 (exact zero-shortfall, zero-overflow). */
            int64_t rem_budget = space_budget;
            uint32_t uncapped = gaps;
            int64_t settled_thresh = -1;
            int64_t cap_thresh = 0;
            int64_t cap_rem = 0;
            if (space_budget < max_space_total && gaps > 0) {
                for (;;) {
                    int64_t q = (uncapped > 0) ? (rem_budget / (int64_t)uncapped) : 0;
                    int64_t r = (uncapped > 0) ? (rem_budget % (int64_t)uncapped) : 0;
                    int64_t newly_capped_sum = 0;
                    uint32_t newly_capped = 0;
                    for (uint32_t i = first_vis; i < vis_end; ++i) {
                        const im_para_glyph *g = &glyphs[ln->glyph_start + i];
                        if (g->is_ellipsis || !g->is_space) continue;
                        int64_t cap_i = (int64_t)g->nominal_adv;
                        if (cap_i <= settled_thresh) continue;
                        if (cap_i <= q) {
                            newly_capped_sum += cap_i;
                            ++newly_capped;
                        }
                    }
                    if (newly_capped == 0) {
                        cap_thresh = q;
                        cap_rem = r;
                        break;
                    }
                    rem_budget -= newly_capped_sum;
                    uncapped -= newly_capped;
                    settled_thresh = q;
                    if (uncapped == 0) { cap_thresh = 0; cap_rem = 0; break; }
                }
            }

            int64_t cq = (char_gaps > 0) ? (char_budget / (int64_t)char_gaps) : 0;
            int64_t crem = (char_gaps > 0) ? (char_budget % (int64_t)char_gaps) : 0;

            int64_t shift = 0;
            uint32_t gap_idx = 0;
            uint32_t cg_idx = 0;
            for (uint32_t i = 0; i < ln->glyph_count; ++i) {
                im_para_glyph *g = &glyphs[ln->glyph_start + i];
                g->x += shift;
                int64_t add = 0;
                if (i >= first_vis && i < vis_end && !g->is_ellipsis && g->is_space) {
                    int64_t cap_i = (int64_t)g->nominal_adv;
                    if (space_budget >= max_space_total || cap_i <= settled_thresh) {
                        add = cap_i;
                    } else {
                        add = cap_thresh + ((int64_t)gap_idx < cap_rem ? 1 : 0);
                        ++gap_idx;
                    }
                } else if (char_budget > 0 && i >= first_vis && i + 1u < vis_end) {
                    const im_para_glyph *gn = &glyphs[ln->glyph_start + i + 1u];
                    size_t next_g = (text && g->byte_offset < text_len)
                        ? im_breaks_next_grapheme(text, text_len, g->byte_offset) : (size_t)gn->byte_offset;
                    if ((size_t)gn->byte_offset >= next_g) {
                        add += cq + ((int64_t)cg_idx < crem ? 1 : 0);
                        ++cg_idx;
                    }
                }
                if (add != 0) {
                    g->advance = clamp_fx((int64_t)g->advance + add);
                    shift += add;
                }
            }
            ln->x = 0;
            ln->width = align_w;
            ln->full_width += extra;
            return;
        }
    }

    int64_t lx = 0;
    if (style->align == IM_PARA_ALIGN_CENTER) {
        lx = (align_w - ln->width) / 2;
    } else if (style->align == IM_PARA_ALIGN_RIGHT) {
        lx = align_w - ln->width;
    }
    ln->x = lx;
    if (lx != 0) {
        for (uint32_t i = 0; i < ln->glyph_count; ++i) {
            glyphs[ln->glyph_start + i].x += lx;
        }
    }
}

/* Scan forward from off to slice_end to find the next hard-paragraph boundary (when not collapsing whitespace). */
static void scan_hard_para_bounds(const char *text, uint32_t slice_end, uint32_t off, bool collapse,
                                  uint32_t *out_para_end, uint32_t *out_next_off) {
    if (collapse) {
        *out_para_end = slice_end;
        *out_next_off = slice_end;
        return;
    }
    uint32_t cur = off;
    while (cur < slice_end) {
        uint32_t cp = 0;
        size_t n = im_utf8_decode(text + cur, (size_t)(slice_end - cur), &cp);
        if (n == 0u) break;
        if (cp == 0x000Du) {
            *out_para_end = cur;
            uint32_t nxt = cur + (uint32_t)n;
            if (nxt < slice_end && text[nxt] == '\n') ++nxt;
            *out_next_off = nxt;
            return;
        }
        uint32_t lb_pair[2] = { cp, (uint32_t)'a' };
        uint8_t lb_out[3] = { 0u, 0u, 0u };
        if (im_unicode_line_breaks(lb_pair, 2u, lb_out, 3u) == IM_UNICODE_OK && lb_out[1] == IM_BREAK_MUST) {
            *out_para_end = cur;
            *out_next_off = cur + (uint32_t)n;
            return;
        }
        cur += (uint32_t)n;
    }
    *out_para_end = slice_end;
    *out_next_off = slice_end;
}

/* Decode a UTF-8 byte slice [slice_start, slice_end) into span_items, applying whitespace collapse,
   UAX #9 embedding levels, odd-level bracket mirroring, and directional format-control suppression. */
static bool decode_slice(im_allocator alloc, const char *text, size_t text_len,
                         uint32_t slice_start, uint32_t slice_end,
                         const im_para_run *runs, uint32_t run_count,
                         const im_para_style *style,
                         const im_bidi_para *bidi_ctx, uint32_t bidi_byte_origin,
                         uint32_t **out_cps, span_item **out_items, size_t *out_count) {
    *out_cps = NULL;
    *out_items = NULL;
    *out_count = 0;

    size_t max_cps = 0;
    uint32_t off = slice_start;
    while (off < slice_end) {
        uint32_t cp = 0;
        size_t n = im_utf8_decode(text + off, (size_t)(slice_end - off), &cp);
        if (n == 0) break;
        off += (uint32_t)n;
        ++max_cps;
    }
    if (max_cps == 0) return true;

    uint32_t *cps = (uint32_t *)alloc.alloc(alloc.ctx, max_cps * sizeof(uint32_t));
    span_item *items = (span_item *)alloc.alloc(alloc.ctx, max_cps * sizeof(span_item));
    if (!cps || !items) {
        if (cps) alloc.free(alloc.ctx, cps, max_cps * sizeof(uint32_t));
        if (items) alloc.free(alloc.ctx, items, max_cps * sizeof(span_item));
        return false;
    }

    size_t count = 0;
    bool collapse = (style->whitespace == IM_PARA_WS_COLLAPSE);
    bool in_ws = false;
    off = slice_start;
    uint32_t cur_run = find_run_for_byte(runs, run_count, slice_start);

    im_bidi_para local_bp;
    zero_bytes(&local_bp, sizeof(local_bp));
    uint32_t local_para_start = slice_start;
    uint32_t local_para_end = slice_start;
    uint32_t local_para_next = slice_start;
    bool have_local_bp = false;

    while (off < slice_end) {
        if (!bidi_ctx && (!have_local_bp || off >= local_para_next)) {
            if (have_local_bp) {
                im_bidi_para_free(alloc, &local_bp);
                have_local_bp = false;
            }
            local_para_start = off;
            scan_hard_para_bounds(text, slice_end, off, collapse, &local_para_end, &local_para_next);
            if (!resolve_para_bidi_normalized(alloc, text + local_para_start, (size_t)(local_para_end - local_para_start),
                                              collapse, style->base_dir, &local_bp)) {
                alloc.free(alloc.ctx, cps, max_cps * sizeof(uint32_t));
                alloc.free(alloc.ctx, items, max_cps * sizeof(span_item));
                return false;
            }
            have_local_bp = true;
        }

        uint32_t cp = 0;
        size_t n = im_utf8_decode(text + off, (size_t)(slice_end - off), &cp);
        if (n == 0) break;
        while (cur_run + 1u < run_count && runs[cur_run].byte_end <= off) ++cur_run;

        uint8_t bidi_lvl = 0u;
        uint8_t para_base = 0u;
        if (bidi_ctx) {
            para_base = bidi_ctx->resolved_base;
            uint32_t rel = (off >= bidi_byte_origin) ? (off - bidi_byte_origin) : 0u;
            uint32_t ci = im_bidi_cp_index_for_byte(bidi_ctx, rel);
            bidi_lvl = (ci < bidi_ctx->cp_count) ? bidi_ctx->levels[ci] : bidi_ctx->resolved_base;
        } else {
            para_base = local_bp.resolved_base;
            if (off < local_para_end) {
                uint32_t ci = im_bidi_cp_index_for_byte(&local_bp, off - local_para_start);
                bidi_lvl = (ci < local_bp.cp_count) ? local_bp.levels[ci] : local_bp.resolved_base;
            } else {
                bidi_lvl = local_bp.resolved_base;
            }
        }

        if (collapse && is_ascii_ws(cp)) {
            if (count == 0 && slice_start == 0u) {
                /* Trim document-leading collapsible whitespace only at document byte 0. */
                off += (uint32_t)n;
                in_ws = true;
                continue;
            }
            if (in_ws) {
                /* Extend byte_len of the single collapsed space item. */
                items[count - 1u].byte_len += (uint32_t)n;
                off += (uint32_t)n;
                continue;
            }
            in_ws = true;
            cp = 0x0020u;
        } else {
            in_ws = false;
        }

        const im_para_run *r = &runs[cur_run];
        cps[count] = cp;
        zero_bytes(&items[count], sizeof(span_item));
        items[count].cp = cp;
        items[count].run_idx = cur_run;
        items[count].byte_off = off;
        items[count].byte_len = (uint32_t)n;
        items[count].ligature_components = 1u;
        items[count].bidi_level = bidi_lvl;
        items[count].para_base_level = para_base;

        if (im_bidi_is_format_control(cp)) {
            items[count].glyph_id = 0u;
            items[count].nominal_adv = 0;
            items[count].font = NULL;
            items[count].missing_cp = 0u;
            items[count].is_suppressed = true;
            items[count].is_bidi_ctrl = true;
            ++count;
            off += (uint32_t)n;
            continue;
        }

        uint32_t lookup_cp = (cp == 0x0009u) ? 0x0020u : im_bidi_mirror_cp(cp, bidi_lvl);
        uint16_t gid = im_font_glyph_index(r->font, lookup_cp);
        im_fixed adv = 0;
        if (cp != 0x00ADu) {
            im_font vf;
            const im_font *rf = r->font;
            if (!para_resolve_var_font(r->font, r->font_size, &vf, &rf)) {
                if (have_local_bp) im_bidi_para_free(alloc, &local_bp);
                alloc.free(alloc.ctx, cps, max_cps * sizeof(uint32_t));
                alloc.free(alloc.ctx, items, max_cps * sizeof(span_item));
                return false;
            }
            im_glyph_metrics gm;
            if (!im_font_glyph_metrics(rf, gid, &gm)) {
                if (have_local_bp) im_bidi_para_free(alloc, &local_bp);
                alloc.free(alloc.ctx, cps, max_cps * sizeof(uint32_t));
                alloc.free(alloc.ctx, items, max_cps * sizeof(span_item));
                return false;
            }
            adv = im_font_scale_units(rf, (int32_t)gm.advance_width, r->font_size);
        }
        items[count].glyph_id = gid;
        items[count].nominal_adv = adv;
        items[count].font = r->font;
        items[count].missing_cp = 0u;
        items[count].is_suppressed = false;
        items[count].is_bidi_ctrl = false;
        ++count;
        off += (uint32_t)n;
    }

    if (have_local_bp) im_bidi_para_free(alloc, &local_bp);

    if (collapse && (size_t)slice_end == text_len) {
        while (count > 0 && items[count - 1u].cp == 0x0020u) --count;
    }

    if (count == 0) {
        alloc.free(alloc.ctx, cps, max_cps * sizeof(uint32_t));
        alloc.free(alloc.ctx, items, max_cps * sizeof(span_item));
        return true;
    }

    /* Shrink or keep exact cap? Caller frees using returned max_cps -> keep exact allocation size. */
    /* Actually return count and free with max_cps by reallocating to exact count if smaller. */
    if (count < max_cps) {
        uint32_t *nc = (uint32_t *)alloc.realloc(alloc.ctx, cps, max_cps * sizeof(uint32_t), count * sizeof(uint32_t));
        span_item *ni = (span_item *)alloc.realloc(alloc.ctx, items, max_cps * sizeof(span_item), count * sizeof(span_item));
        if (!nc || !ni) {
            alloc.free(alloc.ctx, nc ? nc : cps, (nc ? count : max_cps) * sizeof(uint32_t));
            alloc.free(alloc.ctx, ni ? ni : items, (ni ? count : max_cps) * sizeof(span_item));
            return false;
        }
        cps = nc;
        items = ni;
    }

    *out_cps = cps;
    *out_items = items;
    *out_count = count;
    return true;
}

static bool runs_identical_style(const im_para_run *a, const im_para_run *b) {
    if (a == b) return true;
    if (a->font != b->font || a->font_size != b->font_size ||
        a->color != b->color || a->highlight_color != b->highlight_color ||
        a->decorations != b->decorations || a->kerning != b->kerning ||
        a->letter_spacing != b->letter_spacing ||
        a->script_tag != b->script_tag || a->lang_tag != b->lang_tag ||
        a->feature_count != b->feature_count ||
        a->fallback != b->fallback) {
        return false;
    }
    for (uint32_t i = 0u; i < a->feature_count; ++i) {
        if (a->features[i].tag != b->features[i].tag ||
            a->features[i].value != b->features[i].value) {
            return false;
        }
    }
    return true;
}

static bool font_has_shaping(const im_font *f) {
    return f && (f->gsub_len > 0u || f->gpos_len > 0u || f->kern_len > 0u);
}

static bool runs_share_shaping(const im_para_run *a, const im_para_run *b) {
    if (a == b) return true;
    if (a->font_size != b->font_size || a->kerning != b->kerning ||
        a->script_tag != b->script_tag || a->lang_tag != b->lang_tag ||
        a->feature_count != b->feature_count) {
        return false;
    }
    for (uint32_t i = 0u; i < a->feature_count; ++i) {
        if (a->features[i].tag != b->features[i].tag ||
            a->features[i].value != b->features[i].value) {
            return false;
        }
    }
    return true;
}

static bool is_gsub_boundary_item(const span_item *raw_items, const uint8_t *raw_lbreaks,
                                  size_t raw_count, size_t idx) {
    if (raw_items[idx].is_bidi_ctrl) return true;
    uint32_t cp = raw_items[idx].cp;
    if (cp == 0x0009u || cp == 0x00ADu || cp == 0x000Au || cp == 0x000Du) return true;
    if (idx + 1u < raw_count && raw_lbreaks[idx + 1u] == IM_BREAK_MUST) return true;
    return false;
}

static bool is_gpos_boundary_item(const span_item *items, const uint8_t *lbreaks,
                                  size_t count, size_t idx) {
    uint32_t cp = items[idx].cp;
    if (cp == 0x0009u || cp == 0x000Au || cp == 0x000Du) return true;
    if (items[idx].is_suppressed || !items[idx].font) return true;
    if (idx + 1u < count && lbreaks[idx + 1u] == IM_BREAK_MUST) return true;
    return false;
}

typedef struct shaped_vec {
    im_allocator alloc;
    span_item *items;
    uint8_t *lbreaks;
    uint8_t *gbreaks;
    size_t count;
    size_t cap;
} shaped_vec;

static bool shaped_vec_reserve(shaped_vec *v, size_t need) {
    if (need <= v->cap) return true;
    size_t ncap = v->cap ? v->cap : 32u;
    while (ncap < need) {
        if (ncap > (SIZE_MAX / 2u)) return false;
        ncap *= 2u;
    }
    span_item *ni = (span_item *)v->alloc.realloc(v->alloc.ctx, v->items,
                                                  v->cap * sizeof(span_item),
                                                  ncap * sizeof(span_item));
    if (!ni) return false;
    v->items = ni;
    uint8_t *nl = (uint8_t *)v->alloc.realloc(v->alloc.ctx, v->lbreaks,
                                              (v->cap ? (v->cap + 1u) : 0u),
                                              ncap + 1u);
    if (!nl) {
        /* Keep cap synchronized with items on failure; caller destroys via shaped_vec_free. */
        v->alloc.free(v->alloc.ctx, v->items, ncap * sizeof(span_item));
        v->items = NULL;
        if (v->lbreaks) v->alloc.free(v->alloc.ctx, v->lbreaks, v->cap + 1u);
        v->lbreaks = NULL;
        if (v->gbreaks) v->alloc.free(v->alloc.ctx, v->gbreaks, v->cap + 1u);
        v->gbreaks = NULL;
        v->cap = 0;
        v->count = 0;
        return false;
    }
    v->lbreaks = nl;
    uint8_t *ng = (uint8_t *)v->alloc.realloc(v->alloc.ctx, v->gbreaks,
                                              (v->cap ? (v->cap + 1u) : 0u),
                                              ncap + 1u);
    if (!ng) {
        v->alloc.free(v->alloc.ctx, v->items, ncap * sizeof(span_item));
        v->items = NULL;
        v->alloc.free(v->alloc.ctx, v->lbreaks, ncap + 1u);
        v->lbreaks = NULL;
        if (v->gbreaks) v->alloc.free(v->alloc.ctx, v->gbreaks, v->cap + 1u);
        v->gbreaks = NULL;
        v->cap = 0;
        v->count = 0;
        return false;
    }
    v->gbreaks = ng;
    v->cap = ncap;
    return true;
}

static void shaped_vec_free(shaped_vec *v) {
    if (!v || !v->alloc.free) return;
    if (v->items) v->alloc.free(v->alloc.ctx, v->items, v->cap * sizeof(span_item));
    if (v->lbreaks) v->alloc.free(v->alloc.ctx, v->lbreaks, v->cap + 1u);
    if (v->gbreaks) v->alloc.free(v->alloc.ctx, v->gbreaks, v->cap + 1u);
    v->items = NULL;
    v->lbreaks = NULL;
    v->gbreaks = NULL;
    v->count = 0;
    v->cap = 0;
}

/* Decode slice, compute UAX #14 / #29 breaks, and run OpenType GSUB per contiguous same-run, same-level segment. */
static bool decode_and_shape_slice(im_allocator alloc, const char *text, size_t text_len,
                                   uint32_t slice_start, uint32_t slice_end,
                                   const im_para_run *runs, uint32_t run_count,
                                   const im_para_style *style,
                                   const im_bidi_para *bidi_ctx, uint32_t bidi_byte_origin,
                                   span_item **out_items, uint8_t **out_lbreaks,
                                   uint8_t **out_gbreaks, size_t *out_count, size_t *out_cap) {
    *out_items = NULL;
    *out_lbreaks = NULL;
    *out_gbreaks = NULL;
    *out_count = 0;
    *out_cap = 0;

    uint32_t *cps = NULL;
    span_item *raw_items = NULL;
    size_t raw_count = 0;
    if (!decode_slice(alloc, text, text_len, slice_start, slice_end, runs, run_count, style,
                      bidi_ctx, bidi_byte_origin, &cps, &raw_items, &raw_count)) {
        return false;
    }
    if (raw_count == 0) return true;

    uint8_t *raw_lbreaks = (uint8_t *)alloc.alloc(alloc.ctx, (raw_count + 1u) * sizeof(uint8_t));
    uint8_t *raw_gbreaks = (uint8_t *)alloc.alloc(alloc.ctx, (raw_count + 1u) * sizeof(uint8_t));
    if (!raw_lbreaks || !raw_gbreaks) {
        if (raw_lbreaks) alloc.free(alloc.ctx, raw_lbreaks, (raw_count + 1u) * sizeof(uint8_t));
        if (raw_gbreaks) alloc.free(alloc.ctx, raw_gbreaks, (raw_count + 1u) * sizeof(uint8_t));
        alloc.free(alloc.ctx, cps, raw_count * sizeof(uint32_t));
        alloc.free(alloc.ctx, raw_items, raw_count * sizeof(span_item));
        return false;
    }

    bool ok = im_breaks_line(cps, raw_count, raw_lbreaks, raw_count + 1u) &&
              im_breaks_grapheme(cps, raw_count, raw_gbreaks, raw_count + 1u);

    /* Whole-slice grapheme-atomic font fallback pass when any run supplies a fallback chain. */
    bool any_fallback = false;
    if (ok) {
        for (size_t i = 0; i < raw_count; ++i) {
            if (runs[raw_items[i].run_idx].fallback != NULL) {
                any_fallback = true;
                break;
            }
        }
    }
    if (ok && any_fallback) {
        uint16_t common_sc = im_fallback_script_from_name("Common");
        uint16_t inherit_sc = im_fallback_script_from_name("Inherited");
        /* Find first non-neutral script in the slice for leading Common/Inherited clusters. */
        uint16_t cur_sc = common_sc;
        for (size_t i = 0; i < raw_count; ++i) {
            uint16_t s = im_unicode_script(cps[i]);
            if (s != 0u && s != common_sc && s != inherit_sc) {
                cur_sc = s;
                break;
            }
        }
        for (size_t i = 0; i < raw_count; ) {
            size_t j = i + 1u;
            while (j < raw_count && raw_gbreaks[j] == 0u) ++j;
            uint16_t cl_sc = common_sc;
            for (size_t k = i; k < j; ++k) {
                uint16_t s = im_unicode_script(cps[k]);
                if (s != 0u && s != common_sc && s != inherit_sc) {
                    cl_sc = s;
                    break;
                }
            }
            if (cl_sc != 0u && cl_sc != common_sc && cl_sc != inherit_sc) {
                cur_sc = cl_sc;
            } else {
                cl_sc = cur_sc;
            }

            const im_para_run *base_r = &runs[raw_items[i].run_idx];
            if (raw_items[i].is_bidi_ctrl) {
                i = j;
                continue;
            }
            /* Apply base run's font policy atomically to the whole grapheme cluster (with odd-level mirroring). */
            uint32_t mir_stack[16];
            uint32_t *mir_cps = mir_stack;
            size_t cl_len = j - i;
            if (cl_len > 16u) {
                mir_cps = (uint32_t *)alloc.alloc(alloc.ctx, cl_len * sizeof(uint32_t));
                if (!mir_cps) { ok = false; break; }
            }
            for (size_t k = 0; k < cl_len; ++k) {
                mir_cps[k] = im_bidi_mirror_cp(cps[i + k], raw_items[i + k].bidi_level);
            }
            uint32_t missing_cp = 0u;
            const im_font *chosen = base_r->fallback
                ? im_fallback_resolve_cluster(base_r->font, base_r->fallback, mir_cps, cl_len, cl_sc, &missing_cp)
                : base_r->font;
            if (mir_cps != mir_stack) {
                alloc.free(alloc.ctx, mir_cps, cl_len * sizeof(uint32_t));
            }
            if (chosen != NULL) {
                for (size_t k = i; k < j; ++k) {
                    if (raw_items[k].is_bidi_ctrl) continue;
                    const im_para_run *rk = &runs[raw_items[k].run_idx];
                    uint32_t cp_k = raw_items[k].cp;
                    uint32_t lookup_cp = (cp_k == 0x0009u) ? 0x0020u : im_bidi_mirror_cp(cp_k, raw_items[k].bidi_level);
                    uint16_t gid = im_font_glyph_index(chosen, lookup_cp);
                    if (cp_k != 0x0009u && cp_k != 0x00ADu &&
                        im_fallback_is_non_rendering(cp_k) && gid == 0u) {
                        /* Suppress unmapped non-rendering scalar (e.g. U+FE0F, ZWJ) so GSUB/draw never emit .notdef. */
                        raw_items[k].font = NULL;
                        raw_items[k].missing_cp = 0u;
                        raw_items[k].glyph_id = 0u;
                        raw_items[k].nominal_adv = 0;
                        raw_items[k].is_suppressed = true;
                        continue;
                    }
                    im_fixed adv = 0;
                    if (cp_k != 0x00ADu) {
                        im_font vf;
                        const im_font *rf = chosen;
                        if (!para_resolve_var_font(chosen, rk->font_size, &vf, &rf)) {
                            ok = false;
                            break;
                        }
                        im_glyph_metrics gm;
                        if (!im_font_glyph_metrics(rf, gid, &gm)) {
                            ok = false;
                            break;
                        }
                        adv = im_font_scale_units(rf, (int32_t)gm.advance_width, rk->font_size);
                    }
                    raw_items[k].font = chosen;
                    raw_items[k].missing_cp = 0u;
                    raw_items[k].glyph_id = gid;
                    raw_items[k].nominal_adv = adv;
                    raw_items[k].is_suppressed = false;
                }
                if (!ok) break;
            } else {
                /* No primary or fallback font covers the cluster base: draw one hex tofu box for the cluster. */
                raw_items[i].font = NULL;
                raw_items[i].missing_cp = missing_cp;
                raw_items[i].glyph_id = 0u;
                raw_items[i].nominal_adv = im_fallback_missing_glyph_advance(base_r->font_size, missing_cp);
                raw_items[i].is_suppressed = false;
                for (size_t k = i + 1u; k < j; ++k) {
                    raw_items[k].font = NULL;
                    raw_items[k].missing_cp = 0u;
                    raw_items[k].glyph_id = 0u;
                    raw_items[k].nominal_adv = 0;
                    raw_items[k].is_suppressed = true;
                }
            }
            i = j;
        }
    }

    alloc.free(alloc.ctx, cps, raw_count * sizeof(uint32_t));
    if (!ok) {
        alloc.free(alloc.ctx, raw_lbreaks, (raw_count + 1u) * sizeof(uint8_t));
        alloc.free(alloc.ctx, raw_gbreaks, (raw_count + 1u) * sizeof(uint8_t));
        alloc.free(alloc.ctx, raw_items, raw_count * sizeof(span_item));
        return false;
    }

    /* Fast path: skip GSUB/GPOS pass when no resolved font has GSUB, GPOS, or kern. */
    bool any_shaping = false;
    for (size_t i = 0; i < raw_count; ++i) {
        if (font_has_shaping(raw_items[i].font)) {
            any_shaping = true;
            break;
        }
    }
    if (!any_shaping) {
        *out_items = raw_items;
        *out_lbreaks = raw_lbreaks;
        *out_gbreaks = raw_gbreaks;
        *out_count = raw_count;
        *out_cap = raw_count;
        return true;
    }

    shaped_vec sv = { alloc, NULL, NULL, NULL, 0, 0 };
    if (!shaped_vec_reserve(&sv, raw_count)) {
        alloc.free(alloc.ctx, raw_lbreaks, (raw_count + 1u) * sizeof(uint8_t));
        alloc.free(alloc.ctx, raw_gbreaks, (raw_count + 1u) * sizeof(uint8_t));
        alloc.free(alloc.ctx, raw_items, raw_count * sizeof(span_item));
        return false;
    }

    /* Stage A: OpenType GSUB substitution per contiguous same-run, same-font, same-script segment. */
    size_t pos = 0;
    while (ok && pos < raw_count) {
        const im_font *seg_font = raw_items[pos].font;
        if (is_gsub_boundary_item(raw_items, raw_lbreaks, raw_count, pos) ||
            !seg_font || seg_font->gsub_len == 0u) {
            if (!shaped_vec_reserve(&sv, sv.count + 1u)) { ok = false; break; }
            sv.items[sv.count] = raw_items[pos];
            sv.lbreaks[sv.count] = raw_lbreaks[pos];
            sv.gbreaks[sv.count] = raw_gbreaks[pos];
            ++sv.count;
            ++pos;
            continue;
        }

        uint32_t ridx = raw_items[pos].run_idx;
        uint8_t seg_level = raw_items[pos].bidi_level;
        const im_para_run *r = &runs[ridx];
        uint32_t script_tag = r->script_tag;
        uint32_t cur_sc = (script_tag != 0u) ? script_tag : im_gsub_detect_script(raw_items[pos].cp);
        size_t seg_end = pos + 1u;
        while (seg_end < raw_count &&
               !is_gsub_boundary_item(raw_items, raw_lbreaks, raw_count, seg_end) &&
               raw_items[seg_end].run_idx == ridx &&
               raw_items[seg_end].font == seg_font &&
               raw_items[seg_end].bidi_level == seg_level) {
            if (script_tag == 0u) {
                uint32_t det = im_gsub_detect_script(raw_items[seg_end].cp);
                if (det != IM_OT_TAG('D', 'F', 'L', 'T')) {
                    if (cur_sc == IM_OT_TAG('D', 'F', 'L', 'T')) cur_sc = det;
                    else if (det != cur_sc) break;
                }
            }
            ++seg_end;
        }
        if (script_tag == 0u) script_tag = cur_sc;

        size_t seg_len = seg_end - pos;
        im_gsub_glyph *in_glyphs = (im_gsub_glyph *)alloc.alloc(alloc.ctx, seg_len * sizeof(im_gsub_glyph));
        if (!in_glyphs) { ok = false; break; }
        for (size_t k = 0; k < seg_len; ++k) {
            in_glyphs[k].glyph_id = raw_items[pos + k].glyph_id;
            in_glyphs[k].ligature_components = 1u;
            in_glyphs[k].ligature_id = 0u;
            in_glyphs[k].ligature_component = 0u;
            in_glyphs[k].byte_offset = raw_items[pos + k].byte_off;
            in_glyphs[k].byte_len = raw_items[pos + k].byte_len;
            in_glyphs[k].run_index = raw_items[pos + k].run_idx;
            in_glyphs[k].flags = (uint32_t)(pos + k);
        }

        im_gsub_buffer gbuf;
        if (!im_gsub_buffer_init_from_glyphs(&gbuf, alloc, in_glyphs, seg_len)) {
            alloc.free(alloc.ctx, in_glyphs, seg_len * sizeof(im_gsub_glyph));
            ok = false;
            break;
        }
        alloc.free(alloc.ctx, in_glyphs, seg_len * sizeof(im_gsub_glyph));

        if (!im_gsub_shape(seg_font, script_tag, r->lang_tag, r->features, r->feature_count, alloc, &gbuf)) {
            im_gsub_buffer_destroy(&gbuf, alloc);
            ok = false;
            break;
        }

        if (!shaped_vec_reserve(&sv, sv.count + gbuf.count)) {
            im_gsub_buffer_destroy(&gbuf, alloc);
            ok = false;
            break;
        }

        im_font seg_vf;
        const im_font *seg_rf = seg_font;
        if (!para_resolve_var_font(seg_font, r->font_size, &seg_vf, &seg_rf)) {
            im_gsub_buffer_destroy(&gbuf, alloc);
            ok = false;
            break;
        }
        for (size_t m = 0; m < gbuf.count; ++m) {
            const im_gsub_glyph *gg = &gbuf.items[m];
            uint32_t raw_i = (gg->flags < raw_count) ? gg->flags : (uint32_t)pos;
            im_glyph_metrics gm;
            if (!im_font_glyph_metrics(seg_rf, gg->glyph_id, &gm)) {
                ok = false;
                break;
            }
            im_fixed adv = im_font_scale_units(seg_rf, (int32_t)gm.advance_width, r->font_size);
            uint32_t cp_out = 0xFFFDu;
            if (gg->ligature_components <= 1u && gg->byte_len == raw_items[raw_i].byte_len) {
                cp_out = raw_items[raw_i].cp;
            }
            uint8_t lb = raw_lbreaks[raw_i];
            uint8_t gb = raw_gbreaks[raw_i];
            if (m > 0u && gg->byte_offset == gbuf.items[m - 1u].byte_offset) {
                lb = IM_BREAK_NONE;
                gb = IM_BREAK_NONE;
            }
            zero_bytes(&sv.items[sv.count], sizeof(span_item));
            sv.items[sv.count].cp = cp_out;
            sv.items[sv.count].run_idx = gg->run_index;
            sv.items[sv.count].byte_off = gg->byte_offset;
            sv.items[sv.count].byte_len = gg->byte_len;
            sv.items[sv.count].glyph_id = gg->glyph_id;
            sv.items[sv.count].ligature_components = (gg->ligature_components > 0u) ? gg->ligature_components : 1u;
            sv.items[sv.count].ligature_id = gg->ligature_id;
            sv.items[sv.count].ligature_component = gg->ligature_component;
            sv.items[sv.count].nominal_adv = adv;
            sv.items[sv.count].font = seg_font;
            sv.items[sv.count].missing_cp = 0u;
            sv.items[sv.count].is_suppressed = false;
            sv.items[sv.count].is_bidi_ctrl = raw_items[raw_i].is_bidi_ctrl;
            sv.items[sv.count].bidi_level = raw_items[raw_i].bidi_level;
            sv.items[sv.count].para_base_level = raw_items[raw_i].para_base_level;
            sv.lbreaks[sv.count] = lb;
            sv.gbreaks[sv.count] = gb;
            ++sv.count;
        }

        im_gsub_buffer_destroy(&gbuf, alloc);
        pos = seg_end;
    }

    if (ok) {
        sv.lbreaks[sv.count] = raw_lbreaks[raw_count];
        sv.gbreaks[sv.count] = raw_gbreaks[raw_count];
    }

    /* Stage B: OpenType GPOS positioning + legacy kern fallback across contiguous shaping-compatible
       runs (colour-only splits stay in one segment; unbroken soft hyphens U+00AD are transparent). */
    size_t ppos = 0u;
    while (ok && ppos < sv.count) {
        const im_font *seg_font = sv.items[ppos].font;
        if (is_gpos_boundary_item(sv.items, sv.lbreaks, sv.count, ppos) ||
            !font_has_shaping(seg_font)) {
            ++ppos;
            continue;
        }
        const im_para_run *r0 = &runs[sv.items[ppos].run_idx];
        uint8_t seg_level = sv.items[ppos].bidi_level;
        uint32_t script_tag = r0->script_tag;
        uint32_t cur_sc = (script_tag != 0u) ? script_tag : im_gsub_detect_script(sv.items[ppos].cp);
        size_t pend = ppos + 1u;
        while (pend < sv.count &&
               !is_gpos_boundary_item(sv.items, sv.lbreaks, sv.count, pend) &&
               sv.items[pend].font == seg_font &&
               sv.items[pend].bidi_level == seg_level &&
               runs_share_shaping(r0, &runs[sv.items[pend].run_idx])) {
            if (script_tag == 0u && sv.items[pend].cp != 0x00ADu) {
                uint32_t det = im_gsub_detect_script(sv.items[pend].cp);
                if (det != IM_OT_TAG('D', 'F', 'L', 'T')) {
                    if (cur_sc == IM_OT_TAG('D', 'F', 'L', 'T')) cur_sc = det;
                    else if (det != cur_sc) break;
                }
            }
            ++pend;
        }
        if (script_tag == 0u) script_tag = cur_sc;

        size_t vis_cnt = 0u;
        for (size_t k = ppos; k < pend; ++k) {
            if (sv.items[k].cp != 0x00ADu) ++vis_cnt;
        }
        if (vis_cnt > 0u) {
            im_font seg_vf;
            const im_font *seg_rf = seg_font;
            if (!para_resolve_var_font(seg_font, r0->font_size, &seg_vf, &seg_rf)) {
                ok = false;
                break;
            }
            im_gsub_glyph *gg = (im_gsub_glyph *)alloc.alloc(alloc.ctx, vis_cnt * sizeof(im_gsub_glyph));
            im_gpos_pos *gp = (im_gpos_pos *)alloc.alloc(alloc.ctx, vis_cnt * sizeof(im_gpos_pos));
            size_t *vmap = (size_t *)alloc.alloc(alloc.ctx, vis_cnt * sizeof(size_t));
            if (!gg || !gp || !vmap) {
                if (gg) alloc.free(alloc.ctx, gg, vis_cnt * sizeof(im_gsub_glyph));
                if (gp) alloc.free(alloc.ctx, gp, vis_cnt * sizeof(im_gpos_pos));
                if (vmap) alloc.free(alloc.ctx, vmap, vis_cnt * sizeof(size_t));
                ok = false;
                break;
            }
            size_t vi = 0u;
            for (size_t k = ppos; k < pend; ++k) {
                if (sv.items[k].cp == 0x00ADu) continue;
                gg[vi].glyph_id = sv.items[k].glyph_id;
                gg[vi].ligature_components = sv.items[k].ligature_components;
                gg[vi].ligature_id = sv.items[k].ligature_id;
                gg[vi].ligature_component = sv.items[k].ligature_component;
                gg[vi].byte_offset = sv.items[k].byte_off;
                gg[vi].byte_len = sv.items[k].byte_len;
                gg[vi].run_index = sv.items[k].run_idx;
                gg[vi].flags = 0u;
                vmap[vi] = k;
                ++vi;
            }
            if (!im_gpos_shape(seg_rf, script_tag, r0->lang_tag, r0->features, r0->feature_count,
                               r0->kerning, r0->font_size, alloc, gg, vis_cnt, gp, NULL, NULL)) {
                ok = false;
            } else {
                for (size_t k = 0u; k < vis_cnt; ++k) {
                    span_item *it = &sv.items[vmap[k]];
                    it->gpos_x_advance = (gp[k].x_advance != 0)
                        ? im_font_scale_units(seg_rf, gp[k].x_advance, r0->font_size) : 0;
                    it->x_offset = (gp[k].x_placement != 0)
                        ? im_font_scale_units(seg_rf, gp[k].x_placement, r0->font_size) : 0;
                    it->y_offset = (gp[k].y_placement != 0)
                        ? im_font_scale_units(seg_rf, gp[k].y_placement, r0->font_size) : 0;
                    it->is_attached_mark = gp[k].is_attached_mark;
                    it->gpos_positioned = true;
                }
            }
            alloc.free(alloc.ctx, gg, vis_cnt * sizeof(im_gsub_glyph));
            alloc.free(alloc.ctx, gp, vis_cnt * sizeof(im_gpos_pos));
            alloc.free(alloc.ctx, vmap, vis_cnt * sizeof(size_t));
        }
        ppos = pend;
    }

    alloc.free(alloc.ctx, raw_lbreaks, (raw_count + 1u) * sizeof(uint8_t));
    alloc.free(alloc.ctx, raw_gbreaks, (raw_count + 1u) * sizeof(uint8_t));
    alloc.free(alloc.ctx, raw_items, raw_count * sizeof(span_item));

    if (!ok) {
        shaped_vec_free(&sv);
        return false;
    }

    *out_items = sv.items;
    *out_lbreaks = sv.lbreaks;
    *out_gbreaks = sv.gbreaks;
    *out_count = sv.count;
    *out_cap = sv.cap;
    return true;
}

/* Compute widest unbreakable token in items[seg_start..seg_end) for WrapWholeWords. */
static int64_t measure_widest_token(const span_item *items, uint32_t seg_start, uint32_t seg_end,
                                    const uint8_t *lbreaks, const im_para_run *runs,
                                    const im_para_style *style, im_fixed def_tab,
                                    uint32_t *io_tokens) {
    int64_t widest = 0;
    uint32_t tok_start = seg_start;
    while (tok_start < seg_end) {
        int64_t tok_w = 0;
        int64_t tok_vis_w = 0;
        uint32_t tok_end = tok_start;
        uint32_t prev_vis_idx = UINT32_MAX;
        while (tok_end < seg_end) {
            if (items[tok_end].cp == 0x0009u) {
                int64_t ns = next_tab_stop(tok_w, style, def_tab);
                tok_w = ns;
                prev_vis_idx = tok_end;
            } else if (items[tok_end].cp != 0x00ADu) {
                if (prev_vis_idx != UINT32_MAX && items[prev_vis_idx].cp != 0x0009u) {
                    tok_w += inter_glyph_delta(&items[prev_vis_idx], &items[tok_end], runs);
                }
                tok_w += glyph_step_advance(&items[tok_end], NULL, runs);
                prev_vis_idx = tok_end;
            }
            if (!is_trailing_space_cp(items[tok_end].cp)) tok_vis_w = tok_w;
            ++tok_end;
            if (tok_end < seg_end && lbreaks[tok_end] != IM_BREAK_NONE) break;
        }
        if (io_tokens) ++(*io_tokens);
        if (tok_vis_w > widest) widest = tok_vis_w;
        tok_start = tok_end;
    }
    return widest;
}

/* Lay out a UTF-8 slice [slice_start, slice_end) into blocks/lines/glyphs starting at start_y.
   If is_final_slice is true and the slice ends with a hard break, emits the trailing empty block/line.
   If max_lines_limit > 0, stops and trims at max_lines_limit. */
static bool layout_slice(im_allocator alloc, const char *text, uint32_t text_len,
                         uint32_t slice_start, uint32_t slice_end, bool is_final_slice,
                         const im_para_run *runs, uint32_t run_count,
                         const im_para_style *style, int64_t effective_max_w,
                         int64_t start_y, uint32_t max_lines_limit,
                         block_vec *bvec, line_vec *lvec, glyph_vec *gvec,
                         uint32_t *io_measured_lines, uint32_t *io_measured_tokens) {
    im_fixed def_tab = resolve_default_tab(style, &runs[0]);
    im_para_wrap eff_wrap = (style->whitespace == IM_PARA_WS_PRESERVE_NOWRAP) ? IM_PARA_NO_WRAP : style->wrap;

    span_item *items = NULL;
    uint8_t *lbreaks = NULL;
    uint8_t *gbreaks = NULL;
    size_t cp_count = 0;
    size_t item_cap = 0;
    if (!decode_and_shape_slice(alloc, text, text_len, slice_start, slice_end, runs, run_count, style,
                                NULL, 0u, &items, &lbreaks, &gbreaks, &cp_count, &item_cap)) {
        return false;
    }

    if (cp_count == 0) {
        if (items) alloc.free(alloc.ctx, items, item_cap * sizeof(span_item));
        if (lbreaks) alloc.free(alloc.ctx, lbreaks, (item_cap + 1u) * sizeof(uint8_t));
        if (gbreaks) alloc.free(alloc.ctx, gbreaks, (item_cap + 1u) * sizeof(uint8_t));
        if (is_final_slice && lvec->count == 0) {
            uint32_t b_lstart = lvec->count;
            uint32_t b_gstart = gvec->count;
            uint32_t frun = (run_count > 0) ? find_run_for_byte(runs, run_count, slice_start) : 0;
            uint8_t empty_base = (style->base_dir == IM_BIDI_BASE_RTL) ? 1u : 0u;
            if (!emit_line(lvec, gvec, NULL, 0, 0, slice_start, slice_start,
                           runs, frun, style, def_tab, start_y, empty_base, true, false, frun, slice_start)) {
                return false;
            }
            if (io_measured_lines) ++(*io_measured_lines);
            im_para_block blk;
            zero_bytes(&blk, sizeof(blk));
            blk.byte_start = slice_start;
            blk.byte_end = slice_end;
            blk.byte_next = slice_end;
            blk.line_start = b_lstart;
            blk.line_count = 1u;
            blk.glyph_start = b_gstart;
            blk.glyph_count = 0;
            blk.y_start = start_y;
            blk.height = lvec->data[b_lstart].height;
            blk.base_level = empty_base;
            if (!block_vec_push(bvec, blk)) return false;
        }
        return true;
    }

    bool ok = true;

    int64_t cur_y = start_y;
    uint32_t line_start = 0;
    bool ended_with_hard = false;

    while (ok && line_start < (uint32_t)cp_count) {
        if (max_lines_limit > 0 && lvec->count >= max_lines_limit) break;

        uint32_t seg_end = line_start;
        uint32_t next_after_hard = (uint32_t)cp_count;
        bool has_hard = false;
        while (seg_end < (uint32_t)cp_count) {
            uint32_t cp = items[seg_end].cp;
            if (cp == 0x000Du && seg_end + 1u < (uint32_t)cp_count && items[seg_end + 1u].cp == 0x000Au &&
                lbreaks[seg_end + 2u] == IM_BREAK_MUST) {
                has_hard = true;
                next_after_hard = seg_end + 2u;
                break;
            }
            if (seg_end + 1u < (uint32_t)cp_count && lbreaks[seg_end + 1u] == IM_BREAK_MUST) {
                has_hard = true;
                next_after_hard = seg_end + 1u;
                break;
            }
            if (seg_end + 1u == (uint32_t)cp_count) {
                uint32_t probe[2] = { cp, (uint32_t)'a' };
                uint8_t pbrk[3] = { 0, 0, 0 };
                if (im_breaks_line_with_flags(probe, 2u, IM_BREAK_WINUI_NONE, pbrk, 3u) &&
                    pbrk[1] == IM_BREAK_MUST) {
                    has_hard = true;
                    next_after_hard = seg_end + 1u;
                    break;
                }
            }
            ++seg_end;
        }

        uint32_t blk_bstart = items[line_start].byte_off;
        uint32_t blk_bend = (seg_end > line_start)
            ? (items[seg_end - 1u].byte_off + items[seg_end - 1u].byte_len)
            : blk_bstart;
        uint32_t blk_bnext = (next_after_hard < (uint32_t)cp_count)
            ? items[next_after_hard].byte_off
            : slice_end;
        uint32_t blk_lstart = lvec->count;
        uint32_t blk_gstart = gvec->count;
        int64_t blk_ystart = cur_y;

        int64_t blk_widest_tok = 0;
        if (eff_wrap == IM_PARA_WRAP_WHOLE_WORDS && style->max_width > 0) {
            blk_widest_tok = measure_widest_token(items, line_start, seg_end, lbreaks,
                                                  runs, style, def_tab, io_measured_tokens);
        }

        bool more_after_seg = has_hard || (next_after_hard < (uint32_t)cp_count);
        uint32_t frun = items[line_start].run_idx;
        im_bidi_para blk_bidi;
        zero_bytes(&blk_bidi, sizeof(blk_bidi));
        if (!resolve_para_bidi_normalized(alloc, text + blk_bstart, (size_t)(blk_bend - blk_bstart),
                                          style->whitespace == IM_PARA_WS_COLLAPSE,
                                          style->base_dir, &blk_bidi)) {
            ok = false;
            break;
        }
        uint8_t blk_base_level = blk_bidi.resolved_base;

        if (eff_wrap == IM_PARA_NO_WRAP || style->max_width <= 0) {
            bool is_last_allowed = (max_lines_limit > 0 && lvec->count + 1u == max_lines_limit);
            int64_t vw = 0, fw = 0;
            measure_range(items, line_start, seg_end, runs, style, def_tab, &vw, &fw);
            bool overflow_w = (style->max_width > 0 && vw > (int64_t)style->max_width);
            bool overflow_l = (is_last_allowed && more_after_seg);
            if (style->trim != IM_PARA_TRIM_NONE && style->max_width > 0 && (overflow_w || overflow_l)) {
                uint32_t ell_run = frun;
                uint32_t cut = compute_trim_cut(items, line_start, seg_end, lbreaks, gbreaks,
                                                runs, style, def_tab, (int64_t)style->max_width, &ell_run);
                bool line_has_shape = false;
                if (cut < seg_end) {
                    for (uint32_t qi = line_start; qi < cut; ++qi) {
                        if (font_has_shaping(items[qi].font)) { line_has_shape = true; break; }
                    }
                }
                if (line_has_shape && cut > line_start) {
                    uint16_t egids[3]; im_fixed eadvs[3]; im_fixed ell_w = 0;
                    (void)ellipsis_glyphs(&runs[ell_run], egids, eadvs, &ell_w);
                    span_item *ri = NULL; uint8_t *rlb = NULL, *rgb = NULL; size_t rcnt = 0, rcap = 0;
                    uint32_t tbe = blk_bstart;
                    for (;;) {
                        tbe = (cut > line_start) ? (items[cut - 1u].byte_off + items[cut - 1u].byte_len) : blk_bstart;
                        if (tbe <= blk_bstart) { cut = line_start; break; }
                        ok = decode_and_shape_slice(alloc, text, text_len, blk_bstart, tbe, runs, run_count, style,
                                                    &blk_bidi, blk_bstart, &ri, &rlb, &rgb, &rcnt, &rcap);
                        if (!ok) break;
                        int64_t rvw = 0, rfw = 0;
                        measure_range(ri, 0u, (uint32_t)rcnt, runs, style, def_tab, &rvw, &rfw);
                        if (rvw + (int64_t)ell_w <= (int64_t)style->max_width) break;
                        uint32_t prev_cut = cut - 1u;
                        if (style->trim == IM_PARA_TRIM_WORD_ELLIPSIS) {
                            while (prev_cut > line_start && lbreaks[prev_cut] == IM_BREAK_NONE) --prev_cut;
                            while (prev_cut > line_start && is_trailing_space_cp(items[prev_cut - 1u].cp)) --prev_cut;
                        } else {
                            while (prev_cut > line_start && gbreaks[prev_cut] == IM_BREAK_NONE) --prev_cut;
                        }
                        if (ri) alloc.free(alloc.ctx, ri, rcap * sizeof(span_item));
                        if (rlb) alloc.free(alloc.ctx, rlb, (rcap + 1u) * sizeof(uint8_t));
                        if (rgb) alloc.free(alloc.ctx, rgb, (rcap + 1u) * sizeof(uint8_t));
                        ri = NULL; rlb = NULL; rgb = NULL; rcnt = 0; rcap = 0;
                        cut = prev_cut;
                        if (cut <= line_start) { tbe = blk_bstart; break; }
                    }
                    if (ok) {
                        if (ri) {
                            ok = emit_line(lvec, gvec, ri, 0u, (uint32_t)rcnt, blk_bstart, tbe,
                                           runs, frun, style, def_tab, cur_y, blk_base_level, true, true, ell_run, tbe);
                            alloc.free(alloc.ctx, ri, rcap * sizeof(span_item));
                            if (rlb) alloc.free(alloc.ctx, rlb, (rcap + 1u) * sizeof(uint8_t));
                            if (rgb) alloc.free(alloc.ctx, rgb, (rcap + 1u) * sizeof(uint8_t));
                        } else {
                            ok = emit_line(lvec, gvec, items, line_start, cut, blk_bstart, tbe,
                                           runs, frun, style, def_tab, cur_y, blk_base_level, true, true, ell_run, tbe);
                        }
                    }
                } else {
                    uint32_t be = (cut > line_start) ? (items[cut - 1u].byte_off + items[cut - 1u].byte_len) : blk_bstart;
                    ok = emit_line(lvec, gvec, items, line_start, cut, blk_bstart, be,
                                   runs, frun, style, def_tab, cur_y, blk_base_level, true, true, ell_run, be);
                }
            } else {
                ok = emit_line(lvec, gvec, items, line_start, seg_end, blk_bstart, blk_bend,
                               runs, frun, style, def_tab, cur_y, blk_base_level, true, false, frun, blk_bend);
            }
            if (ok) {
                cur_y += (int64_t)lvec->data[lvec->count - 1u].height;
                if (io_measured_lines) ++(*io_measured_lines);
            }
        } else if (line_start == seg_end) {
            bool is_last_allowed = (max_lines_limit > 0 && lvec->count + 1u == max_lines_limit);
            bool trim_empty = (is_last_allowed && more_after_seg && style->trim != IM_PARA_TRIM_NONE && style->max_width > 0);
            ok = emit_line(lvec, gvec, items, line_start, seg_end, blk_bstart, blk_bstart,
                           runs, frun, style, def_tab, cur_y, blk_base_level, true, trim_empty, frun, blk_bstart);
            if (ok) {
                cur_y += (int64_t)lvec->data[lvec->count - 1u].height;
                if (io_measured_lines) ++(*io_measured_lines);
            }
        } else {
            uint32_t p = line_start;
            while (ok && p < seg_end) {
                if (max_lines_limit > 0 && lvec->count >= max_lines_limit) break;
                bool is_last_allowed = (max_lines_limit > 0 && lvec->count + 1u == max_lines_limit);

                uint32_t best_uax = 0, first_uax = 0, best_gr = 0, first_gr = 0;
                int64_t full_w = 0, last_vis_w = 0;
                bool fits_all = true;
                uint32_t prev_vis_idx = UINT32_MAX;

                for (uint32_t idx = p; idx < seg_end; ++idx) {
                    if (items[idx].cp == 0x0009u) {
                        int64_t ns = next_tab_stop(full_w, style, def_tab);
                        full_w = ns;
                        prev_vis_idx = idx;
                    } else if (items[idx].cp != 0x00ADu) {
                        if (prev_vis_idx != UINT32_MAX && items[prev_vis_idx].cp != 0x0009u) {
                            full_w += inter_glyph_delta(&items[prev_vis_idx], &items[idx], runs);
                        }
                        full_w += glyph_step_advance(&items[idx], NULL, runs);
                        prev_vis_idx = idx;
                    }
                    if (!is_trailing_space_cp(items[idx].cp)) last_vis_w = full_w;
                    uint32_t cand = idx + 1u;
                    bool is_uax = (cand == seg_end) || (lbreaks[cand] != IM_BREAK_NONE);
                    bool is_gr = (cand == seg_end) || (gbreaks[cand] != IM_BREAK_NONE);
                    if (is_uax && first_uax == 0) first_uax = cand;
                    if (is_gr && first_gr == 0) first_gr = cand;

                    if (last_vis_w <= (int64_t)effective_max_w) {
                        if (is_uax) best_uax = cand;
                        if (is_gr) best_gr = cand;
                    } else {
                        fits_all = false;
                        if (eff_wrap == IM_PARA_WRAP_WHOLE_WORDS) {
                            if (first_uax != 0) break;
                        } else {
                            if (first_gr != 0) break;
                        }
                    }
                }

                uint32_t chosen = fits_all ? seg_end : best_uax;
                if (chosen == 0) {
                    if (eff_wrap == IM_PARA_WRAP_WHOLE_WORDS) {
                        chosen = first_uax ? first_uax : seg_end;
                    } else {
                        chosen = best_gr ? best_gr : (first_gr ? first_gr : (p + 1u));
                    }
                }
                while (chosen < seg_end && is_trailing_space_cp(items[chosen].cp)) ++chosen;

                bool line_hard_end = (chosen == seg_end);
                bool has_more = (chosen < seg_end) || more_after_seg;
                uint32_t bs = items[p].byte_off;
                uint32_t be = items[chosen - 1u].byte_off + items[chosen - 1u].byte_len;

                if (is_last_allowed && has_more && style->trim != IM_PARA_TRIM_NONE) {
                    /* Match WinUI 3 TextBlock (TextWrapping=Wrap + MaxLines): trim within the
                       wrapped line [p, chosen) rather than pulling characters from the next hidden line. */
                    uint32_t trim_end = chosen;
                    while (trim_end > p && is_trailing_space_cp(items[trim_end - 1u].cp)) --trim_end;
                    uint32_t ell_run = items[p].run_idx;
                    uint32_t cut = compute_trim_cut(items, p, trim_end, lbreaks, gbreaks,
                                                    runs, style, def_tab, effective_max_w, &ell_run);
                    uint32_t tbe = (cut > p) ? (items[cut - 1u].byte_off + items[cut - 1u].byte_len) : bs;
                    bool line_has_shape = false;
                    if (p > line_start || cut < seg_end) {
                        for (uint32_t qi = p; qi < cut; ++qi) {
                            if (font_has_shaping(items[qi].font)) { line_has_shape = true; break; }
                        }
                    }
                    if (line_has_shape && tbe > bs) {
                        uint16_t egids[3]; im_fixed eadvs[3]; im_fixed ell_w = 0;
                        (void)ellipsis_glyphs(&runs[ell_run], egids, eadvs, &ell_w);
                        span_item *ri = NULL; uint8_t *rlb = NULL, *rgb = NULL; size_t rcnt = 0, rcap = 0;
                        for (;;) {
                            tbe = (cut > p) ? (items[cut - 1u].byte_off + items[cut - 1u].byte_len) : bs;
                            if (tbe <= bs) { cut = p; break; }
                            ok = decode_and_shape_slice(alloc, text, text_len, bs, tbe, runs, run_count, style,
                                                        &blk_bidi, blk_bstart, &ri, &rlb, &rgb, &rcnt, &rcap);
                            if (!ok) break;
                            int64_t rvw = 0, rfw = 0;
                            measure_range(ri, 0u, (uint32_t)rcnt, runs, style, def_tab, &rvw, &rfw);
                            if (rvw + (int64_t)ell_w <= effective_max_w) break;
                            uint32_t prev_cut = cut - 1u;
                            if (style->trim == IM_PARA_TRIM_WORD_ELLIPSIS) {
                                while (prev_cut > p && lbreaks[prev_cut] == IM_BREAK_NONE) --prev_cut;
                                while (prev_cut > p && is_trailing_space_cp(items[prev_cut - 1u].cp)) --prev_cut;
                            } else {
                                while (prev_cut > p && gbreaks[prev_cut] == IM_BREAK_NONE) --prev_cut;
                            }
                            if (ri) alloc.free(alloc.ctx, ri, rcap * sizeof(span_item));
                            if (rlb) alloc.free(alloc.ctx, rlb, (rcap + 1u) * sizeof(uint8_t));
                            if (rgb) alloc.free(alloc.ctx, rgb, (rcap + 1u) * sizeof(uint8_t));
                            ri = NULL; rlb = NULL; rgb = NULL; rcnt = 0; rcap = 0;
                            cut = prev_cut;
                            if (cut <= p) { tbe = bs; break; }
                        }
                        if (ok) {
                            if (ri) {
                                ok = emit_line(lvec, gvec, ri, 0u, (uint32_t)rcnt, bs, tbe,
                                               runs, items[p].run_idx, style, def_tab, cur_y, blk_base_level, true, true, ell_run, tbe);
                                alloc.free(alloc.ctx, ri, rcap * sizeof(span_item));
                                if (rlb) alloc.free(alloc.ctx, rlb, (rcap + 1u) * sizeof(uint8_t));
                                if (rgb) alloc.free(alloc.ctx, rgb, (rcap + 1u) * sizeof(uint8_t));
                            } else {
                                ok = emit_line(lvec, gvec, items, p, cut, bs, tbe,
                                               runs, items[p].run_idx, style, def_tab, cur_y, blk_base_level, true, true, ell_run, tbe);
                            }
                        }
                    } else {
                        ok = emit_line(lvec, gvec, items, p, cut, bs, tbe,
                                       runs, items[p].run_idx, style, def_tab, cur_y, blk_base_level, true, true, ell_run, tbe);
                    }
                    if (ok) {
                        cur_y += (int64_t)lvec->data[lvec->count - 1u].height;
                        if (io_measured_lines) ++(*io_measured_lines);
                    }
                    break;
                }

                bool line_has_shape = false;
                if (p > line_start || chosen < seg_end) {
                    for (uint32_t qi = p; qi < chosen; ++qi) {
                        if (font_has_shaping(items[qi].font)) { line_has_shape = true; break; }
                    }
                }
                if (line_has_shape && be > bs) {
                    span_item *ri = NULL; uint8_t *rlb = NULL, *rgb = NULL; size_t rcnt = 0, rcap = 0;
                    for (;;) {
                        be = items[chosen - 1u].byte_off + items[chosen - 1u].byte_len;
                        line_hard_end = (chosen == seg_end);
                        ok = decode_and_shape_slice(alloc, text, text_len, bs, be, runs, run_count, style,
                                                    &blk_bidi, blk_bstart, &ri, &rlb, &rgb, &rcnt, &rcap);
                        if (!ok) break;
                        int64_t rvw = 0, rfw = 0;
                        measure_range(ri, 0u, (uint32_t)rcnt, runs, style, def_tab, &rvw, &rfw);
                        if (rvw <= effective_max_w) break;
                        /* Retreat to previous legal break boundary for the active wrapping policy,
                           preserving the oversized single-word / single-grapheme exception. */
                        uint32_t vis_end = chosen;
                        while (vis_end > p && is_trailing_space_cp(items[vis_end - 1u].cp)) --vis_end;
                        uint32_t prev_b = (vis_end > p) ? (vis_end - 1u) : p;
                        if (eff_wrap == IM_PARA_WRAP_WHOLE_WORDS) {
                            while (prev_b > p && lbreaks[prev_b] == IM_BREAK_NONE) --prev_b;
                        } else {
                            uint32_t prev_uax = prev_b;
                            while (prev_uax > p && lbreaks[prev_uax] == IM_BREAK_NONE) --prev_uax;
                            if (prev_uax > p) {
                                prev_b = prev_uax;
                            } else {
                                while (prev_b > p && gbreaks[prev_b] == IM_BREAK_NONE) --prev_b;
                            }
                        }
                        if (prev_b <= p) break; /* Oversized first word/grapheme: keep current slice. */
                        while (prev_b < seg_end && is_trailing_space_cp(items[prev_b].cp)) ++prev_b;
                        if (prev_b >= chosen) break;
                        alloc.free(alloc.ctx, ri, rcap * sizeof(span_item));
                        if (rlb) alloc.free(alloc.ctx, rlb, (rcap + 1u) * sizeof(uint8_t));
                        if (rgb) alloc.free(alloc.ctx, rgb, (rcap + 1u) * sizeof(uint8_t));
                        ri = NULL; rlb = NULL; rgb = NULL; rcnt = 0; rcap = 0;
                        chosen = prev_b;
                    }
                    if (ok && ri) {
                        ok = emit_line(lvec, gvec, ri, 0u, (uint32_t)rcnt, bs, be,
                                       runs, items[p].run_idx, style, def_tab, cur_y, blk_base_level, line_hard_end, false,
                                       items[p].run_idx, be);
                        alloc.free(alloc.ctx, ri, rcap * sizeof(span_item));
                        if (rlb) alloc.free(alloc.ctx, rlb, (rcap + 1u) * sizeof(uint8_t));
                        if (rgb) alloc.free(alloc.ctx, rgb, (rcap + 1u) * sizeof(uint8_t));
                    }
                } else {
                    ok = emit_line(lvec, gvec, items, p, chosen, bs, be,
                                   runs, items[p].run_idx, style, def_tab, cur_y, blk_base_level, line_hard_end, false,
                                   items[p].run_idx, be);
                }
                if (ok) {
                    cur_y += (int64_t)lvec->data[lvec->count - 1u].height;
                    if (io_measured_lines) ++(*io_measured_lines);
                }
                p = chosen;
            }
        }

        if (ok) {
            int64_t blk_max_w = 0;
            for (uint32_t li = blk_lstart; li < lvec->count; ++li) {
                if (lvec->data[li].width > blk_max_w) blk_max_w = lvec->data[li].width;
            }
            im_para_block blk;
            zero_bytes(&blk, sizeof(blk));
            blk.byte_start = blk_bstart;
            blk.byte_end = blk_bend;
            blk.byte_next = blk_bnext;
            blk.line_start = blk_lstart;
            blk.line_count = lvec->count - blk_lstart;
            blk.glyph_start = blk_gstart;
            blk.glyph_count = gvec->count - blk_gstart;
            blk.y_start = blk_ystart;
            blk.height = cur_y - blk_ystart;
            blk.max_line_width = blk_max_w;
            blk.widest_token_w = blk_widest_tok;
            blk.has_hard_break = has_hard;
            blk.base_level = blk_base_level;
            ok = block_vec_push(bvec, blk);
        }
        im_bidi_para_free(alloc, &blk_bidi);

        line_start = next_after_hard;
        ended_with_hard = has_hard && (line_start == (uint32_t)cp_count);
    }

    if (ok && is_final_slice && ended_with_hard &&
        (max_lines_limit == 0 || lvec->count < max_lines_limit)) {
        uint32_t b_lstart = lvec->count;
        uint32_t b_gstart = gvec->count;
        uint32_t last_run = (run_count > 0) ? (run_count - 1u) : 0;
        uint8_t empty_base = (style->base_dir == IM_BIDI_BASE_RTL) ? 1u : 0u;
        ok = emit_line(lvec, gvec, NULL, 0, 0, text_len, text_len,
                       runs, last_run, style, def_tab, cur_y, empty_base, true, false, last_run, text_len);
        if (ok) {
            if (io_measured_lines) ++(*io_measured_lines);
            im_fixed lh = lvec->data[b_lstart].height;
            im_para_block blk;
            zero_bytes(&blk, sizeof(blk));
            blk.byte_start = text_len;
            blk.byte_end = text_len;
            blk.byte_next = text_len;
            blk.line_start = b_lstart;
            blk.line_count = 1u;
            blk.glyph_start = b_gstart;
            blk.glyph_count = 0;
            blk.y_start = cur_y;
            blk.height = lh;
            blk.base_level = empty_base;
            ok = block_vec_push(bvec, blk);
        }
    }

    alloc.free(alloc.ctx, lbreaks, (item_cap + 1u) * sizeof(uint8_t));
    alloc.free(alloc.ctx, gbreaks, (item_cap + 1u) * sizeof(uint8_t));
    alloc.free(alloc.ctx, items, item_cap * sizeof(span_item));
    return ok;
}

/* Compute global WrapWholeWords effective width across text[0..text_len-1]. */
static bool compute_global_effective_width(im_allocator alloc, const char *text, uint32_t text_len,
                                           const im_para_run *runs, uint32_t run_count,
                                           const im_para_style *style, int64_t *out_eff_w,
                                           uint32_t *io_tokens) {
    *out_eff_w = (int64_t)style->max_width;
    im_para_wrap eff_wrap = (style->whitespace == IM_PARA_WS_PRESERVE_NOWRAP) ? IM_PARA_NO_WRAP : style->wrap;
    if (eff_wrap != IM_PARA_WRAP_WHOLE_WORDS || style->max_width <= 0 || text_len == 0) return true;

    im_fixed def_tab = resolve_default_tab(style, &runs[0]);
    span_item *items = NULL;
    uint8_t *lbreaks = NULL;
    uint8_t *gbreaks = NULL;
    size_t cp_count = 0;
    size_t item_cap = 0;
    if (!decode_and_shape_slice(alloc, text, text_len, 0, text_len, runs, run_count, style,
                                NULL, 0u, &items, &lbreaks, &gbreaks, &cp_count, &item_cap)) {
        return false;
    }
    if (cp_count > 0) {
        int64_t w = measure_widest_token(items, 0, (uint32_t)cp_count, lbreaks, runs, style, def_tab, io_tokens);
        if (w > *out_eff_w) *out_eff_w = w;
    }
    if (lbreaks) alloc.free(alloc.ctx, lbreaks, (item_cap + 1u) * sizeof(uint8_t));
    if (gbreaks) alloc.free(alloc.ctx, gbreaks, (item_cap + 1u) * sizeof(uint8_t));
    if (items) alloc.free(alloc.ctx, items, item_cap * sizeof(span_item));
    return true;
}

static bool build_full_internal(im_allocator alloc, const char *text, uint32_t text_len,
                                const im_para_run *runs, uint32_t run_count,
                                const im_para_style *style,
                                block_vec *bvec, line_vec *lvec, glyph_vec *gvec, decor_vec *dvec,
                                int64_t *out_width, int64_t *out_height, int64_t *out_eff_w,
                                uint32_t *out_measured_lines, uint32_t *out_measured_tokens) {
    uint32_t m_lines = 0, m_tokens = 0;
    int64_t eff_w = (int64_t)style->max_width;
    if (!compute_global_effective_width(alloc, text, text_len, runs, run_count, style, &eff_w, &m_tokens)) {
        return false;
    }

    if (!layout_slice(alloc, text, text_len, 0, text_len, true, runs, run_count,
                      style, eff_w, 0, style->max_lines, bvec, lvec, gvec, &m_lines, &m_tokens)) {
        return false;
    }

    int64_t max_line_w = 0;
    for (uint32_t i = 0; i < lvec->count; ++i) {
        if (lvec->data[i].width > max_line_w) max_line_w = lvec->data[i].width;
    }
    int64_t align_w = (style->max_width > 0) ? eff_w : max_line_w;

    for (uint32_t bi = 0; bi < bvec->count; ++bi) {
        im_para_block *blk = &bvec->data[bi];
        blk->decor_start = dvec->count;
        int64_t blk_aligned_max_w = 0;
        for (uint32_t li = blk->line_start; li < blk->line_start + blk->line_count; ++li) {
            im_para_line *ln = &lvec->data[li];
            align_line(ln, gvec->data, text, text_len, style, align_w);
            uint32_t *vis_order = NULL;
            uint32_t vis_cap = 0u;
            if (!reorder_line_glyphs(alloc, text, text_len, ln, gvec->data, &vis_order, &vis_cap)) {
                return false;
            }
            if (ln->width > blk_aligned_max_w) blk_aligned_max_w = ln->width;
            ln->decor_start = dvec->count;
            bool dec_ok = emit_line_decors(dvec, ln, li, gvec->data, vis_order, runs);
            if (vis_order) alloc.free(alloc.ctx, vis_order, (size_t)vis_cap * sizeof(uint32_t));
            if (!dec_ok) return false;
            ln->decor_count = dvec->count - ln->decor_start;
        }
        blk->max_line_width = blk_aligned_max_w;
        blk->decor_count = dvec->count - blk->decor_start;
    }

    int64_t final_w = 0;
    int64_t final_h = 0;
    for (uint32_t i = 0; i < lvec->count; ++i) {
        if (lvec->data[i].width > final_w) final_w = lvec->data[i].width;
        int64_t bot = lvec->data[i].y + (int64_t)lvec->data[i].height;
        if (bot > final_h) final_h = bot;
    }

    *out_width = final_w;
    *out_height = final_h;
    *out_eff_w = eff_w;
    *out_measured_lines = m_lines;
    *out_measured_tokens = m_tokens;
    return true;
}

bool im_paragraph_build(im_paragraph *para, im_allocator alloc,
                        const char *utf8, size_t utf8_len,
                        const im_para_run *runs, uint32_t run_count,
                        const im_para_style *style) {
    if (!para) return false;
    zero_bytes(para, sizeof(*para));
    if (!alloc.alloc || !alloc.realloc || !alloc.free) return false;
    if (!utf8 && utf8_len > 0) return false;
    if (utf8_len > (size_t)(UINT32_MAX - 1u)) return false;
    uint32_t tlen = (uint32_t)utf8_len;
    if (!validate_style(style) || !validate_runs(utf8, tlen, runs, run_count)) return false;

    uint32_t tcap = tlen > 0 ? tlen : 1u;
    char *text_copy = (char *)alloc.alloc(alloc.ctx, (size_t)tcap);
    im_para_run *runs_copy = (im_para_run *)alloc.alloc(alloc.ctx, (size_t)run_count * sizeof(im_para_run));
    im_fixed *tabs_copy = NULL;
    if (style->tab_stop_count > 0) {
        tabs_copy = (im_fixed *)alloc.alloc(alloc.ctx, (size_t)style->tab_stop_count * sizeof(im_fixed));
    }
    if (!text_copy || !runs_copy || (style->tab_stop_count > 0 && !tabs_copy)) {
        if (text_copy) alloc.free(alloc.ctx, text_copy, (size_t)tcap);
        if (runs_copy) alloc.free(alloc.ctx, runs_copy, (size_t)run_count * sizeof(im_para_run));
        if (tabs_copy) alloc.free(alloc.ctx, tabs_copy, (size_t)style->tab_stop_count * sizeof(im_fixed));
        return false;
    }
    if (tlen > 0) copy_bytes(text_copy, utf8, tlen);
    else text_copy[0] = '\0';
    copy_bytes(runs_copy, runs, (size_t)run_count * sizeof(im_para_run));
    if (!clone_run_features(alloc, runs_copy, run_count)) {
        alloc.free(alloc.ctx, text_copy, (size_t)tcap);
        alloc.free(alloc.ctx, runs_copy, (size_t)run_count * sizeof(im_para_run));
        if (tabs_copy) alloc.free(alloc.ctx, tabs_copy, (size_t)style->tab_stop_count * sizeof(im_fixed));
        return false;
    }
    if (tabs_copy) copy_bytes(tabs_copy, style->tab_stops, (size_t)style->tab_stop_count * sizeof(im_fixed));

    im_para_style owned_style = *style;
    owned_style.tab_stops = tabs_copy;

    block_vec bvec = { alloc, NULL, 0, 0 };
    line_vec lvec = { alloc, NULL, 0, 0 };
    glyph_vec gvec = { alloc, NULL, 0, 0 };
    decor_vec dvec = { alloc, NULL, 0, 0 };
    int64_t width = 0, eff_w = 0;
    int64_t height = 0;
    uint32_t m_lines = 0, m_tokens = 0;

    if (!build_full_internal(alloc, text_copy, tlen, runs_copy, run_count, &owned_style,
                             &bvec, &lvec, &gvec, &dvec, &width, &height, &eff_w, &m_lines, &m_tokens)) {
        free_vecs(&bvec, &lvec, &gvec, &dvec);
        free_run_features(alloc, runs_copy, run_count);
        alloc.free(alloc.ctx, text_copy, (size_t)tcap);
        alloc.free(alloc.ctx, runs_copy, (size_t)run_count * sizeof(im_para_run));
        if (tabs_copy) alloc.free(alloc.ctx, tabs_copy, (size_t)style->tab_stop_count * sizeof(im_fixed));
        return false;
    }

    para->alloc = alloc;
    para->text = text_copy;
    para->text_len = tlen;
    para->text_cap = tcap;
    para->runs = runs_copy;
    para->run_count = run_count;
    para->run_cap = run_count;
    para->tab_stops = tabs_copy;
    para->tab_stop_count = style->tab_stop_count;
    para->style = owned_style;
    para->blocks = bvec.data;
    para->block_count = bvec.count;
    para->block_cap = bvec.cap;
    para->lines = lvec.data;
    para->line_count = lvec.count;
    para->line_cap = lvec.cap;
    para->glyphs = gvec.data;
    para->glyph_count = gvec.count;
    para->glyph_cap = gvec.cap;
    para->decors = dvec.data;
    para->decor_count = dvec.count;
    para->decor_cap = dvec.cap;
    para->width = width;
    para->height = height;
    para->effective_max_w = eff_w;
    para->last_measured_lines = m_lines;
    para->last_measured_tokens = m_tokens;
    return true;
}

/* Build spliced runs array after replacing [byte_start, byte_end) with new_len bytes. */
static bool splice_runs(im_allocator alloc, const im_para_run *old_runs, uint32_t old_count,
                        uint32_t old_text_len, uint32_t byte_start, uint32_t byte_end,
                        uint32_t new_len, const im_para_run *new_runs, uint32_t new_run_count,
                        im_para_run **out_runs, uint32_t *out_count, uint32_t *out_cap,
                        int32_t *out_suffix_run_delta) {
    *out_runs = NULL;
    *out_count = 0;
    *out_cap = 0;
    *out_suffix_run_delta = 0;

    uint32_t inherit_idx = (old_text_len == 0) ? 0
        : find_run_for_byte(old_runs, old_count, byte_start < old_text_len ? byte_start : (old_text_len - 1u));
    im_para_run inherit_style = old_runs[inherit_idx];

    uint32_t max_runs = old_count + (new_run_count > 0 ? new_run_count : 1u) + 2u;
    im_para_run *res = (im_para_run *)alloc.alloc(alloc.ctx, (size_t)max_runs * sizeof(im_para_run));
    if (!res) return false;
    uint32_t rc = 0;
    int64_t delta = (int64_t)new_len - (int64_t)(byte_end - byte_start);

    /* Prefix runs strictly before byte_start. */
    uint32_t first_suffix_old = old_count;
    for (uint32_t i = 0; i < old_count; ++i) {
        if (old_runs[i].byte_start < byte_start) {
            im_para_run r = old_runs[i];
            if (r.byte_end > byte_start) r.byte_end = byte_start;
            if (r.byte_end > r.byte_start) res[rc++] = r;
        }
        if (first_suffix_old == old_count && old_runs[i].byte_end > byte_end) {
            first_suffix_old = i;
        }
    }

    /* Inserted runs (coalesce with preceding identical run so inherited edits keep single-run shaping). */
    if (new_len > 0) {
        if (new_run_count > 0) {
            for (uint32_t i = 0; i < new_run_count; ++i) {
                im_para_run r = new_runs[i];
                r.byte_start += byte_start;
                r.byte_end += byte_start;
                if (r.byte_end > r.byte_start) {
                    if (rc > 0 && res[rc - 1u].byte_end == r.byte_start && runs_identical_style(&res[rc - 1u], &r)) {
                        res[rc - 1u].byte_end = r.byte_end;
                    } else {
                        res[rc++] = r;
                    }
                }
            }
        } else {
            im_para_run r = inherit_style;
            r.byte_start = byte_start;
            r.byte_end = byte_start + new_len;
            if (rc > 0 && res[rc - 1u].byte_end == r.byte_start && runs_identical_style(&res[rc - 1u], &r)) {
                res[rc - 1u].byte_end = r.byte_end;
            } else {
                res[rc++] = r;
            }
        }
    }

    uint32_t suffix_new_start = rc;
    bool suffix_started = false;
    /* Suffix runs strictly after byte_end (coalesce first suffix run if identical, updating suffix_new_start). */
    for (uint32_t i = first_suffix_old; i < old_count; ++i) {
        im_para_run r = old_runs[i];
        uint32_t s = (r.byte_start < byte_end) ? byte_end : r.byte_start;
        uint32_t e = r.byte_end;
        if (e > s) {
            r.byte_start = (uint32_t)((int64_t)s + delta);
            r.byte_end = (uint32_t)((int64_t)e + delta);
            if (!suffix_started && rc > 0 && res[rc - 1u].byte_end == r.byte_start &&
                runs_identical_style(&res[rc - 1u], &r)) {
                res[rc - 1u].byte_end = r.byte_end;
                suffix_new_start = rc - 1u;
            } else {
                if (!suffix_started) suffix_new_start = rc;
                res[rc++] = r;
            }
            suffix_started = true;
        }
    }

    /* Empty document retains 1 zero-length run with inherited style. */
    if (rc == 0) {
        im_para_run r = inherit_style;
        r.byte_start = 0;
        r.byte_end = 0;
        res[rc++] = r;
    }

    if (!clone_run_features(alloc, res, rc)) {
        alloc.free(alloc.ctx, res, (size_t)max_runs * sizeof(im_para_run));
        return false;
    }

    *out_runs = res;
    *out_count = rc;
    *out_cap = max_runs;
    *out_suffix_run_delta = (int32_t)suffix_new_start - (int32_t)first_suffix_old;
    return true;
}

bool im_paragraph_edit(im_paragraph *para, uint32_t byte_start, uint32_t byte_end,
                       const char *new_utf8, size_t new_len,
                       const im_para_run *new_runs, uint32_t new_run_count) {
    if (!para || !para->alloc.alloc || !para->alloc.realloc || !para->alloc.free) return false;
    if (byte_start > byte_end || byte_end > para->text_len) return false;
    if (!new_utf8 && new_len > 0) return false;
    if (new_len > (size_t)(UINT32_MAX - 1u)) return false;
    if (!is_utf8_boundary(para->text, para->text_len, byte_start) ||
        !is_utf8_boundary(para->text, para->text_len, byte_end)) {
        return false;
    }
    uint32_t nlen = (uint32_t)new_len;
    if (new_run_count > 0) {
        if (!validate_runs(new_utf8, nlen, new_runs, new_run_count)) return false;
    } else if (new_runs != NULL) {
        return false;
    }

    uint64_t total64 = (uint64_t)para->text_len - (uint64_t)(byte_end - byte_start) + (uint64_t)nlen;
    if (total64 > (uint64_t)(UINT32_MAX - 1u)) return false;
    uint32_t new_text_len = (uint32_t)total64;
    uint32_t new_text_cap = new_text_len > 0 ? new_text_len : 1u;

    im_allocator alloc = para->alloc;
    char *ntext = (char *)alloc.alloc(alloc.ctx, (size_t)new_text_cap);
    if (!ntext) return false;
    if (byte_start > 0) copy_bytes(ntext, para->text, byte_start);
    if (nlen > 0) copy_bytes(ntext + byte_start, new_utf8, nlen);
    if (byte_end < para->text_len) {
        copy_bytes(ntext + byte_start + nlen, para->text + byte_end, para->text_len - byte_end);
    }
    if (new_text_len == 0) ntext[0] = '\0';

    im_para_run *nruns = NULL;
    uint32_t nrun_count = 0, nrun_cap = 0;
    int32_t suffix_run_delta = 0;
    if (!splice_runs(alloc, para->runs, para->run_count, para->text_len,
                     byte_start, byte_end, nlen, new_runs, new_run_count,
                     &nruns, &nrun_count, &nrun_cap, &suffix_run_delta)) {
        alloc.free(alloc.ctx, ntext, (size_t)new_text_cap);
        return false;
    }

    /* Can we use the fast incremental block-splice path?
       Invalidates if default tab width changed (when style.default_tab_width <= 0) or max_lines is binding. */
    im_fixed old_def_tab = resolve_default_tab(&para->style, &para->runs[0]);
    im_fixed new_def_tab = resolve_default_tab(&para->style, &nruns[0]);
    bool max_lines_nonbinding = (para->style.max_lines == 0) ||
        (para->line_count < para->style.max_lines &&
         (para->line_count == 0 || !para->lines[para->line_count - 1u].trimmed));
    bool collapse_safe = (para->style.whitespace != IM_PARA_WS_COLLAPSE);
    if (!collapse_safe && byte_start > 0u) {
        collapse_safe = true;
        uint8_t prev_b = (uint8_t)para->text[byte_start - 1u];
        if (prev_b == ' ' || prev_b == '\t' || prev_b == '\n' || prev_b == '\r') collapse_safe = false;
        if (collapse_safe && byte_end < para->text_len) {
            uint8_t next_b = (uint8_t)para->text[byte_end];
            if (next_b == ' ' || next_b == '\t' || next_b == '\n' || next_b == '\r') collapse_safe = false;
        }
        for (uint32_t k = byte_start; k < byte_end && collapse_safe; ++k) {
            uint8_t c = (uint8_t)para->text[k];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') collapse_safe = false;
        }
        for (size_t k = 0; k < nlen && collapse_safe; ++k) {
            uint8_t c = (uint8_t)ntext[byte_start + k];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') collapse_safe = false;
        }
    }
    bool any_fb = false;
    for (uint32_t i = 0; i < para->run_count && !any_fb; ++i) {
        if (para->runs[i].fallback != NULL) any_fb = true;
    }
    for (uint32_t i = 0; i < nrun_count && !any_fb; ++i) {
        if (nruns[i].fallback != NULL) any_fb = true;
    }
    bool can_incremental =
        !any_fb &&
        collapse_safe &&
        max_lines_nonbinding &&
        (old_def_tab == new_def_tab) &&
        (para->block_count > 0) &&
        (para->style.max_width > 0 || para->style.align == IM_PARA_ALIGN_LEFT) &&
        (new_text_len > 0);

    if (can_incremental) {
        /* Locate affected block range [b0, b1] (inclusive). */
        uint32_t b0 = 0;
        while (b0 + 1u < para->block_count && para->blocks[b0].byte_next <= byte_start) ++b0;
        /* Expand b0 left by 1 if edit starts at block boundary (handles CRLF join/split & separator delete). */
        if (b0 > 0 && byte_start == para->blocks[b0].byte_start) --b0;

        uint32_t b1 = b0;
        while (b1 + 1u < para->block_count && para->blocks[b1].byte_next < byte_end) ++b1;
        /* Expand b1 right by 1 if edit ends on or inside the hard separator of b1. */
        if (b1 + 1u < para->block_count && byte_end >= para->blocks[b1].byte_end) ++b1;

        uint32_t slice_start = para->blocks[b0].byte_start;
        int64_t byte_delta = (int64_t)nlen - (int64_t)(byte_end - byte_start);
        uint32_t slice_end = (uint32_t)((int64_t)para->blocks[b1].byte_next + byte_delta);
        bool is_final_slice = (b1 + 1u == para->block_count);
        int64_t start_y = para->blocks[b0].y_start;

        /* Intra-block soft-wrap splicing: when a single long soft-wrapped paragraph is edited
           without deleting a hard break, start measuring 2 visual lines before the edit so
           lines before it (ASCII space, CJK ideograph, hyphen, or tab breaks) stay untouched
           and tail edits (including inserting a newline) measure < 10 lines. */
        im_para_wrap eff_wrap_pre = (para->style.whitespace == IM_PARA_WS_PRESERVE_NOWRAP)
            ? IM_PARA_NO_WRAP : para->style.wrap;
        bool intra_splice = false;
        uint32_t splice_li = para->blocks[b0].line_start;
        bool blk_has_bidi = (para->style.base_dir != IM_BIDI_BASE_LTR) || (para->blocks[b0].base_level != 0u);
        for (uint32_t k = 0; k < para->blocks[b0].glyph_count && !blk_has_bidi; ++k) {
            if (para->glyphs[para->blocks[b0].glyph_start + k].bidi_level != 0u) blk_has_bidi = true;
        }
        for (uint32_t k = 0; k < nlen && !blk_has_bidi; ++k) {
            if ((uint8_t)new_utf8[k] >= 0x80u) blk_has_bidi = true;
        }
        if (!blk_has_bidi && b0 == b1 && eff_wrap_pre == IM_PARA_WRAP && para->blocks[b0].line_count > 3u &&
            byte_start > para->blocks[b0].byte_start) {
            bool del_hard = false;
            for (uint32_t k = byte_start; k < byte_end && !del_hard; ++k) {
                uint8_t c = (uint8_t)para->text[k];
                if (c == '\n' || c == '\r' || (c == 0xE2u && k + 2u < byte_end && (uint8_t)para->text[k + 1u] == 0x80u &&
                    ((uint8_t)para->text[k + 2u] == 0xA8u || (uint8_t)para->text[k + 2u] == 0xA9u))) del_hard = true;
            }
            if (!del_hard) {
                uint32_t bl0 = para->blocks[b0].line_start;
                uint32_t bl_end = bl0 + para->blocks[b0].line_count;
                uint32_t lo = bl0, hi = bl_end - 1u;
                while (lo < hi) {
                    uint32_t mid = lo + (hi - lo + 1u) / 2u;
                    if (para->lines[mid].byte_start <= byte_start) lo = mid;
                    else hi = mid - 1u;
                }
                uint32_t cand = (lo >= bl0 + 2u) ? (lo - 2u) : bl0;
                if (cand > bl0) {
                    uint32_t sp_byte = para->lines[cand].byte_start;
                    if (sp_byte > para->blocks[b0].byte_start && sp_byte < byte_start) {
                        intra_splice = true;
                        splice_li = cand;
                        slice_start = sp_byte;
                        start_y = para->lines[cand].y;
                    }
                }
            }
        }

        block_vec mid_b = { alloc, NULL, 0, 0 };
        line_vec mid_l = { alloc, NULL, 0, 0 };
        glyph_vec mid_g = { alloc, NULL, 0, 0 };
        decor_vec mid_d = { alloc, NULL, 0, 0 };
        uint32_t m_lines = 0, m_tokens = 0;

        if (!layout_slice(alloc, ntext, new_text_len, slice_start, slice_end, is_final_slice,
                          nruns, nrun_count, &para->style, para->effective_max_w,
                          start_y, 0, &mid_b, &mid_l, &mid_g, &m_lines, &m_tokens)) {
            free_vecs(&mid_b, &mid_l, &mid_g, &mid_d);
            free_run_features(alloc, nruns, nrun_count);
            alloc.free(alloc.ctx, ntext, (size_t)new_text_cap);
            alloc.free(alloc.ctx, nruns, (size_t)nrun_cap * sizeof(im_para_run));
            return false;
        }

        /* Check if WrapWholeWords global effective width changed. */
        bool need_full = false;
        im_para_wrap eff_wrap = (para->style.whitespace == IM_PARA_WS_PRESERVE_NOWRAP)
            ? IM_PARA_NO_WRAP : para->style.wrap;
        if (eff_wrap == IM_PARA_WRAP_WHOLE_WORDS && para->style.max_width > 0) {
            int64_t old_mid_max = 0;
            for (uint32_t bi = b0; bi <= b1; ++bi) {
                if (para->blocks[bi].widest_token_w > old_mid_max) old_mid_max = para->blocks[bi].widest_token_w;
            }
            int64_t new_mid_max = 0;
            for (uint32_t bi = 0; bi < mid_b.count; ++bi) {
                if (mid_b.data[bi].widest_token_w > new_mid_max) new_mid_max = mid_b.data[bi].widest_token_w;
            }
            if (new_mid_max > para->effective_max_w) {
                need_full = true;
            } else if (old_mid_max >= para->effective_max_w && new_mid_max < para->effective_max_w) {
                int64_t global_max = (int64_t)para->style.max_width;
                if (new_mid_max > global_max) global_max = new_mid_max;
                for (uint32_t bi = 0; bi < b0; ++bi) {
                    if (para->blocks[bi].widest_token_w > global_max) global_max = para->blocks[bi].widest_token_w;
                }
                for (uint32_t bi = b1 + 1u; bi < para->block_count; ++bi) {
                    if (para->blocks[bi].widest_token_w > global_max) global_max = para->blocks[bi].widest_token_w;
                }
                if (global_max != para->effective_max_w) need_full = true;
            }
        }

        /* If a nonbinding max_lines would now become binding after the edit, fall back to full rebuild. */
        if (!need_full && para->style.max_lines > 0) {
            uint32_t old_mid_lstart_chk = intra_splice ? splice_li : para->blocks[b0].line_start;
            uint32_t old_suff_lstart_chk = (b1 + 1u < para->block_count) ? para->blocks[b1 + 1u].line_start : para->line_count;
            uint32_t new_tot_lines = old_mid_lstart_chk + mid_l.count + (para->line_count - old_suff_lstart_chk);
            if (new_tot_lines >= para->style.max_lines) need_full = true;
        }
        if (!need_full && intra_splice && mid_b.count == 0u) need_full = true;

        if (!need_full) {
            /* Align and emit decorations for mid lines, caching post-alignment block max_line_width. */
            int64_t align_w = para->effective_max_w;
            uint32_t pref_lines = intra_splice ? splice_li : para->blocks[b0].line_start;
            for (uint32_t bi = 0; bi < mid_b.count; ++bi) {
                im_para_block *blk = &mid_b.data[bi];
                blk->decor_start = mid_d.count;
                int64_t blk_aligned_max_w = 0;
                for (uint32_t li = blk->line_start; li < blk->line_start + blk->line_count; ++li) {
                    im_para_line *ln = &mid_l.data[li];
                    align_line(ln, mid_g.data, ntext, new_text_len, &para->style, align_w);
                    uint32_t *vis_order = NULL;
                    uint32_t vis_cap = 0u;
                    bool line_ok = reorder_line_glyphs(alloc, ntext, new_text_len, ln, mid_g.data, &vis_order, &vis_cap);
                    if (line_ok) {
                        if (ln->width > blk_aligned_max_w) blk_aligned_max_w = ln->width;
                        ln->decor_start = mid_d.count;
                        line_ok = emit_line_decors(&mid_d, ln, pref_lines + li, mid_g.data, vis_order, nruns);
                    }
                    if (vis_order) alloc.free(alloc.ctx, vis_order, (size_t)vis_cap * sizeof(uint32_t));
                    if (!line_ok) {
                        free_vecs(&mid_b, &mid_l, &mid_g, &mid_d);
                        free_run_features(alloc, nruns, nrun_count);
                        alloc.free(alloc.ctx, ntext, (size_t)new_text_cap);
                        alloc.free(alloc.ctx, nruns, (size_t)nrun_cap * sizeof(im_para_run));
                        return false;
                    }
                    ln->decor_count = mid_d.count - ln->decor_start;
                }
                blk->max_line_width = blk_aligned_max_w;
                blk->decor_count = mid_d.count - blk->decor_start;
            }

            /* Assemble combined arrays atomically. */
            uint32_t pref_blocks = b0;
            uint32_t suff_blocks = para->block_count - (b1 + 1u);
            uint32_t tot_blocks = pref_blocks + mid_b.count + suff_blocks;

            uint32_t old_mid_lstart = intra_splice ? splice_li : para->blocks[b0].line_start;
            uint32_t old_suff_lstart = (b1 + 1u < para->block_count) ? para->blocks[b1 + 1u].line_start : para->line_count;
            uint32_t suff_lines = para->line_count - old_suff_lstart;
            uint32_t tot_lines = old_mid_lstart + mid_l.count + suff_lines;

            uint32_t old_mid_gstart = intra_splice ? para->lines[splice_li].glyph_start : para->blocks[b0].glyph_start;
            uint32_t old_suff_gstart = (b1 + 1u < para->block_count) ? para->blocks[b1 + 1u].glyph_start : para->glyph_count;
            uint32_t suff_glyphs = para->glyph_count - old_suff_gstart;
            uint32_t tot_glyphs = old_mid_gstart + mid_g.count + suff_glyphs;

            uint32_t old_mid_dstart = intra_splice ? para->lines[splice_li].decor_start : para->blocks[b0].decor_start;
            uint32_t old_suff_dstart = (b1 + 1u < para->block_count) ? para->blocks[b1 + 1u].decor_start : para->decor_count;
            uint32_t suff_decors = para->decor_count - old_suff_dstart;
            uint32_t tot_decors = old_mid_dstart + mid_d.count + suff_decors;

            im_para_block *nb = tot_blocks ? (im_para_block *)alloc.alloc(alloc.ctx, (size_t)tot_blocks * sizeof(im_para_block)) : NULL;
            im_para_line *nl = tot_lines ? (im_para_line *)alloc.alloc(alloc.ctx, (size_t)tot_lines * sizeof(im_para_line)) : NULL;
            im_para_glyph *ng = tot_glyphs ? (im_para_glyph *)alloc.alloc(alloc.ctx, (size_t)tot_glyphs * sizeof(im_para_glyph)) : NULL;
            im_para_decor_rect *nd = tot_decors ? (im_para_decor_rect *)alloc.alloc(alloc.ctx, (size_t)tot_decors * sizeof(im_para_decor_rect)) : NULL;

            if ((tot_blocks && !nb) || (tot_lines && !nl) || (tot_glyphs && !ng) || (tot_decors && !nd)) {
                if (nb) alloc.free(alloc.ctx, nb, (size_t)tot_blocks * sizeof(im_para_block));
                if (nl) alloc.free(alloc.ctx, nl, (size_t)tot_lines * sizeof(im_para_line));
                if (ng) alloc.free(alloc.ctx, ng, (size_t)tot_glyphs * sizeof(im_para_glyph));
                if (nd) alloc.free(alloc.ctx, nd, (size_t)tot_decors * sizeof(im_para_decor_rect));
                free_vecs(&mid_b, &mid_l, &mid_g, &mid_d);
                free_run_features(alloc, nruns, nrun_count);
                alloc.free(alloc.ctx, ntext, (size_t)new_text_cap);
                alloc.free(alloc.ctx, nruns, (size_t)nrun_cap * sizeof(im_para_run));
                return false;
            }

            /* Prefix copies (unchanged). */
            if (pref_blocks > 0) copy_bytes(nb, para->blocks, (size_t)pref_blocks * sizeof(im_para_block));
            if (old_mid_lstart > 0) copy_bytes(nl, para->lines, (size_t)old_mid_lstart * sizeof(im_para_line));
            if (old_mid_gstart > 0) copy_bytes(ng, para->glyphs, (size_t)old_mid_gstart * sizeof(im_para_glyph));
            if (old_mid_dstart > 0) copy_bytes(nd, para->decors, (size_t)old_mid_dstart * sizeof(im_para_decor_rect));

            /* Middle copies with shifted array indices. */
            int64_t mid_end_y = start_y;
            for (uint32_t i = 0; i < mid_b.count; ++i) {
                im_para_block b = mid_b.data[i];
                if (intra_splice && i == 0) {
                    const im_para_block *ob = &para->blocks[b0];
                    b.byte_start = ob->byte_start;
                    b.line_start = ob->line_start;
                    b.line_count = (splice_li - ob->line_start) + b.line_count;
                    b.glyph_start = ob->glyph_start;
                    b.glyph_count = (old_mid_gstart - ob->glyph_start) + b.glyph_count;
                    b.decor_start = ob->decor_start;
                    b.decor_count = (old_mid_dstart - ob->decor_start) + b.decor_count;
                    b.y_start = ob->y_start;
                    b.height = (mid_b.data[0].y_start + mid_b.data[0].height) - ob->y_start;
                    int64_t mw_b = b.max_line_width;
                    for (uint32_t kli = ob->line_start; kli < splice_li; ++kli) {
                        if (para->lines[kli].width > mw_b) mw_b = para->lines[kli].width;
                    }
                    b.max_line_width = mw_b;
                } else {
                    b.line_start += old_mid_lstart;
                    b.glyph_start += old_mid_gstart;
                    b.decor_start += old_mid_dstart;
                }
                nb[pref_blocks + i] = b;
                mid_end_y = b.y_start + b.height;
            }
            for (uint32_t i = 0; i < mid_l.count; ++i) {
                im_para_line ln = mid_l.data[i];
                ln.glyph_start += old_mid_gstart;
                ln.decor_start += old_mid_dstart;
                nl[old_mid_lstart + i] = ln;
            }
            if (mid_g.count > 0) copy_bytes(ng + old_mid_gstart, mid_g.data, (size_t)mid_g.count * sizeof(im_para_glyph));
            if (mid_d.count > 0) copy_bytes(nd + old_mid_dstart, mid_d.data, (size_t)mid_d.count * sizeof(im_para_decor_rect));

            /* Suffix copies with shifted byte offsets, Y coordinates, and indices. */
            int64_t old_mid_end_y = para->blocks[b1].y_start + para->blocks[b1].height;
            int64_t y_delta = mid_end_y - old_mid_end_y;
            int32_t l_delta = (int32_t)(old_mid_lstart + mid_l.count) - (int32_t)old_suff_lstart;
            int32_t g_delta = (int32_t)(old_mid_gstart + mid_g.count) - (int32_t)old_suff_gstart;
            int32_t d_delta = (int32_t)(old_mid_dstart + mid_d.count) - (int32_t)old_suff_dstart;

            for (uint32_t i = 0; i < suff_blocks; ++i) {
                im_para_block b = para->blocks[b1 + 1u + i];
                b.byte_start = (uint32_t)((int64_t)b.byte_start + byte_delta);
                b.byte_end = (uint32_t)((int64_t)b.byte_end + byte_delta);
                b.byte_next = (uint32_t)((int64_t)b.byte_next + byte_delta);
                b.line_start = (uint32_t)((int32_t)b.line_start + l_delta);
                b.glyph_start = (uint32_t)((int32_t)b.glyph_start + g_delta);
                b.decor_start = (uint32_t)((int32_t)b.decor_start + d_delta);
                b.y_start += y_delta;
                nb[pref_blocks + mid_b.count + i] = b;
            }
            for (uint32_t i = 0; i < suff_lines; ++i) {
                im_para_line ln = para->lines[old_suff_lstart + i];
                ln.byte_start = (uint32_t)((int64_t)ln.byte_start + byte_delta);
                ln.byte_end = (uint32_t)((int64_t)ln.byte_end + byte_delta);
                ln.glyph_start = (uint32_t)((int32_t)ln.glyph_start + g_delta);
                ln.decor_start = (uint32_t)((int32_t)ln.decor_start + d_delta);
                ln.y += y_delta;
                nl[old_mid_lstart + mid_l.count + i] = ln;
            }
            for (uint32_t i = 0; i < suff_glyphs; ++i) {
                im_para_glyph g = para->glyphs[old_suff_gstart + i];
                g.byte_offset = (uint32_t)((int64_t)g.byte_offset + byte_delta);
                g.run_index = (uint32_t)((int32_t)g.run_index + suffix_run_delta);
                g.y += y_delta;
                ng[old_mid_gstart + mid_g.count + i] = g;
            }
            for (uint32_t i = 0; i < suff_decors; ++i) {
                im_para_decor_rect d = para->decors[old_suff_dstart + i];
                d.y += y_delta;
                d.line_index = (uint32_t)((int32_t)d.line_index + l_delta);
                d.run_index = (uint32_t)((int32_t)d.run_index + suffix_run_delta);
                nd[old_mid_dstart + mid_d.count + i] = d;
            }

            int64_t max_w = 0;
            for (uint32_t i = 0; i < tot_blocks; ++i) {
                if (nb[i].max_line_width > max_w) max_w = nb[i].max_line_width;
            }
            int64_t new_h = (tot_blocks > 0) ? (nb[tot_blocks - 1u].y_start + nb[tot_blocks - 1u].height) : 0;

            /* Free old buffers and commit atomically. */
            free_vecs(&mid_b, &mid_l, &mid_g, &mid_d);
            free_run_features(alloc, para->runs, para->run_count);
            alloc.free(alloc.ctx, para->text, (size_t)para->text_cap);
            alloc.free(alloc.ctx, para->runs, (size_t)para->run_cap * sizeof(im_para_run));
            if (para->blocks) alloc.free(alloc.ctx, para->blocks, (size_t)para->block_cap * sizeof(im_para_block));
            if (para->lines) alloc.free(alloc.ctx, para->lines, (size_t)para->line_cap * sizeof(im_para_line));
            if (para->glyphs) alloc.free(alloc.ctx, para->glyphs, (size_t)para->glyph_cap * sizeof(im_para_glyph));
            if (para->decors) alloc.free(alloc.ctx, para->decors, (size_t)para->decor_cap * sizeof(im_para_decor_rect));

            para->text = ntext;
            para->text_len = new_text_len;
            para->text_cap = new_text_cap;
            para->runs = nruns;
            para->run_count = nrun_count;
            para->run_cap = nrun_cap;
            para->blocks = nb;
            para->block_count = tot_blocks;
            para->block_cap = tot_blocks;
            para->lines = nl;
            para->line_count = tot_lines;
            para->line_cap = tot_lines;
            para->glyphs = ng;
            para->glyph_count = tot_glyphs;
            para->glyph_cap = tot_glyphs;
            para->decors = nd;
            para->decor_count = tot_decors;
            para->decor_cap = tot_decors;
            para->width = max_w;
            para->height = new_h;
            para->last_measured_lines = m_lines;
            para->last_measured_tokens = m_tokens;
            return true;
        }
        free_vecs(&mid_b, &mid_l, &mid_g, &mid_d);
    }

    /* Full rebuild fallback (Collapse whitespace, max_lines, empty doc, or WrapWholeWords effective_max_w changed). */
    block_vec bvec = { alloc, NULL, 0, 0 };
    line_vec lvec = { alloc, NULL, 0, 0 };
    glyph_vec gvec = { alloc, NULL, 0, 0 };
    decor_vec dvec = { alloc, NULL, 0, 0 };
    int64_t width = 0, eff_w = 0;
    int64_t height = 0;
    uint32_t m_lines = 0, m_tokens = 0;

    if (!build_full_internal(alloc, ntext, new_text_len, nruns, nrun_count, &para->style,
                             &bvec, &lvec, &gvec, &dvec, &width, &height, &eff_w, &m_lines, &m_tokens)) {
        free_vecs(&bvec, &lvec, &gvec, &dvec);
        free_run_features(alloc, nruns, nrun_count);
        alloc.free(alloc.ctx, ntext, (size_t)new_text_cap);
        alloc.free(alloc.ctx, nruns, (size_t)nrun_cap * sizeof(im_para_run));
        return false;
    }

    free_run_features(alloc, para->runs, para->run_count);
    alloc.free(alloc.ctx, para->text, (size_t)para->text_cap);
    alloc.free(alloc.ctx, para->runs, (size_t)para->run_cap * sizeof(im_para_run));
    if (para->blocks) alloc.free(alloc.ctx, para->blocks, (size_t)para->block_cap * sizeof(im_para_block));
    if (para->lines) alloc.free(alloc.ctx, para->lines, (size_t)para->line_cap * sizeof(im_para_line));
    if (para->glyphs) alloc.free(alloc.ctx, para->glyphs, (size_t)para->glyph_cap * sizeof(im_para_glyph));
    if (para->decors) alloc.free(alloc.ctx, para->decors, (size_t)para->decor_cap * sizeof(im_para_decor_rect));

    para->text = ntext;
    para->text_len = new_text_len;
    para->text_cap = new_text_cap;
    para->runs = nruns;
    para->run_count = nrun_count;
    para->run_cap = nrun_cap;
    para->blocks = bvec.data;
    para->block_count = bvec.count;
    para->block_cap = bvec.cap;
    para->lines = lvec.data;
    para->line_count = lvec.count;
    para->line_cap = lvec.cap;
    para->glyphs = gvec.data;
    para->glyph_count = gvec.count;
    para->glyph_cap = gvec.cap;
    para->decors = dvec.data;
    para->decor_count = dvec.count;
    para->decor_cap = dvec.cap;
    para->width = width;
    para->height = height;
    para->effective_max_w = eff_w;
    para->last_measured_lines = m_lines;
    para->last_measured_tokens = m_tokens;
    return true;
}

void im_paragraph_destroy(im_paragraph *para) {
    if (!para) return;
    if (para->alloc.free) {
        if (para->text) para->alloc.free(para->alloc.ctx, para->text, (size_t)para->text_cap);
        if (para->runs) {
            free_run_features(para->alloc, para->runs, para->run_count);
            para->alloc.free(para->alloc.ctx, para->runs, (size_t)para->run_cap * sizeof(im_para_run));
        }
        if (para->tab_stops) para->alloc.free(para->alloc.ctx, para->tab_stops, (size_t)para->tab_stop_count * sizeof(im_fixed));
        if (para->blocks) para->alloc.free(para->alloc.ctx, para->blocks, (size_t)para->block_cap * sizeof(im_para_block));
        if (para->lines) para->alloc.free(para->alloc.ctx, para->lines, (size_t)para->line_cap * sizeof(im_para_line));
        if (para->glyphs) para->alloc.free(para->alloc.ctx, para->glyphs, (size_t)para->glyph_cap * sizeof(im_para_glyph));
        if (para->decors) para->alloc.free(para->alloc.ctx, para->decors, (size_t)para->decor_cap * sizeof(im_para_decor_rect));
    }
    zero_bytes(para, sizeof(*para));
}

bool im_paragraph_measure(im_allocator alloc, const char *utf8, size_t utf8_len,
                          const im_para_run *runs, uint32_t run_count,
                          const im_para_style *style,
                          int64_t *out_width, int64_t *out_height) {
    im_paragraph tmp;
    if (!im_paragraph_build(&tmp, alloc, utf8, utf8_len, runs, run_count, style)) return false;
    if (out_width) *out_width = tmp.width;
    if (out_height) *out_height = tmp.height;
    im_paragraph_destroy(&tmp);
    return true;
}

static bool rect_in_fx_range(int64_t x, int64_t y, int64_t w, im_fixed h) {
    int64_t lim = (int64_t)30000 * (int64_t)IM_ONE;
    if (x > lim || x + w < -lim) return false;
    if (y > lim || y + (int64_t)h < -lim) return false;
    return true;
}

/* Clip a wide 48.16 decoration rect horizontally to a safe 16.16-representable span
   (width <= 30,000 px, or clamped to [0, surf_w_fx] on identity transforms) so scrolled wide
   highlights and underlines never overflow im_fixed width. */
static bool clip_decor_to_fx(int64_t x, int64_t y, int64_t w, im_fixed h,
                             bool identity_xf, int64_t surf_w_fx,
                             im_fixed *ox, im_fixed *oy, im_fixed *ow) {
    int64_t lim = (int64_t)15000 * (int64_t)IM_ONE;
    if (y > (int64_t)30000 * IM_ONE || y + (int64_t)h < -(int64_t)30000 * IM_ONE) return false;
    int64_t lo = identity_xf ? 0 : -lim;
    int64_t hi = identity_xf ? (surf_w_fx < lim ? surf_w_fx : lim) : lim;
    int64_t x0 = x < lo ? lo : x;
    int64_t x1 = (x + w) > hi ? hi : (x + w);
    if (x1 <= x0) return false;
    *ox = (im_fixed)x0;
    *oy = (im_fixed)y;
    *ow = (im_fixed)(x1 - x0);
    return true;
}

bool im_paragraph_draw(im_surface *surface, im_allocator alloc,
                       const im_paragraph *para, int64_t origin_x, int64_t origin_y) {
    if (!surface || !para) return false;
    int64_t surf_w_fx = (int64_t)surface->width * (int64_t)IM_ONE;
    int64_t surf_h_fx = (int64_t)surface->height * (int64_t)IM_ONE;
    bool identity_xf = (surface->transform == NULL);

    for (uint32_t li = 0; li < para->line_count; ++li) {
        const im_para_line *ln = &para->lines[li];
        int64_t ly = ln->y + origin_y;
        int64_t lbot = ly + (int64_t)ln->height;
        int64_t vmargin = (int64_t)ln->height * 2;
        if (identity_xf && (lbot + vmargin <= 0 || ly - vmargin >= surf_h_fx)) continue;

        /* Pass 1: highlight rectangles behind glyphs. */
        for (uint32_t di = 0; di < ln->decor_count; ++di) {
            const im_para_decor_rect *d = &para->decors[ln->decor_start + di];
            if (d->kind != IM_PARA_DECOR_HIGHLIGHT) continue;
            im_fixed rx = 0, ry = 0, rw = 0;
            if (!clip_decor_to_fx(d->x + origin_x, d->y + origin_y, d->width, d->height, identity_xf, surf_w_fx, &rx, &ry, &rw)) continue;
            im_fill_argb(surface, (im_rect){ rx, ry, sat_add_fx(rx, rw), sat_add_fx(ry, d->height) }, (im_radii){ 0, 0, 0, 0 }, d->color);
        }

        /* Pass 2: glyphs (with generous horizontal overhang margin so italic/overhanging ink is never clipped). */
        const im_font *draw_cached_src = NULL;
        im_fixed draw_cached_sz = 0;
        im_font draw_cached_vf;
        const im_font *draw_cached_use = NULL;
        for (uint32_t gi = 0; gi < ln->glyph_count; ++gi) {
            const im_para_glyph *g = &para->glyphs[ln->glyph_start + gi];
            const im_para_run *r = &para->runs[g->run_index];
            int64_t gx = g->x + (int64_t)g->x_offset + origin_x;
            int64_t gy = g->y - (int64_t)g->y_offset + origin_y;
            int64_t hmargin = (int64_t)r->font_size * 2;
            if (identity_xf && (gx + (int64_t)g->advance + hmargin <= 0 || gx - hmargin >= surf_w_fx)) continue;
            if (!rect_in_fx_range(gx, gy, (int64_t)g->advance, r->font_size)) continue;
            if (g->missing_cp != 0u) {
                if (!im_fallback_draw_missing_glyph(surface, (im_fixed)gx, (im_fixed)gy,
                                                    r->font_size, r->color, g->missing_cp)) {
                    return false;
                }
                continue;
            }
            if (!g->font) continue;
            if (g->font != draw_cached_src || r->font_size != draw_cached_sz) {
                draw_cached_src = g->font;
                draw_cached_sz = r->font_size;
                if (!para_resolve_var_font(g->font, r->font_size, &draw_cached_vf, &draw_cached_use)) {
                    return false;
                }
            }
            if (!im_font_draw_glyph(surface, alloc, draw_cached_use, g->glyph_id,
                                    (im_fixed)gx, (im_fixed)gy, r->font_size, r->color)) {
                return false;
            }
        }

        /* Pass 3: underline and strikethrough on top of glyphs.
           Snap sub-pixel stroke thickness up to 1 px when painting so thin font metrics
           (e.g. 50/2048 em at 16-20 px) never vanish between pixel centers. */
        for (uint32_t di = 0; di < ln->decor_count; ++di) {
            const im_para_decor_rect *d = &para->decors[ln->decor_start + di];
            if (d->kind == IM_PARA_DECOR_HIGHLIGHT) continue;
            im_fixed paint_h = (d->height < IM_ONE) ? IM_ONE : d->height;
            im_fixed rx = 0, ry = 0, rw = 0;
            if (!clip_decor_to_fx(d->x + origin_x, d->y + origin_y, d->width, paint_h, identity_xf, surf_w_fx, &rx, &ry, &rw)) continue;
            im_fill_argb(surface, (im_rect){ rx, ry, sat_add_fx(rx, rw), sat_add_fx(ry, paint_h) }, (im_radii){ 0, 0, 0, 0 }, d->color);
        }
    }
    return true;
}

void im_paragraph_apply_text_scale(const im_para_run *base_runs, im_para_run *out_runs, uint32_t run_count,
                                   const im_para_style *base_style, im_para_style *out_style,
                                   uint32_t text_scale_percent) {
    if (base_runs && out_runs) {
        for (uint32_t i = 0; i < run_count; ++i) {
            out_runs[i] = base_runs[i];
            out_runs[i].font_size = im_scale_text_size(base_runs[i].font_size, text_scale_percent);
        }
    }
    if (base_style && out_style) {
        *out_style = *base_style;
        if (base_style->line_height > 0) {
            out_style->line_height = im_scale_text_size(base_style->line_height, text_scale_percent);
        }
    }
}
