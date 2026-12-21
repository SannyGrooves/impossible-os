/* Impossible UI: caret geometry, hit testing, keyboard navigation, selection rectangles, and host-rate blinking. Portable. */
#include "caret.h"
#include "gsub.h"

/* Clamp 48.16 integer to 16.16 im_fixed range after viewport clipping. */
static im_fixed caret_clamp_fx(int64_t v) {
    if (v > (int64_t)INT32_MAX) return INT32_MAX;
    if (v < (int64_t)INT32_MIN) return INT32_MIN;
    return (im_fixed)v;
}

/* Saturating 64-bit signed addition to prevent signed overflow on extreme 48.16 origins. */
static int64_t caret_sat_add64(int64_t a, int64_t b) {
    if (b > 0 && a > INT64_MAX - b) return INT64_MAX;
    if (b < 0 && a < INT64_MIN - b) return INT64_MIN;
    return a + b;
}

/* Binary search for the im_para_block owning byte_offset (inclusive of its trailing separator). */
static uint32_t find_block_for_offset(const im_paragraph *para, uint32_t byte_offset) {
    if (!para || para->block_count == 0u) return 0u;
    uint32_t lo = 0u;
    uint32_t hi = para->block_count;
    while (lo + 1u < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if (para->blocks[mid].byte_start <= byte_offset) {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    return lo;
}

/* Return true if line ln has purely LTR base direction, all glyphs at level 0, and no invisible format controls. */
static bool line_is_pure_ltr(const im_paragraph *para, const im_para_line *ln) {
    if (ln->base_level != 0u) return false;
    for (uint32_t i = 0u; i < ln->glyph_count; ++i) {
        const im_para_glyph *g = &para->glyphs[ln->glyph_start + i];
        if (g->bidi_level != 0u) return false;
        if (!g->is_ellipsis && g->font == NULL && g->missing_cp == 0u && g->advance == 0) return false;
    }
    return true;
}

/* Return the visual end byte, logical end X, painted visual edges, and non-ellipsis glyph count. */
static void line_visible_bounds(const im_paragraph *para, const im_para_line *ln,
                                uint32_t *out_byte_end, int64_t *out_x_start, int64_t *out_x_end,
                                int64_t *out_vis_min, int64_t *out_vis_max,
                                int64_t *out_painted_min, int64_t *out_painted_max,
                                uint32_t *out_vis_glyphs) {
    uint32_t vg = 0u;
    bool have_vis = false;
    bool have_painted = false;
    int64_t vis_min = ln->x;
    int64_t vis_max = ln->x + ln->width;
    int64_t painted_min = ln->x;
    int64_t painted_max = ln->x + ln->full_width;
    uint32_t b_end = ln->byte_start;
    bool hit_ellipsis = false;
    for (uint32_t i = 0u; i < ln->glyph_count; ++i) {
        const im_para_glyph *g = &para->glyphs[ln->glyph_start + i];
        int64_t gx0 = g->x;
        int64_t gx1 = g->x + (int64_t)g->advance;
        if (!have_painted) {
            painted_min = gx0;
            painted_max = gx1;
            have_painted = true;
        } else {
            if (gx0 < painted_min) painted_min = gx0;
            if (gx1 > painted_max) painted_max = gx1;
        }
        if (g->is_ellipsis || g->byte_len == 0u) {
            hit_ellipsis = true;
            continue;
        }
        if (!hit_ellipsis) {
            ++vg;
            if (!have_vis) {
                vis_min = gx0;
                vis_max = gx1;
                have_vis = true;
            } else {
                if (gx0 < vis_min) vis_min = gx0;
                if (gx1 > vis_max) vis_max = gx1;
            }
            uint32_t ge = g->byte_offset + g->byte_len;
            if (ge > b_end) b_end = ge;
        }
    }
    if (!ln->trimmed) {
        b_end = ln->byte_end;
        if (!have_vis) {
            vis_min = ln->x;
            vis_max = ln->x + ln->full_width;
        }
    }
    int64_t x_start = (ln->base_level != 0u) ? vis_max : vis_min;
    int64_t x_end = (ln->base_level != 0u) ? vis_min : vis_max;
    if (out_byte_end) *out_byte_end = b_end;
    if (out_x_start) *out_x_start = x_start;
    if (out_x_end) *out_x_end = x_end;
    if (out_vis_min) *out_vis_min = vis_min;
    if (out_vis_max) *out_vis_max = vis_max;
    if (out_painted_min) *out_painted_min = painted_min;
    if (out_painted_max) *out_painted_max = painted_max;
    if (out_vis_glyphs) *out_vis_glyphs = vg;
}

static void line_visible_end(const im_paragraph *para, const im_para_line *ln,
                             uint32_t *out_byte_end, int64_t *out_x_end,
                             int64_t *out_painted_end, uint32_t *out_vis_glyphs) {
    line_visible_bounds(para, ln, out_byte_end, NULL, out_x_end, NULL, NULL, NULL, out_painted_end, out_vis_glyphs);
}

/* Single-pass O(N) grapheme boundary cursor over para->text[start..end) using im_breaks_stream. */
typedef struct line_grapheme_cursor {
    im_breaks_stream st;
    const char *text;
    uint32_t pos;
    uint32_t end;
    uint32_t next_break;
    bool eof;
} line_grapheme_cursor;

static uint32_t utf8_step_len(const char *s, uint32_t pos, uint32_t end) {
    if (pos >= end) return 0u;
    uint8_t c = (uint8_t)s[pos];
    uint32_t n = 1u;
    if ((c & 0xE0u) == 0xC0u) n = 2u;
    else if ((c & 0xF0u) == 0xE0u) n = 3u;
    else if ((c & 0xF8u) == 0xF0u) n = 4u;
    if (pos + n > end) n = end - pos;
    return n;
}

static void lgc_advance_to_next_break(line_grapheme_cursor *c) {
    while (!c->eof) {
        uint8_t b = 0u;
        size_t consumed = 0u, written = 0u;
        bool more = false;
        uint32_t scalar_start = c->pos;
        uint32_t step = utf8_step_len(c->text, c->pos, c->end);
        bool is_end = (step == 0u);
        if (!im_breaks_stream_feed(&c->st, c->text + c->pos, (size_t)step, is_end, &b, 1u,
                                   &consumed, &written, &more)) {
            c->next_break = c->end;
            c->eof = true;
            return;
        }
        c->pos += (uint32_t)consumed;
        if (written > 0u && b != IM_BREAK_NONE && scalar_start > c->next_break) {
            c->next_break = scalar_start;
            if (is_end && !more) c->eof = true;
            return;
        }
        if (is_end && !more) {
            c->next_break = c->end;
            c->eof = true;
            return;
        }
    }
    c->next_break = c->end;
}

static void lgc_init(line_grapheme_cursor *c, const char *text, uint32_t start, uint32_t end) {
    im_breaks_stream_init(&c->st, IM_BREAK_KIND_GRAPHEME, IM_BREAK_WINUI_NONE);
    c->text = text;
    c->pos = start;
    c->end = end;
    c->next_break = start;
    c->eof = (text == NULL || start >= end);
}

/* Advance cursor until next_break > byte_offset (O(1) amortized across a forward line scan). */
static uint32_t lgc_cluster_end(line_grapheme_cursor *c, uint32_t byte_offset, uint32_t fallback_end) {
    if (!c->text || byte_offset >= c->end) return fallback_end;
    while (c->next_break <= byte_offset && !c->eof) {
        lgc_advance_to_next_break(c);
    }
    return (c->next_break > byte_offset) ? c->next_break : fallback_end;
}

/* Return interior caret X (48.16) for component comp_idx in [0..comp_total] of a ligature glyph,
   accounting for RTL direction (component 0 starts at visual right cl_x1 when is_rtl is true). */
static int64_t ligature_caret_pos_x(const im_paragraph *para, const im_para_glyph *g0,
                                    int64_t cl_x0, int64_t cl_x1,
                                    uint32_t comp_idx, uint32_t comp_total, bool is_rtl) {
    if (comp_idx == 0u || comp_total <= 1u) return is_rtl ? cl_x1 : cl_x0;
    if (comp_idx >= comp_total) return is_rtl ? cl_x0 : cl_x1;
    im_fixed rel_x = 0;
    const im_para_run *r = (g0->run_index < para->run_count) ? &para->runs[g0->run_index] : NULL;
    const im_font *f = g0->font ? g0->font : (r ? r->font : NULL);
    int64_t off = ((cl_x1 - cl_x0) * (int64_t)comp_idx) / (int64_t)comp_total;
    if (r && f && g0->missing_cp == 0u && im_gsub_ligature_caret_x(f, g0->glyph_id, r->font_size,
                                      g0->advance, comp_idx, comp_total, &rel_x)) {
        off = (int64_t)rel_x;
    }
    return is_rtl ? (cl_x1 - off) : (cl_x0 + off);
}

/* One visual cluster (or ligature sub-component) yielded while iterating a line's non-ellipsis glyphs. */
typedef struct caret_cluster {
    uint32_t byte_start;
    uint32_t byte_end;
    int64_t x0;
    int64_t x1;
    bool is_rtl;
    bool is_invisible;
} caret_cluster;

typedef bool (*caret_cluster_fn)(const caret_cluster *cl, void *ctx);

/* Enumerate all logical clusters (splitting multi-component ligatures into per-component sub-clusters)
   on line_idx in logical order. Stops early if cb returns false. */
static void enumerate_line_clusters(const im_paragraph *para, uint32_t line_idx,
                                    caret_cluster_fn cb, void *ctx) {
    const im_para_line *ln = &para->lines[line_idx];
    uint32_t vis_b_end = ln->byte_start;
    uint32_t vg = 0u;
    line_visible_bounds(para, ln, &vis_b_end, NULL, NULL, NULL, NULL, NULL, NULL, &vg);
    if (vg == 0u) return;

    line_grapheme_cursor lgc;
    uint32_t scan_start = para->glyphs[ln->glyph_start].byte_offset;
    uint32_t scan_end = (vis_b_end <= para->text_len) ? vis_b_end : para->text_len;
    lgc_init(&lgc, para->text, scan_start, scan_end);

    uint32_t i = 0u;
    while (i < vg) {
        const im_para_glyph *g0 = &para->glyphs[ln->glyph_start + i];
        uint32_t cl_start = g0->byte_offset;
        uint32_t cl_end = lgc_cluster_end(&lgc, cl_start, cl_start + g0->byte_len);
        if (cl_end <= cl_start) cl_end = cl_start + g0->byte_len;
        if (g0->byte_offset + g0->byte_len > cl_end) cl_end = g0->byte_offset + g0->byte_len;

        int64_t cl_x0 = g0->x;
        int64_t cl_x1 = g0->x + (int64_t)g0->advance;
        bool is_rtl = ((g0->bidi_level & 1u) != 0u);
        bool all_invis = (g0->font == NULL && g0->missing_cp == 0u && g0->advance == 0);
        uint32_t j = i + 1u;
        while (j < vg) {
            const im_para_glyph *gj = &para->glyphs[ln->glyph_start + j];
            if (gj->byte_offset >= cl_end) break;
            if (gj->x < cl_x0) cl_x0 = gj->x;
            int64_t end_x = gj->x + (int64_t)gj->advance;
            if (end_x > cl_x1) cl_x1 = end_x;
            if (gj->byte_offset + gj->byte_len > cl_end) {
                cl_end = gj->byte_offset + gj->byte_len;
            }
            if (!(gj->font == NULL && gj->missing_cp == 0u && gj->advance == 0)) all_invis = false;
            ++j;
        }

        if (!all_invis && g0->ligature_components >= 2u && para->text && cl_end > cl_start) {
            uint32_t limit = (cl_end <= para->text_len) ? cl_end : para->text_len;
            const char *cl_txt = para->text + cl_start;
            size_t cl_len = (size_t)(limit - cl_start);
            uint32_t comp_total = 0u;
            size_t cur_loc = 0u;
            while (cur_loc < cl_len) {
                size_t nxt_loc = im_breaks_next_grapheme(cl_txt, cl_len, cur_loc);
                if (nxt_loc <= cur_loc) break;
                ++comp_total;
                cur_loc = nxt_loc;
            }
            if (comp_total >= 2u) {
                cur_loc = 0u;
                for (uint32_t c = 0u; c < comp_total; ++c) {
                    size_t nxt_loc = im_breaks_next_grapheme(cl_txt, cl_len, cur_loc);
                    uint32_t sub_b0 = cl_start + (uint32_t)cur_loc;
                    uint32_t sub_b1 = cl_start + (uint32_t)((nxt_loc > cur_loc) ? nxt_loc : cl_len);
                    int64_t sx0 = ligature_caret_pos_x(para, g0, cl_x0, cl_x1, c, comp_total, is_rtl);
                    int64_t sx1 = ligature_caret_pos_x(para, g0, cl_x0, cl_x1, c + 1u, comp_total, is_rtl);
                    caret_cluster sc;
                    sc.byte_start = sub_b0;
                    sc.byte_end = sub_b1;
                    sc.x0 = (sx0 <= sx1) ? sx0 : sx1;
                    sc.x1 = (sx0 <= sx1) ? sx1 : sx0;
                    sc.is_rtl = is_rtl;
                    sc.is_invisible = false;
                    if (!cb(&sc, ctx)) return;
                    cur_loc = (nxt_loc > cur_loc) ? nxt_loc : cl_len;
                }
                i = j;
                continue;
            }
        }

        caret_cluster cl;
        cl.byte_start = cl_start;
        cl.byte_end = cl_end;
        cl.x0 = cl_x0;
        cl.x1 = cl_x1;
        cl.is_rtl = is_rtl;
        cl.is_invisible = all_invis;
        if (!cb(&cl, ctx)) return;
        i = j;
    }
}

typedef struct x_for_pos_ctx {
    im_caret_pos pos;
    bool have_prev;
    caret_cluster prev_cl;
    bool have_next;
    caret_cluster next_cl;
    bool have_inside;
    caret_cluster inside_cl;
    bool have_first_vis;
    caret_cluster first_vis;
    bool have_last_vis;
    caret_cluster last_vis;
} x_for_pos_ctx;

static bool x_for_pos_cb(const caret_cluster *cl, void *vctx) {
    x_for_pos_ctx *c = (x_for_pos_ctx *)vctx;
    if (cl->is_invisible) return true;
    if (!c->have_first_vis) {
        c->first_vis = *cl;
        c->have_first_vis = true;
    }
    c->last_vis = *cl;
    c->have_last_vis = true;
    uint32_t off = c->pos.byte_offset;
    if (cl->byte_end <= off) {
        c->prev_cl = *cl;
        c->have_prev = true;
    }
    if (!c->have_next && cl->byte_start >= off) {
        c->next_cl = *cl;
        c->have_next = true;
    }
    if (!c->have_inside && cl->byte_start <= off && off < cl->byte_end) {
        c->inside_cl = *cl;
        c->have_inside = true;
    }
    return true;
}

/* Compute the 48.16 horizontal X for pos (preserving affinity at direction boundaries) on line_idx. */
static int64_t x_for_pos_on_line(const im_paragraph *para, uint32_t line_idx, im_caret_pos pos) {
    const im_para_line *ln = &para->lines[line_idx];
    uint32_t vis_b_end = ln->byte_start;
    int64_t vis_x_start = ln->x;
    int64_t vis_x_end = ln->x;
    uint32_t vg = 0u;
    line_visible_bounds(para, ln, &vis_b_end, &vis_x_start, &vis_x_end, NULL, NULL, NULL, NULL, &vg);

    if (vg == 0u) return vis_x_start;

    if (line_is_pure_ltr(para, ln)) {
        uint32_t byte_offset = pos.byte_offset;
        if (byte_offset <= para->glyphs[ln->glyph_start].byte_offset) return para->glyphs[ln->glyph_start].x;
        if (byte_offset >= vis_b_end) return vis_x_end;

        line_grapheme_cursor lgc;
        uint32_t scan_start = para->glyphs[ln->glyph_start].byte_offset;
        uint32_t scan_end = (vis_b_end <= para->text_len) ? vis_b_end : para->text_len;
        lgc_init(&lgc, para->text, scan_start, scan_end);

        uint32_t i = 0u;
        while (i < vg) {
            const im_para_glyph *g0 = &para->glyphs[ln->glyph_start + i];
            uint32_t cl_start = g0->byte_offset;
            uint32_t cl_end = lgc_cluster_end(&lgc, cl_start, cl_start + g0->byte_len);
            if (cl_end <= cl_start) cl_end = cl_start + g0->byte_len;
            if (g0->byte_offset + g0->byte_len > cl_end) cl_end = g0->byte_offset + g0->byte_len;

            int64_t cl_x0 = g0->x;
            int64_t cl_x1 = g0->x + (int64_t)g0->advance;
            uint32_t j = i + 1u;
            while (j < vg) {
                const im_para_glyph *gj = &para->glyphs[ln->glyph_start + j];
                if (gj->byte_offset >= cl_end) break;
                int64_t end_x = gj->x + (int64_t)gj->advance;
                if (end_x > cl_x1) cl_x1 = end_x;
                if (gj->byte_offset + gj->byte_len > cl_end) {
                    cl_end = gj->byte_offset + gj->byte_len;
                }
                ++j;
            }

            if (byte_offset <= cl_start) return cl_x0;
            if (byte_offset < cl_end) {
                if (g0->ligature_components >= 2u && para->text && cl_end > cl_start) {
                    uint32_t limit = (cl_end <= para->text_len) ? cl_end : para->text_len;
                    uint32_t comp_total = 0u;
                    uint32_t comp_idx = 0u;
                    uint32_t cur = cl_start;
                    while (cur < limit) {
                        size_t nxt = im_breaks_next_grapheme(para->text, (size_t)limit, (size_t)cur);
                        if (nxt <= (size_t)cur) break;
                        ++comp_total;
                        if ((uint32_t)nxt <= byte_offset) comp_idx = comp_total;
                        cur = (uint32_t)nxt;
                    }
                    if (comp_total < 2u) comp_total = (uint32_t)g0->ligature_components;
                    return ligature_caret_pos_x(para, g0, cl_x0, cl_x1, comp_idx, comp_total, false);
                }
                return cl_x0;
            }
            if (byte_offset == cl_end) return cl_x1;
            if (j < vg && byte_offset < para->glyphs[ln->glyph_start + j].byte_offset) {
                return cl_x1;
            }
            i = j;
        }
        return vis_x_end;
    }

    x_for_pos_ctx ctx;
    ctx.pos = pos;
    ctx.have_prev = false;
    ctx.have_next = false;
    ctx.have_inside = false;
    ctx.have_first_vis = false;
    ctx.have_last_vis = false;
    enumerate_line_clusters(para, line_idx, x_for_pos_cb, &ctx);

    if (!ctx.have_first_vis) return vis_x_start;
    if (pos.byte_offset <= ctx.first_vis.byte_start) {
        return ctx.first_vis.is_rtl ? ctx.first_vis.x1 : ctx.first_vis.x0;
    }
    if (pos.byte_offset >= vis_b_end) {
        if (pos.affinity == IM_CARET_TRAILING && ctx.have_last_vis) {
            return ctx.last_vis.is_rtl ? ctx.last_vis.x0 : ctx.last_vis.x1;
        }
        return vis_x_end;
    }
    if (pos.affinity == IM_CARET_TRAILING && ctx.have_prev) {
        return ctx.prev_cl.is_rtl ? ctx.prev_cl.x0 : ctx.prev_cl.x1;
    }
    if (ctx.have_inside) {
        return ctx.inside_cl.is_rtl ? ctx.inside_cl.x1 : ctx.inside_cl.x0;
    }
    if (ctx.have_next) {
        return ctx.next_cl.is_rtl ? ctx.next_cl.x1 : ctx.next_cl.x0;
    }
    if (ctx.have_prev) {
        return ctx.prev_cl.is_rtl ? ctx.prev_cl.x0 : ctx.prev_cl.x1;
    }
    return vis_x_end;
}

/* Resolve which laid-out visual line owns pos (honoring TRAILING vs LEADING at soft-wrap boundaries). */
static uint32_t find_line_for_pos(const im_paragraph *para, im_caret_pos pos) {
    uint32_t off = pos.byte_offset;
    uint32_t lc = para->line_count;
    if (lc <= 1u) return 0u;

    for (uint32_t i = 0u; i < lc; ++i) {
        const im_para_line *ln = &para->lines[i];
        if (off < ln->byte_start) {
            return (i > 0u) ? (i - 1u) : 0u;
        }
        if (off < ln->byte_end) {
            return i;
        }
        if (off == ln->byte_end) {
            if (i + 1u < lc && !ln->hard_break_after && para->lines[i + 1u].byte_start == off) {
                return (pos.affinity == IM_CARET_TRAILING) ? i : (i + 1u);
            }
            return i;
        }
        if (i + 1u < lc && off < para->lines[i + 1u].byte_start) {
            return i;
        }
    }
    return lc - 1u;
}

/* Clip a 48.16 rectangle against the surface viewport (identity transform only) and fill it if non-empty. */
static bool fill_clipped_rect(im_surface *surface, int64_t x0, int64_t y0, int64_t x1, int64_t y1, uint32_t argb) {
    if (!surface) return false;
    if (surface->transform == NULL) {
        int64_t vw = (int64_t)surface->width * (int64_t)IM_ONE;
        int64_t vh = (int64_t)surface->height * (int64_t)IM_ONE;
        if (x1 <= 0 || y1 <= 0 || x0 >= vw || y0 >= vh) return true;
        if (x0 < 0) x0 = 0;
        if (y0 < 0) y0 = 0;
        if (x1 > vw) x1 = vw;
        if (y1 > vh) y1 = vh;
    }
    if (x1 <= x0 || y1 <= y0) return true;
    im_rect r;
    r.left = caret_clamp_fx(x0);
    r.top = caret_clamp_fx(y0);
    r.right = caret_clamp_fx(x1);
    r.bottom = caret_clamp_fx(y1);
    im_radii zero_radii = { 0 };
    im_fill_argb(surface, r, zero_radii, argb);
    return true;
}

typedef bool (*sel_rect_emit_fn)(const im_caret_sel_rect *sr, void *ctx);

typedef struct sel_sweep_ctx {
    uint32_t a;
    uint32_t b;
    int64_t min_x;
    bool have_min_x;
    bool found;
    int64_t best_x0;
    int64_t best_x1;
} sel_sweep_ctx;

#ifdef IM_HOST_TEST
uint64_t im_caret_sel_cluster_visits = 0u;
#endif

static bool sel_find_next_cb(const caret_cluster *cl, void *vctx) {
    sel_sweep_ctx *c = (sel_sweep_ctx *)vctx;
#ifdef IM_HOST_TEST
    ++im_caret_sel_cluster_visits;
#endif
    if (cl->is_invisible || cl->x1 <= cl->x0) return true;
    if (!(cl->byte_start < c->b && cl->byte_end > c->a)) return true;
    if (c->have_min_x && cl->x0 < c->min_x) return true;
    if (!c->found || cl->x0 < c->best_x0 || (cl->x0 == c->best_x0 && cl->x1 > c->best_x1)) {
        c->found = true;
        c->best_x0 = cl->x0;
        c->best_x1 = cl->x1;
    }
    return true;
}

typedef struct sel_grow_ctx {
    uint32_t a;
    uint32_t b;
    int64_t x0;
    int64_t x1;
    bool grew;
} sel_grow_ctx;

static bool sel_grow_cb(const caret_cluster *cl, void *vctx) {
    sel_grow_ctx *c = (sel_grow_ctx *)vctx;
#ifdef IM_HOST_TEST
    ++im_caret_sel_cluster_visits;
#endif
    if (cl->is_invisible || cl->x1 <= cl->x0) return true;
    if (!(cl->byte_start < c->b && cl->byte_end > c->a)) return true;
    if (cl->x0 <= c->x1 && cl->x1 >= c->x0) {
        if (cl->x0 < c->x0) { c->x0 = cl->x0; c->grew = true; }
        if (cl->x1 > c->x1) { c->x1 = cl->x1; c->grew = true; }
    }
    return true;
}

typedef struct sel_fast_span {
    int64_t x0;
    int64_t x1;
} sel_fast_span;

typedef struct sel_fast_ctx {
    uint32_t a;
    uint32_t b;
    sel_fast_span spans[256];
    uint32_t count;
    bool overflow;
} sel_fast_ctx;

static bool sel_fast_cb(const caret_cluster *cl, void *vctx) {
    sel_fast_ctx *c = (sel_fast_ctx *)vctx;
#ifdef IM_HOST_TEST
    ++im_caret_sel_cluster_visits;
#endif
    if (cl->is_invisible || cl->x1 <= cl->x0) return true;
    if (!(cl->byte_start < c->b && cl->byte_end > c->a)) return true;
    /* Maintain spans[0..count) sorted by x0 and mutually disjoint so contiguous selections
       coalesce in O(1) amortized time even across alternating RTL/LTR runs. */
    if (c->count > 0u) {
        sel_fast_span *last = &c->spans[c->count - 1u];
        if (cl->x0 >= last->x0) {
            if (cl->x0 <= last->x1) {
                if (cl->x1 > last->x1) last->x1 = cl->x1;
                return true;
            }
            if (c->count < 256u) {
                c->spans[c->count].x0 = cl->x0;
                c->spans[c->count].x1 = cl->x1;
                ++c->count;
                return true;
            }
            c->overflow = true;
            return false;
        }
    }
    uint32_t lo = 0u, hi = c->count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if (c->spans[mid].x1 < cl->x0) lo = mid + 1u;
        else hi = mid;
    }
    uint32_t idx = lo;
    if (idx < c->count && c->spans[idx].x0 <= cl->x1) {
        int64_t nx0 = (cl->x0 < c->spans[idx].x0) ? cl->x0 : c->spans[idx].x0;
        int64_t nx1 = (cl->x1 > c->spans[idx].x1) ? cl->x1 : c->spans[idx].x1;
        uint32_t end = idx + 1u;
        while (end < c->count && c->spans[end].x0 <= nx1) {
            if (c->spans[end].x1 > nx1) nx1 = c->spans[end].x1;
            ++end;
        }
        c->spans[idx].x0 = nx0;
        c->spans[idx].x1 = nx1;
        uint32_t remove_n = end - (idx + 1u);
        if (remove_n > 0u) {
            for (uint32_t k = end; k < c->count; ++k) {
                c->spans[k - remove_n] = c->spans[k];
            }
            c->count -= remove_n;
        }
        return true;
    }
    if (c->count >= 256u) {
        c->overflow = true;
        return false;
    }
    for (uint32_t k = c->count; k > idx; --k) {
        c->spans[k] = c->spans[k - 1u];
    }
    c->spans[idx].x0 = cl->x0;
    c->spans[idx].x1 = cl->x1;
    ++c->count;
    return true;
}

/* Shared per-line selection rectangle enumerator used by both im_caret_selection_rects and im_caret_draw_selection.
   Uses an O(N) single-pass coalescing buffer for <= 64 disjoint runs and falls back to O(1)-space sweep beyond 64. */
static bool enumerate_line_selection_rects(const im_paragraph *para, uint32_t li, uint32_t a, uint32_t b,
                                           sel_rect_emit_fn emit_fn, void *ctx) {
    const im_para_line *ln = &para->lines[li];
    uint32_t lc = para->line_count;
    uint32_t span_end = (li + 1u < lc && ln->hard_break_after)
        ? para->lines[li + 1u].byte_start
        : ln->byte_end;
    bool text_overlap = (a < ln->byte_end && b > ln->byte_start);
    bool hard_break_selected = (span_end > ln->byte_end && a <= ln->byte_end && b >= span_end);
    if (!text_overlap && !hard_break_selected) return true;

    if (line_is_pure_ltr(para, ln)) {
        uint32_t s0 = (a > ln->byte_start) ? a : ln->byte_start;
        uint32_t s1 = (b < ln->byte_end) ? b : ln->byte_end;
        int64_t x0 = x_for_pos_on_line(para, li, (im_caret_pos){ s0, IM_CARET_LEADING });
        int64_t x1 = x_for_pos_on_line(para, li, (im_caret_pos){ s1, IM_CARET_LEADING });
        if (hard_break_selected && x1 == x0) {
            x1 += (int64_t)IM_ONE;
        }
        if (x1 <= x0) return true;
        im_caret_sel_rect sr = { x0, ln->y, x1 - x0, ln->height, li };
        return emit_fn(&sr, ctx);
    }

    uint32_t emitted = 0u;
    sel_fast_ctx fctx;
    fctx.a = a;
    fctx.b = b;
    fctx.count = 0u;
    fctx.overflow = false;
    enumerate_line_clusters(para, li, sel_fast_cb, &fctx);
    if (!fctx.overflow) {
        for (uint32_t i = 0u; i < fctx.count; ++i) {
            int64_t sx0 = fctx.spans[i].x0;
            int64_t sx1 = fctx.spans[i].x1;
            if (sx1 > sx0) {
                im_caret_sel_rect sr = { sx0, ln->y, sx1 - sx0, ln->height, li };
                if (!emit_fn(&sr, ctx)) return false;
                ++emitted;
            }
        }
    } else {
        int64_t min_x = 0;
        bool have_min_x = false;
        for (;;) {
            sel_sweep_ctx sw = { a, b, min_x, have_min_x, false, 0, 0 };
            enumerate_line_clusters(para, li, sel_find_next_cb, &sw);
            if (!sw.found) break;

            sel_grow_ctx gr = { a, b, sw.best_x0, sw.best_x1, false };
            do {
                gr.grew = false;
                enumerate_line_clusters(para, li, sel_grow_cb, &gr);
            } while (gr.grew);

            if (gr.x1 > gr.x0) {
                im_caret_sel_rect sr = { gr.x0, ln->y, gr.x1 - gr.x0, ln->height, li };
                if (!emit_fn(&sr, ctx)) return false;
                ++emitted;
            }
            if (have_min_x && gr.x1 <= min_x) break;
            min_x = gr.x1;
            have_min_x = true;
        }
    }

    if (emitted == 0u && hard_break_selected) {
        int64_t stub_x = x_for_pos_on_line(para, li, (im_caret_pos){ ln->byte_end, IM_CARET_LEADING });
        im_caret_sel_rect sr = { stub_x, ln->y, (int64_t)IM_ONE, ln->height, li };
        if (!emit_fn(&sr, ctx)) return false;
    }
    return true;
}

im_caret_pos im_caret_normalize_pos(const im_paragraph *para, im_caret_pos pos) {
    im_caret_pos out = pos;
    if (!para) {
        out.byte_offset = 0u;
        out.affinity = IM_CARET_LEADING;
        return out;
    }
    if (out.byte_offset > para->text_len) {
        out.byte_offset = para->text_len;
        out.affinity = IM_CARET_LEADING;
    }
    if (para->block_count == 0u || !para->text) {
        out.byte_offset = 0u;
        out.affinity = IM_CARET_LEADING;
        return out;
    }
    uint32_t bi = find_block_for_offset(para, out.byte_offset);
    const im_para_block *blk = &para->blocks[bi];
    if (out.byte_offset < blk->byte_start) {
        return out;
    }
    /* Never sit inside a CRLF separator (between \r and \n). */
    if (out.byte_offset > blk->byte_end && out.byte_offset < blk->byte_next) {
        out.byte_offset = blk->byte_end;
        out.affinity = IM_CARET_LEADING;
        return out;
    }
    if (out.byte_offset > blk->byte_start && out.byte_offset < blk->byte_end) {
        size_t slen = (size_t)(blk->byte_end - blk->byte_start);
        size_t local = (size_t)(out.byte_offset - blk->byte_start);
        size_t prev = im_breaks_prev_grapheme(para->text + blk->byte_start, slen, local);
        size_t next_from_prev = im_breaks_next_grapheme(para->text + blk->byte_start, slen, prev);
        if (next_from_prev != local) {
            out.byte_offset = blk->byte_start + (uint32_t)prev;
            out.affinity = IM_CARET_LEADING;
        }
    }
    return out;
}

bool im_caret_rect_for_pos(const im_paragraph *para, im_caret_pos pos, im_fixed caret_width,
                           im_caret_rect *out_rect) {
    if (!para || !out_rect || para->line_count == 0u) return false;
    im_caret_pos norm = im_caret_normalize_pos(para, pos);
    uint32_t li = find_line_for_pos(para, norm);
    const im_para_line *ln = &para->lines[li];
    int64_t cx = x_for_pos_on_line(para, li, norm);
    out_rect->x = cx;
    out_rect->y = ln->y;
    out_rect->width = (caret_width > 0) ? caret_width : IM_ONE;
    out_rect->height = ln->height;
    out_rect->line_index = li;
    return true;
}

typedef struct bidi_hit_ctx {
    int64_t x;
    bool found;
    caret_cluster hit_cl;
    bool have_next;
    caret_cluster next_cl;
    bool have_nearest;
    caret_cluster nearest_cl;
    int64_t nearest_dist;
} bidi_hit_ctx;

static bool bidi_hit_cb(const caret_cluster *cl, void *vctx) {
    bidi_hit_ctx *c = (bidi_hit_ctx *)vctx;
    if (cl->is_invisible) return true;
    if (c->found && !c->have_next) {
        c->next_cl = *cl;
        c->have_next = true;
        return false;
    }
    if (!c->found && c->x >= cl->x0 && c->x < cl->x1) {
        c->hit_cl = *cl;
        c->found = true;
        return true;
    }
    if (!c->found && cl->x1 > cl->x0) {
        int64_t dist = (c->x < cl->x0) ? (cl->x0 - c->x) : (c->x - cl->x1);
        if (!c->have_nearest || dist < c->nearest_dist) {
            c->nearest_cl = *cl;
            c->nearest_dist = dist;
            c->have_nearest = true;
        }
    }
    return true;
}

typedef struct bidi_edge_ctx {
    bool have_left;
    caret_cluster left_cl;
    bool have_right;
    caret_cluster right_cl;
} bidi_edge_ctx;

static bool bidi_edge_cb(const caret_cluster *cl, void *vctx) {
    bidi_edge_ctx *c = (bidi_edge_ctx *)vctx;
    if (cl->is_invisible || cl->x1 <= cl->x0) return true;
    if (!c->have_left || cl->x0 < c->left_cl.x0) {
        c->left_cl = *cl;
        c->have_left = true;
    }
    if (!c->have_right || cl->x1 > c->right_cl.x1) {
        c->right_cl = *cl;
        c->have_right = true;
    }
    return true;
}

bool im_caret_hit_test(const im_paragraph *para, int64_t x, int64_t y, im_caret_hit *out_hit) {
    if (!para || !out_hit || para->line_count == 0u) return false;

    uint32_t li = 0u;
    bool y_inside = false;
    uint32_t lc = para->line_count;
    if (y < para->lines[0].y) {
        li = 0u;
    } else if (y >= para->lines[lc - 1u].y + (int64_t)para->lines[lc - 1u].height) {
        li = lc - 1u;
    } else {
        uint32_t lo = 0u;
        uint32_t hi = lc;
        while (lo + 1u < hi) {
            uint32_t mid = lo + (hi - lo) / 2u;
            if (para->lines[mid].y <= y) lo = mid;
            else hi = mid;
        }
        li = lo;
        const im_para_line *cur = &para->lines[li];
        int64_t cur_bot = cur->y + (int64_t)cur->height;
        if (y >= cur->y && y < cur_bot) {
            y_inside = true;
        } else if (li + 1u < lc) {
            int64_t d_prev = y - cur_bot;
            int64_t d_next = para->lines[li + 1u].y - y;
            if (d_next < d_prev) li = li + 1u;
        }
    }

    const im_para_line *ln = &para->lines[li];
    uint32_t vis_b_end = ln->byte_start;
    int64_t vis_x_start = ln->x;
    int64_t vis_x_end = ln->x;
    int64_t vis_min = ln->x;
    int64_t vis_max = ln->x + ln->width;
    int64_t painted_min = ln->x;
    int64_t painted_max = ln->x + ln->full_width;
    uint32_t vg = 0u;
    line_visible_bounds(para, ln, &vis_b_end, &vis_x_start, &vis_x_end,
                        &vis_min, &vis_max, &painted_min, &painted_max, &vg);

    out_hit->line_index = li;
    if (vg == 0u) {
        out_hit->pos.byte_offset = ln->byte_start;
        out_hit->pos.affinity = IM_CARET_LEADING;
        out_hit->inside_line = y_inside && (x >= painted_min && x < painted_max);
        out_hit->is_trailing = (ln->base_level != 0u) ? (x < vis_x_start) : (x > vis_x_start);
        return true;
    }

    if (!line_is_pure_ltr(para, ln)) {
        bool is_soft_wrap_end = (!ln->trimmed && vis_b_end == ln->byte_end && !ln->hard_break_after &&
                                 li + 1u < lc && para->lines[li + 1u].byte_start == vis_b_end);
        if (x < vis_min || x >= vis_max) {
            bidi_edge_ctx ectx = { false, {0}, false, {0} };
            enumerate_line_clusters(para, li, bidi_edge_cb, &ectx);
            if (x < vis_min && ectx.have_left) {
                if (ectx.left_cl.is_rtl) {
                    out_hit->pos.byte_offset = ectx.left_cl.byte_end;
                    out_hit->pos.affinity = (is_soft_wrap_end || ln->base_level == 0u) ? IM_CARET_TRAILING : IM_CARET_LEADING;
                    out_hit->is_trailing = true;
                } else {
                    out_hit->pos.byte_offset = ectx.left_cl.byte_start;
                    out_hit->pos.affinity = IM_CARET_LEADING;
                    out_hit->is_trailing = false;
                }
            } else if (x >= vis_max && ectx.have_right) {
                if (ectx.right_cl.is_rtl) {
                    out_hit->pos.byte_offset = ectx.right_cl.byte_start;
                    out_hit->pos.affinity = IM_CARET_LEADING;
                    out_hit->is_trailing = false;
                } else {
                    out_hit->pos.byte_offset = ectx.right_cl.byte_end;
                    out_hit->pos.affinity = (is_soft_wrap_end || ln->base_level != 0u) ? IM_CARET_TRAILING : IM_CARET_LEADING;
                    out_hit->is_trailing = true;
                }
            } else {
                out_hit->pos.byte_offset = ln->byte_start;
                out_hit->pos.affinity = IM_CARET_LEADING;
                out_hit->is_trailing = false;
            }
            out_hit->inside_line = y_inside && (x >= painted_min && x < painted_max);
            return true;
        }
        bidi_hit_ctx hctx;
        hctx.x = x;
        hctx.found = false;
        hctx.have_next = false;
        hctx.have_nearest = false;
        hctx.nearest_dist = 0;
        enumerate_line_clusters(para, li, bidi_hit_cb, &hctx);
        caret_cluster target;
        if (hctx.found) {
            target = hctx.hit_cl;
        } else if (hctx.have_nearest) {
            target = hctx.nearest_cl;
        } else {
            out_hit->pos.byte_offset = ln->byte_start;
            out_hit->pos.affinity = IM_CARET_LEADING;
            out_hit->inside_line = y_inside;
            out_hit->is_trailing = false;
            return true;
        }
        int64_t mid = target.x0 + (target.x1 - target.x0) / 2;
        bool trailing_half = target.is_rtl ? (x <= mid) : (x > mid);
        if (!trailing_half) {
            out_hit->pos.byte_offset = target.byte_start;
            out_hit->pos.affinity = IM_CARET_LEADING;
            out_hit->is_trailing = false;
        } else {
            out_hit->pos.byte_offset = target.byte_end;
            bool soft_end = (target.byte_end == ln->byte_end && !ln->hard_break_after &&
                             li + 1u < lc && para->lines[li + 1u].byte_start == target.byte_end);
            bool dir_boundary = (hctx.have_next && hctx.next_cl.is_rtl != target.is_rtl) ||
                                (!hctx.have_next && target.is_rtl != (ln->base_level != 0u));
            out_hit->pos.affinity = (soft_end || dir_boundary) ? IM_CARET_TRAILING : IM_CARET_LEADING;
            out_hit->is_trailing = true;
        }
        out_hit->inside_line = y_inside;
        return true;
    }

    int64_t painted_end = painted_max;
    int64_t first_x = para->glyphs[ln->glyph_start].x;
    if (x < first_x) {
        out_hit->pos.byte_offset = para->glyphs[ln->glyph_start].byte_offset;
        out_hit->pos.affinity = IM_CARET_LEADING;
        out_hit->inside_line = false;
        out_hit->is_trailing = false;
        return true;
    }

    line_grapheme_cursor lgc;
    uint32_t scan_start = para->glyphs[ln->glyph_start].byte_offset;
    uint32_t scan_end = (vis_b_end <= para->text_len) ? vis_b_end : para->text_len;
    lgc_init(&lgc, para->text, scan_start, scan_end);

    uint32_t i = 0u;
    while (i < vg) {
        const im_para_glyph *g0 = &para->glyphs[ln->glyph_start + i];
        uint32_t cl_start = g0->byte_offset;
        uint32_t cl_end = lgc_cluster_end(&lgc, cl_start, cl_start + g0->byte_len);
        if (cl_end <= cl_start) cl_end = cl_start + g0->byte_len;
        if (g0->byte_offset + g0->byte_len > cl_end) cl_end = g0->byte_offset + g0->byte_len;

        int64_t cl_x0 = g0->x;
        int64_t cl_x1 = g0->x + (int64_t)g0->advance;
        uint32_t j = i + 1u;
        while (j < vg) {
            const im_para_glyph *gj = &para->glyphs[ln->glyph_start + j];
            if (gj->byte_offset >= cl_end) break;
            int64_t end_x = gj->x + (int64_t)gj->advance;
            if (end_x > cl_x1) cl_x1 = end_x;
            if (gj->byte_offset + gj->byte_len > cl_end) {
                cl_end = gj->byte_offset + gj->byte_len;
            }
            ++j;
        }

        if (x < cl_x1) {
            if (g0->ligature_components >= 2u && para->text && cl_end > cl_start) {
                uint32_t limit = (cl_end <= para->text_len) ? cl_end : para->text_len;
                uint32_t comp_total = 0u;
                uint32_t cur = cl_start;
                while (cur < limit) {
                    size_t nxt = im_breaks_next_grapheme(para->text, (size_t)limit, (size_t)cur);
                    if (nxt <= (size_t)cur) break;
                    ++comp_total;
                    cur = (uint32_t)nxt;
                }
                if (comp_total >= 2u) {
                    cur = cl_start;
                    for (uint32_t c = 0u; c < comp_total; ++c) {
                        size_t nxt = im_breaks_next_grapheme(para->text, (size_t)limit, (size_t)cur);
                        uint32_t sub_b0 = cur;
                        uint32_t sub_b1 = (nxt > (size_t)cur) ? (uint32_t)nxt : limit;
                        int64_t sub_x0 = ligature_caret_pos_x(para, g0, cl_x0, cl_x1, c, comp_total, false);
                        int64_t sub_x1 = ligature_caret_pos_x(para, g0, cl_x0, cl_x1, c + 1u, comp_total, false);
                        if (x < sub_x1 || c + 1u == comp_total) {
                            int64_t mid = sub_x0 + (sub_x1 - sub_x0) / 2;
                            if (x <= mid) {
                                out_hit->pos.byte_offset = sub_b0;
                                out_hit->pos.affinity = IM_CARET_LEADING;
                                out_hit->is_trailing = false;
                            } else {
                                out_hit->pos.byte_offset = sub_b1;
                                bool is_soft_wrap_end = (sub_b1 == ln->byte_end && !ln->hard_break_after &&
                                                         li + 1u < lc && para->lines[li + 1u].byte_start == sub_b1);
                                out_hit->pos.affinity = is_soft_wrap_end ? IM_CARET_TRAILING : IM_CARET_LEADING;
                                out_hit->is_trailing = true;
                            }
                            out_hit->inside_line = y_inside;
                            return true;
                        }
                        cur = sub_b1;
                    }
                }
            }
            int64_t mid = cl_x0 + (cl_x1 - cl_x0) / 2;
            if (x <= mid) {
                out_hit->pos.byte_offset = cl_start;
                out_hit->pos.affinity = IM_CARET_LEADING;
                out_hit->is_trailing = false;
            } else {
                out_hit->pos.byte_offset = cl_end;
                bool is_soft_wrap_end = (cl_end == ln->byte_end && !ln->hard_break_after &&
                                         li + 1u < lc && para->lines[li + 1u].byte_start == cl_end);
                out_hit->pos.affinity = is_soft_wrap_end ? IM_CARET_TRAILING : IM_CARET_LEADING;
                out_hit->is_trailing = true;
            }
            out_hit->inside_line = y_inside;
            return true;
        }
        i = j;
    }

    /* Past the last visible non-ellipsis glyph: if x landed inside painted ellipsis, inside_line stays true. */
    bool is_soft_wrap_end = (!ln->trimmed && vis_b_end == ln->byte_end && !ln->hard_break_after &&
                             li + 1u < lc && para->lines[li + 1u].byte_start == vis_b_end);
    out_hit->pos.byte_offset = vis_b_end;
    out_hit->pos.affinity = is_soft_wrap_end ? IM_CARET_TRAILING : IM_CARET_LEADING;
    out_hit->inside_line = y_inside && (x >= first_x && x < painted_end);
    out_hit->is_trailing = true;
    return true;
}

void im_caret_nav_init(im_caret_nav *nav, im_caret_pos pos) {
    if (!nav) return;
    nav->anchor = pos;
    nav->active = pos;
    nav->preferred_x = 0;
    nav->has_preferred_x = false;
}

/* Return the visible end byte of the last laid-out line (used when stepping Left from trimmed tail). */
static uint32_t last_visible_byte_end(const im_paragraph *para) {
    if (!para || para->line_count == 0u) return 0u;
    const im_para_line *last = &para->lines[para->line_count - 1u];
    uint32_t vis_b = last->byte_end;
    line_visible_end(para, last, &vis_b, NULL, NULL, NULL);
    return vis_b;
}

/* Step one grapheme forward across block boundaries (handling Collapse leading/trailing trims & CRLF). */
static im_caret_pos move_grapheme_right(const im_paragraph *para, im_caret_pos pos) {
    im_caret_pos cur = im_caret_normalize_pos(para, pos);
    if (cur.byte_offset >= para->text_len || para->block_count == 0u) return cur;
    uint32_t bi = find_block_for_offset(para, cur.byte_offset);
    const im_para_block *blk = &para->blocks[bi];
    /* In IM_PARA_WS_COLLAPSE, leading trimmed whitespace sits before blk->byte_start: step into visible block start. */
    if (cur.byte_offset < blk->byte_start) {
        size_t slen = (size_t)(blk->byte_end - blk->byte_start);
        if (slen > 0u) {
            size_t nxt = im_breaks_next_grapheme(para->text + blk->byte_start, slen, 0u);
            cur.byte_offset = blk->byte_start + (uint32_t)nxt;
        } else {
            cur.byte_offset = blk->byte_end;
        }
        cur.affinity = IM_CARET_LEADING;
        return cur;
    }
    if (cur.byte_offset < blk->byte_end) {
        size_t slen = (size_t)(blk->byte_end - blk->byte_start);
        size_t local = (size_t)(cur.byte_offset - blk->byte_start);
        size_t nxt = im_breaks_next_grapheme(para->text + blk->byte_start, slen, local);
        cur.byte_offset = blk->byte_start + (uint32_t)nxt;
        cur.affinity = IM_CARET_LEADING;
        return cur;
    }
    if (blk->has_hard_break && blk->byte_next <= para->text_len) {
        cur.byte_offset = blk->byte_next;
        cur.affinity = IM_CARET_LEADING;
    } else if (bi + 1u < para->block_count) {
        cur.byte_offset = para->blocks[bi + 1u].byte_start;
        cur.affinity = IM_CARET_LEADING;
    } else if (cur.byte_offset < para->text_len) {
        /* Trailing collapsed whitespace after last block: advance cleanly to text_len. */
        cur.byte_offset = para->text_len;
        cur.affinity = IM_CARET_LEADING;
    }
    return cur;
}

/* Step one grapheme backward across block boundaries (snapping trimmed tail to visible text first). */
static im_caret_pos move_grapheme_left(const im_paragraph *para, im_caret_pos pos) {
    im_caret_pos cur = im_caret_normalize_pos(para, pos);
    if (cur.byte_offset == 0u || para->block_count == 0u) {
        cur.byte_offset = 0u;
        cur.affinity = IM_CARET_LEADING;
        return cur;
    }
    /* If caret is beyond a trimmed/MaxLines visible end (e.g. after Ctrl+End), step into visible text. */
    if (para->line_count > 0u && para->lines[para->line_count - 1u].trimmed) {
        uint32_t vis_end = last_visible_byte_end(para);
        if (cur.byte_offset > vis_end) {
            cur.byte_offset = vis_end;
            if (cur.byte_offset == 0u) {
                cur.affinity = IM_CARET_LEADING;
                return cur;
            }
        }
    }
    uint32_t bi = find_block_for_offset(para, cur.byte_offset);
    const im_para_block *blk = &para->blocks[bi];
    if (cur.byte_offset <= blk->byte_start) {
        if (bi > 0u) {
            cur.byte_offset = para->blocks[bi - 1u].byte_end;
        } else {
            cur.byte_offset = 0u;
        }
        cur.affinity = IM_CARET_LEADING;
        return cur;
    }
    if (cur.byte_offset > blk->byte_end) {
        cur.byte_offset = blk->byte_end;
    }
    size_t slen = (size_t)(blk->byte_end - blk->byte_start);
    size_t local = (size_t)(cur.byte_offset - blk->byte_start);
    if (local > slen) local = slen;
    size_t prv = im_breaks_prev_grapheme(para->text + blk->byte_start, slen, local);
    cur.byte_offset = blk->byte_start + (uint32_t)prv;
    cur.affinity = IM_CARET_LEADING;
    return cur;
}

/* Step one word forward scoped to the enclosing im_para_block, crossing hard breaks cleanly. */
static im_caret_pos move_word_right(const im_paragraph *para, im_caret_pos pos) {
    im_caret_pos cur = im_caret_normalize_pos(para, pos);
    if (cur.byte_offset >= para->text_len || para->block_count == 0u) return cur;
    uint32_t bi = find_block_for_offset(para, cur.byte_offset);
    const im_para_block *blk = &para->blocks[bi];
    if (cur.byte_offset < blk->byte_start) {
        size_t slen = (size_t)(blk->byte_end - blk->byte_start);
        cur.byte_offset = (slen > 0u)
            ? (blk->byte_start + (uint32_t)im_breaks_next_word(para->text + blk->byte_start, slen, 0u))
            : blk->byte_end;
        cur.affinity = IM_CARET_LEADING;
        return cur;
    }
    if (cur.byte_offset < blk->byte_end) {
        size_t slen = (size_t)(blk->byte_end - blk->byte_start);
        size_t local = (size_t)(cur.byte_offset - blk->byte_start);
        size_t nxt = im_breaks_next_word(para->text + blk->byte_start, slen, local);
        cur.byte_offset = blk->byte_start + (uint32_t)nxt;
        cur.affinity = IM_CARET_LEADING;
        return cur;
    }
    if (blk->has_hard_break && blk->byte_next <= para->text_len) {
        cur.byte_offset = blk->byte_next;
        cur.affinity = IM_CARET_LEADING;
    } else if (bi + 1u < para->block_count) {
        cur.byte_offset = para->blocks[bi + 1u].byte_start;
        cur.affinity = IM_CARET_LEADING;
    } else if (cur.byte_offset < para->text_len) {
        cur.byte_offset = para->text_len;
        cur.affinity = IM_CARET_LEADING;
    }
    return cur;
}

/* Step one word backward scoped to the enclosing im_para_block, crossing hard breaks cleanly. */
static im_caret_pos move_word_left(const im_paragraph *para, im_caret_pos pos) {
    im_caret_pos cur = im_caret_normalize_pos(para, pos);
    if (cur.byte_offset == 0u || para->block_count == 0u) {
        cur.byte_offset = 0u;
        cur.affinity = IM_CARET_LEADING;
        return cur;
    }
    if (para->line_count > 0u && para->lines[para->line_count - 1u].trimmed) {
        uint32_t vis_end = last_visible_byte_end(para);
        if (cur.byte_offset > vis_end) {
            cur.byte_offset = vis_end;
            if (cur.byte_offset == 0u) {
                cur.affinity = IM_CARET_LEADING;
                return cur;
            }
        }
    }
    uint32_t bi = find_block_for_offset(para, cur.byte_offset);
    const im_para_block *blk = &para->blocks[bi];
    if (cur.byte_offset <= blk->byte_start) {
        cur.byte_offset = (bi > 0u) ? para->blocks[bi - 1u].byte_end : 0u;
        cur.affinity = IM_CARET_LEADING;
        return cur;
    }
    if (cur.byte_offset > blk->byte_end) cur.byte_offset = blk->byte_end;
    size_t slen = (size_t)(blk->byte_end - blk->byte_start);
    size_t local = (size_t)(cur.byte_offset - blk->byte_start);
    if (local > slen) local = slen;
    size_t prv = im_breaks_prev_word(para->text + blk->byte_start, slen, local);
    cur.byte_offset = blk->byte_start + (uint32_t)prv;
    cur.affinity = IM_CARET_LEADING;
    return cur;
}

/* Hit-test horizontal X on a specific target visual line index. */
static im_caret_pos pos_on_line_at_x(const im_paragraph *para, uint32_t target_li, int64_t target_x) {
    const im_para_line *ln = &para->lines[target_li];
    int64_t mid_y = ln->y + (int64_t)ln->height / 2;
    im_caret_hit hit;
    if (im_caret_hit_test(para, target_x, mid_y, &hit) && hit.line_index == target_li) {
        return hit.pos;
    }
    im_caret_pos fallback = { ln->byte_start, IM_CARET_LEADING };
    return fallback;
}

typedef struct visual_step_ctx {
    int64_t cur_x;
    bool step_right;
    bool found;
    caret_cluster best_cl;
    bool prev_was_best;
    bool next_diff_dir;
} visual_step_ctx;

static bool visual_step_cb(const caret_cluster *cl, void *vctx) {
    visual_step_ctx *c = (visual_step_ctx *)vctx;
    if (cl->is_invisible || cl->x1 <= cl->x0) return true;
    if (c->prev_was_best) {
        c->next_diff_dir = (cl->is_rtl != c->best_cl.is_rtl);
        c->prev_was_best = false;
    }
    if (c->step_right) {
        if (cl->x1 > c->cur_x) {
            if (!c->found || cl->x1 < c->best_cl.x1 ||
                (cl->x1 == c->best_cl.x1 && cl->x0 < c->best_cl.x0)) {
                c->found = true;
                c->best_cl = *cl;
                c->prev_was_best = true;
                c->next_diff_dir = false;
            }
        }
    } else {
        if (cl->x0 < c->cur_x) {
            if (!c->found || cl->x0 > c->best_cl.x0 ||
                (cl->x0 == c->best_cl.x0 && cl->x1 > c->best_cl.x1)) {
                c->found = true;
                c->best_cl = *cl;
                c->prev_was_best = true;
                c->next_diff_dir = false;
            }
        }
    }
    return true;
}

static bool para_doc_is_rtl(const im_paragraph *para) {
    if (para->style.base_dir == IM_BIDI_BASE_RTL) return true;
    if (para->style.base_dir == IM_BIDI_BASE_LTR) return false;
    return (para->line_count > 0u && para->lines[0].base_level != 0u);
}

typedef struct line_edge_ctx {
    bool left_edge;
    bool found;
    caret_cluster edge_cl;
} line_edge_ctx;

static bool line_edge_cb(const caret_cluster *cl, void *vctx) {
    line_edge_ctx *c = (line_edge_ctx *)vctx;
    if (cl->is_invisible || cl->x1 <= cl->x0) return true;
    if (!c->found) {
        c->found = true;
        c->edge_cl = *cl;
    } else if (c->left_edge) {
        if (cl->x0 < c->edge_cl.x0 || (cl->x0 == c->edge_cl.x0 && cl->x1 < c->edge_cl.x1)) {
            c->edge_cl = *cl;
        }
    } else {
        if (cl->x1 > c->edge_cl.x1 || (cl->x1 == c->edge_cl.x1 && cl->x0 > c->edge_cl.x0)) {
            c->edge_cl = *cl;
        }
    }
    return true;
}

/* Return the caret position at the visual left (left_edge=true) or visual right edge of line li. */
static im_caret_pos line_visual_edge_pos(const im_paragraph *para, uint32_t li, bool left_edge) {
    const im_para_line *ln = &para->lines[li];
    line_edge_ctx ectx = { left_edge, false, { 0, 0, 0, 0, false, false } };
    enumerate_line_clusters(para, li, line_edge_cb, &ectx);
    if (!ectx.found) {
        im_caret_pos out = { ln->byte_start, IM_CARET_LEADING };
        return out;
    }
    bool at_trailing = left_edge ? ectx.edge_cl.is_rtl : (!ectx.edge_cl.is_rtl);
    im_caret_pos out;
    if (!at_trailing) {
        out.byte_offset = ectx.edge_cl.byte_start;
        out.affinity = IM_CARET_LEADING;
    } else {
        out.byte_offset = ectx.edge_cl.byte_end;
        bool soft_end = (!ln->hard_break_after && li + 1u < para->line_count &&
                         para->lines[li + 1u].byte_start == out.byte_offset);
        bool end_opposite_base = (ectx.edge_cl.is_rtl != (ln->base_level != 0u));
        out.affinity = (soft_end || end_opposite_base) ? IM_CARET_TRAILING : IM_CARET_LEADING;
    }
    return out;
}

/* Visual Left/Right step on a mixed or RTL line, wrapping across lines in document reading direction. */
static im_caret_pos move_visual_horiz(const im_paragraph *para, im_caret_pos pos, bool step_right) {
    im_caret_pos cur = im_caret_normalize_pos(para, pos);
    uint32_t li = find_line_for_pos(para, cur);
    const im_para_line *ln = &para->lines[li];
    bool doc_rtl = para_doc_is_rtl(para);
    if (line_is_pure_ltr(para, ln) && !doc_rtl) {
        bool stays_on_line = step_right ? (cur.byte_offset < ln->byte_end) : (cur.byte_offset > ln->byte_start);
        bool adj_pure_ltr = step_right
            ? (li + 1u >= para->line_count || line_is_pure_ltr(para, &para->lines[li + 1u]))
            : (li == 0u || line_is_pure_ltr(para, &para->lines[li - 1u]));
        if (stays_on_line || adj_pure_ltr) {
            return step_right ? move_grapheme_right(para, cur) : move_grapheme_left(para, cur);
        }
    }

    int64_t cur_x = x_for_pos_on_line(para, li, cur);
    visual_step_ctx sctx = { cur_x, step_right, false, { 0, 0, 0, 0, false, false }, false, false };
    enumerate_line_clusters(para, li, visual_step_cb, &sctx);
    if (sctx.found) {
        im_caret_pos out;
        bool at_trailing = step_right ? (!sctx.best_cl.is_rtl) : sctx.best_cl.is_rtl;
        if (!at_trailing) {
            out.byte_offset = sctx.best_cl.byte_start;
            out.affinity = IM_CARET_LEADING;
        } else {
            out.byte_offset = sctx.best_cl.byte_end;
            bool soft_end = (!ln->hard_break_after && li + 1u < para->line_count &&
                             para->lines[li + 1u].byte_start == out.byte_offset);
            bool end_opposite_base = (sctx.best_cl.is_rtl != (ln->base_level != 0u));
            out.affinity = (soft_end || sctx.next_diff_dir || end_opposite_base) ? IM_CARET_TRAILING : IM_CARET_LEADING;
        }
        return out;
    }

    /* At visual boundary of line li: wrap to adjacent line in document reading order,
       entering its opposite visual edge so traversal is strictly acyclic across AUTO direction changes. */
    bool logical_forward = doc_rtl ? (!step_right) : step_right;
    if (logical_forward) {
        if (li + 1u < para->line_count) {
            return line_visual_edge_pos(para, li + 1u, step_right);
        }
        return cur;
    } else {
        if (li > 0u) {
            return line_visual_edge_pos(para, li - 1u, step_right);
        }
        return cur;
    }
}

/* Collapse an active selection visually to its left or right endpoint. */
static im_caret_pos collapse_selection_visual(const im_paragraph *para, im_caret_pos anchor,
                                              im_caret_pos active, bool to_right) {
    im_caret_rect ra, rb;
    if (!im_caret_rect_for_pos(para, anchor, IM_ONE, &ra) ||
        !im_caret_rect_for_pos(para, active, IM_ONE, &rb)) {
        return to_right
            ? ((anchor.byte_offset > active.byte_offset) ? anchor : active)
            : ((anchor.byte_offset < active.byte_offset) ? anchor : active);
    }
    if (ra.line_index != rb.line_index) {
        bool anchor_later = (ra.line_index > rb.line_index);
        return (to_right == anchor_later) ? anchor : active;
    }
    if (ra.x != rb.x) {
        bool anchor_right = (ra.x > rb.x);
        return (to_right == anchor_right) ? anchor : active;
    }
    return to_right
        ? ((anchor.byte_offset > active.byte_offset) ? anchor : active)
        : ((anchor.byte_offset < active.byte_offset) ? anchor : active);
}

bool im_caret_move(const im_paragraph *para, im_caret_nav *nav, im_caret_move_kind kind,
                   bool extend_selection, int64_t viewport_height) {
    if (!para || !nav || para->line_count == 0u) return false;
    nav->anchor = im_caret_normalize_pos(para, nav->anchor);
    nav->active = im_caret_normalize_pos(para, nav->active);

    bool has_sel = (nav->anchor.byte_offset != nav->active.byte_offset);
    bool is_vertical = (kind == IM_CARET_MOVE_UP || kind == IM_CARET_MOVE_DOWN ||
                        kind == IM_CARET_MOVE_PAGE_UP || kind == IM_CARET_MOVE_PAGE_DOWN);

    if (!is_vertical) {
        nav->has_preferred_x = false;
    } else if (!nav->has_preferred_x) {
        im_caret_rect r;
        if (im_caret_rect_for_pos(para, nav->active, IM_ONE, &r)) {
            nav->preferred_x = r.x;
            nav->has_preferred_x = true;
        }
    }

    im_caret_pos next = nav->active;

    switch (kind) {
        case IM_CARET_MOVE_LEFT:
            if (!extend_selection && has_sel) {
                next = collapse_selection_visual(para, nav->anchor, nav->active, false);
            } else {
                next = move_visual_horiz(para, nav->active, false);
            }
            break;

        case IM_CARET_MOVE_RIGHT:
            if (!extend_selection && has_sel) {
                next = collapse_selection_visual(para, nav->anchor, nav->active, true);
            } else {
                next = move_visual_horiz(para, nav->active, true);
            }
            break;

        case IM_CARET_MOVE_WORD_LEFT: {
            next = para_doc_is_rtl(para)
                ? move_word_right(para, nav->active)
                : move_word_left(para, nav->active);
            break;
        }

        case IM_CARET_MOVE_WORD_RIGHT: {
            next = para_doc_is_rtl(para)
                ? move_word_left(para, nav->active)
                : move_word_right(para, nav->active);
            break;
        }

        case IM_CARET_MOVE_LINE_HOME: {
            uint32_t li = find_line_for_pos(para, nav->active);
            next.byte_offset = para->lines[li].byte_start;
            next.affinity = IM_CARET_LEADING;
            break;
        }

        case IM_CARET_MOVE_LINE_END: {
            uint32_t li = find_line_for_pos(para, nav->active);
            const im_para_line *ln = &para->lines[li];
            bool soft = (!ln->hard_break_after && li + 1u < para->line_count &&
                         para->lines[li + 1u].byte_start == ln->byte_end);
            next.byte_offset = ln->byte_end;
            next.affinity = soft ? IM_CARET_TRAILING : IM_CARET_LEADING;
            break;
        }

        case IM_CARET_MOVE_DOC_HOME:
            next.byte_offset = 0u;
            next.affinity = IM_CARET_LEADING;
            break;

        case IM_CARET_MOVE_DOC_END:
            next.byte_offset = para->text_len;
            next.affinity = IM_CARET_LEADING;
            break;

        case IM_CARET_MOVE_PARA_UP: {
            if (para->block_count == 0u) {
                next.byte_offset = 0u;
                next.affinity = IM_CARET_LEADING;
            } else {
                uint32_t bi = find_block_for_offset(para, nav->active.byte_offset);
                if (nav->active.byte_offset > para->blocks[bi].byte_start) {
                    next.byte_offset = para->blocks[bi].byte_start;
                } else if (bi > 0u) {
                    next.byte_offset = para->blocks[bi - 1u].byte_start;
                } else {
                    next.byte_offset = 0u;
                }
                next.affinity = IM_CARET_LEADING;
            }
            break;
        }

        case IM_CARET_MOVE_PARA_DOWN: {
            if (para->block_count == 0u) {
                next.byte_offset = para->text_len;
                next.affinity = IM_CARET_LEADING;
            } else {
                uint32_t bi = find_block_for_offset(para, nav->active.byte_offset);
                if (bi + 1u < para->block_count) {
                    next.byte_offset = para->blocks[bi + 1u].byte_start;
                } else {
                    next.byte_offset = para->text_len;
                }
                next.affinity = IM_CARET_LEADING;
            }
            break;
        }

        case IM_CARET_MOVE_UP: {
            uint32_t li = find_line_for_pos(para, nav->active);
            if (li == 0u) {
                next.byte_offset = 0u;
                next.affinity = IM_CARET_LEADING;
            } else {
                next = pos_on_line_at_x(para, li - 1u, nav->preferred_x);
            }
            break;
        }

        case IM_CARET_MOVE_DOWN: {
            uint32_t li = find_line_for_pos(para, nav->active);
            if (li + 1u >= para->line_count) {
                next.byte_offset = para->text_len;
                next.affinity = IM_CARET_LEADING;
            } else {
                next = pos_on_line_at_x(para, li + 1u, nav->preferred_x);
            }
            break;
        }

        case IM_CARET_MOVE_PAGE_UP: {
            uint32_t li = find_line_for_pos(para, nav->active);
            if (li == 0u) {
                next.byte_offset = 0u;
                next.affinity = IM_CARET_LEADING;
            } else {
                int64_t step = (viewport_height > 0) ? viewport_height : (int64_t)para->lines[li].height;
                int64_t target_y = para->lines[li].y - step;
                if (target_y <= para->lines[0].y) {
                    next = pos_on_line_at_x(para, 0u, nav->preferred_x);
                } else {
                    uint32_t tli = li - 1u;
                    while (tli > 0u && para->lines[tli].y > target_y) --tli;
                    next = pos_on_line_at_x(para, tli, nav->preferred_x);
                }
            }
            break;
        }

        case IM_CARET_MOVE_PAGE_DOWN: {
            uint32_t li = find_line_for_pos(para, nav->active);
            uint32_t last = para->line_count - 1u;
            if (li >= last) {
                next.byte_offset = para->text_len;
                next.affinity = IM_CARET_LEADING;
            } else {
                int64_t step = (viewport_height > 0) ? viewport_height : (int64_t)para->lines[li].height;
                int64_t target_y = para->lines[li].y + step;
                if (target_y >= para->lines[last].y) {
                    next = pos_on_line_at_x(para, last, nav->preferred_x);
                } else {
                    uint32_t tli = li + 1u;
                    while (tli < last && para->lines[tli + 1u].y <= target_y) ++tli;
                    next = pos_on_line_at_x(para, tli, nav->preferred_x);
                }
            }
            break;
        }
    }

    nav->active = next;
    if (!extend_selection) {
        nav->anchor = next;
    }
    return true;
}

typedef struct sel_collect_ctx {
    im_caret_sel_rect *out_rects;
    uint32_t cap;
    uint32_t needed;
} sel_collect_ctx;

static bool sel_collect_cb(const im_caret_sel_rect *sr, void *vctx) {
    sel_collect_ctx *c = (sel_collect_ctx *)vctx;
    if (c->out_rects && c->needed < c->cap) {
        c->out_rects[c->needed] = *sr;
    }
    ++c->needed;
    return true;
}

bool im_caret_selection_rects(const im_paragraph *para, im_caret_pos anchor, im_caret_pos active,
                              im_caret_sel_rect *out_rects, uint32_t cap, uint32_t *out_count) {
    if (!para || !out_count || para->line_count == 0u) return false;
    im_caret_pos na = im_caret_normalize_pos(para, anchor);
    im_caret_pos nb = im_caret_normalize_pos(para, active);
    uint32_t a = (na.byte_offset <= nb.byte_offset) ? na.byte_offset : nb.byte_offset;
    uint32_t b = (na.byte_offset <= nb.byte_offset) ? nb.byte_offset : na.byte_offset;
    if (a == b) {
        *out_count = 0u;
        return true;
    }

    sel_collect_ctx cctx = { out_rects, cap, 0u };
    for (uint32_t li = 0u; li < para->line_count; ++li) {
        (void)enumerate_line_selection_rects(para, li, a, b, sel_collect_cb, &cctx);
    }

    *out_count = cctx.needed;
    if (out_rects && cap < cctx.needed) return false;
    return true;
}

typedef struct sel_draw_ctx {
    im_surface *surface;
    int64_t origin_x;
    int64_t origin_y;
    uint32_t argb;
} sel_draw_ctx;

static bool sel_draw_cb(const im_caret_sel_rect *sr, void *vctx) {
    sel_draw_ctx *c = (sel_draw_ctx *)vctx;
    int64_t x0 = caret_sat_add64(sr->x, c->origin_x);
    int64_t y0 = caret_sat_add64(sr->y, c->origin_y);
    int64_t x1 = caret_sat_add64(x0, sr->width);
    int64_t y1 = caret_sat_add64(y0, (int64_t)sr->height);
    return fill_clipped_rect(c->surface, x0, y0, x1, y1, c->argb);
}

bool im_caret_draw_selection(im_surface *surface, const im_paragraph *para,
                             im_caret_pos anchor, im_caret_pos active,
                             int64_t origin_x, int64_t origin_y, uint32_t argb) {
    if (!surface || !para || para->line_count == 0u) return false;
    im_caret_pos na = im_caret_normalize_pos(para, anchor);
    im_caret_pos nb = im_caret_normalize_pos(para, active);
    uint32_t a = (na.byte_offset <= nb.byte_offset) ? na.byte_offset : nb.byte_offset;
    uint32_t b = (na.byte_offset <= nb.byte_offset) ? nb.byte_offset : na.byte_offset;
    if (a == b) return true;

    sel_draw_ctx dctx = { surface, origin_x, origin_y, argb };
    int64_t vh = (int64_t)surface->height * (int64_t)IM_ONE;
    for (uint32_t li = 0u; li < para->line_count; ++li) {
        const im_para_line *ln = &para->lines[li];
        int64_t ly0 = caret_sat_add64(ln->y, origin_y);
        int64_t ly1 = caret_sat_add64(ly0, (int64_t)ln->height);
        if (surface->transform == NULL && (ly1 <= 0 || ly0 >= vh)) continue;

        if (!enumerate_line_selection_rects(para, li, a, b, sel_draw_cb, &dctx)) {
            return false;
        }
    }
    return true;
}

bool im_caret_draw_caret(im_surface *surface, const im_paragraph *para,
                         im_caret_pos pos, im_fixed caret_width,
                         int64_t origin_x, int64_t origin_y, uint32_t argb) {
    if (!surface || !para) return false;
    im_caret_rect r;
    if (!im_caret_rect_for_pos(para, pos, caret_width, &r)) return false;
    int64_t x0 = caret_sat_add64(r.x, origin_x);
    int64_t y0 = caret_sat_add64(r.y, origin_y);
    int64_t x1 = caret_sat_add64(x0, (int64_t)r.width);
    int64_t y1 = caret_sat_add64(y0, (int64_t)r.height);
    return fill_clipped_rect(surface, x0, y0, x1, y1, argb);
}

static void blink_refresh_rate(im_caret_blink *blink, const im_host *host) {
    uint32_t ms = IM_HOST_DEFAULT_CARET_BLINK_MS;
    if (host && im_engine_host_caret_blink_ms(host, &ms) != IM_HOST_OK) {
        ms = IM_HOST_DEFAULT_CARET_BLINK_MS;
    }
    blink->period_ms = ms;
    blink->steady = (ms == 0u || ms == UINT32_MAX);
}

void im_caret_blink_init(im_caret_blink *blink, const im_host *host, uint32_t now_ms) {
    if (!blink) return;
    blink_refresh_rate(blink, host);
    blink->last_toggle_ms = now_ms;
    blink->last_activity_ms = now_ms;
    blink->wake_deadline_ms = now_ms;
    blink->focused = false;
    blink->visible = false;
    blink->wake_armed = false;
}

void im_caret_blink_set_focus(im_caret_blink *blink, const im_host *host, bool focused, uint32_t now_ms) {
    if (!blink) return;
    if (focused) {
        blink_refresh_rate(blink, host);
        blink->focused = true;
        blink->visible = true;
        blink->last_toggle_ms = now_ms;
        blink->last_activity_ms = now_ms;
    } else {
        blink->focused = false;
        blink->visible = false;
    }
}

void im_caret_blink_refresh_rate(im_caret_blink *blink, const im_host *host, uint32_t now_ms) {
    if (!blink) return;
    blink_refresh_rate(blink, host);
    if (blink->focused) {
        blink->visible = true;
        blink->last_toggle_ms = now_ms;
        blink->last_activity_ms = now_ms;
        blink->wake_deadline_ms = blink->steady ? now_ms : (now_ms + blink->period_ms);
    }
}

void im_caret_blink_notify_activity(im_caret_blink *blink, uint32_t now_ms) {
    if (!blink) return;
    blink->last_activity_ms = now_ms;
    blink->last_toggle_ms = now_ms;
    if (blink->focused) {
        blink->visible = true;
    }
}

bool im_caret_blink_next_delay_ms(const im_caret_blink *blink, uint32_t now_ms, uint32_t *out_delay_ms) {
    if (!blink || !out_delay_ms) return false;
    if (!blink->focused || blink->steady) return false;
    uint32_t elapsed_toggle = now_ms - blink->last_toggle_ms;
    uint32_t elapsed_act = now_ms - blink->last_activity_ms;
    uint32_t rem_toggle = (elapsed_toggle >= blink->period_ms) ? 0u : (blink->period_ms - elapsed_toggle);
    uint32_t rem_act = (elapsed_act >= blink->period_ms) ? 0u : (blink->period_ms - elapsed_act);
    *out_delay_ms = (rem_toggle >= rem_act) ? rem_toggle : rem_act;
    return true;
}

bool im_caret_blink_step(im_caret_blink *blink, uint32_t now_ms, bool *out_dirty,
                         im_frame_request_fn request_fn, im_frame_cancel_fn cancel_fn,
                         IM_CONTEXT void *ctx) {
    if (!blink) return false;
    if (out_dirty) *out_dirty = false;

    if (!blink->focused || blink->steady) {
        if (blink->wake_armed) {
            if (cancel_fn) cancel_fn(ctx);
            blink->wake_armed = false;
        }
        return true;
    }

    uint32_t delay_ms = 0u;
    if (!im_caret_blink_next_delay_ms(blink, now_ms, &delay_ms)) return true;

    /* One-shot timer delivery at/past wake_deadline_ms consumes the prior wake; clear wake_armed so a new one is armed. */
    if (blink->wake_armed && (uint32_t)(now_ms - blink->wake_deadline_ms) < 0x80000000u) {
        blink->wake_armed = false;
    }

    if (delay_ms == 0u) {
        if (request_fn) {
            if (!request_fn(ctx, blink->period_ms)) {
                blink->wake_armed = false;
                return false;
            }
            blink->wake_armed = true;
            blink->wake_deadline_ms = now_ms + blink->period_ms;
        }
        blink->visible = !blink->visible;
        blink->last_toggle_ms = now_ms;
        if (out_dirty) *out_dirty = true;
        return true;
    }

    if (request_fn && !blink->wake_armed) {
        if (!request_fn(ctx, delay_ms)) {
            blink->wake_armed = false;
            return false;
        }
        blink->wake_armed = true;
        blink->wake_deadline_ms = now_ms + delay_ms;
    }
    return true;
}
