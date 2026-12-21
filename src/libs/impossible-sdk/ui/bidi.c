/* Impossible UI: portable UAX #9 bidirectional text resolution, per-line reordering, and bracket mirroring. Portable. */
#include "bidi.h"
#include "text.h"
#include "unicode.h"

static void bidi_memzero(void *dst, size_t n) {
    uint8_t *p = (uint8_t *)dst;
    for (size_t i = 0u; i < n; i++) p[i] = 0u;
}

bool im_bidi_is_valid_base_dir(im_bidi_base_dir dir) {
    return dir == IM_BIDI_BASE_LTR || dir == IM_BIDI_BASE_RTL || dir == IM_BIDI_BASE_AUTO;
}

bool im_bidi_is_format_control(uint32_t cp) {
    if (cp == 0x200Eu || cp == 0x200Fu || cp == 0x061Cu) return true; /* LRM, RLM, ALM */
    if (cp >= 0x202Au && cp <= 0x202Eu) return true;                 /* LRE, RLE, PDF, LRO, RLO */
    if (cp >= 0x2066u && cp <= 0x2069u) return true;                 /* LRI, RLI, FSI, PDI */
    return false;
}

uint32_t im_bidi_mirror_cp(uint32_t cp, uint8_t level) {
    if ((level & 1u) == 0u) return cp;
    uint32_t m = im_unicode_bidi_mirror(cp);
    return m != 0u ? m : cp;
}

/* Decode one UTF-8 scalar value via the shared maximal-subpart decoder in ui/text.c. */
static uint32_t bidi_decode_utf8_one(const uint8_t *s, size_t rem, uint8_t *out_len) {
    uint32_t cp = 0xFFFDu;
    size_t n = im_utf8_decode((const char *)s, rem, &cp);
    *out_len = (n > 0u && n <= 4u) ? (uint8_t)n : 1u;
    return cp;
}

void im_bidi_para_free(im_allocator alloc, im_bidi_para *para) {
    if (!para) return;
    if (alloc.free && para->cp_count > 0u) {
        size_t n = (size_t)para->cp_count;
        if (para->cps)          alloc.free(alloc.ctx, para->cps, n * sizeof(uint32_t));
        if (para->byte_offsets) alloc.free(alloc.ctx, para->byte_offsets, n * sizeof(uint32_t));
        if (para->byte_lens)    alloc.free(alloc.ctx, para->byte_lens, n * sizeof(uint8_t));
        if (para->levels)       alloc.free(alloc.ctx, para->levels, n * sizeof(uint8_t));
    }
    bidi_memzero(para, sizeof(*para));
}

bool im_bidi_para_resolve(im_allocator alloc, const char *utf8, size_t utf8_len,
                          im_bidi_base_dir base_dir, im_bidi_para *out) {
    if (!out) return false;
    bidi_memzero(out, sizeof(*out));
    if (!im_bidi_is_valid_base_dir(base_dir)) return false;
    if (utf8_len > 0u && !utf8) return false;
    if (utf8_len > (size_t)UINT32_MAX) return false;

    if (utf8_len == 0u) {
        out->resolved_base = (base_dir == IM_BIDI_BASE_RTL) ? 1u : 0u;
        out->has_rtl = (out->resolved_base != 0u);
        return true;
    }
    if (!alloc.alloc || !alloc.free) return false;

    /* Pass 1: count decoded codepoints with exact maximal-subpart UTF-8 decoding. */
    const uint8_t *bytes = (const uint8_t *)utf8;
    size_t pos = 0u;
    uint32_t count = 0u;
    while (pos < utf8_len) {
        uint8_t clen = 0u;
        (void)bidi_decode_utf8_one(bytes + pos, utf8_len - pos, &clen);
        pos += (size_t)clen;
        count++;
    }

    size_t n = (size_t)count;
    if (n > SIZE_MAX / sizeof(uint32_t)) return false;
    size_t scratch_bytes = im_unicode_bidi_scratch_size(n);
    if (scratch_bytes == 0u) return false;

    uint32_t *cps = (uint32_t *)alloc.alloc(alloc.ctx, n * sizeof(uint32_t));
    uint32_t *boffs = (uint32_t *)alloc.alloc(alloc.ctx, n * sizeof(uint32_t));
    uint8_t *blens = (uint8_t *)alloc.alloc(alloc.ctx, n * sizeof(uint8_t));
    uint8_t *levels = (uint8_t *)alloc.alloc(alloc.ctx, n * sizeof(uint8_t));
    void *scratch = alloc.alloc(alloc.ctx, scratch_bytes);
    if (!cps || !boffs || !blens || !levels || !scratch) {
        if (cps)     alloc.free(alloc.ctx, cps, n * sizeof(uint32_t));
        if (boffs)   alloc.free(alloc.ctx, boffs, n * sizeof(uint32_t));
        if (blens)   alloc.free(alloc.ctx, blens, n * sizeof(uint8_t));
        if (levels)  alloc.free(alloc.ctx, levels, n * sizeof(uint8_t));
        if (scratch) alloc.free(alloc.ctx, scratch, scratch_bytes);
        return false;
    }

    /* Pass 2: populate codepoints and exact byte spans. */
    pos = 0u;
    for (uint32_t i = 0u; i < count; i++) {
        uint8_t clen = 0u;
        cps[i] = bidi_decode_utf8_one(bytes + pos, utf8_len - pos, &clen);
        boffs[i] = (uint32_t)pos;
        blens[i] = clen;
        pos += (size_t)clen;
    }

    int8_t resolved_base = 0;
    im_unicode_error uerr = im_unicode_bidi_resolve(cps, n, (int8_t)base_dir,
                                                    scratch, scratch_bytes,
                                                    levels, n, NULL, 0u,
                                                    &resolved_base);
    alloc.free(alloc.ctx, scratch, scratch_bytes);
    if (uerr != IM_UNICODE_OK) {
        alloc.free(alloc.ctx, cps, n * sizeof(uint32_t));
        alloc.free(alloc.ctx, boffs, n * sizeof(uint32_t));
        alloc.free(alloc.ctx, blens, n * sizeof(uint8_t));
        alloc.free(alloc.ctx, levels, n * sizeof(uint8_t));
        return false;
    }

    bool any_rtl = (resolved_base != 0);
    if (!any_rtl) {
        for (uint32_t i = 0u; i < count; i++) {
            if ((levels[i] & 1u) != 0u) {
                any_rtl = true;
                break;
            }
        }
    }

    out->cps = cps;
    out->byte_offsets = boffs;
    out->byte_lens = blens;
    out->levels = levels;
    out->cp_count = count;
    out->resolved_base = (resolved_base != 0) ? 1u : 0u;
    out->has_rtl = any_rtl;
    return true;
}

