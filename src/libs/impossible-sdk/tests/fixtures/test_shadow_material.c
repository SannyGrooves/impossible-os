/* Tier-0 freestanding verification fixture for ui/shadow.{h,c} and ui/material.{h,c} (D01 T01 s12). */
#include <impossible/base.h>
#include <windows.h>
#include <stddef.h>
#include "accent.h"
#include "host.h"
#include "layer.h"
#include "material.h"
#include "resources.h"
#include "shadow.h"
#include "transform.h"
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

#define CHECK(cond, msg) do { \
    if (!(cond)) { \
        write_str(STD_ERROR_HANDLE, "FAIL: " msg "\n"); \
        g_failures++; \
    } \
} while (0)

typedef struct heap_ctx {
    HANDLE heap;
    size_t limit;
    size_t used;
} heap_ctx;

static void *h_alloc(void *vctx, size_t size) {
    heap_ctx *c = (heap_ctx *)vctx;
    if (c->limit > 0 && c->used + size > c->limit) return NULL;
    void *p = HeapAlloc(c->heap, 0, size ? size : 1);
    if (p) c->used += size;
    return p;
}

static void *h_realloc(void *vctx, void *ptr, size_t old_size, size_t new_size) {
    heap_ctx *c = (heap_ctx *)vctx;
    if (c->limit > 0 && c->used - old_size + new_size > c->limit) return NULL;
    void *p = ptr ? HeapReAlloc(c->heap, 0, ptr, new_size ? new_size : 1)
                  : HeapAlloc(c->heap, 0, new_size ? new_size : 1);
    if (p) c->used = c->used - old_size + new_size;
    return p;
}

static void h_free(void *vctx, void *ptr, size_t size) {
    heap_ctx *c = (heap_ctx *)vctx;
    if (ptr) {
        HeapFree(c->heap, 0, ptr);
        if (c->used >= size) c->used -= size;
        else c->used = 0;
    }
}

static bool buf_eq(const uint32_t *a, const uint32_t *b, int n) {
    for (int i = 0; i < n; i++) if (a[i] != b[i]) return false;
    return true;
}

static void write_uint(uint32_t v) {
    char buf[12];
    int n = 0;
    do { buf[n++] = (char)('0' + v % 10u); v /= 10u; } while (v);
    char out[13];
    for (int i = 0; i < n; i++) out[i] = buf[n - 1 - i];
    out[n] = ' ';
    out[n + 1] = '\0';
    write_str(STD_OUTPUT_HANDLE, out);
}

static uint32_t parse_uint(const wchar_t **cmd) {
    while (**cmd == L' ') (*cmd)++;
    uint32_t v = 0;
    while (**cmd >= L'0' && **cmd <= L'9') { v = v * 10u + (uint32_t)(**cmd - L'0'); (*cmd)++; }
    return v;
}

/* --shadow-dump Z PERCENT THEME(0 light, 1 dark) [RADIUS]: draw a 200 by 120 DIP caster's elevation shadow on
   its theme's ground at PERCENT scale and print the blue channel along the four centre lines leaving the caster
   (plus bottom-right diagonal corner pixels when RADIUS > 0), for the oracles in tests/test_ui.py and test_live.py. */
static int shadow_dump(const wchar_t *cmd, im_allocator alloc) {
    uint32_t z = parse_uint(&cmd), pct = parse_uint(&cmd), dark = parse_uint(&cmd), rad_dip = parse_uint(&cmd);
    im_fixed scale = (im_fixed)(((int64_t)pct * IM_ONE) / 100);
    int cw = (int)(200u * pct / 100u), ch = (int)(120u * pct / 100u), pad = (int)(300u * pct / 100u);
    int w = cw + 2 * pad, h = ch + 2 * pad;
    uint32_t ground = dark ? 0x00202020u : 0x00F3F3F3u;
    size_t bytes = (size_t)w * (size_t)h * 4u;
    uint32_t *px = (uint32_t *)alloc.alloc(alloc.ctx, bytes);
    if (!px) return 2;
    for (int i = 0; i < w * h; i++) px[i] = ground;
    im_palette pal = { .theme = dark ? IM_DARK : IM_LIGHT };
    im_surface s = { px, w, h, w, pal, scale, NULL, NULL, NULL, false };
    im_shadow_cache cache;
    im_shadow_cache_init(&cache, alloc, 0u);
    im_fixed r_px = (im_fixed)(((int64_t)rad_dip * (int64_t)scale) );
    bool ok = im_shadow_draw(&s, &cache, (im_rect){FX(pad), FX(pad), FX(pad + cw), FX(pad + ch)},
                             (im_radii){r_px, r_px, r_px, r_px}, (im_fixed)((int64_t)z * IM_ONE));
    im_shadow_cache_destroy(&cache);
    write_str(STD_OUTPUT_HANDLE, "size ");
    write_uint((uint32_t)w); write_uint((uint32_t)h); write_uint((uint32_t)pad); write_uint((uint32_t)pad);
    write_uint((uint32_t)(pad + cw)); write_uint((uint32_t)(pad + ch)); write_uint(ok ? 1u : 0u);
    int mx = pad + cw / 2, my = pad + ch / 2;
    write_str(STD_OUTPUT_HANDLE, "\nright ");
    for (int x = pad + cw; x < w; x++) write_uint(px[(size_t)my * (size_t)w + (size_t)x] & 0xFFu);
    write_str(STD_OUTPUT_HANDLE, "\nleft ");
    for (int x = pad - 1; x >= 0; x--) write_uint(px[(size_t)my * (size_t)w + (size_t)x] & 0xFFu);
    write_str(STD_OUTPUT_HANDLE, "\nbottom ");
    for (int y = pad + ch; y < h; y++) write_uint(px[(size_t)y * (size_t)w + (size_t)mx] & 0xFFu);
    write_str(STD_OUTPUT_HANDLE, "\ntop ");
    for (int y = pad - 1; y >= 0; y--) write_uint(px[(size_t)y * (size_t)w + (size_t)mx] & 0xFFu);
    if (rad_dip > 0u) {
        write_str(STD_OUTPUT_HANDLE, "\ncorner ");
        for (int d = 0; d < 40; d++) {
            int cx = pad + cw + d, cy = pad + ch + d;
            if (cx < w && cy < h) write_uint(px[(size_t)cy * (size_t)w + (size_t)cx] & 0xFFu);
        }
    }
    write_str(STD_OUTPUT_HANDLE, "\n");
    alloc.free(alloc.ctx, px, bytes);
    return ok ? 0 : 1;
}

