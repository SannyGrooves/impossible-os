/* Tier-0 freestanding verification fixture for ui/icon.{h,c}, ui/icon_data.{h,c}, and template icon consumers. */
#include <impossible/base.h>
#include <windows.h>
#include "accent.h"
#include "icon.h"
#include "layout.h"
#include "resources.h"
#include "states.h"
#include "template_data.h"
#include "tree.h"

#define FX(n) ((im_fixed)((int64_t)(n) * IM_ONE))

static int g_failures = 0;

static void write_str(DWORD handle_id, const char *s) {
    HANDLE h = GetStdHandle(handle_id);
    DWORD len = 0;
    while (s[len]) len++;
    DWORD written = 0;
    WriteFile(h, s, len, &written, NULL);
}

static void write_i64(DWORD handle_id, int64_t v) {
    char buf[32];
    int n = 0;
    uint64_t u;
    if (v < 0) {
        write_str(handle_id, "-");
        u = (uint64_t)(-(v + 1)) + 1u;
    } else {
        u = (uint64_t)v;
    }
    if (u == 0) {
        buf[n++] = '0';
    } else {
        while (u > 0) {
            buf[n++] = (char)('0' + (u % 10u));
            u /= 10u;
        }
    }
    char out[32];
    for (int i = 0; i < n; i++) out[i] = buf[n - 1 - i];
    out[n] = 0;
    write_str(handle_id, out);
}

#define CHECK(cond, msg) do { \
    if (!(cond)) { \
        write_str(STD_ERROR_HANDLE, "FAIL: " msg "\n"); \
        g_failures++; \
    } \
} while (0)

typedef struct heap_ctx {
    HANDLE heap;
    int fail_at_call; /* >= 0: fail the Nth allocation (0-based) */
    int call_count;
    int live_allocs;
    size_t live_bytes;
} heap_ctx;

static void *h_alloc(void *vctx, size_t size) {
    heap_ctx *c = (heap_ctx *)vctx;
    int idx = c->call_count++;
    if (c->fail_at_call >= 0 && idx == c->fail_at_call) return NULL;
    void *p = HeapAlloc(c->heap, 0, size ? size : 1);
    if (p) {
        c->live_allocs++;
        c->live_bytes += size;
    }
    return p;
}

static void *h_realloc(void *vctx, void *ptr, size_t old_size, size_t new_size) {
    heap_ctx *c = (heap_ctx *)vctx;
    int idx = c->call_count++;
    if (c->fail_at_call >= 0 && idx == c->fail_at_call) return NULL;
    void *p = ptr ? HeapReAlloc(c->heap, 0, ptr, new_size ? new_size : 1)
                  : HeapAlloc(c->heap, 0, new_size ? new_size : 1);
    if (p) {
        if (!ptr) c->live_allocs++;
        c->live_bytes = c->live_bytes - old_size + new_size;
    }
    return p;
}

static void h_free(void *vctx, void *ptr, size_t size) {
    heap_ctx *c = (heap_ctx *)vctx;
    if (ptr) {
        HeapFree(c->heap, 0, ptr);
        c->live_allocs--;
        if (c->live_bytes >= size) c->live_bytes -= size;
        else c->live_bytes = 0;
    }
}

static void fill_buf(uint32_t *buf, int n, uint32_t col) {
    for (int i = 0; i < n; i++) buf[i] = col;
}

static int count_changed(const uint32_t *buf, int n, uint32_t bg) {
    int c = 0;
    for (int i = 0; i < n; i++) {
        if (buf[i] != bg) c++;
    }
    return c;
}

static bool bufs_equal(const uint32_t *a, const uint32_t *b, int n) {
    for (int i = 0; i < n; i++) {
        if (a[i] != b[i]) return false;
    }
    return true;
}

static void test_codepoints_and_enums(void) {
    CHECK(IM_ICON_NONE == 0, "IM_ICON_NONE == 0");
    CHECK(IM_ICON_DISMISS == 1 && IM_ICON_CLEAR == 1, "IM_ICON_DISMISS == IM_ICON_CLEAR == 1");
    CHECK(IM_ICON_CHECKMARK == 2 && IM_ICON_CHECK_MARK == 2, "IM_ICON_CHECKMARK == IM_ICON_CHECK_MARK == 2");
    CHECK(IM_ICON_WINDOW_MAXIMIZE == 3, "IM_ICON_WINDOW_MAXIMIZE == 3");
    CHECK(IM_ICON_WINDOW_RESTORE == 4, "IM_ICON_WINDOW_RESTORE == 4");
    CHECK(IM_ICON_CANCEL != IM_ICON_DISMISS && IM_ICON_CANCEL > 4, "IM_ICON_CANCEL distinct from IM_ICON_DISMISS");
    CHECK(IM_ICON_COUNT == 205, "IM_ICON_COUNT == 205 (NONE + 204 glyphs)");
    CHECK(IM_ICON_CODEPOINT_COUNT == 217, "IM_ICON_CODEPOINT_COUNT == 217 (204 + 13 legacy aliases)");

    /* Every codepoint table entry must round-trip through binary search lookup (both public names). */
    for (uint32_t i = 0; i < IM_ICON_CODEPOINT_COUNT; i++) {
        uint32_t cp = im_icon_codepoints[i].codepoint;
        im_icon_id want = im_icon_codepoints[i].icon_id;
        im_icon_id got = im_icon_from_codepoint(cp);
        if (got != want || im_icon_lookup_codepoint(cp) != want) {
            CHECK(false, "codepoint lookup mismatch");
            break;
        }
        if (i > 0 && im_icon_codepoints[i - 1].codepoint >= cp) {
            CHECK(false, "codepoint table not strictly sorted");
            break;
        }
    }

    /* Spot-check key Segoe Fluent and legacy alias codepoints. */
    CHECK(im_icon_lookup_codepoint(0xE894u) == IM_ICON_DISMISS, "0xE894 -> IM_ICON_DISMISS");
    CHECK(im_icon_lookup_codepoint(0xE8BBu) == IM_ICON_CHROME_CLOSE, "0xE8BB -> IM_ICON_CHROME_CLOSE");
    CHECK(im_icon_lookup_codepoint(0xE73Eu) == IM_ICON_CHECKMARK, "0xE73E -> IM_ICON_CHECKMARK");
    CHECK(im_icon_lookup_codepoint(0xE001u) == IM_ICON_CHECKMARK, "legacy 0xE001 -> IM_ICON_CHECKMARK");
    CHECK(im_icon_lookup_codepoint(0xE922u) == IM_ICON_WINDOW_MAXIMIZE, "0xE922 -> IM_ICON_WINDOW_MAXIMIZE");
    CHECK(im_icon_lookup_codepoint(0xE923u) == IM_ICON_WINDOW_RESTORE, "0xE923 -> IM_ICON_WINDOW_RESTORE");
    CHECK(im_icon_lookup_codepoint(0xE711u) == IM_ICON_CANCEL, "0xE711 -> IM_ICON_CANCEL");
    CHECK(im_icon_lookup_codepoint(0xE10Au) == IM_ICON_CANCEL, "legacy 0xE10A -> IM_ICON_CANCEL");
    CHECK(im_icon_lookup_codepoint(0x0000u) == IM_ICON_NONE, "0x0000 -> IM_ICON_NONE");
    CHECK(im_icon_lookup_codepoint(0xFFFFu) == IM_ICON_NONE, "0xFFFF -> IM_ICON_NONE");
    CHECK(im_icon_lookup_codepoint(0xE999u) == IM_ICON_NONE, "unmapped PUA -> IM_ICON_NONE");

    /* Intrinsic sizes. */
    CHECK(im_icon_intrinsic_size(IM_ICON_WINDOW_MAXIMIZE) == FX(10), "maximize intrinsic == 10");
    CHECK(im_icon_intrinsic_size(IM_ICON_WINDOW_RESTORE) == FX(10), "restore intrinsic == 10");
    CHECK(im_icon_intrinsic_size(IM_ICON_CHECKMARK) == FX(16), "checkmark intrinsic == 16");
    CHECK(im_icon_intrinsic_size(IM_ICON_DISMISS) == FX(16), "dismiss intrinsic == 16");
}

static void test_unavailable_style_fallback(im_allocator alloc) {
    uint32_t reg16[16 * 16], alt16[16 * 16];
    uint32_t reg20[20 * 20], alt20[20 * 20];
    const uint32_t bg = 0x00243040u;
    const uint32_t fg = 0xFFE8EEF5u;
    const uint32_t acc = 0xFF0078D4u;

    int unavail_count = 0;
    for (int id = 1; id < (int)IM_ICON_COUNT; id++) {
        CHECK(im_icon_has_style((im_icon_id)id, IM_ICON_REGULAR), "every valid icon has REGULAR");
        for (int st = 1; st < 3; st++) {
            if (im_icon_has_style((im_icon_id)id, (im_icon_style)st)) continue;
            unavail_count++;
            /* 16 px grid */
            fill_buf(reg16, 16 * 16, bg);
            fill_buf(alt16, 16 * 16, bg);
            im_surface sr16 = { reg16, 16, 16, 16, {IM_DARK, {0}}, IM_ONE, NULL, NULL, NULL, false };
            im_surface sa16 = { alt16, 16, 16, 16, {IM_DARK, {0}}, IM_ONE, NULL, NULL, NULL, false };
            bool ok1 = im_icon_draw(&sr16, alloc, (im_icon_id)id, IM_ICON_REGULAR, (im_rect){0, 0, FX(16), FX(16)}, fg, acc, false);
            bool ok2 = im_icon_draw(&sa16, alloc, (im_icon_id)id, (im_icon_style)st, (im_rect){0, 0, FX(16), FX(16)}, fg, acc, false);
            if (!ok1 || !ok2 || !bufs_equal(reg16, alt16, 16 * 16)) {
                CHECK(false, "unavailable style did not fall back to REGULAR at 16px");
                return;
            }
            /* 20 px grid */
            fill_buf(reg20, 20 * 20, bg);
            fill_buf(alt20, 20 * 20, bg);
            im_surface sr20 = { reg20, 20, 20, 20, {IM_DARK, {0}}, IM_ONE, NULL, NULL, NULL, false };
            im_surface sa20 = { alt20, 20, 20, 20, {IM_DARK, {0}}, IM_ONE, NULL, NULL, NULL, false };
            bool ok3 = im_icon_draw(&sr20, alloc, (im_icon_id)id, IM_ICON_REGULAR, (im_rect){0, 0, FX(20), FX(20)}, fg, acc, false);
            bool ok4 = im_icon_draw(&sa20, alloc, (im_icon_id)id, (im_icon_style)st, (im_rect){0, 0, FX(20), FX(20)}, fg, acc, false);
            if (!ok3 || !ok4 || !bufs_equal(reg20, alt20, 20 * 20)) {
                CHECK(false, "unavailable style did not fall back to REGULAR at 20px");
                return;
            }
        }
    }
    CHECK(unavail_count == 202, "202 unavailable (icon, style) pairs (404 across 16/20 grids)");
}

