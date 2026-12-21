/* Impossible UI: portable fixed-point OpenType variable font support (fvar, avar, gvar, HVAR). */
#include "font_variable.h"

static void var_zero(void *dst, size_t n) {
    uint8_t *p = (uint8_t *)dst;
    for (size_t i = 0; i < n; ++i) p[i] = 0;
}

static bool var_range_ok(size_t size, size_t off, size_t len) {
    return off <= size && len <= size - off;
}

static bool var_rd_u8(const uint8_t *d, size_t sz, size_t off, uint8_t *out) {
    if (!var_range_ok(sz, off, 1u)) return false;
    *out = d[off];
    return true;
}

static bool var_rd_u16(const uint8_t *d, size_t sz, size_t off, uint16_t *out) {
    if (!var_range_ok(sz, off, 2u)) return false;
    *out = (uint16_t)(((uint16_t)d[off] << 8) | (uint16_t)d[off + 1u]);
    return true;
}

static bool var_rd_i16(const uint8_t *d, size_t sz, size_t off, int16_t *out) {
    uint16_t u = 0;
    if (!var_rd_u16(d, sz, off, &u)) return false;
    *out = (int16_t)u;
    return true;
}

static bool var_rd_u32(const uint8_t *d, size_t sz, size_t off, uint32_t *out) {
    if (!var_range_ok(sz, off, 4u)) return false;
    *out = ((uint32_t)d[off] << 24) | ((uint32_t)d[off + 1u] << 16) |
           ((uint32_t)d[off + 2u] << 8) | (uint32_t)d[off + 3u];
    return true;
}

static bool var_rd_i32(const uint8_t *d, size_t sz, size_t off, int32_t *out) {
    uint32_t u = 0;
    if (!var_rd_u32(d, sz, off, &u)) return false;
    *out = (int32_t)u;
    return true;
}

static int64_t var_div_round(int64_t num, int64_t den) {
    if (den == 0) return 0;
    if (den < 0) {
        num = -num;
        den = -den;
    }
    if (num >= 0) return (num + den / 2) / den;
    return -((-num + den / 2) / den);
}

static int32_t var_round_q14_to_i32(int64_t q14) {
    int64_t r = var_div_round(q14, 16384);
    if (r > INT32_MAX) return INT32_MAX;
    if (r < INT32_MIN) return INT32_MIN;
    return (int32_t)r;
}

/* ---- fvar parsing ---- */

typedef struct fvar_header {
    uint32_t axes_off;
    uint16_t axis_count;
    uint16_t axis_size;
} fvar_header;

static bool parse_fvar_header(const im_font *font, fvar_header *out) {
    if (!font || !font->data || font->fvar_len < 16u) return false;
    if (!var_range_ok(font->size, font->fvar_off, font->fvar_len)) return false;
    const uint8_t *d = font->data;
    size_t base = font->fvar_off;
    size_t end = base + font->fvar_len;
    uint16_t maj = 0, min = 0, axes_off = 0, axis_cnt = 0, axis_sz = 0;
    if (!var_rd_u16(d, end, base + 0u, &maj) ||
        !var_rd_u16(d, end, base + 2u, &min) ||
        !var_rd_u16(d, end, base + 4u, &axes_off) ||
        !var_rd_u16(d, end, base + 8u, &axis_cnt) ||
        !var_rd_u16(d, end, base + 10u, &axis_sz)) {
        return false;
    }
    if (maj != 1u || min != 0u) return false;
    if (axes_off < 16u || axis_sz < 20u) return false;
    if (axis_cnt == 0u || axis_cnt > IM_FONT_MAX_AXES) return false;
    size_t axes_bytes = (size_t)axis_cnt * (size_t)axis_sz;
    if (!var_range_ok(font->fvar_len, axes_off, axes_bytes)) return false;
    out->axes_off = (uint32_t)axes_off;
    out->axis_count = axis_cnt;
    out->axis_size = axis_sz;
    return true;
}

static bool read_fvar_axis(const im_font *font, const fvar_header *hdr, uint16_t idx, im_font_axis *out) {
    if (idx >= hdr->axis_count) return false;
    const uint8_t *d = font->data;
    size_t end = (size_t)font->fvar_off + (size_t)font->fvar_len;
    size_t pos = (size_t)font->fvar_off + (size_t)hdr->axes_off + (size_t)idx * (size_t)hdr->axis_size;
    uint32_t tag = 0;
    int32_t min_v = 0, def_v = 0, max_v = 0;
    uint16_t flags = 0;
    if (!var_rd_u32(d, end, pos + 0u, &tag) ||
        !var_rd_i32(d, end, pos + 4u, &min_v) ||
        !var_rd_i32(d, end, pos + 8u, &def_v) ||
        !var_rd_i32(d, end, pos + 12u, &max_v) ||
        !var_rd_u16(d, end, pos + 16u, &flags)) {
        return false;
    }
    if (min_v > def_v || def_v > max_v) return false;
    out->tag = tag;
    out->min_value = min_v;
    out->default_value = def_v;
    out->max_value = max_v;
    out->flags = flags;
    return true;
}

bool im_font_var_init(im_font *font) {
    if (!font) return false;
    font->var_axis_count = 0;
    font->var_active = false;
    font->var_opsz_explicit = false;
    var_zero(font->var_coords, sizeof(font->var_coords));
    var_zero(font->var_design_coords, sizeof(font->var_design_coords));
    if (font->fvar_len == 0) return true;

    fvar_header hdr;
    if (!parse_fvar_header(font, &hdr)) return false;
    for (uint16_t i = 0; i < hdr.axis_count; ++i) {
        im_font_axis ax;
        if (!read_fvar_axis(font, &hdr, i, &ax)) return false;
        font->var_design_coords[i] = ax.default_value;
        font->var_coords[i] = 0;
    }
    font->var_axis_count = hdr.axis_count;
    return true;
}

uint16_t im_font_axis_count(const im_font *font) {
    if (!font || !font->data) return 0;
    return font->var_axis_count;
}

bool im_font_get_axis(const im_font *font, uint16_t index, im_font_axis *out) {
    if (!out) return false;
    var_zero(out, sizeof(*out));
    if (!font || !font->data || index >= font->var_axis_count) return false;
    fvar_header hdr;
    if (!parse_fvar_header(font, &hdr) || index >= hdr.axis_count) return false;
    return read_fvar_axis(font, &hdr, index, out);
}