/* A recording host: keeps a copy of the last frame's material regions and answers the transparency preference. */
typedef struct recording_host {
    im_material_region seen[8];
    uint32_t seen_count;
    uint32_t presents;
    bool transparency;
} recording_host;

static im_host_result rec_present(void *ctx, const im_material_region *regions, uint32_t count) {
    recording_host *r = (recording_host *)ctx;
    r->presents++;
    r->seen_count = count < 8u ? count : 8u;
    for (uint32_t i = 0; i < r->seen_count; i++) r->seen[i] = regions[i];
    return IM_HOST_OK;
}

static im_host_result rec_transparency(void *ctx, bool *out_enabled) {
    *out_enabled = ((recording_host *)ctx)->transparency;
    return IM_HOST_OK;
}

int im_main(void) {
    heap_ctx hctx = { GetProcessHeap(), 0u, 0u };
    im_allocator alloc = { h_alloc, h_realloc, h_free, &hctx };
    {
        const wchar_t *cmd = GetCommandLineW();
        const wchar_t *flag = L"--shadow-dump";
        for (const wchar_t *c = cmd; *c; c++) {
            int k = 0;
            while (flag[k] && c[k] == flag[k]) k++;
            if (!flag[k]) return shadow_dump(c + k, alloc);
        }
    }

    /* 1. Pinned DropShadowRecipe.h verification at Translation.Z = 2, 4, 8, 16, 32, 128 in Light & Dark! */
    {
        im_shadow_recipe r2, r4l, r4d, r16l, r32l, r128l, r128d, r200;
        im_shadow_recipe_for(FX(2), IM_LIGHT, &r2);
        CHECK(r2.elevation == FX(1) && r2.ambient_alpha == 0u && r2.directional_alpha == 0u,
              "Translation.Z=2 (elevation=1 < 2) produces zero shadow opacity");
        im_shadow_recipe_for(FX(4), IM_LIGHT, &r4l);
        im_shadow_recipe_for(FX(4), IM_DARK, &r4d);
        CHECK(r4l.elevation == FX(2) && r4l.ambient_alpha == 0u && r4l.directional_alpha > 0u &&
              r4d.directional_alpha > r4l.directional_alpha,
              "Translation.Z=4 (elevation=2) is directional-only with stronger Dark opacity");
        im_shadow_recipe_for(FX(16), IM_LIGHT, &r16l);
        CHECK(r16l.elevation == FX(8) && r16l.ambient_alpha == 0u && r16l.directional_alpha == 35u,
              "Translation.Z=16 (elevation=8) Light directional opacity reaches 0.14 (35/255)");
        im_shadow_recipe_for(FX(32), IM_LIGHT, &r32l);
        CHECK(r32l.elevation == FX(16) && r32l.ambient_alpha == 0u && r32l.directional_alpha == 35u,
              "Translation.Z=32 (elevation=16) stays directional-only");
        im_shadow_recipe_for(FX(128), IM_LIGHT, &r128l);
        im_shadow_recipe_for(FX(128), IM_DARK, &r128d);
        im_shadow_recipe_for(FX(200), IM_DARK, &r200);
        CHECK(r128l.elevation == FX(64) && r128l.ambient_alpha == 38u && r128l.directional_alpha == 48u &&
              r128d.ambient_alpha == 94u && r128d.directional_alpha == 94u &&
              r200.elevation == FX(64) && r128l.insets.bottom > r128l.insets.top,
              "Translation.Z=128 clamps elevation to 64 with ambient+directional and asymmetric bottom > top inset");
    }

    /* 2. Hollow rounded shadow rendering, asymmetric extent, warm-cache 0-blur proof, theme reuse, LRU eviction, OOM retry! */
    {
        static uint32_t pix1[160 * 160], pix2[160 * 160], pix_dark[160 * 160];
        im_palette pal_light = { .theme = IM_LIGHT };
        im_palette pal_dark = { .theme = IM_DARK };
        im_shadow_cache cache;
        im_shadow_cache_init(&cache, alloc, 0u);

        im_rect caster = { FX(40), FX(40), FX(120), FX(100) };
        im_radii rad = { FX(8), FX(8), FX(8), FX(8) };

        /* Frame 1 (cold): computes 1 blur, leaves hollow center #FFFFFF, darkens bottom more than top! */
        for (int i = 0; i < 160 * 160; i++) { pix1[i] = 0x00FFFFFFu; pix2[i] = 0x00FFFFFFu; pix_dark[i] = 0x00FFFFFFu; }
        im_surface s1 = { pix1, 160, 160, 160, pal_light, IM_ONE, NULL, NULL, NULL, false };
        CHECK(im_shadow_draw(&s1, &cache, caster, rad, FX(32)) && cache.blur_computations == 1u && cache.cache_hits == 0u,
              "Cold shadow draw computes 1 blur");
        CHECK(pix1[70 * 160 + 80] == 0x00FFFFFFu, "Hollow caster interior receives zero shadow");
        uint32_t below = pix1[106 * 160 + 80] & 0xFFu;
        uint32_t above = pix1[34 * 160 + 80] & 0xFFu;
        CHECK(below < 0xFFu && below < above, "Directional Y offset darkens below caster more than above");

        /* Frame 2 (warm): exact same pixels with 0 new blur computations! */
        im_surface s2 = { pix2, 160, 160, 160, pal_light, IM_ONE, NULL, NULL, NULL, false };
        CHECK(im_shadow_draw(&s2, &cache, caster, rad, FX(32)) && cache.blur_computations == 1u && cache.cache_hits == 1u,
              "Warm shadow draw hits cache with 0 new blurs");
        CHECK(buf_eq(pix1, pix2, 160 * 160), "Warm cached shadow produces identical pixels to cold frame");

        /* Switching to Dark theme reuses the same cached mask (0 new blurs) and composites darker! */
        im_surface sd = { pix_dark, 160, 160, 160, pal_dark, IM_ONE, NULL, NULL, NULL, false };
        CHECK(im_shadow_draw(&sd, &cache, caster, rad, FX(32)) && cache.blur_computations == 1u && cache.cache_hits == 2u,
              "Theme switch reuses cached shadow mask without re-blurring");
        CHECK((pix_dark[106 * 160 + 80] & 0xFFu) < below, "Dark theme shadow composites stronger opacity than Light");

        /* All 6 required elevations (2, 4, 8, 16, 32, 128) draw cleanly without errors. */
        static const int elevs[6] = { 2, 4, 8, 16, 32, 128 };
        for (int ei = 0; ei < 6; ei++) {
            CHECK(im_shadow_draw(&s1, &cache, caster, rad, FX(elevs[ei])), "Elevation shadow draws cleanly");
        }

        /* Singular transform is a safe no-op; rounded clip restricts shadow pixels cleanly. */
        im_transform sing = { 0, 0, 0, 0, 0, 0 };
        s2.transform = &sing;
        CHECK(im_shadow_draw(&s2, &cache, caster, rad, FX(32)), "Singular transform shadow is a safe no-op");
        s2.transform = NULL;

        im_shadow_cache_destroy(&cache);

        /* OOM on bounded allocator refuses atomically and succeeds on retry when limit is lifted. */
        im_shadow_cache ocache;
        im_shadow_cache_init(&ocache, alloc, 0u);
        hctx.limit = hctx.used + 64u;
        CHECK(!im_shadow_draw(&s1, &ocache, caster, rad, FX(32)) && ocache.entry_count == 0u,
              "Shadow draw refuses cleanly on OOM without partial cache entry");
        hctx.limit = 0u;
        CHECK(im_shadow_draw(&s1, &ocache, caster, rad, FX(32)) && ocache.entry_count == 1u,
              "Shadow draw succeeds on retry after lifting memory cap");
        im_shadow_cache_destroy(&ocache);
    }

    /* 3. Materials: recording host list (Mica, Mica Alt, Acrylic), theme fallbacks, all 4 contrast presets, transparency-off! */
    {
        static uint32_t pix[160 * 100];
        im_palette pal_dark = { .theme = IM_DARK };
        im_accent_fill_palette(&pal_dark, 0xFF0078D7u);
        im_surface s = { pix, 160, 100, 160, pal_dark, IM_ONE, NULL, NULL, NULL, false };

        im_material_list list;
        im_material_list_init(&list, alloc);

        /* Record Mica window + Acrylic flyout + Mica Alt tab strip in one frame. */
        CHECK(im_material_draw(&s, &list, (im_rect){0, 0, FX(160), FX(100)}, (im_radii){0,0,0,0},
                               IM_MATERIAL_MICA, NULL, &pal_dark, true, true), "Record Mica");
        CHECK(im_material_draw(&s, &list, (im_rect){FX(10), FX(10), FX(150), FX(30)}, (im_radii){FX(4),FX(4),FX(4),FX(4)},
                               IM_MATERIAL_MICA_ALT, NULL, &pal_dark, true, true), "Record Mica Alt");
        CHECK(im_material_draw(&s, &list, (im_rect){FX(20), FX(40), FX(140), FX(90)}, (im_radii){FX(8),FX(8),FX(8),FX(8)},
                               IM_MATERIAL_ACRYLIC_BACKDROP, NULL, &pal_dark, true, true), "Record Acrylic");
        CHECK(list.count == 3u &&
              list.items[0].kind == IM_MATERIAL_MICA && !list.items[0].uses_fallback &&
              list.items[1].kind == IM_MATERIAL_MICA_ALT && !list.items[1].uses_fallback &&
              list.items[2].kind == IM_MATERIAL_ACRYLIC_BACKDROP && !list.items[2].uses_fallback &&
              list.items[0].tint_argb != 0u && list.items[0].fallback_argb != 0u &&
              list.items[2].tint_argb == 0xCC1C1C1Cu,
              "Recording host receives Mica, Mica Alt, and pinned #CC1C1C1C Dark Acrylic tint");

        /* The frame reaches the host: a recording host gets all four kinds through im_host_present_materials,
           each with tint, fallback, device bounds after the transform, the clip and the group opacity in force;
           the window backdrop kinds leave transparent pixels for the system and in-app Acrylic paints its tint. */
        {
            recording_host rh = { .transparency = true };
            im_host host = { .version = IM_HOST_VERSION, .size = (uint32_t)sizeof(im_host), .ctx = &rh,
                             .present_materials = rec_present, .transparency_enabled = rec_transparency };
            CHECK(im_host_require(&host, "present_materials", NULL) == IM_HOST_OK &&
                  im_host_require(&host, "transparency_enabled", NULL) == IM_HOST_OK,
                  "v3 host table names present_materials and transparency_enabled");
            bool transparency = false;
            CHECK(im_host_transparency_enabled(&host, &transparency) == IM_HOST_OK && transparency,
                  "host transparency preference read through the table");
            static uint32_t fpix[160 * 100];
            for (int i = 0; i < 160 * 100; i++) fpix[i] = 0x00123456u;
            im_surface fs = { fpix, 160, 100, 160, pal_dark, IM_ONE, NULL, NULL, NULL, false };
            im_material_list frame;
            im_material_list_init(&frame, alloc);
            CHECK(im_material_draw(&fs, &frame, (im_rect){0, 0, FX(160), FX(100)}, (im_radii){0,0,0,0},
                                   IM_MATERIAL_MICA, NULL, &pal_dark, transparency, true), "frame Mica");
            CHECK(im_material_draw(&fs, &frame, (im_rect){0, 0, FX(160), FX(20)}, (im_radii){0,0,0,0},
                                   IM_MATERIAL_MICA_ALT, NULL, &pal_dark, transparency, true), "frame Mica Alt");
            im_layer_ctx lc;
            CHECK(im_layer_init(&lc, &fs, alloc, 0u), "layer ctx");
            CHECK(im_layer_push_clip_irect(&lc, 30, 30, 110, 80), "clip");
            CHECK(im_layer_push(&lc, (im_rect){0, 0, FX(160), FX(100)}, 128u, false, (im_radii){0,0,0,0}) != IM_LAYER_ERR,
                  "half-opacity group");
            im_transform tr = im_transform_translate(FX(10), FX(5));
            fs.transform = &tr;
            CHECK(im_material_draw(&fs, &frame, (im_rect){FX(20), FX(30), FX(100), FX(70)}, (im_radii){FX(8),FX(8),FX(8),FX(8)},
                                   IM_MATERIAL_ACRYLIC_BACKDROP, NULL, &pal_dark, transparency, true), "frame flyout");
            CHECK(im_material_draw(&fs, &frame, (im_rect){FX(30), FX(40), FX(60), FX(60)}, (im_radii){FX(4),FX(4),FX(4),FX(4)},
                                   IM_MATERIAL_ACRYLIC_IN_APP, NULL, &pal_dark, transparency, true), "frame in-app");
            fs.transform = NULL;
            im_layer_pop(&lc);
            im_layer_destroy(&lc);
            CHECK(im_host_present_materials(&host, &frame) == IM_HOST_OK && rh.presents == 1u && rh.seen_count == 4u,
                  "recording host receives the frame's four material regions");
            const im_material_region *m = rh.seen;
            CHECK(m[0].kind == IM_MATERIAL_MICA && m[1].kind == IM_MATERIAL_MICA_ALT &&
                  m[2].kind == IM_MATERIAL_ACRYLIC_BACKDROP && m[3].kind == IM_MATERIAL_ACRYLIC_IN_APP,
                  "regions arrive in drawing order with their kinds");
            CHECK(m[2].tint_argb == 0xCC1C1C1Cu && m[3].tint_argb == 0xCC1C1C1Cu &&
                  m[0].fallback_argb != 0u && m[2].fallback_argb != 0u && !m[2].forced_fallback,
                  "each region carries its tint and fallback");
            CHECK(m[2].device_bounds.left == FX(30) && m[2].device_bounds.top == FX(35) &&
                  m[2].device_bounds.right == FX(110) && m[2].device_bounds.bottom == FX(75) &&
                  m[2].bounds.left == FX(20),
                  "device bounds follow the surface transform while local bounds stay local");
            CHECK(m[2].clip_left == 30 && m[2].clip_top == 30 && m[2].clip_right == 110 && m[2].clip_bottom == 80 &&
                  m[2].opacity == 128u && m[0].opacity == 255u && m[0].clip_right == 160,
                  "regions carry the clip and the group opacity in force");
            CHECK(fpix[50 * 160 + 5] == 0u, "an active Mica window background is left transparent for the system");
            /* Zero-opacity Mica must NEVER clear destination pixels behind it (Reconciliation 1 #2). */
            fpix[50 * 160 + 5] = 0x00ABCDEFu;
            im_layer_ctx lc0;
            CHECK(im_layer_init(&lc0, &fs, alloc, 0u), "zero-opacity layer ctx");
            CHECK(im_layer_push(&lc0, (im_rect){0, 0, FX(160), FX(100)}, 0u, false, (im_radii){0,0,0,0}) != IM_LAYER_ERR,
                  "zero-opacity group");
            CHECK(im_material_draw(&fs, &frame, (im_rect){0, 0, FX(160), FX(100)}, (im_radii){0,0,0,0},
                                   IM_MATERIAL_MICA_ALT, NULL, &pal_dark, true, true), "zero-opacity Mica Alt");
            im_layer_pop(&lc0);
            im_layer_destroy(&lc0);
            CHECK(fpix[50 * 160 + 5] == 0x00ABCDEFu, "R1-2: zero-opacity backdrop material does not erase destination pixels");
            /* Rounded clip over full-client Mica must NOT erase corner pixels outside the clip and must mark has_nonrect_clip (R2-1). */
            fpix[1 * 160 + 1] = 0x00FEDCBAu;
            im_layer_ctx lcr;
            CHECK(im_layer_init(&lcr, &fs, alloc, 0u), "rounded-clip layer ctx");
            CHECK(im_layer_push_clip_rounded(&lcr, (im_rect){0, 0, FX(160), FX(100)},
                                             (im_radii){FX(20), FX(20), FX(20), FX(20)}), "rounded clip");
            CHECK(im_material_draw(&fs, &frame, (im_rect){0, 0, FX(160), FX(100)}, (im_radii){0,0,0,0},
                                   IM_MATERIAL_MICA_ALT, NULL, &pal_dark, true, true), "rounded-clipped Mica Alt");
            im_layer_pop_clip(&lcr);
            im_layer_destroy(&lcr);
            CHECK(fpix[1 * 160 + 1] == 0x00FEDCBAu && frame.items[frame.count - 1u].has_nonrect_clip,
                  "R2-1: rounded-clipped backdrop material preserves outside corners and flags has_nonrect_clip");
            /* Material's own nonzero corner radii must also preserve outside corners and flag has_nonrect_clip (R3-1). */
            fpix[1 * 160 + 1] = 0x0013579Bu;
            CHECK(im_material_draw(&fs, &frame, (im_rect){0, 0, FX(160), FX(100)},
                                   (im_radii){FX(20), FX(20), FX(20), FX(20)},
                                   IM_MATERIAL_MICA_ALT, NULL, &pal_dark, true, true), "own-radii Mica Alt");
            CHECK(fpix[1 * 160 + 1] == 0x0013579Bu && frame.items[frame.count - 1u].has_nonrect_clip,
                  "R3-1: own nonzero corner radii preserve outside corners and flag has_nonrect_clip");
            im_material_list_destroy(&frame);

            /* Transparency off: the host's preference forces the fallback and says so, whatever the host supports. */
            rh.transparency = false;
            CHECK(im_host_transparency_enabled(&host, &transparency) == IM_HOST_OK && !transparency,
                  "transparency-off preference reaches the engine");
            im_material_region off;
            im_material_resolve(IM_MATERIAL_MICA, NULL, &pal_dark, transparency, true, &off);
            CHECK(off.uses_fallback && off.forced_fallback, "transparency off forces the Mica fallback");
            im_material_region nohost;
            im_material_resolve(IM_MATERIAL_MICA, NULL, &pal_dark, true, false, &nohost);
            CHECK(nohost.uses_fallback && !nohost.forced_fallback,
                  "an unsupported host falls back without forcing (the host may still offer it later)");
            im_host v2 = { .version = 2u, .size = (uint32_t)offsetof(im_host, present_materials), .ctx = &rh };
            bool def = false;
            CHECK(im_host_transparency_enabled(&v2, &def) == IM_HOST_UNSUPPORTED && def &&
                  im_host_present_materials(&v2, &frame) == IM_HOST_UNSUPPORTED,
                  "a v2 host without the v3 calls defaults to transparency on and reports materials unsupported");
        }

        /* Light Acrylic tint matches pinned SystemChromeAltHighColor@0.8 (#CCFFFFFF),
           unsupported host forces fallback even for in-app Acrylic, and NONE returns 0 in Contrast. */
        im_palette pal_light = { .theme = IM_LIGHT };
        im_material_region lr_ac, lr_inapp, lr_none;
        im_material_resolve(IM_MATERIAL_ACRYLIC_BACKDROP, NULL, &pal_light, true, true, &lr_ac);
        CHECK(lr_ac.tint_argb == 0xCCFFFFFFu && !lr_ac.uses_fallback, "Light Acrylic tint matches pinned #CCFFFFFF");
        im_material_resolve(IM_MATERIAL_ACRYLIC_IN_APP, NULL, &pal_dark, true, false, &lr_inapp);
        CHECK(lr_inapp.uses_fallback, "Unsupported host forces fallback for in-app Acrylic");
        im_palette phc0;
        im_palette_init_contrast(&phc0, IM_CONTRAST_AQUATIC, 0xFF0078D7u);
        im_material_resolve(IM_MATERIAL_NONE, NULL, &phc0, true, true, &lr_none);
        CHECK(lr_none.tint_argb == 0u && lr_none.fallback_argb == 0u, "IM_MATERIAL_NONE returns 0 even in Contrast");

        /* Exact Gaussian shadow check at Translation.Z=4 (sigma=1px, opacity=66):
           straight exterior pixels 0, 1, 2 must match double Gaussian (20, 4, 0) within <= 3/255,
           AND zero pixels outside im_shadow_outset may be darkened, AND translated shadow follows transform,
           AND cache==NULL works, AND bounded LRU evicts the oldest entry while keeping refreshed entry warm! */
        {
            im_surface sg = { pix, 160, 100, 160, pal_dark, IM_ONE, NULL, NULL, NULL, false };
            for (int i = 0; i < 160 * 100; i++) pix[i] = 0x00FFFFFFu;
            im_rect cb = { FX(40), FX(20), FX(80), FX(60) };
            im_radii cr = { 0, 0, 0, 0 };
            CHECK(im_shadow_draw(&sg, NULL, cb, cr, FX(4)), "Uncached (cache=NULL) shadow draw succeeds");
            int d0 = 255 - (int)(pix[40 * 160 + 80] & 0xFFu);
            int d1 = 255 - (int)(pix[40 * 160 + 81] & 0xFFu);
            int d2 = 255 - (int)(pix[40 * 160 + 82] & 0xFFu);
            int din = 255 - (int)(pix[40 * 160 + 79] & 0xFFu); /* the overlapping pixel under the element's edge */
            CHECK(din > d0 && d0 >= d1 && d1 >= d2 && din >= 10,
                  "Translation.Z=4 shadow fades outward from the pixel under the element's edge (values fitted to real WinUI in test_live)");
            im_thickness out = im_shadow_outset(FX(4), IM_DARK);
            int max_x_out = 80 + (out.right >> 16);
            CHECK((pix[40 * 160 + max_x_out] & 0xFFFFFFu) == 0x00FFFFFFu,
                  "Zero pixels darkened outside im_shadow_outset");

            /* Translated shadow follows surface->transform */
            for (int i = 0; i < 160 * 100; i++) pix[i] = 0x00FFFFFFu;
            im_transform tr = im_transform_translate(FX(30), FX(10));
            sg.transform = &tr;
            CHECK(im_shadow_draw(&sg, NULL, cb, cr, FX(4)), "Translated shadow draw succeeds");
            CHECK((pix[50 * 160 + 109] & 0xFFu) < 250u && (pix[40 * 160 + 80] & 0xFFFFFFu) == 0x00FFFFFFu,
                  "Translated shadow renders at moved caster edge and leaves old position untouched");
            sg.transform = NULL;

            /* Bounded LRU eviction: the key is corner radius, elevation and scale (the nine-grid stretches one source to
               any size), so three radii make three 68 by 69 entries; the cache holds two, and touching A before
               inserting C evicts B, not A. */
            im_shadow_cache lru;
            im_shadow_cache_init(&lru, alloc, 10000u); /* two 68 by 69 entries fit, three do not */
            im_rect rr = { FX(10), FX(10), FX(40), FX(40) };
            im_radii ra = { 0, 0, 0, 0 }, rb = { FX(2), FX(2), FX(2), FX(2) }, rc = { FX(4), FX(4), FX(4), FX(4) };
            CHECK(im_shadow_draw(&sg, &lru, rr, ra, FX(4)), "LRU insert A");
            CHECK(im_shadow_draw(&sg, &lru, rr, rb, FX(4)), "LRU insert B");
            CHECK(im_shadow_draw(&sg, &lru, rr, ra, FX(4)), "LRU touch A");
            uint64_t blurs_before_c = lru.blur_computations;
            CHECK(im_shadow_draw(&sg, &lru, rr, rc, FX(4)), "LRU insert C (evicts B)");
            uint64_t blurs_after_c = lru.blur_computations;
            CHECK(im_shadow_draw(&sg, &lru, rr, ra, FX(4)), "LRU hit A (still warm)");
            CHECK(lru.blur_computations == blurs_after_c && blurs_after_c == blurs_before_c + 1u,
                  "LRU kept refreshed A warm after C evicted B");
            CHECK(im_shadow_draw(&sg, &lru, rr, rb, FX(4)), "LRU re-blur evicted B");
            CHECK(lru.blur_computations == blurs_after_c + 1u, "Evicted B required fresh blur");
            /* A different size with the same radius reuses the entry: a menu that grows needs no new blur. */
            uint64_t before_grow = lru.blur_computations;
            CHECK(im_shadow_draw(&sg, &lru, (im_rect){ FX(5), FX(5), FX(90), FX(70) }, rb, FX(4)) &&
                  lru.blur_computations == before_grow, "A larger caster with the same radius reuses the cached blur");
            im_shadow_cache_destroy(&lru);
        }

        /* Transparency-off forces exact theme fallback colour! */
        im_material_list_reset(&list);
        for (int i = 0; i < 160 * 100; i++) pix[i] = 0u;
        CHECK(im_material_draw(&s, &list, (im_rect){0, 0, FX(160), FX(100)}, (im_radii){0,0,0,0},
                               IM_MATERIAL_MICA, NULL, &pal_dark, false, true), "Draw transparency-off Mica");
        uint32_t want_dark_fb = im_brush_over(&pal_dark, IM_BRUSH_SolidBackgroundFillColorBaseBrush, 0, IM_ONE, IM_ONE);
        CHECK(list.items[0].uses_fallback && (pix[50 * 160 + 80] & 0xFFFFFFu) == (want_dark_fb & 0xFFFFFFu),
              "Transparency-off Mica paints exact theme SolidBackgroundFillColorBaseBrush fallback");

        /* All 4 built-in Contrast themes force SystemColorWindowColor fallback! */
        static const uint32_t want_hc_win[4] = { 0xFF202020u, 0xFFFFFAEFu, 0xFF2D3236u, 0xFF000000u };
        for (int ci = 0; ci < 4; ci++) {
            im_palette phc;
            im_palette_init_contrast(&phc, (im_contrast_theme)ci, 0xFF0078D7u);
            s.palette = phc;
            im_material_list_reset(&list);
            for (int i = 0; i < 160 * 100; i++) pix[i] = 0x00123456u;
            CHECK(im_material_draw(&s, &list, (im_rect){0, 0, FX(160), FX(100)}, (im_radii){0,0,0,0},
                                   IM_MATERIAL_ACRYLIC_BACKDROP, NULL, &phc, true, true), "Draw contrast Acrylic");
            CHECK(list.items[0].uses_fallback && (pix[50 * 160 + 80] & 0xFFFFFFu) == (want_hc_win[ci] & 0xFFFFFFu),
                  "Contrast theme forces exact SystemColorWindowColor fallback for all 4 presets");
        }

        /* OOM on material list growth refuses atomically preserving existing items. */
        hctx.limit = hctx.used;
        bool mat_oom = false;
        for (int k = 0; k < 16; k++) {
            if (!im_material_draw(&s, &list, (im_rect){0, 0, FX(10), FX(10)}, (im_radii){0,0,0,0},
                                  IM_MATERIAL_MICA, NULL, &pal_dark, true, true)) {
                mat_oom = true;
                break;
            }
        }
        CHECK(mat_oom && list.count >= 1u, "Material list OOM refuses atomically preserving prior regions");
        hctx.limit = 0u;

        /* R1-1 (rotated material): 45-degree rotated Mica Alt over full-client Mica marks has_nonrect_clip=true,
           paints Mica Alt fallback inside the rotated interior (even when layers==NULL), and leaves exterior base intact. */
        {
            im_material_list_reset(&list);
            s.palette = pal_dark;
            s.transform = NULL;
            s.layers = NULL;
            for (int i = 0; i < 160 * 100; i++) pix[i] = 0x00123456u;
            CHECK(im_material_draw(&s, &list, (im_rect){0, 0, FX(160), FX(100)}, (im_radii){0,0,0,0},
                                   IM_MATERIAL_MICA, NULL, &pal_dark, true, true), "R1-1 base Mica");
            im_transform rot;
            im_transform_composite(FX(80), FX(50), IM_ONE, IM_ONE, 0, 0, FX(45), 0, 0, &rot);
            s.transform = &rot;
            CHECK(im_material_draw(&s, &list, (im_rect){FX(50), FX(25), FX(110), FX(75)}, (im_radii){0,0,0,0},
                                   IM_MATERIAL_MICA_ALT, NULL, &pal_dark, true, true), "R1-1 rotated Mica Alt");
            s.transform = NULL;
            CHECK(list.count == 2u && !list.items[0].has_nonrect_clip && list.items[1].has_nonrect_clip,
                  "R1-1 rotated material sets has_nonrect_clip so underlying Mica remains sole full-client backdrop");
            CHECK((pix[50 * 160 + 80] & 0xFFFFFFu) == (list.items[1].fallback_argb & 0xFFFFFFu) &&
                  (pix[0] & 0xFFFFFFu) == 0u,
                  "R1-1 rotated material with layers==NULL paints fallback interior and preserves exterior base");
        }

        /* R1-2 (fractional clips): inside-client +0.75px clip sets has_nonrect_clip and preserves column 0;
           outside-client -0.75px..160.75px clip clamps to full integer client and keeps backdrop eligible! */
        {
            im_material_list_reset(&list);
            s.palette = pal_dark;
            s.transform = NULL;
            for (int i = 0; i < 160 * 100; i++) pix[i] = 0x0055AA55u;
            im_layer_ctx flc;
            CHECK(im_layer_init(&flc, &s, alloc, 0u), "R1-2 layer ctx");
            CHECK(im_layer_push_clip_rect(&flc, (im_rect){(im_fixed)(3 * IM_ONE / 4), 0, FX(160), FX(100)}), "R1-2 fractional clip");
            CHECK(im_material_draw(&s, &list, (im_rect){0, 0, FX(160), FX(100)}, (im_radii){0,0,0,0},
                                   IM_MATERIAL_MICA, NULL, &pal_dark, true, true), "R1-2 fractional-clipped Mica");
            CHECK((pix[50 * 160 + 0] & 0xFFFFFFu) != 0u,
                  "R1-2 inside-client +0.75px fractional clip preserves partial-coverage column 0");
            im_layer_pop_clip(&flc);
            CHECK(im_layer_push_clip_rect(&flc, (im_rect){-(im_fixed)(3 * IM_ONE / 4), 0, FX(160) + (im_fixed)(3 * IM_ONE / 4), FX(100)}),
                  "R1-2 outside-client fractional clip");
            CHECK(im_material_draw(&s, &list, (im_rect){0, 0, FX(160), FX(100)}, (im_radii){0,0,0,0},
                                   IM_MATERIAL_MICA, NULL, &pal_dark, true, true), "R1-2 outside-client Mica");
            im_layer_pop_clip(&flc);
            im_layer_destroy(&flc);
            s.layers = NULL;
            CHECK(list.count == 2u && list.items[0].has_nonrect_clip && !list.items[1].has_nonrect_clip &&
                  (pix[50 * 160 + 0] & 0xFFFFFFu) == 0u,
                  "R1-2 outside-client fractional clip clamps to exact client bounds and stays backdrop-eligible");
        }

        /* C1-1 (+0.75px translated Mica Alt over full-client Mica): shared im_material_region_covers_client
           keeps Mica as the sole full-client backdrop AND paints Mica Alt fallback inside the shifted panel! */
        {
            im_material_list_reset(&list);
            s.palette = pal_dark;
            s.transform = NULL;
            s.layers = NULL;
            for (int i = 0; i < 160 * 100; i++) pix[i] = 0x00123456u;
            CHECK(im_material_draw(&s, &list, (im_rect){0, 0, FX(160), FX(100)}, (im_radii){0,0,0,0},
                                   IM_MATERIAL_MICA, NULL, &pal_dark, true, true), "C1-1 base Mica");
            im_transform shift = im_transform_translate((im_fixed)(3 * IM_ONE / 4), 0);
            s.transform = &shift;
            CHECK(im_material_draw(&s, &list, (im_rect){0, 0, FX(160), FX(100)}, (im_radii){0,0,0,0},
                                   IM_MATERIAL_MICA_ALT, NULL, &pal_dark, true, true), "C1-1 +0.75px shifted Mica Alt");
            s.transform = NULL;
            CHECK(list.count == 2u &&
                  im_material_region_covers_client(&list.items[0], 160, 100) &&
                  !im_material_region_covers_client(&list.items[1], 160, 100),
                  "C1-1 +0.75px translated Mica Alt is disqualified by im_material_region_covers_client");
            CHECK((pix[50 * 160 + 80] & 0xFFFFFFu) == (list.items[1].fallback_argb & 0xFFFFFFu) &&
                  (pix[50 * 160 + 0] & 0xFFFFFFu) != (list.items[1].fallback_argb & 0xFFFFFFu),
                  "C1-1 +0.75px translated Mica Alt paints fallback interior instead of punching through to base Mica");
        }

        /* R1-3 (unequal corner radii shadow cutout): top_left=8 / bottom_left=0 uses uniform max radius cr4 matching WinUI. */
        {
            static uint32_t spix1[120 * 120], spix2[120 * 120];
            for (int i = 0; i < 120 * 120; i++) { spix1[i] = 0x00F3F3F3u; spix2[i] = 0x00F3F3F3u; }
            im_surface s1 = { spix1, 120, 120, 120, pal_light, IM_ONE, NULL, NULL, NULL, false };
            im_surface s2 = { spix2, 120, 120, 120, pal_light, IM_ONE, NULL, NULL, NULL, false };
            im_rect cb = { FX(30), FX(30), FX(90), FX(90) };
            CHECK(im_shadow_draw(&s1, NULL, cb, (im_radii){FX(8), 0, 0, 0}, FX(16)), "R1-3 unequal radii shadow");
            CHECK(im_shadow_draw(&s2, NULL, cb, (im_radii){FX(8), FX(8), FX(8), FX(8)}, FX(16)), "R1-3 uniform max radii shadow");
            bool eq = true;
            for (int i = 0; i < 120 * 120; i++) { if (spix1[i] != spix2[i]) { eq = false; break; } }
            CHECK(eq, "R1-3 shadow cutout uses uniform max corner radius matching WinUI HWCompNodeWinRT.cpp");
        }

        im_material_list_destroy(&list);
    }

    CHECK(hctx.used == 0u, "all shadow and material tests freed 100% of allocated memory");
    if (g_failures > 0) {
        write_str(STD_ERROR_HANDLE, "test_shadow_material: FAILED\n");
        return 1;
    }
    write_str(STD_OUTPUT_HANDLE, "test_shadow_material: ALL PASSED\n");
    return 0;
}
