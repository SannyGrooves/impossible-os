/* Impossible UI: drawing speed benchmark, fast-row/SIMD parity, and scroll-blit verification (D01 T01 s18). */
#include <impossible/base.h>
#include <windows.h>
#include "accent.h"
#include "button.h"
#include "dirty.h"
#include "draw.h"
#include "layer.h"
#include "shadow.h"
#include "simd/simd.h"
#include "tree.h"

#define FX(n) ((im_fixed)((int64_t)(n) * IM_ONE))
#define BENCH_W 320
#define BENCH_H 240

static uint32_t g_pix[BENCH_W * BENCH_H];
static uint32_t g_ref[BENCH_W * BENCH_H];
static uint32_t g_alt[BENCH_W * BENCH_H];

static void write_str(DWORD hid, const char *s) {
    HANDLE h = GetStdHandle(hid);
    DWORD len = 0;
    while (s[len]) len++;
    DWORD written = 0;
    WriteFile(h, s, len, &written, NULL);
}

static void write_u64(DWORD hid, uint64_t u) {
    char buf[32], out[32];
    int n = 0;
    if (u == 0) buf[n++] = '0';
    else while (u > 0) { buf[n++] = (char)('0' + (u % 10u)); u /= 10u; }
    for (int i = 0; i < n; i++) out[i] = buf[n - 1 - i];
    out[n] = 0;
    write_str(hid, out);
}

static bool str_eq(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a && *b) {
        if (*a != *b) return false;
        a++; b++;
    }
    return *a == 0 && *b == 0;
}

/* Pin to a non-CPU0 core (e.g. core 2) to avoid P-core/E-core migration and CPU0 timer interrupts,
   and read per-thread CPU cycles via QueryThreadCycleTime so OS preemption never pollutes trials. */
typedef DWORD_PTR (WINAPI *set_thread_affinity_fn)(HANDLE, DWORD_PTR);
typedef BOOL (WINAPI *set_thread_priority_fn)(HANDLE, int);
typedef BOOL (WINAPI *query_thread_cycle_time_fn)(HANDLE, PULONG64);

static int g_bench_pinned = 0;
static query_thread_cycle_time_fn g_query_thread_cycles = NULL;

static void pin_bench_thread(void) {
    if (g_bench_pinned) return;
    g_bench_pinned = 1;
    HMODULE k32 = LoadLibraryW(L"kernel32.dll");
    if (!k32) return;
    g_query_thread_cycles = (query_thread_cycle_time_fn)(void *)GetProcAddress(k32, "QueryThreadCycleTime");
    HANDLE self = (HANDLE)(intptr_t)-2;
    set_thread_priority_fn set_prio = (set_thread_priority_fn)(void *)GetProcAddress(k32, "SetThreadPriority");
    if (set_prio) {
        (void)set_prio(self, 2 /* THREAD_PRIORITY_HIGHEST */);
    }
    set_thread_affinity_fn set_aff = (set_thread_affinity_fn)(void *)GetProcAddress(k32, "SetThreadAffinityMask");
    if (!set_aff) return;
    if (!set_aff(self, (DWORD_PTR)4u)) {
        if (!set_aff(self, (DWORD_PTR)2u)) {
            (void)set_aff(self, (DWORD_PTR)1u);
        }
    }
}

static bool g_use_thread_cycles = false;

static void select_cycle_counter(void) {
    if (!g_bench_pinned) pin_bench_thread();
    if (g_query_thread_cycles) {
        ULONG64 c = 0;
        if (g_query_thread_cycles((HANDLE)(intptr_t)-2, &c)) {
            g_use_thread_cycles = true;
            return;
        }
    }
    g_use_thread_cycles = false;
}

static bool read_cycles(uint64_t *out) {
    if (!g_bench_pinned) select_cycle_counter();
    if (g_use_thread_cycles) {
        ULONG64 c = 0;
        if (!g_query_thread_cycles((HANDLE)(intptr_t)-2, &c)) {
            return false;
        }
        *out = (uint64_t)c;
        return true;
    }
    uint32_t lo = 0, hi = 0;
    __asm__ __volatile__("lfence\n\trdtsc" : "=a"(lo), "=d"(hi) : : "memory");
    *out = ((uint64_t)hi << 32) | (uint64_t)lo;
    return true;
}

typedef struct heap_ctx {
    HANDLE heap;
    size_t used;
} heap_ctx;

static void *h_alloc(IM_CONTEXT void *ctx, size_t n) {
    heap_ctx *h = (heap_ctx *)ctx;
    void *p = HeapAlloc(h->heap, 0, n ? n : 1u);
    if (p) h->used += n;
    return p;
}

static void *h_realloc(IM_CONTEXT void *ctx, void *p, size_t old_n, size_t new_n) {
    heap_ctx *h = (heap_ctx *)ctx;
    if (!p) return h_alloc(ctx, new_n);
    void *q = HeapReAlloc(h->heap, 0, p, new_n ? new_n : 1u);
    if (q) h->used = h->used - old_n + new_n;
    return q;
}

static void h_free(IM_CONTEXT void *ctx, void *p, size_t n) {
    heap_ctx *h = (heap_ctx *)ctx;
    if (!p) return;
    HeapFree(h->heap, 0, p);
    if (h->used >= n) h->used -= n;
}