bool im_font_has_axis(const im_font *font, uint32_t tag) {
    if (!font || !font->data || font->var_axis_count == 0u) return false;
    fvar_header hdr;
    if (!parse_fvar_header(font, &hdr) || hdr.axis_count != font->var_axis_count) return false;
    for (uint16_t i = 0; i < hdr.axis_count; ++i) {
        im_font_axis ax;
        if (read_fvar_axis(font, &hdr, i, &ax) && ax.tag == tag) return true;
    }
    return false;
}

/* ---- avar segment mapping ---- */

static bool apply_avar(const im_font *font, uint16_t axis_count, int16_t coords[IM_FONT_MAX_AXES]) {
    if (font->avar_len == 0) return true;
    if (font->avar_len < 8u || !var_range_ok(font->size, font->avar_off, font->avar_len)) return false;
    const uint8_t *d = font->data;
    size_t base = font->avar_off;
    size_t end = base + font->avar_len;

    uint16_t maj = 0, min = 0, avar_axes = 0;
    if (!var_rd_u16(d, end, base + 0u, &maj) ||
        !var_rd_u16(d, end, base + 2u, &min) ||
        !var_rd_u16(d, end, base + 6u, &avar_axes)) {
        return false;
    }
    if (maj != 1u || min != 0u || avar_axes != axis_count) return false;

    size_t pos = base + 8u;
    for (uint16_t a = 0; a < axis_count; ++a) {
        uint16_t map_cnt = 0;
        if (!var_rd_u16(d, end, pos, &map_cnt)) return false;
        pos += 2u;
        size_t map_bytes = (size_t)map_cnt * 4u;
        if (!var_range_ok(end, pos, map_bytes)) return false;
        if (map_cnt == 0u) continue;
        if (map_cnt < 3u) return false;

        int16_t prev_from = -16385;
        int16_t prev_to = -16385;
        bool has_neg1 = false, has_zero = false, has_pos1 = false;
        for (uint16_t i = 0; i < map_cnt; ++i) {
            int16_t fc = 0, tc = 0;
            if (!var_rd_i16(d, end, pos + (size_t)i * 4u, &fc) ||
                !var_rd_i16(d, end, pos + (size_t)i * 4u + 2u, &tc)) {
                return false;
            }
            if (fc < -16384 || fc > 16384 || tc < -16384 || tc > 16384) return false;
            if (i > 0 && (fc <= prev_from || tc < prev_to)) return false;
            if (fc == -16384 && tc == -16384) has_neg1 = true;
            if (fc == 0 && tc == 0) has_zero = true;
            if (fc == 16384 && tc == 16384) has_pos1 = true;
            prev_from = fc;
            prev_to = tc;
        }
        if (!has_neg1 || !has_zero || !has_pos1) return false;

        int16_t x = coords[a];
        int16_t mapped = x;
        int16_t f0 = 0, t0 = 0;
        (void)var_rd_i16(d, end, pos, &f0);
        (void)var_rd_i16(d, end, pos + 2u, &t0);
        if (x <= f0) {
            mapped = t0;
        } else {
            bool found = false;
            for (uint16_t i = 1; i < map_cnt; ++i) {
                int16_t f1 = 0, t1 = 0;
                (void)var_rd_i16(d, end, pos + (size_t)i * 4u, &f1);
                (void)var_rd_i16(d, end, pos + (size_t)i * 4u + 2u, &t1);
                if (x <= f1) {
                    if (x == f1) {
                        mapped = t1;
                    } else if (x == f0) {
                        mapped = t0;
                    } else {
                        int64_t interp = (int64_t)t0 + var_div_round((int64_t)(x - f0) * (int64_t)(t1 - t0),
                                                                     (int64_t)(f1 - f0));
                        if (interp < -16384) interp = -16384;
                        if (interp > 16384) interp = 16384;
                        mapped = (int16_t)interp;
                    }
                    found = true;
                    break;
                }
                f0 = f1;
                t0 = t1;
            }
            if (!found) mapped = t0;
        }
        coords[a] = mapped;
        pos += map_bytes;
    }
    return true;
}

static uint64_t mix_face_id(uint64_t base_id, uint16_t axis_count, const int16_t coords[IM_FONT_MAX_AXES], bool active) {
    if (!active) return base_id;
    uint64_t h = 14695981039346656037ULL;
    for (int b = 0; b < 8; ++b) {
        h ^= (base_id >> (b * 8)) & 0xFFu;
        h *= 1099511628211ULL;
    }
    h ^= (uint64_t)(axis_count & 0xFFu);
    h *= 1099511628211ULL;
    h ^= (uint64_t)((axis_count >> 8) & 0xFFu);
    h *= 1099511628211ULL;
    for (uint16_t i = 0; i < axis_count; ++i) {
        uint16_t u = (uint16_t)coords[i];
        h ^= (uint64_t)(u & 0xFFu);
        h *= 1099511628211ULL;
        h ^= (uint64_t)((u >> 8) & 0xFFu);
        h *= 1099511628211ULL;
    }
    if (h == 0u || h == base_id) h ^= 0x9E3779B97F4A7C15ULL;
    if (h == 0u) h = 1u;
    return h;
}

bool im_font_reset_variations(im_font *font) {
    if (!font || !font->data) return false;
    im_font tmp = *font;
    tmp.var_active = false;
    tmp.var_opsz_explicit = false;
    var_zero(tmp.var_coords, sizeof(tmp.var_coords));
    var_zero(tmp.var_design_coords, sizeof(tmp.var_design_coords));
    if (tmp.var_axis_count > 0) {
        fvar_header hdr;
        if (!parse_fvar_header(&tmp, &hdr) || hdr.axis_count != tmp.var_axis_count) return false;
        for (uint16_t i = 0; i < hdr.axis_count; ++i) {
            im_font_axis ax;
            if (!read_fvar_axis(&tmp, &hdr, i, &ax)) return false;
            tmp.var_design_coords[i] = ax.default_value;
        }
    }
    tmp.face_id = tmp.base_face_id;
    *font = tmp;
    return true;
}

