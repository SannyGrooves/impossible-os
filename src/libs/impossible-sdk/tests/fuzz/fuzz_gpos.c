/* LibFuzzer / ASan+UBSan harness for ui/gpos.c (OpenType GPOS + GDEF + legacy kern). */
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "font.h"
#include "gpos.h"

static void *fz_alloc(void *ctx, size_t n) {
    (void)ctx;
    return malloc(n ? n : 1u);
}

static void *fz_realloc(void *ctx, void *p, size_t old_n, size_t new_n) {
    (void)ctx;
    (void)old_n;
    return realloc(p, new_n ? new_n : 1u);
}

static void fz_free(void *ctx, void *p, size_t old_n) {
    (void)ctx;
    (void)old_n;
    free(p);
}

static uint32_t fnv_tail(const uint8_t *data, size_t size) {
    uint32_t h = 2166136261u;
    size_t start = (size > 64u) ? (size - 64u) : 0u;
    for (size_t i = start; i < size; i++) {
        h ^= (uint32_t)data[i];
        h *= 16777619u;
    }
    return h ^ (uint32_t)size;
}

static void run_gpos_on_font(const im_font *font, const uint8_t *seed, size_t seed_len, bool real_cmap) {
    im_allocator alloc = { fz_alloc, fz_realloc, fz_free, NULL };
    im_gsub_glyph glyphs[24];
    im_gpos_pos pos[24];
    uint32_t h = fnv_tail(seed, seed_len);
    size_t count = 8u + (size_t)(h % 13u); /* Always 8..20 glyphs (never 1 glyph from header byte 0!) */
    if (count > 24u) count = 24u;

    /* Representative ASCII + combining mark codepoints for real SFNT fonts so GPOS kern/mark/mkmk fire. */
    static const uint32_t sample_cps[16] = {
        'A', 'V', 'T', 'o', 'W', 'e', 'a', 0x0301u, 0x0302u, 'f', 'i', 0x0308u, 'Y', 'a', 'e', 0x0323u
    };
    for (size_t i = 0u; i < count; i++) {
        memset(&glyphs[i], 0, sizeof(glyphs[i]));
        h = h * 1664525u + 1013904223u;
        uint16_t gid = 0u;
        if (real_cmap && i < 16u) {
            gid = im_font_glyph_index(font, sample_cps[i]);
        }
        if (gid == 0u) {
            /* Diverse low glyph IDs (1..16) so synthetic LookupTypes 1..9 seeds match consistently. */
            gid = (uint16_t)((i < 8u) ? (i + 1u) : ((h >> 16) % 32u) + 1u);
        }
        glyphs[i].glyph_id = gid;
        glyphs[i].ligature_components = (i == 0u) ? 2u : 1u;
        glyphs[i].ligature_id = (i <= 2u) ? 1u : 0u;
        glyphs[i].ligature_component = (uint16_t)(i % 2u);
        glyphs[i].byte_offset = (uint32_t)i;
        glyphs[i].byte_len = 1u;
    }

    static const uint32_t scripts[3] = {
        IM_OT_TAG('l', 'a', 't', 'n'),
        IM_OT_TAG('a', 'r', 'a', 'b'),
        IM_OT_TAG('D', 'F', 'L', 'T')
    };
    uint32_t sc = scripts[h % 3u];
    bool enable_kern = (h & 4u) == 0u;
    im_fixed sz = (h & 8u) ? (16 * IM_ONE) : (im_fixed)1; /* Exercises both normal ppem and <0.5 px edge case */
    uint32_t ops = 0u;
    bool exh = false;
    (void)im_gpos_shape(font, sc, 0u, NULL, 0u, enable_kern, sz, alloc,
                        glyphs, count, pos, &ops, &exh);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (!data || size < 4u || size > (2u * 1024u * 1024u)) return 0;

    /* Path 1: parse data directly as a complete SFNT font. */
    im_font font;
    if (im_font_init(&font, data, size)) {
        run_gpos_on_font(&font, data, size, true);
    }

    /* Path 2: treat raw bytes directly as an untrusted GPOS table (plus optional kern/GDEF slice)
       inside a synthetic im_font so the fuzzer reaches GPOS/GDEF/kern parsers on every input. */
    im_font synth;
    memset(&synth, 0, sizeof(synth));
    synth.data = data;
    synth.size = size;
    synth.metrics.units_per_em = 1000u;
    synth.gpos_off = 0u;
    synth.gpos_len = (uint32_t)size;
    synth.kern_off = 0u;
    synth.kern_len = (uint32_t)size;
    if (size >= 32u) {
        size_t half = size / 2u;
        synth.gdef_off = (uint32_t)half;
        synth.gdef_len = (uint32_t)(size - half);
    }
    synth.var_axis_count = 1u;
    synth.var_coords[0] = (int16_t)((size & 1u) ? 8192 : -4096);
    run_gpos_on_font(&synth, data, size, false);
    return 0;
}