static uint32_t g_rng = 0x12345678u;
static uint32_t next_rng(void) {
    uint32_t x = g_rng;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    g_rng = x;
    return x;
}

static void fill_pattern(uint32_t *buf, int n) {
    for (int i = 0; i < n; i++) {
        uint32_t v = (uint32_t)(i * 2654435761u);
        buf[i] = 0xAA000000u | (v & 0x00FFFFFFu);
    }
}

static void verbatim_fill_span_opaque(uint32_t *dst, int count, uint32_t rgb24) {
    for (int i = 0; i < count; i++) dst[i] = rgb24;
}

/* Verify plain == fast_scalar == sse2 on known-answer edge cases + 120 random scenes + dispatch counters. */
static int verify_parity(void) {
    im_draw_set_stats_enabled(true);
    im_palette pal = { .theme = IM_DARK };
    im_accent_fill_palette(&pal, 0xFF0078D7u);

    /* 1. Known-answer cases: (src=1, dst=128, alpha=1) -> 127 AND opaque fill clears high byte! */
    static uint32_t ka_plain[32], ka_scalar[32], ka_simd[32];
    for (int i = 0; i < 32; i++) {
        ka_plain[i] = ka_scalar[i] = ka_simd[i] = 0xFF808080u;
    }
    im_rect full_r = { FX(0), FX(0), FX(32), FX(1) };
    im_radii zr = {0, 0, 0, 0};
    im_surface sp = { ka_plain, 32, 1, 32, pal, IM_ONE, NULL, NULL, NULL, false };
    im_surface ss = { ka_scalar, 32, 1, 32, pal, IM_ONE, NULL, NULL, NULL, false };
    im_surface sv = { ka_simd, 32, 1, 32, pal, IM_ONE, NULL, NULL, NULL, false };

    im_draw_set_simd_ops(NULL);
    im_draw_set_force_plain(true);
    im_fill_argb(&sp, full_r, zr, 0x01010101u);

    im_draw_set_force_plain(false);
    im_draw_reset_stats();
    im_fill_argb(&ss, full_r, zr, 0x01010101u);
    im_draw_stats st_s;
    im_draw_get_stats(&st_s);

    im_draw_set_simd_ops(im_simd_sse2_ops());
    im_draw_reset_stats();
    im_fill_argb(&sv, full_r, zr, 0x01010101u);
    im_draw_stats st_v;
    im_draw_get_stats(&st_v);

    for (int i = 0; i < 32; i++) {
        if (ka_plain[i] != 0x007F7F7Fu || ka_scalar[i] != ka_plain[i] || ka_simd[i] != ka_plain[i]) {
            write_str(STD_ERROR_HANDLE, "FAIL: known-answer (src=1, dst=128, a=1) != 0x007F7F7F\n");
            return 1;
        }
    }
    if (st_s.const_spans == 0 || st_s.simd_spans != 0 || st_v.const_spans == 0 || st_v.simd_spans == 0) {
        write_str(STD_ERROR_HANDLE, "FAIL: dispatch counters did not observe scalar/SIMD const_spans\n");
        return 1;
    }

    /* Known-answer opaque fill clears high byte across plain, scalar, and SIMD (including tail width 19)
       with separate opaque dispatch verification. */
    for (int i = 0; i < 32; i++) ka_plain[i] = ka_scalar[i] = ka_simd[i] = 0xDEADBEEFu;
    im_rect tail_r = { FX(0), FX(0), FX(19), FX(1) };
    im_draw_set_simd_ops(NULL);
    im_draw_set_force_plain(true);
    im_fill_argb(&sp, tail_r, zr, 0xFF123456u);
    im_draw_set_force_plain(false);
    im_draw_reset_stats();
    im_fill_argb(&ss, tail_r, zr, 0xFF123456u);
    im_draw_stats st_os;
    im_draw_get_stats(&st_os);
    im_draw_set_simd_ops(im_simd_sse2_ops());
    im_draw_reset_stats();
    im_fill_argb(&sv, tail_r, zr, 0xFF123456u);
    im_draw_stats st_ov;
    im_draw_get_stats(&st_ov);
    for (int i = 0; i < 32; i++) {
        uint32_t want = (i < 19) ? 0x00123456u : 0xDEADBEEFu;
        if (ka_plain[i] != want || ka_scalar[i] != want || ka_simd[i] != want) {
            write_str(STD_ERROR_HANDLE, "FAIL: opaque fill high-byte/tail mismatch\n");
            return 1;
        }
    }
    if (st_os.opaque_spans == 0 || st_os.simd_spans != 0 || st_ov.opaque_spans == 0 || st_ov.simd_spans == 0) {
        write_str(STD_ERROR_HANDLE, "FAIL: opaque span dispatch counter did not fire for scalar/SIMD\n");
        return 1;
    }

    /* Host callback storing rgb24 verbatim (without masking) must receive 0x00123456 for 0xFF123456 fill. */
    {
        static uint32_t verbatim_buf[32];
        for (int i = 0; i < 32; i++) verbatim_buf[i] = 0xDEADBEEFu;
        im_surface svb = { verbatim_buf, 32, 1, 32, pal, IM_ONE, NULL, NULL, NULL, false };
        im_draw_simd_ops verbatim_ops = { verbatim_fill_span_opaque, NULL };
        im_draw_set_simd_ops(&verbatim_ops);
        im_fill_argb(&svb, tail_r, zr, 0xFF123456u);
        im_draw_set_simd_ops(NULL);
        for (int i = 0; i < 32; i++) {
            uint32_t want = (i < 19) ? 0x00123456u : 0xDEADBEEFu;
            if (verbatim_buf[i] != want) {
                write_str(STD_ERROR_HANDLE, "FAIL: opaque SIMD callback received unmasked alpha in rgb24\n");
                return 1;
            }
        }
    }

    /* Constant-partial fractional top-edge row dispatch verification (y = 0.25 -> 12/16 active subscanlines). */
    for (int i = 0; i < 32; i++) ka_plain[i] = ka_scalar[i] = ka_simd[i] = 0xFF405060u;
    im_rect frac_r = { FX(2), FX(0) + (IM_ONE / 4), FX(27), FX(1) };
    im_draw_set_simd_ops(NULL);
    im_draw_set_force_plain(true);
    im_fill_argb(&sp, frac_r, zr, 0xFFCC8844u);
    im_draw_set_force_plain(false);
    im_draw_reset_stats();
    im_fill_argb(&ss, frac_r, zr, 0xFFCC8844u);
    im_draw_stats st_ps;
    im_draw_get_stats(&st_ps);
    im_draw_set_simd_ops(im_simd_sse2_ops());
    im_draw_reset_stats();
    im_fill_argb(&sv, frac_r, zr, 0xFFCC8844u);
    im_draw_stats st_pv;
    im_draw_get_stats(&st_pv);
    for (int i = 0; i < 32; i++) {
        if (ka_scalar[i] != ka_plain[i] || ka_simd[i] != ka_plain[i]) {
            write_str(STD_ERROR_HANDLE, "FAIL: constant-partial fractional edge mismatch\n");
            return 1;
        }
    }
    if (st_ps.const_spans == 0 || st_pv.const_spans == 0 || st_pv.simd_spans == 0) {
        write_str(STD_ERROR_HANDLE, "FAIL: constant-partial fractional row did not hit fast/SIMD path\n");
        return 1;
    }

    /* Partially visible stroked controls crossing left and right surface edges with buffer guard sentinels! */
    {
        const uint32_t GUARD = 0x5A5A5A5Au;
        static uint32_t gp[2 + 32 * 16 + 2], gs[2 + 32 * 16 + 2], gv[2 + 32 * 16 + 2];
        for (int side = 0; side < 2; side++) {
            for (int i = 0; i < 2 + 32 * 16 + 2; i++) gp[i] = gs[i] = gv[i] = GUARD;
            for (int i = 0; i < 32 * 16; i++) gp[2 + i] = gs[2 + i] = gv[2 + i] = 0x00112233u;
            im_surface sgp = { gp + 2, 32, 16, 32, pal, IM_ONE, NULL, NULL, NULL, false };
            im_surface sgs = { gs + 2, 32, 16, 32, pal, IM_ONE, NULL, NULL, NULL, false };
            im_surface sgv = { gv + 2, 32, 16, 32, pal, IM_ONE, NULL, NULL, NULL, false };
            /* side 0: stroke crosses right edge with real vertical hole [5,11) wholly right of surface (x in [33,57));
               side 1: stroke crosses left edge with real vertical hole [5,11) wholly left of surface (x in [-25,-1)). */
            im_rect sr = (side == 0)
                ? (im_rect){ FX(30), FX(2), FX(60), FX(14) }
                : (im_rect){ FX(-28), FX(2), FX(2), FX(14) };
            im_radii srr = { FX(1), FX(1), FX(1), FX(1) };
            im_draw_set_simd_ops(NULL);
            im_draw_set_force_plain(true);
            im_stroke_argb(&sgp, sr, srr, FX(3), 0xFFE04060u);
            im_draw_set_force_plain(false);
            im_stroke_argb(&sgs, sr, srr, FX(3), 0xFFE04060u);
            im_draw_set_simd_ops(im_simd_sse2_ops());
            im_stroke_argb(&sgv, sr, srr, FX(3), 0xFFE04060u);
            im_draw_set_simd_ops(NULL);
            if (gp[0] != GUARD || gp[1] != GUARD || gp[2 + 32 * 16] != GUARD || gp[2 + 32 * 16 + 1] != GUARD ||
                gs[0] != GUARD || gs[1] != GUARD || gs[2 + 32 * 16] != GUARD || gs[2 + 32 * 16 + 1] != GUARD ||
                gv[0] != GUARD || gv[1] != GUARD || gv[2 + 32 * 16] != GUARD || gv[2 + 32 * 16 + 1] != GUARD) {
                write_str(STD_ERROR_HANDLE, "FAIL: clipped stroke overwrote buffer guard sentinel\n");
                return 1;
            }
            for (int i = 0; i < 32 * 16; i++) {
                if (gs[2 + i] != gp[2 + i] || gv[2 + i] != gp[2 + i]) {
                    write_str(STD_ERROR_HANDLE, "FAIL: clipped stroke parity mismatch across surface edge\n");
                    return 1;
                }
            }
        }
    }

    /* 2. 120 random scenes: fractional edges (constant partial coverage), opaque, translucent, stroked holes, SIMD tails. */
    const int W = 96, H = 64;
    fill_pattern(g_ref, W * H);
    fill_pattern(g_pix, W * H);
    fill_pattern(g_alt, W * H);

    im_surface s_plain = { g_ref, W, H, W, pal, IM_ONE, NULL, NULL, NULL, false };
    im_surface s_fast  = { g_pix, W, H, W, pal, IM_ONE, NULL, NULL, NULL, false };
    im_surface s_simd  = { g_alt, W, H, W, pal, IM_ONE, NULL, NULL, NULL, false };

    uint64_t total_opaque = 0, total_const = 0, total_simd = 0;
    for (int iter = 0; iter < 120; iter++) {
        int x0 = (int)(next_rng() % 30u);
        int y0 = (int)(next_rng() % 20u);
        int w  = 5 + (int)(next_rng() % 61u);
        int h  = 4 + (int)(next_rng() % 41u);
        /* Include subpixel fractional edges on half the cases to exercise constant partial-coverage rows! */
        im_fixed fx0 = FX(x0) + ((iter & 1) ? (int32_t)(next_rng() & 0xFFFFu) : 0);
        im_fixed fy0 = FX(y0) + ((iter & 1) ? (int32_t)(next_rng() & 0xFFFFu) : 0);
        im_rect r = { fx0, fy0, fx0 + FX(w), fy0 + FX(h) };
        im_fixed rad = FX((int)(next_rng() % 12u));
        im_radii rr = { rad, rad, rad, rad };
        uint32_t alpha = (iter % 3 == 0) ? 0xFFu : (1u + (next_rng() % 254u));
        uint32_t col = (alpha << 24) | (next_rng() & 0x00FFFFFFu);
        bool do_stroke = (iter % 4 == 0);
        im_fixed thick = FX(1 + (int)(next_rng() % 5u));

        im_draw_set_simd_ops(NULL);
        im_draw_set_force_plain(true);
        if (do_stroke) im_stroke_argb(&s_plain, r, rr, thick, col);
        else im_fill_argb(&s_plain, r, rr, col);

        im_draw_set_force_plain(false);
        im_draw_reset_stats();
        if (do_stroke) im_stroke_argb(&s_fast, r, rr, thick, col);
        else im_fill_argb(&s_fast, r, rr, col);
        im_draw_stats sf;
        im_draw_get_stats(&sf);
        total_opaque += sf.opaque_spans;
        total_const += sf.const_spans;
        if (sf.simd_spans != 0) {
            write_str(STD_ERROR_HANDLE, "FAIL: scalar mode incremented simd_spans\n");
            return 1;
        }

        im_draw_set_simd_ops(im_simd_sse2_ops());
        im_draw_reset_stats();
        if (do_stroke) im_stroke_argb(&s_simd, r, rr, thick, col);
        else im_fill_argb(&s_simd, r, rr, col);
        im_draw_stats sv;
        im_draw_get_stats(&sv);
        total_simd += sv.simd_spans;

        /* Compare all 4 bytes immediately after EACH draw so later draws can never mask a mismatch! */
        for (int pi = 0; pi < W * H; pi++) {
            if (g_pix[pi] != g_ref[pi] || g_alt[pi] != g_ref[pi]) {
                write_str(STD_ERROR_HANDLE, "FAIL: per-draw byte mismatch between plain/scalar/SIMD\n");
                return 1;
            }
        }
    }

    /* Verify reverting SIMD to NULL restores scalar dispatch! */
    im_draw_set_simd_ops(NULL);
    im_draw_reset_stats();
    im_fill_argb(&s_fast, (im_rect){FX(4), FX(4), FX(40), FX(12)}, zr, 0xFF112233u);
    im_draw_stats srev;
    im_draw_get_stats(&srev);
    if (srev.simd_spans != 0 || srev.opaque_spans == 0) {
        write_str(STD_ERROR_HANDLE, "FAIL: reverting SIMD via NULL did not restore scalar dispatch\n");
        return 1;
    }
    /* Apply same final fill to s_plain and s_simd so buffers stay aligned. */
    im_draw_set_force_plain(true);
    im_fill_argb(&s_plain, (im_rect){FX(4), FX(4), FX(40), FX(12)}, zr, 0xFF112233u);
    im_draw_set_force_plain(false);
    im_draw_set_simd_ops(im_simd_sse2_ops());
    im_fill_argb(&s_simd, (im_rect){FX(4), FX(4), FX(40), FX(12)}, zr, 0xFF112233u);
    im_draw_set_simd_ops(NULL);

    for (int i = 0; i < W * H; i++) {
        if (g_pix[i] != g_ref[i] || g_alt[i] != g_ref[i]) {
            write_str(STD_ERROR_HANDLE, "FAIL: random scene byte mismatch between plain/scalar/SIMD\n");
            return 1;
        }
    }
    if (total_opaque == 0 || total_const == 0 || total_simd == 0) {
        write_str(STD_ERROR_HANDLE, "FAIL: fast/SIMD span counters stayed zero on random scenes\n");
        return 1;
    }
    im_draw_set_stats_enabled(false);
    write_str(STD_OUTPUT_HANDLE, "PARITY: OK\n");
    return 0;
}