uint32_t im_bidi_cp_index_for_byte(const im_bidi_para *para, uint32_t byte_off) {
    if (!para || para->cp_count == 0u || !para->byte_offsets) return 0u;
    uint32_t lo = 0u, hi = para->cp_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if (para->byte_offsets[mid] < byte_off) lo = mid + 1u;
        else hi = mid;
    }
    return lo;
}

bool im_bidi_reorder_line(const im_bidi_para *para, uint32_t line_cp_start, uint32_t line_cp_end,
                          uint8_t *line_levels_out, size_t *visual_order_out) {
    if (!para || line_cp_start > line_cp_end || line_cp_end > para->cp_count) return false;
    size_t len = (size_t)(line_cp_end - line_cp_start);
    if (len == 0u) return true;
    if (!line_levels_out || !visual_order_out || !para->cps || !para->levels) return false;
    im_unicode_error uerr = im_unicode_bidi_reorder_line(para->cps, para->levels, (size_t)para->cp_count,
                                                         (int8_t)para->resolved_base,
                                                         (size_t)line_cp_start, (size_t)line_cp_end,
                                                         line_levels_out, len,
                                                         visual_order_out, len);
    return uerr == IM_UNICODE_OK;
}

bool im_bidi_line_runs(const im_bidi_para *para, uint32_t line_cp_start, uint32_t line_cp_end,
                       const uint8_t *line_levels, const size_t *visual_order,
                       im_bidi_line_run *out_runs, uint32_t cap, uint32_t *out_count) {
    if (!out_count) return false;
    *out_count = 0u;
    if (!para || line_cp_start > line_cp_end || line_cp_end > para->cp_count) return false;
    uint32_t len = line_cp_end - line_cp_start;
    if (len == 0u) return true;
    if (!line_levels || !visual_order || !para->byte_offsets || !para->byte_lens) return false;

    uint32_t required = 0u;
    uint32_t vi = 0u;
    while (vi < len) {
        size_t first_log = visual_order[vi];
        if (first_log < (size_t)line_cp_start || first_log >= (size_t)line_cp_end) return false;
        uint8_t lvl = line_levels[first_log - (size_t)line_cp_start];
        bool is_rtl = (lvl & 1u) != 0u;
        size_t min_log = first_log;
        size_t max_log = first_log;
        uint32_t vj = vi + 1u;
        while (vj < len) {
            size_t next_log = visual_order[vj];
            if (next_log < (size_t)line_cp_start || next_log >= (size_t)line_cp_end) return false;
            uint8_t nlvl = line_levels[next_log - (size_t)line_cp_start];
            if (nlvl != lvl) break;
            /* Contiguous in logical order: LTR advances +1, RTL steps -1. */
            size_t prev_log = visual_order[vj - 1u];
            if (is_rtl) {
                if (next_log + 1u != prev_log) break;
            } else {
                if (next_log != prev_log + 1u) break;
            }
            if (next_log < min_log) min_log = next_log;
            if (next_log > max_log) max_log = next_log;
            vj++;
        }
        if (out_runs && required < cap) {
            im_bidi_line_run run;
            run.cp_start = (uint32_t)min_log;
            run.cp_end = (uint32_t)(max_log + 1u);
            run.byte_start = para->byte_offsets[min_log];
            run.byte_end = para->byte_offsets[max_log] + (uint32_t)para->byte_lens[max_log];
            run.level = lvl;
            run.is_rtl = is_rtl;
            out_runs[required] = run;
        }
        required++;
        vi = vj;
    }
    *out_count = required;
    if (out_runs && cap < required) return false;
    return true;
}