bool im_font_set_variations(im_font *font, const im_font_axis_value *axes, size_t count) {
    if (!font || !font->data) return false;
    if (count > 0 && !axes) return false;
    if (font->var_axis_count == 0) {
        /* Static font: succeeds cleanly without mutating state when fvar is absent. */
        return font->fvar_len == 0;
    }

    im_font tmp = *font;
    fvar_header hdr;
    if (!parse_fvar_header(&tmp, &hdr) || hdr.axis_count != tmp.var_axis_count) return false;

    im_font_axis faxes[IM_FONT_MAX_AXES];
    im_fixed design[IM_FONT_MAX_AXES];
    int16_t norm[IM_FONT_MAX_AXES];
    var_zero(faxes, sizeof(faxes));
    var_zero(design, sizeof(design));
    var_zero(norm, sizeof(norm));

    for (uint16_t i = 0; i < hdr.axis_count; ++i) {
        if (!read_fvar_axis(&tmp, &hdr, i, &faxes[i])) return false;
        design[i] = faxes[i].default_value;
    }

    bool opsz_explicit = false;
    for (size_t j = 0; j < count; ++j) {
        uint32_t tag = axes[j].tag;
        im_fixed val = axes[j].value;
        for (uint16_t i = 0; i < hdr.axis_count; ++i) {
            if (faxes[i].tag == tag) {
                if (val < faxes[i].min_value) val = faxes[i].min_value;
                if (val > faxes[i].max_value) val = faxes[i].max_value;
                design[i] = val;
                if (tag == IM_FONT_AXIS_OPSZ) opsz_explicit = true;
            }
        }
    }

    for (uint16_t i = 0; i < hdr.axis_count; ++i) {
        int64_t v = (int64_t)design[i];
        int64_t mn = (int64_t)faxes[i].min_value;
        int64_t df = (int64_t)faxes[i].default_value;
        int64_t mx = (int64_t)faxes[i].max_value;
        int64_t n = 0;
        if (v < df && df > mn) {
            n = -var_div_round((df - v) * 16384, df - mn);
            if (n < -16384) n = -16384;
            if (n > 0) n = 0;
        } else if (v > df && mx > df) {
            n = var_div_round((v - df) * 16384, mx - df);
            if (n < 0) n = 0;
            if (n > 16384) n = 16384;
        }
        norm[i] = (int16_t)n;
    }

    if (!apply_avar(&tmp, hdr.axis_count, norm)) return false;

    bool active = false;
    for (uint16_t i = 0; i < hdr.axis_count; ++i) {
        tmp.var_design_coords[i] = design[i];
        tmp.var_coords[i] = norm[i];
        if (norm[i] != 0) active = true;
    }
    tmp.var_active = active;
    tmp.var_opsz_explicit = opsz_explicit;
    tmp.face_id = mix_face_id(tmp.base_face_id, hdr.axis_count, tmp.var_coords, active);
    *font = tmp;
    return true;
}

bool im_font_set_optical_size(im_font *font, im_fixed text_size_dip) {
    if (!font || !font->data || text_size_dip <= 0 || font->var_axis_count == 0) return false;
    fvar_header hdr;
    if (!parse_fvar_header(font, &hdr) || hdr.axis_count != font->var_axis_count) return false;

    im_font_axis_value vals[IM_FONT_MAX_AXES];
    bool has_opsz = false;
    im_fixed pts = (im_fixed)var_div_round((int64_t)text_size_dip * 3, 4);
    for (uint16_t i = 0; i < hdr.axis_count; ++i) {
        im_font_axis ax;
        if (!read_fvar_axis(font, &hdr, i, &ax)) return false;
        vals[i].tag = ax.tag;
        if (ax.tag == IM_FONT_AXIS_OPSZ) {
            vals[i].value = pts;
            has_opsz = true;
        } else {
            vals[i].value = font->var_design_coords[i];
        }
    }
    if (!has_opsz) return false;
    return im_font_set_variations(font, vals, hdr.axis_count);
}

/* ---- HVAR (ItemVariationStore + DeltaSetIndexMap) ---- */

static bool delta_set_index_map_lookup(const uint8_t *d, size_t end, size_t map_off,
                                       uint16_t glyph_id, uint16_t *out_outer, uint16_t *out_inner) {
    uint8_t fmt = 0, entry_fmt = 0;
    if (!var_rd_u8(d, end, map_off + 0u, &fmt) ||
        !var_rd_u8(d, end, map_off + 1u, &entry_fmt)) {
        return false;
    }
    if ((fmt != 0u && fmt != 1u) || (entry_fmt & 0xC0u) != 0u) return false;
    uint32_t inner_bits = (uint32_t)(entry_fmt & 0x0Fu) + 1u;
    uint32_t entry_size = (uint32_t)((entry_fmt >> 4) & 0x03u) + 1u;
    uint32_t map_count = 0;
    size_t data_off = 0;
    if (fmt == 0u) {
        uint16_t c16 = 0;
        if (!var_rd_u16(d, end, map_off + 2u, &c16)) return false;
        map_count = c16;
        data_off = map_off + 4u;
    } else {
        if (!var_rd_u32(d, end, map_off + 2u, &map_count)) return false;
        data_off = map_off + 6u;
    }
    if (map_count == 0u) return false;
    if ((uint64_t)map_count * (uint64_t)entry_size > (uint64_t)(end - data_off)) return false;

    uint32_t idx = ((uint32_t)glyph_id < map_count) ? (uint32_t)glyph_id : (map_count - 1u);
    size_t pos = data_off + (size_t)idx * (size_t)entry_size;
    if (!var_range_ok(end, pos, entry_size)) return false;

    uint32_t v = 0;
    for (uint32_t b = 0; b < entry_size; ++b) {
        v = (v << 8) | (uint32_t)d[pos + b];
    }
    uint32_t inner_mask = (inner_bits == 16u) ? 0xFFFFu : ((1u << inner_bits) - 1u);
    uint32_t inner = v & inner_mask;
    uint32_t outer = v >> inner_bits;
    if (outer > 0xFFFFu || inner > 0xFFFFu) return false;
    *out_outer = (uint16_t)outer;
    *out_inner = (uint16_t)inner;
    return true;
}

static bool ivs_region_scalar(const im_font *font, const uint8_t *d, size_t end,
                              size_t reg_list_off, uint16_t reg_axis_count, uint16_t reg_count,
                              uint16_t reg_idx, int32_t *out_scalar) {
    if (reg_idx >= reg_count) return false;
    size_t rec_sz = (size_t)reg_axis_count * 6u;
    size_t pos = reg_list_off + 4u + (size_t)reg_idx * rec_sz;
    if (!var_range_ok(end, pos, rec_sz)) return false;

    int32_t scalar = 16384;
    for (uint16_t a = 0; a < reg_axis_count; ++a) {
        int16_t start = 0, peak = 0, stop = 0;
        if (!var_rd_i16(d, end, pos + (size_t)a * 6u + 0u, &start) ||
            !var_rd_i16(d, end, pos + (size_t)a * 6u + 2u, &peak) ||
            !var_rd_i16(d, end, pos + (size_t)a * 6u + 4u, &stop)) {
            return false;
        }
        int16_t coord = (a < font->var_axis_count) ? font->var_coords[a] : 0;
        if (start > peak || peak > stop || (start < 0 && stop > 0 && peak != 0)) {
            scalar = 0;
            break;
        }
        if (peak == 0 || coord == peak) continue;
        if (coord <= start || coord >= stop) {
            scalar = 0;
            break;
        }
        int64_t ax_s = 0;
        if (coord < peak) {
            ax_s = var_div_round((int64_t)(coord - start) * 16384, (int64_t)(peak - start));
        } else {
            ax_s = var_div_round((int64_t)(stop - coord) * 16384, (int64_t)(stop - peak));
        }
        scalar = (int32_t)var_div_round((int64_t)scalar * ax_s, 16384);
        if (scalar == 0) break;
    }
    *out_scalar = scalar;
    return true;
}