static void test_dpi_grid_and_rectangular_slot(im_allocator alloc) {
    /* 16 DIPs at 125% == 20 dev px must pick the 20 px grid, identical to 20 DIPs at 100%. */
    uint32_t a[20 * 20], b[20 * 20], c16[16 * 16];
    const uint32_t bg = 0x00101820u;
    const uint32_t fg = 0xFFFFFFFFu;

    fill_buf(a, 20 * 20, bg);
    fill_buf(b, 20 * 20, bg);
    fill_buf(c16, 16 * 16, bg);

    im_surface sa = { a, 20, 20, 20, {IM_DARK, {0}}, (im_fixed)(IM_ONE * 5 / 4), NULL, NULL, NULL, false };
    im_surface sb = { b, 20, 20, 20, {IM_DARK, {0}}, IM_ONE, NULL, NULL, NULL, false };
    im_surface sc = { c16, 16, 16, 16, {IM_DARK, {0}}, IM_ONE, NULL, NULL, NULL, false };

    CHECK(im_icon_draw(&sa, alloc, IM_ICON_SETTINGS, IM_ICON_REGULAR, (im_rect){0, 0, FX(16), FX(16)}, fg, fg, false),
          "draw 16 DIP @ 125%");
    CHECK(im_icon_draw(&sb, alloc, IM_ICON_SETTINGS, IM_ICON_REGULAR, (im_rect){0, 0, FX(20), FX(20)}, fg, fg, false),
          "draw 20 DIP @ 100%");
    CHECK(im_icon_draw(&sc, alloc, IM_ICON_SETTINGS, IM_ICON_REGULAR, (im_rect){0, 0, FX(16), FX(16)}, fg, fg, false),
          "draw 16 DIP @ 100%");
    CHECK(count_changed(a, 20 * 20, bg) > 20, "16 DIP @ 125% drew pixels");
    CHECK(bufs_equal(a, b, 20 * 20), "16 DIP @ 125% picks 20px grid identically to 20 DIP @ 100%");

    /* Rectangular caption slot 46 x 32 DIPs: icon must be centered in a 32x32 square with 7px left/right margins. */
    uint32_t rect_buf[46 * 32];
    fill_buf(rect_buf, 46 * 32, bg);
    im_surface sr = { rect_buf, 46, 32, 46, {IM_DARK, {0}}, IM_ONE, NULL, NULL, NULL, false };
    CHECK(im_icon_draw(&sr, alloc, IM_ICON_WINDOW_MAXIMIZE, IM_ICON_REGULAR, (im_rect){0, 0, FX(46), FX(32)}, fg, fg, false),
          "draw maximize in 46x32 slot");
    int min_x = 46, max_x = -1, min_y = 32, max_y = -1;
    for (int y = 0; y < 32; y++) {
        for (int x = 0; x < 46; x++) {
            if (rect_buf[y * 46 + x] != bg) {
                if (x < min_x) min_x = x;
                if (x > max_x) max_x = x;
                if (y < min_y) min_y = y;
                if (y > max_y) max_y = y;
            }
        }
    }
    int left_margin = min_x;
    int right_margin = 45 - max_x;
    int top_margin = min_y;
    int bottom_margin = 31 - max_y;
    int ink_w = max_x - min_x + 1;
    int ink_h = max_y - min_y + 1;
    CHECK(min_x >= 7 && max_x <= 38, "maximize centered inside 32x32 inner square of 46x32");
    CHECK(left_margin - right_margin >= -1 && left_margin - right_margin <= 1, "maximize horizontal margins equal");
    CHECK(top_margin - bottom_margin >= -1 && top_margin - bottom_margin <= 1, "maximize vertical margins equal");
    CHECK(ink_w - ink_h >= -1 && ink_w - ink_h <= 1, "maximize preserves 1:1 aspect ratio");
}

static void test_rtl_mirroring(im_allocator alloc) {
    /* Directional glyphs must mirror horizontally in RTL. */
    static const im_icon_id dir_icons[] = {
        IM_ICON_BACK, IM_ICON_CHEVRON_LEFT, IM_ICON_CHEVRON_RIGHT, IM_ICON_UNDO, IM_ICON_REDO
    };
    /* Symmetric / non-directional glyphs must stay byte-identical in RTL. */
    static const im_icon_id sym_icons[] = {
        IM_ICON_HOME, IM_ICON_CHECKMARK, IM_ICON_CLOCK, IM_ICON_ADD, IM_ICON_SEARCH, IM_ICON_CANCEL
    };
    const uint32_t bg = 0x00101010u;
    const uint32_t fg = 0xFFFFFFFFu;
    uint32_t ltr[20 * 20], rtl[20 * 20];
    im_surface sl = { ltr, 20, 20, 20, {IM_DARK, {0}}, IM_ONE, NULL, NULL, NULL, false };
    im_surface sr = { rtl, 20, 20, 20, {IM_DARK, {0}}, IM_ONE, NULL, NULL, NULL, false };

    for (size_t i = 0; i < sizeof(dir_icons) / sizeof(dir_icons[0]); i++) {
        im_icon_id id = dir_icons[i];
        CHECK(im_icon_should_mirror(id), "directional icon should mirror in RTL");
        fill_buf(ltr, 20 * 20, bg);
        fill_buf(rtl, 20 * 20, bg);
        CHECK(im_icon_draw(&sl, alloc, id, IM_ICON_REGULAR, (im_rect){0, 0, FX(20), FX(20)}, fg, fg, false), "dir LTR");
        CHECK(im_icon_draw(&sr, alloc, id, IM_ICON_REGULAR, (im_rect){0, 0, FX(20), FX(20)}, fg, fg, true), "dir RTL");
        CHECK(!bufs_equal(ltr, rtl, 20 * 20), "directional icon differs between LTR and RTL");
        bool mirrored_ok = true;
        for (int y = 0; y < 20 && mirrored_ok; y++) {
            for (int x = 0; x < 20; x++) {
                if (ltr[y * 20 + x] != rtl[y * 20 + (19 - x)]) {
                    mirrored_ok = false;
                    break;
                }
            }
        }
        CHECK(mirrored_ok, "directional icon RTL is exact horizontal mirror of LTR");
    }

    for (size_t i = 0; i < sizeof(sym_icons) / sizeof(sym_icons[0]); i++) {
        im_icon_id id = sym_icons[i];
        CHECK(!im_icon_should_mirror(id), "symmetric/non-mirroring icon does not mirror in RTL");
        fill_buf(ltr, 20 * 20, bg);
        fill_buf(rtl, 20 * 20, bg);
        CHECK(im_icon_draw(&sl, alloc, id, IM_ICON_REGULAR, (im_rect){0, 0, FX(20), FX(20)}, fg, fg, false), "sym LTR");
        CHECK(im_icon_draw(&sr, alloc, id, IM_ICON_REGULAR, (im_rect){0, 0, FX(20), FX(20)}, fg, fg, true), "sym RTL");
        CHECK(bufs_equal(ltr, rtl, 20 * 20), "symmetric/non-mirroring icon identical in LTR and RTL");
    }
}

