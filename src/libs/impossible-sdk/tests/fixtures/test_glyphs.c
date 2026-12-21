/* Impossible UI: glyph cache verification fixture (D01 T02 s2).
   Tier 0 freestanding Win32 console executable; no CRT. */
#include <impossible/base.h>
#include <windows.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "font.h"
#include "glyphs.h"
#include "layer.h"
#include "path.h"
#include "text.h"
#include "transform.h"

/* ---- Tier 0 I/O helpers ---- */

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
    if (u == 0u) buf[n++] = '0';
    else while (u > 0u) { buf[n++] = (char)('0' + (u % 10u)); u /= 10u; }
    for (int i = 0; i < n; ++i) out[i] = buf[n - 1 - i];
    out[n] = 0;
    write_str(hid, out);
}

static int g_failures = 0;

static void check(bool cond, const char *msg) {
    if (!cond) {
        g_failures++;
        write_str(STD_ERROR_HANDLE, "FAIL: ");
        write_str(STD_ERROR_HANDLE, msg);
        write_str(STD_ERROR_HANDLE, "\n");
    }
}

/* ---- Tracked allocator with peak bytes, alloc count, and fault injection ---- */

typedef struct tracked_alloc {
    size_t live;
    size_t peak;
    uint64_t alloc_calls;
    size_t max_req_bytes;
    int fail_next; /* > 0: fail next N allocations */
    size_t fail_above_bytes; /* > 0: fail any single allocation > this many bytes */
    int size_mismatches;
} tracked_alloc;

static void *t_alloc(IM_CONTEXT void *ctx, size_t n) {
    tracked_alloc *a = (tracked_alloc *)ctx;
    a->alloc_calls++;
    if (n > a->max_req_bytes) a->max_req_bytes = n;
    if (a->fail_above_bytes > 0u && n > a->fail_above_bytes) return NULL;
    if (a->fail_next > 0) {
        a->fail_next--;
        return NULL;
    }
    void *p = im_alloc(n ? n : 1u);
    if (p) {
        a->live += n;
        if (a->live > a->peak) a->peak = a->live;
    }
    return p;
}

static void *t_realloc(IM_CONTEXT void *ctx, void *p, size_t old_n, size_t new_n) {
    tracked_alloc *a = (tracked_alloc *)ctx;
    if (!p) return t_alloc(ctx, new_n);
    a->alloc_calls++;
    if (new_n > a->max_req_bytes) a->max_req_bytes = new_n;
    if (a->fail_above_bytes > 0u && new_n > a->fail_above_bytes) return NULL;
    if (a->fail_next > 0) {
        a->fail_next--;
        return NULL;
    }
    void *q = im_alloc(new_n ? new_n : 1u);
    if (!q) return NULL;
    size_t copy = (old_n < new_n) ? old_n : new_n;
    const uint8_t *src = (const uint8_t *)p;
    uint8_t *dst = (uint8_t *)q;
    for (size_t i = 0; i < copy; ++i) dst[i] = src[i];
    im_free(p);
    if (a->live >= old_n) a->live -= old_n;
    else a->size_mismatches++;
    a->live += new_n;
    if (a->live > a->peak) a->peak = a->live;
    return q;
}

static void t_free(IM_CONTEXT void *ctx, void *p, size_t n) {
    tracked_alloc *a = (tracked_alloc *)ctx;
    if (!p) return;
    if (a->live >= n) a->live -= n;
    else a->size_mismatches++;
    im_free(p);
}

static im_allocator make_alloc(tracked_alloc *ctx) {
    im_allocator a = { t_alloc, t_realloc, t_free, ctx };
    return a;
}

/* ---- File loader ---- */

static uint8_t *read_whole_file_w(const wchar_t *path, size_t *out_size) {
    *out_size = 0u;
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return NULL;
    LARGE_INTEGER li;
    if (!GetFileSizeEx(f, &li) || li.QuadPart <= 0 || li.QuadPart > (64LL * 1024LL * 1024LL)) {
        CloseHandle(f);
        return NULL;
    }
    size_t sz = (size_t)li.QuadPart;
    uint8_t *buf = (uint8_t *)im_alloc(sz);
    if (!buf) {
        CloseHandle(f);
        return NULL;
    }
    size_t pos = 0u;
    while (pos < sz) {
        DWORD chunk = (sz - pos > 0x400000u) ? 0x400000u : (DWORD)(sz - pos);
        DWORD got = 0;
        if (!ReadFile(f, buf + pos, chunk, &got, NULL) || got == 0) {
            im_free(buf);
            CloseHandle(f);
            return NULL;
        }
        pos += (size_t)got;
    }
    CloseHandle(f);
    *out_size = sz;
    return buf;
}

/* ---- Synthetic TrueType builder (identical directory & zero checksums, configurable glyph 1 rect) ---- */

static void wr_be16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)(v & 0xFFu); }
static void wr_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu); p[3] = (uint8_t)(v & 0xFFu);
}