static bool ivs_eval_delta(const im_font *font, const uint8_t *d, size_t end,
                           size_t store_off, uint16_t outer, uint16_t inner, int32_t *out_delta) {
    uint16_t fmt = 0, ivd_count = 0;
    uint32_t reg_list_rel = 0;
    if (!var_rd_u16(d, end, store_off + 0u, &fmt) || fmt != 1u ||
        !var_rd_u32(d, end, store_off + 2u, &reg_list_rel) ||
        !var_rd_u16(d, end, store_off + 6u, &ivd_count)) {
        return false;
    }
    if (outer >= ivd_count) return false;
    if (!var_range_ok(end, store_off, reg_list_rel)) return false;
    size_t reg_list_off = store_off + (size_t)reg_list_rel;
    uint16_t reg_axis_count = 0, reg_count = 0;
    if (!var_rd_u16(d, end, reg_list_off + 0u, &reg_axis_count) ||
        !var_rd_u16(d, end, reg_list_off + 2u, &reg_count)) {
        return false;
    }
    if (reg_axis_count != font->var_axis_count || reg_axis_count == 0u || reg_axis_count > IM_FONT_MAX_AXES) {
        return false;
    }
    if ((uint64_t)reg_count * (uint64_t)reg_axis_count * 6u > (uint64_t)(end - (reg_list_off + 4u))) {
        return false;
    }

    uint32_t ivd_rel = 0;
    if (!var_rd_u32(d, end, store_off + 8u + (size_t)outer * 4u, &ivd_rel)) return false;
    if (ivd_rel == 0u) {
        *out_delta = 0;
        return true;
    }
    if (!var_range_ok(end, store_off, ivd_rel)) return false;
    size_t ivd_off = store_off + (size_t)ivd_rel;

    uint16_t item_count = 0, word_delta_count = 0, reg_idx_count = 0;
    if (!var_rd_u16(d, end, ivd_off + 0u, &item_count) ||
        !var_rd_u16(d, end, ivd_off + 2u, &word_delta_count) ||
        !var_rd_u16(d, end, ivd_off + 4u, &reg_idx_count)) {
        return false;
    }
    bool long_words = (word_delta_count & 0x8000u) != 0u;
    uint16_t short_count = (uint16_t)(word_delta_count & 0x7FFFu);
    if (short_count > reg_idx_count || inner >= item_count) return false;

    size_t reg_idxs_off = ivd_off + 6u;
    size_t reg_idxs_bytes = (size_t)reg_idx_count * 2u;
    if (!var_range_ok(end, reg_idxs_off, reg_idxs_bytes)) return false;

    size_t row_bytes = long_words
        ? ((size_t)short_count * 4u + (size_t)(reg_idx_count - short_count) * 2u)
        : ((size_t)short_count * 2u + (size_t)(reg_idx_count - short_count));
    size_t delta_sets_off = reg_idxs_off + reg_idxs_bytes;
    if ((uint64_t)item_count * (uint64_t)row_bytes > (uint64_t)(end - delta_sets_off)) return false;

    size_t row_pos = delta_sets_off + (size_t)inner * row_bytes;
    int64_t acc = 0;
    for (uint16_t k = 0; k < reg_idx_count; ++k) {
        uint16_t ridx = 0;
        if (!var_rd_u16(d, end, reg_idxs_off + (size_t)k * 2u, &ridx)) return false;
        int32_t delta = 0;
        if (long_words) {
            if (k < short_count) {
                if (!var_rd_i32(d, end, row_pos, &delta)) return false;
                row_pos += 4u;
            } else {
                int16_t v16 = 0;
                if (!var_rd_i16(d, end, row_pos, &v16)) return false;
                delta = v16;
                row_pos += 2u;
            }
        } else {
            if (k < short_count) {
                int16_t v16 = 0;
                if (!var_rd_i16(d, end, row_pos, &v16)) return false;
                delta = v16;
                row_pos += 2u;
            } else {
                uint8_t v8 = 0;
                if (!var_rd_u8(d, end, row_pos, &v8)) return false;
                delta = (int8_t)v8;
                row_pos += 1u;
            }
        }
        int32_t scalar = 0;
        if (!ivs_region_scalar(font, d, end, reg_list_off, reg_axis_count, reg_count, ridx, &scalar)) {
            return false;
        }
        acc += (int64_t)delta * (int64_t)scalar;
    }
    *out_delta = var_round_q14_to_i32(acc);
    return true;
}

