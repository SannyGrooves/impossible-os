/* Impossible UI: portable OpenType GPOS glyph positioning and legacy kern fallback. Portable. */
#include "gpos.h"

/* ---- Freestanding helpers (no libc, no OS, no float) ---- */

static void zero_mem(void *p, size_t n) {
    uint8_t *b = (uint8_t *)p;
    for (size_t i = 0u; i < n; i++) b[i] = 0u;
}

static bool rd_u16(const uint8_t *d, size_t end, size_t off, uint16_t *out) {
    if (off > end || end - off < 2u) return false;
    *out = (uint16_t)(((uint16_t)d[off] << 8) | (uint16_t)d[off + 1u]);
    return true;
}

static bool rd_i16(const uint8_t *d, size_t end, size_t off, int16_t *out) {
    uint16_t v = 0u;
    if (!rd_u16(d, end, off, &v)) return false;
    *out = (int16_t)v;
    return true;
}

static bool rd_u32(const uint8_t *d, size_t end, size_t off, uint32_t *out) {
    if (off > end || end - off < 4u) return false;
    *out = ((uint32_t)d[off] << 24) | ((uint32_t)d[off + 1u] << 16) |
           ((uint32_t)d[off + 2u] << 8) | (uint32_t)d[off + 3u];
    return true;
}

static bool add_off16(size_t base, uint16_t rel, size_t end, size_t *out) {
    if (rel == 0u || base > end || (size_t)rel > end - base) return false;
    *out = base + (size_t)rel;
    return true;
}

static bool add_off32(size_t base, uint32_t rel, size_t end, size_t *out) {
    if (rel == 0u || base > end || (size_t)rel > end - base) return false;
    *out = base + (size_t)rel;
    return true;
}

static int64_t sat_add_i64(int64_t a, int64_t b) {
    if (b > 0 && a > INT64_MAX - b) return INT64_MAX;
    if (b < 0 && a < INT64_MIN - b) return INT64_MIN;
    return a + b;
}

static int64_t sat_sub_i64(int64_t a, int64_t b) {
    if (b < 0 && a > INT64_MAX + b) return INT64_MAX;
    if (b > 0 && a < INT64_MIN + b) return INT64_MIN;
    return a - b;
}

static int32_t clamp_i32(int64_t v) {
    if (v > (int64_t)INT32_MAX) return INT32_MAX;
    if (v < (int64_t)INT32_MIN) return INT32_MIN;
    return (int32_t)v;
}

static size_t popcount8(uint16_t v) {
    size_t c = 0u;
    for (uint32_t bit = 1u; bit <= 0x80u; bit <<= 1) {
        if (v & bit) c++;
    }
    return c;
}

/* ---- OpenType Coverage & ClassDef ---- */

static int32_t coverage_index(const uint8_t *d, size_t end, size_t cov_off, uint16_t gid) {
    uint16_t fmt = 0u, cnt = 0u;
    if (!rd_u16(d, end, cov_off, &fmt) || !rd_u16(d, end, cov_off + 2u, &cnt)) return -1;
    if (fmt == 1u) {
        size_t lo = 0u, hi = cnt;
        while (lo < hi) {
            size_t mid = lo + (hi - lo) / 2u;
            uint16_t g = 0u;
            if (!rd_u16(d, end, cov_off + 4u + mid * 2u, &g)) return -1;
            if (g == gid) return (int32_t)mid;
            if (g < gid) lo = mid + 1u;
            else hi = mid;
        }
        return -1;
    }
    if (fmt == 2u) {
        size_t lo = 0u, hi = cnt;
        while (lo < hi) {
            size_t mid = lo + (hi - lo) / 2u;
            size_t roff = cov_off + 4u + mid * 6u;
            uint16_t s = 0u, e = 0u, start_idx = 0u;
            if (!rd_u16(d, end, roff, &s) || !rd_u16(d, end, roff + 2u, &e) ||
                !rd_u16(d, end, roff + 4u, &start_idx)) return -1;
            if (gid < s) hi = mid;
            else if (gid > e) lo = mid + 1u;
            else return (int32_t)((uint32_t)start_idx + (uint32_t)(gid - s));
        }
        return -1;
    }
    return -1;
}

static uint16_t class_def_lookup(const uint8_t *d, size_t end, size_t cd_off, uint16_t gid) {
    uint16_t fmt = 0u;
    if (!rd_u16(d, end, cd_off, &fmt)) return 0u;
    if (fmt == 1u) {
        uint16_t start_g = 0u, cnt = 0u;
        if (!rd_u16(d, end, cd_off + 2u, &start_g) || !rd_u16(d, end, cd_off + 4u, &cnt)) return 0u;
        if (gid < start_g) return 0u;
        uint32_t idx = (uint32_t)(gid - start_g);
        if (idx >= cnt) return 0u;
        uint16_t cls = 0u;
        if (!rd_u16(d, end, cd_off + 6u + (size_t)idx * 2u, &cls)) return 0u;
        return cls;
    }
    if (fmt == 2u) {
        uint16_t cnt = 0u;
        if (!rd_u16(d, end, cd_off + 2u, &cnt)) return 0u;
        size_t lo = 0u, hi = cnt;
        while (lo < hi) {
            size_t mid = lo + (hi - lo) / 2u;
            size_t roff = cd_off + 4u + mid * 6u;
            uint16_t s = 0u, e = 0u, cls = 0u;
            if (!rd_u16(d, end, roff, &s) || !rd_u16(d, end, roff + 2u, &e) ||
                !rd_u16(d, end, roff + 4u, &cls)) return 0u;
            if (gid < s) hi = mid;
            else if (gid > e) lo = mid + 1u;
            else return cls;
        }
        return 0u;
    }
    return 0u;
}

/* ---- GDEF helpers (class, mark attach class, mark glyph sets, ItemVariationStore) ---- */

static bool gdef_bounds(const im_font *font, size_t *out_base, size_t *out_end, uint16_t *out_minor) {
    if (!font || !font->data || font->gdef_len < 12u) return false;
    if ((size_t)font->gdef_off > font->size || (size_t)font->gdef_len > font->size - (size_t)font->gdef_off) {
        return false;
    }
    size_t base = (size_t)font->gdef_off;
    size_t end = base + (size_t)font->gdef_len;
    uint16_t major = 0u, minor = 0u;
    if (!rd_u16(font->data, end, base, &major) || !rd_u16(font->data, end, base + 2u, &minor)) return false;
    if (major != 1u) return false;
    *out_base = base;
    *out_end = end;
    if (out_minor) *out_minor = minor;
    return true;
}

static uint16_t gdef_mark_attach_class(const im_font *font, uint16_t glyph_id) {
    size_t base = 0u, end = 0u;
    if (!gdef_bounds(font, &base, &end, NULL)) return 0u;
    uint16_t rel = 0u;
    size_t cd_off = 0u;
    if (!rd_u16(font->data, end, base + 10u, &rel) || !add_off16(base, rel, end, &cd_off)) return 0u;
    return class_def_lookup(font->data, end, cd_off, glyph_id);
}

static bool gdef_mark_glyph_set_contains(const im_font *font, uint16_t set_index, uint16_t glyph_id) {
    size_t base = 0u, end = 0u;
    uint16_t minor = 0u;
    if (!gdef_bounds(font, &base, &end, &minor) || minor < 2u) return false;
    uint16_t mgs_rel = 0u;
    size_t mgs_off = 0u;
    if (!rd_u16(font->data, end, base + 12u, &mgs_rel) || !add_off16(base, mgs_rel, end, &mgs_off)) {
        return false;
    }
    uint16_t fmt = 0u, cnt = 0u;
    if (!rd_u16(font->data, end, mgs_off, &fmt) || !rd_u16(font->data, end, mgs_off + 2u, &cnt)) return false;
    if (fmt != 1u || set_index >= cnt) return false;
    uint32_t cov_rel = 0u;
    size_t cov_off = 0u;
    if (!rd_u32(font->data, end, mgs_off + 4u + (size_t)set_index * 4u, &cov_rel) ||
        !add_off32(mgs_off, cov_rel, end, &cov_off)) return false;
    return coverage_index(font->data, end, cov_off, glyph_id) >= 0;
}

/* Forward declaration of GPOS execution context for budgeted GDEF IVS evaluation. */
typedef struct gpos_ctx gpos_ctx;
static bool consume_op(gpos_ctx *ctx);

/* Evaluate a GDEF v1.3 ItemVariationStore delta for (outer_idx, inner_idx) at font->var_coords. */
static int32_t gdef_eval_ivs_delta(gpos_ctx *ctx, const im_font *font, uint16_t outer_idx, uint16_t inner_idx) {
    if (!font || font->var_axis_count == 0u) return 0;
    size_t base = 0u, end = 0u;
    uint16_t minor = 0u;
    if (!gdef_bounds(font, &base, &end, &minor) || minor < 3u) return 0;
    uint32_t ivs_rel = 0u;
    size_t ivs_off = 0u;
    if (!rd_u32(font->data, end, base + 14u, &ivs_rel) || !add_off32(base, ivs_rel, end, &ivs_off)) return 0;
    const uint8_t *d = font->data;
    uint16_t fmt = 0u, data_cnt = 0u;
    uint32_t reg_rel = 0u;
    size_t reg_off = 0u;
    if (!rd_u16(d, end, ivs_off, &fmt) || fmt != 1u) return 0;
    if (!rd_u32(d, end, ivs_off + 2u, &reg_rel) || !add_off32(ivs_off, reg_rel, end, &reg_off)) return 0;
    if (!rd_u16(d, end, ivs_off + 6u, &data_cnt) || outer_idx >= data_cnt) return 0;
    uint32_t data_rel = 0u;
    size_t data_off = 0u;
    if (!rd_u32(d, end, ivs_off + 8u + (size_t)outer_idx * 4u, &data_rel) ||
        !add_off32(ivs_off, data_rel, end, &data_off)) return 0;

    uint16_t item_cnt = 0u, word_delta_cnt = 0u, reg_idx_cnt = 0u;
    if (!rd_u16(d, end, data_off, &item_cnt) ||
        !rd_u16(d, end, data_off + 2u, &word_delta_cnt) ||
        !rd_u16(d, end, data_off + 4u, &reg_idx_cnt)) return 0;
    if (inner_idx >= item_cnt) return 0;
    bool long_words = (word_delta_cnt & 0x8000u) != 0u;
    uint16_t wcnt = (uint16_t)(word_delta_cnt & 0x7FFFu);
    if (wcnt > reg_idx_cnt) return 0;
    size_t row_bytes = long_words
        ? ((size_t)wcnt * 4u + (size_t)(reg_idx_cnt - wcnt) * 2u)
        : ((size_t)wcnt * 2u + (size_t)(reg_idx_cnt - wcnt));
    size_t sets_off = data_off + 6u + (size_t)reg_idx_cnt * 2u;
    if (sets_off > end || (size_t)inner_idx > (end - sets_off) / (row_bytes ? row_bytes : 1u)) return 0;
    size_t row_off = sets_off + (size_t)inner_idx * row_bytes;
    if (row_off > end || row_bytes > end - row_off) return 0;

    uint16_t reg_axis_cnt = 0u, reg_cnt = 0u;
    if (!rd_u16(d, end, reg_off, &reg_axis_cnt) || !rd_u16(d, end, reg_off + 2u, &reg_cnt)) return 0;
    if (reg_axis_cnt == 0u) return 0;

    int64_t total_scaled = 0; /* 14-bit fractional fixed-point */
    size_t cur = row_off;
    for (uint16_t r = 0u; r < reg_idx_cnt; r++) {
        if (!consume_op(ctx)) return 0;
        int32_t delta = 0;
        if (long_words) {
            if (r < wcnt) {
                uint32_t u = 0u;
                if (!rd_u32(d, end, cur, &u)) return 0;
                delta = (int32_t)u;
                cur += 4u;
            } else {
                int16_t s = 0;
                if (!rd_i16(d, end, cur, &s)) return 0;
                delta = (int32_t)s;
                cur += 2u;
            }
        } else {
            if (r < wcnt) {
                int16_t s = 0;
                if (!rd_i16(d, end, cur, &s)) return 0;
                delta = (int32_t)s;
                cur += 2u;
            } else {
                if (cur >= end) return 0;
                delta = (int32_t)(int8_t)d[cur];
                cur += 1u;
            }
        }
        if (delta == 0) continue;
        uint16_t ridx = 0u;
        if (!rd_u16(d, end, data_off + 6u + (size_t)r * 2u, &ridx) || ridx >= reg_cnt) continue;
        size_t reg_entry = reg_off + 4u + (size_t)ridx * (size_t)reg_axis_cnt * 6u;
        if (reg_entry > end || (size_t)reg_axis_cnt * 6u > end - reg_entry) continue;

        int64_t scalar = 16384; /* 1.0 in F2Dot14 */
        for (uint16_t a = 0u; a < reg_axis_cnt && scalar != 0; a++) {
            if (!consume_op(ctx)) return 0;
            int16_t start_c = 0, peak_c = 0, end_c = 0;
            if (!rd_i16(d, end, reg_entry + (size_t)a * 6u, &start_c) ||
                !rd_i16(d, end, reg_entry + (size_t)a * 6u + 2u, &peak_c) ||
                !rd_i16(d, end, reg_entry + (size_t)a * 6u + 4u, &end_c)) {
                scalar = 0;
                break;
            }
            if (peak_c == 0) continue;
            int32_t v = (a < font->var_axis_count) ? (int32_t)font->var_coords[a] : 0;
            if (start_c > peak_c || peak_c > end_c || (start_c < 0 && end_c > 0)) continue;
            if (v < start_c || v > end_c) { scalar = 0; break; }
            if (v == peak_c) continue;
            if (v < peak_c) {
                int64_t num = (int64_t)(v - start_c);
                int64_t den = (int64_t)(peak_c - start_c);
                scalar = (den > 0) ? ((scalar * num) / den) : 0;
            } else {
                int64_t num = (int64_t)(end_c - v);
                int64_t den = (int64_t)(end_c - peak_c);
                scalar = (den > 0) ? ((scalar * num) / den) : 0;
            }
        }
        if (scalar != 0) {
            total_scaled = sat_add_i64(total_scaled, (int64_t)delta * scalar);
        }
    }
    int64_t rounded = (total_scaled >= 0) ? ((total_scaled + 8192) / 16384) : ((total_scaled - 8192) / 16384);
    return clamp_i32(rounded);
}