static size_t build_synth_ttf(uint8_t *buf, size_t cap, int16_t gx0, int16_t gx1, int16_t gy0, int16_t gy1) {
    /* Tables: cmap, glyf, head, hhea, hmtx, loca, maxp (7 tables, sorted by tag).
       2 glyphs: 0 (.notdef empty), 1 ('A' simple 4-point rectangle), 2 (' ' empty). */
    const uint32_t num_tables = 7u;
    const uint32_t dir_end = 12u + num_tables * 16u; /* 124 */
    uint32_t off = dir_end;

    /* cmap: Format 4 mapping ' ' (32)->2 and 'A' (65)->1, plus 0xFFFF sentinel (3 segments) */
    uint8_t cmap[64];
    for (size_t i = 0; i < sizeof(cmap); ++i) cmap[i] = 0u;
    wr_be16(cmap + 0, 0u);  /* version */
    wr_be16(cmap + 2, 1u);  /* numTables */
    wr_be16(cmap + 4, 3u);  /* platformID = Windows */
    wr_be16(cmap + 6, 1u);  /* encodingID = BMP */
    wr_be32(cmap + 8, 12u); /* subtable offset */
    uint8_t *s4 = cmap + 12;
    wr_be16(s4 + 0, 4u);    /* format 4 */
    wr_be16(s4 + 2, 38u);   /* length: 14 + 3*2 + 2 + 3*2 + 3*2 + 3*2 = 40 */
    wr_be16(s4 + 2, 40u);
    wr_be16(s4 + 4, 0u);    /* language */
    wr_be16(s4 + 6, 6u);    /* segCountX2 = 3*2 */
    wr_be16(s4 + 8, 4u);    /* searchRange */
    wr_be16(s4 + 10, 1u);   /* entrySelector */
    wr_be16(s4 + 12, 2u);   /* rangeShift */
    /* endCode: 32, 65, 0xFFFF */
    wr_be16(s4 + 14, 32u); wr_be16(s4 + 16, 65u); wr_be16(s4 + 18, 0xFFFFu);
    /* reservedPad */
    wr_be16(s4 + 20, 0u);
    /* startCode: 32, 65, 0xFFFF */
    wr_be16(s4 + 22, 32u); wr_be16(s4 + 24, 65u); wr_be16(s4 + 26, 0xFFFFu);
    /* idDelta: (2-32), (1-65), 1 */
    wr_be16(s4 + 28, (uint16_t)(int16_t)(2 - 32));
    wr_be16(s4 + 30, (uint16_t)(int16_t)(1 - 65));
    wr_be16(s4 + 32, 1u);
    /* idRangeOffset: 0, 0, 0 */
    wr_be16(s4 + 34, 0u); wr_be16(s4 + 36, 0u); wr_be16(s4 + 38, 0u);
    uint32_t cmap_off = off; uint32_t cmap_len = 52u; off += 52u;

    /* glyf: glyph 0 empty (0 bytes), glyph 1 simple 4-point rect (36 bytes), glyph 2 empty (0 bytes) */
    uint8_t glyf[40];
    for (size_t i = 0; i < sizeof(glyf); ++i) glyf[i] = 0u;
    wr_be16(glyf + 0, 1u); /* numberOfContours = 1 */
    wr_be16(glyf + 2, (uint16_t)gx0);
    wr_be16(glyf + 4, (uint16_t)gy0);
    wr_be16(glyf + 6, (uint16_t)gx1);
    wr_be16(glyf + 8, (uint16_t)gy1);
    wr_be16(glyf + 10, 3u); /* endPtsOfContours[0] = 3 */
    wr_be16(glyf + 12, 0u); /* instructionLength = 0 */
    /* 4 flags: on-curve (0x01) + 16-bit dx, dy (no short/same flags) */
    glyf[14] = 0x01u; glyf[15] = 0x01u; glyf[16] = 0x01u; glyf[17] = 0x01u;
    /* dx: gx0, (gx1-gx0), 0, -(gx1-gx0) */
    wr_be16(glyf + 18, (uint16_t)gx0);
    wr_be16(glyf + 20, (uint16_t)(int16_t)(gx1 - gx0));
    wr_be16(glyf + 22, 0u);
    wr_be16(glyf + 24, (uint16_t)(int16_t)(gx0 - gx1));
    /* dy: gy0, 0, (gy1-gy0), 0 */
    wr_be16(glyf + 26, (uint16_t)gy0);
    wr_be16(glyf + 28, 0u);
    wr_be16(glyf + 30, (uint16_t)(int16_t)(gy1 - gy0));
    wr_be16(glyf + 32, 0u);
    uint32_t glyf_off = off; uint32_t glyf_len = 36u; off += 36u;

    /* head (54 bytes, padded to 56) */
    uint8_t head[56];
    for (size_t i = 0; i < sizeof(head); ++i) head[i] = 0u;
    wr_be32(head + 0, 0x00010000u);
    wr_be32(head + 12, 0x5F0F3CF5u); /* magicNumber */
    wr_be16(head + 18, 1000u);       /* unitsPerEm */
    wr_be16(head + 36, 0u);
    wr_be16(head + 38, (uint16_t)(int16_t)-200);
    wr_be16(head + 40, 1000u);
    wr_be16(head + 42, 1000u);
    wr_be16(head + 50, 1u);          /* indexToLocFormat = 1 (32-bit offsets) */
    uint32_t head_off = off; uint32_t head_len = 54u; off += 56u;

    /* hhea (36 bytes) */
    uint8_t hhea[36];
    for (size_t i = 0; i < sizeof(hhea); ++i) hhea[i] = 0u;
    wr_be32(hhea + 0, 0x00010000u);
    wr_be16(hhea + 4, 800u);         /* ascent */
    wr_be16(hhea + 6, (uint16_t)(int16_t)-200); /* descent */
    wr_be16(hhea + 8, 0u);           /* lineGap */
    wr_be16(hhea + 34, 3u);          /* numberOfHMetrics = 3 */
    uint32_t hhea_off = off; uint32_t hhea_len = 36u; off += 36u;

    /* hmtx (3 * 4 = 12 bytes) */
    uint8_t hmtx[12];
    for (size_t i = 0; i < sizeof(hmtx); ++i) hmtx[i] = 0u;
    wr_be16(hmtx + 0, 500u);
    wr_be16(hmtx + 4, 600u);
    wr_be16(hmtx + 8, 300u);
    uint32_t hmtx_off = off; uint32_t hmtx_len = 12u; off += 12u;

    /* loca (4 * 4 = 16 bytes): g0=[0,0], g1=[0,36], g2=[36,36] */
    uint8_t loca[16];
    wr_be32(loca + 0, 0u);
    wr_be32(loca + 4, 0u);
    wr_be32(loca + 8, 36u);
    wr_be32(loca + 12, 36u);
    uint32_t loca_off = off; uint32_t loca_len = 16u; off += 16u;

    /* maxp (6 bytes, padded to 8) */
    uint8_t maxp[8];
    for (size_t i = 0; i < sizeof(maxp); ++i) maxp[i] = 0u;
    wr_be32(maxp + 0, 0x00005000u);
    wr_be16(maxp + 4, 3u); /* numGlyphs = 3 */
    uint32_t maxp_off = off; uint32_t maxp_len = 6u; off += 8u;

    if (off > cap) return 0u;
    for (size_t i = 0; i < off; ++i) buf[i] = 0u;

    /* Offset table */
    wr_be32(buf + 0, 0x00010000u);
    wr_be16(buf + 4, (uint16_t)num_tables);
    wr_be16(buf + 6, 64u);
    wr_be16(buf + 8, 2u);
    wr_be16(buf + 10, 48u);

    /* Table records (ALL checksums intentionally 0 to verify full-bytes face_id!) */
    struct { uint32_t tag, toff, tlen; const uint8_t *src; } recs[7] = {
        { 0x636D6170u, cmap_off, cmap_len, cmap },
        { 0x676C7966u, glyf_off, glyf_len, glyf },
        { 0x68656164u, head_off, head_len, head },
        { 0x68686561u, hhea_off, hhea_len, hhea },
        { 0x686D7478u, hmtx_off, hmtx_len, hmtx },
        { 0x6C6F6361u, loca_off, loca_len, loca },
        { 0x6D617870u, maxp_off, maxp_len, maxp },
    };
    for (uint32_t i = 0; i < num_tables; ++i) {
        uint8_t *r = buf + 12u + i * 16u;
        wr_be32(r + 0, recs[i].tag);
        wr_be32(r + 4, 0u);
        wr_be32(r + 8, recs[i].toff);
        wr_be32(r + 12, recs[i].tlen);
        for (uint32_t j = 0; j < recs[i].tlen; ++j) buf[recs[i].toff + j] = recs[i].src[j];
    }
    return off;
}

static bool buf_eq(const uint32_t *a, const uint32_t *b, size_t n) {
    for (size_t i = 0; i < n; ++i) if (a[i] != b[i]) return false;
    return true;
}

static void fill_u32(uint32_t *a, size_t n, uint32_t v) {
    for (size_t i = 0; i < n; ++i) a[i] = v;
}

static uint32_t g_rng = 0xC0FFEE11u;
static uint32_t next_rng(void) {
    uint32_t x = g_rng;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    g_rng = x;
    return x;
}

/* ---- Self-test suite ---- */