bool im_font_hvar_metrics_delta(const im_font *font, uint16_t glyph_id, int32_t *out_adv_delta, int32_t *out_lsb_delta) {
    if (out_adv_delta) *out_adv_delta = 0;
    if (out_lsb_delta) *out_lsb_delta = 0;
    if (!font || !font->data || !out_adv_delta || glyph_id >= font->metrics.num_glyphs) return false;
    if (font->hvar_len < 20u || !var_range_ok(font->size, font->hvar_off, font->hvar_len)) return false;

    const uint8_t *d = font->data;
    size_t base = font->hvar_off;
    size_t end = base + font->hvar_len;
    uint16_t maj = 0, min = 0;
    uint32_t ivs_rel = 0, adv_map_rel = 0, lsb_map_rel = 0;
    if (!var_rd_u16(d, end, base + 0u, &maj) ||
        !var_rd_u16(d, end, base + 2u, &min) ||
        !var_rd_u32(d, end, base + 4u, &ivs_rel) ||
        !var_rd_u32(d, end, base + 8u, &adv_map_rel) ||
        !var_rd_u32(d, end, base + 12u, &lsb_map_rel)) {
        return false;
    }
    if (maj != 1u || min != 0u || ivs_rel < 20u || !var_range_ok(font->hvar_len, ivs_rel, 8u)) return false;

    uint16_t outer = 0, inner = glyph_id;
    if (adv_map_rel != 0u) {
        if (!var_range_ok(font->hvar_len, adv_map_rel, 4u)) return false;
        if (!delta_set_index_map_lookup(d, end, base + (size_t)adv_map_rel, glyph_id, &outer, &inner)) {
            return false;
        }
    }
    int32_t adv_d = 0;
    if (!ivs_eval_delta(font, d, end, base + (size_t)ivs_rel, outer, inner, &adv_d)) return false;

    int32_t lsb_d = 0;
    if (out_lsb_delta && lsb_map_rel != 0u) {
        if (!var_range_ok(font->hvar_len, lsb_map_rel, 4u)) return false;
        uint16_t l_outer = 0, l_inner = 0;
        if (!delta_set_index_map_lookup(d, end, base + (size_t)lsb_map_rel, glyph_id, &l_outer, &l_inner)) {
            return false;
        }
        if (!ivs_eval_delta(font, d, end, base + (size_t)ivs_rel, l_outer, l_inner, &lsb_d)) return false;
    }

    *out_adv_delta = adv_d;
    if (out_lsb_delta) *out_lsb_delta = lsb_d;
    return true;
}

/* ---- gvar (tuple deltas + contour IUP + composites + phantom points) ---- */

static bool gvar_read_packed_points(const uint8_t *d, size_t end, size_t *pos,
                                    uint32_t total_pts,
                                    uint16_t *out_pts, uint32_t max_out,
                                    uint32_t *out_count, bool *out_all) {
    uint8_t b0 = 0;
    if (!var_rd_u8(d, end, *pos, &b0)) return false;
    *pos += 1u;
    if (b0 == 0u) {
        *out_all = true;
        *out_count = total_pts;
        return true;
    }
    uint32_t count = 0;
    if ((b0 & 0x80u) == 0u) {
        count = b0;
    } else {
        uint8_t b1 = 0;
        if (!var_rd_u8(d, end, *pos, &b1)) return false;
        *pos += 1u;
        count = (((uint32_t)(b0 & 0x7Fu)) << 8) | (uint32_t)b1;
    }
    if (count > max_out) return false;
    *out_all = false;

    uint32_t written = 0;
    uint32_t cur_pt = 0;
    while (written < count) {
        uint8_t ctrl = 0;
        if (!var_rd_u8(d, end, *pos, &ctrl)) return false;
        *pos += 1u;
        uint32_t run_len = (uint32_t)(ctrl & 0x7Fu) + 1u;
        bool is_16 = (ctrl & 0x80u) != 0u;
        if (run_len > count - written) return false;
        for (uint32_t i = 0; i < run_len; ++i) {
            uint32_t delta = 0;
            if (is_16) {
                uint16_t v16 = 0;
                if (!var_rd_u16(d, end, *pos, &v16)) return false;
                *pos += 2u;
                delta = v16;
            } else {
                uint8_t v8 = 0;
                if (!var_rd_u8(d, end, *pos, &v8)) return false;
                *pos += 1u;
                delta = v8;
            }
            cur_pt += delta;
            if (cur_pt > 0xFFFFu) return false;
            out_pts[written++] = (uint16_t)cur_pt;
        }
    }
    *out_count = count;
    return true;
}

static bool gvar_read_packed_deltas(const uint8_t *d, size_t end, size_t *pos,
                                    uint32_t count, int16_t *out_deltas) {
    uint32_t written = 0;
    while (written < count) {
        uint8_t ctrl = 0;
        if (!var_rd_u8(d, end, *pos, &ctrl)) return false;
        *pos += 1u;
        uint32_t run_len = (uint32_t)(ctrl & 0x3Fu) + 1u;
        if (run_len > count - written) return false;
        if (ctrl & 0x80u) {
            for (uint32_t i = 0; i < run_len; ++i) out_deltas[written++] = 0;
        } else if (ctrl & 0x40u) {
            for (uint32_t i = 0; i < run_len; ++i) {
                int16_t v16 = 0;
                if (!var_rd_i16(d, end, *pos, &v16)) return false;
                *pos += 2u;
                out_deltas[written++] = v16;
            }
        } else {
            for (uint32_t i = 0; i < run_len; ++i) {
                uint8_t v8 = 0;
                if (!var_rd_u8(d, end, *pos, &v8)) return false;
                *pos += 1u;
                out_deltas[written++] = (int8_t)v8;
            }
        }
    }
    return true;
}

/* Exact OpenType IUP (Interpolate Untouched Points) on a single contour for one coordinate axis. */
static void gvar_iup_contour_axis(uint32_t c_start, uint32_t c_end,
                                  const int64_t *orig_q14, const uint8_t *touched,
                                  int64_t *delta_q14) {
    uint32_t first_touched = UINT32_MAX;
    uint32_t touched_count = 0;

    for (uint32_t i = c_start; i <= c_end; ++i) {
        if (touched[i]) {
            if (first_touched == UINT32_MAX) first_touched = i;
            ++touched_count;
        }
    }
    if (touched_count == 0u) return;
    if (touched_count == 1u) {
        int64_t shift = delta_q14[first_touched];
        for (uint32_t i = c_start; i <= c_end; ++i) {
            if (!touched[i]) delta_q14[i] = shift;
        }
        return;
    }

    uint32_t p1 = first_touched;
    for (;;) {
        /* Find next touched point p2 after p1 (wrapping around contour). */
        uint32_t p2 = first_touched;
        bool wrapped = true;
        for (uint32_t i = p1 + 1u; i <= c_end; ++i) {
            if (touched[i]) {
                p2 = i;
                wrapped = false;
                break;
            }
        }

        int64_t o1 = orig_q14[p1];
        int64_t d1 = delta_q14[p1];
        int64_t o2 = orig_q14[p2];
        int64_t d2 = delta_q14[p2];

        uint32_t cur = (p1 == c_end) ? c_start : (p1 + 1u);
        while (cur != p2) {
            if (!touched[cur]) {
                if (o1 == o2) {
                    /* OpenType gvar IUP rule: equal reference coordinates with different deltas yield 0. */
                    delta_q14[cur] = (d1 == d2) ? d1 : 0;
                } else {
                    int64_t lo_o = (o1 < o2) ? o1 : o2;
                    int64_t lo_d = (o1 < o2) ? d1 : d2;
                    int64_t hi_o = (o1 < o2) ? o2 : o1;
                    int64_t hi_d = (o1 < o2) ? d2 : d1;
                    int64_t op = orig_q14[cur];
                    if (op <= lo_o) {
                        delta_q14[cur] = lo_d;
                    } else if (op >= hi_o) {
                        delta_q14[cur] = hi_d;
                    } else {
                        /* Original glyf points are integer font units * 16384; divide by 16384 to stay in 64-bit. */
                        int64_t num_o = (op - lo_o) / 16384;
                        int64_t den_o = (hi_o - lo_o) / 16384;
                        if (den_o <= 0) {
                            delta_q14[cur] = lo_d;
                        } else {
                            int64_t diff_d = hi_d - lo_d;
                            int64_t max_d = INT64_MAX / (den_o + 1);
                            if (diff_d > max_d) diff_d = max_d;
                            if (diff_d < -max_d) diff_d = -max_d;
                            delta_q14[cur] = lo_d + var_div_round(num_o * diff_d, den_o);
                        }
                    }
                }
            }
            cur = (cur == c_end) ? c_start : (cur + 1u);
        }

        if (wrapped || p2 == first_touched) break;
        p1 = p2;
    }
}