/* ---- GPOS execution context ---- */

enum {
    GPOS_ATTACH_NONE       = 0u,
    GPOS_ATTACH_MARK       = 1u,
    GPOS_ATTACH_CURSIVE_PR = 2u, /* attach to preceding glyph (LTR) */
    GPOS_ATTACH_CURSIVE_NX = 3u  /* attach to following glyph (RTL) */
};

typedef struct gpos_work {
    int64_t x_place;
    int64_t y_place;
    int64_t x_adv;
    int64_t y_adv;
    int64_t nominal_adv;
    int32_t attach_parent;
    int64_t attach_dx;
    int64_t attach_dy;
    uint8_t attach_kind;
    bool is_attached_mark;
} gpos_work;

struct gpos_ctx {
    const im_font *font;
    const uint8_t *d;
    size_t gpos_base;
    size_t gpos_end;
    size_t lookup_list_off;
    uint16_t lookup_count;
    im_fixed font_size_px;
    im_allocator alloc;
    const im_gsub_glyph *glyphs;
    gpos_work *work;
    size_t count;
    uint32_t op_budget;
    uint32_t ops_executed;
    bool budget_exhausted;
    bool oom;
};

static bool consume_ops(gpos_ctx *ctx, size_t n) {
    if (n == 0u) return true;
    if (ctx->ops_executed >= ctx->op_budget || n > (size_t)(ctx->op_budget - ctx->ops_executed)) {
        ctx->ops_executed = ctx->op_budget;
        ctx->budget_exhausted = true;
        return false;
    }
    ctx->ops_executed += (uint32_t)n;
    return true;
}

static bool consume_op(gpos_ctx *ctx) {
    return consume_ops(ctx, 1u);
}

static bool glyph_ignored(const gpos_ctx *ctx, uint16_t gid, uint16_t lookup_flag,
                          bool has_mark_filter, uint16_t mark_filter_set) {
    if ((lookup_flag & 0xFF1Eu) == 0u) return false;
    uint16_t cls = im_gdef_glyph_class(ctx->font, gid);
    if ((lookup_flag & 0x0002u) && cls == IM_GDEF_CLASS_BASE) return true;
    if ((lookup_flag & 0x0004u) && cls == IM_GDEF_CLASS_LIGATURE) return true;
    if (cls == IM_GDEF_CLASS_MARK) {
        /* OpenType LookupFlag precedence: IGNORE_MARKS > USE_MARK_FILTERING_SET > MARK_ATTACHMENT_TYPE. */
        if (lookup_flag & 0x0008u) return true;
        if (has_mark_filter) {
            return !gdef_mark_glyph_set_contains(ctx->font, mark_filter_set, gid);
        }
        uint16_t mat = (uint16_t)(lookup_flag >> 8);
        if (mat != 0u) {
            return gdef_mark_attach_class(ctx->font, gid) != mat;
        }
    }
    return false;
}

static bool next_non_ignored(gpos_ctx *ctx, size_t start, uint16_t flag,
                             bool has_mf, uint16_t mf_set, size_t *out_idx) {
    for (size_t i = start; i < ctx->count; i++) {
        if (!consume_op(ctx)) return false;
        if (!glyph_ignored(ctx, ctx->glyphs[i].glyph_id, flag, has_mf, mf_set)) {
            *out_idx = i;
            return true;
        }
    }
    return false;
}

static bool prev_non_ignored(gpos_ctx *ctx, size_t before, uint16_t flag,
                             bool has_mf, uint16_t mf_set, size_t *out_idx) {
    size_t i = before;
    while (i > 0u) {
        i--;
        if (!consume_op(ctx)) return false;
        if (!glyph_ignored(ctx, ctx->glyphs[i].glyph_id, flag, has_mf, mf_set)) {
            *out_idx = i;
            return true;
        }
    }
    return false;
}

/* ---- Device / VariationIndex / ValueRecord / AnchorTable ---- */

static int32_t eval_device_or_var(gpos_ctx *ctx, size_t table_base, uint16_t rel) {
    if (rel == 0u) return 0;
    size_t off = 0u;
    if (!add_off16(table_base, rel, ctx->gpos_end, &off)) return 0;
    uint16_t a = 0u, b = 0u, fmt = 0u;
    if (!rd_u16(ctx->d, ctx->gpos_end, off, &a) ||
        !rd_u16(ctx->d, ctx->gpos_end, off + 2u, &b) ||
        !rd_u16(ctx->d, ctx->gpos_end, off + 4u, &fmt)) return 0;
    if (fmt == 0x8000u) {
        /* VariationIndex table: a = deltaSetOuterIndex, b = deltaSetInnerIndex. */
        return gdef_eval_ivs_delta(ctx, ctx->font, a, b);
    }
    if (fmt < 1u || fmt > 3u || ctx->font_size_px <= 0 || ctx->font->metrics.units_per_em == 0u) return 0;
    if (b < a) return 0;
    int64_t ppem_i64 = ((int64_t)ctx->font_size_px + 32768) >> 16;
    if (ppem_i64 <= 0 || ppem_i64 < (int64_t)a || ppem_i64 > (int64_t)b) return 0;
    uint32_t idx = (uint32_t)(ppem_i64 - (int64_t)a);
    uint32_t bits = 1u << fmt; /* 2, 4, or 8 bits */
    uint32_t per_word = 16u / bits;
    uint32_t word_idx = idx / per_word;
    uint32_t sub_idx = idx % per_word;
    uint16_t word = 0u;
    if (!rd_u16(ctx->d, ctx->gpos_end, off + 6u + (size_t)word_idx * 2u, &word)) return 0;
    uint32_t shift = 16u - bits * (sub_idx + 1u);
    uint32_t mask = (1u << bits) - 1u;
    uint32_t raw = ((uint32_t)word >> shift) & mask;
    int32_t sign_bit = (int32_t)(1u << (bits - 1u));
    int32_t delta_px = (raw & (uint32_t)sign_bit) ? (int32_t)(raw - (1u << bits)) : (int32_t)raw;
    if (delta_px == 0) return 0;
    int64_t fu = ((int64_t)delta_px * (int64_t)ctx->font->metrics.units_per_em) / ppem_i64;
    return clamp_i32(fu);
}

static bool apply_value_record(gpos_ctx *ctx, size_t subtable_base, size_t rec_off,
                               uint16_t vfmt, size_t glyph_idx) {
    if ((vfmt & 0x00FFu) == 0u) return true;
    size_t sz = popcount8(vfmt) * 2u;
    if (rec_off > ctx->gpos_end || sz > ctx->gpos_end - rec_off) return false;
    size_t cur = rec_off;
    gpos_work *w = &ctx->work[glyph_idx];
    if (vfmt & 0x0001u) {
        int16_t v = 0;
        if (!rd_i16(ctx->d, ctx->gpos_end, cur, &v)) return false;
        w->x_place = sat_add_i64(w->x_place, (int64_t)v);
        cur += 2u;
    }
    if (vfmt & 0x0002u) {
        int16_t v = 0;
        if (!rd_i16(ctx->d, ctx->gpos_end, cur, &v)) return false;
        w->y_place = sat_add_i64(w->y_place, (int64_t)v);
        cur += 2u;
    }
    if (vfmt & 0x0004u) {
        int16_t v = 0;
        if (!rd_i16(ctx->d, ctx->gpos_end, cur, &v)) return false;
        w->x_adv = sat_add_i64(w->x_adv, (int64_t)v);
        cur += 2u;
    }
    if (vfmt & 0x0008u) {
        int16_t v = 0;
        if (!rd_i16(ctx->d, ctx->gpos_end, cur, &v)) return false;
        w->y_adv = sat_add_i64(w->y_adv, (int64_t)v);
        cur += 2u;
    }
    if (vfmt & 0x0010u) {
        uint16_t rel = 0u;
        if (!rd_u16(ctx->d, ctx->gpos_end, cur, &rel)) return false;
        w->x_place = sat_add_i64(w->x_place, (int64_t)eval_device_or_var(ctx, subtable_base, rel));
        cur += 2u;
    }
    if (vfmt & 0x0020u) {
        uint16_t rel = 0u;
        if (!rd_u16(ctx->d, ctx->gpos_end, cur, &rel)) return false;
        w->y_place = sat_add_i64(w->y_place, (int64_t)eval_device_or_var(ctx, subtable_base, rel));
        cur += 2u;
    }
    if (vfmt & 0x0040u) {
        uint16_t rel = 0u;
        if (!rd_u16(ctx->d, ctx->gpos_end, cur, &rel)) return false;
        w->x_adv = sat_add_i64(w->x_adv, (int64_t)eval_device_or_var(ctx, subtable_base, rel));
        cur += 2u;
    }
    if (vfmt & 0x0080u) {
        uint16_t rel = 0u;
        if (!rd_u16(ctx->d, ctx->gpos_end, cur, &rel)) return false;
        w->y_adv = sat_add_i64(w->y_adv, (int64_t)eval_device_or_var(ctx, subtable_base, rel));
        cur += 2u;
    }
    return true;
}

static bool read_anchor(gpos_ctx *ctx, size_t anchor_off, int64_t *out_x, int64_t *out_y) {
    uint16_t fmt = 0u;
    int16_t ax = 0, ay = 0;
    if (!rd_u16(ctx->d, ctx->gpos_end, anchor_off, &fmt) ||
        !rd_i16(ctx->d, ctx->gpos_end, anchor_off + 2u, &ax) ||
        !rd_i16(ctx->d, ctx->gpos_end, anchor_off + 4u, &ay)) return false;
    if (fmt == 1u) {
        *out_x = (int64_t)ax;
        *out_y = (int64_t)ay;
        return true;
    }
    if (fmt == 2u) {
        uint16_t pt = 0u;
        if (!rd_u16(ctx->d, ctx->gpos_end, anchor_off + 6u, &pt)) return false;
        (void)pt; /* Contour point hint unavailable in unhinted design-unit layout; use (ax, ay). */
        *out_x = (int64_t)ax;
        *out_y = (int64_t)ay;
        return true;
    }
    if (fmt == 3u) {
        uint16_t xdev = 0u, ydev = 0u;
        if (!rd_u16(ctx->d, ctx->gpos_end, anchor_off + 6u, &xdev) ||
            !rd_u16(ctx->d, ctx->gpos_end, anchor_off + 8u, &ydev)) return false;
        *out_x = sat_add_i64((int64_t)ax, (int64_t)eval_device_or_var(ctx, anchor_off, xdev));
        *out_y = sat_add_i64((int64_t)ay, (int64_t)eval_device_or_var(ctx, anchor_off, ydev));
        return true;
    }
    return false;
}

/* Forward declaration for nested contextual PosLookupRecords. */
static bool apply_lookup_at(gpos_ctx *ctx, uint16_t lookup_idx, size_t pos,
                            uint32_t depth, size_t *out_advance);

/* ---- LookupType 1: SinglePos (Format 1 & 2) ---- */

static bool apply_single_pos(gpos_ctx *ctx, size_t sub_off, size_t pos, size_t *out_adv) {
    uint16_t fmt = 0u, cov_rel = 0u, vfmt = 0u;
    size_t cov_off = 0u;
    if (!rd_u16(ctx->d, ctx->gpos_end, sub_off, &fmt) ||
        !rd_u16(ctx->d, ctx->gpos_end, sub_off + 2u, &cov_rel) ||
        !rd_u16(ctx->d, ctx->gpos_end, sub_off + 4u, &vfmt)) return false;
    if (!add_off16(sub_off, cov_rel, ctx->gpos_end, &cov_off)) return false;
    int32_t cidx = coverage_index(ctx->d, ctx->gpos_end, cov_off, ctx->glyphs[pos].glyph_id);
    if (cidx < 0) return false;
    if (!consume_op(ctx)) return false;
    if (fmt == 1u) {
        if (!apply_value_record(ctx, sub_off, sub_off + 6u, vfmt, pos)) return false;
        *out_adv = 1u;
        return true;
    }
    if (fmt == 2u) {
        uint16_t vcnt = 0u;
        if (!rd_u16(ctx->d, ctx->gpos_end, sub_off + 6u, &vcnt)) return false;
        if ((uint32_t)cidx >= vcnt) return false;
        size_t vsz = popcount8(vfmt) * 2u;
        size_t rec_off = sub_off + 8u + (size_t)cidx * vsz;
        if (!apply_value_record(ctx, sub_off, rec_off, vfmt, pos)) return false;
        *out_adv = 1u;
        return true;
    }
    return false;
}