static void run_unit_tests(const im_font *real_font) {
    tracked_alloc c_ctx = { 0 };
    tracked_alloc s_ctx = { 0 };
    im_allocator c_alloc = make_alloc(&c_ctx);
    im_allocator s_alloc = make_alloc(&s_ctx);

    /* 1. Known-answer 17-bit [0, IM_ONE] coverage inspection (IM_ONE + sub-8-bit fractional value). */
    {
        im_path p;
        check(im_path_init(&p, s_alloc, IM_FILL_NON_ZERO), "path init");
        /* Rect from x=0 to x=2.002 (2 + 131/65536), y=0 to y=1:
           pixel 0 = IM_ONE (65536), pixel 1 = IM_ONE (65536), pixel 2 = 131 (between 0 and 1 in 8-bit!). */
        im_fixed x_end = 2 * IM_ONE + 131;
        im_path_move_to(&p, 0, 0);
        im_path_line_to(&p, x_end, 0);
        im_path_line_to(&p, x_end, IM_ONE);
        im_path_line_to(&p, 0, IM_ONE);
        im_path_close(&p);
        im_path_data view = im_path_view(&p);
        int l = 0, t = 0, w = 0, h = 0;
        uint32_t *cov = NULL;
        bool oversized = false;
        check(im_path_rasterize_coverage(s_alloc, &view, 4096u, &l, &t, &w, &h, &cov, &oversized),
              "rasterize_coverage known-answer");
        check(!oversized && l == 0 && t == 0 && w == 3 && h == 1 && cov != NULL, "known-answer bbox 3x1");
        if (cov && w == 3 && h == 1) {
            check(cov[0] == (uint32_t)IM_ONE && cov[1] == (uint32_t)IM_ONE, "exact 17-bit IM_ONE coverage");
            check(cov[2] == 131u, "exact sub-8-bit fractional coverage 131 preserved in uint32_t");
        }
        if (cov) s_alloc.free(s_alloc.ctx, cov, (size_t)w * (size_t)h * sizeof(uint32_t));
        im_path_destroy(&p);
    }

    /* 2. Exact Q30 snap boundary math on both sides of zero and across carry boundaries. */
    {
        int32_t cx = 0, cy = 0;
        uint8_t px = 0u;
        /* +0.125 (1/8) ties toward +inf -> phase 1 (0.25) */
        check(im_glyph_snap_device_origin(NULL, IM_ONE / 8, IM_ONE / 2, &cx, &px, &cy) &&
              cx == 0 && px == 1u && cy == 1, "snap +0.125 -> (0, p1), +0.5 -> 1");
        /* +0.875 (7/8) ties toward +inf -> carry into cell_x=1, phase 0! */
        check(im_glyph_snap_device_origin(NULL, (7 * IM_ONE) / 8, -(IM_ONE / 2), &cx, &px, &cy) &&
              cx == 1 && px == 0u && cy == 0, "snap +0.875 carries to (1, p0), -0.5 ties toward +inf -> 0");
        /* Negative coordinates: -0.25 -> (-1, p3); -0.125 ties toward +inf -> (0, p0); -0.875 -> (-1, p1) */
        check(im_glyph_snap_device_origin(NULL, -(IM_ONE / 4), -(IM_ONE / 2) - 1, &cx, &px, &cy) &&
              cx == -1 && px == 3u && cy == -1, "snap -0.25 -> (-1, p3), -0.50001 -> -1");
        check(im_glyph_snap_device_origin(NULL, -(IM_ONE / 8), 0, &cx, &px, &cy) &&
              cx == 0 && px == 0u && cy == 0, "snap -0.125 ties toward +inf -> (0, p0)");
        /* Pure translation Q30 folding: x=0.5 + tr.dx=0.375 -> 0.875 -> carry to (1, p0)! */
        im_transform tr_t = { IM_TR_ONE, 0, 0, IM_TR_ONE, (3 * IM_TR_ONE) / 8, (IM_TR_ONE / 2) };
        check(im_glyph_snap_device_origin(&tr_t, IM_ONE / 2, 0, &cx, &px, &cy) &&
              cx == 1 && px == 0u && cy == 1, "snap folds pure Q30 translation before rounding");
        /* Scale/rotate/skew returns false */
        im_transform tr_s = { IM_TR_ONE * 2, 0, 0, IM_TR_ONE * 2, 0, 0 };
        check(!im_glyph_snap_device_origin(&tr_s, 0, 0, &cx, &px, &cy), "scale transform rejects snap");
    }

    /* 3. Same-object face_id replacement with identical directory & zero checksums. */
    {
        uint8_t ttf_a[512], ttf_b[512];
        size_t sz_a = build_synth_ttf(ttf_a, sizeof(ttf_a), 100, 400, 0, 700);
        size_t sz_b = build_synth_ttf(ttf_b, sizeof(ttf_b), 100, 900, 0, 700);
        check(sz_a == sz_b && sz_a > 0u, "synthetic TTFs equal length");

        im_glyph_cache cache;
        check(im_glyph_cache_init(&cache, c_alloc, 64u * 1024u), "cache init for face_id test");

        static uint32_t fb_a[64 * 64], fb_b[64 * 64], fb_ref_b[64 * 64];
        fill_u32(fb_a, 64 * 64, 0x00101010u);
        fill_u32(fb_b, 64 * 64, 0x00101010u);
        fill_u32(fb_ref_b, 64 * 64, 0x00101010u);
        im_surface sa = { fb_a, 64, 64, 64, { .theme = IM_DARK }, IM_ONE, NULL, NULL, &cache, false };
        im_surface sb = { fb_b, 64, 64, 64, { .theme = IM_DARK }, IM_ONE, NULL, NULL, &cache, false };
        im_surface sref = { fb_ref_b, 64, 64, 64, { .theme = IM_DARK }, IM_ONE, NULL, NULL, NULL, false };

        /* Load face A, draw glyph 1, then overwrite the SAME im_font struct with face B. */
        im_font f;
        check(im_font_init(&f, ttf_a, sz_a), "init synth face A");
        uint64_t id_a = f.face_id;
        check(im_font_draw_glyph(&sa, s_alloc, &f, 1u, 8 * IM_ONE, 48 * IM_ONE, 32 * IM_ONE, 0xFFFFFFFFu), "draw A");

        check(im_font_init(&f, ttf_b, sz_b), "init synth face B into same im_font");
        uint64_t id_b = f.face_id;
        check(id_a != id_b, "identical-directory zero-checksum replacement font gets distinct face_id");
        check(im_font_draw_glyph(&sb, s_alloc, &f, 1u, 8 * IM_ONE, 48 * IM_ONE, 32 * IM_ONE, 0xFFFFFFFFu), "draw B");
        check(im_font_draw_glyph(&sref, s_alloc, &f, 1u, 8 * IM_ONE, 48 * IM_ONE, 32 * IM_ONE, 0xFFFFFFFFu), "draw B uncached");

        im_glyph_cache_stats st;
        im_glyph_cache_get_stats(&cache, &st);
        check(st.misses == 2u && st.hits == 0u, "replacement font in same im_font missed cache");
        check(buf_eq(fb_b, fb_ref_b, 64 * 64), "replacement font pixels match face B outline");
        check(!buf_eq(fb_a, fb_b, 64 * 64), "face A and face B outlines visibly differ");

        /* Test im_glyph_cache_invalidate_face (drop A, keep B) and im_glyph_cache_clear (drop both & free). */
        im_glyph_cache_invalidate_face(&cache, id_a);
        im_glyph_cache_reset_stats(&cache);
        check(im_font_draw_glyph(&sb, s_alloc, &f, 1u, 8 * IM_ONE, 48 * IM_ONE, 32 * IM_ONE, 0xFFFFFFFFu), "B hits after A invalidated");
        im_font fa;
        check(im_font_init(&fa, ttf_a, sz_a), "re-init face A");
        check(im_font_draw_glyph(&sa, s_alloc, &fa, 1u, 8 * IM_ONE, 48 * IM_ONE, 32 * IM_ONE, 0xFFFFFFFFu), "A misses after invalidation");
        im_glyph_cache_get_stats(&cache, &st);
        check(st.hits == 1u && st.misses == 1u, "invalidate_face dropped A and kept B");

        im_glyph_cache_clear(&cache);
        im_glyph_cache_get_stats(&cache, &st);
        check(st.entry_count == 0u && st.bytes_used == cache.bucket_bytes && c_ctx.live == cache.bucket_bytes,
              "clear freed all entry-owned storage back to bucket baseline");
        im_glyph_cache_reset_stats(&cache);
        check(im_font_draw_glyph(&sa, s_alloc, &fa, 1u, 8 * IM_ONE, 48 * IM_ONE, 32 * IM_ONE, 0xFFFFFFFFu), "A draws after clear");
        check(im_font_draw_glyph(&sb, s_alloc, &f, 1u, 8 * IM_ONE, 48 * IM_ONE, 32 * IM_ONE, 0xFFFFFFFFu), "B draws after clear");
        im_glyph_cache_get_stats(&cache, &st);
        check(st.misses == 2u && st.hits == 0u, "both faces miss after clear and rebuild cleanly");

        /* Empty glyph (' ', glyph 2): cold miss, warm hit, zero rasterizations on hit, pixels unchanged. */
        fill_u32(fb_a, 64 * 64, 0x00223344u);
        fill_u32(fb_ref_b, 64 * 64, 0x00223344u);
        im_glyph_cache_reset_stats(&cache);
        check(im_font_draw_glyph(&sa, s_alloc, &fa, 2u, 10 * IM_ONE, 20 * IM_ONE, 16 * IM_ONE, 0xFFFFFFFFu), "cold empty glyph");
        check(im_font_draw_glyph(&sa, s_alloc, &fa, 2u, 14 * IM_ONE, 28 * IM_ONE, 16 * IM_ONE, 0xFFFFFFFFu), "warm empty glyph");
        im_glyph_cache_get_stats(&cache, &st);
        check(st.misses == 1u && st.hits == 1u && st.rasterizations == 0u, "empty glyph: 1 miss, 1 hit, 0 rasterizations");
        check(buf_eq(fb_a, fb_ref_b, 64 * 64), "empty glyph leaves pixels unchanged");

        /* NULL framebuffer (pixels == NULL, layers == NULL): both cold miss and warm hit succeed without crash. */
        im_surface s_null = { NULL, 64, 64, 64, { .theme = IM_DARK }, IM_ONE, NULL, NULL, &cache, false };
        im_glyph_cache_clear(&cache);
        im_glyph_cache_reset_stats(&cache);
        check(im_font_draw_glyph(&s_null, s_alloc, &fa, 1u, 8 * IM_ONE, 48 * IM_ONE, 32 * IM_ONE, 0xFFFFFFFFu), "NULL pixels cold miss safe");
        check(im_font_draw_glyph(&s_null, s_alloc, &fa, 1u, 8 * IM_ONE, 48 * IM_ONE, 32 * IM_ONE, 0xFFFFFFFFu), "NULL pixels warm hit safe");
        im_glyph_cache_get_stats(&cache, &st);
        check(st.misses == 1u && st.hits == 1u, "NULL pixels recorded 1 miss + 1 hit safely");
        s_null.glyphs = NULL;

        sa.glyphs = NULL;
        sb.glyphs = NULL;
        im_glyph_cache_destroy(&cache);
    }

    /* 4. Post-clip reuse + warm-hit zero rasterizations + zero scratch allocations + clips/layers/transforms parity. */
    {
        im_glyph_cache cache;
        check(im_glyph_cache_init(&cache, c_alloc, 256u * 1024u), "cache init for parity tests");
        uint16_t g_cap_g = im_font_glyph_index(real_font, (uint32_t)'G');
        check(g_cap_g != 0u, "real font has 'G'");

        static uint32_t fb_c[96 * 96], fb_u[96 * 96];
        im_surface sc = { fb_c, 96, 96, 96, { .theme = IM_DARK }, IM_ONE, NULL, NULL, &cache, false };
        im_surface su = { fb_u, 96, 96, 96, { .theme = IM_DARK }, IM_ONE, NULL, NULL, NULL, false };

        /* Prime cache with a glyph partially clipped by a narrow clip rect. */
        im_layer_ctx lc, lu;
        check(im_layer_init(&lc, &sc, s_alloc, 1024u * 1024u), "lc init");
        check(im_layer_init(&lu, &su, s_alloc, 1024u * 1024u), "lu init");
        sc.layers = &lc;
        su.layers = &lu;
        im_radii r4 = { 4 * IM_ONE, 4 * IM_ONE, 4 * IM_ONE, 4 * IM_ONE };
        fill_u32(fb_c, 96 * 96, 0x00181820u);
        fill_u32(fb_u, 96 * 96, 0x00181820u);
        check(im_layer_push(&lc, (im_rect){ 10 * IM_ONE, 10 * IM_ONE, 22 * IM_ONE, 45 * IM_ONE }, 180u, true, r4) == IM_LAYER_OK, "push lc");
        check(im_layer_push(&lu, (im_rect){ 10 * IM_ONE, 10 * IM_ONE, 22 * IM_ONE, 45 * IM_ONE }, 180u, true, r4) == IM_LAYER_OK, "push lu");
        check(im_font_draw_glyph(&sc, s_alloc, real_font, g_cap_g, 14 * IM_ONE + (IM_ONE / 4), 40 * IM_ONE, 28 * IM_ONE, 0xFFE0A030u), "clipped cached draw");
        check(im_font_draw_glyph(&su, s_alloc, real_font, g_cap_g, 14 * IM_ONE + (IM_ONE / 4), 40 * IM_ONE, 28 * IM_ONE, 0xFFE0A030u), "clipped uncached draw");
        im_layer_pop(&lc);
        im_layer_pop(&lu);
        check(buf_eq(fb_c, fb_u, 96 * 96), "clipped + opacity layer cached == uncached byte-for-byte");

        /* Now draw the SAME glyph at a new integer origin (same X phase 1) with NO clip and a DIFFERENT tint:
           must HIT cache with 0 rasterizations, 0 scratch allocations, and match full uncached outline! */
        sc.layers = NULL;
        su.layers = NULL;
        im_layer_destroy(&lc);
        im_layer_destroy(&lu);
        fill_u32(fb_c, 96 * 96, 0x00102030u);
        fill_u32(fb_u, 96 * 96, 0x00102030u);
        im_glyph_cache_reset_stats(&cache);
        uint64_t allocs_before = s_ctx.alloc_calls;
        check(im_font_draw_glyph(&sc, s_alloc, real_font, g_cap_g, 35 * IM_ONE + (IM_ONE / 4), 62 * IM_ONE, 28 * IM_ONE, 0xC030F090u), "warm unclipped draw");
        uint64_t allocs_after = s_ctx.alloc_calls;
        check(im_font_draw_glyph(&su, s_alloc, real_font, g_cap_g, 35 * IM_ONE + (IM_ONE / 4), 62 * IM_ONE, 28 * IM_ONE, 0xC030F090u), "uncached full draw");
        im_glyph_cache_stats st;
        im_glyph_cache_get_stats(&cache, &st);
        check(st.hits == 1u && st.misses == 0u && st.rasterizations == 0u, "post-clip reuse hit with 0 rasterizations");
        check(allocs_after == allocs_before, "warm cache hit made 0 scratch allocations");
        check(buf_eq(fb_c, fb_u, 96 * 96), "post-clip reuse matches full uncached outline byte-for-byte");

        /* Pure translation, scale, rotation, and skew transforms compared against an INDEPENDENT
           im_font_glyph_outline + im_path_fill_argb reference (explicit snapped device origin for
           translation, original unsnapped fractional origin for scale/rotate/skew). */
        static uint32_t fb_indep[96 * 96];
        im_surface sindep = { fb_indep, 96, 96, 96, { .theme = IM_DARK }, IM_ONE, NULL, NULL, NULL, false };
        im_transform trs[4] = {
            { IM_TR_ONE, 0, 0, IM_TR_ONE, (5 * IM_TR_ONE) / 4, -(3 * IM_TR_ONE) / 2 }, /* pure translation (+1.25, -1.5) */
            { (3 * IM_TR_ONE) / 2, 0, 0, (3 * IM_TR_ONE) / 2, 0, 0 },                 /* scale */
            { (IM_TR_ONE * 866) / 1000, IM_TR_ONE / 2, -(IM_TR_ONE / 2), (IM_TR_ONE * 866) / 1000, 12 * IM_TR_ONE, 0 }, /* rotate */
            { IM_TR_ONE, 0, IM_TR_ONE / 4, IM_TR_ONE, 0, 0 },                         /* skew */
        };
        im_fixed fx_orig = 24 * IM_ONE + 12345; /* 24.18837 -> +1.25 = 25.43837 -> snaps to 25.50 (cell 25, p2) */
        im_fixed fy_orig = 52 * IM_ONE + 23456; /* 52.35791 -> -1.50 = 50.85791 -> snaps to 51 */
        im_glyph_cache_reset_stats(&cache);
        for (int ti = 0; ti < 4; ++ti) {
            fill_u32(fb_c, 96 * 96, 0x00080C14u);
            fill_u32(fb_u, 96 * 96, 0x00080C14u);
            fill_u32(fb_indep, 96 * 96, 0x00080C14u);
            sc.transform = &trs[ti];
            su.transform = &trs[ti];
            check(im_font_draw_glyph(&sc, s_alloc, real_font, g_cap_g, fx_orig, fy_orig, 20 * IM_ONE, 0xFFD0E0FFu), "transform cached");
            check(im_font_draw_glyph(&su, s_alloc, real_font, g_cap_g, fx_orig, fy_orig, 20 * IM_ONE, 0xFFD0E0FFu), "transform uncached");

            /* Independent oracle via direct im_font_glyph_outline + im_path_fill_argb */
            im_path ref_p;
            check(im_path_init(&ref_p, s_alloc, IM_FILL_NON_ZERO) && im_font_glyph_outline(real_font, g_cap_g, 20 * IM_ONE, &ref_p), "indep outline");
            im_fixed ox = (ti == 0) ? (25 * IM_ONE + IM_ONE / 2) : fx_orig;
            im_fixed oy = (ti == 0) ? (51 * IM_ONE) : fy_orig;
            for (uint32_t k = 0; k < ref_p.count; ++k) {
                im_path_seg *sg = &ref_p.segs[k];
                if (sg->cmd == IM_PATH_MOVE || sg->cmd == IM_PATH_LINE) { sg->x1 += ox; sg->y1 += oy; }
                else if (sg->cmd == IM_PATH_QUAD) { sg->x1 += ox; sg->y1 += oy; sg->x2 += ox; sg->y2 += oy; }
                else if (sg->cmd == IM_PATH_CUBIC) { sg->x1 += ox; sg->y1 += oy; sg->x2 += ox; sg->y2 += oy; sg->x3 += ox; sg->y3 += oy; }
            }
            sindep.transform = (ti == 0) ? NULL : &trs[ti];
            im_path_data rv = im_path_view(&ref_p);
            check(im_path_fill_argb(&sindep, s_alloc, &rv, 0xFFD0E0FFu), "indep fill");
            im_path_destroy(&ref_p);

            check(buf_eq(fb_c, fb_indep, 96 * 96) && buf_eq(fb_u, fb_indep, 96 * 96),
                  "cached and uncached both match independent outline oracle");
        }
        sc.transform = NULL;
        su.transform = NULL;
        im_glyph_cache_get_stats(&cache, &st);
        check(st.bypasses == 3u, "scale, rotate, and skew bypassed cache (3 bypasses)");

        /* Rendered snap boundary oracle: carry across phase 3 -> next integer pixel (16.50 + 0.375 = 16.875 -> 17.00),
           negative tie (-0.125 -> 0.00, -0.50 -> 0), and negative quarter-pixel (-0.25 -> cell -1 phase 3). */
        {
            struct { im_fixed lx, ly; int64_t tdx, tdy; im_fixed rx, ry; const char *label; } bcases[3] = {
                { 16 * IM_ONE + IM_ONE / 2, 40 * IM_ONE + IM_ONE / 2, (3 * IM_TR_ONE) / 8, 0,
                  17 * IM_ONE, 41 * IM_ONE, "rendered snap carry 16.875 -> 17.00" },
                { -(IM_ONE / 8), 32 * IM_ONE - (IM_ONE / 2), 0, 0,
                  0, 32 * IM_ONE, "rendered snap negative tie -0.125 -> 0.00" },
                { -(IM_ONE / 4), 32 * IM_ONE - (IM_ONE / 2) - 1, 0, 0,
                  -(IM_ONE / 4), 31 * IM_ONE, "rendered snap negative phase3 -0.25 -> (-1,p3) & -0.50001 -> 31" },
            };
            for (int bi = 0; bi < 3; ++bi) {
                im_transform btr = { IM_TR_ONE, 0, 0, IM_TR_ONE, bcases[bi].tdx, bcases[bi].tdy };
                fill_u32(fb_c, 96 * 96, 0x00101418u);
                fill_u32(fb_u, 96 * 96, 0x00101418u);
                fill_u32(fb_indep, 96 * 96, 0x00101418u);
                sc.transform = &btr;
                su.transform = &btr;
                check(im_font_draw_glyph(&sc, s_alloc, real_font, g_cap_g, bcases[bi].lx, bcases[bi].ly, 20 * IM_ONE, 0xFFFFFFFFu), "bcase cached");
                check(im_font_draw_glyph(&su, s_alloc, real_font, g_cap_g, bcases[bi].lx, bcases[bi].ly, 20 * IM_ONE, 0xFFFFFFFFu), "bcase uncached");
                im_path rp;
                check(im_path_init(&rp, s_alloc, IM_FILL_NON_ZERO) && im_font_glyph_outline(real_font, g_cap_g, 20 * IM_ONE, &rp), "bcase outline");
                for (uint32_t k = 0; k < rp.count; ++k) {
                    im_path_seg *sg = &rp.segs[k];
                    if (sg->cmd == IM_PATH_MOVE || sg->cmd == IM_PATH_LINE) { sg->x1 += bcases[bi].rx; sg->y1 += bcases[bi].ry; }
                    else if (sg->cmd == IM_PATH_QUAD) { sg->x1 += bcases[bi].rx; sg->y1 += bcases[bi].ry; sg->x2 += bcases[bi].rx; sg->y2 += bcases[bi].ry; }
                    else if (sg->cmd == IM_PATH_CUBIC) { sg->x1 += bcases[bi].rx; sg->y1 += bcases[bi].ry; sg->x2 += bcases[bi].rx; sg->y2 += bcases[bi].ry; sg->x3 += bcases[bi].rx; sg->y3 += bcases[bi].ry; }
                }
                sindep.transform = NULL;
                im_path_data rv = im_path_view(&rp);
                check(im_path_fill_argb(&sindep, s_alloc, &rv, 0xFFFFFFFFu), "bcase indep fill");
                im_path_destroy(&rp);
                check(buf_eq(fb_c, fb_indep, 96 * 96) && buf_eq(fb_u, fb_indep, 96 * 96), bcases[bi].label);
            }
            sc.transform = NULL;
            su.transform = NULL;
        }

        /* Wide-surface test (> 32767 px): x=32760 + tr.dx=16 -> device X=32776 across cached, zero-cap, and uncached! */
        {
            const int WW = 32820, WH = 32;
            uint32_t *w_cached = (uint32_t *)im_alloc((size_t)WW * (size_t)WH * sizeof(uint32_t));
            uint32_t *w_zero   = (uint32_t *)im_alloc((size_t)WW * (size_t)WH * sizeof(uint32_t));
            uint32_t *w_unc    = (uint32_t *)im_alloc((size_t)WW * (size_t)WH * sizeof(uint32_t));
            check(w_cached && w_zero && w_unc, "wide surface buffers allocated");
            if (w_cached && w_zero && w_unc) {
                /* Clear only the visible right strip [32768..32820) */
                for (int y = 0; y < WH; ++y) {
                    for (int x = 32768; x < WW; ++x) {
                        w_cached[y * WW + x] = w_zero[y * WW + x] = w_unc[y * WW + x] = 0x00101010u;
                    }
                }
                im_glyph_cache zcache;
                check(im_glyph_cache_init(&zcache, c_alloc, 0u), "zero-cap cache init");
                im_transform tr_w = { IM_TR_ONE, 0, 0, IM_TR_ONE, 16 * IM_TR_ONE, 0 };
                im_surface swc = { w_cached, WW, WH, WW, { .theme = IM_DARK }, IM_ONE, NULL, &tr_w, &cache, false };
                im_surface swz = { w_zero,   WW, WH, WW, { .theme = IM_DARK }, IM_ONE, NULL, &tr_w, &zcache, false };
                im_surface swu = { w_unc,    WW, WH, WW, { .theme = IM_DARK }, IM_ONE, NULL, &tr_w, NULL, false };
                check(im_font_draw_glyph(&swc, s_alloc, real_font, g_cap_g, 32760 * IM_ONE, 24 * IM_ONE, 16 * IM_ONE, 0xFFFFFFFFu), "wide cached");
                check(im_font_draw_glyph(&swz, s_alloc, real_font, g_cap_g, 32760 * IM_ONE, 24 * IM_ONE, 16 * IM_ONE, 0xFFFFFFFFu), "wide zero-cap");
                check(im_font_draw_glyph(&swu, s_alloc, real_font, g_cap_g, 32760 * IM_ONE, 24 * IM_ONE, 16 * IM_ONE, 0xFFFFFFFFu), "wide uncached");
                bool any_lit = false, all_eq = true;
                for (int y = 0; y < WH; ++y) {
                    for (int x = 32768; x < WW; ++x) {
                        uint32_t pc = w_cached[y * WW + x], pz = w_zero[y * WW + x], pu = w_unc[y * WW + x];
                        if (pc != 0x00101010u) any_lit = true;
                        if (pc != pz || pc != pu) all_eq = false;
                    }
                }
                check(any_lit && all_eq, "wide surface (>32767 px) cached == zero-cap == uncached and non-empty");
                swz.glyphs = NULL;
                im_glyph_cache_destroy(&zcache);
            }
            if (w_cached) im_free(w_cached);
            if (w_zero) im_free(w_zero);
            if (w_unc) im_free(w_unc);
        }

        /* 5. Axis-value key tests: A -> B -> A (miss, miss, hit) with in-place mutation + unsorted equivalence
           + byte-for-byte pixel comparison against uncached reference on all three draws + duplicate refusal. */
        im_glyph_cache_clear(&cache);
        im_glyph_cache_reset_stats(&cache);
        fill_u32(fb_u, 96 * 96, 0x00112233u);
        check(im_font_draw_glyph(&su, s_alloc, real_font, g_cap_g, 16 * IM_ONE, 48 * IM_ONE, 20 * IM_ONE, 0xFFFFFFFFu), "axis uncached ref");

        im_glyph_axis ax_mut[2] = { { 0x77676874u /* wght */, 400 * IM_ONE }, { 0x6F70737Au /* opsz */, 14 * IM_ONE } };
        fill_u32(fb_c, 96 * 96, 0x00112233u);
        check(im_glyph_cache_draw_axes(&cache, &sc, s_alloc, real_font, ax_mut, 2u, g_cap_g, 16 * IM_ONE, 48 * IM_ONE, 20 * IM_ONE, 0xFFFFFFFFu), "axis A miss");
        check(buf_eq(fb_c, fb_u, 96 * 96), "axis A draw pixels match uncached reference");

        ax_mut[0].value = 700 * IM_ONE; /* mutate caller memory in place -> B */
        fill_u32(fb_c, 96 * 96, 0x00112233u);
        check(im_glyph_cache_draw_axes(&cache, &sc, s_alloc, real_font, ax_mut, 2u, g_cap_g, 16 * IM_ONE, 48 * IM_ONE, 20 * IM_ONE, 0xFFFFFFFFu), "axis B miss");
        check(buf_eq(fb_c, fb_u, 96 * 96), "axis B draw pixels match uncached reference");

        /* Repeat A from a different stack array in REVERSE tag order -> must HIT and match pixels! */
        im_glyph_axis ax_other[2] = { { 0x6F70737Au /* opsz */, 14 * IM_ONE }, { 0x77676874u /* wght */, 400 * IM_ONE } };
        fill_u32(fb_c, 96 * 96, 0x00112233u);
        check(im_glyph_cache_draw_axes(&cache, &sc, s_alloc, real_font, ax_other, 2u, g_cap_g, 16 * IM_ONE, 48 * IM_ONE, 20 * IM_ONE, 0xFFFFFFFFu), "axis A hit from other address/order");
        check(buf_eq(fb_c, fb_u, 96 * 96), "axis A repeat hit pixels match uncached reference");

        im_glyph_cache_get_stats(&cache, &st);
        check(st.misses == 2u && st.hits == 1u && st.rasterizations == 2u, "axis A/B/A produced miss, miss, hit");

        /* NULL axes with count > 0 and duplicate axis tags refused without mutating destination or cache! */
        fill_u32(fb_c, 96 * 96, 0x00334455u);
        fill_u32(fb_u, 96 * 96, 0x00334455u);
        uint32_t entries_before = st.entry_count;
        im_glyph_axis ax_dup[2] = { { 0x77676874u, 400 * IM_ONE }, { 0x77676874u, 700 * IM_ONE } };
        check(!im_glyph_cache_draw_axes(&cache, &sc, s_alloc, real_font, NULL, 1u, g_cap_g, 16 * IM_ONE, 48 * IM_ONE, 20 * IM_ONE, 0xFFFFFFFFu), "NULL axes refused");
        check(!im_glyph_cache_draw_axes(&cache, &sc, s_alloc, real_font, ax_dup, 2u, g_cap_g, 16 * IM_ONE, 48 * IM_ONE, 20 * IM_ONE, 0xFFFFFFFFu), "duplicate axis tags refused");
        im_glyph_cache_get_stats(&cache, &st);
        check(st.entry_count == entries_before && buf_eq(fb_c, fb_u, 96 * 96), "refused axis calls left surface and cache untouched");

        sc.glyphs = NULL;
        im_glyph_cache_destroy(&cache);
    }

    /* 6. Known-answer LRU eviction order, oversized glyph under small clip, and OOM-then-retry. */
    {
        uint16_t gA = im_font_glyph_index(real_font, (uint32_t)'A');
        uint16_t gB = im_font_glyph_index(real_font, (uint32_t)'B');
        uint16_t gC = im_font_glyph_index(real_font, (uint32_t)'C');
        uint16_t gD = im_font_glyph_index(real_font, (uint32_t)'D');
        static uint32_t fb_c[64 * 64], fb_u[64 * 64];

        /* Measure entry sizes for A, B, C, D using the SAME glyph (different phases 0,1,2,3)
           so all 4 entries have equal size and a 3-entry budget evicts exactly 1 entry (phase 1)! */
        im_glyph_cache probe;
        check(im_glyph_cache_init(&probe, c_alloc, 64u * 1024u), "probe init");
        im_surface sp = { fb_c, 64, 64, 64, { .theme = IM_DARK }, IM_ONE, NULL, NULL, &probe, false };
        im_font_draw_glyph(&sp, s_alloc, real_font, gA, 8 * IM_ONE, 32 * IM_ONE, 14 * IM_ONE, 0xFFFFFFFFu);
        size_t one_entry = probe.bytes_used - probe.bucket_bytes;
        sp.glyphs = NULL;
        im_glyph_cache_destroy(&probe);

        /* Budget fits exactly 3 entries + up to 16 buckets (128 B): 3 * one_entry + 128 + (one_entry / 2). */
        size_t lru_budget = 128u + one_entry * 3u + (one_entry / 2u);
        im_glyph_cache lru;
        check(im_glyph_cache_init(&lru, c_alloc, lru_budget), "lru init");
        im_surface sl = { fb_c, 64, 64, 64, { .theme = IM_DARK }, IM_ONE, NULL, NULL, &lru, false };
        im_font_draw_glyph(&sl, s_alloc, real_font, gA, 8 * IM_ONE + 0 * (IM_ONE / 4), 32 * IM_ONE, 14 * IM_ONE, 0xFFFFFFFFu); /* p0 */
        im_font_draw_glyph(&sl, s_alloc, real_font, gA, 8 * IM_ONE + 1 * (IM_ONE / 4), 32 * IM_ONE, 14 * IM_ONE, 0xFFFFFFFFu); /* p1 */
        im_font_draw_glyph(&sl, s_alloc, real_font, gA, 8 * IM_ONE + 2 * (IM_ONE / 4), 32 * IM_ONE, 14 * IM_ONE, 0xFFFFFFFFu); /* p2 */
        /* Touch p0 so LRU order is [p0 (MRU), p2, p1 (LRU)]. */
        im_font_draw_glyph(&sl, s_alloc, real_font, gA, 8 * IM_ONE + 0 * (IM_ONE / 4), 32 * IM_ONE, 14 * IM_ONE, 0xFFFFFFFFu);
        /* Insert p3 -> must evict p1 only! */
        im_font_draw_glyph(&sl, s_alloc, real_font, gA, 8 * IM_ONE + 3 * (IM_ONE / 4), 32 * IM_ONE, 14 * IM_ONE, 0xFFFFFFFFu);
        im_glyph_cache_stats st;
        im_glyph_cache_get_stats(&lru, &st);
        check(st.evictions == 1u && st.bytes_used <= lru_budget, "LRU evicted exactly 1 entry to stay within budget");

        /* p0, p2, p3 must all HIT; p1 must MISS! */
        im_glyph_cache_reset_stats(&lru);
        im_font_draw_glyph(&sl, s_alloc, real_font, gA, 8 * IM_ONE + 0 * (IM_ONE / 4), 32 * IM_ONE, 14 * IM_ONE, 0xFFFFFFFFu);
        im_font_draw_glyph(&sl, s_alloc, real_font, gA, 8 * IM_ONE + 2 * (IM_ONE / 4), 32 * IM_ONE, 14 * IM_ONE, 0xFFFFFFFFu);
        im_font_draw_glyph(&sl, s_alloc, real_font, gA, 8 * IM_ONE + 3 * (IM_ONE / 4), 32 * IM_ONE, 14 * IM_ONE, 0xFFFFFFFFu);
        im_glyph_cache_get_stats(&lru, &st);
        check(st.hits == 3u && st.misses == 0u, "LRU kept p0, p2, p3");
        im_font_draw_glyph(&sl, s_alloc, real_font, gA, 8 * IM_ONE + 1 * (IM_ONE / 4), 32 * IM_ONE, 14 * IM_ONE, 0xFFFFFFFFu);
        im_glyph_cache_get_stats(&lru, &st);
        check(st.misses == 1u, "LRU evicted p1");
        (void)gB; (void)gC; (void)gD;

        /* Oversized glyph (256 px tall) under a small clip: refuse any single allocation > 32 KB on BOTH
           scratch and cache allocators AND assert zero cache allocation calls occurred! */
        im_glyph_cache_reset_stats(&lru);
        size_t live_before = c_ctx.live;
        uint64_t cache_calls_before = c_ctx.alloc_calls;
        fill_u32(fb_c, 64 * 64, 0x00101010u);
        fill_u32(fb_u, 64 * 64, 0x00101010u);
        im_surface su = { fb_u, 64, 64, 64, { .theme = IM_DARK }, IM_ONE, NULL, NULL, NULL, false };
        s_ctx.fail_above_bytes = 32u * 1024u;
        c_ctx.fail_above_bytes = 32u * 1024u;
        s_ctx.max_req_bytes = 0u;
        c_ctx.max_req_bytes = 0u;
        check(im_font_draw_glyph(&sl, s_alloc, real_font, gA, 0, 60 * IM_ONE, 256 * IM_ONE, 0xFFFFFFFFu), "oversized glyph bypasses without oversized scratch or cache mask");
        size_t max_scratch_req = s_ctx.max_req_bytes;
        size_t max_cache_req = c_ctx.max_req_bytes;
        s_ctx.fail_above_bytes = 0u;
        c_ctx.fail_above_bytes = 0u;
        check(im_font_draw_glyph(&su, s_alloc, real_font, gA, 0, 60 * IM_ONE, 256 * IM_ONE, 0xFFFFFFFFu), "oversized uncached");
        im_glyph_cache_get_stats(&lru, &st);
        check(st.bypasses == 1u && c_ctx.live == live_before && c_ctx.alloc_calls == cache_calls_before &&
              max_cache_req == 0u && max_scratch_req <= 32u * 1024u &&
              buf_eq(fb_c, fb_u, 64 * 64),
              "oversized glyph bypassed with 0 cache allocations, scratch max_req <= 32 KB, and matched uncached");

        /* OOM on cache->alloc followed by retry: fails cleanly without leak, then succeeds on retry. */
        uint16_t gE = im_font_glyph_index(real_font, (uint32_t)'E');
        c_ctx.fail_next = 1;
        check(!im_font_draw_glyph(&sl, s_alloc, real_font, gE, 8 * IM_ONE, 32 * IM_ONE, 14 * IM_ONE, 0xFFFFFFFFu), "OOM returns false");
        check(c_ctx.fail_next == 0, "OOM fault fired");
        check(im_font_draw_glyph(&sl, s_alloc, real_font, gE, 8 * IM_ONE, 32 * IM_ONE, 14 * IM_ONE, 0xFFFFFFFFu), "retry after OOM succeeds");

        sl.glyphs = NULL;
        im_glyph_cache_destroy(&lru);
    }

    /* 7. 1,000,000 random requests under a strict 64 KB byte limit: allocator peak <= max_bytes, zero leaks, pixel parity. */
    {
        const size_t limit = 64u * 1024u;
        tracked_alloc r_ctx = { 0 };
        im_allocator r_alloc = make_alloc(&r_ctx);
        im_glyph_cache cache;
        check(im_glyph_cache_init(&cache, r_alloc, limit), "1M stress cache init");

        uint16_t gids[64];
        for (int i = 0; i < 64; ++i) gids[i] = im_font_glyph_index(real_font, (uint32_t)(33 + i));
        im_fixed sizes[4] = { 10 * IM_ONE, 12 * IM_ONE, 14 * IM_ONE, 16 * IM_ONE };

        static uint32_t fb_c[48 * 48], fb_u[48 * 48];
        im_surface sc = { fb_c, 48, 48, 48, { .theme = IM_DARK }, IM_ONE, NULL, NULL, &cache, false };
        im_surface su = { fb_u, 48, 48, 48, { .theme = IM_DARK }, IM_ONE, NULL, NULL, NULL, false };

        for (uint32_t it = 0; it < 1000000u; ++it) {
            uint32_t r = next_rng();
            uint16_t gid = gids[r & 63u];
            im_fixed sz = sizes[(r >> 6) & 3u];
            im_fixed x = (im_fixed)(8 * IM_ONE + (int32_t)((r >> 8) & 0xFFFFu));
            im_fixed y = (im_fixed)(32 * IM_ONE + (int32_t)((r >> 24) & 0xFFu) * 256);
            if (!im_font_draw_glyph(&sc, s_alloc, real_font, gid, x, y, sz, 0xFFE0E0E0u)) {
                check(false, "1M stress draw failed");
                break;
            }
            if ((it & 0x3FFFFu) == 0u) {
                fill_u32(fb_c, 48 * 48, 0x00101010u);
                fill_u32(fb_u, 48 * 48, 0x00101010u);
                im_font_draw_glyph(&sc, s_alloc, real_font, gid, x, y, sz, 0xFFE0E0E0u);
                im_font_draw_glyph(&su, s_alloc, real_font, gid, x, y, sz, 0xFFE0E0E0u);
                check(buf_eq(fb_c, fb_u, 48 * 48), "1M stress sampled parity");
            }
        }
        im_glyph_cache_stats st;
        im_glyph_cache_get_stats(&cache, &st);
        check(r_ctx.peak <= limit && st.bytes_used <= limit, "1M stress strictly within allocator peak and bytes_used limit");
        check(st.evictions > 10000u && st.hits > 50000u && st.hits + st.misses == 1000000u + 4u,
              "1M stress exercised both LRU eviction and cache hits cleanly");
        sc.glyphs = NULL;
        im_glyph_cache_destroy(&cache);
        check(r_ctx.live == 0u && r_ctx.size_mismatches == 0, "1M stress zero leaks");
    }

    check(c_ctx.live == 0u && c_ctx.size_mismatches == 0, "cache allocator zero leaks");
    check(s_ctx.live == 0u && s_ctx.size_mismatches == 0, "scratch allocator zero leaks");
}