typedef struct gvar_glyph_data {
    const uint8_t *d;
    size_t table_base;
    size_t table_end;
    uint16_t axis_count;
    uint16_t shared_tuple_count;
    uint32_t shared_tuples_off;
    size_t gdata_off;
    size_t gdata_len;
} gvar_glyph_data;

static bool gvar_locate_glyph(const im_font *font, uint16_t glyph_id, gvar_glyph_data *out) {
    if (!font || !font->data || glyph_id >= font->metrics.num_glyphs) return false;
    if (font->gvar_len < 20u || !var_range_ok(font->size, font->gvar_off, font->gvar_len)) return false;

    const uint8_t *d = font->data;
    size_t base = font->gvar_off;
    size_t end = base + font->gvar_len;

    uint16_t maj = 0, min = 0, axis_cnt = 0, shared_cnt = 0, glyph_cnt = 0, flags = 0;
    uint32_t shared_off = 0, data_arr_off = 0;
    if (!var_rd_u16(d, end, base + 0u, &maj) ||
        !var_rd_u16(d, end, base + 2u, &min) ||
        !var_rd_u16(d, end, base + 4u, &axis_cnt) ||
        !var_rd_u16(d, end, base + 6u, &shared_cnt) ||
        !var_rd_u32(d, end, base + 8u, &shared_off) ||
        !var_rd_u16(d, end, base + 12u, &glyph_cnt) ||
        !var_rd_u16(d, end, base + 14u, &flags) ||
        !var_rd_u32(d, end, base + 16u, &data_arr_off)) {
        return false;
    }
    if (maj != 1u || min != 0u) return false;
    if (axis_cnt != font->var_axis_count || axis_cnt == 0u || axis_cnt > IM_FONT_MAX_AXES) return false;
    if (glyph_cnt != font->metrics.num_glyphs) return false;
    if (shared_cnt > 0u) {
        size_t shared_bytes = (size_t)shared_cnt * (size_t)axis_cnt * 2u;
        if (!var_range_ok(font->gvar_len, shared_off, shared_bytes)) return false;
    }

    bool long_offs = (flags & 0x0001u) != 0u;
    size_t offs_bytes = ((size_t)glyph_cnt + 1u) * (long_offs ? 4u : 2u);
    if (!var_range_ok(font->gvar_len, 20u, offs_bytes)) return false;

    uint32_t o0 = 0, o1 = 0;
    if (long_offs) {
        if (!var_rd_u32(d, end, base + 20u + (size_t)glyph_id * 4u, &o0) ||
            !var_rd_u32(d, end, base + 20u + (size_t)(glyph_id + 1u) * 4u, &o1)) {
            return false;
        }
    } else {
        uint16_t a = 0, b = 0;
        if (!var_rd_u16(d, end, base + 20u + (size_t)glyph_id * 2u, &a) ||
            !var_rd_u16(d, end, base + 20u + (size_t)(glyph_id + 1u) * 2u, &b)) {
            return false;
        }
        o0 = (uint32_t)a * 2u;
        o1 = (uint32_t)b * 2u;
    }
    if (o1 < o0 || !var_range_ok(font->gvar_len, data_arr_off, o1)) return false;

    out->d = d;
    out->table_base = base;
    out->table_end = end;
    out->axis_count = axis_cnt;
    out->shared_tuple_count = shared_cnt;
    out->shared_tuples_off = shared_off;
    out->gdata_off = base + (size_t)data_arr_off + (size_t)o0;
    out->gdata_len = (size_t)(o1 - o0);
    return true;
}