/* ---- LookupType 2: PairPos (Format 1 & 2) ---- */

static bool apply_pair_pos(gpos_ctx *ctx, size_t sub_off, size_t pos,
                           uint16_t flag, bool has_mf, uint16_t mf_set, size_t *out_adv) {
    uint16_t fmt = 0u, cov_rel = 0u, vf1 = 0u, vf2 = 0u;
    size_t cov_off = 0u;
    if (!rd_u16(ctx->d, ctx->gpos_end, sub_off, &fmt) ||
        !rd_u16(ctx->d, ctx->gpos_end, sub_off + 2u, &cov_rel) ||
        !rd_u16(ctx->d, ctx->gpos_end, sub_off + 4u, &vf1) ||
        !rd_u16(ctx->d, ctx->gpos_end, sub_off + 6u, &vf2)) return false;
    if (!add_off16(sub_off, cov_rel, ctx->gpos_end, &cov_off)) return false;
    int32_t cidx = coverage_index(ctx->d, ctx->gpos_end, cov_off, ctx->glyphs[pos].glyph_id);
    if (cidx < 0) return false;

    size_t pos2 = 0u;
    if (!next_non_ignored(ctx, pos + 1u, flag, has_mf, mf_set, &pos2)) return false;
    uint16_t g2 = ctx->glyphs[pos2].glyph_id;
    size_t sz1 = popcount8(vf1) * 2u;
    size_t sz2 = popcount8(vf2) * 2u;

    if (fmt == 1u) {
        uint16_t pset_cnt = 0u;
        if (!rd_u16(ctx->d, ctx->gpos_end, sub_off + 8u, &pset_cnt)) return false;
        if ((uint32_t)cidx >= pset_cnt) return false;
        uint16_t pset_rel = 0u;
        size_t pset_off = 0u;
        if (!rd_u16(ctx->d, ctx->gpos_end, sub_off + 10u + (size_t)cidx * 2u, &pset_rel) ||
            !add_off16(sub_off, pset_rel, ctx->gpos_end, &pset_off)) return false;
        uint16_t pv_cnt = 0u;
        if (!rd_u16(ctx->d, ctx->gpos_end, pset_off, &pv_cnt)) return false;
        size_t rec_sz = 2u + sz1 + sz2;
        if (pset_off + 2u > ctx->gpos_end || (size_t)pv_cnt > (ctx->gpos_end - (pset_off + 2u)) / rec_sz) {
            return false;
        }
        size_t lo = 0u, hi = pv_cnt;
        while (lo < hi) {
            if (!consume_op(ctx)) return false;
            size_t mid = lo + (hi - lo) / 2u;
            size_t roff = pset_off + 2u + mid * rec_sz;
            uint16_t sec = 0u;
            if (!rd_u16(ctx->d, ctx->gpos_end, roff, &sec)) return false;
            if (sec == g2) {
                /* Per OpenType GPOS ValueRecord spec, PairPosFormat1 Device/VariationIndex offsets are relative to PairSet. */
                if (!apply_value_record(ctx, pset_off, roff + 2u, vf1, pos)) return false;
                if (!apply_value_record(ctx, pset_off, roff + 2u + sz1, vf2, pos2)) return false;
                *out_adv = ((vf2 & 0x00FFu) != 0u) ? (pos2 - pos + 1u) : 1u;
                return true;
            }
            if (sec < g2) lo = mid + 1u;
            else hi = mid;
        }
        return false;
    }
    if (fmt == 2u) {
        uint16_t cd1_rel = 0u, cd2_rel = 0u, c1_cnt = 0u, c2_cnt = 0u;
        size_t cd1_off = 0u, cd2_off = 0u;
        if (!rd_u16(ctx->d, ctx->gpos_end, sub_off + 8u, &cd1_rel) ||
            !rd_u16(ctx->d, ctx->gpos_end, sub_off + 10u, &cd2_rel) ||
            !rd_u16(ctx->d, ctx->gpos_end, sub_off + 12u, &c1_cnt) ||
            !rd_u16(ctx->d, ctx->gpos_end, sub_off + 14u, &c2_cnt)) return false;
        if (!add_off16(sub_off, cd1_rel, ctx->gpos_end, &cd1_off) ||
            !add_off16(sub_off, cd2_rel, ctx->gpos_end, &cd2_off)) return false;
        if (!consume_op(ctx)) return false;
        uint16_t c1 = class_def_lookup(ctx->d, ctx->gpos_end, cd1_off, ctx->glyphs[pos].glyph_id);
        uint16_t c2 = class_def_lookup(ctx->d, ctx->gpos_end, cd2_off, g2);
        if (c1 >= c1_cnt || c2 >= c2_cnt) return false;
        size_t pair_sz = sz1 + sz2;
        if (pair_sz == 0u) {
            *out_adv = 1u;
            return true;
        }
        size_t c2_stride = (size_t)c2_cnt * pair_sz;
        if (c2_cnt > 0u && c2_stride / c2_cnt != pair_sz) return false;
        size_t idx_off = (size_t)c1 * c2_stride + (size_t)c2 * pair_sz;
        size_t base_rec = sub_off + 16u;
        if (base_rec > ctx->gpos_end || idx_off > ctx->gpos_end - base_rec ||
            pair_sz > ctx->gpos_end - (base_rec + idx_off)) return false;
        size_t roff = base_rec + idx_off;
        if (!apply_value_record(ctx, sub_off, roff, vf1, pos)) return false;
        if (!apply_value_record(ctx, sub_off, roff + sz1, vf2, pos2)) return false;
        *out_adv = ((vf2 & 0x00FFu) != 0u) ? (pos2 - pos + 1u) : 1u;
        return true;
    }
    return false;
}

/* ---- LookupType 3: CursivePos (Format 1) ---- */

static bool apply_cursive_pos(gpos_ctx *ctx, size_t sub_off, size_t pos,
                              uint16_t flag, bool has_mf, uint16_t mf_set, size_t *out_adv) {
    uint16_t fmt = 0u, cov_rel = 0u, ecnt = 0u;
    size_t cov_off = 0u;
    if (!rd_u16(ctx->d, ctx->gpos_end, sub_off, &fmt) || fmt != 1u ||
        !rd_u16(ctx->d, ctx->gpos_end, sub_off + 2u, &cov_rel) ||
        !rd_u16(ctx->d, ctx->gpos_end, sub_off + 4u, &ecnt)) return false;
    if (!add_off16(sub_off, cov_rel, ctx->gpos_end, &cov_off)) return false;
    int32_t c1 = coverage_index(ctx->d, ctx->gpos_end, cov_off, ctx->glyphs[pos].glyph_id);
    if (c1 < 0 || (uint32_t)c1 >= ecnt) return false;
    uint16_t exit_rel = 0u;
    if (!rd_u16(ctx->d, ctx->gpos_end, sub_off + 6u + (size_t)c1 * 4u + 2u, &exit_rel) || exit_rel == 0u) {
        return false;
    }
    size_t pos2 = 0u;
    if (!next_non_ignored(ctx, pos + 1u, flag, has_mf, mf_set, &pos2)) return false;
    int32_t c2 = coverage_index(ctx->d, ctx->gpos_end, cov_off, ctx->glyphs[pos2].glyph_id);
    if (c2 < 0 || (uint32_t)c2 >= ecnt) return false;
    uint16_t entry_rel = 0u;
    if (!rd_u16(ctx->d, ctx->gpos_end, sub_off + 6u + (size_t)c2 * 4u, &entry_rel) || entry_rel == 0u) {
        return false;
    }
    size_t exit_off = 0u, entry_off = 0u;
    int64_t ex = 0, ey = 0, nx = 0, ny = 0;
    if (!add_off16(sub_off, exit_rel, ctx->gpos_end, &exit_off) ||
        !add_off16(sub_off, entry_rel, ctx->gpos_end, &entry_off) ||
        !read_anchor(ctx, exit_off, &ex, &ey) ||
        !read_anchor(ctx, entry_off, &nx, &ny)) return false;
    if (!consume_op(ctx)) return false;

    /* Adjust horizontal advances so shifted exit of pos meets entry of pos2, and chain Y offset. */
    ctx->work[pos].x_adv = sat_sub_i64(sat_add_i64(ex, ctx->work[pos].x_place), ctx->work[pos].nominal_adv);
    ctx->work[pos2].x_place = sat_sub_i64(ctx->work[pos2].x_place, nx);
    ctx->work[pos2].x_adv = sat_sub_i64(ctx->work[pos2].x_adv, nx);
    if (flag & 0x0001u) {
        /* RIGHT_TO_LEFT: first glyph aligns vertically to second glyph. */
        ctx->work[pos].attach_parent = (int32_t)pos2;
        ctx->work[pos].attach_dx = 0;
        ctx->work[pos].attach_dy = sat_sub_i64(ny, ey);
        ctx->work[pos].attach_kind = GPOS_ATTACH_CURSIVE_NX;
    } else {
        /* LTR: second glyph aligns vertically to first glyph. */
        ctx->work[pos2].attach_parent = (int32_t)pos;
        ctx->work[pos2].attach_dx = 0;
        ctx->work[pos2].attach_dy = sat_sub_i64(ey, ny);
        ctx->work[pos2].attach_kind = GPOS_ATTACH_CURSIVE_PR;
    }
    *out_adv = 1u;
    return true;
}

/* Helper to read MarkArray entry for mark_idx -> (mark_class, mark_ax, mark_ay). */
static bool read_mark_record(gpos_ctx *ctx, size_t mark_arr_off, uint32_t mark_idx,
                             uint16_t *out_class, int64_t *out_ax, int64_t *out_ay) {
    uint16_t mcnt = 0u;
    if (!rd_u16(ctx->d, ctx->gpos_end, mark_arr_off, &mcnt) || mark_idx >= mcnt) return false;
    size_t rec = mark_arr_off + 2u + (size_t)mark_idx * 4u;
    uint16_t mcls = 0u, anch_rel = 0u;
    size_t anch_off = 0u;
    if (!rd_u16(ctx->d, ctx->gpos_end, rec, &mcls) ||
        !rd_u16(ctx->d, ctx->gpos_end, rec + 2u, &anch_rel) ||
        !add_off16(mark_arr_off, anch_rel, ctx->gpos_end, &anch_off)) return false;
    if (!read_anchor(ctx, anch_off, out_ax, out_ay)) return false;
    *out_class = mcls;
    return true;
}

/* ---- LookupType 4: MarkToBasePos (Format 1) ---- */

static bool apply_mark_to_base(gpos_ctx *ctx, size_t sub_off, size_t pos, size_t *out_adv) {
    uint16_t fmt = 0u, mcov_rel = 0u, bcov_rel = 0u, cls_cnt = 0u, marr_rel = 0u, barr_rel = 0u;
    size_t mcov_off = 0u, bcov_off = 0u, marr_off = 0u, barr_off = 0u;
    if (!rd_u16(ctx->d, ctx->gpos_end, sub_off, &fmt) || fmt != 1u ||
        !rd_u16(ctx->d, ctx->gpos_end, sub_off + 2u, &mcov_rel) ||
        !rd_u16(ctx->d, ctx->gpos_end, sub_off + 4u, &bcov_rel) ||
        !rd_u16(ctx->d, ctx->gpos_end, sub_off + 6u, &cls_cnt) ||
        !rd_u16(ctx->d, ctx->gpos_end, sub_off + 8u, &marr_rel) ||
        !rd_u16(ctx->d, ctx->gpos_end, sub_off + 10u, &barr_rel)) return false;
    if (cls_cnt == 0u ||
        !add_off16(sub_off, mcov_rel, ctx->gpos_end, &mcov_off) ||
        !add_off16(sub_off, bcov_rel, ctx->gpos_end, &bcov_off) ||
        !add_off16(sub_off, marr_rel, ctx->gpos_end, &marr_off) ||
        !add_off16(sub_off, barr_rel, ctx->gpos_end, &barr_off)) return false;

    int32_t midx = coverage_index(ctx->d, ctx->gpos_end, mcov_off, ctx->glyphs[pos].glyph_id);
    if (midx < 0) return false;

    /* Find immediately preceding non-mark glyph (skipping intervening marks). */
    size_t base_pos = 0u;
    if (!prev_non_ignored(ctx, pos, 0x0008u, false, 0u, &base_pos)) return false;
    int32_t bidx = coverage_index(ctx->d, ctx->gpos_end, bcov_off, ctx->glyphs[base_pos].glyph_id);
    if (bidx < 0) return false;

    uint16_t mcls = 0u;
    int64_t max_x = 0, max_y = 0;
    if (!read_mark_record(ctx, marr_off, (uint32_t)midx, &mcls, &max_x, &max_y) || mcls >= cls_cnt) {
        return false;
    }
    uint16_t bcnt = 0u;
    if (!rd_u16(ctx->d, ctx->gpos_end, barr_off, &bcnt) || (uint32_t)bidx >= bcnt) return false;
    size_t anch_slot = barr_off + 2u + ((size_t)bidx * (size_t)cls_cnt + (size_t)mcls) * 2u;
    uint16_t banch_rel = 0u;
    size_t banch_off = 0u;
    int64_t bax = 0, bay = 0;
    if (!rd_u16(ctx->d, ctx->gpos_end, anch_slot, &banch_rel) ||
        !add_off16(barr_off, banch_rel, ctx->gpos_end, &banch_off) ||
        !read_anchor(ctx, banch_off, &bax, &bay)) return false;
    if (!consume_op(ctx)) return false;

    ctx->work[pos].attach_parent = (int32_t)base_pos;
    ctx->work[pos].attach_dx = sat_sub_i64(bax, max_x);
    ctx->work[pos].attach_dy = sat_sub_i64(bay, max_y);
    ctx->work[pos].attach_kind = GPOS_ATTACH_MARK;
    ctx->work[pos].is_attached_mark = true;
    *out_adv = 1u;
    return true;
}