static void test_missing_and_empty(im_allocator alloc) {
    const uint32_t bg = 0x00222222u;
    uint32_t buf[20 * 20];
    im_surface s = { buf, 20, 20, 20, {IM_DARK, {0}}, IM_ONE, NULL, NULL, NULL, false };

    /* Exercise the public im_icon_draw NDEBUG build-mode switch directly. */
    fill_buf(buf, 20 * 20, bg);
    CHECK(im_icon_draw(&s, alloc, IM_ICON_NONE, IM_ICON_REGULAR, (im_rect){0, 0, FX(20), FX(20)},
                       0xFFFF00FFu, 0xFF0078D4u, false), "public im_icon_draw IM_ICON_NONE");
#ifdef NDEBUG
    CHECK(count_changed(buf, 20 * 20, bg) == 0, "public im_icon_draw release build draws 0 pixels on missing");
#else
    CHECK(count_changed(buf, 20 * 20, bg) > 20, "public im_icon_draw debug build draws box on missing");
#endif

    /* Debug missing box draws visible pixels via explicit flag. */
    fill_buf(buf, 20 * 20, bg);
    CHECK(im_icon_draw_ex(&s, alloc, IM_ICON_NONE, IM_ICON_REGULAR, (im_rect){0, 0, FX(20), FX(20)},
                          0xFFFF00FFu, 0xFF0078D4u, NULL, NULL, IM_ONE, IM_ONE, false, true), "debug missing IM_ICON_NONE");
    CHECK(count_changed(buf, 20 * 20, bg) > 20, "debug missing box paints visible pixels");

    fill_buf(buf, 20 * 20, bg);
    CHECK(im_icon_draw_ex(&s, alloc, (im_icon_id)9999, IM_ICON_REGULAR, (im_rect){0, 0, FX(20), FX(20)},
                          0xFFFF00FFu, 0xFF0078D4u, NULL, NULL, IM_ONE, IM_ONE, false, true), "debug missing invalid ID");
    CHECK(count_changed(buf, 20 * 20, bg) > 20, "debug missing invalid ID paints visible pixels");

    /* Release mode draws 0 pixels via explicit flag. */
    fill_buf(buf, 20 * 20, bg);
    CHECK(im_icon_draw_ex(&s, alloc, IM_ICON_NONE, IM_ICON_REGULAR, (im_rect){0, 0, FX(20), FX(20)},
                          0xFFFF00FFu, 0xFF0078D4u, NULL, NULL, IM_ONE, IM_ONE, false, false), "release missing IM_ICON_NONE");
    CHECK(count_changed(buf, 20 * 20, bg) == 0, "release missing draws 0 pixels");

    fill_buf(buf, 20 * 20, bg);
    CHECK(im_icon_draw_ex(&s, alloc, (im_icon_id)9999, IM_ICON_REGULAR, (im_rect){0, 0, FX(20), FX(20)},
                          0xFFFF00FFu, 0xFF0078D4u, NULL, NULL, IM_ONE, IM_ONE, false, false), "release missing invalid ID");
    CHECK(count_changed(buf, 20 * 20, bg) == 0, "release invalid ID draws 0 pixels");
}

static void test_opacity_rotation_bounds_and_stroke(im_allocator alloc) {
    /* 1. Group opacity on overlapping strokes (Add at 50% opacity): center intersection must match arm, not double-darken. */
    uint32_t add_buf[16 * 16];
    fill_buf(add_buf, 16 * 16, 0x00000000u);
    im_surface sadd = { add_buf, 16, 16, 16, {IM_DARK, {0}}, IM_ONE, NULL, NULL, NULL, false };
    CHECK(im_icon_draw_ex(&sadd, alloc, IM_ICON_ADD, IM_ICON_REGULAR, (im_rect){0, 0, FX(16), FX(16)},
                          0xFFFFFFFFu, 0xFF0078D4u, NULL, NULL, IM_ONE / 2, IM_ONE, false, false),
          "draw Add at 50% opacity");
    uint32_t arm_r = (add_buf[4 * 16 + 7] >> 16) & 0xFFu;
    uint32_t cross_r = (add_buf[7 * 16 + 7] >> 16) & 0xFFu;
    CHECK(arm_r >= 120u && arm_r <= 136u, "Add arm at 50% opacity has ~128 brightness");
    CHECK(cross_r >= arm_r - 2u && cross_r <= arm_r + 2u, "Add crossing intersection matches arm (no double opacity)");

    /* 2. Pure 45-degree rotation of 16-DIP icon at 100% scale keeps 16px grid (not bumped to 20px by Manhattan norm). */
    im_transform rot45 = im_transform_rotate_at(FX(45), FX(16), FX(16));
    CHECK(im_icon_select_grid((im_rect){FX(8), FX(8), FX(24), FX(24)}, &rot45, IM_ONE) == 16,
          "16-DIP rotated 45 deg at 100% selects 16px optical grid");
    CHECK(im_icon_select_grid((im_rect){0, 0, FX(16), FX(16)}, NULL, (im_fixed)(IM_ONE * 5 / 4)) == 20,
          "16-DIP at 125% selects 20px optical grid");
    uint32_t rot_buf[32 * 32];
    fill_buf(rot_buf, 32 * 32, 0x00101010u);
    im_surface srot = { rot_buf, 32, 32, 32, {IM_DARK, {0}}, IM_ONE, NULL, &rot45, NULL, false };
    CHECK(im_icon_draw(&srot, alloc, IM_ICON_SETTINGS, IM_ICON_REGULAR, (im_rect){FX(8), FX(8), FX(24), FX(24)},
                       0xFFFFFFFFu, 0xFF0078D4u, false), "draw 16-DIP rotated 45 deg");
    CHECK(count_changed(rot_buf, 32 * 32, 0x00101010u) > 20, "rotated 16-DIP icon paints visible pixels");

    /* 3. Wide valid im_fixed endpoints spanning 40,000 DIPs positioned so the center bar of Add crosses (0..20, 0..20)
          must not overflow int32_t and must actually paint visible pixels (not return early as empty). */
    uint32_t wide_buf[20 * 20];
    fill_buf(wide_buf, 20 * 20, 0x00101010u);
    im_surface swide = { wide_buf, 20, 20, 20, {IM_DARK, {0}}, IM_ONE, NULL, NULL, NULL, false };
    CHECK(im_icon_draw(&swide, alloc, IM_ICON_ADD, IM_ICON_REGULAR,
                       (im_rect){FX(-18740), FX(-18740), FX(21260), FX(21260)},
                       0xFFFFFFFFu, 0xFF0078D4u, false), "wide 40000-DIP bounds draw without overflow");
    CHECK(count_changed(wide_buf, 20 * 20, 0x00101010u) > 100,
          "wide 40000-DIP bounds paints visible center pixels into viewport");

    /* 4. StrokeThickness scaling on stroke-only icon Path.Data visibly widens stroke, AND contrasting Fill + Stroke
          on a fill-only glyph (PlaySolid) preserves BOTH filled interior and stroked outline. */
    uint32_t st1[20 * 20], st2[20 * 20];
    fill_buf(st1, 20 * 20, 0x00101010u);
    fill_buf(st2, 20 * 20, 0x00101010u);
    im_surface s1 = { st1, 20, 20, 20, {IM_DARK, {0}}, IM_ONE, NULL, NULL, NULL, false };
    im_surface s2 = { st2, 20, 20, 20, {IM_DARK, {0}}, IM_ONE, NULL, NULL, NULL, false };
    CHECK(im_icon_draw_ex(&s1, alloc, IM_ICON_WINDOW_MAXIMIZE, IM_ICON_REGULAR, (im_rect){0, 0, FX(20), FX(20)},
                          0xFFFFFFFFu, 0xFF0078D4u, NULL, NULL, IM_ONE, IM_ONE, false, false), "stroke scale 1");
    CHECK(im_icon_draw_ex(&s2, alloc, IM_ICON_WINDOW_MAXIMIZE, IM_ICON_REGULAR, (im_rect){0, 0, FX(20), FX(20)},
                          0xFFFFFFFFu, 0xFF0078D4u, NULL, NULL, IM_ONE, FX(2), false, false), "stroke scale 2");
    CHECK(count_changed(st2, 20 * 20, 0x00101010u) > count_changed(st1, 20 * 20, 0x00101010u),
          "doubling stroke_scale widens rendered icon stroke");

    {
        im_palette pal = { .theme = IM_DARK };
        im_accent_fill_palette(&pal, 0xFF0078D4u);
        im_tree tree;
        CHECK(im_tree_init(&tree, alloc), "playsolid tree init");
        im_node *p = im_tree_create_node(&tree, IM_ELEM_PATH, "play");
        p->path_icon_id = IM_ICON_PLAY_SOLID;
        p->path_has_fill = true;
        p->path_fill_brush = IM_BRUSH_COUNT;
        p->path_fill_argb = 0xFFFF0000u;
        p->path_has_stroke = true;
        p->path_eff_has_stroke = true;
        p->path_stroke_brush = IM_BRUSH_COUNT;
        p->path_stroke_argb = 0xFF0000FFu;
        p->path_stroke_thickness = FX(2);
        p->path_eff_stroke_thickness = FX(2);
        p->width = FX(20);
        p->height = FX(20);
        im_layout_measure(&tree, p, (im_size){FX(20), FX(20)}, IM_ONE);
        im_layout_arrange(&tree, p, (im_rect){0, 0, FX(20), FX(20)}, IM_ONE);
        im_state_machine sm;
        im_states_init(&sm, IM_TEMPLATE_BUTTON, &pal);
        uint32_t ps_buf[20 * 20];
        fill_buf(ps_buf, 20 * 20, 0x00101010u);
        im_surface sps = { ps_buf, 20, 20, 20, pal, IM_ONE, NULL, NULL, NULL, false };
        CHECK(im_states_draw_path_node(&sm, p, &sps, alloc, NULL, 0), "draw PlaySolid with Fill+Stroke");
        int red_px = 0, blue_px = 0;
        for (int i = 0; i < 20 * 20; i++) {
            uint32_t r = (ps_buf[i] >> 16) & 0xFFu;
            uint32_t b = ps_buf[i] & 0xFFu;
            if (r > 200u && b < 40u) red_px++;
            if (b > 200u && r < 40u) blue_px++;
        }
        CHECK(red_px > 10 && blue_px > 10, "PlaySolid with Fill=Red and Stroke=Blue shows both red fill and blue outline");

        /* Atomic OOM check on Fill+Stroke: failing ANY allocation index k (including late outline strokes)
           must return false, leave destination pixels byte-for-byte untouched, and leak 0 allocations. */
        HANDLE heap = GetProcessHeap();
        heap_ctx probe_hc = { heap, -1, 0, 0, 0 };
        im_allocator probe_a = { h_alloc, h_realloc, h_free, &probe_hc };
        uint32_t oom_buf[20 * 20], oom_ref[20 * 20];
        fill_buf(oom_ref, 20 * 20, 0x00101010u);
        fill_buf(oom_buf, 20 * 20, 0x00101010u);
        im_surface soom = { oom_buf, 20, 20, 20, pal, IM_ONE, NULL, NULL, NULL, false };
        CHECK(im_states_draw_path_node(&sm, p, &soom, probe_a, NULL, 0), "PlaySolid Fill+Stroke OOM probe");
        int n_allocs = probe_hc.call_count;
        CHECK(n_allocs >= 6 && probe_hc.live_allocs == 0, "PlaySolid Fill+Stroke performs >=6 allocs with 0 leaks");
        for (int k = 0; k < n_allocs; k++) {
            heap_ctx fhc = { heap, k, 0, 0, 0 };
            im_allocator fa = { h_alloc, h_realloc, h_free, &fhc };
            fill_buf(oom_buf, 20 * 20, 0x00101010u);
            if (im_states_draw_path_node(&sm, p, &soom, fa, NULL, 0) ||
                !bufs_equal(oom_buf, oom_ref, 20 * 20) || fhc.live_allocs != 0) {
                CHECK(false, "PlaySolid Fill+Stroke OOM modified destination or leaked memory");
                break;
            }
        }
        im_tree_destroy(&tree);
    }
}