static void render_scroll_scene(uint32_t *pix, int w, int h, int stride, im_irect clip, int scroll_x, int scroll_y, im_layer_ctx *layers) {
    im_palette pal = { .theme = IM_DARK };
    im_surface s = { .pixels = pix, .width = w, .height = h, .stride = stride, .palette = pal, .scale = IM_ONE, .layers = layers, .transform = NULL };
    im_radii zr = {0, 0, 0, 0};
    im_fill_argb(&s, (im_rect){ FX(clip.left), FX(clip.top), FX(clip.right), FX(clip.bottom) }, zr, 0xFF181A1Cu);
    for (int row = 0; row < 20; row++) {
        int ry = clip.top + row * 16 + scroll_y;
        int rx = clip.left + 8 + scroll_x;
        uint32_t col = 0xFF000000u | (uint32_t)(((row * 37 + 40) & 255) << 16) |
                       (uint32_t)(((row * 71 + 80) & 255) << 8) | (uint32_t)((row * 19 + 120) & 255);
        im_fill_argb(&s, (im_rect){ FX(rx), FX(ry), FX(rx + 90), FX(ry + 12) }, (im_radii){FX(3), FX(3), FX(3), FX(3)}, col);
    }
}

static void render_scroll_clipped(uint32_t *pix, int w, int h, int stride, im_irect area, im_irect clip, int scroll_x, int scroll_y, im_allocator alloc) {
    im_palette pal = { .theme = IM_DARK };
    im_surface s = { .pixels = pix, .width = w, .height = h, .stride = stride, .palette = pal, .scale = IM_ONE, .layers = NULL, .transform = NULL };
    im_layer_ctx lctx;
    im_layer_init(&lctx, &s, alloc, 0u);
    im_dirty_push_clip(&lctx, clip);
    render_scroll_scene(pix, w, h, stride, area, scroll_x, scroll_y, &lctx);
    im_layer_pop(&lctx);
    im_layer_destroy(&lctx);
}