/* ---- LookupType 5: MarkToLigaturePos (Format 1) ---- */

static bool apply_mark_to_ligature(gpos_ctx *ctx, size_t sub_off, size_t pos, size_t *out_adv) {
    uint16_t fmt = 0u, mcov_rel = 0u, lcov_rel = 0u, cls_cnt = 0u, marr_rel = 0u, larr_rel = 0u;
    size_t mcov_off = 0u, lcov_off = 0u, marr_off = 0u, larr_off = 0u;
    if (!rd_u16(ctx->d, ctx->gpos_end, sub_off, &fmt) || fmt != 1u ||
        !rd_u16(ctx->d, ctx->gpos_end, sub_off + 2u, &mcov_rel) ||
        !rd_u16(ctx->d, ctx->gpos_end, sub_off + 4u, &lcov_rel) ||
        !rd_u16(ctx->d, ctx->gpos_end, sub_off + 6u, &cls_cnt) ||
        !rd_u16(ctx->d, ctx->gpos_end, sub_off + 8u, &marr_rel) ||
        !rd_u16(ctx->d, ctx->gpos_end, sub_off + 10u, &larr_rel)) return false;
    if (cls_cnt == 0u ||
        !add_off16(sub_off, mcov_rel, ctx->gpos_end, &mcov_off) ||
        !add_off16(sub_off, lcov_rel, ctx->gpos_end, &lcov_off) ||
        !add_off16(sub_off, marr_rel, ctx->gpos_end, &marr_off) ||
        !add_off16(sub_off, larr_rel, ctx->gpos_end, &larr_off)) return false;

    int32_t midx = coverage_index(ctx->d, ctx->gpos_end, mcov_off, ctx->glyphs[pos].glyph_id);
    if (midx < 0) return false;

    /* Find preceding non-mark glyph (must be a covered ligature). */
    size_t lig_pos = 0u;
    if (!prev_non_ignored(ctx, pos, 0x0008u, false, 0u, &lig_pos)) return false;
    int32_t lidx = coverage_index(ctx->d, ctx->gpos_end, lcov_off, ctx->glyphs[lig_pos].glyph_id);
    if (lidx < 0) return false;

    uint16_t mcls = 0u;
    int64_t max_x = 0, max_y = 0;
    if (!read_mark_record(ctx, marr_off, (uint32_t)midx, &mcls, &max_x, &max_y) || mcls >= cls_cnt) {
        return false;
    }

    uint16_t lcnt = 0u;
    if (!rd_u16(ctx->d, ctx->gpos_end, larr_off, &lcnt) || (uint32_t)lidx >= lcnt) return false;
    uint16_t latt_rel = 0u;
    size_t latt_off = 0u;
    if (!rd_u16(ctx->d, ctx->gpos_end, larr_off + 2u + (size_t)lidx * 2u, &latt_rel) ||
        !add_off16(larr_off, latt_rel, ctx->gpos_end, &latt_off)) return false;
    uint16_t comp_cnt = 0u;
    if (!rd_u16(ctx->d, ctx->gpos_end, latt_off, &comp_cnt) || comp_cnt == 0u) return false;

    /* Select exact component index from GSUB ligature ownership, falling back to last component. */
    uint16_t comp_idx = (uint16_t)(comp_cnt - 1u);
    const im_gsub_glyph *lg = &ctx->glyphs[lig_pos];
    const im_gsub_glyph *mg = &ctx->glyphs[pos];
    if (lg->ligature_id != 0u && mg->ligature_id == lg->ligature_id) {
        comp_idx = mg->ligature_component;
        if (comp_idx >= comp_cnt) comp_idx = (uint16_t)(comp_cnt - 1u);
    }

    size_t anch_slot = latt_off + 2u + ((size_t)comp_idx * (size_t)cls_cnt + (size_t)mcls) * 2u;
    uint16_t lanch_rel = 0u;
    size_t lanch_off = 0u;
    int64_t lax = 0, lay = 0;
    if (!rd_u16(ctx->d, ctx->gpos_end, anch_slot, &lanch_rel) ||
        !add_off16(latt_off, lanch_rel, ctx->gpos_end, &lanch_off) ||
        !read_anchor(ctx, lanch_off, &lax, &lay)) return false;
    if (!consume_op(ctx)) return false;

    ctx->work[pos].attach_parent = (int32_t)lig_pos;
    ctx->work[pos].attach_dx = sat_sub_i64(lax, max_x);
    ctx->work[pos].attach_dy = sat_sub_i64(lay, max_y);
    ctx->work[pos].attach_kind = GPOS_ATTACH_MARK;
    ctx->work[pos].is_attached_mark = true;
    *out_adv = 1u;
    return true;
}

/* ---- LookupType 6: MarkToMarkPos (Format 1) ---- */

static bool apply_mark_to_mark(gpos_ctx *ctx, size_t sub_off, size_t pos,
                               uint16_t flag, bool has_mf, uint16_t mf_set, size_t *out_adv) {
    uint16_t fmt = 0u, m1cov_rel = 0u, m2cov_rel = 0u, cls_cnt = 0u, m1arr_rel = 0u, m2arr_rel = 0u;
    size_t m1cov_off = 0u, m2cov_off = 0u, m1arr_off = 0u, m2arr_off = 0u;
    if (!rd_u16(ctx->d, ctx->gpos_end, sub_off, &fmt) || fmt != 1u ||
        !rd_u16(ctx->d, ctx->gpos_end, sub_off + 2u, &m1cov_rel) ||
        !rd_u16(ctx->d, ctx->gpos_end, sub_off + 4u, &m2cov_rel) ||
        !rd_u16(ctx->d, ctx->gpos_end, sub_off + 6u, &cls_cnt) ||
        !rd_u16(ctx->d, ctx->gpos_end, sub_off + 8u, &m1arr_rel) ||
        !rd_u16(ctx->d, ctx->gpos_end, sub_off + 10u, &m2arr_rel)) return false;
    if (cls_cnt == 0u ||
        !add_off16(sub_off, m1cov_rel, ctx->gpos_end, &m1cov_off) ||
        !add_off16(sub_off, m2cov_rel, ctx->gpos_end, &m2cov_off) ||
        !add_off16(sub_off, m1arr_rel, ctx->gpos_end, &m1arr_off) ||
        !add_off16(sub_off, m2arr_rel, ctx->gpos_end, &m2arr_off)) return false;

    int32_t m1idx = coverage_index(ctx->d, ctx->gpos_end, m1cov_off, ctx->glyphs[pos].glyph_id);
    if (m1idx < 0) return false;

    /* Find immediately preceding non-ignored glyph (respecting MarkAttachmentType / MarkFilteringSet). */
    size_t m2_pos = 0u;
    if (!prev_non_ignored(ctx, pos, flag, has_mf, mf_set, &m2_pos)) return false;
    /* Do not attach across ligature components of different ligature_id/component. */
    const im_gsub_glyph *g1 = &ctx->glyphs[pos];
    const im_gsub_glyph *g2 = &ctx->glyphs[m2_pos];
    if (g1->ligature_id != 0u && g2->ligature_id != 0u &&
        (g1->ligature_id != g2->ligature_id || g1->ligature_component != g2->ligature_component)) {
        return false;
    }

    int32_t m2idx = coverage_index(ctx->d, ctx->gpos_end, m2cov_off, g2->glyph_id);
    if (m2idx < 0) return false;

    uint16_t mcls = 0u;
    int64_t m1ax = 0, m1ay = 0;
    if (!read_mark_record(ctx, m1arr_off, (uint32_t)m1idx, &mcls, &m1ax, &m1ay) || mcls >= cls_cnt) {
        return false;
    }
    uint16_t m2cnt = 0u;
    if (!rd_u16(ctx->d, ctx->gpos_end, m2arr_off, &m2cnt) || (uint32_t)m2idx >= m2cnt) return false;
    size_t anch_slot = m2arr_off + 2u + ((size_t)m2idx * (size_t)cls_cnt + (size_t)mcls) * 2u;
    uint16_t m2anch_rel = 0u;
    size_t m2anch_off = 0u;
    int64_t m2ax = 0, m2ay = 0;
    if (!rd_u16(ctx->d, ctx->gpos_end, anch_slot, &m2anch_rel) ||
        !add_off16(m2arr_off, m2anch_rel, ctx->gpos_end, &m2anch_off) ||
        !read_anchor(ctx, m2anch_off, &m2ax, &m2ay)) return false;
    if (!consume_op(ctx)) return false;

    ctx->work[pos].attach_parent = (int32_t)m2_pos;
    ctx->work[pos].attach_dx = sat_sub_i64(m2ax, m1ax);
    ctx->work[pos].attach_dy = sat_sub_i64(m2ay, m1ay);
    ctx->work[pos].attach_kind = GPOS_ATTACH_MARK;
    ctx->work[pos].is_attached_mark = true;
    *out_adv = 1u;
    return true;
}

/* ---- LookupType 7 & 8: ContextPos & ChainingContextPos (Formats 1, 2, 3) ---- */

static bool apply_pos_seq_records(gpos_ctx *ctx, size_t rec_off, uint16_t rec_cnt,
                                  const size_t *input_pos, uint16_t input_cnt,
                                  uint32_t depth, size_t *out_adv) {
    if (rec_off > ctx->gpos_end || (size_t)rec_cnt * 4u > ctx->gpos_end - rec_off) return false;
    for (uint16_t ri = 0u; ri < rec_cnt; ri++) {
        if (!consume_op(ctx)) return false;
        uint16_t seq_idx = 0u, lkp_idx = 0u;
        if (!rd_u16(ctx->d, ctx->gpos_end, rec_off + (size_t)ri * 4u, &seq_idx) ||
            !rd_u16(ctx->d, ctx->gpos_end, rec_off + (size_t)ri * 4u + 2u, &lkp_idx)) return false;
        if (seq_idx >= input_cnt) continue;
        size_t p = input_pos[seq_idx];
        if (p >= ctx->count) continue;
        size_t sub_adv = 1u;
        (void)apply_lookup_at(ctx, lkp_idx, p, depth + 1u, &sub_adv);
        if (ctx->budget_exhausted) return false;
    }
    *out_adv = (input_cnt > 0u) ? (input_pos[input_cnt - 1u] - input_pos[0] + 1u) : 1u;
    return true;
}

