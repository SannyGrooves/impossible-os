/* Native Linux libFuzzer target for ui/font_variable.c: exercises fvar, avar, gvar, HVAR, metrics, and outlines. */
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include "font.h"
#include "font_variable.h"

static void *fuzz_alloc(void *ctx, size_t n) { (void)ctx; return malloc(n ? n : 1u); }
static void *fuzz_realloc(void *ctx, void *p, size_t old_n, size_t n) { (void)ctx; (void)old_n; return realloc(p, n ? n : 1u); }
static void fuzz_free(void *ctx, void *p, size_t old_n) { (void)ctx; (void)old_n; free(p); }

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (!data || size < 16u) return 0;

    /* Last 8 bytes drive variation coordinates while prefix holds the SFNT bytes. */
    size_t font_size = size - 8u;
    const uint8_t *ctrl = data + font_size;

    im_font font;
    if (!im_font_init(&font, data, font_size)) {
        if (!im_font_init(&font, data, size)) return 0;
    }

    uint16_t naxes = im_font_axis_count(&font);
    im_font_axis_value req[IM_FONT_MAX_AXES];
    size_t req_count = 0;
    for (uint16_t i = 0; i < naxes && i < IM_FONT_MAX_AXES; ++i) {
        im_font_axis ax;
        if (im_font_get_axis(&font, i, &ax)) {
            int32_t span = (int32_t)(((int64_t)ax.max_value - (int64_t)ax.min_value) / 255);
            int32_t step = (int32_t)ctrl[i & 7u];
            int64_t val = (int64_t)ax.min_value + (int64_t)span * (int64_t)step;
            if (ctrl[7] & 0x80u) {
                val = (step & 1) ? INT32_MAX : INT32_MIN;
            }
            if (val > INT32_MAX) val = INT32_MAX;
            if (val < INT32_MIN) val = INT32_MIN;
            req[req_count].tag = ax.tag;
            req[req_count].value = (im_fixed)val;
            ++req_count;
        }
    }

    (void)im_font_set_variations(&font, req, req_count);
    im_fixed opt_dip = (im_fixed)(((uint32_t)ctrl[6] + 1u) * (uint32_t)(IM_ONE / 4));
    (void)im_font_set_optical_size(&font, opt_dip);

    im_font_metrics fm = im_font_get_metrics(&font);
    im_allocator alloc = { fuzz_alloc, fuzz_realloc, fuzz_free, NULL };
    im_path path;
    if (!im_path_init(&path, alloc, IM_FILL_NON_ZERO)) return 0;

    uint16_t ng = fm.num_glyphs ? fm.num_glyphs : 1u;
    uint16_t probes[6] = {
        0u,
        (uint16_t)(1u % ng),
        (uint16_t)(2u % ng),
        (uint16_t)(3u % ng),
        (uint16_t)(ng - 1u),
        (uint16_t)(((uint16_t)ctrl[5] | ((uint16_t)ctrl[4] << 8)) % ng),
    };
    for (int i = 0; i < 6; ++i) {
        im_glyph_metrics gm;
        (void)im_font_glyph_metrics(&font, probes[i], &gm);
        (void)im_font_glyph_outline(&font, probes[i], 24 * IM_ONE, &path);
    }

    (void)im_font_reset_variations(&font);
    im_path_destroy(&path);
    return 0;
}