static void test_oom_atomic(HANDLE heap) {
    const uint32_t bg = 0x001A2B3Cu;
    uint32_t buf[20 * 20];
    uint32_t ref[20 * 20];
    fill_buf(ref, 20 * 20, bg);

    /* Probe total allocation count on a multi-command knocked-out glyph (IM_ICON_ADD_FRIEND or IM_ICON_BELL_OFF or IM_ICON_SETTINGS). */
    heap_ctx probe = { heap, -1, 0, 0, 0 };
    im_allocator pa = { h_alloc, h_realloc, h_free, &probe };
    fill_buf(buf, 20 * 20, bg);
    im_surface sp = { buf, 20, 20, 20, {IM_DARK, {0}}, IM_ONE, NULL, NULL, NULL, false };
    CHECK(im_icon_draw(&sp, pa, IM_ICON_SETTINGS, IM_ICON_ACCENT, (im_rect){0, 0, FX(20), FX(20)},
                       0xFFFFFFFFu, 0xFF0078D4u, false), "OOM probe draw succeeds");
    int total_allocs = probe.call_count;
    CHECK(total_allocs >= 4, "multi-layer icon performs multiple allocations");
    CHECK(probe.live_allocs == 0 && probe.live_bytes == 0, "probe leaked 0 allocations");

    /* Fail every single allocation index k in [0, total_allocs) and verify destination untouched + 0 leaks. */
    for (int k = 0; k < total_allocs; k++) {
        heap_ctx hc = { heap, k, 0, 0, 0 };
        im_allocator a = { h_alloc, h_realloc, h_free, &hc };
        fill_buf(buf, 20 * 20, bg);
        im_surface s = { buf, 20, 20, 20, {IM_DARK, {0}}, IM_ONE, NULL, NULL, NULL, false };
        bool ok = im_icon_draw(&s, a, IM_ICON_SETTINGS, IM_ICON_ACCENT, (im_rect){0, 0, FX(20), FX(20)},
                               0xFFFFFFFFu, 0xFF0078D4u, false);
        if (ok || !bufs_equal(buf, ref, 20 * 20) || hc.live_allocs != 0 || hc.live_bytes != 0) {
            CHECK(false, "OOM failure touched surface or leaked memory");
            return;
        }
    }

    /* Retry with healthy allocator must succeed. */
    heap_ctx retry = { heap, -1, 0, 0, 0 };
    im_allocator ra = { h_alloc, h_realloc, h_free, &retry };
    fill_buf(buf, 20 * 20, bg);
    im_surface sr = { buf, 20, 20, 20, {IM_DARK, {0}}, IM_ONE, NULL, NULL, NULL, false };
    CHECK(im_icon_draw(&sr, ra, IM_ICON_SETTINGS, IM_ICON_ACCENT, (im_rect){0, 0, FX(20), FX(20)},
                       0xFFFFFFFFu, 0xFF0078D4u, false), "retry after OOM succeeds");
    CHECK(count_changed(buf, 20 * 20, bg) > 20, "retry after OOM draws icon");
    CHECK(retry.live_allocs == 0 && retry.live_bytes == 0, "retry leaked 0 allocations");
}

