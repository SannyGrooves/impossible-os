/* Tier-0 freestanding verification fixture for ui/path.{h,c}, ui/gradient.{h,c}, and compiled Path templates. */
#include <impossible/base.h>
#include <windows.h>
#include "dirty.h"
#include "gradient.h"
#include "input.h"
#include "layer.h"
#include "layout.h"
#include "path.h"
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
    bool fail_next;
    size_t limit;
    size_t used;
} heap_ctx;

static void *h_alloc(void *vctx, size_t size) {
    heap_ctx *c = (heap_ctx *)vctx;
    if (c->fail_next) return NULL;
    if (c->limit > 0 && c->used + size > c->limit) return NULL;
    void *p = HeapAlloc(c->heap, 0, size ? size : 1);
    if (p) c->used += size;
    return p;
}

static void *h_realloc(void *vctx, void *ptr, size_t old_size, size_t new_size) {
    heap_ctx *c = (heap_ctx *)vctx;
    if (c->fail_next) return NULL;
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

static uint32_t rng_next(uint32_t *s) {
    uint32_t x = *s;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *s = x;
    return x;
}

static int abs_i(int v) { return v < 0 ? -v : v; }

int im_main(void) {
    heap_ctx hctx = { GetProcessHeap(), false, 0u, 0u };
    im_allocator alloc = { h_alloc, h_realloc, h_free, &hctx };
    im_palette pal = { IM_DARK, { 0xFF0078D4u, 0xFF005A9Eu, 0xFF106EBEu, 0xFF4CC2FFu, 0xFF99EBFFu, 0xFF003E6Bu, 0xFF002050u } };

    /* 1. Known-answer analytic horizontal coverage test: x = 7/256 (0x0700 in 16.16) rounds to 7/255. */
    {
        uint32_t pix[4 * 2];
        for (int i = 0; i < 8; i++) pix[i] = 0x00000000u;
        im_surface s = { pix, 4, 2, 4, pal, IM_ONE, NULL, NULL, NULL, false };
        im_path p;
        im_path_init(&p, alloc, IM_FILL_NON_ZERO);
        im_fixed x_edge = (7 * IM_ONE) / 256; /* exact 7/256 */
        im_path_move_to(&p, 0, 0);
        im_path_cubic_to(&p, x_edge / 3, 0, (2 * x_edge) / 3, 0, x_edge, 0);
        im_path_line_to(&p, x_edge, FX(2));
        im_path_line_to(&p, 0, FX(2));
        im_path_close(&p);
        im_path_data pd = im_path_view(&p);
        CHECK(im_path_fill_argb(&s, alloc, &pd, 0xFFFFFFFFu), "fill 7/256 sliver");
        int r0 = (int)((pix[0] >> 16) & 0xFFu);
        CHECK(r0 == 7, "analytic horizontal coverage of 7/256 sliver equals 7 (not 0)");
        CHECK((pix[1] & 0x00FFFFFFu) == 0u, "pixel right of 7/256 sliver stays 0");
        im_path_destroy(&p);

        /* Subtle quadratic curve M0,0 Q0.0625,0.5 0,1 Z: chord has 0 coverage, curve has exact 5/255. */
        for (int i = 0; i < 8; i++) pix[i] = 0x00000000u;
        im_path pq;
        im_path_init(&pq, alloc, IM_FILL_NON_ZERO);
        im_path_move_to(&pq, 0, 0);
        im_path_quad_to(&pq, IM_ONE / 16, IM_ONE / 2, 0, IM_ONE);
        im_path_close(&pq);
        im_path_data pdq = im_path_view(&pq);
        CHECK(im_path_fill_argb(&s, alloc, &pdq, 0xFFFFFFFFu), "fill subtle quadratic M0,0 Q0.0625,0.5 0,1 Z");
        int rq0 = (int)((pix[0] >> 16) & 0xFFu);
        CHECK(rq0 == 5, "subtle quadratic M0,0 Q0.0625,0.5 0,1 Z covers exact 5/255");
        im_path_destroy(&pq);
    }

    /* 2. 1,000 random cubic and quadratic paths (500 EvenOdd, 500 NonZero) dumped on 16x16 for Python oracle. */
    {
        uint32_t rng = 0x13572468u;
        uint32_t pix[16 * 16];
        im_surface s = { pix, 16, 16, 16, pal, IM_ONE, NULL, NULL, NULL, false };
        for (int idx = 0; idx < 1000; idx++) {
            im_fill_rule rule = (idx & 1) ? IM_FILL_NON_ZERO : IM_FILL_EVEN_ODD;
            bool use_cubic = ((idx / 2) & 1) != 0;
            for (int i = 0; i < 256; i++) pix[i] = 0x00000000u;
            im_path p;
            im_path_init(&p, alloc, rule);
            /* Generate 3 curves forming a closed loop in [1..15] x [1..15] with 1/4-px coordinates. */
            im_fixed pts[10][2];
            int npts = use_cubic ? 9 : 6;
            for (int k = 0; k < npts; k++) {
                pts[k][0] = (im_fixed)(((rng_next(&rng) % 56u) + 4u) * (IM_ONE / 4));
                pts[k][1] = (im_fixed)(((rng_next(&rng) % 56u) + 4u) * (IM_ONE / 4));
            }
            im_path_move_to(&p, pts[0][0], pts[0][1]);
            if (use_cubic) {
                im_path_cubic_to(&p, pts[1][0], pts[1][1], pts[2][0], pts[2][1], pts[3][0], pts[3][1]);
                im_path_cubic_to(&p, pts[4][0], pts[4][1], pts[5][0], pts[5][1], pts[6][0], pts[6][1]);
                im_path_cubic_to(&p, pts[7][0], pts[7][1], pts[8][0], pts[8][1], pts[0][0], pts[0][1]);
            } else {
                im_path_quad_to(&p, pts[1][0], pts[1][1], pts[2][0], pts[2][1]);
                im_path_quad_to(&p, pts[3][0], pts[3][1], pts[4][0], pts[4][1]);
                im_path_quad_to(&p, pts[5][0], pts[5][1], pts[0][0], pts[0][1]);
            }
            im_path_close(&p);
            im_path_data pd = im_path_view(&p);
            CHECK(im_path_fill_argb(&s, alloc, &pd, 0xFFFFFFFFu), "fill random path");
            im_path_destroy(&p);

            /* Emit full 256-pixel row for ALL 1,000 random paths so every pixel of the corpus is oracle-checked. */
            write_str(STD_OUTPUT_HANDLE, "RPATH ");
            write_i64(STD_OUTPUT_HANDLE, (int64_t)rule); write_str(STD_OUTPUT_HANDLE, " ");
            write_i64(STD_OUTPUT_HANDLE, use_cubic ? 3 : 2); write_str(STD_OUTPUT_HANDLE, " ");
            write_i64(STD_OUTPUT_HANDLE, npts);
            for (int k = 0; k < npts; k++) {
                write_str(STD_OUTPUT_HANDLE, " "); write_i64(STD_OUTPUT_HANDLE, pts[k][0]);
                write_str(STD_OUTPUT_HANDLE, " "); write_i64(STD_OUTPUT_HANDLE, pts[k][1]);
            }
            write_str(STD_OUTPUT_HANDLE, " :");
            for (int i = 0; i < 256; i++) {
                write_str(STD_OUTPUT_HANDLE, " ");
                write_i64(STD_OUTPUT_HANDLE, (int64_t)((pix[i] >> 16) & 0xFFu));
            }
            write_str(STD_OUTPUT_HANDLE, "\n");
        }
    }

    /* 3. Quarter ring (90 degrees, 0 -> 90 deg, +X to +Y) at EVERY integer size from 8 to 128 pixels (121 diameters). */
    {
        static uint32_t ring_pix[160 * 160];
        int checked_diameters = 0;

        for (int sz = 8; sz <= 128; sz++) {
            int dim = sz + 24;
            int half = dim / 2;
            im_fixed cx = FX(half);
            im_fixed cy = FX(half);
            /* Exact half-pixel radius for odd diameters (e.g. sz=9 -> r=4.5 px). */
            im_fixed r = ((im_fixed)sz * IM_ONE) / 2;
            im_fixed thick = (sz >= 16) ? FX(sz / 8) : FX(2);
            im_fixed half_t = thick / 2;
            im_fixed inner = (r > half_t) ? (r - half_t) : 0;
            im_fixed outer = r + half_t;
            /* Tolerance bands in Q16 (1.25 px margin for AA + flat-cap curve discretization). */
            int64_t margin = (5LL * IM_ONE) / 4;
            int64_t hole_lim = (inner > margin) ? (inner - margin) : 0;
            int64_t solid_in = inner + margin;
            int64_t solid_out = (outer > margin) ? (outer - margin) : 0;
            int64_t out_lim = outer + margin;
            int64_t hole_lim2 = hole_lim * hole_lim;
            int64_t solid_in2 = solid_in * solid_in;
            int64_t solid_out2 = solid_out * solid_out;
            int64_t out_lim2 = out_lim * out_lim;

            /* Continuous centerline band: every quadrant-1 pixel within [inner + 0.5, outer - 0.5]
               (which is non-empty even at thick=2, spanning [r-0.5, r+0.5]) must be heavily covered (>= 128). */
            int64_t half_px = IM_ONE / 2;
            int64_t band_in = inner + half_px;
            int64_t band_out = (outer > half_px) ? (outer - half_px) : 0;
            int64_t band_in2 = band_in * band_in;
            int64_t band_out2 = band_out * band_out;

            /* Helper pass 0: real 90-degree quarter ring (must pass all checks).
               At sz=16 (2 px stroke), sz=33 (odd diameter), and sz=64 (even diameter), also run negative probes proving
               truncated sweeps (15..75 deg, 0..60 deg), wrong radii (r-3, r+3), overshoot (-10..100 deg, sweep 110),
               and a symmetric mid-arc gap (0..25 + 43..47 + 65..90 deg) are caught! */
            int probes = (sz == 16 || sz == 33 || sz == 64) ? 7 : 1;
            for (int pr = 0; pr < probes; pr++) {
                im_fixed pr_r = r;
                im_fixed pr_a0 = 0, pr_sweep = FX(90);
                if (pr == 1) { pr_a0 = FX(15); pr_sweep = FX(60); }       /* symmetric short sweep around 45 deg */
                else if (pr == 2) { pr_a0 = 0; pr_sweep = FX(60); }       /* missing 90 deg end */
                else if (pr == 3) { pr_r = r - FX(3); }                   /* wrong radius (too small) */
                else if (pr == 4) { pr_r = r + FX(3); }                   /* wrong radius (too large) */
                else if (pr == 5) { pr_a0 = FX(-10); pr_sweep = FX(110); } /* overshooting (-10..100 deg) beyond 0..90 */

                for (int i = 0; i < dim * dim; i++) ring_pix[i] = 0x00000000u;
                im_surface s = { ring_pix, dim, dim, dim, pal, IM_ONE, NULL, NULL, NULL, false };

                im_path p;
                im_path_init(&p, alloc, IM_FILL_NON_ZERO);
                if (pr == 6) {
                    /* Symmetric broken arc hitting 0, 45, and 90 deg while leaving gaps at 25..43 and 47..65 deg. */
                    CHECK(im_path_arc_angles(&p, cx, cy, r, r, 0, FX(25), true), "broken arc part 1");
                    CHECK(im_path_arc_angles(&p, cx, cy, r, r, FX(43), FX(4), true), "broken arc part 2");
                    CHECK(im_path_arc_angles(&p, cx, cy, r, r, FX(65), FX(25), true), "broken arc part 3");
                } else {
                    CHECK(im_path_arc_angles(&p, cx, cy, pr_r, pr_r, pr_a0, pr_sweep, true), "quarter arc angles");
                }
                im_stroke_style st = { thick, IM_CAP_FLAT, IM_CAP_FLAT, IM_CAP_FLAT, IM_JOIN_ROUND, FX(10), NULL, 0u, 0 };
                im_path_data pd = im_path_view(&p);
                CHECK(im_path_stroke_argb(&s, alloc, &pd, &st, 0xFFFFFFFFu), "stroke quarter ring");
                im_path_destroy(&p);

                int outside_quad = 0, hole_leak = 0, outer_leak = 0, solid_miss = 0, band_checked = 0, band_miss = 0, asym = 0;
                for (int y = 0; y < dim; y++) {
                    int64_t dy = (int64_t)FX(y) + (IM_ONE / 2) - (int64_t)cy;
                    for (int x = 0; x < dim; x++) {
                        int64_t dx = (int64_t)FX(x) + (IM_ONE / 2) - (int64_t)cx;
                        uint32_t c = ring_pix[y * dim + x] & 0xFFu;
                        if (x < half - 1 || y < half - 1) {
                            if (c > 0u) outside_quad++;
                            continue;
                        }
                        if (x >= half && y >= half) {
                            int64_t d2 = dx * dx + dy * dy;
                            if (hole_lim > 0 && d2 < hole_lim2 && c > 0u) hole_leak++;
                            if (d2 > out_lim2 && c > 0u) outer_leak++;
                            if (band_out > band_in && d2 >= band_in2 && d2 <= band_out2 &&
                                dx >= half_px && dy >= half_px) {
                                band_checked++;
                                if (c < 128u) band_miss++;
                            }
                            if (solid_out > solid_in && d2 > solid_in2 && d2 < solid_out2 &&
                                dx >= margin && dy >= margin && c < 250u) {
                                solid_miss++;
                            }
                        }
                    }
                }
                /* Endpoint checks right next to 0 deg (y = half, x near cx + r) and 90 deg (x = half, y near cy + r),
                   plus clean stop across the flat cap (<= 2/255 at -1 px for chord tangent rounding, 0 at -2 px) and 45 deg midpoint. */
                int rx_idx = half + (int)(r >> 16);
                uint32_t end0 = ring_pix[half * dim + rx_idx] & 0xFFu;
                uint32_t end90 = ring_pix[rx_idx * dim + half] & 0xFFu;
                uint32_t pre0 = ring_pix[(half - 1) * dim + rx_idx] & 0xFFu;
                uint32_t pre90 = ring_pix[rx_idx * dim + (half - 1)] & 0xFFu;
                uint32_t pre0_far = ring_pix[(half - 2) * dim + rx_idx] & 0xFFu;
                uint32_t pre90_far = ring_pix[rx_idx * dim + (half - 2)] & 0xFFu;
                /* 45-degree point: r * 46341 / 65536 (~r / sqrt(2)). */
                int r45 = (int)((((int64_t)r * 46341LL) >> 32));
                uint32_t mid45 = ring_pix[(half + r45) * dim + (half + r45)] & 0xFFu;

                for (int dy = 0; dy < half; dy++) {
                    for (int dx = dy + 1; dx < half; dx++) {
                        int a = (int)(ring_pix[(half + dy) * dim + (half + dx)] & 0xFFu);
                        int b = (int)(ring_pix[(half + dx) * dim + (half + dy)] & 0xFFu);
                        if (abs_i(a - b) > 8) asym++;
                    }
                }
                bool ring_ok = (outside_quad == 0) && (hole_leak == 0) && (outer_leak == 0) &&
                               (band_checked > 0) && (band_miss == 0) && (solid_miss == 0) && (asym == 0) &&
                               (end0 >= 128u) && (end90 >= 128u) && (mid45 >= 128u) &&
                               (pre0 <= 2u) && (pre90 <= 2u) && (pre0_far == 0u) && (pre90_far == 0u);
                if (pr == 0) {
                    if (!ring_ok) {
                        write_str(STD_ERROR_HANDLE, "RING_FAIL sz="); write_i64(STD_ERROR_HANDLE, sz);
                        write_str(STD_ERROR_HANDLE, " oq="); write_i64(STD_ERROR_HANDLE, outside_quad);
                        write_str(STD_ERROR_HANDLE, " hl="); write_i64(STD_ERROR_HANDLE, hole_leak);
                        write_str(STD_ERROR_HANDLE, " ol="); write_i64(STD_ERROR_HANDLE, outer_leak);
                        write_str(STD_ERROR_HANDLE, " bc="); write_i64(STD_ERROR_HANDLE, band_checked);
                        write_str(STD_ERROR_HANDLE, " bm="); write_i64(STD_ERROR_HANDLE, band_miss);
                        write_str(STD_ERROR_HANDLE, " sm="); write_i64(STD_ERROR_HANDLE, solid_miss);
                        write_str(STD_ERROR_HANDLE, " as="); write_i64(STD_ERROR_HANDLE, asym);
                        write_str(STD_ERROR_HANDLE, " e0="); write_i64(STD_ERROR_HANDLE, end0);
                        write_str(STD_ERROR_HANDLE, " e9="); write_i64(STD_ERROR_HANDLE, end90);
                        write_str(STD_ERROR_HANDLE, " m4="); write_i64(STD_ERROR_HANDLE, mid45);
                        write_str(STD_ERROR_HANDLE, " p0="); write_i64(STD_ERROR_HANDLE, pre0);
                        write_str(STD_ERROR_HANDLE, " p9="); write_i64(STD_ERROR_HANDLE, pre90);
                        write_str(STD_ERROR_HANDLE, "\n");
                    }
                    CHECK(ring_ok, "quarter ring matches endpoints, radial band, and symmetry at every diameter 8..128");
                } else {
                    CHECK(!ring_ok, "quarter ring verifier rejects truncated sweep, mid-arc gap, overshoot, or wrong radius");
                }
            }
            checked_diameters++;
        }
        CHECK(checked_diameters == 121, "verified all 121 quarter-ring diameters 8..128 inclusive");
    }

    /* 4. Endpoint elliptical arcs (all 4 large_arc/sweep combos, rotated unequal radii, undersized, zero, coincident). */
    {
        uint32_t pix[48 * 48];
        im_surface s = { pix, 48, 48, 48, pal, IM_ONE, NULL, NULL, NULL, false };
        int counts[4] = { 0, 0, 0, 0 };
        uint32_t p_lo[4], p_hi[4], p_far_lo[4], p_far_hi[4];
        for (int combo = 0; combo < 4; combo++) {
            bool la = (combo & 2) != 0;
            bool sw = (combo & 1) != 0;
            for (int i = 0; i < 48 * 48; i++) pix[i] = 0u;
            im_path p;
            im_path_init(&p, alloc, IM_FILL_NON_ZERO);
            im_path_move_to(&p, FX(14), FX(24));
            im_path_arc_to(&p, FX(12), FX(8), FX(25), la, sw, FX(34), FX(24));
            im_path_close(&p);
            im_path_data pd = im_path_view(&p);
            CHECK(im_path_fill_argb(&s, alloc, &pd, 0xFFFFFFFFu), "fill endpoint arc combo");
            for (int i = 0; i < 48 * 48; i++) if ((pix[i] & 0xFFu) > 128u) counts[combo]++;
            p_lo[combo] = pix[27 * 48 + 24] & 0xFFu;
            p_hi[combo] = pix[20 * 48 + 24] & 0xFFu;
            p_far_lo[combo] = pix[33 * 48 + 25] & 0xFFu;
            p_far_hi[combo] = pix[14 * 48 + 23] & 0xFFu;
            im_path_destroy(&p);
        }
        CHECK(counts[0] > 0 && counts[1] > 0 && counts[2] > counts[0] && counts[3] > counts[1],
              "large_arc=1 combos cover more area than large_arc=0 combos");
        /* Side-specific pixel proof for every (large_arc, sweep) pair:
           combo 0 (la=0, sw=0): small arc below chord; combo 1 (la=0, sw=1): small arc above chord;
           combo 2 (la=1, sw=0): large arc below chord; combo 3 (la=1, sw=1): large arc above chord. */
        CHECK(p_lo[0] > 200u && p_hi[0] == 0u && p_far_lo[0] == 0u && p_far_hi[0] == 0u,
              "endpoint arc (la=0, sw=0) bends small below chord");
        CHECK(p_hi[1] > 200u && p_lo[1] == 0u && p_far_lo[1] == 0u && p_far_hi[1] == 0u,
              "endpoint arc (la=0, sw=1) bends small above chord");
        CHECK(p_far_lo[2] > 200u && p_lo[2] > 200u && p_hi[2] == 0u && p_far_hi[2] == 0u,
              "endpoint arc (la=1, sw=0) bends large below chord");
        CHECK(p_far_hi[3] > 200u && p_hi[3] > 200u && p_lo[3] == 0u && p_far_lo[3] == 0u,
              "endpoint arc (la=1, sw=1) bends large above chord");

        /* Undersized radii (2, 2 for distance 20 -> auto-scaled to radius 10), zero radius (line), coincident (no-op). */
        for (int i = 0; i < 48 * 48; i++) pix[i] = 0u;
        im_path p;
        im_path_init(&p, alloc, IM_FILL_NON_ZERO);
        im_path_move_to(&p, FX(14), FX(24));
        im_path_arc_to(&p, FX(2), FX(2), 0, false, true, FX(34), FX(24)); /* sweep=true goes clockwise UP through (24, 14) */
        im_path_arc_to(&p, 0, FX(5), 0, false, true, FX(14), FX(24)); /* zero rx -> straight chord back */
        im_path_arc_to(&p, FX(5), FX(5), 0, false, true, FX(14), FX(24)); /* coincident -> no-op */
        im_path_close(&p);
        im_path_data pd = im_path_view(&p);
        CHECK(im_path_fill_argb(&s, alloc, &pd, 0xFFFFFFFFu), "fill undersized + zero + coincident arc");
        CHECK((pix[20 * 48 + 24] & 0xFFu) > 200u, "undersized arc auto-scaled to semicircle covers (24, 20)");
        im_path_destroy(&p);

        /* Open stroked zero-radius arc (no Close) MUST draw a straight line segment from (4,10) to (20,10). */
        for (int i = 0; i < 48 * 48; i++) pix[i] = 0u;
        im_path pz;
        im_path_init(&pz, alloc, IM_FILL_NON_ZERO);
        im_path_move_to(&pz, FX(4), FX(10));
        im_path_arc_to(&pz, 0, FX(5), 0, false, true, FX(20), FX(10));
        im_path_data pdz = im_path_view(&pz);
        im_stroke_style stz = { FX(2), IM_CAP_FLAT, IM_CAP_FLAT, IM_CAP_FLAT, IM_JOIN_MITER, FX(10), NULL, 0u, 0 };
        CHECK(im_path_stroke_argb(&s, alloc, &pdz, &stz, 0xFFFFFFFFu), "stroke open zero-radius arc");
        CHECK((pix[10 * 48 + 12] & 0xFFu) > 200u && (pix[6 * 48 + 12] & 0xFFu) == 0u && (pix[14 * 48 + 12] & 0xFFu) == 0u,
              "open stroked zero-radius arc draws straight chord line at (12, 10)");
        im_path_destroy(&pz);
    }

    /* 5. Nested same- vs opposite-winding contours (NonZero vs EvenOdd) + implicit fill closure vs open stroke caps. */
    {
        uint32_t pix[32 * 32];
        im_surface s = { pix, 32, 32, 32, pal, IM_ONE, NULL, NULL, NULL, false };
        /* Two concentric CW squares: outer [4,28], inner [10,22]. */
        im_path p_same;
        im_path_init(&p_same, alloc, IM_FILL_NON_ZERO);
        im_path_move_to(&p_same, FX(4), FX(4)); im_path_line_to(&p_same, FX(28), FX(4));
        im_path_line_to(&p_same, FX(28), FX(28)); im_path_line_to(&p_same, FX(4), FX(28)); im_path_close(&p_same);
        im_path_move_to(&p_same, FX(10), FX(10)); im_path_line_to(&p_same, FX(22), FX(10));
        im_path_line_to(&p_same, FX(22), FX(22)); im_path_line_to(&p_same, FX(10), FX(22)); im_path_close(&p_same);

        for (int i = 0; i < 1024; i++) pix[i] = 0u;
        im_path_data pd_nz = im_path_view(&p_same);
        im_path_fill_argb(&s, alloc, &pd_nz, 0xFFFFFFFFu);
        CHECK((pix[16 * 32 + 16] & 0xFFu) == 255u, "same-winding nested contour is filled under NonZero");

        for (int i = 0; i < 1024; i++) pix[i] = 0u;
        pd_nz.fill_rule = IM_FILL_EVEN_ODD;
        im_path_fill_argb(&s, alloc, &pd_nz, 0xFFFFFFFFu);
        CHECK((pix[16 * 32 + 16] & 0xFFu) == 0u, "same-winding nested contour is hollow under EvenOdd");
        im_path_destroy(&p_same);

        /* Opposite-winding nested contour is hollow under NonZero too. */
        im_path p_opp;
        im_path_init(&p_opp, alloc, IM_FILL_NON_ZERO);
        im_path_move_to(&p_opp, FX(4), FX(4)); im_path_line_to(&p_opp, FX(28), FX(4));
        im_path_line_to(&p_opp, FX(28), FX(28)); im_path_line_to(&p_opp, FX(4), FX(28)); im_path_close(&p_opp);
        im_path_move_to(&p_opp, FX(10), FX(10)); im_path_line_to(&p_opp, FX(10), FX(22));
        im_path_line_to(&p_opp, FX(22), FX(22)); im_path_line_to(&p_opp, FX(22), FX(10)); im_path_close(&p_opp);
        for (int i = 0; i < 1024; i++) pix[i] = 0u;
        im_path_data pd_opp = im_path_view(&p_opp);
        im_path_fill_argb(&s, alloc, &pd_opp, 0xFFFFFFFFu);
        CHECK((pix[16 * 32 + 16] & 0xFFu) == 0u && (pix[6 * 32 + 16] & 0xFFu) == 255u,
              "opposite-winding nested contour is hollow under NonZero");
        im_path_destroy(&p_opp);

        /* Open triangle: fill closes implicitly, stroke does NOT close the 3rd edge! */
        im_path p_open;
        im_path_init(&p_open, alloc, IM_FILL_NON_ZERO);
        im_path_move_to(&p_open, FX(6), FX(6));
        im_path_line_to(&p_open, FX(26), FX(6));
        im_path_line_to(&p_open, FX(26), FX(26));
        im_path_data pd_open = im_path_view(&p_open);
        for (int i = 0; i < 1024; i++) pix[i] = 0u;
        im_path_fill_argb(&s, alloc, &pd_open, 0xFFFFFFFFu);
        CHECK((pix[12 * 32 + 20] & 0xFFu) == 255u, "open path fill closes implicitly");
        for (int i = 0; i < 1024; i++) pix[i] = 0u;
        im_stroke_style st_open = { FX(2), IM_CAP_FLAT, IM_CAP_FLAT, IM_CAP_FLAT, IM_JOIN_MITER, FX(10), NULL, 0u, 0 };
        im_path_stroke_argb(&s, alloc, &pd_open, &st_open, 0xFFFFFFFFu);
        CHECK((pix[16 * 32 + 16] & 0xFFu) == 0u, "open path stroke does not draw closing chord");
        im_path_destroy(&p_open);
    }

    /* 6. Stroke caps (Flat/Square/Round/Triangle), joins (Miter + MiterLimit fallback, Bevel, Round), dashes. */
    {
        uint32_t pix[48 * 24];
        im_surface s = { pix, 48, 24, 48, pal, IM_ONE, NULL, NULL, NULL, false };
        im_path line;
        im_path_init(&line, alloc, IM_FILL_NON_ZERO);
        im_path_move_to(&line, FX(12), FX(12));
        im_path_line_to(&line, FX(36), FX(12));
        im_path_data pd_line = im_path_view(&line);

        /* Flat cap stops at x=12; Square extends to x=8; Triangle has apex at (8,12) and empty corners at (9,8). */
        for (int i = 0; i < 48 * 24; i++) pix[i] = 0u;
        im_stroke_style st_flat = { FX(8), IM_CAP_FLAT, IM_CAP_FLAT, IM_CAP_FLAT, IM_JOIN_MITER, FX(10), NULL, 0u, 0 };
        im_path_stroke_argb(&s, alloc, &pd_line, &st_flat, 0xFFFFFFFFu);
        CHECK((pix[12 * 48 + 10] & 0xFFu) == 0u && (pix[12 * 48 + 14] & 0xFFu) == 255u, "Flat cap clips at endpoint");

        for (int i = 0; i < 48 * 24; i++) pix[i] = 0u;
        im_stroke_style st_sq = { FX(8), IM_CAP_SQUARE, IM_CAP_SQUARE, IM_CAP_FLAT, IM_JOIN_MITER, FX(10), NULL, 0u, 0 };
        im_path_stroke_argb(&s, alloc, &pd_line, &st_sq, 0xFFFFFFFFu);
        CHECK((pix[9 * 48 + 9] & 0xFFu) == 255u, "Square cap fills corner at (9, 9)");

        for (int i = 0; i < 48 * 24; i++) pix[i] = 0u;
        im_stroke_style st_tri = { FX(8), IM_CAP_TRIANGLE, IM_CAP_TRIANGLE, IM_CAP_FLAT, IM_JOIN_MITER, FX(10), NULL, 0u, 0 };
        im_path_stroke_argb(&s, alloc, &pd_line, &st_tri, 0xFFFFFFFFu);
        CHECK((pix[12 * 48 + 10] & 0xFFu) == 255u && (pix[8 * 48 + 9] & 0xFFu) == 0u, "Triangle cap tapers to apex");

        /* Odd dash array {2, 1, 1} -> doubled {2,1,1,2,1,1}, plus zero-length dot dash, plus all-zero fallback. */
        im_fixed odd_d[3] = { FX(2), FX(1), FX(1) };
        im_stroke_style st_dash = { FX(4), IM_CAP_FLAT, IM_CAP_FLAT, IM_CAP_FLAT, IM_JOIN_MITER, FX(10), odd_d, 3u, FX(1) };
        for (int i = 0; i < 48 * 24; i++) pix[i] = 0u;
        CHECK(im_path_stroke_argb(&s, alloc, &pd_line, &st_dash, 0xFFFFFFFFu), "odd dash array with offset");
        int dash_on = 0, dash_off = 0;
        for (int x = 13; x < 35; x++) {
            if ((pix[12 * 48 + x] & 0xFFu) > 200u) dash_on++;
            else if ((pix[12 * 48 + x] & 0xFFu) == 0u) dash_off++;
        }
        CHECK(dash_on > 4 && dash_off > 2, "dashed stroke produces both drawn dashes and empty gaps");

        im_fixed zero_dot[2] = { 0, FX(2) };
        im_stroke_style st_dot = { FX(4), IM_CAP_FLAT, IM_CAP_FLAT, IM_CAP_ROUND, IM_JOIN_MITER, FX(10), zero_dot, 2u, 0 };
        for (int i = 0; i < 48 * 24; i++) pix[i] = 0u;
        CHECK(im_path_stroke_argb(&s, alloc, &pd_line, &st_dot, 0xFFFFFFFFu), "zero-length round dash dots");
        CHECK((pix[12 * 48 + 12] & 0xFFu) > 200u && (pix[12 * 48 + 16] & 0xFFu) == 0u, "zero-length round dash draws dots");

        im_fixed all_zero[2] = { 0, 0 };
        im_stroke_style st_az = { FX(4), IM_CAP_FLAT, IM_CAP_FLAT, IM_CAP_FLAT, IM_JOIN_MITER, FX(10), all_zero, 2u, 0 };
        for (int i = 0; i < 48 * 24; i++) pix[i] = 0u;
        CHECK(im_path_stroke_argb(&s, alloc, &pd_line, &st_az, 0xFFFFFFFFu), "all-zero dash cycle falls back cleanly");
        CHECK((pix[12 * 48 + 24] & 0xFFu) == 255u, "all-zero dash cycle draws solid fallback");
        im_path_destroy(&line);

        /* Acute V-join: Miter with limit=10 spikes far; Miter with limit=2 falls back to Bevel. */
        im_path vee;
        im_path_init(&vee, alloc, IM_FILL_NON_ZERO);
        im_path_move_to(&vee, FX(40), FX(16));
        im_path_line_to(&vee, FX(20), FX(12));
        im_path_line_to(&vee, FX(40), FX(8));
        im_path_data pd_vee = im_path_view(&vee);
        im_stroke_style st_m10 = { FX(4), IM_CAP_FLAT, IM_CAP_FLAT, IM_CAP_FLAT, IM_JOIN_MITER, FX(10), NULL, 0u, 0 };
        im_stroke_style st_m2 = { FX(4), IM_CAP_FLAT, IM_CAP_FLAT, IM_CAP_FLAT, IM_JOIN_MITER, FX(2), NULL, 0u, 0 };
        for (int i = 0; i < 48 * 24; i++) pix[i] = 0u;
        im_path_stroke_argb(&s, alloc, &pd_vee, &st_m10, 0xFFFFFFFFu);
        uint32_t spike_m10 = pix[12 * 48 + 14] & 0xFFu;
        for (int i = 0; i < 48 * 24; i++) pix[i] = 0u;
        im_path_stroke_argb(&s, alloc, &pd_vee, &st_m2, 0xFFFFFFFFu);
        uint32_t spike_m2 = pix[12 * 48 + 14] & 0xFFu;
        CHECK(spike_m10 > 200u && spike_m2 == 0u, "MiterLimit=2 triggers bevel fallback where MiterLimit=10 spikes");
        im_path_destroy(&vee);
    }

    /* 7. Linear and Radial Gradients dumped for exact double-precision Python oracle (<= 2/255) + edge cases. */
    {
        im_gradient_stop stops3[3] = { { 0, 0xFFFF1020u }, { IM_ONE / 2, 0x8020E040u }, { IM_ONE, 0xFF1040F0u } };
        im_rect box = { FX(10), FX(20), FX(90), FX(60) }; /* 80x40 non-square translated */

        /* Dump 40 linear + 40 radial samples (Pad/Reflect/Repeat, Relative/Absolute, moved Center + default Origin). */
        im_linear_gradient lg = { 0, 0, IM_ONE, IM_ONE, IM_MAPPING_RELATIVE, IM_SPREAD_REFLECT, IM_GRAD_SPACE_SRGB, stops3, 3u };
        for (int i = 0; i < 20; i++) {
            int64_t lx = im_fixed_to_q30(FX(10 + i * 5));
            int64_t ly = im_fixed_to_q30(FX(20 + i * 3));
            uint32_t col = im_linear_gradient_eval(&lg, box, IM_ONE, lx, ly);
            write_str(STD_OUTPUT_HANDLE, "GLIN ");
            write_i64(STD_OUTPUT_HANDLE, 10 + i * 5); write_str(STD_OUTPUT_HANDLE, " ");
            write_i64(STD_OUTPUT_HANDLE, 20 + i * 3); write_str(STD_OUTPUT_HANDLE, " ");
            write_i64(STD_OUTPUT_HANDLE, (int64_t)col); write_str(STD_OUTPUT_HANDLE, "\n");
        }

        im_radial_gradient rg = im_radial_gradient_default(stops3, 3u);
        rg.center_x = (35 * IM_ONE + 50) / 100; /* moved Center, default Origin=(0.5, 0.5) */
        rg.center_y = (40 * IM_ONE + 50) / 100;
        rg.radius_x = (55 * IM_ONE + 50) / 100;
        rg.radius_y = (60 * IM_ONE + 50) / 100;
        rg.spread = IM_SPREAD_REPEAT;
        for (int i = 0; i < 20; i++) {
            int64_t lx = im_fixed_to_q30(FX(10 + i * 4));
            int64_t ly = im_fixed_to_q30(FX(20 + i * 2));
            uint32_t col = im_radial_gradient_eval(&rg, box, IM_ONE, lx, ly);
            write_str(STD_OUTPUT_HANDLE, "GRAD ");
            write_i64(STD_OUTPUT_HANDLE, 10 + i * 4); write_str(STD_OUTPUT_HANDLE, " ");
            write_i64(STD_OUTPUT_HANDLE, 20 + i * 2); write_str(STD_OUTPUT_HANDLE, " ");
            write_i64(STD_OUTPUT_HANDLE, (int64_t)col); write_str(STD_OUTPUT_HANDLE, "\n");
        }

        /* Edge cases: empty, single-stop, repeated stop offset, straight-alpha midpoint, coincident linear, zero radial radius, outside focus. */
        CHECK(im_gradient_sample_stops(NULL, 0u, IM_SPREAD_PAD, IM_TR_ONE / 2) == 0u, "empty stops -> transparent");
        im_gradient_stop one_s[1] = { { IM_ONE / 2, 0xFF123456u } };
        CHECK(im_gradient_sample_stops(one_s, 1u, IM_SPREAD_PAD, 0) == 0xFF123456u, "single stop -> constant");
        im_gradient_stop straight_s[2] = { { 0, 0xFFFF2020u }, { IM_ONE, 0x8020FF20u } };
        uint32_t mid = im_gradient_sample_stops(straight_s, 2u, IM_SPREAD_PAD, IM_TR_ONE / 2);
        CHECK(((mid >> 24) & 0xFFu) == 192u && ((mid >> 16) & 0xFFu) == 144u &&
              ((mid >> 8) & 0xFFu) == 144u && (mid & 0xFFu) == 32u,
              "translucent stop midpoint uses WinUI straight-alpha sRGB interpolation");
        im_gradient_stop hard_s[2] = { { IM_ONE / 2, 0xFFFF0000u }, { IM_ONE / 2, 0xFF0000FFu } };
        CHECK(im_gradient_sample_stops(hard_s, 2u, IM_SPREAD_PAD, IM_TR_ONE / 4) == 0xFFFF0000u &&
              im_gradient_sample_stops(hard_s, 2u, IM_SPREAD_PAD, (3 * IM_TR_ONE) / 4) == 0xFF0000FFu,
              "repeated stop offset produces hard step");
        im_linear_gradient lg_coinc = { FX(10), FX(10), FX(10), FX(10), IM_MAPPING_ABSOLUTE, IM_SPREAD_PAD, IM_GRAD_SPACE_SRGB, stops3, 3u };
        CHECK(im_linear_gradient_eval(&lg_coinc, box, IM_ONE, 0, 0) == stops3[2].argb, "coincident linear -> last stop");
        im_radial_gradient rg_zero = im_radial_gradient_default(stops3, 3u);
        rg_zero.radius_x = 0;
        CHECK(im_radial_gradient_eval(&rg_zero, box, IM_ONE, 0, 0) == stops3[2].argb, "zero radial radius -> last stop");
        im_radial_gradient rg_out = im_radial_gradient_default(stops3, 3u);
        rg_out.origin_x = FX(5); /* outside ellipse -> clamped cleanly without crash/NaN */
        CHECK((im_radial_gradient_eval(&rg_out, box, IM_ONE, im_fixed_to_q30(FX(50)), im_fixed_to_q30(FX(40))) >> 24) > 0u,
              "outside radial focus clamps cleanly");
        /* Near-limit 16.16 ellipse coordinates must not overflow __int128. */
        im_rect huge = { 0, 0, FX(30000), FX(30000) };
        CHECK((im_radial_gradient_eval(&rg, huge, IM_ONE, im_fixed_to_q30(FX(15000)), im_fixed_to_q30(FX(15000))) >> 24) > 0u,
              "near-limit 30000x30000 radial ellipse evaluates without overflow");
    }

    /* 8. Transform + clipped group-opacity layer + translucent gradient-stroked path + singular no-op + OOM no-partial-paint. */
    {
        uint32_t pix[64 * 64], saved[64 * 64];
        for (int i = 0; i < 64 * 64; i++) pix[i] = 0x00102030u;
        im_layer_ctx lctx;
        im_surface s = { pix, 64, 64, 64, pal, IM_ONE, &lctx, NULL, NULL, false };
        im_layer_init(&lctx, &s, alloc, 1024u * 1024u);

        im_path p;
        im_path_init(&p, alloc, IM_FILL_NON_ZERO);
        im_path_move_to(&p, FX(4), FX(16));
        im_path_line_to(&p, FX(28), FX(16));
        im_path_data pd = im_path_view(&p);
        im_stroke_style st = { FX(6), IM_CAP_ROUND, IM_CAP_ROUND, IM_CAP_FLAT, IM_JOIN_ROUND, FX(10), NULL, 0u, 0 };
        im_gradient_stop gs[2] = { { 0, 0x80FF0000u }, { IM_ONE, 0x800000FFu } };
        im_linear_gradient lg = { 0, 0, IM_ONE, 0, IM_MAPPING_RELATIVE, IM_SPREAD_PAD, IM_GRAD_SPACE_SRGB, gs, 2u };

        im_transform tr;
        im_transform_composite(FX(16), FX(16), FX(2), IM_ONE, 0, 0, FX(15), FX(10), FX(8), &tr);
        s.transform = &tr;

        CHECK(im_layer_push_clip_rect(&lctx, (im_rect){FX(16), FX(8), FX(48), FX(48)}), "push layer clip");
        CHECK(im_layer_push(&lctx, (im_rect){FX(16), FX(8), FX(48), FX(48)}, 128u, false, (im_radii){0,0,0,0}) == IM_LAYER_OK, "push opacity layer");
        CHECK(im_gradient_stroke_path_linear(&s, alloc, &pd, &st, &lg), "gradient-stroked transformed path in clipped layer");
        im_layer_pop(&lctx);
        im_layer_pop_clip(&lctx);

        int changed_in = 0, changed_out = 0;
        for (int y = 0; y < 64; y++) {
            for (int x = 0; x < 64; x++) {
                bool eq = (pix[y * 64 + x] == 0x00102030u);
                if (x >= 16 && x < 48 && y >= 8 && y < 48) { if (!eq) changed_in++; }
                else { if (!eq) changed_out++; }
            }
        }
        CHECK(changed_in > 20 && changed_out == 0, "transformed gradient-stroked path respects clip and draws inside layer");

        /* Singular transform must leave destination untouched. */
        for (int i = 0; i < 64 * 64; i++) saved[i] = pix[i];
        im_transform sing = { 0, 0, 0, 0, 0, 0 };
        s.transform = &sing;
        CHECK(im_gradient_stroke_path_linear(&s, alloc, &pd, &st, &lg), "singular transform returns cleanly");
        int sing_diff = 0;
        for (int i = 0; i < 64 * 64; i++) if (pix[i] != saved[i]) sing_diff++;
        CHECK(sing_diff == 0, "singular transform leaves destination untouched");

        /* OOM / capacity exhaustion must return false with zero pixels modified! */
        s.transform = NULL;
        hctx.fail_next = true;
        bool oom_res = im_path_fill_argb(&s, alloc, &pd, 0xFFFFFFFFu);
        hctx.fail_next = false;
        int oom_diff = 0;
        for (int i = 0; i < 64 * 64; i++) if (pix[i] != saved[i]) oom_diff++;
        CHECK(!oom_res && oom_diff == 0, "OOM returns false without partially painting surface");

        im_path_destroy(&p);
        im_layer_destroy(&lctx);
    }

    /* 9. End-to-end compiled <Path> template-to-pixels test using SDK-owned IM_ICON_CHECKMARK + bound Data readback. */
    {
        static const im_template_element elems[3] = {
            { IM_ELEM_GRID, "Root", -1, 0, 0 },
            { IM_ELEM_PATH, "CheckGlyph", 0, 0, 6 },
            { IM_ELEM_PATH, "BoundPath", 0, 6, 1 }
        };
        static const im_template_prop props[7] = {
            { "Width", { IM_TVAL_FIXED, FX(18) + IM_ONE / 2, 0, 0, 0, NULL, NULL } },
            { "Height", { IM_TVAL_FIXED, FX(17), 0, 0, 0, NULL, NULL } },
            { "Stretch", { IM_TVAL_ENUM_STR, 0, 0, 0, 0, "Fill", NULL } },
            { "Opacity", { IM_TVAL_FIXED, 0, 0, 0, 0, NULL, NULL } },
            { "Fill", { IM_TVAL_BRUSH, IM_BRUSH_TextFillColorPrimaryBrush, 0, 0, 0, NULL, NULL } },
            { "Data", { IM_TVAL_ICON, IM_ICON_CHECKMARK, 0, 0, 0, NULL, NULL } },
            { "Data", { IM_TVAL_TEMPLATE_BINDING, 0, 0, 0, 0, "Content", NULL } }
        };
        static const im_template_setter state_setters[2] = {
            { "CheckGlyph", "Opacity", { IM_TVAL_FIXED, 0, 0, 0, 0, NULL, NULL } },
            { "CheckGlyph", "Opacity", { IM_TVAL_FIXED, IM_ONE, 0, 0, 0, NULL, NULL } }
        };
        static const im_template_state states[2] = {
            { "Unselected", 0, 1, 0, 0 },
            { "Selected", 1, 1, 0, 0 }
        };
        static const im_template_group groups[1] = {
            { "SelectionStates", 0, 2, 0, 0 }
        };
        static const im_template tpl = { "PathTest", "Control", 0, 0, 0, 3, 0, 1 };
        im_template_tables tbl = { state_setters, elems, props, groups, states, NULL, NULL, NULL, NULL, 0u, NULL, 0u };

        im_tree tree;
        im_tree_init(&tree, alloc);
        im_node *root = im_tree_instantiate_custom_template(&tree, &pal, &tpl, NULL, elems, props, "root");
        CHECK(root != NULL, "instantiate compiled Path template");
        if (root) {
            im_layout_run(&tree, root, FX(32), FX(32), IM_ONE);
            im_node *chk = im_tree_find_by_name(root, "CheckGlyph");
            im_node *bnd = im_tree_find_by_name(root, "BoundPath");
            CHECK(chk != NULL && chk->path_icon_id == IM_ICON_CHECKMARK && chk->path_stretch == 1,
                  "compiled Path node binds SDK-owned checkmark and Stretch=Fill");
            CHECK(bnd != NULL && bnd->path_data_binding != NULL && bnd->path_data_binding[0] == 'C',
                  "compiled Path node preserves Data={TemplateBinding Content} for readback");

            im_state_machine sm;
            im_states_init_custom(&sm, &tpl, &tbl, &pal);
            uint32_t pix[32 * 32];
            im_surface s = { pix, 32, 32, 32, pal, IM_ONE, NULL, NULL, NULL, false };

            /* Initial state (Opacity=0): renders zero pixels. */
            im_states_go_to(&sm, "Unselected", 0);
            im_states_apply_to_tree(&sm, root, 0);
            for (int i = 0; i < 1024; i++) pix[i] = 0u;
            CHECK(im_states_draw_path_node(&sm, chk, &s, alloc, NULL, 0), "draw Unselected path");
            int lit0 = 0;
            for (int i = 0; i < 1024; i++) if ((pix[i] & 0x00FFFFFFu) != 0u) lit0++;
            CHECK(lit0 == 0, "compiled Path at Opacity=0 paints zero pixels");

            /* Selected state (Opacity=1): SDK checkmark renders inside arranged 18.5x17 bounds. */
            im_states_go_to(&sm, "Selected", 100);
            im_states_apply_to_tree(&sm, root, 100);
            for (int i = 0; i < 1024; i++) pix[i] = 0u;
            CHECK(im_states_draw_path_node(&sm, chk, &s, alloc, NULL, 100), "draw Selected path");
            int lit1 = 0;
            for (int i = 0; i < 1024; i++) if ((pix[i] & 0x00FFFFFFu) != 0u) lit1++;
            CHECK(lit1 > 20, "compiled Path at Opacity=1 renders visible SDK checkmark pixels");

            /* Return to Unselected: pixels clear back to 0. */
            im_states_go_to(&sm, "Unselected", 200);
            im_states_apply_to_tree(&sm, root, 200);
            for (int i = 0; i < 1024; i++) pix[i] = 0u;
            CHECK(im_states_draw_path_node(&sm, chk, &s, alloc, NULL, 200), "draw returned Unselected path");
            int lit2 = 0;
            for (int i = 0; i < 1024; i++) if ((pix[i] & 0x00FFFFFFu) != 0u) lit2++;
            CHECK(lit2 == 0, "compiled Path returned to Opacity=0 clears all pixels");

            im_tree_destroy_subtree(&tree, root);
        }
    }

    /* 10. Stroke-only compiled Path (WindowCaptionButton pattern): bound Data + visual-state Path.Data
       (WindowStateNormal <-> WindowStateMaximized) + Pressed/Normal Stroke color change + replace & clear. */
    {
        static const im_template_element elems[2] = {
            { IM_ELEM_GRID, "Root", -1, 0, 0 },
            { IM_ELEM_PATH, "CaptionPath", 0, 0, 7 }
        };
        static const im_template_prop props[7] = {
            { "Width", { IM_TVAL_FIXED, FX(16), 0, 0, 0, NULL, NULL } },
            { "Height", { IM_TVAL_FIXED, FX(16), 0, 0, 0, NULL, NULL } },
            { "Stretch", { IM_TVAL_ENUM_STR, 0, 0, 0, 0, "Fill", NULL } },
            { "StrokeThickness", { IM_TVAL_FIXED, FX(2), 0, 0, 0, NULL, NULL } },
            { "StrokeStartLineCap", { IM_TVAL_ENUM_STR, 0, 0, 0, 0, "Round", NULL } },
            { "StrokeEndLineCap", { IM_TVAL_ENUM_STR, 0, 0, 0, 0, "Round", NULL } },
            { "Data", { IM_TVAL_TEMPLATE_BINDING, 0, 0, 0, 0, "Content", NULL } }
        };
        static const im_template_setter state_setters[4] = {
            /* 0: Normal stroke white */
            { "CaptionPath", "Stroke", { IM_TVAL_COLOR, (int32_t)0xFFFFFFFFu, (int32_t)0xFFFFFFFFu, (int32_t)0xFFFFFFFFu, -1, NULL, NULL } },
            /* 1: Pressed stroke red */
            { "CaptionPath", "Stroke", { IM_TVAL_COLOR, (int32_t)0xFFFF2020u, (int32_t)0xFFFF2020u, (int32_t)0xFFFF2020u, -1, NULL, NULL } },
            /* 2: WindowStateNormal -> IM_ICON_WINDOW_MAXIMIZE */
            { "CaptionPath", "Data", { IM_TVAL_ICON, IM_ICON_WINDOW_MAXIMIZE, 0, 0, 0, NULL, NULL } },
            /* 3: WindowStateMaximized -> IM_ICON_WINDOW_RESTORE */
            { "CaptionPath", "Data", { IM_TVAL_ICON, IM_ICON_WINDOW_RESTORE, 0, 0, 0, NULL, NULL } }
        };
        static const im_template_state states[4] = {
            { "Normal", 0, 1, 0, 0 },
            { "Pressed", 1, 1, 0, 0 },
            { "WindowStateNormal", 2, 1, 0, 0 },
            { "WindowStateMaximized", 3, 1, 0, 0 }
        };
        static const im_template_group groups[2] = {
            { "CommonStates", 0, 2, 0, 0 },
            { "MinMaxStates", 2, 2, 0, 0 }
        };
        static const im_template tpl = { "CaptionBtnTest", "Control", 0, 0, 0, 2, 0, 2 };
        im_template_tables tbl = { state_setters, elems, props, groups, states, NULL, NULL, NULL, NULL, 0u, NULL, 0u };

        im_tree tree;
        im_tree_init(&tree, alloc);
        im_node *root = im_tree_instantiate_custom_template(&tree, &pal, &tpl, NULL, elems, props, "root");
        im_layout_run(&tree, root, FX(24), FX(24), IM_ONE);
        im_node *cp = im_tree_find_by_name(root, "CaptionPath");
        im_state_machine sm;
        im_states_init_custom(&sm, &tpl, &tbl, &pal);

        uint32_t pix_n[24 * 24], pix_p[24 * 24], pix_m[24 * 24], pix_b[24 * 24];
        im_surface s_n = { pix_n, 24, 24, 24, pal, IM_ONE, NULL, NULL, NULL, false };
        im_surface s_p = { pix_p, 24, 24, 24, pal, IM_ONE, NULL, NULL, NULL, false };
        im_surface s_m = { pix_m, 24, 24, 24, pal, IM_ONE, NULL, NULL, NULL, false };
        im_surface s_b = { pix_b, 24, 24, 24, pal, IM_ONE, NULL, NULL, NULL, false };

        /* 10a: Stroke-only path bound via Content (before MinMaxStates overrides Data): Normal -> Pressed -> Normal -> Clear. */
        im_states_go_to(&sm, "Normal", 0);
        im_states_set_binding(&sm, "Content", (im_template_value){ IM_TVAL_ICON, IM_ICON_WINDOW_MAXIMIZE, 0, 0, 0, NULL, NULL });
        for (int i = 0; i < 576; i++) pix_n[i] = 0u;
        CHECK(im_states_draw_path_node(&sm, cp, &s_n, alloc, NULL, 0), "draw stroke-only bound path Normal");
        int lit_n = 0;
        for (int i = 0; i < 576; i++) if ((pix_n[i] & 0x00FFFFFFu) != 0u) lit_n++;
        CHECK(lit_n > 20, "stroke-only bound path draws visible pixels in Normal");

        im_states_go_to(&sm, "Pressed", 10);
        for (int i = 0; i < 576; i++) pix_p[i] = 0u;
        CHECK(im_states_draw_path_node(&sm, cp, &s_p, alloc, NULL, 10), "draw stroke-only bound path Pressed");
        int red_p = 0;
        for (int i = 0; i < 576; i++) {
            uint32_t r = (pix_p[i] >> 16) & 0xFFu, b = pix_p[i] & 0xFFu;
            if (r > 200u && b < 50u) red_p++;
        }
        CHECK(red_p > 20, "Pressed state changes stroke-only Path color to red");

        /* Release (Pressed -> Normal) with UNCHANGED Content must equal original Normal frame byte-for-byte. */
        im_states_go_to(&sm, "Normal", 15);
        for (int i = 0; i < 576; i++) pix_b[i] = 0u;
        CHECK(im_states_draw_path_node(&sm, cp, &s_b, alloc, NULL, 15), "draw released Normal unchanged Content");
        int diff_rel = 0;
        for (int i = 0; i < 576; i++) if (pix_b[i] != pix_n[i]) diff_rel++;
        CHECK(diff_rel == 0, "releasing Pressed -> Normal with unchanged Content restores exact Normal pixels");

        /* Now replace bound Content with IM_ICON_WINDOW_RESTORE, then clear Content -> 0 pixels. */
        im_states_set_binding(&sm, "Content", (im_template_value){ IM_TVAL_ICON, IM_ICON_WINDOW_RESTORE, 0, 0, 0, NULL, NULL });
        for (int i = 0; i < 576; i++) pix_b[i] = 0u;
        CHECK(im_states_draw_path_node(&sm, cp, &s_b, alloc, NULL, 20), "draw replaced bound Content");
        int diff_nb = 0;
        for (int i = 0; i < 576; i++) if (pix_b[i] != pix_n[i]) diff_nb++;
        CHECK(diff_nb > 10, "replacing bound Content changes rendered stroke pixels");

        im_states_clear_binding(&sm, "Content");
        for (int i = 0; i < 576; i++) pix_b[i] = 0u;
        CHECK(im_states_draw_path_node(&sm, cp, &s_b, alloc, NULL, 30), "draw cleared bound Content");
        int lit_clr = 0;
        for (int i = 0; i < 576; i++) if ((pix_b[i] & 0x00FFFFFFu) != 0u) lit_clr++;
        CHECK(lit_clr == 0, "clearing bound Content clears all stroke pixels");

        /* 10b: Visual-state Path.Data setter transitions: WindowStateNormal -> WindowStateMaximized -> WindowStateNormal. */
        im_states_go_to(&sm, "WindowStateNormal", 40);
        for (int i = 0; i < 576; i++) pix_n[i] = 0u;
        CHECK(im_states_draw_path_node(&sm, cp, &s_n, alloc, NULL, 40), "draw WindowStateNormal");
        im_states_go_to(&sm, "WindowStateMaximized", 50);
        for (int i = 0; i < 576; i++) pix_m[i] = 0u;
        CHECK(im_states_draw_path_node(&sm, cp, &s_m, alloc, NULL, 50), "draw WindowStateMaximized");
        int diff_nm = 0;
        for (int i = 0; i < 576; i++) if (pix_n[i] != pix_m[i]) diff_nm++;
        CHECK(diff_nm > 10, "WindowStateMaximized Path.Data setter changes rendered glyph");
        im_states_go_to(&sm, "WindowStateNormal", 60);
        for (int i = 0; i < 576; i++) pix_b[i] = 0u;
        CHECK(im_states_draw_path_node(&sm, cp, &s_b, alloc, NULL, 60), "draw returned WindowStateNormal");
        int diff_back = 0;
        for (int i = 0; i < 576; i++) if (pix_n[i] != pix_b[i]) diff_back++;
        CHECK(diff_back == 0, "returning to WindowStateNormal restores exact maximize pixels");

        im_tree_destroy_subtree(&tree, root);
    }

    /* 10b. Static icon Path intrinsic measure round-trip on dynamic Data override exit,
            icon-valued Path.Data with multi-stop gradient brush, and empty Data="" blank in debug. */
    {
        static const im_template_element elems[3] = {
            { IM_ELEM_GRID, "Root", -1, 0, 0 },
            { IM_ELEM_PATH, "IconPath", 0, 0, 4 },
            { IM_ELEM_PATH, "EmptyPath", 0, 4, 4 }
        };
        static const im_template_prop props[8] = {
            /* IconPath: static IM_ICON_STOP (16x16), Fill=ControlElevationBorderBrush (multi-stop gradient) */
            { "HorizontalAlignment", { IM_TVAL_ENUM_STR, 0, 0, 0, 0, "Left", NULL } },
            { "VerticalAlignment", { IM_TVAL_ENUM_STR, 0, 0, 0, 0, "Top", NULL } },
            { "Fill", { IM_TVAL_BRUSH, IM_BRUSH_ControlElevationBorderBrush, 0, 0, 0, NULL, NULL } },
            { "Data", { IM_TVAL_ICON, IM_ICON_STOP, 0, 0, 0, NULL, NULL } },
            /* EmptyPath: empty Data="" (IM_TVAL_PATH, b=0) */
            { "Width", { IM_TVAL_FIXED, FX(20), 0, 0, 0, NULL, NULL } },
            { "Height", { IM_TVAL_FIXED, FX(20), 0, 0, 0, NULL, NULL } },
            { "Fill", { IM_TVAL_COLOR, (int32_t)0xFFFFFFFFu, (int32_t)0xFFFFFFFFu, (int32_t)0xFFFFFFFFu, -1, NULL, NULL } },
            { "Data", { IM_TVAL_PATH, 0, 0, 0, 0, NULL, NULL } }
        };
        static const im_template_setter setters[1] = {
            { "IconPath", "Data", { IM_TVAL_ICON, IM_ICON_WINDOW_MAXIMIZE, 0, 0, 0, NULL, NULL } }
        };
        static const im_template_state states[2] = {
            { "Normal", 0, 0, 0, 0 },
            { "Maximized", 0, 1, 0, 0 }
        };
        static const im_template_group groups[1] = {
            { "WindowStates", 0, 2, 0, 0 }
        };
        static const im_template tpl = { "IconPathRoundtrip", "Control", 0, 0, 0, 3, 0, 1 };
        im_template_tables tables = {
            setters, elems, props, groups, states, NULL, NULL, NULL, NULL, 0u, NULL, 0u
        };
        im_palette ic_pal = pal;
        ic_pal.theme = IM_LIGHT;
        im_tree tree;
        im_tree_init(&tree, alloc);
        im_node *root = im_tree_instantiate_custom_template(&tree, &ic_pal, &tpl, NULL, elems, props, "root");
        CHECK(root != NULL, "instantiate IconPathRoundtrip");
        if (root) {
            im_node *ip = im_tree_find_by_name(root, "IconPath");
            im_node *ep = im_tree_find_by_name(root, "EmptyPath");
            im_state_machine sm;
            im_states_init_custom(&sm, &tpl, &tables, &ic_pal);

            /* Before dynamic override: static IM_ICON_STOP -> 16x16 DIPs */
            im_states_go_to(&sm, "Normal", 0);
            im_states_apply_to_tree(&sm, root, 0);
            im_layout_run(&tree, root, FX(32), FX(32), IM_ONE);
            CHECK(ip->desired_size.width == FX(16) && ip->desired_size.height == FX(16),
                  "static icon Path measures 16x16 DIPs before dynamic override");

            uint32_t pix_before[32 * 32], pix_after[32 * 32], pix_empty[32 * 32];
            for (int i = 0; i < 32 * 32; i++) { pix_before[i] = 0x00FFFFFFu; pix_after[i] = 0x00FFFFFFu; pix_empty[i] = 0x00101010u; }
            im_surface sb = { .pixels = pix_before, .width = 32, .height = 32, .stride = 32, .palette = ic_pal, .scale = IM_ONE };
            CHECK(im_states_draw_path_node(&sm, ip, &sb, alloc, NULL, 0), "draw gradient icon before override");

            /* Redesigned exact-color gradient regression (closes reopened-twice flat-brush class):
               IM_ICON_STOP has full-coverage horizontal strokes at y=1.5 (pixel (8,1)) and y=14.5 (pixel (8,14)).
               Compare both exact composited pixels directly against im_brush_over() blended over 0x00FFFFFF,
               so NO constant color (top, bottom, or any third midpoint color) can pass. */
            uint32_t want_top_argb = im_brush_over(&ic_pal, IM_BRUSH_ControlElevationBorderBrush, FX(1) + IM_ONE / 2, FX(16), IM_ONE);
            uint32_t want_bot_argb = im_brush_over(&ic_pal, IM_BRUSH_ControlElevationBorderBrush, FX(14) + IM_ONE / 2, FX(16), IM_ONE);
            CHECK(want_top_argb != want_bot_argb, "ControlElevationBorderBrush has distinct stops at y=1.5 vs y=14.5");
            uint32_t ta = (want_top_argb >> 24) & 0xFFu;
            uint32_t ba = (want_bot_argb >> 24) & 0xFFu;
            uint32_t want_top_rgb[3] = {
                ((((want_top_argb >> 16) & 0xFFu) * ta + 255u * (255u - ta) + 127u) / 255u),
                ((((want_top_argb >>  8) & 0xFFu) * ta + 255u * (255u - ta) + 127u) / 255u),
                ((((want_top_argb      ) & 0xFFu) * ta + 255u * (255u - ta) + 127u) / 255u),
            };
            uint32_t want_bot_rgb[3] = {
                ((((want_bot_argb >> 16) & 0xFFu) * ba + 255u * (255u - ba) + 127u) / 255u),
                ((((want_bot_argb >>  8) & 0xFFu) * ba + 255u * (255u - ba) + 127u) / 255u),
                ((((want_bot_argb      ) & 0xFFu) * ba + 255u * (255u - ba) + 127u) / 255u),
            };
            uint32_t got_top_px = pix_before[1 * 32 + 8];
            uint32_t got_bot_px = pix_before[14 * 32 + 8];
            uint32_t got_top_rgb[3] = { (got_top_px >> 16) & 0xFFu, (got_top_px >> 8) & 0xFFu, got_top_px & 0xFFu };
            uint32_t got_bot_rgb[3] = { (got_bot_px >> 16) & 0xFFu, (got_bot_px >> 8) & 0xFFu, got_bot_px & 0xFFu };
            for (int c = 0; c < 3; c++) {
                CHECK(want_top_rgb[c] > want_bot_rgb[c] + 10u,
                      "expected top and bottom composited RGB channels differ by >10");
                int dt = (int)got_top_rgb[c] - (int)want_top_rgb[c]; if (dt < 0) dt = -dt;
                int db = (int)got_bot_rgb[c] - (int)want_bot_rgb[c]; if (db < 0) db = -db;
                CHECK(dt <= 1 && db <= 1,
                      "gradient icon RGB at (8,1) and (8,14) matches exact composited brush stops within +/-1");
                uint32_t mid_ch = (want_top_rgb[c] + want_bot_rgb[c]) / 2u;
                int mt = (int)mid_ch - (int)want_top_rgb[c]; if (mt < 0) mt = -mt;
                int mb = (int)mid_ch - (int)want_bot_rgb[c]; if (mb < 0) mb = -mb;
                CHECK(!(mt <= 1 && mb <= 1), "constant midpoint channel is rejected by exact gradient check");
            }

            /* Enter dynamic override -> IM_ICON_WINDOW_MAXIMIZE -> 10x10 DIPs */
            im_states_go_to(&sm, "Maximized", 10);
            im_states_apply_to_tree(&sm, root, 10);
            im_layout_run(&tree, root, FX(32), FX(32), IM_ONE);
            CHECK(ip->desired_size.width == FX(10) && ip->desired_size.height == FX(10),
                  "dynamic icon Data override measures 10x10 DIPs");

            /* Exit dynamic override -> Normal restores static 16x16 DIPs and exact pixels */
            im_states_go_to(&sm, "Normal", 20);
            im_states_apply_to_tree(&sm, root, 20);
            im_layout_run(&tree, root, FX(32), FX(32), IM_ONE);
            CHECK(ip->desired_size.width == FX(16) && ip->desired_size.height == FX(16),
                  "exiting dynamic Data override restores static icon 16x16 DIPs");
            im_surface sa = { .pixels = pix_after, .width = 32, .height = 32, .stride = 32, .palette = pal, .scale = IM_ONE };
            CHECK(im_states_draw_path_node(&sm, ip, &sa, alloc, NULL, 20), "draw gradient icon after override exit");
            int diff_rt = 0;
            for (int i = 0; i < 32 * 32; i++) if (pix_before[i] != pix_after[i]) diff_rt++;
            CHECK(diff_rt == 0, "exiting dynamic Data override restores exact static icon pixels");

            /* Empty Data="" draws 0 pixels even in debug builds */
            im_surface se = { .pixels = pix_empty, .width = 32, .height = 32, .stride = 32, .palette = pal, .scale = IM_ONE };
            CHECK(im_states_draw_path_node(&sm, ep, &se, alloc, NULL, 20), "draw empty Data path");
            int lit_empty = 0;
            for (int i = 0; i < 32 * 32; i++) if (pix_empty[i] != 0x00101010u) lit_empty++;
            CHECK(lit_empty == 0, "empty Path Data draws 0 pixels even in debug");

            im_tree_destroy_subtree(&tree, root);
        }
    }

    /* 11. Unnamed static compiled Path + auto-sized literal & dynamically replaced/cleared bound Path intrinsic sizing. */
    {
        static const im_template_path_seg segs[10] = {
            /* 0..4: 14x10 rectangle M0,0 L14,0 L14,10 L0,10 Z */
            { 0, 0, 0, 0, 0, 0, 0, 0, false, false },
            { 1, FX(14), 0, 0, 0, 0, 0, 0, false, false },
            { 1, FX(14), FX(10), 0, 0, 0, 0, 0, false, false },
            { 1, 0, FX(10), 0, 0, 0, 0, 0, false, false },
            { 5, 0, 0, 0, 0, 0, 0, 0, false, false },
            /* 5..9: 20x6 rectangle M0,0 L20,0 L20,6 L0,6 Z */
            { 0, 0, 0, 0, 0, 0, 0, 0, false, false },
            { 1, FX(20), 0, 0, 0, 0, 0, 0, false, false },
            { 1, FX(20), FX(6), 0, 0, 0, 0, 0, false, false },
            { 1, 0, FX(6), 0, 0, 0, 0, 0, false, false },
            { 5, 0, 0, 0, 0, 0, 0, 0, false, false }
        };
        static const im_template_element elems[4] = {
            { IM_ELEM_STACK_PANEL, "Root", -1, 0, 0 },
            { IM_ELEM_PATH, NULL, 0, 0, 4 },          /* unnamed literal auto-sized 14x10 path */
            { IM_ELEM_PATH, "AutoBound", 0, 4, 4 },   /* auto-sized bound path */
            { IM_ELEM_BORDER, "NextSibling", 0, 8, 2 } /* sibling below AutoBound */
        };
        static const im_template_prop props[10] = {
            { "HorizontalAlignment", { IM_TVAL_ENUM_STR, 0, 0, 0, 0, "Left", NULL } },
            { "VerticalAlignment", { IM_TVAL_ENUM_STR, 0, 0, 0, 0, "Top", NULL } },
            { "Fill", { IM_TVAL_BRUSH, IM_BRUSH_TextFillColorPrimaryBrush, 0, 0, 0, NULL, NULL } },
            { "Data", { IM_TVAL_PATH, 0, 5, 1, 0, NULL, NULL } },
            { "HorizontalAlignment", { IM_TVAL_ENUM_STR, 0, 0, 0, 0, "Left", NULL } },
            { "VerticalAlignment", { IM_TVAL_ENUM_STR, 0, 0, 0, 0, "Top", NULL } },
            { "Fill", { IM_TVAL_BRUSH, IM_BRUSH_TextFillColorPrimaryBrush, 0, 0, 0, NULL, NULL } },
            { "Data", { IM_TVAL_TEMPLATE_BINDING, 0, 0, 0, 0, "Content", NULL } },
            { "Width", { IM_TVAL_FIXED, FX(10), 0, 0, 0, NULL, NULL } },
            { "Height", { IM_TVAL_FIXED, FX(4), 0, 0, 0, NULL, NULL } }
        };
        static const im_template tpl = { "AutoPathTest", "Control", 0, 0, 0, 4, 0, 0 };
        im_template_tables tbl = { NULL, elems, props, NULL, NULL, NULL, NULL, NULL, segs, 10u, NULL, 0u };

        im_tree tree;
        im_tree_init(&tree, alloc);
        im_node *root = im_tree_instantiate_custom_template(&tree, &pal, &tpl, NULL, elems, props, "root");
        im_node *sp = im_tree_find_by_name(root, "Root");
        im_node *unnamed = (sp && sp->child_count >= 1u) ? sp->children[0] : NULL;
        im_node *ab = (sp && sp->child_count >= 2u) ? sp->children[1] : NULL;
        im_node *sib = (sp && sp->child_count >= 3u) ? sp->children[2] : NULL;
        im_state_machine sm;
        im_states_init_custom(&sm, &tpl, &tbl, &pal);

        /* Step A: unnamed literal 14x10 path measures to 14x10 and paints at arranged location without x:Name. */
        CHECK(im_states_set_binding(&sm, "Content", (im_template_value){ IM_TVAL_PATH, 0, 5, 1, 0, NULL, NULL }),
              "accept valid in-range bound IM_TVAL_PATH");
        im_states_apply_to_tree(&sm, root, 0);
        im_layout_run(&tree, root, FX(32), FX(32), IM_ONE);
        CHECK(unnamed->name == NULL && unnamed->desired_size.width == FX(14) && unnamed->desired_size.height == FX(10),
              "unnamed auto-sized literal Path measures to exact 14x10");
        CHECK(ab->desired_size.width == FX(14) && ab->desired_size.height == FX(10),
              "auto-sized bound Path measures to 14x10 when bound to 14x10 geometry");
        CHECK(sib != NULL && sib->absolute_rect.top == FX(20),
              "sibling after AutoBound is arranged at y=20 (10 + 10)");
        uint32_t pix[32 * 32], pix_before[32 * 32], pix_after[32 * 32];
        im_surface s = { pix, 32, 32, 32, pal, IM_ONE, NULL, NULL, NULL, false };
        for (int i = 0; i < 1024; i++) pix[i] = 0u;
        CHECK(im_states_draw_path_node(&sm, unnamed, &s, alloc, segs, 0), "draw unnamed literal Path");
        CHECK((pix[5 * 32 + 7] & 0x00FFFFFFu) != 0u && (pix[11 * 32 + 7] & 0x00FFFFFFu) == 0u,
              "unnamed static Path paints inside its arranged 14x10 rect");

        /* Step A2: Out-of-range IM_TVAL_PATH replacements MUST be rejected and preserve previous binding, size, and pixels. */
        im_surface sb = { pix_before, 32, 32, 32, pal, IM_ONE, NULL, NULL, NULL, false };
        for (int i = 0; i < 1024; i++) pix_before[i] = 0u;
        CHECK(im_states_draw_path_node(&sm, ab, &sb, alloc, NULL, 0), "draw valid bound Path before OOB attempts");
        CHECK(!im_states_set_binding(&sm, "Content", (im_template_value){ IM_TVAL_PATH, -1, 5, 1, 0, NULL, NULL }),
              "reject negative start in IM_TVAL_PATH");
        CHECK(!im_states_set_binding(&sm, "Content", (im_template_value){ IM_TVAL_PATH, 0, 11, 1, 0, NULL, NULL }),
              "reject count exceeding path_seg_count in IM_TVAL_PATH");
        CHECK(!im_states_set_binding(&sm, "Content", (im_template_value){ IM_TVAL_PATH, 8, 5, 1, 0, NULL, NULL }),
              "reject start+count exceeding path_seg_count in IM_TVAL_PATH");
        CHECK(!im_states_set_binding(&sm, "Content", (im_template_value){ IM_TVAL_PATH, 0x7FFFFFF0, 32, 1, 0, NULL, NULL }),
              "reject overflowing start+count in IM_TVAL_PATH");
        im_states_apply_to_tree(&sm, root, 5);
        im_layout_run(&tree, root, FX(32), FX(32), IM_ONE);
        im_surface sa = { pix_after, 32, 32, 32, pal, IM_ONE, NULL, NULL, NULL, false };
        for (int i = 0; i < 1024; i++) pix_after[i] = 0u;
        CHECK(im_states_draw_path_node(&sm, ab, &sa, alloc, NULL, 5), "draw bound Path after rejected OOB attempts");
        int oob_diff = 0;
        for (int i = 0; i < 1024; i++) if (pix_before[i] != pix_after[i]) oob_diff++;
        CHECK(ab->desired_size.width == FX(14) && ab->desired_size.height == FX(10) && oob_diff == 0,
              "rejected out-of-range IM_TVAL_PATH preserves previous binding, size, and pixels");

        /* Step B: replace bound geometry with 20x6 -> desired_size, arranged bounds, sibling Y, and pixels update! */
        CHECK(im_states_set_binding(&sm, "Content", (im_template_value){ IM_TVAL_PATH, 5, 5, 1, 0, NULL, NULL }),
              "accept valid 20x6 bound IM_TVAL_PATH");
        im_states_apply_to_tree(&sm, root, 10);
        im_layout_run(&tree, root, FX(32), FX(32), IM_ONE);
        CHECK(ab->desired_size.width == FX(20) && ab->desired_size.height == FX(6) &&
              (ab->absolute_rect.right - ab->absolute_rect.left) == FX(20) &&
              (ab->absolute_rect.bottom - ab->absolute_rect.top) == FX(6),
              "replacing bound Path geometry updates desired_size and arranged bounds to 20x6");
        CHECK(sib != NULL && sib->absolute_rect.top == FX(16),
              "sibling after AutoBound shifts to y=16 (10 + 6) when geometry shrinks to 20x6");
        /* Passing a different segment pointer than sm->tables.path_segs MUST be refused (no unchecked table bypass). */
        static const im_template_path_seg foreign_segs[5] = {
            { 0, 0, 0, 0, 0, 0, 0, 0, false, false },
            { 1, FX(4), 0, 0, 0, 0, 0, 0, false, false },
            { 1, FX(4), FX(4), 0, 0, 0, 0, 0, false, false },
            { 1, 0, FX(4), 0, 0, 0, 0, 0, false, false },
            { 5, 0, 0, 0, 0, 0, 0, 0, false, false }
        };
        for (int i = 0; i < 1024; i++) pix[i] = 0u;
        CHECK(!im_states_draw_path_node(&sm, ab, &s, alloc, foreign_segs, 10),
              "im_states_draw_path_node refuses foreign path_segs pointer that differs from sm->tables.path_segs");
        int foreign_lit = 0;
        for (int i = 0; i < 1024; i++) if (pix[i] != 0u) foreign_lit++;
        CHECK(foreign_lit == 0, "refused foreign path_segs paints 0 pixels");
        for (int i = 0; i < 1024; i++) pix[i] = 0u;
        CHECK(im_states_draw_path_node(&sm, ab, &s, alloc, segs, 10), "draw resized bound Path");
        CHECK((pix[12 * 32 + 18] & 0x00FFFFFFu) != 0u, "resized 20x6 bound Path paints at x=18");

        /* Step C: clear bound geometry -> desired_size shrinks to 0x0, sibling shifts to y=10, and 0 pixels painted! */
        im_states_clear_binding(&sm, "Content");
        im_states_apply_to_tree(&sm, root, 20);
        im_layout_run(&tree, root, FX(32), FX(32), IM_ONE);
        CHECK(ab->desired_size.width == 0 && ab->desired_size.height == 0 && sib->absolute_rect.top == FX(10),
              "clearing bound Path geometry shrinks desired_size to 0x0 and shifts sibling to y=10");
        for (int i = 0; i < 1024; i++) pix[i] = 0u;
        CHECK(im_states_draw_path_node(&sm, ab, &s, alloc, segs, 20), "draw cleared bound Path");
        int lit_c = 0;
        for (int i = 0; i < 1024; i++) if ((pix[i] & 0x00FFFFFFu) != 0u) lit_c++;
        CHECK(lit_c == 0, "cleared bound Path paints 0 pixels");

        im_tree_destroy_subtree(&tree, root);
    }


    /* 12. Short endpoint arc M0,20 A20,20 0 0 1 10,20 (must NOT collapse to a 180-deg semicircle). */
    {
        uint32_t pix[32 * 32];
        for (int i = 0; i < 1024; i++) pix[i] = 0u;
        im_surface s = { pix, 32, 32, 32, pal, IM_ONE, NULL, NULL, NULL, false };
        im_path p;
        im_path_init(&p, alloc, IM_FILL_NON_ZERO);
        im_path_move_to(&p, FX(0), FX(20));
        im_path_arc_to(&p, FX(20), FX(20), 0, false, true, FX(10), FX(20));
        im_path_close(&p);
        im_path_data pd = im_path_view(&p);
        im_rect pb;
        CHECK(im_path_bounds(&pd, &pb) && (pb.bottom - pb.top) < FX(2),
              "short endpoint arc M0,20 A20,20 0 0 1 10,20 has shallow ~0.64 px height, not 5 px semicircle");
        CHECK(im_path_fill_argb(&s, alloc, &pd, 0xFFFFFFFFu), "fill short endpoint arc");
        CHECK((pix[19 * 32 + 5] & 0xFFu) > 20u && (pix[16 * 32 + 5] & 0xFFu) == 0u,
              "short endpoint arc paints y=19 and leaves y=16 untouched");
        im_path_destroy(&p);
    }

    /* 13. Compiled path default StrokeThickness=1.0 and literal #FF112233 Fill on unnamed path. */
    {
        static const im_template_path_seg segs[5] = {
            { IM_PATH_MOVE, FX(2), FX(2), 0, 0, 0, 0, 0, false, false },
            { IM_PATH_LINE, FX(14), FX(2), 0, 0, 0, 0, 0, false, false },
            { IM_PATH_LINE, FX(14), FX(14), 0, 0, 0, 0, 0, false, false },
            { IM_PATH_LINE, FX(2), FX(14), 0, 0, 0, 0, 0, false, false },
            { IM_PATH_CLOSE, 0, 0, 0, 0, 0, 0, 0, false, false }
        };
        static const im_template_element elems[3] = {
            { IM_ELEM_GRID, "Root", -1, 0, 0 },
            { IM_ELEM_PATH, NULL, 0, 0, 4 },
            { IM_ELEM_PATH, NULL, 0, 4, 4 }
        };
        static const im_template_prop props[8] = {
            /* Unnamed stroke-only path with NO StrokeThickness attribute (must default to 1.0). */
            { "Width", { IM_TVAL_FIXED, FX(16), 0, 0, 0, NULL, NULL } },
            { "Height", { IM_TVAL_FIXED, FX(16), 0, 0, 0, NULL, NULL } },
            { "Stroke", { IM_TVAL_BRUSH, IM_BRUSH_TextFillColorPrimaryBrush, 0, 0, 0, NULL, NULL } },
            { "Data", { IM_TVAL_PATH, 0, 5, 1, 0, NULL, NULL } },
            /* Unnamed fill path with literal #FF112233 color. */
            { "Width", { IM_TVAL_FIXED, FX(16), 0, 0, 0, NULL, NULL } },
            { "Height", { IM_TVAL_FIXED, FX(16), 0, 0, 0, NULL, NULL } },
            { "Fill", { IM_TVAL_COLOR, (int32_t)0xFF112233u, (int32_t)0xFF112233u, (int32_t)0xFF112233u, -1, "#FF112233", NULL } },
            { "Data", { IM_TVAL_PATH, 0, 5, 1, 0, NULL, NULL } }
        };
        static const im_template tpl = { "DefaultStrokeAndHex", "Control", 0, 0, 0, 3, 0, 0 };
        im_template_tables tbl = { NULL, elems, props, NULL, NULL, NULL, NULL, NULL, segs, 5u, NULL, 0u };
        im_tree tree;
        im_tree_init(&tree, alloc);
        im_node *root = im_tree_instantiate_custom_template(&tree, &pal, &tpl, NULL, elems, props, "root");
        im_node *g = im_tree_find_by_name(root, "Root");
        im_node *p_stroke = g->children[0];
        im_node *p_hex = g->children[1];
        im_state_machine sm;
        im_states_init_custom(&sm, &tpl, &tbl, &pal);
        im_states_apply_to_tree(&sm, root, 0);
        im_layout_run(&tree, root, FX(16), FX(16), IM_ONE);
        uint32_t pix[16 * 16];
        im_surface s = { pix, 16, 16, 16, pal, IM_ONE, NULL, NULL, NULL, false };
        for (int i = 0; i < 256; i++) pix[i] = 0u;
        CHECK(p_stroke->path_stroke_thickness == IM_ONE, "Path default StrokeThickness is 1.0");
        CHECK(im_states_draw_path_node(&sm, p_stroke, &s, alloc, NULL, 0), "draw default-thickness stroked Path");
        int lit_s = 0;
        for (int i = 0; i < 256; i++) if ((pix[i] & 0x00FFFFFFu) != 0u) lit_s++;
        CHECK(lit_s > 20, "unnamed Path with default StrokeThickness=1.0 paints visible stroke");
        for (int i = 0; i < 256; i++) pix[i] = 0u;
        CHECK(im_states_draw_path_node(&sm, p_hex, &s, alloc, NULL, 0), "draw literal hex Fill Path");
        CHECK(pix[8 * 16 + 8] == 0x00112233u, "unnamed Path with Fill=#FF112233 paints exact #112233");
        im_tree_destroy_subtree(&tree, root);
    }


    /* 14. Rounded gradient under identity transform must stay rounded (corner (0,0) untouched). */
    {
        uint32_t pix[20 * 20];
        for (int i = 0; i < 400; i++) pix[i] = 0u;
        im_transform id = im_transform_identity();
        im_surface s = { pix, 20, 20, 20, pal, IM_ONE, NULL, &id, NULL, false };
        im_gradient_stop st[2] = { { 0, 0xFFFF0000u }, { IM_ONE, 0xFF0000FFu } };
        im_linear_gradient lg = { 0, 0, IM_ONE, IM_ONE, IM_MAPPING_RELATIVE, IM_SPREAD_PAD, IM_GRAD_SPACE_SRGB, st, 2u };
        im_radii r10 = { FX(10), FX(10), FX(10), FX(10) };
        im_gradient_fill_rect_linear(&s, (im_rect){ 0, 0, FX(20), FX(20) }, r10, &lg);
        CHECK(pix[0] == 0u && pix[10 * 20 + 10] != 0u,
              "rounded linear gradient under identity transform clips corner (0,0) and fills center");
        for (int i = 0; i < 400; i++) pix[i] = 0u;
        im_radial_gradient rg = im_radial_gradient_default(st, 2u);
        im_gradient_fill_rect_radial(&s, (im_rect){ 0, 0, FX(20), FX(20) }, r10, &rg);
        CHECK(pix[0] == 0u && pix[10 * 20 + 10] != 0u,
              "rounded radial gradient under identity transform clips corner (0,0) and fills center");
    }

    /* 15. Tight analytic bounds (quadratic, semicircle, stroked horizontal line). */
    {
        im_path pq;
        im_path_init(&pq, alloc, IM_FILL_NON_ZERO);
        im_path_move_to(&pq, FX(0), FX(0));
        im_path_quad_to(&pq, FX(10), FX(20), FX(20), FX(0));
        im_path_data pdq = im_path_view(&pq);
        im_rect bq;
        CHECK(im_path_bounds(&pdq, &bq) && bq.left == 0 && bq.right == FX(20) && bq.top == 0 && bq.bottom == FX(10),
              "tight quadratic bounds have height 10 (curve apex), not 20 (control point)");
        im_path_destroy(&pq);

        /* Auto-sized semicircle M0,10 A10,10 0 0 1 20,10 Z + auto-sized stroked horizontal line M0,5 L20,5. */
        static const im_template_path_seg segs[5] = {
            { IM_PATH_MOVE, FX(0), FX(10), 0, 0, 0, 0, 0, false, false },
            { IM_PATH_ARC, FX(10), FX(10), FX(20), FX(10), 0, 0, 0, false, true },
            { IM_PATH_CLOSE, 0, 0, 0, 0, 0, 0, 0, false, false },
            { IM_PATH_MOVE, FX(0), FX(5), 0, 0, 0, 0, 0, false, false },
            { IM_PATH_LINE, FX(20), FX(5), 0, 0, 0, 0, 0, false, false }
        };
        static const im_template_element elems[3] = {
            { IM_ELEM_STACK_PANEL, "Root", -1, 0, 0 },
            { IM_ELEM_PATH, NULL, 0, 0, 4 },
            { IM_ELEM_PATH, NULL, 0, 4, 5 }
        };
        static const im_template_prop props[9] = {
            { "HorizontalAlignment", { IM_TVAL_ENUM_STR, 0, 0, 0, 0, "Left", NULL } },
            { "VerticalAlignment", { IM_TVAL_ENUM_STR, 0, 0, 0, 0, "Top", NULL } },
            { "Fill", { IM_TVAL_COLOR, (int32_t)0xFFFFFFFFu, (int32_t)0xFFFFFFFFu, (int32_t)0xFFFFFFFFu, -1, NULL, NULL } },
            { "Data", { IM_TVAL_PATH, 0, 3, 1, 0, NULL, NULL } },
            { "HorizontalAlignment", { IM_TVAL_ENUM_STR, 0, 0, 0, 0, "Left", NULL } },
            { "VerticalAlignment", { IM_TVAL_ENUM_STR, 0, 0, 0, 0, "Top", NULL } },
            { "Stroke", { IM_TVAL_COLOR, (int32_t)0xFFFFFFFFu, (int32_t)0xFFFFFFFFu, (int32_t)0xFFFFFFFFu, -1, NULL, NULL } },
            { "StrokeThickness", { IM_TVAL_FIXED, FX(2), 0, 0, 0, NULL, NULL } },
            { "Data", { IM_TVAL_PATH, 3, 2, 1, 0, NULL, NULL } }
        };
        static const im_template tpl = { "ArcAndLineAuto", "Control", 0, 0, 0, 3, 0, 0 };
        im_template_tables tbl = { NULL, elems, props, NULL, NULL, NULL, NULL, NULL, segs, 5u, NULL, 0u };
        im_tree tree;
        im_tree_init(&tree, alloc);
        im_node *root = im_tree_instantiate_custom_template(&tree, &pal, &tpl, NULL, elems, props, "root");
        im_node *sp = im_tree_find_by_name(root, "Root");
        im_state_machine sm;
        im_states_init_custom(&sm, &tpl, &tbl, &pal);
        im_states_apply_to_tree(&sm, root, 0);
        im_layout_run(&tree, root, FX(32), FX(32), IM_ONE);
        CHECK(sp->children[0]->desired_size.width == FX(20) && sp->children[0]->desired_size.height >= FX(9),
              "auto-sized semicircle measures to ~20x10 (non-zero height)");
        CHECK(sp->children[1]->desired_size.width == FX(21) && sp->children[1]->desired_size.height == FX(6),
              "Stretch=None auto-sized stroked line M0,5 L20,5 with StrokeThickness=2 measures 21x6 per WinUI shape.cpp:1295");
        im_tree_destroy_subtree(&tree, root);
    }


    /* 16. All-or-nothing OOM on combined fill+stroke (fail during stroke -> 0 fill pixels written). */
    {
        uint32_t pix[32 * 32];
        for (int i = 0; i < 1024; i++) pix[i] = 0x00123456u;
        im_surface s = { pix, 32, 32, 32, pal, IM_ONE, NULL, NULL, NULL, false };
        im_path p;
        im_path_init(&p, alloc, IM_FILL_NON_ZERO);
        im_path_move_to(&p, FX(4), FX(4));
        im_path_line_to(&p, FX(28), FX(4));
        im_path_line_to(&p, FX(28), FX(28));
        im_path_line_to(&p, FX(4), FX(28));
        im_path_close(&p);
        im_path_data pd = im_path_view(&p);
        im_stroke_style st = { FX(2), IM_CAP_FLAT, IM_CAP_FLAT, IM_CAP_FLAT, IM_JOIN_MITER, FX(10), NULL, 0u, 0 };
        /* Sweep memory limits so OOM hits during fill AND after fill succeeds while stroke allocates. */
        static const size_t limits[8] = { 64u, 128u, 256u, 512u, 768u, 1024u, 1536u, 2048u };
        bool saw_fail = false;
        int total_touched = 0;
        size_t total_leaked = 0u;
        for (int li = 0; li < 8; li++) {
            for (int i = 0; i < 1024; i++) pix[i] = 0x00123456u;
            heap_ctx oc = { GetProcessHeap(), false, limits[li], 0u };
            im_allocator oom_alloc = { h_alloc, h_realloc, h_free, &oc };
            bool ok = im_path_draw_stretched(&s, oom_alloc, &pd, (im_rect){ 0, 0, FX(32), FX(32) },
                                             0, 0x80FFFFFFu, &st, 0xFFFF0000u);
            if (!ok) {
                saw_fail = true;
                for (int i = 0; i < 1024; i++) if (pix[i] != 0x00123456u) total_touched++;
            }
            total_leaked += oc.used;
        }
        CHECK(saw_fail && total_touched == 0 && total_leaked == 0u,
              "combined fill+stroke OOM at any limit leaves 0 pixels modified and 0 bytes leaked");
        im_path_destroy(&p);
    }

    /* 17. Z terminates its contour: M0,0 L10,0 L10,10 Z L0,10 fills triangle only, not lower-left (2,8). */
    {
        uint32_t pix[16 * 16];
        for (int i = 0; i < 256; i++) pix[i] = 0u;
        im_surface s = { pix, 16, 16, 16, pal, IM_ONE, NULL, NULL, NULL, false };
        im_path p;
        im_path_init(&p, alloc, IM_FILL_NON_ZERO);
        im_path_move_to(&p, FX(0), FX(0));
        im_path_line_to(&p, FX(10), FX(0));
        im_path_line_to(&p, FX(10), FX(10));
        im_path_close(&p);
        im_path_line_to(&p, FX(0), FX(10));
        im_path_data pd = im_path_view(&p);
        CHECK(im_path_fill_argb(&s, alloc, &pd, 0xFFFFFFFFu), "fill Z-terminated contour + trailing line");
        CHECK((pix[2 * 16 + 8] & 0xFFu) == 255u && (pix[8 * 16 + 2] & 0xFFu) == 0u,
              "Z closes triangle without absorbing subsequent L0,10 into a square");
        im_path_destroy(&p);
    }

    /* 18. Dash phase past zero entry, exact-vertex transition, and closed-seam join. */
    {
        uint32_t pix[32 * 32];
        im_surface s = { pix, 32, 32, 32, pal, IM_ONE, NULL, NULL, NULL, false };
        /* 18a: Exact-vertex gap end: (2,10)->(12,10)->(12,20), thickness=2, dash={2,3} (4px on, 6px gap = 10px!). */
        for (int i = 0; i < 1024; i++) pix[i] = 0u;
        im_path p1;
        im_path_init(&p1, alloc, IM_FILL_NON_ZERO);
        im_path_move_to(&p1, FX(2), FX(10));
        im_path_line_to(&p1, FX(12), FX(10));
        im_path_line_to(&p1, FX(12), FX(20));
        im_fixed da1[2] = { FX(2), FX(3) };
        im_stroke_style st1 = { FX(2), IM_CAP_FLAT, IM_CAP_FLAT, IM_CAP_FLAT, IM_JOIN_MITER, FX(10), da1, 2u, 0 };
        im_path_data pd1 = im_path_view(&p1);
        CHECK(im_path_stroke_argb(&s, alloc, &pd1, &st1, 0xFFFFFFFFu), "stroke exact-vertex dash");
        CHECK((pix[12 * 32 + 12] & 0xFFu) > 200u, "dash resuming at exact vertex (12,10) paints vertical leg at (12,12)");
        im_path_destroy(&p1);

        /* 18b: Dotted {0, 2} with nonzero offset=1 (thickness=2, cycle=4): first dot at x=4+2=6, NOT x=4. */
        for (int i = 0; i < 1024; i++) pix[i] = 0u;
        im_path p2;
        im_path_init(&p2, alloc, IM_FILL_NON_ZERO);
        im_path_move_to(&p2, FX(4), FX(16));
        im_path_line_to(&p2, FX(24), FX(16));
        im_fixed da2[2] = { 0, FX(2) };
        im_stroke_style st2 = { FX(2), IM_CAP_ROUND, IM_CAP_ROUND, IM_CAP_ROUND, IM_JOIN_ROUND, FX(10), da2, 2u, FX(1) };
        im_path_data pd2 = im_path_view(&p2);
        CHECK(im_path_stroke_argb(&s, alloc, &pd2, &st2, 0xFFFFFFFFu), "stroke dotted {0,2} with offset=1");
        CHECK((pix[16 * 32 + 4] & 0xFFu) == 0u && (pix[16 * 32 + 6] & 0xFFu) > 100u,
              "dotted {0,2} with offset=1 advances past zero entry so dot lands at x=6 not x=4");
        im_path_destroy(&p2);
    }

    /* 19. Shape stretch preserves unscaled stroke thickness and UniformToFill clips to dst_rect. */
    {
        uint32_t pix[48 * 48];
        for (int i = 0; i < 48 * 48; i++) pix[i] = 0u;
        im_surface s = { pix, 48, 48, 48, pal, IM_ONE, NULL, NULL, NULL, false };
        im_path p;
        im_path_init(&p, alloc, IM_FILL_NON_ZERO);
        im_path_move_to(&p, FX(0), FX(0));
        im_path_line_to(&p, FX(10), FX(0));
        im_path_line_to(&p, FX(10), FX(10));
        im_path_line_to(&p, FX(0), FX(10));
        im_path_close(&p);
        im_path_data pd = im_path_view(&p);
        im_stroke_style st = { FX(2), IM_CAP_FLAT, IM_CAP_FLAT, IM_CAP_FLAT, IM_JOIN_MITER, FX(10), NULL, 0u, 0 };
        CHECK(im_path_draw_stretched(&s, alloc, &pd, (im_rect){ FX(4), FX(4), FX(44), FX(44) }, 1, 0u, &st, 0xFFFFFFFFu),
              "draw stretched 10x10->40x40 outlined box");
        /* Top stroke is y in [4, 6), so y=5 is lit and y=8 MUST be empty (stroke NOT scaled 4x to 8 px!). */
        CHECK((pix[5 * 48 + 24] & 0xFFu) > 200u && (pix[8 * 48 + 24] & 0xFFu) == 0u,
              "Stretch=Fill preserves unscaled 2px stroke thickness");
        im_path_destroy(&p);

        /* UniformToFill clips overflowing 20x10 rect strictly to [16, 28) x [16, 28). */
        for (int i = 0; i < 48 * 48; i++) pix[i] = 0u;
        im_path p2;
        im_path_init(&p2, alloc, IM_FILL_NON_ZERO);
        im_path_move_to(&p2, FX(0), FX(0));
        im_path_line_to(&p2, FX(20), FX(0));
        im_path_line_to(&p2, FX(20), FX(10));
        im_path_line_to(&p2, FX(0), FX(10));
        im_path_close(&p2);
        im_path_data pd2 = im_path_view(&p2);
        CHECK(im_path_draw_stretched(&s, alloc, &pd2, (im_rect){ FX(16), FX(16), FX(28), FX(28) }, 3, 0xFFFFFFFFu, NULL, 0u),
              "draw UniformToFill clipped rect");
        CHECK((pix[22 * 48 + 22] & 0xFFu) == 255u && (pix[22 * 48 + 14] & 0xFFu) == 0u && (pix[22 * 48 + 30] & 0xFFu) == 0u,
              "UniformToFill clips strictly to destination box");
        im_path_destroy(&p2);
    }

    /* 20. Group opacity for filled+stroked Path (overlap gets 50% opacity once, not 75% twice). */
    {
        static const im_template_path_seg segs[5] = {
            { IM_PATH_MOVE, FX(4), FX(4), 0, 0, 0, 0, 0, false, false },
            { IM_PATH_LINE, FX(20), FX(4), 0, 0, 0, 0, 0, false, false },
            { IM_PATH_LINE, FX(20), FX(20), 0, 0, 0, 0, 0, false, false },
            { IM_PATH_LINE, FX(4), FX(20), 0, 0, 0, 0, 0, false, false },
            { IM_PATH_CLOSE, 0, 0, 0, 0, 0, 0, 0, false, false }
        };
        static const im_template_element elems[2] = {
            { IM_ELEM_GRID, "Root", -1, 0, 0 },
            { IM_ELEM_PATH, "BothOp", 0, 0, 7 }
        };
        static const im_template_prop props[7] = {
            { "Width", { IM_TVAL_FIXED, FX(24), 0, 0, 0, NULL, NULL } },
            { "Height", { IM_TVAL_FIXED, FX(24), 0, 0, 0, NULL, NULL } },
            { "Fill", { IM_TVAL_COLOR, (int32_t)0xFFFFFFFFu, (int32_t)0xFFFFFFFFu, (int32_t)0xFFFFFFFFu, -1, NULL, NULL } },
            { "Stroke", { IM_TVAL_COLOR, (int32_t)0xFFFFFFFFu, (int32_t)0xFFFFFFFFu, (int32_t)0xFFFFFFFFu, -1, NULL, NULL } },
            { "StrokeThickness", { IM_TVAL_FIXED, FX(4), 0, 0, 0, NULL, NULL } },
            { "Opacity", { IM_TVAL_FIXED, IM_ONE / 2, 0, 0, 0, NULL, NULL } },
            { "Data", { IM_TVAL_PATH, 0, 5, 1, 0, NULL, NULL } }
        };
        static const im_template tpl = { "GroupOpPath", "Control", 0, 0, 0, 2, 0, 0 };
        im_template_tables tbl = { NULL, elems, props, NULL, NULL, NULL, NULL, NULL, segs, 5u, NULL, 0u };
        im_tree tree;
        im_tree_init(&tree, alloc);
        im_node *root = im_tree_instantiate_custom_template(&tree, &pal, &tpl, NULL, elems, props, "root");
        im_node *bp = im_tree_find_by_name(root, "BothOp");
        im_state_machine sm;
        im_states_init_custom(&sm, &tpl, &tbl, &pal);
        im_states_apply_to_tree(&sm, root, 0);
        im_layout_run(&tree, root, FX(24), FX(24), IM_ONE);
        uint32_t pix[24 * 24];
        for (int i = 0; i < 576; i++) pix[i] = 0u;
        im_surface s = { pix, 24, 24, 24, pal, IM_ONE, NULL, NULL, NULL, false };
        CHECK(im_states_draw_path_node(&sm, bp, &s, alloc, NULL, 0), "draw filled+stroked Path at Opacity=0.5");
        uint32_t overlap_r = (pix[5 * 24 + 12] >> 16) & 0xFFu;
        uint32_t interior_r = (pix[12 * 24 + 12] >> 16) & 0xFFu;
        CHECK(overlap_r >= 120u && overlap_r <= 136u && interior_r >= 120u && interior_r <= 136u,
              "filled+stroked Path at Opacity=0.5 composites overlap once (~128), not twice (~191)");
        im_tree_destroy_subtree(&tree, root);
    }


    /* 21. Unnamed bound Path + equal-size geometry replacement marks paint_dirty. */
    {
        static const im_template_path_seg segs[8] = {
            /* 0..3: 10x10 upper-right triangle */
            { IM_PATH_MOVE, FX(0), FX(0), 0, 0, 0, 0, 0, false, false },
            { IM_PATH_LINE, FX(10), FX(0), 0, 0, 0, 0, 0, false, false },
            { IM_PATH_LINE, FX(10), FX(10), 0, 0, 0, 0, 0, false, false },
            { IM_PATH_CLOSE, 0, 0, 0, 0, 0, 0, 0, false, false },
            /* 4..7: 10x10 lower-left triangle (EXACT SAME 10x10 size!) */
            { IM_PATH_MOVE, FX(0), FX(0), 0, 0, 0, 0, 0, false, false },
            { IM_PATH_LINE, FX(10), FX(10), 0, 0, 0, 0, 0, false, false },
            { IM_PATH_LINE, FX(0), FX(10), 0, 0, 0, 0, 0, false, false },
            { IM_PATH_CLOSE, 0, 0, 0, 0, 0, 0, 0, false, false }
        };
        static const im_template_element elems[2] = {
            { IM_ELEM_GRID, "Root", -1, 0, 0 },
            { IM_ELEM_PATH, NULL, 0, 0, 2 } /* unnamed bound path */
        };
        static const im_template_prop props[2] = {
            { "Fill", { IM_TVAL_COLOR, (int32_t)0xFFFFFFFFu, (int32_t)0xFFFFFFFFu, (int32_t)0xFFFFFFFFu, -1, NULL, NULL } },
            { "Data", { IM_TVAL_TEMPLATE_BINDING, 0, 0, 0, 0, "Content", NULL } }
        };
        static const im_template tpl = { "UnnamedBound", "Control", 0, 0, 0, 2, 0, 0 };
        im_template_tables tbl = { NULL, elems, props, NULL, NULL, NULL, NULL, NULL, segs, 8u, NULL, 0u };
        im_tree tree;
        im_tree_init(&tree, alloc);
        im_node *root = im_tree_instantiate_custom_template(&tree, &pal, &tpl, NULL, elems, props, "root");
        im_node *g = im_tree_find_by_name(root, "Root");
        im_node *ub = g->children[0];
        im_state_machine sm;
        im_states_init_custom(&sm, &tpl, &tbl, &pal);
        im_states_set_binding(&sm, "Content", (im_template_value){ IM_TVAL_PATH, 0, 4, 1, 0, NULL, NULL });
        im_states_apply_to_tree(&sm, root, 0);
        im_layout_run(&tree, root, FX(16), FX(16), IM_ONE);
        CHECK(ub->name == NULL && ub->desired_size.width == FX(10) && ub->desired_size.height == FX(10),
              "unnamed bound Path resolves Content binding and measures 10x10");
        ub->paint_dirty = false;
        /* Swap to DIFFERENT 10x10 geometry -> must mark paint_dirty even though size did not change! */
        im_states_set_binding(&sm, "Content", (im_template_value){ IM_TVAL_PATH, 4, 4, 1, 0, NULL, NULL });
        im_states_apply_to_tree(&sm, root, 10);
        CHECK(ub->paint_dirty, "equal-size geometry swap on bound Path marks paint_dirty for incremental redraw");
        im_tree_destroy_subtree(&tree, root);
    }


    /* 22. Degenerate IM_SPREAD_REPEAT linear and radial gradients return last stop (not first stop). */
    {
        im_gradient_stop st[2] = { { 0, 0xFFFF0000u }, { IM_ONE, 0xFF0000FFu } };
        im_linear_gradient lg = { FX(10), FX(10), FX(10), FX(10), IM_MAPPING_ABSOLUTE, IM_SPREAD_REPEAT, IM_GRAD_SPACE_SRGB, st, 2u };
        im_radial_gradient rg = { FX(10), FX(10), 0, 0, FX(10), FX(10), IM_MAPPING_ABSOLUTE, IM_SPREAD_REPEAT, IM_GRAD_SPACE_SRGB, st, 2u };
        uint32_t cl = im_linear_gradient_eval(&lg, (im_rect){ 0, 0, FX(20), FX(20) }, IM_ONE, 0, 0);
        uint32_t cr = im_radial_gradient_eval(&rg, (im_rect){ 0, 0, FX(20), FX(20) }, IM_ONE, 0, 0);
        CHECK(cl == 0xFF0000FFu && cr == 0xFF0000FFu,
              "degenerate Repeat linear and radial gradients return last stop (blue), not wrapped first stop (red)");
    }

    /* 23. Uncovered public gradient path entry points: fill_path_linear, fill_path_radial, stroke_path_radial. */
    {
        uint32_t pix[32 * 32];
        im_surface s = { pix, 32, 32, 32, pal, IM_ONE, NULL, NULL, NULL, false };
        im_path sq;
        im_path_init(&sq, alloc, IM_FILL_NON_ZERO);
        im_path_move_to(&sq, FX(6), FX(6));
        im_path_line_to(&sq, FX(26), FX(6));
        im_path_line_to(&sq, FX(26), FX(26));
        im_path_line_to(&sq, FX(6), FX(26));
        im_path_close(&sq);
        im_path_data pd = im_path_view(&sq);

        /* 23a: im_gradient_fill_path_linear (red on left -> blue on right, exterior background preserved). */
        for (int i = 0; i < 1024; i++) pix[i] = 0x00102030u;
        im_gradient_stop st_rb[2] = { { 0, 0xFFFF0000u }, { IM_ONE, 0xFF0000FFu } };
        im_linear_gradient lg = { 0, 0, IM_ONE, 0, IM_MAPPING_RELATIVE, IM_SPREAD_PAD, IM_GRAD_SPACE_SRGB, st_rb, 2u };
        CHECK(im_gradient_fill_path_linear(&s, alloc, &pd, &lg), "im_gradient_fill_path_linear succeeds");
        uint32_t fl_l = pix[16 * 32 + 8], fl_r = pix[16 * 32 + 24];
        CHECK(((fl_l >> 16) & 0xFFu) > 200u && (fl_l & 0xFFu) < 60u &&
              (fl_r & 0xFFu) > 200u && ((fl_r >> 16) & 0xFFu) < 60u &&
              pix[2 * 32 + 2] == 0x00102030u && pix[30 * 32 + 30] == 0x00102030u,
              "im_gradient_fill_path_linear paints linear gradient inside path and preserves exterior");

        /* 23b: im_gradient_fill_path_radial (green center -> magenta rim, exterior background preserved). */
        for (int i = 0; i < 1024; i++) pix[i] = 0x00102030u;
        im_gradient_stop st_gm[2] = { { 0, 0xFF00FF00u }, { IM_ONE, 0xFFFF00FFu } };
        im_radial_gradient rg = im_radial_gradient_default(st_gm, 2u);
        CHECK(im_gradient_fill_path_radial(&s, alloc, &pd, &rg), "im_gradient_fill_path_radial succeeds");
        uint32_t fr_c = pix[16 * 32 + 16], fr_e = pix[16 * 32 + 7];
        CHECK(((fr_c >> 8) & 0xFFu) > 200u && ((fr_c >> 16) & 0xFFu) < 60u &&
              ((fr_e >> 16) & 0xFFu) > 180u && (fr_e & 0xFFu) > 180u && ((fr_e >> 8) & 0xFFu) < 90u &&
              pix[2 * 32 + 2] == 0x00102030u && pix[30 * 32 + 30] == 0x00102030u,
              "im_gradient_fill_path_radial paints radial gradient inside path and preserves exterior");

        /* 23c: im_gradient_stroke_path_radial (left-shifted green center -> blue far stroke, hollow interior & exterior preserved). */
        for (int i = 0; i < 1024; i++) pix[i] = 0x00102030u;
        im_gradient_stop st_gb[2] = { { 0, 0xFF00FF00u }, { IM_ONE, 0xFF0000FFu } };
        im_radial_gradient rgs = im_radial_gradient_default(st_gb, 2u);
        rgs.center_x = (IM_ONE / 5);
        rgs.origin_x = (IM_ONE / 5);
        rgs.radius_x = (IM_ONE / 2);
        rgs.radius_y = (IM_ONE / 2);
        im_stroke_style st = { FX(4), IM_CAP_FLAT, IM_CAP_FLAT, IM_CAP_FLAT, IM_JOIN_MITER, FX(10), NULL, 0u, 0 };
        CHECK(im_gradient_stroke_path_radial(&s, alloc, &pd, &st, &rgs), "im_gradient_stroke_path_radial succeeds");
        uint32_t sr_l = pix[16 * 32 + 6], sr_r = pix[16 * 32 + 26];
        CHECK(((sr_l >> 8) & 0xFFu) > 160u && (sr_r & 0xFFu) > 200u && ((sr_r >> 8) & 0xFFu) < 60u &&
              pix[16 * 32 + 16] == 0x00102030u && pix[1 * 32 + 1] == 0x00102030u,
              "im_gradient_stroke_path_radial paints radial gradient on stroke and preserves hollow center and exterior");
        im_path_destroy(&sq);
    }

    /* 24. Transactional im_path_arc_angles OOM rollback and retry equivalence (without discarding prefix). */
    {
        /* Start with a path that has a multi-command prefix up to cap-2 so arc hits OOM partway through appending. */
        heap_ctx oc = { GetProcessHeap(), false, 0u, 0u };
        im_allocator oom_alloc = { h_alloc, h_realloc, h_free, &oc };
        im_path p;
        im_path_init(&p, oom_alloc, IM_FILL_NON_ZERO);
        CHECK(im_path_move_to(&p, FX(1), FX(2)) && im_path_line_to(&p, FX(5), FX(6)), "seed oom path");
        while (p.cap > 0u && p.count + 2u < p.cap) {
            CHECK(im_path_line_to(&p, FX(9 + (int)p.count), FX(3 + (int)p.count)), "pad oom prefix to cap-2");
        }
        uint32_t pre_count = p.count;

        /* Build one-shot reference with the EXACT same prefix followed by the 270-deg arc! */
        im_path ref;
        im_path_init(&ref, alloc, IM_FILL_NON_ZERO);
        CHECK(im_path_move_to(&ref, FX(1), FX(2)) && im_path_line_to(&ref, FX(5), FX(6)), "seed ref path");
        while (ref.count < pre_count) {
            CHECK(im_path_line_to(&ref, FX(9 + (int)ref.count), FX(3 + (int)ref.count)), "pad ref prefix identically");
        }
        CHECK(im_path_arc_angles(&ref, FX(20), FX(20), FX(10), FX(8), FX(15), FX(270), true), "ref 270-deg arc");

        /* Limit heap to current used bytes so the first arc command fits in-place and the next triggers OOM realloc! */
        oc.limit = oc.used;
        bool arc_ok = im_path_arc_angles(&p, FX(20), FX(20), FX(10), FX(8), FX(15), FX(270), true);
        CHECK(!arc_ok && p.count == pre_count, "failed im_path_arc_angles restores exact pre-call command count");
        bool intact = (p.count == pre_count);
        for (uint32_t i = 0; intact && i < pre_count; i++) {
            const uint8_t *pa = (const uint8_t *)&p.segs[i];
            const uint8_t *ra = (const uint8_t *)&ref.segs[i];
            for (size_t k = 0; k < sizeof(im_path_seg); k++) {
                if (pa[k] != ra[k]) { intact = false; break; }
            }
        }
        CHECK(intact, "failed im_path_arc_angles preserves every pre-existing command byte untouched");

        /* Lift OOM limit and retry DIRECTLY on the post-failure path without altering p.count! */
        oc.limit = 0u;
        CHECK(im_path_arc_angles(&p, FX(20), FX(20), FX(10), FX(8), FX(15), FX(270), true), "retry arc after OOM succeeds");
        bool eq = (p.count == ref.count);
        for (uint32_t i = 0; eq && i < ref.count; i++) {
            const uint8_t *pa = (const uint8_t *)&p.segs[i];
            const uint8_t *ra = (const uint8_t *)&ref.segs[i];
            for (size_t k = 0; k < sizeof(im_path_seg); k++) {
                if (pa[k] != ra[k]) { eq = false; break; }
            }
        }
        CHECK(eq, "retried im_path_arc_angles on post-failure path produces exact same commands as one-shot call");
        im_path_destroy(&p);
        im_path_destroy(&ref);
    }

    /* 25. Consecutive-frame dirty-rect invalidation and repaint (shrink + clear without full framebuffer wipe). */
    {
        static const im_template_path_seg segs[10] = {
            /* 0..4: 14x10 rectangle */
            { IM_PATH_MOVE, FX(0), FX(0), 0, 0, 0, 0, 0, false, false },
            { IM_PATH_LINE, FX(14), FX(0), 0, 0, 0, 0, 0, false, false },
            { IM_PATH_LINE, FX(14), FX(10), 0, 0, 0, 0, 0, false, false },
            { IM_PATH_LINE, FX(0), FX(10), 0, 0, 0, 0, 0, false, false },
            { IM_PATH_CLOSE, 0, 0, 0, 0, 0, 0, 0, false, false },
            /* 5..9: smaller 6x4 rectangle */
            { IM_PATH_MOVE, FX(0), FX(0), 0, 0, 0, 0, 0, false, false },
            { IM_PATH_LINE, FX(6), FX(0), 0, 0, 0, 0, 0, false, false },
            { IM_PATH_LINE, FX(6), FX(4), 0, 0, 0, 0, 0, false, false },
            { IM_PATH_LINE, FX(0), FX(4), 0, 0, 0, 0, 0, false, false },
            { IM_PATH_CLOSE, 0, 0, 0, 0, 0, 0, 0, false, false }
        };
        static const im_template_element elems[2] = {
            { IM_ELEM_STACK_PANEL, "Root", -1, 0, 0 },
            { IM_ELEM_PATH, "LivePath", 0, 0, 4 }
        };
        static const im_template_prop props[4] = {
            { "HorizontalAlignment", { IM_TVAL_ENUM_STR, 0, 0, 0, 0, "Left", NULL } },
            { "VerticalAlignment", { IM_TVAL_ENUM_STR, 0, 0, 0, 0, "Top", NULL } },
            { "Fill", { IM_TVAL_COLOR, (int32_t)0xFFFFFFFFu, (int32_t)0xFFFFFFFFu, (int32_t)0xFFFFFFFFu, -1, NULL, NULL } },
            { "Data", { IM_TVAL_TEMPLATE_BINDING, 0, 0, 0, 0, "Content", NULL } }
        };
        static const im_template tpl = { "DirtyPath", "Control", 0, 0, 0, 2, 0, 0 };
        im_template_tables tbl = { NULL, elems, props, NULL, NULL, NULL, NULL, NULL, segs, 10u, NULL, 0u };

        im_tree tree;
        im_tree_init(&tree, alloc);
        im_node *root = im_tree_instantiate_custom_template(&tree, &pal, &tpl, NULL, elems, props, "root");
        im_node *lp = im_tree_find_by_name(root, "LivePath");
        im_state_machine sm;
        im_states_init_custom(&sm, &tpl, &tbl, &pal);

        uint32_t pix[32 * 32];
        const uint32_t bg = 0x00102030u;
        for (int i = 0; i < 1024; i++) pix[i] = bg;
        im_layer_ctx lctx;
        im_surface s = { pix, 32, 32, 32, pal, IM_ONE, &lctx, NULL, NULL, false };
        im_layer_init(&lctx, &s, alloc, 1024u * 1024u);
        im_dirty_list dl;
        im_dirty_init(&dl, 32, 32);

        /* Frame 1: bind 14x10 rectangle and paint into dirty rects. */
        CHECK(im_states_set_binding(&sm, "Content", (im_template_value){ IM_TVAL_PATH, 0, 5, 1, 0, NULL, NULL }), "dirty frame 1 bind");
        im_states_apply_to_tree(&sm, root, 0);
        im_layout_run(&tree, root, FX(32), FX(32), IM_ONE);
        im_dirty_clear(&dl);
        im_dirty_collect_tree(&dl, &tree, root, IM_ONE);
        CHECK(dl.count > 0u, "frame 1 produces dirty rects");
        for (uint32_t r = 0; r < dl.count; r++) {
            im_irect dr = dl.rects[r];
            for (int32_t y = dr.top; y < dr.bottom; y++) {
                for (int32_t x = dr.left; x < dr.right; x++) pix[y * 32 + x] = bg;
            }
            CHECK(im_dirty_push_clip(&lctx, dr), "push frame 1 dirty clip");
            CHECK(im_states_draw_path_node(&sm, lp, &s, alloc, NULL, 0), "draw frame 1 path");
            im_layer_pop_clip(&lctx);
        }
        CHECK(pix[8 * 32 + 12] == 0x00FFFFFFu && pix[2 * 32 + 3] == 0x00FFFFFFu, "frame 1 paints 14x10 footprint");

        /* Frame 2: shrink to 6x4 rectangle WITHOUT clearing framebuffer outside dirty rects. */
        CHECK(im_states_set_binding(&sm, "Content", (im_template_value){ IM_TVAL_PATH, 5, 5, 1, 0, NULL, NULL }), "dirty frame 2 bind");
        im_states_apply_to_tree(&sm, root, 10);
        im_layout_run(&tree, root, FX(32), FX(32), IM_ONE);
        im_dirty_clear(&dl);
        im_dirty_collect_tree(&dl, &tree, root, IM_ONE);
        CHECK(dl.count > 0u, "shrinking bound Path produces dirty rects covering old footprint");
        for (uint32_t r = 0; r < dl.count; r++) {
            im_irect dr = dl.rects[r];
            for (int32_t y = dr.top; y < dr.bottom; y++) {
                for (int32_t x = dr.left; x < dr.right; x++) pix[y * 32 + x] = bg;
            }
            CHECK(im_dirty_push_clip(&lctx, dr), "push frame 2 dirty clip");
            CHECK(im_states_draw_path_node(&sm, lp, &s, alloc, NULL, 10), "draw frame 2 path");
            im_layer_pop_clip(&lctx);
        }
        CHECK(pix[2 * 32 + 3] == 0x00FFFFFFu && pix[8 * 32 + 12] == bg,
              "shrinking bound Path clears old footprint at (12, 8) back to background via dirty rects");

        /* Frame 3: clear binding WITHOUT clearing framebuffer outside dirty rects. */
        im_states_clear_binding(&sm, "Content");
        im_states_apply_to_tree(&sm, root, 20);
        im_layout_run(&tree, root, FX(32), FX(32), IM_ONE);
        im_dirty_clear(&dl);
        im_dirty_collect_tree(&dl, &tree, root, IM_ONE);
        CHECK(dl.count > 0u, "clearing bound Path produces dirty rects covering previous 6x4 footprint");
        for (uint32_t r = 0; r < dl.count; r++) {
            im_irect dr = dl.rects[r];
            for (int32_t y = dr.top; y < dr.bottom; y++) {
                for (int32_t x = dr.left; x < dr.right; x++) pix[y * 32 + x] = bg;
            }
            CHECK(im_dirty_push_clip(&lctx, dr), "push frame 3 dirty clip");
            CHECK(im_states_draw_path_node(&sm, lp, &s, alloc, NULL, 20), "draw frame 3 path");
            im_layer_pop_clip(&lctx);
        }
        int stale = 0;
        for (int i = 0; i < 1024; i++) if (pix[i] != bg) stale++;
        CHECK(stale == 0, "clearing bound Path leaves zero stale pixels across persistent framebuffer");

        im_layer_destroy(&lctx);
        im_tree_destroy_subtree(&tree, root);
    }


    /* 26. Visual-state Stroke on auto-sized horizontal Path (M0,0 L20,0, StrokeThickness=2). */
    {
        /* Unstretched M0,0 L20,0 path with StrokeThickness=2 and NO base Stroke; Pressed state adds Stroke=#FFFF0000. */
        static const im_template_path_seg segs[2] = {
            { IM_PATH_MOVE, FX(0), FX(0), 0, 0, 0, 0, 0, false, false },
            { IM_PATH_LINE, FX(20), FX(0), 0, 0, 0, 0, 0, false, false }
        };
        static const im_template_element elems[2] = {
            { IM_ELEM_STACK_PANEL, "Root", -1, 0, 0 },
            { IM_ELEM_PATH, "StateLine", 0, 0, 4 }
        };
        static const im_template_prop props[4] = {
            { "HorizontalAlignment", { IM_TVAL_ENUM_STR, 0, 0, 0, 0, "Left", NULL } },
            { "VerticalAlignment", { IM_TVAL_ENUM_STR, 0, 0, 0, 0, "Top", NULL } },
            { "StrokeThickness", { IM_TVAL_FIXED, FX(2), 0, 0, 0, NULL, NULL } },
            { "Data", { IM_TVAL_PATH, 0, 2, 1, 0, NULL, NULL } }
        };
        static const im_template_setter state_setters[1] = {
            { "StateLine", "Stroke", { IM_TVAL_COLOR, (int32_t)0xFFFF0000u, (int32_t)0xFFFF0000u, (int32_t)0xFFFF0000u, -1, NULL, NULL } }
        };
        static const im_template_state states[2] = {
            { "Normal", 0, 0, 0, 0 },
            { "Pressed", 0, 1, 0, 0 }
        };
        static const im_template_group groups[1] = {
            { "CommonStates", 0, 2, 0, 0 }
        };
        static const im_template tpl = { "StateStrokeLine", "Control", 0, 0, 0, 2, 0, 1 };
        im_template_tables tbl = { state_setters, elems, props, groups, states, NULL, NULL, NULL, segs, 2u, NULL, 0u };

        im_tree tree;
        im_tree_init(&tree, alloc);
        im_node *root = im_tree_instantiate_custom_template(&tree, &pal, &tpl, NULL, elems, props, "root");
        im_node *sl = im_tree_find_by_name(root, "StateLine");
        im_state_machine sm;
        im_states_init_custom(&sm, &tpl, &tbl, &pal);

        uint32_t pix[32 * 8];
        im_surface s = { pix, 32, 8, 32, pal, IM_ONE, NULL, NULL, NULL, false };

        /* Normal: no stroke -> 20x0, 0 pixels. */
        im_states_go_to(&sm, "Normal", 0);
        im_states_apply_to_tree(&sm, root, 0);
        im_layout_run(&tree, root, FX(32), FX(8), IM_ONE);
        CHECK(sl->desired_size.width == FX(20) && sl->desired_size.height == 0,
              "auto-sized M0,0 L20,0 without base Stroke measures 20x0 in Normal");
        for (int i = 0; i < 256; i++) pix[i] = 0u;
        CHECK(im_states_draw_path_node(&sm, sl, &s, alloc, NULL, 0), "draw StateLine in Normal");
        int lit0 = 0;
        for (int i = 0; i < 256; i++) if (pix[i] != 0u) lit0++;
        CHECK(lit0 == 0, "StateLine paints 0 pixels in Normal");

        /* Pressed: visual-state Stroke adds stroke/2 -> measures 21x1 and paints visible red pixels! */
        im_states_go_to(&sm, "Pressed", 10);
        im_states_apply_to_tree(&sm, root, 10);
        im_layout_run(&tree, root, FX(32), FX(8), IM_ONE);
        CHECK(sl->desired_size.width == FX(21) && sl->desired_size.height == FX(1),
              "visual-state Stroke on auto-sized M0,0 L20,0 with StrokeThickness=2 updates desired_size to 21x1");
        for (int i = 0; i < 256; i++) pix[i] = 0u;
        CHECK(im_states_draw_path_node(&sm, sl, &s, alloc, NULL, 10), "draw StateLine in Pressed");
        int red1 = 0;
        for (int i = 0; i < 256; i++) if (((pix[i] >> 16) & 0xFFu) > 128u) red1++;
        CHECK(red1 >= 15, "visual-state Stroke on auto-sized horizontal Path paints visible red pixels in Pressed");

        /* Return to Normal: reverts to 20x0 and 0 pixels. */
        im_states_go_to(&sm, "Normal", 20);
        im_states_apply_to_tree(&sm, root, 20);
        im_layout_run(&tree, root, FX(32), FX(8), IM_ONE);
        CHECK(sl->desired_size.width == FX(20) && sl->desired_size.height == 0,
              "returning to Normal restores 20x0 desired_size");
        im_tree_destroy_subtree(&tree, root);
    }


    /* 27. Compiled Path filled and stroked with multi-stop theme brush AccentButtonBorderBrush preserves spatial gradient. */
    {
        static const im_template_path_seg segs[10] = {
            { IM_PATH_MOVE, FX(0), FX(0), 0, 0, 0, 0, 0, false, false },
            { IM_PATH_LINE, FX(48), FX(0), 0, 0, 0, 0, 0, false, false },
            { IM_PATH_LINE, FX(48), FX(32), 0, 0, 0, 0, 0, false, false },
            { IM_PATH_LINE, FX(0), FX(32), 0, 0, 0, 0, 0, false, false },
            { IM_PATH_CLOSE, 0, 0, 0, 0, 0, 0, 0, false, false },
            { IM_PATH_MOVE, FX(3), FX(3), 0, 0, 0, 0, 0, false, false },
            { IM_PATH_LINE, FX(45), FX(3), 0, 0, 0, 0, 0, false, false },
            { IM_PATH_LINE, FX(45), FX(29), 0, 0, 0, 0, 0, false, false },
            { IM_PATH_LINE, FX(3), FX(29), 0, 0, 0, 0, 0, false, false },
            { IM_PATH_CLOSE, 0, 0, 0, 0, 0, 0, 0, false, false }
        };
        static const im_template_element elems[3] = {
            { IM_ELEM_GRID, "Root", -1, 0, 0 },
            { IM_ELEM_PATH, "GradFill", 0, 0, 4 },
            { IM_ELEM_PATH, "GradStroke", 0, 4, 5 }
        };
        static const im_template_prop props[9] = {
            { "Width", { IM_TVAL_FIXED, FX(48), 0, 0, 0, NULL, NULL } },
            { "Height", { IM_TVAL_FIXED, FX(32), 0, 0, 0, NULL, NULL } },
            { "Fill", { IM_TVAL_BRUSH, IM_BRUSH_AccentButtonBorderBrush, 0, 0, 0, NULL, NULL } },
            { "Data", { IM_TVAL_PATH, 0, 5, 1, 0, NULL, NULL } },
            { "Width", { IM_TVAL_FIXED, FX(48), 0, 0, 0, NULL, NULL } },
            { "Height", { IM_TVAL_FIXED, FX(32), 0, 0, 0, NULL, NULL } },
            { "Stroke", { IM_TVAL_BRUSH, IM_BRUSH_AccentButtonBorderBrush, 0, 0, 0, NULL, NULL } },
            { "StrokeThickness", { IM_TVAL_FIXED, FX(6), 0, 0, 0, NULL, NULL } },
            { "Data", { IM_TVAL_PATH, 5, 5, 1, 0, NULL, NULL } }
        };
        static const im_template tpl = { "ThemeGradTest", "Control", 0, 0, 0, 3, 0, 0 };
        im_template_tables tbl = { NULL, elems, props, NULL, NULL, NULL, NULL, NULL, segs, 10u, NULL, 0u };
        im_palette light_pal = pal;
        light_pal.theme = IM_LIGHT;

        im_tree tree;
        im_tree_init(&tree, alloc);
        im_node *root = im_tree_instantiate_custom_template(&tree, &light_pal, &tpl, NULL, elems, props, "root");
        im_node *pf = im_tree_find_by_name(root, "GradFill");
        im_node *ps = im_tree_find_by_name(root, "GradStroke");
        im_state_machine sm;
        im_states_init_custom(&sm, &tpl, &tbl, &light_pal);
        im_states_apply_to_tree(&sm, root, 0);
        im_layout_run(&tree, root, FX(48), FX(32), IM_ONE);

        uint32_t pix[48 * 32];
        im_surface s = { pix, 48, 32, 48, light_pal, IM_ONE, NULL, NULL, NULL, false };

        for (int i = 0; i < 48 * 32; i++) pix[i] = 0x00F3F3F3u;
        CHECK(im_states_draw_path_node(&sm, pf, &s, alloc, NULL, 0), "draw AccentButtonBorderBrush filled Path");
        int ft = (int)(pix[4 * 48 + 24] & 0xFFu);
        int fb = (int)(pix[31 * 48 + 24] & 0xFFu);
        CHECK(ft >= 240 && fb <= 155 && (ft - fb) >= 80,
              "compiled Path Fill with AccentButtonBorderBrush varies spatially from light top to dark bottom");

        for (int i = 0; i < 48 * 32; i++) pix[i] = 0x00F3F3F3u;
        CHECK(im_states_draw_path_node(&sm, ps, &s, alloc, NULL, 0), "draw AccentButtonBorderBrush stroked Path");
        int st_top = (int)(pix[3 * 48 + 24] & 0xFFu);
        int st_bot = (int)(pix[31 * 48 + 24] & 0xFFu);
        CHECK(st_top >= 240 && st_bot <= 155 && (st_top - st_bot) >= 80 && pix[16 * 48 + 24] == 0x00F3F3F3u,
              "compiled Path Stroke with AccentButtonBorderBrush varies spatially from light top to dark bottom");
        im_tree_destroy_subtree(&tree, root);
    }


    if (g_failures > 0) {
        write_str(STD_ERROR_HANDLE, "test_path: FAILED\n");
        return 1;
    }
    write_str(STD_OUTPUT_HANDLE, "test_path: ALL PASSED\n");
    return 0;
}