static int verify_scroll(im_allocator alloc) {
    const int W = 160, H = 120, STRIDE = 177; /* padded stride! */
    static uint32_t buf_scroll[177 * 120];
    static uint32_t buf_presented[177 * 120];
    static uint32_t buf_full[177 * 120];
    im_irect area = { 16, 12, 144, 108 };

    static const int moves[5][2] = { {0, -14}, {0, 14}, {-12, 0}, {12, 0}, {-9, -11} };
    for (int mi = 0; mi < 5; mi++) {
        int dx = moves[mi][0], dy = moves[mi][1];
        for (int i = 0; i < STRIDE * H; i++) buf_scroll[i] = buf_presented[i] = buf_full[i] = 0x00050505u;
        render_scroll_clipped(buf_scroll, W, H, STRIDE, area, area, 0, 0, alloc);
        for (int i = 0; i < STRIDE * H; i++) buf_presented[i] = buf_scroll[i];

        im_dirty_list dl;
        im_dirty_init(&dl, W, H);
        im_irect present = {0, 0, 0, 0};
        if (!im_dirty_scroll_pixels(buf_scroll, W, H, STRIDE, area, dx, dy, &dl, &present)) {
            write_str(STD_ERROR_HANDLE, "FAIL: clean scroll fell back unexpectedly\n");
            return 1;
        }
        if (present.left != area.left || present.top != area.top ||
            present.right != area.right || present.bottom != area.bottom) {
            write_str(STD_ERROR_HANDLE, "FAIL: scroll present_rect != clipped scroll area\n");
            return 1;
        }
        /* Dirty list must cover EXACTLY the newly exposed pixel set (every exposed pixel covered,
           every shifted interior pixel excluded)! */
        for (int32_t y = area.top; y < area.bottom; y++) {
            for (int32_t x = area.left; x < area.right; x++) {
                bool exp_y = (dy > 0 && y < area.top + dy) || (dy < 0 && y >= area.bottom + dy);
                bool exp_x = (dx > 0 && x < area.left + dx) || (dx < 0 && x >= area.right + dx);
                bool want_exp = exp_y || exp_x;
                bool got_exp = im_dirty_covers(&dl, (im_irect){ x, y, x + 1, y + 1 });
                if (got_exp != want_exp) {
                    write_str(STD_ERROR_HANDLE, "FAIL: scroll dirty pixel membership != exact exposed set\n");
                    return 1;
                }
            }
        }

        /* Repaint ONLY inside the emitted dirty strip(s) via im_dirty_push_clip, then present out_present_rect! */
        for (uint32_t di = 0; di < dl.count; di++) {
            render_scroll_clipped(buf_scroll, W, H, STRIDE, area, dl.rects[di], dx, dy, alloc);
        }
        for (int y = present.top; y < present.bottom; y++) {
            for (int x = present.left; x < present.right; x++) {
                buf_presented[y * STRIDE + x] = buf_scroll[y * STRIDE + x];
            }
        }

        render_scroll_clipped(buf_full, W, H, STRIDE, area, area, dx, dy, alloc);
        for (int y = 0; y < H; y++) {
            for (int x = 0; x < W; x++) {
                if (buf_scroll[y * STRIDE + x] != buf_full[y * STRIDE + x] ||
                    buf_presented[y * STRIDE + x] != buf_full[y * STRIDE + x]) {
                    write_str(STD_ERROR_HANDLE, "FAIL: scroll presented/backing buffer != full render\n");
                    return 1;
                }
            }
        }
    }

    /* Full-page scroll fallback (no overlap): dy = -(area.bottom - area.top) must return false,
       emit damage covering the entire clipped scroll area, and produce a repainted frame == full render. */
    {
        int page_dy = -(area.bottom - area.top);
        for (int i = 0; i < STRIDE * H; i++) buf_scroll[i] = buf_full[i] = 0x00050505u;
        render_scroll_clipped(buf_scroll, W, H, STRIDE, area, area, 0, 0, alloc);
        im_dirty_list dl;
        im_dirty_init(&dl, W, H);
        im_irect present = {0, 0, 0, 0};
        if (im_dirty_scroll_pixels(buf_scroll, W, H, STRIDE, area, 0, page_dy, &dl, &present)) {
            write_str(STD_ERROR_HANDLE, "FAIL: full-page scroll did not fall back\n");
            return 1;
        }
        if (!im_dirty_covers(&dl, area) ||
            present.left != area.left || present.top != area.top ||
            present.right != area.right || present.bottom != area.bottom) {
            write_str(STD_ERROR_HANDLE, "FAIL: full-page scroll fallback missed clipped area damage/present\n");
            return 1;
        }
        for (uint32_t di = 0; di < dl.count; di++) {
            render_scroll_clipped(buf_scroll, W, H, STRIDE, area, dl.rects[di], 0, page_dy, alloc);
        }
        render_scroll_clipped(buf_full, W, H, STRIDE, area, area, 0, page_dy, alloc);
        for (int y = 0; y < H; y++) {
            for (int x = 0; x < W; x++) {
                if (buf_scroll[y * STRIDE + x] != buf_full[y * STRIDE + x]) {
                    write_str(STD_ERROR_HANDLE, "FAIL: full-page scroll repainted frame != full render\n");
                    return 1;
                }
            }
        }
    }

    /* Zero-distance scroll (0, 0) must return true with an empty out_present_rect and zero dirty rects. */
    {
        im_dirty_list dl;
        im_dirty_init(&dl, W, H);
        im_irect present = { 1, 2, 3, 4 };
        if (!im_dirty_scroll_pixels(buf_scroll, W, H, STRIDE, area, 0, 0, &dl, &present) ||
            dl.count != 0u || present.left != 0 || present.top != 0 || present.right != 0 || present.bottom != 0) {
            write_str(STD_ERROR_HANDLE, "FAIL: zero-distance scroll did not leave out_present_rect empty\n");
            return 1;
        }
    }

    /* Double scroll before paint: pending strip intersects second scroll's copy source -> fallback to area
       while preserving unrelated damage outside area, and repainted fallback equals full render! */
    for (int i = 0; i < STRIDE * H; i++) buf_scroll[i] = buf_full[i] = 0x00050505u;
    render_scroll_clipped(buf_scroll, W, H, STRIDE, area, area, 0, 0, alloc);
    im_dirty_list dl;
    im_dirty_init(&dl, W, H);
    im_irect unrelated = { 0, 0, 10, 10 };
    im_dirty_add(&dl, unrelated);
    im_irect p1, p2;
    if (!im_dirty_scroll_pixels(buf_scroll, W, H, STRIDE, area, 0, -10, &dl, &p1)) {
        write_str(STD_ERROR_HANDLE, "FAIL: first scroll before paint failed\n");
        return 1;
    }
    if (im_dirty_scroll_pixels(buf_scroll, W, H, STRIDE, area, 0, -10, &dl, &p2)) {
        write_str(STD_ERROR_HANDLE, "FAIL: second scroll overlapping pending strip did not fall back\n");
        return 1;
    }
    if (!im_dirty_covers(&dl, area) || !im_dirty_covers(&dl, unrelated)) {
        write_str(STD_ERROR_HANDLE, "FAIL: fallback did not cover scroll area and preserve unrelated damage\n");
        return 1;
    }
    for (uint32_t di = 0; di < dl.count; di++) {
        render_scroll_clipped(buf_scroll, W, H, STRIDE, area, dl.rects[di], 0, -20, alloc);
    }
    render_scroll_clipped(buf_full, W, H, STRIDE, area, area, 0, -20, alloc);
    for (int y = area.top; y < area.bottom; y++) {
        for (int x = area.left; x < area.right; x++) {
            if (buf_scroll[y * STRIDE + x] != buf_full[y * STRIDE + x]) {
                write_str(STD_ERROR_HANDLE, "FAIL: double-scroll fallback repaint != full render\n");
                return 1;
            }
        }
    }

    write_str(STD_OUTPUT_HANDLE, "SCROLL: OK\n");
    return 0;
}