static bool gvar_eval_tuples(const im_font *font, const gvar_glyph_data *gd,
                             uint32_t npts, bool do_iup,
                             const int64_t *orig_x, const int64_t *orig_y,
                             const uint16_t *end_pts, uint16_t ncontours,
                             int64_t *acc_x, int64_t *acc_y,
                             uint32_t *tuple_budget, uint32_t *work_budget) {
    uint32_t total_pts = npts + 4u;
    if (total_pts > IM_FONT_MAX_POINTS + 4u) return false;
    for (uint32_t i = 0; i < total_pts; ++i) {
        acc_x[i] = 0;
        acc_y[i] = 0;
    }
    if (gd->gdata_len == 0u) return true;
    if (gd->gdata_len < 4u) return false;

    const uint8_t *d = gd->d;
    size_t gbase = gd->gdata_off;
    size_t gend = gbase + gd->gdata_len;

    uint16_t tv_count_raw = 0, data_off_rel = 0;
    if (!var_rd_u16(d, gend, gbase + 0u, &tv_count_raw) ||
        !var_rd_u16(d, gend, gbase + 2u, &data_off_rel)) {
        return false;
    }
    bool has_shared_pts = (tv_count_raw & 0x8000u) != 0u;
    uint16_t tuple_count = (uint16_t)(tv_count_raw & 0x0FFFu);
    if (tuple_count > IM_FONT_MAX_VAR_TUPLES) return false;
    if (tuple_budget) {
        if (*tuple_budget < (uint32_t)tuple_count) return false;
        *tuple_budget -= (uint32_t)tuple_count;
    }
    if (data_off_rel > gd->gdata_len) return false;

    size_t ser_pos = gbase + (size_t)data_off_rel;

    uint16_t shared_pts[IM_FONT_MAX_POINTS + 4u];
    uint32_t shared_pt_count = 0;
    bool shared_all = true;
    if (has_shared_pts) {
        if (!gvar_read_packed_points(d, gend, &ser_pos, total_pts,
                                     shared_pts, IM_FONT_MAX_POINTS + 4u,
                                     &shared_pt_count, &shared_all)) {
            return false;
        }
    }

    size_t hdr_pos = gbase + 4u;
    size_t hdr_limit = gbase + (size_t)data_off_rel;

    uint16_t priv_pts[IM_FONT_MAX_POINTS + 4u];
    int16_t raw_dx[IM_FONT_MAX_POINTS + 4u];
    int16_t raw_dy[IM_FONT_MAX_POINTS + 4u];
    int64_t tup_dx[IM_FONT_MAX_POINTS + 4u];
    int64_t tup_dy[IM_FONT_MAX_POINTS + 4u];
    uint8_t touched[IM_FONT_MAX_POINTS + 4u];

    for (uint16_t t = 0; t < tuple_count; ++t) {
        uint16_t var_data_sz = 0, tup_idx = 0;
        if (hdr_pos + 4u > hdr_limit ||
            !var_rd_u16(d, hdr_limit, hdr_pos + 0u, &var_data_sz) ||
            !var_rd_u16(d, hdr_limit, hdr_pos + 2u, &tup_idx)) {
            return false;
        }
        hdr_pos += 4u;

        bool embedded_peak = (tup_idx & 0x8000u) != 0u;
        bool intermediate = (tup_idx & 0x4000u) != 0u;
        bool private_pts = (tup_idx & 0x2000u) != 0u;
        uint16_t shared_i = (uint16_t)(tup_idx & 0x0FFFu);

        int16_t peak[IM_FONT_MAX_AXES];
        int16_t start_t[IM_FONT_MAX_AXES];
        int16_t end_t[IM_FONT_MAX_AXES];

        if (embedded_peak) {
            if (hdr_pos + (size_t)gd->axis_count * 2u > hdr_limit) return false;
            for (uint16_t a = 0; a < gd->axis_count; ++a) {
                if (!var_rd_i16(d, hdr_limit, hdr_pos, &peak[a])) return false;
                hdr_pos += 2u;
            }
        } else {
            if (shared_i >= gd->shared_tuple_count) return false;
            size_t sp = gd->table_base + (size_t)gd->shared_tuples_off +
                        (size_t)shared_i * (size_t)gd->axis_count * 2u;
            for (uint16_t a = 0; a < gd->axis_count; ++a) {
                if (!var_rd_i16(d, gd->table_end, sp + (size_t)a * 2u, &peak[a])) return false;
            }
        }

        if (intermediate) {
            if (hdr_pos + (size_t)gd->axis_count * 4u > hdr_limit) return false;
            for (uint16_t a = 0; a < gd->axis_count; ++a) {
                if (!var_rd_i16(d, hdr_limit, hdr_pos, &start_t[a])) return false;
                hdr_pos += 2u;
            }
            for (uint16_t a = 0; a < gd->axis_count; ++a) {
                if (!var_rd_i16(d, hdr_limit, hdr_pos, &end_t[a])) return false;
                hdr_pos += 2u;
            }
        }

        if (!var_range_ok(gend, ser_pos, var_data_sz)) return false;
        size_t tup_ser_pos = ser_pos;
        size_t tup_ser_end = ser_pos + (size_t)var_data_sz;
        ser_pos = tup_ser_end;

        /* Compute tuple scalar in Q14 [0, 16384]. */
        int32_t scalar = 16384;
        for (uint16_t a = 0; a < gd->axis_count; ++a) {
            int16_t pk = peak[a];
            int16_t c = font->var_coords[a];
            if (pk == 0) continue;
            if (c == 0) {
                scalar = 0;
                break;
            }
            int64_t ax_s = 0;
            if (intermediate) {
                int16_t st = start_t[a];
                int16_t en = end_t[a];
                if (st > pk || pk > en || (st < 0 && en > 0 && pk != 0)) {
                    scalar = 0;
                    break;
                }
                if (c == pk) {
                    ax_s = 16384;
                } else if (c <= st || c >= en) {
                    scalar = 0;
                    break;
                } else if (c < pk) {
                    ax_s = var_div_round((int64_t)(c - st) * 16384, (int64_t)(pk - st));
                } else {
                    ax_s = var_div_round((int64_t)(en - c) * 16384, (int64_t)(en - pk));
                }
            } else {
                if ((pk > 0 && (c < 0 || c > pk)) || (pk < 0 && (c > 0 || c < pk))) {
                    scalar = 0;
                    break;
                }
                if (c == pk) {
                    ax_s = 16384;
                } else {
                    ax_s = var_div_round((int64_t)c * 16384, (int64_t)pk);
                }
            }
            scalar = (int32_t)var_div_round((int64_t)scalar * ax_s, 16384);
            if (scalar == 0) break;
        }

        if (scalar == 0) {
            if (work_budget) {
                if (*work_budget < 1u) return false;
                *work_budget -= 1u;
            }
            continue;
        }

        const uint16_t *pt_list = shared_pts;
        uint32_t pt_count = shared_pt_count;
        bool all_pts = shared_all;
        if (private_pts) {
            if (!gvar_read_packed_points(d, tup_ser_end, &tup_ser_pos, total_pts,
                                         priv_pts, IM_FONT_MAX_POINTS + 4u,
                                         &pt_count, &all_pts)) {
                return false;
            }
            pt_list = priv_pts;
        } else if (!has_shared_pts) {
            all_pts = true;
            pt_count = total_pts;
        }

        uint32_t delta_cnt = all_pts ? total_pts : pt_count;
        /* Enforce aggregate per-glyph variation complexity budget covering both point list and glyph points. */
        if (work_budget) {
            uint32_t cost = (delta_cnt > total_pts) ? delta_cnt : total_pts;
            if (cost == 0u) cost = 1u;
            if (*work_budget < cost) return false;
            *work_budget -= cost;
        }

        if (!gvar_read_packed_deltas(d, tup_ser_end, &tup_ser_pos, delta_cnt, raw_dx) ||
            !gvar_read_packed_deltas(d, tup_ser_end, &tup_ser_pos, delta_cnt, raw_dy)) {
            return false;
        }

        if (all_pts) {
            for (uint32_t i = 0; i < total_pts; ++i) {
                acc_x[i] += (int64_t)raw_dx[i] * (int64_t)scalar;
                acc_y[i] += (int64_t)raw_dy[i] * (int64_t)scalar;
            }
        } else {
            for (uint32_t i = 0; i < total_pts; ++i) {
                tup_dx[i] = 0;
                tup_dy[i] = 0;
                touched[i] = 0;
            }
            for (uint32_t i = 0; i < pt_count; ++i) {
                uint32_t p = pt_list[i];
                if (p >= total_pts) return false;
                /* OpenType packed point numbers allow repeated indices (zero increment): accumulate deltas. */
                tup_dx[p] += (int64_t)raw_dx[i] * (int64_t)scalar;
                tup_dy[p] += (int64_t)raw_dy[i] * (int64_t)scalar;
                touched[p] = 1u;
            }
            if (do_iup && npts > 0u && ncontours > 0u && orig_x && orig_y && end_pts) {
                uint32_t c_start = 0;
                for (uint16_t c = 0; c < ncontours; ++c) {
                    uint32_t c_end = end_pts[c];
                    if (c_end >= npts || c_end < c_start) return false;
                    gvar_iup_contour_axis(c_start, c_end, orig_x, touched, tup_dx);
                    gvar_iup_contour_axis(c_start, c_end, orig_y, touched, tup_dy);
                    c_start = c_end + 1u;
                }
            }
            for (uint32_t i = 0; i < total_pts; ++i) {
                acc_x[i] += tup_dx[i];
                acc_y[i] += tup_dy[i];
            }
        }
    }
    return true;
}