/* ---- Fixed scroll workload driven through production im_text_layout_draw ---- */

static int run_scroll_workload(const im_font *font, const char *txt, size_t txt_len, size_t max_bytes) {
    /* Split into up to 1200 lines. */
    static const char *line_ptrs[1200];
    static size_t line_lens[1200];
    uint32_t line_count = 0u;
    size_t pos = 0u;
    while (pos < txt_len && line_count < 1200u) {
        size_t start = pos;
        while (pos < txt_len && txt[pos] != '\n' && txt[pos] != '\r') pos++;
        line_ptrs[line_count] = txt + start;
        line_lens[line_count] = pos - start;
        line_count++;
        if (pos < txt_len && txt[pos] == '\r') pos++;
        if (pos < txt_len && txt[pos] == '\n') pos++;
    }
    if (line_count < 1000u) {
        write_str(STD_ERROR_HANDLE, "FAIL: scroll.txt has fewer than 1000 lines\n");
        return 1;
    }

    tracked_alloc c_ctx = { 0 };
    tracked_alloc s_ctx = { 0 };
    im_allocator c_alloc = make_alloc(&c_ctx);
    im_allocator s_alloc = make_alloc(&s_ctx);

    im_glyph_cache cache;
    if (!im_glyph_cache_init(&cache, c_alloc, max_bytes)) return 1;

    static uint32_t fb[640 * 32];
    im_surface surf = { fb, 640, 32, 640, { .theme = IM_DARK }, IM_ONE, NULL, NULL, &cache, false };
    im_text_style style = {
        .font = font,
        .font_size = 14 * IM_ONE,
        .line_height = 20 * IM_ONE,
        .max_width = 0,
        .align = IM_TEXT_ALIGN_LEFT,
        .wrap = IM_TEXT_NO_WRAP,
        .color = 0xFFE8E8E8u,
        .kerning = true
    };

    /* Pre-build the 1,000 line layouts so pass 1 (warm-up) and pass 2 (1,000 down + 1,000 back)
       measure im_text_layout_draw through the production cache path cleanly. */
    static im_text_layout layouts[1000];
    for (uint32_t i = 0; i < 1000u; ++i) {
        if (!im_text_layout_build(&layouts[i], s_alloc, line_ptrs[i], line_lens[i], &style)) return 1;
    }

    /* Pass 1: warm the 4 MB cache across all 1,000 lines. */
    for (uint32_t i = 0; i < 1000u; ++i) {
        if (!im_text_layout_draw(&surf, s_alloc, &layouts[i], &style, 8 * IM_ONE, 4 * IM_ONE)) return 1;
    }

    /* Reset counters; run Pass 2: 1,000 lines down, then 1,000 lines back up. */
    im_glyph_cache_reset_stats(&cache);
    uint64_t indep_total = 0u;
    for (uint32_t i = 0; i < 1000u; ++i) {
        indep_total += layouts[i].glyph_count;
        if (!im_text_layout_draw(&surf, s_alloc, &layouts[i], &style, 8 * IM_ONE, 4 * IM_ONE)) return 1;
    }
    for (int i = 999; i >= 0; --i) {
        indep_total += layouts[i].glyph_count;
        if (!im_text_layout_draw(&surf, s_alloc, &layouts[i], &style, 8 * IM_ONE, 4 * IM_ONE)) return 1;
    }

    im_glyph_cache_stats st;
    im_glyph_cache_get_stats(&cache, &st);
    for (uint32_t i = 0; i < 1000u; ++i) im_text_layout_destroy(&layouts[i]);
    surf.glyphs = NULL;
    im_glyph_cache_destroy(&cache);

    write_str(STD_OUTPUT_HANDLE, "SCROLL total="); write_u64(STD_OUTPUT_HANDLE, indep_total);
    write_str(STD_OUTPUT_HANDLE, " hits="); write_u64(STD_OUTPUT_HANDLE, st.hits);
    write_str(STD_OUTPUT_HANDLE, " misses="); write_u64(STD_OUTPUT_HANDLE, st.misses);
    write_str(STD_OUTPUT_HANDLE, " bypasses="); write_u64(STD_OUTPUT_HANDLE, st.bypasses);
    write_str(STD_OUTPUT_HANDLE, " rasters="); write_u64(STD_OUTPUT_HANDLE, st.rasterizations);
    write_str(STD_OUTPUT_HANDLE, " bytes="); write_u64(STD_OUTPUT_HANDLE, (uint64_t)st.bytes_used);
    write_str(STD_OUTPUT_HANDLE, " peak="); write_u64(STD_OUTPUT_HANDLE, (uint64_t)c_ctx.peak);
    write_str(STD_OUTPUT_HANDLE, "\n");

    if (c_ctx.live != 0u || s_ctx.live != 0u || c_ctx.size_mismatches != 0 || s_ctx.size_mismatches != 0) {
        write_str(STD_ERROR_HANDLE, "FAIL: scroll workload leaked memory\n");
        return 1;
    }
    if (c_ctx.peak > max_bytes || st.bytes_used > max_bytes) {
        write_str(STD_ERROR_HANDLE, "FAIL: scroll workload exceeded max_bytes\n");
        return 1;
    }
    return 0;
}