static bool apply_context_pos(gpos_ctx *ctx, size_t sub_off, size_t pos,
                              uint16_t flag, bool has_mf, uint16_t mf_set,
                              uint32_t depth, size_t *out_adv) {
    uint16_t fmt = 0u;
    if (!rd_u16(ctx->d, ctx->gpos_end, sub_off, &fmt)) return false;
    size_t matched[IM_GSUB_MAX_COMPONENTS];

    if (fmt == 1u) {
        uint16_t cov_rel = 0u, set_cnt = 0u;
        size_t cov_off = 0u;
        if (!rd_u16(ctx->d, ctx->gpos_end, sub_off + 2u, &cov_rel) ||
            !rd_u16(ctx->d, ctx->gpos_end, sub_off + 4u, &set_cnt) ||
            !add_off16(sub_off, cov_rel, ctx->gpos_end, &cov_off)) return false;
        int32_t cidx = coverage_index(ctx->d, ctx->gpos_end, cov_off, ctx->glyphs[pos].glyph_id);
        if (cidx < 0 || (uint32_t)cidx >= set_cnt) return false;
        uint16_t rset_rel = 0u;
        size_t rset_off = 0u;
        if (!rd_u16(ctx->d, ctx->gpos_end, sub_off + 6u + (size_t)cidx * 2u, &rset_rel) ||
            !add_off16(sub_off, rset_rel, ctx->gpos_end, &rset_off)) return false;
        uint16_t rcnt = 0u;
        if (!rd_u16(ctx->d, ctx->gpos_end, rset_off, &rcnt)) return false;
        for (uint16_t r = 0u; r < rcnt; r++) {
            if (!consume_op(ctx)) return false;
            uint16_t rule_rel = 0u;
            size_t rule_off = 0u;
            if (!rd_u16(ctx->d, ctx->gpos_end, rset_off + 2u + (size_t)r * 2u, &rule_rel) ||
                !add_off16(rset_off, rule_rel, ctx->gpos_end, &rule_off)) continue;
            uint16_t gcnt = 0u, pcnt = 0u;
            if (!rd_u16(ctx->d, ctx->gpos_end, rule_off, &gcnt) ||
                !rd_u16(ctx->d, ctx->gpos_end, rule_off + 2u, &pcnt)) continue;
            if (gcnt == 0u || gcnt > IM_GSUB_MAX_COMPONENTS) continue;
            matched[0] = pos;
            size_t cur = pos;
            bool ok = true;
            for (uint16_t i = 1u; i < gcnt; i++) {
                uint16_t want = 0u;
                size_t nxt = 0u;
                if (!rd_u16(ctx->d, ctx->gpos_end, rule_off + 4u + (size_t)(i - 1u) * 2u, &want) ||
                    !next_non_ignored(ctx, cur + 1u, flag, has_mf, mf_set, &nxt) ||
                    ctx->glyphs[nxt].glyph_id != want) {
                    ok = false;
                    break;
                }
                matched[i] = nxt;
                cur = nxt;
            }
            if (ctx->budget_exhausted) return false;
            if (!ok) continue;
            size_t rec_off = rule_off + 4u + (size_t)(gcnt - 1u) * 2u;
            return apply_pos_seq_records(ctx, rec_off, pcnt, matched, gcnt, depth, out_adv);
        }
        return false;
    }

    if (fmt == 2u) {
        uint16_t cov_rel = 0u, cd_rel = 0u, set_cnt = 0u;
        size_t cov_off = 0u, cd_off = 0u;
        if (!rd_u16(ctx->d, ctx->gpos_end, sub_off + 2u, &cov_rel) ||
            !rd_u16(ctx->d, ctx->gpos_end, sub_off + 4u, &cd_rel) ||
            !rd_u16(ctx->d, ctx->gpos_end, sub_off + 6u, &set_cnt) ||
            !add_off16(sub_off, cov_rel, ctx->gpos_end, &cov_off) ||
            !add_off16(sub_off, cd_rel, ctx->gpos_end, &cd_off)) return false;
        if (coverage_index(ctx->d, ctx->gpos_end, cov_off, ctx->glyphs[pos].glyph_id) < 0) return false;
        uint16_t cls0 = class_def_lookup(ctx->d, ctx->gpos_end, cd_off, ctx->glyphs[pos].glyph_id);
        if (cls0 >= set_cnt) return false;
        uint16_t cset_rel = 0u;
        size_t cset_off = 0u;
        if (!rd_u16(ctx->d, ctx->gpos_end, sub_off + 8u + (size_t)cls0 * 2u, &cset_rel) ||
            !add_off16(sub_off, cset_rel, ctx->gpos_end, &cset_off)) return false;
        uint16_t rcnt = 0u;
        if (!rd_u16(ctx->d, ctx->gpos_end, cset_off, &rcnt)) return false;
        for (uint16_t r = 0u; r < rcnt; r++) {
            if (!consume_op(ctx)) return false;
            uint16_t rule_rel = 0u;
            size_t rule_off = 0u;
            if (!rd_u16(ctx->d, ctx->gpos_end, cset_off + 2u + (size_t)r * 2u, &rule_rel) ||
                !add_off16(cset_off, rule_rel, ctx->gpos_end, &rule_off)) continue;
            uint16_t gcnt = 0u, pcnt = 0u;
            if (!rd_u16(ctx->d, ctx->gpos_end, rule_off, &gcnt) ||
                !rd_u16(ctx->d, ctx->gpos_end, rule_off + 2u, &pcnt)) continue;
            if (gcnt == 0u || gcnt > IM_GSUB_MAX_COMPONENTS) continue;
            matched[0] = pos;
            size_t cur = pos;
            bool ok = true;
            for (uint16_t i = 1u; i < gcnt; i++) {
                uint16_t want_cls = 0u;
                size_t nxt = 0u;
                if (!rd_u16(ctx->d, ctx->gpos_end, rule_off + 4u + (size_t)(i - 1u) * 2u, &want_cls) ||
                    !next_non_ignored(ctx, cur + 1u, flag, has_mf, mf_set, &nxt) ||
                    class_def_lookup(ctx->d, ctx->gpos_end, cd_off, ctx->glyphs[nxt].glyph_id) != want_cls) {
                    ok = false;
                    break;
                }
                matched[i] = nxt;
                cur = nxt;
            }
            if (ctx->budget_exhausted) return false;
            if (!ok) continue;
            size_t rec_off = rule_off + 4u + (size_t)(gcnt - 1u) * 2u;
            return apply_pos_seq_records(ctx, rec_off, pcnt, matched, gcnt, depth, out_adv);
        }
        return false;
    }

    if (fmt == 3u) {
        uint16_t gcnt = 0u, pcnt = 0u;
        if (!rd_u16(ctx->d, ctx->gpos_end, sub_off + 2u, &gcnt) ||
            !rd_u16(ctx->d, ctx->gpos_end, sub_off + 4u, &pcnt)) return false;
        if (gcnt == 0u || gcnt > IM_GSUB_MAX_COMPONENTS) return false;
        size_t cur = pos;
        for (uint16_t i = 0u; i < gcnt; i++) {
            if (!consume_op(ctx)) return false;
            uint16_t cov_rel = 0u;
            size_t cov_off = 0u;
            if (!rd_u16(ctx->d, ctx->gpos_end, sub_off + 6u + (size_t)i * 2u, &cov_rel) ||
                !add_off16(sub_off, cov_rel, ctx->gpos_end, &cov_off)) return false;
            size_t idx = pos;
            if (i > 0u) {
                if (!next_non_ignored(ctx, cur + 1u, flag, has_mf, mf_set, &idx)) return false;
            }
            if (coverage_index(ctx->d, ctx->gpos_end, cov_off, ctx->glyphs[idx].glyph_id) < 0) return false;
            matched[i] = idx;
            cur = idx;
        }
        size_t rec_off = sub_off + 6u + (size_t)gcnt * 2u;
        return apply_pos_seq_records(ctx, rec_off, pcnt, matched, gcnt, depth, out_adv);
    }
    return false;
}

static bool apply_chaining_context_pos(gpos_ctx *ctx, size_t sub_off, size_t pos,
                                       uint16_t flag, bool has_mf, uint16_t mf_set,
                                       uint32_t depth, size_t *out_adv) {
    uint16_t fmt = 0u;
    if (!rd_u16(ctx->d, ctx->gpos_end, sub_off, &fmt)) return false;
    size_t matched[IM_GSUB_MAX_COMPONENTS];

    if (fmt == 1u || fmt == 2u) {
        uint16_t cov_rel = 0u;
        size_t cov_off = 0u;
        if (!rd_u16(ctx->d, ctx->gpos_end, sub_off + 2u, &cov_rel) ||
            !add_off16(sub_off, cov_rel, ctx->gpos_end, &cov_off)) return false;
        int32_t cidx = coverage_index(ctx->d, ctx->gpos_end, cov_off, ctx->glyphs[pos].glyph_id);
        if (cidx < 0) return false;

        size_t bcd_off = 0u, icd_off = 0u, lcd_off = 0u;
        uint16_t set_cnt = 0u;
        size_t set_arr_off = 0u;
        uint32_t set_idx = (uint32_t)cidx;
        if (fmt == 1u) {
            if (!rd_u16(ctx->d, ctx->gpos_end, sub_off + 4u, &set_cnt)) return false;
            set_arr_off = sub_off + 6u;
        } else {
            uint16_t bcd_rel = 0u, icd_rel = 0u, lcd_rel = 0u;
            if (!rd_u16(ctx->d, ctx->gpos_end, sub_off + 4u, &bcd_rel) ||
                !rd_u16(ctx->d, ctx->gpos_end, sub_off + 6u, &icd_rel) ||
                !rd_u16(ctx->d, ctx->gpos_end, sub_off + 8u, &lcd_rel) ||
                !rd_u16(ctx->d, ctx->gpos_end, sub_off + 10u, &set_cnt) ||
                !add_off16(sub_off, bcd_rel, ctx->gpos_end, &bcd_off) ||
                !add_off16(sub_off, icd_rel, ctx->gpos_end, &icd_off) ||
                !add_off16(sub_off, lcd_rel, ctx->gpos_end, &lcd_off)) return false;
            set_idx = class_def_lookup(ctx->d, ctx->gpos_end, icd_off, ctx->glyphs[pos].glyph_id);
            set_arr_off = sub_off + 12u;
        }
        if (set_idx >= set_cnt) return false;
        uint16_t rset_rel = 0u;
        size_t rset_off = 0u;
        if (!rd_u16(ctx->d, ctx->gpos_end, set_arr_off + (size_t)set_idx * 2u, &rset_rel) ||
            !add_off16(sub_off, rset_rel, ctx->gpos_end, &rset_off)) return false;
        uint16_t rcnt = 0u;
        if (!rd_u16(ctx->d, ctx->gpos_end, rset_off, &rcnt)) return false;

        for (uint16_t r = 0u; r < rcnt; r++) {
            if (!consume_op(ctx)) return false;
            uint16_t rule_rel = 0u;
            size_t rule_off = 0u;
            if (!rd_u16(ctx->d, ctx->gpos_end, rset_off + 2u + (size_t)r * 2u, &rule_rel) ||
                !add_off16(rset_off, rule_rel, ctx->gpos_end, &rule_off)) continue;

            uint16_t bcnt = 0u, icnt = 0u, lcnt = 0u, pcnt = 0u;
            size_t p = rule_off;
            if (!rd_u16(ctx->d, ctx->gpos_end, p, &bcnt)) continue;
            p += 2u;
            size_t back_arr = p;
            if ((size_t)bcnt * 2u > ctx->gpos_end - p) continue;
            p += (size_t)bcnt * 2u;
            if (!rd_u16(ctx->d, ctx->gpos_end, p, &icnt) || icnt == 0u || icnt > IM_GSUB_MAX_COMPONENTS) continue;
            p += 2u;
            size_t in_arr = p;
            if ((size_t)(icnt - 1u) * 2u > ctx->gpos_end - p) continue;
            p += (size_t)(icnt - 1u) * 2u;
            if (!rd_u16(ctx->d, ctx->gpos_end, p, &lcnt)) continue;
            p += 2u;
            size_t look_arr = p;
            if ((size_t)lcnt * 2u > ctx->gpos_end - p) continue;
            p += (size_t)lcnt * 2u;
            if (!rd_u16(ctx->d, ctx->gpos_end, p, &pcnt)) continue;
            p += 2u;
            size_t rec_off = p;

            bool ok = true;
            /* Match input[1..icnt-1]. */
            matched[0] = pos;
            size_t cur = pos;
            for (uint16_t i = 1u; i < icnt && ok; i++) {
                uint16_t want = 0u;
                size_t nxt = 0u;
                if (!rd_u16(ctx->d, ctx->gpos_end, in_arr + (size_t)(i - 1u) * 2u, &want) ||
                    !next_non_ignored(ctx, cur + 1u, flag, has_mf, mf_set, &nxt)) {
                    ok = false;
                    break;
                }
                uint16_t got = (fmt == 1u) ? ctx->glyphs[nxt].glyph_id
                                           : class_def_lookup(ctx->d, ctx->gpos_end, icd_off, ctx->glyphs[nxt].glyph_id);
                if (got != want) { ok = false; break; }
                matched[i] = nxt;
                cur = nxt;
            }
            /* Match backtrack[0..bcnt-1] in reverse order from pos. */
            size_t bcur = pos;
            for (uint16_t i = 0u; i < bcnt && ok; i++) {
                uint16_t want = 0u;
                size_t prv = 0u;
                if (!rd_u16(ctx->d, ctx->gpos_end, back_arr + (size_t)i * 2u, &want) ||
                    !prev_non_ignored(ctx, bcur, flag, has_mf, mf_set, &prv)) {
                    ok = false;
                    break;
                }
                uint16_t got = (fmt == 1u) ? ctx->glyphs[prv].glyph_id
                                           : class_def_lookup(ctx->d, ctx->gpos_end, bcd_off, ctx->glyphs[prv].glyph_id);
                if (got != want) { ok = false; break; }
                bcur = prv;
            }
            /* Match lookahead[0..lcnt-1] forward from matched[icnt-1]. */
            size_t lcur = matched[icnt - 1u];
            for (uint16_t i = 0u; i < lcnt && ok; i++) {
                uint16_t want = 0u;
                size_t nxt = 0u;
                if (!rd_u16(ctx->d, ctx->gpos_end, look_arr + (size_t)i * 2u, &want) ||
                    !next_non_ignored(ctx, lcur + 1u, flag, has_mf, mf_set, &nxt)) {
                    ok = false;
                    break;
                }
                uint16_t got = (fmt == 1u) ? ctx->glyphs[nxt].glyph_id
                                           : class_def_lookup(ctx->d, ctx->gpos_end, lcd_off, ctx->glyphs[nxt].glyph_id);
                if (got != want) { ok = false; break; }
                lcur = nxt;
            }
            if (ctx->budget_exhausted) return false;
            if (!ok) continue;
            return apply_pos_seq_records(ctx, rec_off, pcnt, matched, icnt, depth, out_adv);
        }
        return false;
    }

    if (fmt == 3u) {
        uint16_t bcnt = 0u, icnt = 0u, lcnt = 0u, pcnt = 0u;
        size_t p = sub_off + 2u;
        if (!rd_u16(ctx->d, ctx->gpos_end, p, &bcnt)) return false;
        p += 2u;
        size_t back_cov = p;
        if ((size_t)bcnt * 2u > ctx->gpos_end - p) return false;
        p += (size_t)bcnt * 2u;
        if (!rd_u16(ctx->d, ctx->gpos_end, p, &icnt) || icnt == 0u || icnt > IM_GSUB_MAX_COMPONENTS) return false;
        p += 2u;
        size_t in_cov = p;
        if ((size_t)icnt * 2u > ctx->gpos_end - p) return false;
        p += (size_t)icnt * 2u;
        if (!rd_u16(ctx->d, ctx->gpos_end, p, &lcnt)) return false;
        p += 2u;
        size_t look_cov = p;
        if ((size_t)lcnt * 2u > ctx->gpos_end - p) return false;
        p += (size_t)lcnt * 2u;
        if (!rd_u16(ctx->d, ctx->gpos_end, p, &pcnt)) return false;
        p += 2u;
        size_t rec_off = p;

        size_t cur = pos;
        for (uint16_t i = 0u; i < icnt; i++) {
            if (!consume_op(ctx)) return false;
            uint16_t crel = 0u;
            size_t coff = 0u;
            if (!rd_u16(ctx->d, ctx->gpos_end, in_cov + (size_t)i * 2u, &crel) ||
                !add_off16(sub_off, crel, ctx->gpos_end, &coff)) return false;
            size_t idx = pos;
            if (i > 0u) {
                if (!next_non_ignored(ctx, cur + 1u, flag, has_mf, mf_set, &idx)) return false;
            }
            if (coverage_index(ctx->d, ctx->gpos_end, coff, ctx->glyphs[idx].glyph_id) < 0) return false;
            matched[i] = idx;
            cur = idx;
        }
        size_t bcur = pos;
        for (uint16_t i = 0u; i < bcnt; i++) {
            if (!consume_op(ctx)) return false;
            uint16_t crel = 0u;
            size_t coff = 0u;
            size_t prv = 0u;
            if (!rd_u16(ctx->d, ctx->gpos_end, back_cov + (size_t)i * 2u, &crel) ||
                !add_off16(sub_off, crel, ctx->gpos_end, &coff) ||
                !prev_non_ignored(ctx, bcur, flag, has_mf, mf_set, &prv)) return false;
            if (coverage_index(ctx->d, ctx->gpos_end, coff, ctx->glyphs[prv].glyph_id) < 0) return false;
            bcur = prv;
        }
        size_t lcur = matched[icnt - 1u];
        for (uint16_t i = 0u; i < lcnt; i++) {
            if (!consume_op(ctx)) return false;
            uint16_t crel = 0u;
            size_t coff = 0u;
            size_t nxt = 0u;
            if (!rd_u16(ctx->d, ctx->gpos_end, look_cov + (size_t)i * 2u, &crel) ||
                !add_off16(sub_off, crel, ctx->gpos_end, &coff) ||
                !next_non_ignored(ctx, lcur + 1u, flag, has_mf, mf_set, &nxt)) return false;
            if (coverage_index(ctx->d, ctx->gpos_end, coff, ctx->glyphs[nxt].glyph_id) < 0) return false;
            lcur = nxt;
        }
        return apply_pos_seq_records(ctx, rec_off, pcnt, matched, icnt, depth, out_adv);
    }
    return false;
}