static void run_scene(const char *name, im_allocator alloc, bool plant_slow) {
    im_palette pal = { .theme = IM_DARK };
    im_accent_fill_palette(&pal, 0xFF0078D7u);
    im_surface s = { g_pix, BENCH_W, BENCH_H, BENCH_W, pal, IM_ONE, NULL, NULL, NULL, false };
    im_radii zr = {0, 0, 0, 0};
    im_radii r12 = { FX(12), FX(12), FX(12), FX(12) };
    int extra = plant_slow ? 32 : 1;

    uint64_t pixels = 0;
    if (str_eq(name, "fill")) {
        pixels = (uint64_t)BENCH_W * (uint64_t)BENCH_H * 64u;
    } else if (str_eq(name, "rounded")) {
        pixels = 240u * 160u * 48u;
    } else if (str_eq(name, "shadow")) {
        pixels = (uint64_t)BENCH_W * (uint64_t)BENCH_H * 3u;
    } else if (str_eq(name, "layers")) {
        pixels = 200u * 140u * 2u;
    } else if (str_eq(name, "buttons_100")) {
        pixels = 100u * 28u * 20u * 1u; /* exact 28 x 20 button bounds */
    }

    /* 5 warm-up passes (stabilize turbo clock & caches) + 21 sub-quantum measured trials. */
    for (int trial = -5; trial < 21; trial++) {
        uint64_t t0 = 0, t1 = 0;
        if (!read_cycles(&t0)) {
            write_str(STD_ERROR_HANDLE, "FAIL: cycle counter failed at trial start\n");
            ExitProcess(1);
        }
        for (int ex = 0; ex < extra; ex++) {
            if (str_eq(name, "fill")) {
                for (int i = 0; i < 64; i++) {
                    uint32_t c = (i & 1) ? 0xFF203040u : 0x80305070u;
                    im_fill_argb(&s, (im_rect){0, 0, FX(BENCH_W), FX(BENCH_H)}, zr, c);
                }
            } else if (str_eq(name, "rounded")) {
                for (int i = 0; i < 48; i++) {
                    im_fill_argb(&s, (im_rect){FX(40), FX(40), FX(280), FX(200)}, r12, (i & 1) ? 0xFF2B4C7Eu : 0xB0406080u);
                }
            } else if (str_eq(name, "shadow")) {
                im_shadow_cache sc;
                im_shadow_cache_init(&sc, alloc, 4u * 1024u * 1024u);
                for (int i = 0; i < 3; i++) {
                    if (!im_shadow_draw(&s, &sc, (im_rect){FX(96), FX(72), FX(224), FX(168)}, r12, FX(16))) {
                        write_str(STD_ERROR_HANDLE, "FAIL: shadow bench im_shadow_draw failed\n");
                        ExitProcess(1);
                    }
                }
                im_shadow_cache_destroy(&sc);
            } else if (str_eq(name, "layers")) {
                im_layer_ctx lctx;
                im_layer_init(&lctx, &s, alloc, 4u * 1024u * 1024u);
                s.layers = &lctx;
                for (int i = 0; i < 2; i++) {
                    if (im_layer_push(&lctx, (im_rect){FX(60), FX(50), FX(260), FX(190)}, 153u, true, r12) != IM_LAYER_OK) {
                        write_str(STD_ERROR_HANDLE, "FAIL: layers bench im_layer_push failed\n");
                        ExitProcess(1);
                    }
                    im_fill_argb(&s, (im_rect){FX(60), FX(50), FX(260), FX(190)}, r12, 0xFF336699u);
                    im_layer_pop(&lctx);
                }
                s.layers = NULL;
                im_layer_destroy(&lctx);
            } else if (str_eq(name, "buttons_100")) {
                for (int row = 0; row < 10; row++) {
                    for (int col = 0; col < 10; col++) {
                        im_rect b = { FX(10 + col * 30), FX(10 + row * 22), FX(38 + col * 30), FX(30 + row * 22) };
                        im_draw_button(&s, b, (im_button_style)((row + col) % 3), (im_button_state)(col % 4));
                    }
                }
            }
        }
        if (!read_cycles(&t1) || t1 < t0) {
            write_str(STD_ERROR_HANDLE, "FAIL: cycle counter failed at trial end\n");
            ExitProcess(1);
        }
        uint64_t dt = t1 - t0;
        if (trial >= 0) {
            uint64_t cpp_x1000 = pixels ? ((dt * 1000u) / pixels) : 0u;
            write_str(STD_OUTPUT_HANDLE, "SCENE ");
            write_str(STD_OUTPUT_HANDLE, name);
            write_str(STD_OUTPUT_HANDLE, " ");
            write_u64(STD_OUTPUT_HANDLE, (uint64_t)trial);
            write_str(STD_OUTPUT_HANDLE, " ");
            write_u64(STD_OUTPUT_HANDLE, dt);
            write_str(STD_OUTPUT_HANDLE, " ");
            write_u64(STD_OUTPUT_HANDLE, pixels);
            write_str(STD_OUTPUT_HANDLE, " ");
            write_u64(STD_OUTPUT_HANDLE, cpp_x1000);
            write_str(STD_OUTPUT_HANDLE, "\n");
        }
    }
}