static void test_template_consumers_and_inherited_rtl(im_allocator alloc) {
    im_palette pal = { .theme = IM_DARK };
    im_accent_fill_palette(&pal, 0xFF0078D4u);

    /* 1. ListViewItem MultiSelectCheck (FontIcon with IM_ICON_CHECKMARK):
          Collapsed -> 0 px; MultiSelectEnabled -> non-zero px; collapsed again -> 0 px;
          two distinct foreground states -> distinct non-zero pixels. */
    {
        im_tree tree;
        CHECK(im_tree_init(&tree, alloc), "lvi tree init");
        im_node *root = im_tree_instantiate_template(&tree, &pal, IM_TEMPLATE_LIST_VIEW_ITEM_EXPANDED, "root");
        CHECK(root != NULL, "instantiate ListViewItemExpanded");
        im_node *check = im_tree_find_by_name(root, "MultiSelectCheck");
        CHECK(check != NULL && check->kind == IM_ELEM_FONT_ICON && check->path_icon_id == IM_ICON_CHECKMARK,
              "MultiSelectCheck is FontIcon with IM_ICON_CHECKMARK");

        im_state_machine sm;
        im_states_init(&sm, IM_TEMPLATE_LIST_VIEW_ITEM_EXPANDED, &pal);
        im_states_set_resource_context(&sm, root, &pal);
        CHECK(im_resources_set_brush_override_by_name(&tree, root, IM_REQ_THEME_DARK,
                                                      "ListViewItemForegroundSelectedPressed", 0xFF33AAFFu),
              "override ListViewItemForegroundSelectedPressed");

        uint32_t buf1[200 * 48], buf2[200 * 48], buf3[200 * 48], buf4[200 * 48], buf5[200 * 48], buf6[200 * 48];
        const uint32_t bg = 0x00181818u;

        /* State A: initial (MultiSelectDisabled -> MultiSelectCheck is Collapsed) */
        im_states_apply_to_tree(&sm, root, 0);
        im_layout_measure(&tree, root, (im_size){FX(200), FX(48)}, IM_ONE);
        im_layout_arrange(&tree, root, (im_rect){0, 0, FX(200), FX(48)}, IM_ONE);
        fill_buf(buf1, 200 * 48, bg);
        im_surface s1 = { buf1, 200, 48, 200, pal, IM_ONE, NULL, NULL, NULL, false };
        CHECK(im_states_draw_tree(&sm, root, &s1, alloc, 0), "draw lvi collapsed");
        CHECK(count_changed(buf1, 200 * 48, bg) == 0, "MultiSelectCheck collapsed draws 0 pixels");

        /* State B: MultiSelectEnabled + Selected (Visible, Opacity=1) */
        im_states_go_to(&sm, "MultiSelectEnabled", 10);
        im_states_go_to(&sm, "Selected", 10);
        im_states_apply_to_tree(&sm, root, 1000);
        im_layout_measure(&tree, root, (im_size){FX(200), FX(48)}, IM_ONE);
        im_layout_arrange(&tree, root, (im_rect){0, 0, FX(200), FX(48)}, IM_ONE);
        fill_buf(buf2, 200 * 48, bg);
        im_surface s2 = { buf2, 200, 48, 200, pal, IM_ONE, NULL, NULL, NULL, false };
        CHECK(im_states_draw_tree(&sm, root, &s2, alloc, 1000), "draw lvi selected");
        CHECK(count_changed(buf2, 200 * 48, bg) > 10, "MultiSelectCheck visible draws pixels");

        /* State C: PressedSelected (overridden foreground 0xFF33AAFFu -> blue-dominant pixels) */
        im_states_go_to(&sm, "PressedSelected", 1010);
        im_states_apply_to_tree(&sm, root, 2000);
        im_layout_measure(&tree, root, (im_size){FX(200), FX(48)}, IM_ONE);
        im_layout_arrange(&tree, root, (im_rect){0, 0, FX(200), FX(48)}, IM_ONE);
        fill_buf(buf3, 200 * 48, bg);
        im_surface s3 = { buf3, 200, 48, 200, pal, IM_ONE, NULL, NULL, NULL, false };
        CHECK(im_states_draw_tree(&sm, root, &s3, alloc, 2000), "draw lvi pressed-selected");
        CHECK(count_changed(buf3, 200 * 48, bg) > 10, "MultiSelectCheck pressed-selected still draws pixels");
        CHECK(!bufs_equal(buf2, buf3, 200 * 48), "MultiSelectCheck changes foreground between Selected and PressedSelected");
        bool saw_pressed_blue = false;
        for (int i = 0; i < 200 * 48; i++) {
            uint32_t p = buf3[i];
            if (p != bg && ((p & 0xFFu) > ((p >> 16) & 0xFFu) + 80u)) { saw_pressed_blue = true; break; }
        }
        CHECK(saw_pressed_blue, "MultiSelectCheck PressedSelected renders expected overridden blue foreground");

        /* State D: Return PressedSelected -> Selected (restores exact Selected pixels) */
        im_states_go_to(&sm, "Selected", 2010);
        im_states_apply_to_tree(&sm, root, 3000);
        im_layout_measure(&tree, root, (im_size){FX(200), FX(48)}, IM_ONE);
        im_layout_arrange(&tree, root, (im_rect){0, 0, FX(200), FX(48)}, IM_ONE);
        fill_buf(buf4, 200 * 48, bg);
        im_surface s4 = { buf4, 200, 48, 200, pal, IM_ONE, NULL, NULL, NULL, false };
        CHECK(im_states_draw_tree(&sm, root, &s4, alloc, 3000), "draw lvi returned to selected");
        CHECK(bufs_equal(buf2, buf4, 200 * 48), "returning PressedSelected -> Selected restores exact Selected pixels");

        /* State E: MultiSelectDisabled -> back to 0 pixels */
        im_states_go_to(&sm, "MultiSelectDisabled", 3010);
        im_states_apply_to_tree(&sm, root, 4000);
        im_layout_measure(&tree, root, (im_size){FX(200), FX(48)}, IM_ONE);
        im_layout_arrange(&tree, root, (im_rect){0, 0, FX(200), FX(48)}, IM_ONE);
        fill_buf(buf5, 200 * 48, bg);
        im_surface s5 = { buf5, 200, 48, 200, pal, IM_ONE, NULL, NULL, NULL, false };
        CHECK(im_states_draw_tree(&sm, root, &s5, alloc, 4000), "draw lvi re-collapsed");
        CHECK(count_changed(buf5, 200 * 48, bg) == 0, "MultiSelectCheck re-collapsed draws 0 pixels");

        /* State F: MultiSelectEnabled again -> reappears byte-identical to Selected */
        im_states_go_to(&sm, "MultiSelectEnabled", 4010);
        im_states_apply_to_tree(&sm, root, 5000);
        im_layout_measure(&tree, root, (im_size){FX(200), FX(48)}, IM_ONE);
        im_layout_arrange(&tree, root, (im_rect){0, 0, FX(200), FX(48)}, IM_ONE);
        fill_buf(buf6, 200 * 48, bg);
        im_surface s6 = { buf6, 200, 48, 200, pal, IM_ONE, NULL, NULL, NULL, false };
        CHECK(im_states_draw_tree(&sm, root, &s6, alloc, 5000), "draw lvi re-enabled");
        CHECK(bufs_equal(buf2, buf6, 200 * 48), "re-enabling MultiSelectEnabled restores exact visible check");

        im_tree_destroy(&tree);
    }

    /* 1b. Transparent explicit Foreground terminates ancestor inheritance (draws 0 px) AND stretched
           FontIcon slot preserves FontSize (centered 16px inside 32x32, not stretched to 32px). */
    {
        im_tree tree;
        CHECK(im_tree_init(&tree, alloc), "fonticon fg/stretch tree init");
        im_node *parent = im_tree_create_node(&tree, IM_ELEM_GRID, "parent");
        parent->has_foreground = true;
        parent->foreground_brush = IM_BRUSH_COUNT;
        parent->foreground_argb = 0xFFFFFFFFu;

        im_node *trans_ic = im_tree_create_node(&tree, IM_ELEM_FONT_ICON, "trans_ic");
        trans_ic->path_icon_id = IM_ICON_CHECKMARK;
        trans_ic->font_size = FX(16);
        trans_ic->has_foreground = true;
        trans_ic->foreground_brush = IM_BRUSH_COUNT;
        trans_ic->foreground_argb = 0x00FFFFFFu; /* explicit transparent */
        trans_ic->h_align = IM_ALIGN_STRETCH;
        trans_ic->v_align = IM_ALIGN_STRETCH;
        im_tree_append_child(&tree, parent, trans_ic);

        im_node *stretch_ic = im_tree_create_node(&tree, IM_ELEM_FONT_ICON, "stretch_ic");
        stretch_ic->path_icon_id = IM_ICON_CHECKMARK;
        stretch_ic->font_size = FX(16);
        stretch_ic->h_align = IM_ALIGN_STRETCH;
        stretch_ic->v_align = IM_ALIGN_STRETCH;
        im_tree_append_child(&tree, parent, stretch_ic);

        im_layout_measure(&tree, parent, (im_size){FX(32), FX(32)}, IM_ONE);
        im_layout_arrange(&tree, parent, (im_rect){0, 0, FX(32), FX(32)}, IM_ONE);

        im_state_machine sm;
        im_states_init(&sm, IM_TEMPLATE_BUTTON, &pal);

        uint32_t b_trans[32 * 32], b_stretch[32 * 32], b_ref16[32 * 32];
        const uint32_t bg = 0x00101010u;
        fill_buf(b_trans, 32 * 32, bg);
        fill_buf(b_stretch, 32 * 32, bg);
        fill_buf(b_ref16, 32 * 32, bg);
        im_surface st = { b_trans, 32, 32, 32, pal, IM_ONE, NULL, NULL, NULL, false };
        im_surface ss = { b_stretch, 32, 32, 32, pal, IM_ONE, NULL, NULL, NULL, false };
        im_surface sr = { b_ref16, 32, 32, 32, pal, IM_ONE, NULL, NULL, NULL, false };

        CHECK(im_states_draw_tree(&sm, trans_ic, &st, alloc, 0), "draw transparent FontIcon");
        CHECK(count_changed(b_trans, 32 * 32, bg) == 0, "explicit transparent Foreground draws 0 pixels (does not inherit)");

        CHECK(im_states_draw_tree(&sm, stretch_ic, &ss, alloc, 0), "draw stretched FontIcon");
        CHECK(im_icon_draw(&sr, alloc, IM_ICON_CHECKMARK, IM_ICON_REGULAR, (im_rect){FX(8), FX(8), FX(24), FX(24)},
                           0xFFFFFFFFu, pal.slot[IM_SLOT_ACCENT], false), "ref centered 16px in 32x32");
        CHECK(bufs_equal(b_stretch, b_ref16, 32 * 32), "stretched 32x32 FontIcon preserves centered 16px FontSize");

        im_tree_destroy(&tree);
    }

    /* 2. TextBox DeleteButton (DeleteButtonStyle, template index 5 -> TextBlock with IM_ICON_DISMISS):
          Instantiated through normal template entry point, draws non-zero pixels and changes foreground
          between Normal and Pressed states. */
    {
        im_tree tree;
        CHECK(im_tree_init(&tree, alloc), "tb button tree init");
        enum im_template_id del_id = (enum im_template_id)5;
        im_node *root = im_tree_instantiate_template(&tree, &pal, del_id, "root");
        CHECK(root != NULL, "instantiate DeleteButtonStyle");
        im_node *glyph = im_tree_find_by_name(root, "GlyphElement");
        CHECK(glyph != NULL && glyph->kind == IM_ELEM_TEXT_BLOCK && glyph->path_icon_id == IM_ICON_DISMISS,
              "GlyphElement is TextBlock with IM_ICON_DISMISS");

        im_state_machine sm;
        im_states_init(&sm, del_id, &pal);
        im_states_set_resource_context(&sm, root, &pal);

        uint32_t buf_norm[40 * 40], buf_press[40 * 40];
        const uint32_t bg = 0x00181818u;

        im_states_apply_to_tree(&sm, root, 0);
        im_layout_measure(&tree, root, (im_size){FX(40), FX(40)}, IM_ONE);
        im_layout_arrange(&tree, root, (im_rect){0, 0, FX(40), FX(40)}, IM_ONE);
        fill_buf(buf_norm, 40 * 40, bg);
        im_surface sn = { buf_norm, 40, 40, 40, pal, IM_ONE, NULL, NULL, NULL, false };
        CHECK(im_states_draw_tree(&sm, root, &sn, alloc, 0), "draw DeleteButton Normal");
        CHECK(count_changed(buf_norm, 40 * 40, bg) > 10, "DeleteButton Normal draws dismiss icon");

        im_states_go_to(&sm, "Pressed", 10);
        im_states_apply_to_tree(&sm, root, 1000);
        im_layout_measure(&tree, root, (im_size){FX(40), FX(40)}, IM_ONE);
        im_layout_arrange(&tree, root, (im_rect){0, 0, FX(40), FX(40)}, IM_ONE);
        fill_buf(buf_press, 40 * 40, bg);
        im_surface sp = { buf_press, 40, 40, 40, pal, IM_ONE, NULL, NULL, NULL, false };
        CHECK(im_states_draw_tree(&sm, root, &sp, alloc, 1000), "draw DeleteButton Pressed");
        CHECK(count_changed(buf_press, 40 * 40, bg) > 10, "DeleteButton Pressed draws dismiss icon");
        CHECK(!bufs_equal(buf_norm, buf_press, 40 * 40), "DeleteButton changes foreground between Normal and Pressed");

        im_tree_destroy(&tree);
    }

    /* 3. Inherited RTL FlowDirection with child LTR override on a Path icon node. */
    {
        im_tree tree;
        CHECK(im_tree_init(&tree, alloc), "rtl tree init");
        im_node *parent = im_tree_create_node(&tree, IM_ELEM_GRID, "parent");
        im_node *child_rtl = im_tree_create_node(&tree, IM_ELEM_PATH, "child_rtl");
        im_node *child_ltr = im_tree_create_node(&tree, IM_ELEM_PATH, "child_ltr");
        im_tree_append_child(&tree, parent, child_rtl);
        im_tree_append_child(&tree, parent, child_ltr);

        im_node_set_flow_direction(parent, IM_FLOW_RTL);
        im_node_set_flow_direction(child_ltr, IM_FLOW_LTR);

        child_rtl->path_icon_id = IM_ICON_BACK;
        child_rtl->path_has_fill = true;
        child_rtl->path_fill_brush = IM_BRUSH_COUNT;
        child_rtl->path_fill_argb = 0xFFFFFFFFu;
        child_rtl->width = FX(20);
        child_rtl->height = FX(20);
        child_rtl->h_align = IM_ALIGN_START;
        child_rtl->v_align = IM_ALIGN_START;

        child_ltr->path_icon_id = IM_ICON_BACK;
        child_ltr->path_has_fill = true;
        child_ltr->path_fill_brush = IM_BRUSH_COUNT;
        child_ltr->path_fill_argb = 0xFFFFFFFFu;
        child_ltr->width = FX(20);
        child_ltr->height = FX(20);
        child_ltr->h_align = IM_ALIGN_START;
        child_ltr->v_align = IM_ALIGN_START;

        im_layout_measure(&tree, parent, (im_size){FX(20), FX(20)}, IM_ONE);
        im_layout_arrange(&tree, parent, (im_rect){0, 0, FX(20), FX(20)}, IM_ONE);

        im_state_machine sm;
        im_states_init(&sm, IM_TEMPLATE_BUTTON, &pal);

        uint32_t b_rtl[20 * 20], b_ltr[20 * 20], b_ref_ltr[20 * 20], b_ref_rtl[20 * 20];
        const uint32_t bg = 0x00111111u;
        fill_buf(b_rtl, 20 * 20, bg);
        fill_buf(b_ltr, 20 * 20, bg);
        fill_buf(b_ref_ltr, 20 * 20, bg);
        fill_buf(b_ref_rtl, 20 * 20, bg);

        im_surface s_rtl = { b_rtl, 20, 20, 20, pal, IM_ONE, NULL, NULL, NULL, false };
        im_surface s_ltr = { b_ltr, 20, 20, 20, pal, IM_ONE, NULL, NULL, NULL, false };
        im_surface s_rl = { b_ref_ltr, 20, 20, 20, pal, IM_ONE, NULL, NULL, NULL, false };
        im_surface s_rr = { b_ref_rtl, 20, 20, 20, pal, IM_ONE, NULL, NULL, NULL, false };

        CHECK(im_states_draw_path_node(&sm, child_rtl, &s_rtl, alloc, NULL, 0), "draw inherited RTL path icon");
        CHECK(im_states_draw_path_node(&sm, child_ltr, &s_ltr, alloc, NULL, 0), "draw child LTR override path icon");
        CHECK(im_icon_draw(&s_rl, alloc, IM_ICON_BACK, IM_ICON_REGULAR, (im_rect){0, 0, FX(20), FX(20)}, 0xFFFFFFFFu, 0xFF0078D4u, false), "ref ltr");
        CHECK(im_icon_draw(&s_rr, alloc, IM_ICON_BACK, IM_ICON_REGULAR, (im_rect){0, 0, FX(20), FX(20)}, 0xFFFFFFFFu, 0xFF0078D4u, true), "ref rtl");

        CHECK(bufs_equal(b_rtl, b_ref_rtl, 20 * 20), "inherited RTL mirrors directional icon");
        CHECK(bufs_equal(b_ltr, b_ref_ltr, 20 * 20), "child LTR override cancels inherited RTL mirroring");

        im_tree_destroy(&tree);
    }
}