/* ---- Lookup dispatch (Types 1..9) ---- */

static bool load_lookup_header(gpos_ctx *ctx, uint16_t lookup_idx,
                               uint16_t *out_type, uint16_t *out_flag, uint16_t *out_scnt,
                               size_t *out_loff, bool *out_has_mf, uint16_t *out_mf_set) {
    if (lookup_idx >= ctx->lookup_count) return false;
    uint16_t lrel = 0u;
    size_t loff = 0u;
    if (!rd_u16(ctx->d, ctx->gpos_end, ctx->lookup_list_off + 2u + (size_t)lookup_idx * 2u, &lrel) ||
        !add_off16(ctx->lookup_list_off, lrel, ctx->gpos_end, &loff)) return false;
    uint16_t ltype = 0u, lflag = 0u, scnt = 0u;
    if (!rd_u16(ctx->d, ctx->gpos_end, loff, &ltype) ||
        !rd_u16(ctx->d, ctx->gpos_end, loff + 2u, &lflag) ||
        !rd_u16(ctx->d, ctx->gpos_end, loff + 4u, &scnt)) return false;
    bool has_mf = (lflag & 0x0010u) != 0u;
    uint16_t mf_set = 0u;
    if (has_mf) {
        if (!rd_u16(ctx->d, ctx->gpos_end, loff + 6u + (size_t)scnt * 2u, &mf_set)) return false;
    }
    *out_type = ltype;
    *out_flag = lflag;
    *out_scnt = scnt;
    *out_loff = loff;
    *out_has_mf = has_mf;
    *out_mf_set = mf_set;
    return true;
}

static bool apply_subtable(gpos_ctx *ctx, uint16_t ltype, size_t sub_off, size_t pos,
                           uint16_t flag, bool has_mf, uint16_t mf_set,
                           uint32_t depth, size_t *out_adv) {
    if (ltype == 9u) {
        /* ExtensionPos Format 1: reject nested Type 9. */
        uint16_t fmt = 0u, ext_type = 0u;
        uint32_t ext_rel = 0u;
        size_t ext_off = 0u;
        if (!rd_u16(ctx->d, ctx->gpos_end, sub_off, &fmt) || fmt != 1u ||
            !rd_u16(ctx->d, ctx->gpos_end, sub_off + 2u, &ext_type) ||
            ext_type == 0u || ext_type >= 9u ||
            !rd_u32(ctx->d, ctx->gpos_end, sub_off + 4u, &ext_rel) ||
            !add_off32(sub_off, ext_rel, ctx->gpos_end, &ext_off)) return false;
        ltype = ext_type;
        sub_off = ext_off;
    }
    switch (ltype) {
        case 1u: return apply_single_pos(ctx, sub_off, pos, out_adv);
        case 2u: return apply_pair_pos(ctx, sub_off, pos, flag, has_mf, mf_set, out_adv);
        case 3u: return apply_cursive_pos(ctx, sub_off, pos, flag, has_mf, mf_set, out_adv);
        case 4u: return apply_mark_to_base(ctx, sub_off, pos, out_adv);
        case 5u: return apply_mark_to_ligature(ctx, sub_off, pos, out_adv);
        case 6u: return apply_mark_to_mark(ctx, sub_off, pos, flag, has_mf, mf_set, out_adv);
        case 7u: return apply_context_pos(ctx, sub_off, pos, flag, has_mf, mf_set, depth, out_adv);
        case 8u: return apply_chaining_context_pos(ctx, sub_off, pos, flag, has_mf, mf_set, depth, out_adv);
        default: return false;
    }
}

static bool apply_lookup_at(gpos_ctx *ctx, uint16_t lookup_idx, size_t pos,
                            uint32_t depth, size_t *out_advance) {
    *out_advance = 1u;
    if (depth >= IM_GPOS_MAX_RECURSION) return false;
    if (pos >= ctx->count || ctx->budget_exhausted) return false;
    if (!consume_op(ctx)) return false;

    uint16_t ltype = 0u, lflag = 0u, scnt = 0u, mf_set = 0u;
    size_t loff = 0u;
    bool has_mf = false;
    if (!load_lookup_header(ctx, lookup_idx, &ltype, &lflag, &scnt, &loff, &has_mf, &mf_set)) return false;
    if (glyph_ignored(ctx, ctx->glyphs[pos].glyph_id, lflag, has_mf, mf_set)) return false;

    for (uint16_t si = 0u; si < scnt; si++) {
        if (!consume_op(ctx)) return false;
        uint16_t srel = 0u;
        size_t soff = 0u;
        if (!rd_u16(ctx->d, ctx->gpos_end, loff + 6u + (size_t)si * 2u, &srel) ||
            !add_off16(loff, srel, ctx->gpos_end, &soff)) continue;
        size_t adv = 1u;
        if (apply_subtable(ctx, ltype, soff, pos, lflag, has_mf, mf_set, depth, &adv)) {
            *out_advance = adv ? adv : 1u;
            return true;
        }
        if (ctx->budget_exhausted) return false;
    }
    return false;
}

/* ---- ScriptList, LangSys, FeatureList, FeatureVariations ---- */

static bool find_lang_sys(const uint8_t *d, size_t end, size_t slist_off,
                          uint32_t script_tag, uint32_t lang_tag, size_t *out_ls_off) {
    uint16_t scnt = 0u;
    if (!rd_u16(d, end, slist_off, &scnt)) return false;
    size_t chosen_script = 0u;
    size_t dflt_script = 0u;
    for (uint16_t i = 0u; i < scnt; i++) {
        size_t rec = slist_off + 2u + (size_t)i * 6u;
        uint32_t tag = 0u;
        uint16_t rel = 0u;
        size_t soff = 0u;
        if (!rd_u32(d, end, rec, &tag) || !rd_u16(d, end, rec + 4u, &rel)) return false;
        if (!add_off16(slist_off, rel, end, &soff)) continue;
        if (tag == script_tag && chosen_script == 0u) chosen_script = soff;
        if (tag == IM_OT_TAG('D', 'F', 'L', 'T') && dflt_script == 0u) dflt_script = soff;
    }
    if (chosen_script == 0u) chosen_script = dflt_script;
    if (chosen_script == 0u) return false;

    uint16_t dflt_ls_rel = 0u, ls_cnt = 0u;
    if (!rd_u16(d, end, chosen_script, &dflt_ls_rel) ||
        !rd_u16(d, end, chosen_script + 2u, &ls_cnt)) return false;
    if (lang_tag != 0u) {
        for (uint16_t i = 0u; i < ls_cnt; i++) {
            size_t rec = chosen_script + 4u + (size_t)i * 6u;
            uint32_t tag = 0u;
            uint16_t rel = 0u;
            size_t lsoff = 0u;
            if (!rd_u32(d, end, rec, &tag) || !rd_u16(d, end, rec + 4u, &rel)) return false;
            if (tag == lang_tag && add_off16(chosen_script, rel, end, &lsoff)) {
                *out_ls_off = lsoff;
                return true;
            }
        }
    }
    if (dflt_ls_rel != 0u && add_off16(chosen_script, dflt_ls_rel, end, out_ls_off)) {
        return true;
    }
    return false;
}