static bool wtoken_eq(const wchar_t *start, const wchar_t *end, const char *ascii) {
    while (start < end && *ascii) {
        if ((uint32_t)*start != (uint32_t)(unsigned char)*ascii) return false;
        start++; ascii++;
    }
    return start == end && *ascii == 0;
}

int im_main(void) {
    heap_ctx hctx = { GetProcessHeap(), 0u };
    im_allocator alloc = { h_alloc, h_realloc, h_free, &hctx };

    bool do_parity = false, do_scroll = false, no_simd = false, force_plain = false;
    const char *plant_slow_scene = NULL;
    const char *only_scene = NULL;

    /* Parse GetCommandLineW() without shell32.dll so bench stays pure Tier 0. */
    const wchar_t *cmd = GetCommandLineW();
    bool expect_slow_name = false;
    bool expect_scene_name = false;
    int tok_idx = 0;
    while (cmd && *cmd) {
        while (*cmd == L' ' || *cmd == L'\t') cmd++;
        if (!*cmd) break;
        const wchar_t *start = cmd;
        const wchar_t *end = cmd;
        if (*cmd == L'"') {
            cmd++;
            start = cmd;
            while (*cmd && *cmd != L'"') cmd++;
            end = cmd;
            if (*cmd == L'"') cmd++;
        } else {
            while (*cmd && *cmd != L' ' && *cmd != L'\t') cmd++;
            end = cmd;
        }
        if (tok_idx > 0) {
            if (expect_slow_name) {
                if (wtoken_eq(start, end, "fill")) plant_slow_scene = "fill";
                else if (wtoken_eq(start, end, "rounded")) plant_slow_scene = "rounded";
                else if (wtoken_eq(start, end, "shadow")) plant_slow_scene = "shadow";
                else if (wtoken_eq(start, end, "layers")) plant_slow_scene = "layers";
                else if (wtoken_eq(start, end, "buttons_100")) plant_slow_scene = "buttons_100";
                expect_slow_name = false;
            } else if (expect_scene_name) {
                if (wtoken_eq(start, end, "fill")) only_scene = "fill";
                else if (wtoken_eq(start, end, "rounded")) only_scene = "rounded";
                else if (wtoken_eq(start, end, "shadow")) only_scene = "shadow";
                else if (wtoken_eq(start, end, "layers")) only_scene = "layers";
                else if (wtoken_eq(start, end, "buttons_100")) only_scene = "buttons_100";
                expect_scene_name = false;
            } else if (wtoken_eq(start, end, "--verify-parity")) {
                do_parity = true;
            } else if (wtoken_eq(start, end, "--verify-scroll")) {
                do_scroll = true;
            } else if (wtoken_eq(start, end, "--no-simd")) {
                no_simd = true;
            } else if (wtoken_eq(start, end, "--plain")) {
                force_plain = true;
            } else if (wtoken_eq(start, end, "--plant-slow")) {
                expect_slow_name = true;
            } else if (wtoken_eq(start, end, "--scene")) {
                expect_scene_name = true;
            }
        }
        tok_idx++;
    }

    if (do_parity) {
        int rc = verify_parity();
        if (rc != 0 || hctx.used != 0u) return 1;
        return 0;
    }
    if (do_scroll) {
        int rc = verify_scroll(alloc);
        if (rc != 0 || hctx.used != 0u) return 1;
        return 0;
    }

    if (force_plain) {
        im_draw_set_simd_ops(NULL);
        im_draw_set_force_plain(true);
    } else if (no_simd) {
        im_draw_set_simd_ops(NULL);
        im_draw_set_force_plain(false);
    } else {
        im_draw_set_simd_ops(im_simd_sse2_ops());
        im_draw_set_force_plain(false);
    }

    /* Pin to one non-CPU0 core FIRST, then warm up that exact core's turbo clock and caches
       before measuring the first scene so trial 0..4 never migrates or ramps mid-measurement. */
    select_cycle_counter();
    {
        im_palette wp = { .theme = IM_DARK };
        im_surface ws = { g_pix, BENCH_W, BENCH_H, BENCH_W, wp, IM_ONE, NULL, NULL, NULL, false };
        im_radii zr = {0, 0, 0, 0};
        uint64_t warm_t0 = 0, warm_now = 0;
        if (!read_cycles(&warm_t0)) return 1;
        for (int wi = 0; wi < 4000; wi++) {
            im_fill_argb(&ws, (im_rect){0, 0, FX(BENCH_W), FX(BENCH_H)}, zr, (wi & 1) ? 0xFF102030u : 0x80203040u);
            if (wi >= 600 && read_cycles(&warm_now) && (warm_now - warm_t0) >= 600000000ULL) break;
        }
    }

    static const char *k_scenes[5] = { "fill", "rounded", "shadow", "layers", "buttons_100" };
    for (int i = 0; i < 5; i++) {
        if (only_scene && !str_eq(only_scene, k_scenes[i])) continue;
        run_scene(k_scenes[i], alloc, plant_slow_scene && str_eq(plant_slow_scene, k_scenes[i]));
    }
    im_draw_set_simd_ops(NULL);
    if (hctx.used != 0u) {
        write_str(STD_ERROR_HANDLE, "FAIL: bench leaked memory\n");
        return 1;
    }
    return 0;
}
