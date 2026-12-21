/* Impossible SDK test fixture: D01 T02 s8 font fallback, JSON order, grapheme atomicity,
   Calculator math symbols, hex missing-glyph boxes, incremental edits, and Tier-0 host loading. */
#include <impossible/base.h>
#include <impossible/file.h>
#include <impossible/fonts.h>
#include <impossible/text.h>
#include "fallback.h"
#include "fontset.h"
#include "paragraph.h"
#include "text.h"
#include "unicode.h"
#include <windows.h>

/* ---------------- Simple counting & fault-injecting allocator ---------------- */

typedef struct test_alloc_ctx {
    size_t live_bytes;
    size_t live_blocks;
    int fail_after; /* < 0 disables fault injection; 0 fails next alloc */
} test_alloc_ctx;

static IM_MEMORY void *t_alloc(IM_CONTEXT void *ctx, size_t size) {
    test_alloc_ctx *a = (test_alloc_ctx *)ctx;
    if (a->fail_after >= 0) {
        if (a->fail_after == 0) return NULL;
        --a->fail_after;
    }
    if (size == 0u) size = 1u;
    void *p = im_alloc(size);
    if (p) {
        a->live_bytes += size;
        ++a->live_blocks;
    }
    return p;
}

static IM_MEMORY void *t_realloc(IM_CONTEXT void *ctx, IM_MEMORY void *ptr, size_t old_size, size_t new_size) {
    test_alloc_ctx *a = (test_alloc_ctx *)ctx;
    if (a->fail_after >= 0) {
        if (a->fail_after == 0) return NULL;
        --a->fail_after;
    }
    if (!ptr) return t_alloc(ctx, new_size);
    if (new_size == 0u) {
        im_free(ptr);
        a->live_bytes -= old_size;
        --a->live_blocks;
        return NULL;
    }
    void *np = im_alloc(new_size);
    if (!np) return NULL;
    size_t cpy = old_size < new_size ? old_size : new_size;
    uint8_t *d = (uint8_t *)np;
    const uint8_t *s = (const uint8_t *)ptr;
    for (size_t i = 0; i < cpy; ++i) d[i] = s[i];
    im_free(ptr);
    a->live_bytes = a->live_bytes - old_size + new_size;
    return np;
}

static void t_free(IM_CONTEXT void *ctx, IM_MEMORY void *ptr, size_t size) {
    test_alloc_ctx *a = (test_alloc_ctx *)ctx;
    if (!ptr) return;
    im_free(ptr);
    a->live_bytes -= size;
    --a->live_blocks;
}

static im_allocator make_alloc(test_alloc_ctx *ctx) {
    im_allocator a;
    a.ctx = ctx;
    a.alloc = t_alloc;
    a.realloc = t_realloc;
    a.free = t_free;
    return a;
}

static size_t cstr_len(const char *s) {
    size_t n = 0u;
    while (s && s[n]) ++n;
    return n;
}