static uint32_t const_blue_shader(void *ctx, int64_t x_q30, int64_t y_q30) {
    (void)x_q30;
    (void)y_q30;
    return *(const uint32_t *)ctx;
}

static void test_optical_grid_selection(im_allocator alloc) {
    const uint32_t bg = 0x00243040u;
    const uint32_t fg = 0xFFE8EEF5u;
    const uint32_t acc = 0xFF0078D4u;
    const im_rect r18 = {0, 0, FX(18), FX(18)};
    const im_rect r19 = {0, 0, FX(19), FX(19)};
    const im_rect r24 = {0, 0, FX(24), FX(24)};
    const im_rect r16 = {0, 0, FX(16), FX(16)};
    const im_transform id_tr = im_transform_identity();
    const im_transform sc2_tr = im_transform_scale(FX(2), FX(2));
    const im_transform rot45 = im_transform_rotate_at(FX(45), FX(16), FX(16));

    /* 1. im_icon_resolve_grid: AUTO threshold, explicit overrides, DPI/rotation, transform precedence, out-of-range fallback. */
    CHECK(im_icon_resolve_grid(IM_ICON_GRID_AUTO, r18, NULL, IM_ONE) == 16, "resolve AUTO at 18px -> 16");
    CHECK(im_icon_resolve_grid(IM_ICON_GRID_AUTO, r19, NULL, IM_ONE) == 20, "resolve AUTO at 19px -> 20");
    CHECK(im_icon_resolve_grid(IM_ICON_GRID_20, r18, NULL, IM_ONE) == 20, "resolve GRID_20 at 18px -> 20");
    CHECK(im_icon_resolve_grid(IM_ICON_GRID_16, r24, NULL, IM_ONE) == 16, "resolve GRID_16 at 24px -> 16");
    CHECK(im_icon_resolve_grid(IM_ICON_GRID_16, r16, NULL, FX(2)) == 16, "resolve GRID_16 survives 2x DPI scale");
    CHECK(im_icon_resolve_grid(IM_ICON_GRID_20, r16, &rot45, IM_ONE) == 20, "resolve GRID_20 survives 45-deg rotation");
    CHECK(im_icon_resolve_grid(IM_ICON_GRID_16, r24, &rot45, FX(2)) == 16, "resolve GRID_16 survives rotation + 2x scale");
    CHECK(im_icon_resolve_grid(IM_ICON_GRID_AUTO, r16, &id_tr, FX(2)) == 16, "resolve AUTO transform takes precedence over scale (1x vs 2x)");
    CHECK(im_icon_resolve_grid(IM_ICON_GRID_AUTO, r16, &sc2_tr, IM_ONE) == 20, "resolve AUTO transform takes precedence over scale (2x vs 1x)");

    const im_icon_grid bad_grids[3] = { (im_icon_grid)-1, (im_icon_grid)17, (im_icon_grid)99 };
    for (int i = 0; i < 3; i++) {
        CHECK(im_icon_resolve_grid(bad_grids[i], r18, NULL, IM_ONE) == 16, "resolve out-of-range at 18px -> 16 (AUTO)");
        CHECK(im_icon_resolve_grid(bad_grids[i], r24, NULL, IM_ONE) == 20, "resolve out-of-range at 24px -> 20 (AUTO)");
    }

    /* 2. im_icon_draw_grid: AUTO matches im_icon_draw; explicit overrides differ; out-of-range falls back to AUTO. */
    const im_icon_id probe_ids[2] = { IM_ICON_FLAG, IM_ICON_PAUSE };
    uint32_t b18_a[18 * 18], b18_b[18 * 18], b18_20[18 * 18];
    uint32_t b24_a[24 * 24], b24_b[24 * 24], b24_16[24 * 24];
    for (int p = 0; p < 2; p++) {
        im_icon_id id = probe_ids[p];
        fill_buf(b18_a, 18 * 18, bg);
        fill_buf(b18_b, 18 * 18, bg);
        fill_buf(b18_20, 18 * 18, bg);
        im_surface s18_a = { b18_a, 18, 18, 18, {IM_DARK, {0}}, IM_ONE, NULL, NULL, NULL, false };
        im_surface s18_b = { b18_b, 18, 18, 18, {IM_DARK, {0}}, IM_ONE, NULL, NULL, NULL, false };
        im_surface s18_20 = { b18_20, 18, 18, 18, {IM_DARK, {0}}, IM_ONE, NULL, NULL, NULL, false };
        CHECK(im_icon_draw(&s18_a, alloc, id, IM_ICON_REGULAR, r18, fg, acc, false), "draw 18px default");
        CHECK(im_icon_draw_grid(&s18_b, alloc, id, IM_ICON_REGULAR, IM_ICON_GRID_AUTO, r18, fg, acc, false), "draw_grid 18px AUTO");
        CHECK(im_icon_draw_grid(&s18_20, alloc, id, IM_ICON_REGULAR, IM_ICON_GRID_20, r18, fg, acc, false), "draw_grid 18px GRID_20");
        CHECK(bufs_equal(b18_a, b18_b, 18 * 18), "draw_grid AUTO at 18px matches im_icon_draw");
        CHECK(!bufs_equal(b18_a, b18_20, 18 * 18), "draw_grid GRID_20 at 18px differs from AUTO (16px)");

        for (int i = 0; i < 3; i++) {
            uint32_t b18_bad[18 * 18];
            fill_buf(b18_bad, 18 * 18, bg);
            im_surface s18_bad = { b18_bad, 18, 18, 18, {IM_DARK, {0}}, IM_ONE, NULL, NULL, NULL, false };
            CHECK(im_icon_draw_grid(&s18_bad, alloc, id, IM_ICON_REGULAR, bad_grids[i], r18, fg, acc, false), "draw_grid bad at 18px");
            CHECK(bufs_equal(b18_a, b18_bad, 18 * 18), "draw_grid out-of-range at 18px matches AUTO");
        }

        fill_buf(b24_a, 24 * 24, bg);
        fill_buf(b24_b, 24 * 24, bg);
        fill_buf(b24_16, 24 * 24, bg);
        im_surface s24_a = { b24_a, 24, 24, 24, {IM_DARK, {0}}, IM_ONE, NULL, NULL, NULL, false };
        im_surface s24_b = { b24_b, 24, 24, 24, {IM_DARK, {0}}, IM_ONE, NULL, NULL, NULL, false };
        im_surface s24_16 = { b24_16, 24, 24, 24, {IM_DARK, {0}}, IM_ONE, NULL, NULL, NULL, false };
        CHECK(im_icon_draw(&s24_a, alloc, id, IM_ICON_REGULAR, r24, fg, acc, false), "draw 24px default");
        CHECK(im_icon_draw_grid(&s24_b, alloc, id, IM_ICON_REGULAR, IM_ICON_GRID_AUTO, r24, fg, acc, false), "draw_grid 24px AUTO");
        CHECK(im_icon_draw_grid(&s24_16, alloc, id, IM_ICON_REGULAR, IM_ICON_GRID_16, r24, fg, acc, false), "draw_grid 24px GRID_16");
        CHECK(bufs_equal(b24_a, b24_b, 24 * 24), "draw_grid AUTO at 24px matches im_icon_draw");
        CHECK(!bufs_equal(b24_a, b24_16, 24 * 24), "draw_grid GRID_16 at 24px differs from AUTO (20px)");

        for (int i = 0; i < 3; i++) {
            uint32_t b24_bad[24 * 24];
            fill_buf(b24_bad, 24 * 24, bg);
            im_surface s24_bad = { b24_bad, 24, 24, 24, {IM_DARK, {0}}, IM_ONE, NULL, NULL, NULL, false };
            CHECK(im_icon_draw_grid(&s24_bad, alloc, id, IM_ICON_REGULAR, bad_grids[i], r24, fg, acc, false), "draw_grid bad at 24px");
            CHECK(bufs_equal(b24_a, b24_bad, 24 * 24), "draw_grid out-of-range at 24px matches AUTO");
        }
    }

    /* 3. Explicit grid survives 2x DPI scale and 45-degree rotation. */
    {
        uint32_t dpi_auto[32 * 32], dpi_16[32 * 32];
        fill_buf(dpi_auto, 32 * 32, bg);
        fill_buf(dpi_16, 32 * 32, bg);
        im_surface sa = { dpi_auto, 32, 32, 32, {IM_DARK, {0}}, FX(2), NULL, NULL, NULL, false };
        im_surface s16 = { dpi_16, 32, 32, 32, {IM_DARK, {0}}, FX(2), NULL, NULL, NULL, false };
        CHECK(im_icon_draw_grid(&sa, alloc, IM_ICON_FLAG, IM_ICON_REGULAR, IM_ICON_GRID_AUTO, r16, fg, acc, false), "2x DPI AUTO");
        CHECK(im_icon_draw_grid(&s16, alloc, IM_ICON_FLAG, IM_ICON_REGULAR, IM_ICON_GRID_16, r16, fg, acc, false), "2x DPI GRID_16");
        CHECK(!bufs_equal(dpi_auto, dpi_16, 32 * 32), "GRID_16 at 16 DIP x 2x DPI differs from AUTO (20px grid)");

        uint32_t rot_auto[32 * 32], rot_20[32 * 32];
        fill_buf(rot_auto, 32 * 32, bg);
        fill_buf(rot_20, 32 * 32, bg);
        im_surface sra = { rot_auto, 32, 32, 32, {IM_DARK, {0}}, IM_ONE, NULL, &rot45, NULL, false };
        im_surface sr20 = { rot_20, 32, 32, 32, {IM_DARK, {0}}, IM_ONE, NULL, &rot45, NULL, false };
        im_rect rrot = {FX(8), FX(8), FX(24), FX(24)};
        CHECK(im_icon_draw_grid(&sra, alloc, IM_ICON_FLAG, IM_ICON_REGULAR, IM_ICON_GRID_AUTO, rrot, fg, acc, false), "rot45 AUTO");
        CHECK(im_icon_draw_grid(&sr20, alloc, IM_ICON_FLAG, IM_ICON_REGULAR, IM_ICON_GRID_20, rrot, fg, acc, false), "rot45 GRID_20");
        CHECK(!bufs_equal(rot_auto, rot_20, 32 * 32), "GRID_20 under 45-deg rotation differs from AUTO (16px grid)");
    }

    /* 4. Empty and inverted bounds return true and leave destination untouched for every grid mode. */
    {
        const im_rect empty_rects[3] = {
            {0, 0, 0, FX(18)},
            {FX(18), 0, FX(18), FX(18)},
            {FX(20), FX(10), FX(10), FX(20)},
        };
        const im_icon_grid modes[3] = { IM_ICON_GRID_AUTO, IM_ICON_GRID_16, IM_ICON_GRID_20 };
        uint32_t buf[20 * 20], ref[20 * 20];
        fill_buf(ref, 20 * 20, bg);
        for (int r = 0; r < 3; r++) {
            for (int m = 0; m < 3; m++) {
                fill_buf(buf, 20 * 20, bg);
                im_surface s = { buf, 20, 20, 20, {IM_DARK, {0}}, IM_ONE, NULL, NULL, NULL, false };
                CHECK(im_icon_draw_grid(&s, alloc, IM_ICON_FLAG, IM_ICON_REGULAR, modes[m], empty_rects[r], fg, acc, false),
                      "empty/inverted bounds succeed");
                CHECK(bufs_equal(buf, ref, 20 * 20), "empty/inverted bounds leave pixels untouched");
            }
        }
    }

    /* 5. im_icon_draw_ex_grid with AUTO matches im_icon_draw_ex under non-default shader, opacity, stroke_scale, rtl, debug_missing. */
    {
        uint32_t shader_col = 0xFF33AAFFu;
        uint32_t ex_a[20 * 20], ex_b[20 * 20];
        fill_buf(ex_a, 20 * 20, bg);
        fill_buf(ex_b, 20 * 20, bg);
        im_surface sa = { ex_a, 20, 20, 20, {IM_DARK, {0}}, IM_ONE, NULL, NULL, NULL, false };
        im_surface sb = { ex_b, 20, 20, 20, {IM_DARK, {0}}, IM_ONE, NULL, NULL, NULL, false };
        im_rect r20 = {0, 0, FX(20), FX(20)};
        CHECK(im_icon_draw_ex(&sa, alloc, IM_ICON_BACK, IM_ICON_REGULAR, r20, fg, acc,
                              const_blue_shader, &shader_col, IM_ONE / 2, FX(2), true, false), "draw_ex non-default");
        CHECK(im_icon_draw_ex_grid(&sb, alloc, IM_ICON_BACK, IM_ICON_REGULAR, IM_ICON_GRID_AUTO, r20, fg, acc,
                                   const_blue_shader, &shader_col, IM_ONE / 2, FX(2), true, false), "draw_ex_grid AUTO non-default");
        CHECK(bufs_equal(ex_a, ex_b, 20 * 20), "draw_ex_grid AUTO matches draw_ex with shader/opacity/stroke_scale/rtl");

        fill_buf(ex_a, 20 * 20, bg);
        fill_buf(ex_b, 20 * 20, bg);
        CHECK(im_icon_draw_ex(&sa, alloc, IM_ICON_NONE, IM_ICON_REGULAR, r20, fg, acc,
                              NULL, NULL, IM_ONE, IM_ONE, false, true), "draw_ex debug_missing");
        CHECK(im_icon_draw_ex_grid(&sb, alloc, IM_ICON_NONE, IM_ICON_REGULAR, IM_ICON_GRID_20, r20, fg, acc,
                                   NULL, NULL, IM_ONE, IM_ONE, false, true), "draw_ex_grid debug_missing");
        CHECK(bufs_equal(ex_a, ex_b, 20 * 20), "draw_ex_grid debug_missing matches draw_ex");

        /* Explicit optical grid override through im_icon_draw_ex_grid with non-default shader/opacity/stroke_scale. */
        uint32_t ex18_auto[18 * 18], ex18_20[18 * 18], ex18_ref[18 * 18];
        fill_buf(ex18_auto, 18 * 18, bg);
        fill_buf(ex18_20, 18 * 18, bg);
        fill_buf(ex18_ref, 18 * 18, bg);
        im_surface se18_a = { ex18_auto, 18, 18, 18, {IM_DARK, {0}}, IM_ONE, NULL, NULL, NULL, false };
        im_surface se18_20 = { ex18_20, 18, 18, 18, {IM_DARK, {0}}, IM_ONE, NULL, NULL, NULL, false };
        CHECK(im_icon_draw_ex_grid(&se18_a, alloc, IM_ICON_FLAG, IM_ICON_REGULAR, IM_ICON_GRID_AUTO, r18, fg, acc,
                                   const_blue_shader, &shader_col, IM_ONE / 2, FX(2), false, false),
              "draw_ex_grid 18px AUTO non-default");
        CHECK(im_icon_draw_ex_grid(&se18_20, alloc, IM_ICON_FLAG, IM_ICON_REGULAR, IM_ICON_GRID_20, r18, fg, acc,
                                   const_blue_shader, &shader_col, IM_ONE / 2, FX(2), false, false),
              "draw_ex_grid 18px GRID_20 non-default");
        CHECK(!bufs_equal(ex18_20, ex18_ref, 18 * 18), "draw_ex_grid 18px GRID_20 with shader draws pixels");
        CHECK(!bufs_equal(ex18_auto, ex18_20, 18 * 18), "draw_ex_grid 18px GRID_20 with shader differs from AUTO");

        uint32_t ex24_auto[24 * 24], ex24_16[24 * 24], ex24_ref[24 * 24];
        fill_buf(ex24_auto, 24 * 24, bg);
        fill_buf(ex24_16, 24 * 24, bg);
        fill_buf(ex24_ref, 24 * 24, bg);
        im_surface se24_a = { ex24_auto, 24, 24, 24, {IM_DARK, {0}}, IM_ONE, NULL, NULL, NULL, false };
        im_surface se24_16 = { ex24_16, 24, 24, 24, {IM_DARK, {0}}, IM_ONE, NULL, NULL, NULL, false };
        CHECK(im_icon_draw_ex_grid(&se24_a, alloc, IM_ICON_PAUSE, IM_ICON_REGULAR, IM_ICON_GRID_AUTO, r24, fg, acc,
                                   const_blue_shader, &shader_col, IM_ONE / 2, FX(2), false, false),
              "draw_ex_grid 24px AUTO non-default");
        CHECK(im_icon_draw_ex_grid(&se24_16, alloc, IM_ICON_PAUSE, IM_ICON_REGULAR, IM_ICON_GRID_16, r24, fg, acc,
                                   const_blue_shader, &shader_col, IM_ONE / 2, FX(2), false, false),
              "draw_ex_grid 24px GRID_16 non-default");
        CHECK(!bufs_equal(ex24_16, ex24_ref, 24 * 24), "draw_ex_grid 24px GRID_16 with shader draws pixels");
        CHECK(!bufs_equal(ex24_auto, ex24_16, 24 * 24), "draw_ex_grid 24px GRID_16 with shader differs from AUTO");
    }

    /* 6. im_icon_draw_filled_and_stroked retains automatic optical grid selection. */
    {
        uint32_t fs18[18 * 18], ref18[18 * 18];
        uint32_t fs24[24 * 24], ref24[24 * 24];
        fill_buf(fs18, 18 * 18, bg);
        fill_buf(ref18, 18 * 18, bg);
        fill_buf(fs24, 24 * 24, bg);
        fill_buf(ref24, 24 * 24, bg);
        im_surface sfs18 = { fs18, 18, 18, 18, {IM_DARK, {0}}, IM_ONE, NULL, NULL, NULL, false };
        im_surface sr18 = { ref18, 18, 18, 18, {IM_DARK, {0}}, IM_ONE, NULL, NULL, NULL, false };
        im_surface sfs24 = { fs24, 24, 24, 24, {IM_DARK, {0}}, IM_ONE, NULL, NULL, NULL, false };
        im_surface sr24 = { ref24, 24, 24, 24, {IM_DARK, {0}}, IM_ONE, NULL, NULL, NULL, false };
        CHECK(im_icon_draw_filled_and_stroked(&sfs18, alloc, IM_ICON_FLAG, IM_ICON_REGULAR, r18,
                                              fg, acc, NULL, NULL, 0u, NULL, NULL, IM_ONE, 0, false, false),
              "filled_and_stroked 18px");
        CHECK(im_icon_draw_grid(&sr18, alloc, IM_ICON_FLAG, IM_ICON_REGULAR, IM_ICON_GRID_16, r18, fg, acc, false),
              "ref 18px GRID_16");
        CHECK(bufs_equal(fs18, ref18, 18 * 18), "filled_and_stroked at 18px retains automatic 16px grid");

        CHECK(im_icon_draw_filled_and_stroked(&sfs24, alloc, IM_ICON_FLAG, IM_ICON_REGULAR, r24,
                                              fg, acc, NULL, NULL, 0u, NULL, NULL, IM_ONE, 0, false, false),
              "filled_and_stroked 24px");
        CHECK(im_icon_draw_grid(&sr24, alloc, IM_ICON_FLAG, IM_ICON_REGULAR, IM_ICON_GRID_20, r24, fg, acc, false),
              "ref 24px GRID_20");
        CHECK(bufs_equal(fs24, ref24, 24 * 24), "filled_and_stroked at 24px retains automatic 20px grid");
    }
}