/* Check GPOS v1.1 FeatureVariations for a matching FeatureTableSubstitution for feature_idx. */
static bool find_feature_variation_table(gpos_ctx *ctx, size_t fv_off, uint16_t feature_idx,
                                         size_t *out_feat_off) {
    if (fv_off == 0u || ctx->font->var_axis_count == 0u) return false;
    uint16_t major = 0u, minor = 0u;
    uint32_t rec_cnt = 0u;
    if (!rd_u16(ctx->d, ctx->gpos_end, fv_off, &major) || major != 1u ||
        !rd_u16(ctx->d, ctx->gpos_end, fv_off + 2u, &minor) ||
        !rd_u32(ctx->d, ctx->gpos_end, fv_off + 4u, &rec_cnt)) return false;
    if (rec_cnt > 256u) {
        ctx->budget_exhausted = true;
        return false;
    }
    for (uint32_t i = 0u; i < rec_cnt; i++) {
        if (!consume_op(ctx)) return false;
        uint32_t cset_rel = 0u, fsub_rel = 0u;
        if (!rd_u32(ctx->d, ctx->gpos_end, fv_off + 8u + (size_t)i * 8u, &cset_rel) ||
            !rd_u32(ctx->d, ctx->gpos_end, fv_off + 12u + (size_t)i * 8u, &fsub_rel)) return false;
        bool cond_ok = true;
        if (cset_rel != 0u) {
            size_t cset_off = 0u;
            if (!add_off32(fv_off, cset_rel, ctx->gpos_end, &cset_off)) { cond_ok = false; }
            else {
                uint16_t ccnt = 0u;
                if (!rd_u16(ctx->d, ctx->gpos_end, cset_off, &ccnt)) { cond_ok = false; }
                for (uint16_t ci = 0u; ci < ccnt && cond_ok; ci++) {
                    if (!consume_op(ctx)) return false;
                    uint32_t crel = 0u;
                    size_t coff = 0u;
                    if (!rd_u32(ctx->d, ctx->gpos_end, cset_off + 2u + (size_t)ci * 4u, &crel) ||
                        !add_off32(cset_off, crel, ctx->gpos_end, &coff)) { cond_ok = false; break; }
                    uint16_t cfmt = 0u, axis_idx = 0u;
                    int16_t fmin = 0, fmax = 0;
                    if (!rd_u16(ctx->d, ctx->gpos_end, coff, &cfmt) || cfmt != 1u ||
                        !rd_u16(ctx->d, ctx->gpos_end, coff + 2u, &axis_idx) ||
                        !rd_i16(ctx->d, ctx->gpos_end, coff + 4u, &fmin) ||
                        !rd_i16(ctx->d, ctx->gpos_end, coff + 6u, &fmax)) { cond_ok = false; break; }
                    int16_t coord = (axis_idx < ctx->font->var_axis_count) ? ctx->font->var_coords[axis_idx] : 0;
                    if (coord < fmin || coord > fmax) cond_ok = false;
                }
            }
        }
        if (ctx->budget_exhausted) return false;
        if (!cond_ok) continue;
        if (fsub_rel == 0u) return false;
        size_t fsub_off = 0u;
        if (!add_off32(fv_off, fsub_rel, ctx->gpos_end, &fsub_off)) return false;
        uint16_t smaj = 0u, smin = 0u, scnt = 0u;
        if (!rd_u16(ctx->d, ctx->gpos_end, fsub_off, &smaj) || smaj != 1u ||
            !rd_u16(ctx->d, ctx->gpos_end, fsub_off + 2u, &smin) ||
            !rd_u16(ctx->d, ctx->gpos_end, fsub_off + 4u, &scnt)) return false;
        for (uint16_t si = 0u; si < scnt; si++) {
            if (!consume_op(ctx)) return false;
            uint16_t fidx = 0u;
            uint32_t alt_rel = 0u;
            size_t alt_off = 0u;
            if (!rd_u16(ctx->d, ctx->gpos_end, fsub_off + 6u + (size_t)si * 6u, &fidx) ||
                !rd_u32(ctx->d, ctx->gpos_end, fsub_off + 8u + (size_t)si * 6u, &alt_rel)) continue;
            if (fidx == feature_idx && add_off32(fsub_off, alt_rel, ctx->gpos_end, &alt_off)) {
                *out_feat_off = alt_off;
                return true;
            }
        }
        return false; /* First matching FeatureVariationRecord governs per OpenType spec. */
    }
    return false;
}

static bool is_default_gpos_feature(uint32_t tag, bool enable_kerning) {
    if (tag == IM_OT_TAG('k', 'e', 'r', 'n')) return enable_kerning;
    return tag == IM_OT_TAG('m', 'a', 'r', 'k') ||
           tag == IM_OT_TAG('m', 'k', 'm', 'k') ||
           tag == IM_OT_TAG('c', 'u', 'r', 's') ||
           tag == IM_OT_TAG('d', 'i', 's', 't') ||
           tag == IM_OT_TAG('a', 'b', 'v', 'm') ||
           tag == IM_OT_TAG('b', 'l', 'w', 'm');
}

/* Determine effective feature enablement (last matching caller override wins; disabled enable_kerning suppresses kern). */
static bool feature_enabled(uint32_t tag, bool enable_kerning,
                            const im_opentype_feature *features, uint32_t feature_count) {
    if (tag == IM_OT_TAG('k', 'e', 'r', 'n') && !enable_kerning) return false;
    bool on = is_default_gpos_feature(tag, enable_kerning);
    for (uint32_t i = 0u; i < feature_count; i++) {
        if (features[i].tag == tag) {
            on = (features[i].value != 0u);
        }
    }
    return on;
}

static bool insert_lookup_sorted(gpos_ctx *ctx, uint16_t *arr, uint32_t *cnt, uint16_t lkp) {
    for (uint32_t i = 0u; i < *cnt; i++) {
        if (!consume_op(ctx)) return false;
        if (arr[i] == lkp) return true;
        if (arr[i] > lkp) {
            if (*cnt >= IM_GPOS_MAX_ACTIVE_LOOKUPS) {
                ctx->budget_exhausted = true;
                return false;
            }
            for (uint32_t j = *cnt; j > i; j--) {
                if (!consume_op(ctx)) return false;
                arr[j] = arr[j - 1u];
            }
            arr[i] = lkp;
            (*cnt)++;
            return true;
        }
    }
    if (*cnt >= IM_GPOS_MAX_ACTIVE_LOOKUPS) {
        ctx->budget_exhausted = true;
        return false;
    }
    arr[(*cnt)++] = lkp;
    return true;
}

/* ---- Attachment resolution (mark + cursive chains with cycle detection & depth cap) ---- */

static bool resolve_attachment(gpos_ctx *ctx, size_t idx, uint8_t *state, uint32_t *chain_depth,
                               int64_t *res_x, int64_t *res_y, uint32_t depth) {
    if (state[idx] == 2u) return true;
    if (state[idx] == 1u || depth >= IM_GPOS_MAX_ATTACH_DEPTH) {
        ctx->budget_exhausted = true;
        return false;
    }
    if (!consume_op(ctx)) return false;

    state[idx] = 1u;
    const gpos_work *w = &ctx->work[idx];
    int64_t x = w->x_place;
    int64_t y = w->y_place;
    uint32_t cdepth = 0u;

    if (w->attach_kind != GPOS_ATTACH_NONE && w->attach_parent >= 0 && (size_t)w->attach_parent < ctx->count) {
        size_t p = (size_t)w->attach_parent;
        if (!resolve_attachment(ctx, p, state, chain_depth, res_x, res_y, depth + 1u)) {
            return false;
        }
        if (chain_depth[p] + 1u >= IM_GPOS_MAX_ATTACH_DEPTH) {
            ctx->budget_exhausted = true;
            return false;
        }
        cdepth = chain_depth[p] + 1u;
        if (w->attach_kind == GPOS_ATTACH_MARK) {
            int64_t dx_pen = 0;
            if (p < idx) {
                for (size_t k = p; k < idx; k++) {
                    if (!consume_op(ctx)) return false;
                    dx_pen = sat_add_i64(dx_pen, sat_add_i64(ctx->work[k].nominal_adv, ctx->work[k].x_adv));
                }
            } else if (idx < p) {
                for (size_t k = idx; k < p; k++) {
                    if (!consume_op(ctx)) return false;
                    dx_pen = sat_sub_i64(dx_pen, sat_add_i64(ctx->work[k].nominal_adv, ctx->work[k].x_adv));
                }
            }
            x = sat_add_i64(sat_sub_i64(sat_add_i64(res_x[p], w->attach_dx), dx_pen), w->x_place);
            y = sat_add_i64(sat_add_i64(res_y[p], w->attach_dy), w->y_place);
        } else {
            /* Cursive attachment chains Y only (X was already applied via advances/placement). */
            y = sat_add_i64(sat_add_i64(res_y[p], w->attach_dy), w->y_place);
        }
    }

    res_x[idx] = x;
    res_y[idx] = y;
    chain_depth[idx] = cdepth;
    state[idx] = 2u;
    return !ctx->budget_exhausted;
}

/* ---- Legacy TrueType kern fallback (Format 0 & Format 2, additive & override) ---- */

static bool kern_fmt0_lookup(gpos_ctx *ctx, const uint8_t *d, size_t sub_body, size_t sub_end,
                             uint16_t left, uint16_t right, int16_t *out_val) {
    uint16_t npairs = 0u;
    if (!rd_u16(d, sub_end, sub_body, &npairs) || npairs == 0u) return false;
    size_t arr = sub_body + 8u;
    if (arr > sub_end || (size_t)npairs > (sub_end - arr) / 6u) return false;
    uint32_t target = ((uint32_t)left << 16) | (uint32_t)right;
    size_t lo = 0u, hi = npairs;
    while (lo < hi) {
        if (!consume_op(ctx)) return false;
        size_t mid = lo + (hi - lo) / 2u;
        uint32_t key = 0u;
        if (!rd_u32(d, sub_end, arr + mid * 6u, &key)) return false;
        if (key == target) {
            return rd_i16(d, sub_end, arr + mid * 6u + 4u, out_val);
        }
        if (key < target) lo = mid + 1u;
        else hi = mid;
    }
    return false;
}

static bool kern_fmt2_lookup(gpos_ctx *ctx, const uint8_t *d, size_t sub_start, size_t sub_body, size_t sub_end,
                             uint16_t left, uint16_t right, int16_t *out_val) {
    if (!consume_op(ctx)) return false;
    uint16_t row_width = 0u, lcls_rel = 0u, rcls_rel = 0u, arr_rel = 0u;
    if (!rd_u16(d, sub_end, sub_body, &row_width) ||
        !rd_u16(d, sub_end, sub_body + 2u, &lcls_rel) ||
        !rd_u16(d, sub_end, sub_body + 4u, &rcls_rel) ||
        !rd_u16(d, sub_end, sub_body + 6u, &arr_rel)) return false;
    (void)row_width;
    size_t lcls_off = 0u, rcls_off = 0u, arr_off = 0u;
    if (!add_off16(sub_start, lcls_rel, sub_end, &lcls_off) ||
        !add_off16(sub_start, rcls_rel, sub_end, &rcls_off) ||
        !add_off16(sub_start, arr_rel, sub_end, &arr_off)) return false;

    uint16_t l_first = 0u, l_ng = 0u, r_first = 0u, r_ng = 0u;
    if (!rd_u16(d, sub_end, lcls_off, &l_first) || !rd_u16(d, sub_end, lcls_off + 2u, &l_ng) ||
        !rd_u16(d, sub_end, rcls_off, &r_first) || !rd_u16(d, sub_end, rcls_off + 2u, &r_ng)) return false;

    /* Per OpenType kern Format 2: out-of-range glyphs use default class 0 (row/col offset 0 from array). */
    size_t l_val = arr_rel;
    if (left >= l_first && (uint32_t)(left - l_first) < l_ng) {
        uint16_t v = 0u;
        if (!rd_u16(d, sub_end, lcls_off + 4u + (size_t)(left - l_first) * 2u, &v)) return false;
        l_val = (size_t)v;
    }
    size_t r_val = 0u;
    if (right >= r_first && (uint32_t)(right - r_first) < r_ng) {
        uint16_t v = 0u;
        if (!rd_u16(d, sub_end, rcls_off + 4u + (size_t)(right - r_first) * 2u, &v)) return false;
        r_val = (size_t)v;
    }
    /* Left class values are pre-scaled byte offsets from subtable start (or array start); right class values are byte offsets. */
    size_t cell_off = sub_start + l_val + r_val;
    if (l_val < arr_rel) {
        /* Some fonts store left class values relative to array start rather than subtable start. */
        cell_off = arr_off + l_val + r_val;
    }
    if (cell_off < arr_off || cell_off > sub_end || sub_end - cell_off < 2u) return false;
    return rd_i16(d, sub_end, cell_off, out_val);
}