static bool cstr_eq(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a && *b) {
        if (*a != *b) return false;
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

static void write_u32(im_text *t, uint32_t v) {
    char buf[16];
    int n = 0;
    if (v == 0u) {
        buf[n++] = '0';
    } else {
        while (v > 0u) {
            buf[n++] = (char)('0' + (v % 10u));
            v /= 10u;
        }
    }
    for (int i = n - 1; i >= 0; --i) {
        char c = buf[i];
        im_add_bytes(t, &c, 1u);
    }
}

static void write_hex(im_text *t, uint32_t v) {
    static const char k_hex[] = "0123456789ABCDEF";
    char buf[8];
    int digits = (v > 0xFFFFu) ? 6 : 4;
    for (int i = digits - 1; i >= 0; --i) {
        buf[i] = k_hex[v & 0xFu];
        v >>= 4;
    }
    im_add_bytes(t, buf, (size_t)digits);
}

typedef struct test_bytes {
    uint8_t *data;
    size_t size;
} test_bytes;

static bool read_file_bytes(const char *path, test_bytes *out) {
    out->data = NULL;
    out->size = 0u;
    char *raw = NULL;
    size_t len = 0u;
    if (im_read(path, 32u * 1024u * 1024u, &raw, &len) != IM_OK || !raw || len == 0u) {
        if (raw) im_free(raw);
        return false;
    }
    out->data = (uint8_t *)raw;
    out->size = len;
    return true;
}

static void free_file_bytes(test_bytes *b) {
    if (b && b->data) im_free(b->data);
    if (b) { b->data = NULL; b->size = 0u; }
}

static bool decode_hex_arg(const char *hex, uint8_t **out, size_t *out_len) {
    size_t n = cstr_len(hex);
    if ((n & 1u) != 0u) return false;
    size_t blen = n / 2u;
    uint8_t *buf = (uint8_t *)im_alloc(blen ? blen : 1u);
    if (!buf) return false;
    for (size_t i = 0; i < blen; ++i) {
        uint8_t hi = 0u, lo = 0u;
        char c0 = hex[i * 2u], c1 = hex[i * 2u + 1u];
        if (c0 >= '0' && c0 <= '9') hi = (uint8_t)(c0 - '0');
        else if (c0 >= 'a' && c0 <= 'f') hi = (uint8_t)(10 + c0 - 'a');
        else if (c0 >= 'A' && c0 <= 'F') hi = (uint8_t)(10 + c0 - 'A');
        else { im_free(buf); return false; }
        if (c1 >= '0' && c1 <= '9') lo = (uint8_t)(c1 - '0');
        else if (c1 >= 'a' && c1 <= 'f') lo = (uint8_t)(10 + c1 - 'a');
        else if (c1 >= 'A' && c1 <= 'F') lo = (uint8_t)(10 + c1 - 'A');
        else { im_free(buf); return false; }
        buf[i] = (uint8_t)((hi << 4) | lo);
    }
    *out = buf;
    *out_len = blen;
    return true;
}

static uint32_t count_ink(const uint32_t *pix, int w, int h) {
    uint32_t c = 0u;
    for (int i = 0; i < w * h; ++i) {
        if ((pix[i] & 0x00FFFFFFu) != 0u) ++c;
    }
    return c;
}

static bool pixels_equal(const uint32_t *a, const uint32_t *b, int n) {
    for (int i = 0; i < n; ++i) {
        if (a[i] != b[i]) return false;
    }
    return true;
}

static bool fail_msg(const char *msg) {
    im_print("FAIL: ");
    im_print(msg);
    im_print("\n");
    return false;
}

/* ---------------- Self-test suite ---------------- */

static int run_self_test(const char *fonts_dir, const char *override_dir_utf8) {
    test_alloc_ctx actx = { 0u, 0u, -1 };
    im_allocator alloc = make_alloc(&actx);

    /* Load bundled fonts and fonts/fallback.json. */
    im_text p_json = {0}, p_sel = {0}, p_lato = {0}, p_lib = {0}, p_cas = {0};
    im_add_bytes(&p_json, fonts_dir, cstr_len(fonts_dir)); im_add_bytes(&p_json, "/fallback.json", 14u);
    im_add_bytes(&p_sel,  fonts_dir, cstr_len(fonts_dir)); im_add_bytes(&p_sel,  "/selawk.ttf", 11u);
    im_add_bytes(&p_lato, fonts_dir, cstr_len(fonts_dir)); im_add_bytes(&p_lato, "/Lato-Regular.ttf", 17u);
    im_add_bytes(&p_lib,  fonts_dir, cstr_len(fonts_dir)); im_add_bytes(&p_lib,  "/LiberationSans-Bold.ttf", 24u);
    im_add_bytes(&p_cas,  fonts_dir, cstr_len(fonts_dir)); im_add_bytes(&p_cas,  "/CascadiaCode-Regular.ttf", 25u);

    test_bytes b_json, b_sel, b_lato, b_lib, b_cas;
    if (!read_file_bytes(p_json.data, &b_json) ||
        !read_file_bytes(p_sel.data,  &b_sel)  ||
        !read_file_bytes(p_lato.data, &b_lato) ||
        !read_file_bytes(p_lib.data,  &b_lib)  ||
        !read_file_bytes(p_cas.data,  &b_cas)) {
        return fail_msg("could not read bundled fonts or fonts/fallback.json") ? 0 : 1;
    }

    im_font f_sel, f_lato, f_lib, f_cas;
    if (!im_font_init(&f_sel,  b_sel.data,  b_sel.size)  ||
        !im_font_init(&f_lato, b_lato.data, b_lato.size) ||
        !im_font_init(&f_lib,  b_lib.data,  b_lib.size)  ||
        !im_font_init(&f_cas,  b_cas.data,  b_cas.size)) {
        return fail_msg("could not initialize bundled fonts") ? 0 : 1;
    }

    /* 1. Strict JSON parser & atomic reload on failure. */
    im_fallback_list list;
    im_fallback_list_init(&list, alloc);
    if (!im_fallback_list_parse_json(&list, alloc, (const char *)b_json.data, b_json.size) || list.count < 10u) {
        return fail_msg("failed to parse real fonts/fallback.json") ? 0 : 1;
    }
    uint32_t saved_count = list.count;
    static const char *k_bad_json[] = {
        "",
        "{}",
        "{\"version\":2,\"default\":[\"Lato\"]}",
        "{\"version\":1,\"version\":1}",
        "{\"version\":1,\"unknown\":[]}",
        "{\"version\":1,\"default\":[\"\"]}",
        "{\"version\":1,\"default\":[\"Bad\\u0000Name\"]}",
        "{\"version\":1,\"default\":[\"Lone\\uD800Surrogate\"]}",
        "{\"version\":1,\"scripts\":{\"Atlantean\":[\"Lato\"]}}",
        "{\"version\":1,\"scripts\":{\"Latin\":[\"Lato\"],\"Latin\":[\"Selawik\"]}}",
        "{\"version\":1,\"default\":[\"Lato\"]} trailing",
        "{\"version\":1,\"default\":[\"0123456789012345678901234567890123456789012345678901234567890123456789\"]}",
        "{\"version\":1,\"default\":[\"Bad\xFFUtf8\"]}",
        "{\"version\":1,\"default\":[[[[[[[[[[\"Deep\"]]]]]]]]]]}",
    };
    for (size_t i = 0; i < sizeof(k_bad_json) / sizeof(k_bad_json[0]); ++i) {
        if (im_fallback_list_parse_json(&list, alloc, k_bad_json[i], cstr_len(k_bad_json[i]))) {
            return fail_msg("accepted malformed fallback JSON") ? 0 : 1;
        }
        if (list.count != saved_count) {
            return fail_msg("failed JSON reload corrupted existing list") ? 0 : 1;
        }
    }
    /* Valid UTF-16 surrogate pair escape in JSON string must succeed. */
    static const char k_surr_json[] = "{\"version\":1,\"default\":[\"Font\\uD83D\\uDE00\"]}";
    im_fallback_list l_surr;
    im_fallback_list_init(&l_surr, alloc);
    if (!im_fallback_list_parse_json(&l_surr, alloc, k_surr_json, sizeof(k_surr_json) - 1u) || l_surr.count != 1u) {
        return fail_msg("valid JSON surrogate pair rejected") ? 0 : 1;
    }
    im_fallback_list_destroy(&l_surr);

    /* 1b. JSON 64 KiB byte limit (exact 65,536 valid succeeds; 65,537 valid fails) and 256/257 rule-count limits. */
    static const char k_pad_base[] = "{\"version\":1,\"default\":[\"Lato\"]}";
    size_t base_len = sizeof(k_pad_base) - 1u;
    size_t big_sz = IM_FALLBACK_MAX_JSON_BYTES + 1u;
    char *big_json = (char *)im_alloc(big_sz);
    if (!big_json) return fail_msg("alloc big_json") ? 0 : 1;
    for (size_t i = 0; i < base_len; ++i) big_json[i] = k_pad_base[i];
    for (size_t i = base_len; i < big_sz; ++i) big_json[i] = ' ';
    im_fallback_list l_sz;
    im_fallback_list_init(&l_sz, alloc);
    if (!im_fallback_list_parse_json(&l_sz, alloc, big_json, IM_FALLBACK_MAX_JSON_BYTES) || l_sz.count != 1u) {
        im_fallback_list_destroy(&l_sz);
        im_free(big_json);
        return fail_msg("exact 64 KiB valid JSON rejected") ? 0 : 1;
    }
    if (im_fallback_list_parse_json(&l_sz, alloc, big_json, big_sz) || l_sz.count != 1u) {
        im_fallback_list_destroy(&l_sz);
        im_free(big_json);
        return fail_msg("64 KiB + 1 valid JSON accepted or corrupted prior list") ? 0 : 1;
    }
    im_fallback_list_destroy(&l_sz);
    im_free(big_json);

    im_text r256 = {0}, r257 = {0};
    im_add_bytes(&r256, "{\"version\":1,\"default\":[", 24u);
    im_add_bytes(&r257, "{\"version\":1,\"default\":[", 24u);
    for (uint32_t i = 0; i < IM_FALLBACK_MAX_RULES; ++i) {
        if (i > 0u) { im_add_bytes(&r256, ",", 1u); im_add_bytes(&r257, ",", 1u); }
        im_add_bytes(&r256, "\"A\"", 3u);
        im_add_bytes(&r257, "\"A\"", 3u);
    }
    im_add_bytes(&r256, "]}", 2u);
    im_add_bytes(&r257, ",\"A\"]}", 6u);
    im_fallback_list l_lim;
    im_fallback_list_init(&l_lim, alloc);
    if (!im_fallback_list_parse_json(&l_lim, alloc, r256.data, r256.length) || l_lim.count != IM_FALLBACK_MAX_RULES) {
        return fail_msg("256-rule boundary JSON rejected") ? 0 : 1;
    }
    if (im_fallback_list_parse_json(&l_lim, alloc, r257.data, r257.length) || l_lim.count != IM_FALLBACK_MAX_RULES) {
        return fail_msg("257-rule JSON accepted or corrupted prior 256-rule list") ? 0 : 1;
    }
    im_fallback_list_destroy(&l_lim);
    im_text_free(&r256);
    im_text_free(&r257);

    /* 2. Exact-family resolution without silent fontset fallback substitution + order sensitivity. */
    im_fontset fs;
    im_fontset_init(&fs, alloc);
    im_fontset_add_memory(&fs, b_sel.data,  b_sel.size,  1u);
    im_fontset_add_memory(&fs, b_lato.data, b_lato.size, 2u);
    im_fontset_add_memory(&fs, b_cas.data,  b_cas.size,  3u);
    im_fontset_add_memory(&fs, b_lib.data,  b_lib.size,  4u);
    im_fontset_set_fallback(&fs, 0u); /* Selawik is designated fallback: MUST NOT be substituted for absent families! */

    static const char k_order_cas_first[] =
        "{\"version\":1,\"default\":[\"MissingOne\",\"Cascadia Code\",\"MissingTwo\",\"Lato\"]}";
    im_fallback_list l_cas;
    im_fallback_list_init(&l_cas, alloc);
    if (!im_fallback_list_parse_json(&l_cas, alloc, k_order_cas_first, sizeof(k_order_cas_first) - 1u)) {
        return fail_msg("parse cas-first JSON") ? 0 : 1;
    }
    im_font_fallback fb_cas;
    im_font_fallback_init(&fb_cas, alloc);
    if (!im_font_fallback_build_from_fontset(&fb_cas, alloc, &l_cas, &fs, 400u, IM_FONT_STRETCH_NORMAL, IM_FONT_SLOPE_NORMAL)) {
        return fail_msg("build cas-first fallback") ? 0 : 1;
    }
    /* Exactly 2 entries (Cascadia Code, Lato): missing families skipped without gap or Selawik substitution! */
    if (fb_cas.count != 2u ||
        !cstr_eq(fb_cas.entries[0].family, "Cascadia Code") ||
        !cstr_eq(fb_cas.entries[1].family, "Lato")) {
        return fail_msg("missing families not skipped cleanly or substituted") ? 0 : 1;
    }
    /* U+221A (sqrt) -> Cascadia Code; U+02E3 (modifier x, missing in Cascadia) -> Lato! */
    uint32_t cp_sqrt = 0x221Au, cp_modx = 0x02E3u, miss = 0u;
    const im_font *r_sqrt = im_fallback_resolve_cluster(&f_sel, &fb_cas, &cp_sqrt, 1u, im_unicode_script(cp_sqrt), &miss);
    const im_font *r_modx = im_fallback_resolve_cluster(&f_sel, &fb_cas, &cp_modx, 1u, im_unicode_script(cp_modx), &miss);
    if (!r_sqrt || r_sqrt->face_id != f_cas.face_id) return fail_msg("sqrt did not pick Cascadia Code first") ? 0 : 1;
    if (!r_modx || r_modx->face_id != f_lato.face_id) return fail_msg("modx did not fall through to Lato") ? 0 : 1;

    /* Flip order to Lato first -> U+221A must now pick Lato! */
    static const char k_order_lato_first[] =
        "{\"version\":1,\"default\":[\"Lato\",\"Cascadia Code\"]}";
    if (!im_fallback_list_parse_json(&l_cas, alloc, k_order_lato_first, sizeof(k_order_lato_first) - 1u)) {
        return fail_msg("re-parse lato-first JSON") ? 0 : 1;
    }
    if (!im_font_fallback_build_from_fontset(&fb_cas, alloc, &l_cas, &fs, 400u, IM_FONT_STRETCH_NORMAL, IM_FONT_SLOPE_NORMAL)) {
        return fail_msg("rebuild lato-first fallback") ? 0 : 1;
    }
    r_sqrt = im_fallback_resolve_cluster(&f_sel, &fb_cas, &cp_sqrt, 1u, im_unicode_script(cp_sqrt), &miss);
    if (!r_sqrt || r_sqrt->face_id != f_lato.face_id) return fail_msg("flipped JSON order did not pick Lato") ? 0 : 1;

    /* 3. Calculator math symbols (√ π ˣ ʸ) through ui/text.h: exact glyph IDs, advances, line height, and pixels! */
    im_font_fallback fb_calc;
    im_font_fallback_init(&fb_calc, alloc);
    if (!im_font_fallback_add(&fb_calc, 0u, "Lato", &f_lato)) {
        return fail_msg("add Lato to fb_calc") ? 0 : 1;
    }

    const char *calc_str = "2\xE2\x88\x9A\xCF\x80+x\xCB\xA3y\xCA\xB8"; /* "2√π+xˣyʸ" */
    size_t calc_len = cstr_len(calc_str);
    im_text_style st = {0};
    st.font = &f_sel;
    st.font_size = 24 * IM_ONE;
    st.color = 0xFFFFFFFFu;
    st.fallback = &fb_calc;

    im_text_layout lay;
    if (!im_text_layout_build(&lay, alloc, calc_str, calc_len, &st)) {
        return fail_msg("im_text_layout_build failed on Calculator symbols") ? 0 : 1;
    }
    if (lay.glyph_count != 8u || lay.line_count != 1u) {
        return fail_msg("unexpected glyph/line count for Calculator string") ? 0 : 1;
    }
    static const uint32_t calc_cps[8] = { '2', 0x221Au, 0x03C0u, '+', 'x', 0x02E3u, 'y', 0x02B8u };
    static const bool expect_lato[8] = { false, true, true, false, false, true, false, true };
    im_fixed expect_w = 0;
    for (uint32_t i = 0; i < 8u; ++i) {
        const im_font *ef = expect_lato[i] ? &f_lato : &f_sel;
        uint16_t egid = im_font_glyph_index(ef, calc_cps[i]);
        im_glyph_metrics gm;
        im_font_glyph_metrics(ef, egid, &gm);
        im_fixed eadv = im_font_scale_units(ef, (int32_t)gm.advance_width, st.font_size);
        if (lay.glyphs[i].font != ef || lay.glyphs[i].glyph_id != egid ||
            lay.glyphs[i].missing_cp != 0u || lay.glyphs[i].advance != eadv) {
            return fail_msg("Calculator glyph font/id/advance mismatch") ? 0 : 1;
        }
        expect_w += eadv;
    }
    im_fixed mw = 0, mh = 0;
    if (!im_text_layout_measure(alloc, calc_str, calc_len, &st, &mw, &mh) || mw != expect_w || mh != lay.height) {
        return fail_msg("im_text_layout_measure width/height mismatch") ? 0 : 1;
    }
    /* Natural line height must be >= both Selawik and Lato natural heights. */
    im_font_metrics fm_sel = im_font_get_metrics(&f_sel);
    im_font_metrics fm_lato = im_font_get_metrics(&f_lato);
    im_fixed h_sel = im_font_scale_units(&f_sel, fm_sel.ascent, st.font_size) +
                     im_font_scale_units(&f_sel, -(int32_t)fm_sel.descent + (int32_t)fm_sel.line_gap, st.font_size);
    im_fixed h_lato = im_font_scale_units(&f_lato, fm_lato.ascent, st.font_size) +
                      im_font_scale_units(&f_lato, -(int32_t)fm_lato.descent + (int32_t)fm_lato.line_gap, st.font_size);
    if (mh < h_sel || mh < h_lato) {
        return fail_msg("line height did not incorporate taller fallback face") ? 0 : 1;
    }

    /* Pixel-exact parity: im_text_layout_draw == direct per-glyph im_font_draw_glyph on expected face! */
    const int sw = 240, sh = 48;
    uint32_t *pix_lay = (uint32_t *)im_alloc((size_t)(sw * sh) * sizeof(uint32_t));
    uint32_t *pix_ref = (uint32_t *)im_alloc((size_t)(sw * sh) * sizeof(uint32_t));
    for (int i = 0; i < sw * sh; ++i) { pix_lay[i] = 0xFF000000u; pix_ref[i] = 0xFF000000u; }
    im_surface s_lay = { .pixels = pix_lay, .width = sw, .height = sh, .stride = sw, .scale = IM_ONE };
    im_surface s_ref = { .pixels = pix_ref, .width = sw, .height = sh, .stride = sw, .scale = IM_ONE };
    if (!im_text_layout_draw(&s_lay, alloc, &lay, &st, 4 * IM_ONE, 4 * IM_ONE)) {
        return fail_msg("im_text_layout_draw failed on Calculator symbols") ? 0 : 1;
    }
    for (uint32_t i = 0; i < lay.glyph_count; ++i) {
        const im_font *ef = expect_lato[i] ? &f_lato : &f_sel;
        if (!im_font_draw_glyph(&s_ref, alloc, ef, lay.glyphs[i].glyph_id,
                                4 * IM_ONE + lay.glyphs[i].x, 4 * IM_ONE + lay.glyphs[i].y,
                                st.font_size, st.color)) {
            return fail_msg("reference im_font_draw_glyph failed") ? 0 : 1;
        }
    }
    if (count_ink(pix_lay, sw, sh) == 0u || !pixels_equal(pix_lay, pix_ref, sw * sh)) {
        return fail_msg("Calculator fallback pixels not byte-equal to direct fallback face draw") ? 0 : 1;
    }
    im_text_layout_destroy(&lay);

    /* 3b. Calculator math symbols via Liberation Sans Bold AND im_paragraph_draw pixel-exact parity! */
    im_font_fallback fb_lib;
    im_font_fallback_init(&fb_lib, alloc);
    if (!im_font_fallback_add(&fb_lib, 0u, "Liberation Sans", &f_lib)) {
        return fail_msg("add Liberation Sans to fb_lib") ? 0 : 1;
    }
    im_para_run pr_lib = {0};
    pr_lib.byte_start = 0u; pr_lib.byte_end = (uint32_t)calc_len;
    pr_lib.font = &f_sel; pr_lib.font_size = 24 * IM_ONE; pr_lib.color = 0xFFFFFFFFu; pr_lib.fallback = &fb_lib;
    im_para_style ps_lib = {0};
    im_paragraph p_lib_calc;
    if (!im_paragraph_build(&p_lib_calc, alloc, calc_str, calc_len, &pr_lib, 1u, &ps_lib)) {
        return fail_msg("paragraph build with Liberation Sans Bold failed") ? 0 : 1;
    }
    for (int i = 0; i < sw * sh; ++i) { pix_lay[i] = 0xFF000000u; pix_ref[i] = 0xFF000000u; }
    if (!im_paragraph_draw(&s_lay, alloc, &p_lib_calc, 4 * IM_ONE, 4 * IM_ONE)) {
        return fail_msg("im_paragraph_draw with Liberation Sans Bold failed") ? 0 : 1;
    }
    for (uint32_t i = 0; i < p_lib_calc.glyph_count; ++i) {
        const im_font *ef = expect_lato[i] ? &f_lib : &f_sel;
        if (p_lib_calc.glyphs[i].font != ef ||
            !im_font_draw_glyph(&s_ref, alloc, ef, p_lib_calc.glyphs[i].glyph_id,
                                (im_fixed)(4 * IM_ONE + p_lib_calc.glyphs[i].x),
                                (im_fixed)(4 * IM_ONE + p_lib_calc.glyphs[i].y),
                                pr_lib.font_size, pr_lib.color)) {
            return fail_msg("Liberation Sans Bold paragraph reference mismatch") ? 0 : 1;
        }
    }
    if (!pixels_equal(pix_lay, pix_ref, sw * sh)) {
        return fail_msg("Liberation Sans Bold paragraph pixels not byte-equal to direct face draw") ? 0 : 1;
    }
    im_paragraph_destroy(&p_lib_calc);
    im_font_fallback_destroy(&fb_lib);

    /* 3c. Variation selector U+FE0F after Lato-resolved √ must have 0 advance and draw ZERO .notdef ink! */
    const char *sqrt_only = "\xE2\x88\x9A";
    const char *sqrt_vs16 = "\xE2\x88\x9A\xEF\xB8\x8F";
    im_text_layout l_sq, l_vs;
    if (!im_text_layout_build(&l_sq, alloc, sqrt_only, 3u, &st) ||
        !im_text_layout_build(&l_vs, alloc, sqrt_vs16, 6u, &st)) {
        return fail_msg("sqrt+FE0F layout build failed") ? 0 : 1;
    }
    if (l_vs.width != l_sq.width) {
        return fail_msg("unmapped U+FE0F acquired non-zero .notdef advance") ? 0 : 1;
    }
    for (int i = 0; i < sw * sh; ++i) { pix_lay[i] = 0xFF000000u; pix_ref[i] = 0xFF000000u; }
    if (!im_text_layout_draw(&s_lay, alloc, &l_sq, &st, 4 * IM_ONE, 4 * IM_ONE) ||
        !im_text_layout_draw(&s_ref, alloc, &l_vs, &st, 4 * IM_ONE, 4 * IM_ONE) ||
        !pixels_equal(pix_lay, pix_ref, sw * sh)) {
        return fail_msg("unmapped U+FE0F drew visible .notdef ink") ? 0 : 1;
    }
    im_text_layout_destroy(&l_sq);
    im_text_layout_destroy(&l_vs);

    /* NULL fallback leaves behavior unchanged (all glyphs use primary font, missing_cp == 0). */
    st.fallback = NULL;
    if (!im_text_layout_build(&lay, alloc, calc_str, calc_len, &st)) {
        return fail_msg("NULL fallback build failed") ? 0 : 1;
    }
    for (uint32_t i = 0; i < lay.glyph_count; ++i) {
        if (lay.glyphs[i].font != &f_sel || lay.glyphs[i].missing_cp != 0u) {
            return fail_msg("NULL fallback altered glyph font") ? 0 : 1;
        }
    }
    im_text_layout_destroy(&lay);
    st.fallback = &fb_calc;

    /* 4. Grapheme atomicity (combining sequence e+U+0305 where base 'e' is in Selawik and mark U+0305 is only in Lato). */
    const char *comb_str = "e\xCC\x85"; /* e + U+0305 combining overline */
    im_fallback_run *runs = NULL;
    uint32_t rcount = 0u;
    if (!im_fallback_split_runs(&f_sel, &fb_calc, comb_str, 3u, alloc, &runs, &rcount)) {
        return fail_msg("split_runs failed on combining sequence") ? 0 : 1;
    }
    if (rcount != 1u || runs[0].byte_start != 0u || runs[0].byte_end != 3u || runs[0].font != &f_lato) {
        return fail_msg("combining grapheme was split across fonts or did not move whole cluster to Lato") ? 0 : 1;
    }
    alloc.free(alloc.ctx, runs, (size_t)rcount * sizeof(im_fallback_run));

    /* Cross-run styled combining sequence: base in run 0, combining mark in run 1 -> single font (Lato)! */
    im_para_run cruns[2] = {0};
    cruns[0].byte_start = 0u; cruns[0].byte_end = 1u; cruns[0].font = &f_sel; cruns[0].font_size = 20 * IM_ONE;
    cruns[0].color = 0xFFFFFFFFu; cruns[0].fallback = &fb_calc;
    cruns[1].byte_start = 1u; cruns[1].byte_end = 3u; cruns[1].font = &f_sel; cruns[1].font_size = 20 * IM_ONE;
    cruns[1].color = 0xFFFF0000u; cruns[1].fallback = NULL;
    im_para_style pstyle = {0};
    im_paragraph cpara;
    if (!im_paragraph_build(&cpara, alloc, comb_str, 3u, cruns, 2u, &pstyle)) {
        return fail_msg("cross-run combining paragraph build failed") ? 0 : 1;
    }
    if (cpara.glyph_count < 1u) return fail_msg("empty cross-run combining paragraph") ? 0 : 1;
    for (uint32_t i = 0u; i < cpara.glyph_count; ++i) {
        if (cpara.glyphs[i].font != &f_lato) {
            return fail_msg("cross-run combining grapheme split across fonts") ? 0 : 1;
        }
    }
    im_paragraph_destroy(&cpara);

    /* Reverse cross-run arrangement: base run has fallback=NULL, mark run has fallback=&fb_calc -> stays in base font! */
    cruns[0].fallback = NULL;
    cruns[1].fallback = &fb_calc;
    if (!im_paragraph_build(&cpara, alloc, comb_str, 3u, cruns, 2u, &pstyle)) {
        return fail_msg("reverse cross-run combining paragraph build failed") ? 0 : 1;
    }
    for (uint32_t i = 0u; i < cpara.glyph_count; ++i) {
        if (cpara.glyphs[i].font != &f_sel) {
            return fail_msg("reverse cross-run combining grapheme split across fonts") ? 0 : 1;
        }
    }
    im_paragraph_destroy(&cpara);

    /* Uncovered PUA base (fallback=&fb_calc) + combining mark (fallback=NULL): trailing mark suppressed, 0 advance! */
    const char *pua_comb = "\xEE\x80\x80\xCC\x85"; /* U+E000 + U+0305 */
    cruns[0].byte_start = 0u; cruns[0].byte_end = 3u; cruns[0].fallback = &fb_calc;
    cruns[1].byte_start = 3u; cruns[1].byte_end = 5u; cruns[1].fallback = NULL;
    if (!im_paragraph_build(&cpara, alloc, pua_comb, 5u, cruns, 2u, &pstyle)) {
        return fail_msg("PUA+combining cross-run build failed") ? 0 : 1;
    }
    if (cpara.glyph_count != 2u || cpara.glyphs[0].missing_cp != 0xE000u ||
        cpara.glyphs[1].font != NULL || cpara.glyphs[1].missing_cp != 0u || cpara.glyphs[1].advance != 0) {
        return fail_msg("trailing scalar of uncovered cross-run cluster was not suppressed") ? 0 : 1;
    }
    im_paragraph_destroy(&cpara);

    /* Long 20-mark combining chain + malformed raw UTF-8 text input stay safe and atomic. */
    char long_comb[1 + 20 * 2];
    long_comb[0] = 'e';
    for (int m = 0; m < 20; ++m) { long_comb[1 + m * 2] = (char)0xCC; long_comb[2 + m * 2] = (char)0x85; }
    if (!im_fallback_split_runs(&f_sel, &fb_calc, long_comb, sizeof(long_comb), alloc, &runs, &rcount)) {
        return fail_msg("20-mark combining chain split failed") ? 0 : 1;
    }
    if (rcount != 1u || runs[0].font != &f_lato || runs[0].byte_end != (uint32_t)sizeof(long_comb)) {
        return fail_msg("20-mark combining chain split across fonts") ? 0 : 1;
    }
    alloc.free(alloc.ctx, runs, (size_t)rcount * sizeof(im_fallback_run));

    const char bad_utf8[5] = { 'A', (char)0xFF, (char)0xFE, 'B', 0 };
    if (!im_text_layout_build(&lay, alloc, bad_utf8, 4u, &st)) {
        return fail_msg("malformed UTF-8 layout build failed") ? 0 : 1;
    }
    im_text_layout_destroy(&lay);

    /* Non-rendering / control / variation selector characters never produce missing_cp boxes. */
    const char *nonrend = "A\tB\r\nC\xC2\xAD""D\xE2\x80\x8C\xE2\x80\x8D\xEF\xB8\x8F";
    if (!im_text_layout_build(&lay, alloc, nonrend, cstr_len(nonrend), &st)) {
        return fail_msg("non-rendering text layout failed") ? 0 : 1;
    }
    for (uint32_t i = 0; i < lay.glyph_count; ++i) {
        if (lay.glyphs[i].missing_cp != 0u) {
            return fail_msg("non-rendering char produced missing-glyph box") ? 0 : 1;
        }
    }
    im_text_layout_destroy(&lay);

    /* 5. Missing-glyph hex boxes: adjacent PUA scalars U+E000, U+E001 and supplementary U+10FFFD. */
    const char *pua_pair = "\xEE\x80\x80\xEE\x80\x81"; /* U+E000, U+E001 */
    if (!im_fallback_split_runs(&f_sel, &fb_calc, pua_pair, 6u, alloc, &runs, &rcount)) {
        return fail_msg("split_runs failed on PUA pair") ? 0 : 1;
    }
    if (rcount != 2u ||
        runs[0].font != NULL || runs[0].first_missing_cp != 0xE000u || runs[0].byte_start != 0u || runs[0].byte_end != 3u ||
        runs[1].font != NULL || runs[1].first_missing_cp != 0xE001u || runs[1].byte_start != 3u || runs[1].byte_end != 6u) {
        return fail_msg("adjacent PUA scalars coalesced or lost codepoints") ? 0 : 1;
    }
    alloc.free(alloc.ctx, runs, (size_t)rcount * sizeof(im_fallback_run));

    const int bw = 48, bh = 48;
    uint32_t *box0 = (uint32_t *)im_alloc((size_t)(bw * bh) * sizeof(uint32_t));
    uint32_t *box1 = (uint32_t *)im_alloc((size_t)(bw * bh) * sizeof(uint32_t));
    uint32_t *box6 = (uint32_t *)im_alloc((size_t)(bw * bh) * sizeof(uint32_t));
    for (int i = 0; i < bw * bh; ++i) { box0[i] = 0xFF000000u; box1[i] = 0xFF000000u; box6[i] = 0xFF000000u; }
    im_surface sb0 = { .pixels = box0, .width = bw, .height = bh, .stride = bw, .scale = IM_ONE };
    im_surface sb1 = { .pixels = box1, .width = bw, .height = bh, .stride = bw, .scale = IM_ONE };
    im_surface sb6 = { .pixels = box6, .width = bw, .height = bh, .stride = bw, .scale = IM_ONE };
    im_text_layout l0, l1, l6;
    if (!im_text_layout_build(&l0, alloc, "\xEE\x80\x80", 3u, &st) ||
        !im_text_layout_build(&l1, alloc, "\xEE\x80\x81", 3u, &st) ||
        !im_text_layout_build(&l6, alloc, "\xF4\x8F\xBF\xBD", 4u, &st)) {
        return fail_msg("PUA layout build failed") ? 0 : 1;
    }
    if (l0.glyph_count != 1u || l0.glyphs[0].missing_cp != 0xE000u ||
        l1.glyph_count != 1u || l1.glyphs[0].missing_cp != 0xE001u ||
        l6.glyph_count != 1u || l6.glyphs[0].missing_cp != 0x10FFFDu ||
        l6.width <= l0.width) {
        return fail_msg("PUA 4-digit/6-digit layout metadata or advance mismatch") ? 0 : 1;
    }
    if (!im_text_layout_draw(&sb0, alloc, &l0, &st, 2 * IM_ONE, 2 * IM_ONE) ||
        !im_text_layout_draw(&sb1, alloc, &l1, &st, 2 * IM_ONE, 2 * IM_ONE) ||
        !im_text_layout_draw(&sb6, alloc, &l6, &st, 2 * IM_ONE, 2 * IM_ONE)) {
        return fail_msg("PUA hex box draw failed") ? 0 : 1;
    }
    if (count_ink(box0, bw, bh) < 30u || count_ink(box1, bw, bh) < 30u || count_ink(box6, bw, bh) < 40u) {
        return fail_msg("PUA hex box drew insufficient ink") ? 0 : 1;
    }
    if (pixels_equal(box0, box1, bw * bh) || pixels_equal(box0, box6, bw * bh)) {
        return fail_msg("distinct PUA codepoints drew identical boxes (hex digits missing)") ? 0 : 1;
    }
    /* Independent exact pixel-level hex-digit oracle: verify EVERY expected foreground and
       background pixel inside the 2x2 (U+E000, U+E001) and 3x2 (U+10FFFD) hex grids! */
    static const uint8_t k_exp_3x5[16][5] = {
        { 0x7, 0x5, 0x5, 0x5, 0x7 }, { 0x2, 0x6, 0x2, 0x2, 0x7 },
        { 0x7, 0x1, 0x7, 0x4, 0x7 }, { 0x7, 0x1, 0x7, 0x1, 0x7 },
        { 0x5, 0x5, 0x7, 0x1, 0x1 }, { 0x7, 0x4, 0x7, 0x1, 0x7 },
        { 0x7, 0x4, 0x7, 0x5, 0x7 }, { 0x7, 0x1, 0x2, 0x2, 0x2 },
        { 0x7, 0x5, 0x7, 0x5, 0x7 }, { 0x7, 0x5, 0x7, 0x1, 0x7 },
        { 0x2, 0x5, 0x7, 0x5, 0x5 }, { 0x6, 0x5, 0x6, 0x5, 0x6 },
        { 0x7, 0x4, 0x4, 0x4, 0x7 }, { 0x6, 0x5, 0x5, 0x5, 0x6 },
        { 0x7, 0x4, 0x6, 0x4, 0x7 }, { 0x7, 0x4, 0x6, 0x4, 0x4 },
    };
    const struct { const uint32_t *pix; const im_text_layout *lay; uint32_t cp; } k_boxes[3] = {
        { box0, &l0, 0xE000u }, { box1, &l1, 0xE001u }, { box6, &l6, 0x10FFFDu }
    };
    for (int bi = 0; bi < 3; ++bi) {
        uint32_t cp = k_boxes[bi].cp;
        bool six = (cp > 0xFFFFu);
        int cols = six ? 3 : 2;
        int ndigits = six ? 6 : 4;
        int32_t adv_px = (int32_t)(im_fallback_missing_glyph_advance(st.font_size, cp) >> 16);
        int32_t box_w = adv_px - 2;
        int32_t box_h = (int32_t)((((int64_t)st.font_size * 9 + 5) / 10 + (IM_ONE / 2)) >> 16);
        if (box_h < 15) box_h = 15;
        int32_t bx_px = (int32_t)(((int64_t)2 * IM_ONE + k_boxes[bi].lay->glyphs[0].x + (IM_ONE / 2)) >> 16) + 1;
        int32_t by_px = (int32_t)(((int64_t)2 * IM_ONE + k_boxes[bi].lay->glyphs[0].y + (IM_ONE / 2)) >> 16) - (box_h * 85 / 100);
        int32_t gw = cols * 3 + (cols - 1);
        int32_t gh = 11;
        int32_t cell = ((box_w - 4) / gw < (box_h - 4) / gh) ? ((box_w - 4) / gw) : ((box_h - 4) / gh);
        if (cell < 1) cell = 1;
        int32_t px0 = bx_px + 2 + ((box_w - 4) - gw * cell) / 2;
        int32_t py0 = by_px + 2 + ((box_h - 4) - gh * cell) / 2;
        for (int d = 0; d < ndigits; ++d) {
            uint8_t dig = (uint8_t)((cp >> ((ndigits - 1 - d) * 4)) & 0xFu);
            int row = d / cols, col = d % cols;
            for (int r = 0; r < 5; ++r) {
                for (int c = 0; c < 3; ++c) {
                    bool lit = ((k_exp_3x5[dig][r] & (uint8_t)(1u << (2 - c))) != 0u);
                    int32_t sx = px0 + (col * 4 + c) * cell;
                    int32_t sy = py0 + (row * 6 + r) * cell;
                    uint32_t got = k_boxes[bi].pix[sy * bw + sx] & 0x00FFFFFFu;
                    uint32_t want = lit ? 0x00FFFFFFu : 0x00000000u;
                    if (got != want) {
                        return fail_msg("hex digit pixel oracle mismatch inside missing-glyph box") ? 0 : 1;
                    }
                }
            }
        }
    }
    /* Verify 12px UI size: adjacent missing boxes fit strictly within their measured advances (no overlap). */
    im_fixed adv12_4 = im_fallback_missing_glyph_advance(12 * IM_ONE, 0xE000u);
    im_fixed adv12_6 = im_fallback_missing_glyph_advance(12 * IM_ONE, 0x10FFFDu);
    if (adv12_4 < 13 * IM_ONE || adv12_6 < 17 * IM_ONE) {
        return fail_msg("12px missing-glyph advance smaller than minimum frame + margins") ? 0 : 1;
    }
    im_text_layout_destroy(&l0);
    im_text_layout_destroy(&l1);
    im_text_layout_destroy(&l6);

    /* 6. Incremental im_paragraph_edit parity with fresh im_paragraph_build. */
    im_para_run erun = {0};
    erun.byte_start = 0u;
    erun.byte_end = (uint32_t)calc_len;
    erun.font = &f_sel;
    erun.font_size = 20 * IM_ONE;
    erun.color = 0xFFFFFFFFu;
    erun.fallback = &fb_calc;

    im_paragraph p_inc, p_fresh;
    if (!im_paragraph_build(&p_inc, alloc, calc_str, calc_len, &erun, 1u, &pstyle)) {
        return fail_msg("incremental base build failed") ? 0 : 1;
    }
    /* Insert ASCII "abc" right after '√' (byte offset 4). */
    if (!im_paragraph_edit(&p_inc, 4u, 4u, "abc", 3u, NULL, 0u)) {
        return fail_msg("im_paragraph_edit insert beside fallback failed") ? 0 : 1;
    }
    const char *edited_str = "2\xE2\x88\x9A""abc\xCF\x80+x\xCB\xA3y\xCA\xB8";
    erun.byte_end = (uint32_t)cstr_len(edited_str);
    if (!im_paragraph_build(&p_fresh, alloc, edited_str, cstr_len(edited_str), &erun, 1u, &pstyle)) {
        return fail_msg("fresh edited build failed") ? 0 : 1;
    }
    if (p_inc.glyph_count != p_fresh.glyph_count || p_inc.line_count != p_fresh.line_count ||
        p_inc.width != p_fresh.width || p_inc.height != p_fresh.height) {
        return fail_msg("incremental edit metrics diverged from fresh build") ? 0 : 1;
    }
    for (uint32_t i = 0; i < p_inc.glyph_count; ++i) {
        if (p_inc.glyphs[i].font != p_fresh.glyphs[i].font ||
            p_inc.glyphs[i].glyph_id != p_fresh.glyphs[i].glyph_id ||
            p_inc.glyphs[i].missing_cp != p_fresh.glyphs[i].missing_cp ||
            p_inc.glyphs[i].x != p_fresh.glyphs[i].x ||
            p_inc.glyphs[i].advance != p_fresh.glyphs[i].advance) {
            return fail_msg("incremental edit glyph diverged from fresh build") ? 0 : 1;
        }
    }
    im_paragraph_destroy(&p_inc);
    im_paragraph_destroy(&p_fresh);

    /* 6b. Growing a fallback chain + editing an earlier block re-resolves previously missing suffix chars! */
    im_font_fallback fb_grow;
    im_font_fallback_init(&fb_grow, alloc);
    const char *grow_txt = "hi\n\xE2\x88\x9A";
    im_para_run grun = {0};
    grun.byte_start = 0u; grun.byte_end = (uint32_t)cstr_len(grow_txt);
    grun.font = &f_sel; grun.font_size = 20 * IM_ONE; grun.color = 0xFFFFFFFFu; grun.fallback = &fb_grow;
    im_paragraph pgrow;
    if (!im_paragraph_build(&pgrow, alloc, grow_txt, cstr_len(grow_txt), &grun, 1u, &pstyle)) {
        return fail_msg("grow base build failed") ? 0 : 1;
    }
    if (pgrow.glyphs[pgrow.glyph_count - 1u].missing_cp != 0x221Au) {
        return fail_msg("expected missing sqrt before chain growth") ? 0 : 1;
    }
    if (!im_font_fallback_add(&fb_grow, 0u, "Lato", &f_lato)) {
        return fail_msg("grow chain add failed") ? 0 : 1;
    }
    if (!im_paragraph_edit(&pgrow, 0u, 0u, "!", 1u, NULL, 0u)) {
        return fail_msg("edit after chain growth failed") ? 0 : 1;
    }
    if (pgrow.glyphs[pgrow.glyph_count - 1u].font != &f_lato ||
        pgrow.glyphs[pgrow.glyph_count - 1u].missing_cp != 0u) {
        return fail_msg("suffix glyph remained stale after chain growth + edit") ? 0 : 1;
    }
    im_paragraph_destroy(&pgrow);
    im_font_fallback_destroy(&fb_grow);

    /* 7. OOM safety & atomic rollback across JSON reload, build_from_fontset, split_runs, and paragraph edit. */
    for (int step = 0; step < 8; ++step) {
        test_alloc_ctx octx = { 0u, 0u, -1 };
        im_allocator oalloc = make_alloc(&octx);
        im_fallback_list olist;
        im_fallback_list_init(&olist, oalloc);
        if (!im_fallback_list_parse_json(&olist, oalloc, k_order_lato_first, sizeof(k_order_lato_first) - 1u)) {
            return fail_msg("OOM seed parse failed") ? 0 : 1;
        }
        uint32_t prev_cnt = olist.count;
        octx.fail_after = step;
        bool ok = im_fallback_list_parse_json(&olist, oalloc, (const char *)b_json.data, b_json.size);
        octx.fail_after = -1;
        if (!ok && olist.count != prev_cnt) {
            return fail_msg("OOM in JSON reload corrupted prior list") ? 0 : 1;
        }
        im_fallback_list_destroy(&olist);
        if (octx.live_blocks != 0u || octx.live_bytes != 0u) {
            return fail_msg("OOM in im_fallback_list_parse_json leaked memory") ? 0 : 1;
        }
    }
    for (int step = 0; step < 6; ++step) {
        test_alloc_ctx octx = { 0u, 0u, -1 };
        im_allocator oalloc = make_alloc(&octx);
        im_font_fallback ofb;
        im_font_fallback_init(&ofb, oalloc);
        if (!im_font_fallback_add(&ofb, 0u, "Lato", &f_lato)) {
            return fail_msg("OOM fontset seed add failed") ? 0 : 1;
        }
        octx.fail_after = step;
        bool ok = im_font_fallback_build_from_fontset(&ofb, oalloc, &l_cas, &fs, 400u, IM_FONT_STRETCH_NORMAL, IM_FONT_SLOPE_NORMAL);
        octx.fail_after = -1;
        if (!ok && (ofb.count != 1u || ofb.entries[0].font != &f_lato)) {
            return fail_msg("OOM in build_from_fontset corrupted populated prior chain") ? 0 : 1;
        }
        im_font_fallback_destroy(&ofb);
        if (octx.live_blocks != 0u || octx.live_bytes != 0u) {
            return fail_msg("OOM in im_font_fallback_build_from_fontset leaked memory") ? 0 : 1;
        }
    }
    {
        test_alloc_ctx ectx = { 0u, 0u, -1 };
        im_allocator ealloc = make_alloc(&ectx);
        im_paragraph pe;
        erun.byte_end = (uint32_t)calc_len;
        if (!im_paragraph_build(&pe, ealloc, calc_str, calc_len, &erun, 1u, &pstyle)) {
            return fail_msg("OOM edit seed build failed") ? 0 : 1;
        }
        uint32_t orig_gc = pe.glyph_count;
        ectx.fail_after = 0;
        if (im_paragraph_edit(&pe, 1u, 1u, "xyz", 3u, NULL, 0u)) {
            return fail_msg("expected OOM edit failure") ? 0 : 1;
        }
        ectx.fail_after = -1;
        if (pe.glyph_count != orig_gc || !im_paragraph_draw(&s_lay, ealloc, &pe, 0, 0)) {
            return fail_msg("OOM edit corrupted original paragraph") ? 0 : 1;
        }
        im_paragraph_destroy(&pe);
        if (ectx.live_blocks != 0u || ectx.live_bytes != 0u) {
            return fail_msg("OOM in im_paragraph_edit leaked memory") ? 0 : 1;
        }
    }

    /* 8. Windows Tier-0 host font loader (override_dir with real font, corrupt font, reparse symlink + bundled_fs). */
    if (override_dir_utf8 && override_dir_utf8[0] != '\0') {
        wchar_t *wdir = im_wide(override_dir_utf8);
        if (!wdir) return fail_msg("override_dir UTF-8 conversion failed") ? 0 : 1;

        static const char k_host_json[] =
            "{\"version\":1,\"default\":[\"MissingHost\",\"Cascadia Code\",\"Lato\"]}";
        im_win_font_fallback_store store = {0};
        im_font_fallback hchain;
        im_font_fallback_init(&hchain, alloc);
        bool hok = im_win_fonts_load_fallback(&store, &hchain, &alloc, k_host_json, sizeof(k_host_json) - 1u, wdir, &fs);
        im_free(wdir);
        if (!hok) {
            return fail_msg("im_win_fonts_load_fallback failed") ? 0 : 1;
        }
        /* Cascadia Code is in override_dir (Regular must beat 00_Bold via WWS); Lato is only in bundled_fs. */
        if (hchain.count != 2u ||
            !cstr_eq(hchain.entries[0].family, "Cascadia Code") ||
            hchain.entries[0].font->face_id != f_cas.face_id ||
            !cstr_eq(hchain.entries[1].family, "Lato") ||
            hchain.entries[1].font->face_id != f_lato.face_id ||
            store.count < 1u) {
            return fail_msg("host loader did not pick Regular over Bold or apply host->bundled precedence") ? 0 : 1;
        }
        /* Populated host-loader OOM rollback across EVERY allocation stage (JSON parse, slots, host file
           buffers, store->buffers, and chain build) with lifetime-safe allocator & exact zero-leak check. */
        uint32_t prev_sc = store.count;
        uint32_t prev_cc = hchain.count;
        uint64_t prev_fid0 = hchain.entries[0].font->face_id;
        wchar_t *wdir2 = im_wide(override_dir_utf8);
        if (!wdir2) return fail_msg("wdir2 alloc") ? 0 : 1;
        test_alloc_ctx hoctx = { 0u, 0u, -1 };
        im_allocator hoalloc = make_alloc(&hoctx);
        int fail_count = 0;
        bool reached_success = false;
        for (int step = 0; step < 32; ++step) {
            hoctx.fail_after = step;
            bool hok2 = im_win_fonts_load_fallback(&store, &hchain, &hoalloc, k_host_json, sizeof(k_host_json) - 1u, wdir2, &fs);
            hoctx.fail_after = -1;
            if (!hok2) {
                ++fail_count;
                if (store.count != prev_sc || hchain.count != prev_cc || hchain.entries[0].font->face_id != prev_fid0) {
                    im_free(wdir2);
                    return fail_msg("OOM host reload corrupted prior store/chain") ? 0 : 1;
                }
                if (hoctx.live_blocks != 0u || hoctx.live_bytes != 0u) {
                    im_free(wdir2);
                    return fail_msg("OOM host reload leaked allocator memory") ? 0 : 1;
                }
            } else {
                reached_success = true;
                break;
            }
        }
        im_free(wdir2);
        if (!reached_success || fail_count < 6) {
            return fail_msg("host loader OOM sweep did not cover all host+chain allocation stages") ? 0 : 1;
        }
        im_font_fallback_destroy(&hchain);
        im_win_font_fallback_store_destroy(&store);
        if (hoctx.live_blocks != 0u || hoctx.live_bytes != 0u) {
            return fail_msg("host loader successful replacement leaked allocator memory on destroy") ? 0 : 1;
        }
    }

    im_free(pix_lay);
    im_free(pix_ref);
    im_free(box0);
    im_free(box1);
    im_free(box6);
    im_font_fallback_destroy(&fb_calc);
    im_font_fallback_destroy(&fb_cas);
    im_fallback_list_destroy(&l_cas);
    im_fallback_list_destroy(&list);
    im_fontset_destroy(&fs);
    free_file_bytes(&b_json);
    free_file_bytes(&b_sel);
    free_file_bytes(&b_lato);
    free_file_bytes(&b_lib);
    free_file_bytes(&b_cas);
    im_text_free(&p_json);
    im_text_free(&p_sel);
    im_text_free(&p_lato);
    im_text_free(&p_lib);
    im_text_free(&p_cas);

    if (actx.live_blocks != 0u || actx.live_bytes != 0u) {
        return fail_msg("allocator leak detected at end of self-test") ? 0 : 1;
    }

    im_print("ok\n");
    return 0;
}

/* ---------------- --dump-runs mode for DirectWrite comparison ---------------- */

static int run_dump_runs(const char *json_path, const char *primary_path,
                         const char *f1_path, const char *f2_path, const char *utf8_hex) {
    test_alloc_ctx actx = { 0u, 0u, -1 };
    im_allocator alloc = make_alloc(&actx);
    test_bytes b_json, b_prim, b_f1, b_f2;
    if (!read_file_bytes(json_path, &b_json) ||
        !read_file_bytes(primary_path, &b_prim) ||
        !read_file_bytes(f1_path, &b_f1) ||
        !read_file_bytes(f2_path, &b_f2)) {
        return 2;
    }
    im_font f_prim;
    if (!im_font_init(&f_prim, b_prim.data, b_prim.size)) return 3;

    im_fontset fs;
    im_fontset_init(&fs, alloc);
    im_fontset_add_memory(&fs, b_f1.data, b_f1.size, 1u);
    im_fontset_add_memory(&fs, b_f2.data, b_f2.size, 2u);

    im_fallback_list list;
    im_fallback_list_init(&list, alloc);
    if (!im_fallback_list_parse_json(&list, alloc, (const char *)b_json.data, b_json.size)) return 4;

    im_font_fallback fb;
    im_font_fallback_init(&fb, alloc);
    if (!im_font_fallback_build_from_fontset(&fb, alloc, &list, &fs, 400u, IM_FONT_STRETCH_NORMAL, IM_FONT_SLOPE_NORMAL)) {
        return 5;
    }

    uint8_t *utf8 = NULL;
    size_t utf8_len = 0u;
    if (!decode_hex_arg(utf8_hex, &utf8, &utf8_len)) return 6;

    im_fallback_run *runs = NULL;
    uint32_t rcount = 0u;
    if (!im_fallback_split_runs(&f_prim, &fb, (const char *)utf8, utf8_len, alloc, &runs, &rcount)) return 7;

    im_font_face_info prim_info;
    im_fontset_inspect_face(b_prim.data, b_prim.size, 0u, &prim_info);

    im_text out = {0};
    for (uint32_t i = 0; i < rcount; ++i) {
        write_u32(&out, runs[i].byte_start);
        im_add_bytes(&out, " ", 1u);
        write_u32(&out, runs[i].byte_end);
        im_add_bytes(&out, " ", 1u);
        uint16_t rw = 0u; uint8_t rst = 0u; uint32_t rsl = 0u;
        char fname_buf[64] = "MISSING";
        const char *fname = fname_buf;
        if (runs[i].font == &f_prim) {
            rw = prim_info.weight; rst = prim_info.stretch; rsl = (uint32_t)prim_info.slope;
            fname = prim_info.family;
        } else if (runs[i].font != NULL) {
            im_font_face_info fi_cur;
            if (im_fontset_inspect_face(runs[i].font->data, runs[i].font->size, 0u, &fi_cur)) {
                rw = fi_cur.weight; rst = fi_cur.stretch; rsl = (uint32_t)fi_cur.slope;
                for (size_t k = 0; k < sizeof(fname_buf); ++k) fname_buf[k] = fi_cur.family[k];
            } else {
                fname = "UNKNOWN";
            }
        }
        write_u32(&out, rw);
        im_add_bytes(&out, " ", 1u);
        write_u32(&out, rst);
        im_add_bytes(&out, " ", 1u);
        write_u32(&out, rsl);
        im_add_bytes(&out, " ", 1u);
        im_add_bytes(&out, fname, cstr_len(fname));
        im_add_bytes(&out, " ", 1u);
        const char *sn = im_unicode_script_name(runs[i].script);
        im_add_bytes(&out, sn ? sn : "Unknown", cstr_len(sn ? sn : "Unknown"));
        im_add_bytes(&out, " ", 1u);
        write_hex(&out, runs[i].first_missing_cp);
        im_add_bytes(&out, "\n", 1u);
    }
    if (out.data) im_print(out.data);

    im_text_free(&out);
    if (runs) alloc.free(alloc.ctx, runs, (size_t)rcount * sizeof(im_fallback_run));
    im_free(utf8);
    im_font_fallback_destroy(&fb);
    im_fallback_list_destroy(&list);
    im_fontset_destroy(&fs);
    free_file_bytes(&b_json);
    free_file_bytes(&b_prim);
    free_file_bytes(&b_f1);
    free_file_bytes(&b_f2);
    return 0;
}

static int run_check_reparse_dir(const char *junction_dir_utf8) {
    test_alloc_ctx actx = { 0u, 0u, -1 };
    im_allocator alloc = make_alloc(&actx);
    wchar_t *wdir = im_wide(junction_dir_utf8);
    if (!wdir) return 2;
    static const char k_j[] = "{\"version\":1,\"default\":[\"Lato\",\"Cascadia Code\"]}";
    im_win_font_fallback_store store = {0};
    im_font_fallback chain;
    im_font_fallback_init(&chain, alloc);
    bool ok = im_win_fonts_load_fallback(&store, &chain, &alloc, k_j, sizeof(k_j) - 1u, wdir, NULL);
    im_free(wdir);
    if (!ok || store.count != 0u || chain.count != 0u) {
        im_font_fallback_destroy(&chain);
        im_win_font_fallback_store_destroy(&store);
        return fail_msg("junction override_dir was NOT refused") ? 0 : 1;
    }
    im_font_fallback_destroy(&chain);
    im_win_font_fallback_store_destroy(&store);
    im_print("reparse_refused_ok\n");
    return 0;
}

static int run_dump_system_runs(const char *json_path, const char *utf8_hex) {
    test_alloc_ctx actx = { 0u, 0u, -1 };
    im_allocator alloc = make_alloc(&actx);
    test_bytes b_json;
    if (!read_file_bytes(json_path, &b_json)) return 2;
    im_win_font_buffer prim_buf = { NULL, 0u, 0u };
    if (!im_win_fonts_find_family("Segoe UI", &prim_buf)) {
        free_file_bytes(&b_json);
        return 3;
    }
    im_font f_prim;
    if (!im_font_init_face(&f_prim, prim_buf.data, prim_buf.size, prim_buf.face_index)) {
        im_win_font_buffer_free(&prim_buf);
        free_file_bytes(&b_json);
        return 4;
    }
    im_win_font_fallback_store store = {0};
    im_font_fallback fb;
    im_font_fallback_init(&fb, alloc);
    if (!im_win_fonts_load_fallback(&store, &fb, &alloc, (const char *)b_json.data, b_json.size, NULL, NULL)) {
        im_win_font_buffer_free(&prim_buf);
        free_file_bytes(&b_json);
        return 5;
    }
    uint8_t *utf8 = NULL;
    size_t utf8_len = 0u;
    if (!decode_hex_arg(utf8_hex, &utf8, &utf8_len)) return 6;
    im_fallback_run *runs = NULL;
    uint32_t rcount = 0u;
    if (!im_fallback_split_runs(&f_prim, &fb, (const char *)utf8, utf8_len, alloc, &runs, &rcount)) return 7;
    im_font_face_info prim_info;
    im_fontset_inspect_face(prim_buf.data, prim_buf.size, prim_buf.face_index, &prim_info);
    im_text out = {0};
    for (uint32_t i = 0; i < rcount; ++i) {
        write_u32(&out, runs[i].byte_start);
        im_add_bytes(&out, " ", 1u);
        write_u32(&out, runs[i].byte_end);
        im_add_bytes(&out, " ", 1u);
        uint16_t rw = 0u; uint8_t rst = 0u; uint32_t rsl = 0u;
        char fname_buf[64] = "MISSING";
        const char *fname = fname_buf;
        if (runs[i].font == &f_prim) {
            rw = prim_info.weight; rst = prim_info.stretch; rsl = (uint32_t)prim_info.slope;
            fname = prim_info.family;
        } else if (runs[i].font != NULL) {
            bool matched_face = false;
            uint32_t nf = im_fontset_face_count(runs[i].font->data, runs[i].font->size);
            for (uint32_t fi = 0u; fi < nf; ++fi) {
                im_font probe;
                if (im_font_init_face(&probe, runs[i].font->data, runs[i].font->size, fi) &&
                    probe.face_id == runs[i].font->face_id) {
                    im_font_face_info fi_cur;
                    if (im_fontset_inspect_face(runs[i].font->data, runs[i].font->size, fi, &fi_cur)) {
                        rw = fi_cur.weight; rst = fi_cur.stretch; rsl = (uint32_t)fi_cur.slope;
                        for (size_t k = 0; k < sizeof(fname_buf); ++k) fname_buf[k] = fi_cur.family[k];
                        matched_face = true;
                    }
                    break;
                }
            }
            if (!matched_face) fname = "UNKNOWN";
        }
        write_u32(&out, rw);
        im_add_bytes(&out, " ", 1u);
        write_u32(&out, rst);
        im_add_bytes(&out, " ", 1u);
        write_u32(&out, rsl);
        im_add_bytes(&out, " ", 1u);
        im_add_bytes(&out, fname, cstr_len(fname));
        im_add_bytes(&out, "\n", 1u);
    }
    if (out.data) im_print(out.data);
    im_text_free(&out);
    if (runs) alloc.free(alloc.ctx, runs, (size_t)rcount * sizeof(im_fallback_run));
    im_free(utf8);
    im_font_fallback_destroy(&fb);
    im_win_font_fallback_store_destroy(&store);
    im_win_font_buffer_free(&prim_buf);
    free_file_bytes(&b_json);
    return 0;
}

int im_main(void) {
    int argc = 0;
    char **argv = im_args(&argc);
    if (!argv) return 2;
    if (argc >= 3 && cstr_eq(argv[1], "--self-test")) {
        const char *ov = (argc >= 4) ? argv[3] : NULL;
        int rc = run_self_test(argv[2], ov);
        im_args_free(argv);
        return rc;
    }
    if (argc >= 3 && cstr_eq(argv[1], "--check-reparse-dir")) {
        int rc = run_check_reparse_dir(argv[2]);
        im_args_free(argv);
        return rc;
    }
    if (argc >= 4 && cstr_eq(argv[1], "--dump-system-runs")) {
        int rc = run_dump_system_runs(argv[2], argv[3]);
        im_args_free(argv);
        return rc;
    }
    if (argc >= 7 && cstr_eq(argv[1], "--dump-runs")) {
        int rc = run_dump_runs(argv[2], argv[3], argv[4], argv[5], argv[6]);
        im_args_free(argv);
        return rc;
    }
    im_print("usage: test-fallback --self-test <fonts_dir> [override_dir] | --dump-runs <json> <prim> <f1> <f2> <hex>\n");
    im_args_free(argv);
    return 2;
}