/* Batch dump all authored (id, style, grid) variants to a binary file for Python resvg_py comparison.
   Record layout: uint16_t id, uint8_t style, uint8_t grid, uint32_t pixels[grid * grid] (0x00RRGGBB). */
static int dump_all_authored(im_allocator alloc, const wchar_t *out_path) {
    HANDLE f = CreateFileW(out_path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) {
        write_str(STD_ERROR_HANDLE, "FAIL: cannot open dump output file\n");
        return 1;
    }
    const uint32_t bg = 0x00243040u;
    const uint32_t fg = 0xFFE8EEF5u;
    const uint32_t acc = 0xFF0078D4u;
    uint32_t pixels[20 * 20];

    for (uint16_t id = 1; id < (uint16_t)IM_ICON_COUNT; id++) {
        for (uint8_t st = 0; st < 3; st++) {
            if (!im_icon_has_style((im_icon_id)id, (im_icon_style)st)) continue;
            for (int gi = 0; gi < 2; gi++) {
                uint8_t grid = gi ? 20u : 16u;
                int n = (int)grid * (int)grid;
                fill_buf(pixels, n, bg);
                im_surface s = { pixels, grid, grid, grid, {IM_DARK, {0}}, IM_ONE, NULL, NULL, NULL, false };
                if (!im_icon_draw(&s, alloc, (im_icon_id)id, (im_icon_style)st,
                                  (im_rect){0, 0, FX(grid), FX(grid)}, fg, acc, false)) {
                    CloseHandle(f);
                    write_str(STD_ERROR_HANDLE, "FAIL: draw failed during dump\n");
                    return 1;
                }
                uint8_t hdr[4] = { (uint8_t)(id & 0xFFu), (uint8_t)(id >> 8), st, grid };
                DWORD wr = 0;
                WriteFile(f, hdr, 4, &wr, NULL);
                WriteFile(f, pixels, (DWORD)(n * 4), &wr, NULL);
            }
        }
    }
    CloseHandle(f);
    return 0;
}