static void apply_legacy_kern(gpos_ctx *ctx) {
    const im_font *font = ctx->font;
    if (!font || !font->data || font->kern_len < 4u || ctx->count < 2u) return;
    if ((size_t)font->kern_off > font->size || (size_t)font->kern_len > font->size - (size_t)font->kern_off) {
        return;
    }
    const uint8_t *d = font->data;
    size_t base = (size_t)font->kern_off;
    size_t end = base + (size_t)font->kern_len;

    uint16_t ver16 = 0u;
    if (!rd_u16(d, end, base, &ver16)) return;
    uint32_t ntables = 0u;
    size_t pos = base;
    bool apple_fmt = false;
    if (ver16 == 0u) {
        uint16_t nt = 0u;
        if (!rd_u16(d, end, base + 2u, &nt)) return;
        ntables = nt;
        pos = base + 4u;
    } else if (ver16 == 1u) {
        uint16_t minor = 0u;
        if (!rd_u16(d, end, base + 2u, &minor) || minor != 0u) return;
        if (!rd_u32(d, end, base + 4u, &ntables)) return;
        pos = base + 8u;
        apple_fmt = true;
    } else {
        return;
    }
    if (ntables > 64u) {
        ctx->budget_exhausted = true;
        return;
    }

    int64_t *kern_acc = (int64_t *)ctx->alloc.alloc(ctx->alloc.ctx, ctx->count * sizeof(int64_t));
    if (!kern_acc) {
        ctx->oom = true;
        return;
    }
    zero_mem(kern_acc, ctx->count * sizeof(int64_t));

    for (uint32_t t = 0u; t < ntables && pos < end; t++) {
        if (!consume_op(ctx)) break;
        size_t sub_start = pos;
        size_t sub_len = 0u;
        size_t sub_body = 0u;
        uint8_t fmt = 0u;
        bool is_horiz = false;
        bool is_override = false;
        if (!apple_fmt) {
            uint16_t sver = 0u, slen = 0u, cov = 0u;
            if (!rd_u16(d, end, pos, &sver) || !rd_u16(d, end, pos + 2u, &slen) ||
                !rd_u16(d, end, pos + 4u, &cov)) break;
            if (slen < 6u || (size_t)slen > end - pos) break;
            sub_len = (size_t)slen;
            sub_body = pos + 6u;
            fmt = (uint8_t)(cov >> 8);
            /* OpenType coverage: bit 0=horizontal, bit 1=minimum, bit 2=cross-stream, bit 3=override. */
            is_horiz = ((cov & 0x0001u) != 0u) && ((cov & 0x0006u) == 0u);
            is_override = (cov & 0x0008u) != 0u;
        } else {
            uint32_t slen = 0u;
            uint16_t cov = 0u, tuple = 0u;
            if (!rd_u32(d, end, pos, &slen) || !rd_u16(d, end, pos + 4u, &cov) ||
                !rd_u16(d, end, pos + 6u, &tuple)) break;
            if (slen < 8u || (size_t)slen > end - pos) break;
            sub_len = (size_t)slen;
            sub_body = pos + 8u;
            fmt = (uint8_t)(cov & 0x00FFu);
            /* Apple coverage: 0x8000=vertical, 0x4000=cross-stream, 0x2000=variation. */
            is_horiz = (cov & 0xE000u) == 0u;
            is_override = false;
        }
        size_t sub_end = sub_start + sub_len;
        pos = sub_end;
        if (!is_horiz || (fmt != 0u && fmt != 2u)) continue;

        for (size_t i = 0u; i + 1u < ctx->count; i++) {
            int16_t kv = 0;
            bool found = false;
            if (fmt == 0u) {
                found = kern_fmt0_lookup(ctx, d, sub_body, sub_end,
                                         ctx->glyphs[i].glyph_id, ctx->glyphs[i + 1u].glyph_id, &kv);
            } else {
                found = kern_fmt2_lookup(ctx, d, sub_start, sub_body, sub_end,
                                         ctx->glyphs[i].glyph_id, ctx->glyphs[i + 1u].glyph_id, &kv);
            }
            if (ctx->budget_exhausted) break;
            if (found) {
                if (is_override) {
                    kern_acc[i] = (int64_t)kv;
                } else {
                    kern_acc[i] = sat_add_i64(kern_acc[i], (int64_t)kv);
                }
            }
        }
        if (ctx->budget_exhausted) break;
    }

    if (!ctx->budget_exhausted) {
        for (size_t i = 0u; i + 1u < ctx->count; i++) {
            if (kern_acc[i] != 0) {
                ctx->work[i].x_adv = sat_add_i64(ctx->work[i].x_adv, kern_acc[i]);
            }
        }
    }
    ctx->alloc.free(ctx->alloc.ctx, kern_acc, ctx->count * sizeof(int64_t));
}

/* ---- Public entry point ---- */

bool im_gpos_shape(const im_font *font, uint32_t script_tag, uint32_t lang_tag,
                   const im_opentype_feature *features, uint32_t feature_count,
                   bool enable_kerning, im_fixed font_size_px, im_allocator alloc,
                   const im_gsub_glyph *glyphs, size_t count,
                   im_gpos_pos *out_pos, uint32_t *out_ops, bool *out_budget_exhausted) {
    if (out_ops) *out_ops = 0u;
    if (out_budget_exhausted) *out_budget_exhausted = false;
    if (!font || !font->data) return false;
    if (feature_count > 0u && !features) return false;
    if (count == 0u) return true;
    if (!glyphs || !out_pos || !alloc.alloc || !alloc.free) return false;

    zero_mem(out_pos, count * sizeof(im_gpos_pos));

    gpos_work *work = (gpos_work *)alloc.alloc(alloc.ctx, count * sizeof(gpos_work));
    if (!work) return false;
    zero_mem(work, count * sizeof(gpos_work));

    for (size_t i = 0u; i < count; i++) {
        im_glyph_metrics gm;
        if (im_font_glyph_metrics(font, glyphs[i].glyph_id, &gm)) {
            work[i].nominal_adv = (int64_t)gm.advance_width;
        }
        work[i].attach_parent = -1;
    }

    uint64_t budget64 = (uint64_t)count * 64u;
    if (budget64 < (uint64_t)IM_GPOS_MIN_OP_BUDGET) budget64 = (uint64_t)IM_GPOS_MIN_OP_BUDGET;
    if (budget64 > (uint64_t)IM_GPOS_MAX_OP_BUDGET) budget64 = (uint64_t)IM_GPOS_MAX_OP_BUDGET;

    gpos_ctx ctx;
    zero_mem(&ctx, sizeof(ctx));
    ctx.font = font;
    ctx.d = font->data;
    ctx.font_size_px = font_size_px;
    ctx.alloc = alloc;
    ctx.glyphs = glyphs;
    ctx.work = work;
    ctx.count = count;
    ctx.op_budget = (uint32_t)budget64;

    bool has_active_gpos_kern = false;
    bool has_valid_gpos = false;

    if (font->gpos_len >= 10u &&
        (size_t)font->gpos_off <= font->size &&
        (size_t)font->gpos_len <= font->size - (size_t)font->gpos_off) {
        size_t base = (size_t)font->gpos_off;
        size_t end = base + (size_t)font->gpos_len;
        uint16_t major = 0u, minor = 0u, sl_rel = 0u, fl_rel = 0u, ll_rel = 0u;
        size_t sl_off = 0u, fl_off = 0u, ll_off = 0u;
        if (rd_u16(ctx.d, end, base, &major) && major == 1u &&
            rd_u16(ctx.d, end, base + 2u, &minor) &&
            rd_u16(ctx.d, end, base + 4u, &sl_rel) &&
            rd_u16(ctx.d, end, base + 6u, &fl_rel) &&
            rd_u16(ctx.d, end, base + 8u, &ll_rel) &&
            add_off16(base, sl_rel, end, &sl_off) &&
            add_off16(base, fl_rel, end, &fl_off) &&
            add_off16(base, ll_rel, end, &ll_off)) {
            uint16_t lkp_cnt = 0u;
            if (rd_u16(ctx.d, end, ll_off, &lkp_cnt)) {
                ctx.gpos_base = base;
                ctx.gpos_end = end;
                ctx.lookup_list_off = ll_off;
                ctx.lookup_count = lkp_cnt;
                has_valid_gpos = true;

                size_t fv_off = 0u;
                if (minor >= 1u) {
                    uint32_t fv_rel = 0u;
                    if (rd_u32(ctx.d, end, base + 10u, &fv_rel) && fv_rel != 0u) {
                        (void)add_off32(base, fv_rel, end, &fv_off);
                    }
                }

                uint32_t eff_script = script_tag ? script_tag : IM_OT_TAG('D', 'F', 'L', 'T');
                size_t ls_off = 0u;
                if (find_lang_sys(ctx.d, end, sl_off, eff_script, lang_tag, &ls_off)) {
                    uint16_t req_fidx = 0xFFFFu, fidx_cnt = 0u, flist_cnt = 0u;
                    if (rd_u16(ctx.d, end, ls_off + 2u, &req_fidx) &&
                        rd_u16(ctx.d, end, ls_off + 4u, &fidx_cnt) &&
                        rd_u16(ctx.d, end, fl_off, &flist_cnt)) {
                        uint16_t active[IM_GPOS_MAX_ACTIVE_LOOKUPS];
                        uint32_t active_cnt = 0u;

                        /* Required feature first, then listed features. */
                        for (uint32_t pass = 0u; pass < (uint32_t)fidx_cnt + 1u && !ctx.budget_exhausted; pass++) {
                            uint16_t fidx = 0xFFFFu;
                            bool is_req = (pass == 0u);
                            if (is_req) {
                                fidx = req_fidx;
                                if (fidx == 0xFFFFu) continue;
                            } else {
                                if (!rd_u16(ctx.d, end, ls_off + 6u + (size_t)(pass - 1u) * 2u, &fidx)) break;
                            }
                            if (!consume_op(&ctx)) break;
                            if (fidx >= flist_cnt) continue;
                            size_t frec = fl_off + 2u + (size_t)fidx * 6u;
                            uint32_t ftag = 0u;
                            uint16_t frel = 0u;
                            size_t foff = 0u;
                            if (!rd_u32(ctx.d, end, frec, &ftag) || !rd_u16(ctx.d, end, frec + 4u, &frel)) continue;
                            if (!is_req && !feature_enabled(ftag, enable_kerning, features, feature_count)) {
                                continue;
                            }
                            if (is_req && ftag == IM_OT_TAG('k', 'e', 'r', 'n') && !enable_kerning) {
                                continue;
                            }
                            size_t alt_foff = 0u;
                            if (find_feature_variation_table(&ctx, fv_off, fidx, &alt_foff)) {
                                foff = alt_foff;
                            } else if (!add_off16(fl_off, frel, end, &foff)) {
                                continue;
                            }
                            uint16_t fl_cnt = 0u;
                            if (!rd_u16(ctx.d, end, foff + 2u, &fl_cnt)) continue;
                            for (uint16_t li = 0u; li < fl_cnt; li++) {
                                if (!consume_op(&ctx)) break;
                                uint16_t lkp = 0u;
                                if (!rd_u16(ctx.d, end, foff + 4u + (size_t)li * 2u, &lkp)) break;
                                uint16_t lt = 0u, lf = 0u, ls = 0u, lmf = 0u;
                                size_t llo = 0u;
                                bool lhmf = false;
                                if (load_lookup_header(&ctx, lkp, &lt, &lf, &ls, &llo, &lhmf, &lmf)) {
                                    if (!insert_lookup_sorted(&ctx, active, &active_cnt, lkp)) break;
                                    if (ftag == IM_OT_TAG('k', 'e', 'r', 'n')) {
                                        has_active_gpos_kern = true;
                                    }
                                }
                            }
                        }

                        /* Execute active GPOS lookups in ascending LookupList order. */
                        for (uint32_t ai = 0u; ai < active_cnt && !ctx.budget_exhausted; ai++) {
                            size_t pos = 0u;
                            while (pos < ctx.count && !ctx.budget_exhausted) {
                                size_t adv = 1u;
                                (void)apply_lookup_at(&ctx, active[ai], pos, 0u, &adv);
                                pos += adv ? adv : 1u;
                            }
                        }
                    }
                }
            }
        }
    }

    /* Legacy kern fallback: strictly when kerning is enabled, not disabled by features,
       GPOS has no active kern lookup, and op budget has not been exhausted. */
    (void)has_valid_gpos;
    if (!ctx.budget_exhausted && !has_active_gpos_kern &&
        feature_enabled(IM_OT_TAG('k', 'e', 'r', 'n'), enable_kerning, features, feature_count)) {
        apply_legacy_kern(&ctx);
        if (ctx.oom) {
            alloc.free(alloc.ctx, work, count * sizeof(gpos_work));
            return false;
        }
    }

    /* Resolve mark and cursive attachment chains into final glyph-local placements. */
    if (!ctx.budget_exhausted) {
        uint8_t *state = (uint8_t *)alloc.alloc(alloc.ctx, count);
        uint32_t *chain_depth = (uint32_t *)alloc.alloc(alloc.ctx, count * sizeof(uint32_t));
        int64_t *res_x = (int64_t *)alloc.alloc(alloc.ctx, count * sizeof(int64_t));
        int64_t *res_y = (int64_t *)alloc.alloc(alloc.ctx, count * sizeof(int64_t));
        if (!state || !chain_depth || !res_x || !res_y) {
            if (state) alloc.free(alloc.ctx, state, count);
            if (chain_depth) alloc.free(alloc.ctx, chain_depth, count * sizeof(uint32_t));
            if (res_x) alloc.free(alloc.ctx, res_x, count * sizeof(int64_t));
            if (res_y) alloc.free(alloc.ctx, res_y, count * sizeof(int64_t));
            alloc.free(alloc.ctx, work, count * sizeof(gpos_work));
            return false;
        }
        zero_mem(state, count);
        zero_mem(chain_depth, count * sizeof(uint32_t));
        zero_mem(res_x, count * sizeof(int64_t));
        zero_mem(res_y, count * sizeof(int64_t));
        for (size_t i = 0u; i < count && !ctx.budget_exhausted; i++) {
            (void)resolve_attachment(&ctx, i, state, chain_depth, res_x, res_y, 0u);
        }
        if (!ctx.budget_exhausted) {
            for (size_t i = 0u; i < count; i++) {
                out_pos[i].x_placement = clamp_i32(res_x[i]);
                out_pos[i].y_placement = clamp_i32(res_y[i]);
                out_pos[i].x_advance = clamp_i32(work[i].x_adv);
                out_pos[i].y_advance = clamp_i32(work[i].y_adv);
                out_pos[i].is_attached_mark = work[i].is_attached_mark;
            }
        }
        alloc.free(alloc.ctx, state, count);
        alloc.free(alloc.ctx, chain_depth, count * sizeof(uint32_t));
        alloc.free(alloc.ctx, res_x, count * sizeof(int64_t));
        alloc.free(alloc.ctx, res_y, count * sizeof(int64_t));
    }

    alloc.free(alloc.ctx, work, count * sizeof(gpos_work));

    if (ctx.budget_exhausted) {
        /* Deterministic cap exhaustion: atomically zero out_pos, never apply legacy kern. */
        zero_mem(out_pos, count * sizeof(im_gpos_pos));
        if (out_budget_exhausted) *out_budget_exhausted = true;
    }
    if (out_ops) *out_ops = ctx.ops_executed;
    return true;
}