/* ---- CLI parsing (Tier 0 wide command line) ---- */

static bool weq(const wchar_t *a, const char *b) {
    while (*a && *b) {
        if ((uint32_t)*a != (uint32_t)(unsigned char)*b) return false;
        a++; b++;
    }
    return *a == 0 && *b == 0;
}

static size_t parse_u64_w(const wchar_t *s) {
    size_t v = 0u;
    while (*s >= L'0' && *s <= L'9') {
        v = v * 10u + (size_t)(*s - L'0');
        s++;
    }
    return v;
}

static int parse_args(wchar_t *buf, size_t buf_cap, wchar_t **argv, int max_args) {
    const wchar_t *cmd = GetCommandLineW();
    int argc = 0;
    size_t out = 0u;
    while (cmd && *cmd && argc < max_args) {
        while (*cmd == L' ' || *cmd == L'\t') cmd++;
        if (!*cmd) break;
        argv[argc++] = buf + out;
        if (*cmd == L'"') {
            cmd++;
            while (*cmd && *cmd != L'"' && out + 1u < buf_cap) buf[out++] = *cmd++;
            if (*cmd == L'"') cmd++;
        } else {
            while (*cmd && *cmd != L' ' && *cmd != L'\t' && out + 1u < buf_cap) buf[out++] = *cmd++;
        }
        buf[out++] = 0;
    }
    return argc;
}