/* Dump Flag and Pause at 18px (GRID_20 and AUTO) and 24px (GRID_16 and AUTO) for resvg_py comparison.
   Record layout: uint16_t id, uint8_t size_px, uint8_t grid_mode, uint32_t pixels[size_px * size_px]. */
static int dump_optical_grids(im_allocator alloc, const wchar_t *out_path) {
    HANDLE f = CreateFileW(out_path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) {
        write_str(STD_ERROR_HANDLE, "FAIL: cannot open grid dump output file\n");
        return 1;
    }
    const uint32_t bg = 0x00243040u;
    const uint32_t fg = 0xFFE8EEF5u;
    const uint32_t acc = 0xFF0078D4u;
    const im_icon_id ids[2] = { IM_ICON_FLAG, IM_ICON_PAUSE };
    const struct { uint8_t sz; im_icon_grid mode; } cases[4] = {
        { 18u, IM_ICON_GRID_20 },
        { 18u, IM_ICON_GRID_AUTO },
        { 24u, IM_ICON_GRID_16 },
        { 24u, IM_ICON_GRID_AUTO },
    };
    uint32_t pixels[24 * 24];
    for (int i = 0; i < 2; i++) {
        for (int c = 0; c < 4; c++) {
            uint8_t sz = cases[c].sz;
            int n = (int)sz * (int)sz;
            fill_buf(pixels, n, bg);
            im_surface s = { pixels, sz, sz, sz, {IM_DARK, {0}}, IM_ONE, NULL, NULL, NULL, false };
            if (!im_icon_draw_grid(&s, alloc, ids[i], IM_ICON_REGULAR, cases[c].mode,
                                   (im_rect){0, 0, FX(sz), FX(sz)}, fg, acc, false)) {
                CloseHandle(f);
                write_str(STD_ERROR_HANDLE, "FAIL: draw_grid failed during grid dump\n");
                return 1;
            }
            uint8_t hdr[4] = {
                (uint8_t)((uint16_t)ids[i] & 0xFFu),
                (uint8_t)((uint16_t)ids[i] >> 8),
                sz,
                (uint8_t)cases[c].mode,
            };
            DWORD wr = 0;
            WriteFile(f, hdr, 4, &wr, NULL);
            WriteFile(f, pixels, (DWORD)(n * 4), &wr, NULL);
        }
    }
    CloseHandle(f);
    return 0;
}

/* Dump every PUA codepoint [0xE000..0xF8FF] that maps to a non-zero im_icon_id via im_icon_from_codepoint.
   Record layout: uint32_t codepoint, uint32_t icon_id. */
static int dump_codepoints(const wchar_t *out_path) {
    HANDLE f = CreateFileW(out_path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) {
        write_str(STD_ERROR_HANDLE, "FAIL: cannot open codepoint dump file\n");
        return 1;
    }
    for (uint32_t cp = 0xE000u; cp <= 0xF8FFu; cp++) {
        im_icon_id id = im_icon_from_codepoint(cp);
        if (id != IM_ICON_NONE) {
            uint32_t rec[2] = { cp, (uint32_t)id };
            DWORD wr = 0;
            WriteFile(f, rec, 8, &wr, NULL);
        }
    }
    CloseHandle(f);
    return 0;
}

static bool find_flag_path(const wchar_t *cmd, const wchar_t *needle, wchar_t *out, int cap) {
    /* Locate "<needle> <path>" in GetCommandLineW() without calling shell32.dll (Tier 0). */
    for (const wchar_t *p = cmd; *p; p++) {
        const wchar_t *a = p, *b = needle;
        while (*b && *a == *b) { a++; b++; }
        if (*b == 0 && (*a == L' ' || *a == L'\t')) {
            while (*a == L' ' || *a == L'\t') a++;
            bool quoted = (*a == L'"');
            if (quoted) a++;
            int n = 0;
            while (*a && n + 1 < cap) {
                if (quoted ? (*a == L'"') : (*a == L' ' || *a == L'\t')) break;
                out[n++] = *a++;
            }
            out[n] = 0;
            return n > 0;
        }
    }
    return false;
}

int im_main(void) {
    HANDLE heap = GetProcessHeap();
    heap_ctx hc = { heap, -1, 0, 0, 0 };
    im_allocator alloc = { h_alloc, h_realloc, h_free, &hc };

    wchar_t dump_path[1024];
    if (find_flag_path(GetCommandLineW(), L"--dump-all", dump_path, 1024)) {
        return dump_all_authored(alloc, dump_path);
    }
    if (find_flag_path(GetCommandLineW(), L"--dump-codepoints", dump_path, 1024)) {
        return dump_codepoints(dump_path);
    }
    if (find_flag_path(GetCommandLineW(), L"--dump-grid", dump_path, 1024)) {
        return dump_optical_grids(alloc, dump_path);
    }

    test_codepoints_and_enums();
    test_unavailable_style_fallback(alloc);
    test_dpi_grid_and_rectangular_slot(alloc);
    test_rtl_mirroring(alloc);
    test_missing_and_empty(alloc);
    test_opacity_rotation_bounds_and_stroke(alloc);
    test_oom_atomic(heap);
    test_template_consumers_and_inherited_rtl(alloc);
    test_optical_grid_selection(alloc);

    if (g_failures > 0) {
        write_str(STD_ERROR_HANDLE, "test-icons FAILED: ");
        write_i64(STD_ERROR_HANDLE, g_failures);
        write_str(STD_ERROR_HANDLE, " failure(s)\n");
        return 1;
    }
    write_str(STD_OUTPUT_HANDLE, "test-icons OK\n");
    return 0;
}