bool im_font_gvar_apply_simple(const im_font *font, uint16_t glyph_id,
                               int64_t *pts_x, int64_t *pts_y, uint32_t npts,
                               const uint16_t *end_pts, uint16_t ncontours,
                               int64_t phantom_x[4], int64_t phantom_y[4],
                               uint32_t *tuple_budget, uint32_t *work_budget) {
    if (!font || !font->var_active || font->gvar_len == 0u) return true;
    if (npts > IM_FONT_MAX_POINTS) return false;
    if (npts > 0u && (!pts_x || !pts_y)) return false;

    gvar_glyph_data gd;
    if (!gvar_locate_glyph(font, glyph_id, &gd)) return false;

    int64_t acc_x[IM_FONT_MAX_POINTS + 4u];
    int64_t acc_y[IM_FONT_MAX_POINTS + 4u];
    if (!gvar_eval_tuples(font, &gd, npts, true, pts_x, pts_y, end_pts, ncontours,
                          acc_x, acc_y, tuple_budget, work_budget)) {
        return false;
    }

    for (uint32_t i = 0; i < npts; ++i) {
        pts_x[i] += (int64_t)var_round_q14_to_i32(acc_x[i]) * 16384;
        pts_y[i] += (int64_t)var_round_q14_to_i32(acc_y[i]) * 16384;
    }
    if (phantom_x && phantom_y) {
        for (uint32_t k = 0; k < 4u; ++k) {
            phantom_x[k] += (int64_t)var_round_q14_to_i32(acc_x[npts + k]) * 16384;
            phantom_y[k] += (int64_t)var_round_q14_to_i32(acc_y[npts + k]) * 16384;
        }
    }
    return true;
}

bool im_font_gvar_composite_deltas(const im_font *font, uint16_t glyph_id,
                                   uint32_t comp_count,
                                   int64_t *out_dx, int64_t *out_dy,
                                   int64_t phantom_dx[4], int64_t phantom_dy[4],
                                   uint32_t *tuple_budget, uint32_t *work_budget) {
    if (out_dx && out_dy) {
        for (uint32_t i = 0; i < comp_count; ++i) {
            out_dx[i] = 0;
            out_dy[i] = 0;
        }
    }
    if (phantom_dx && phantom_dy) {
        for (uint32_t k = 0; k < 4u; ++k) {
            phantom_dx[k] = 0;
            phantom_dy[k] = 0;
        }
    }
    if (!font || !font->var_active || font->gvar_len == 0u) return true;
    if (comp_count > IM_FONT_MAX_COMPONENTS) return false;

    gvar_glyph_data gd;
    if (!gvar_locate_glyph(font, glyph_id, &gd)) return false;

    int64_t acc_x[IM_FONT_MAX_POINTS + 4u];
    int64_t acc_y[IM_FONT_MAX_POINTS + 4u];
    if (!gvar_eval_tuples(font, &gd, comp_count, false, NULL, NULL, NULL, 0u,
                          acc_x, acc_y, tuple_budget, work_budget)) {
        return false;
    }

    if (out_dx && out_dy) {
        for (uint32_t i = 0; i < comp_count; ++i) {
            out_dx[i] = (int64_t)var_round_q14_to_i32(acc_x[i]) * 16384;
            out_dy[i] = (int64_t)var_round_q14_to_i32(acc_y[i]) * 16384;
        }
    }
    if (phantom_dx && phantom_dy) {
        for (uint32_t k = 0; k < 4u; ++k) {
            phantom_dx[k] = (int64_t)var_round_q14_to_i32(acc_x[comp_count + k]) * 16384;
            phantom_dy[k] = (int64_t)var_round_q14_to_i32(acc_y[comp_count + k]) * 16384;
        }
    }
    return true;
}

bool im_font_gvar_phantom_deltas(const im_font *font, uint16_t glyph_id,
                                 uint32_t point_count,
                                 int32_t *out_adv_delta, int32_t *out_lsb_delta) {
    if (out_adv_delta) *out_adv_delta = 0;
    if (out_lsb_delta) *out_lsb_delta = 0;
    if (!font || !font->var_active || font->gvar_len == 0u) return true;
    if (point_count > IM_FONT_MAX_POINTS) return false;

    gvar_glyph_data gd;
    if (!gvar_locate_glyph(font, glyph_id, &gd)) return false;

    int64_t acc_x[IM_FONT_MAX_POINTS + 4u];
    int64_t acc_y[IM_FONT_MAX_POINTS + 4u];
    uint32_t tuple_budget = IM_FONT_MAX_VAR_TUPLES;
    uint32_t work_budget = IM_FONT_MAX_VAR_WORK;
    if (!gvar_eval_tuples(font, &gd, point_count, false, NULL, NULL, NULL, 0u,
                          acc_x, acc_y, &tuple_budget, &work_budget)) {
        return false;
    }
    /* Phantom point 0 = left sidebearing, phantom point 1 = right sidebearing. */
    int64_t p0_dx = acc_x[point_count + 0u];
    int64_t p1_dx = acc_x[point_count + 1u];
    if (out_adv_delta) *out_adv_delta = var_round_q14_to_i32(p1_dx - p0_dx);
    if (out_lsb_delta) *out_lsb_delta = var_round_q14_to_i32(p0_dx);
    return true;
}