int im_main(void) {
    static wchar_t argbuf[4096];
    wchar_t *argv[8];
    int argc = parse_args(argbuf, 4096u, argv, 8);
    if (argc < 2) {
        write_str(STD_ERROR_HANDLE, "usage: test-glyphs <font.ttf> [--scroll <scroll.txt> <max_bytes>]\n");
        return 2;
    }

    size_t font_sz = 0u;
    uint8_t *font_buf = read_whole_file_w(argv[1], &font_sz);
    if (!font_buf) {
        write_str(STD_ERROR_HANDLE, "FAIL: cannot read font file\n");
        return 1;
    }
    im_font font;
    if (!im_font_init(&font, font_buf, font_sz)) {
        im_free(font_buf);
        write_str(STD_ERROR_HANDLE, "FAIL: im_font_init failed\n");
        return 1;
    }

    if (argc >= 5 && weq(argv[2], "--scroll")) {
        size_t txt_sz = 0u;
        uint8_t *txt_buf = read_whole_file_w(argv[3], &txt_sz);
        if (!txt_buf) {
            im_free(font_buf);
            write_str(STD_ERROR_HANDLE, "FAIL: cannot read scroll.txt\n");
            return 1;
        }
        size_t max_bytes = parse_u64_w(argv[4]);
        int rc = run_scroll_workload(&font, (const char *)txt_buf, txt_sz, max_bytes);
        im_free(txt_buf);
        im_free(font_buf);
        return rc;
    }

    run_unit_tests(&font);
    im_free(font_buf);
    if (g_failures == 0) {
        write_str(STD_OUTPUT_HANDLE, "test_glyphs: ALL PASSED\n");
        return 0;
    }
    return 1;
}
