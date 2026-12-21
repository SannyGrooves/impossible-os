/* Portable unit tests, fuzzer seed exporter, and real-font probe for ui/font_variable.c. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "draw.h"
#include "font.h"
#include "font_variable.h"
#include "fontset.h"
#include "glyphs.h"
#include "paragraph.h"
#include "path.h"
#include "text.h"

static void *t_alloc(void *ctx, size_t n) { (void)ctx; return malloc(n ? n : 1u); }
static void *t_realloc(void *ctx, void *p, size_t old_n, size_t n) { (void)ctx; (void)old_n; return realloc(p, n ? n : 1u); }
static void t_free(void *ctx, void *p, size_t old_n) { (void)ctx; (void)old_n; free(p); }
static const im_allocator T_ALLOC = { t_alloc, t_realloc, t_free, NULL };

#define CHECK(cond, msg) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL: %s (line %d)\n", (msg), __LINE__); \
        return 1; \
    } \
} while (0)

/* ---- Minimal big-endian buffer builder for synthetic TrueType variable fonts ---- */

typedef struct buf {
    uint8_t *data;
    size_t len;
    size_t cap;
} buf;

static void b_init(buf *b) { b->data = NULL; b->len = 0; b->cap = 0; }
static void b_free(buf *b) { free(b->data); b->data = NULL; b->len = 0; b->cap = 0; }

static void b_reserve(buf *b, size_t extra) {
    if (b->len + extra <= b->cap) return;
    size_t nc = b->cap ? b->cap * 2u : 256u;
    while (nc < b->len + extra) nc *= 2u;
    b->data = (uint8_t *)realloc(b->data, nc);
    b->cap = nc;
}

static void b_u8(buf *b, uint8_t v) { b_reserve(b, 1u); b->data[b->len++] = v; }
static void b_i8(buf *b, int8_t v) { b_u8(b, (uint8_t)v); }
static void b_u16(buf *b, uint16_t v) { b_u8(b, (uint8_t)(v >> 8)); b_u8(b, (uint8_t)(v & 0xFFu)); }
static void b_i16(buf *b, int16_t v) { b_u16(b, (uint16_t)v); }
static void b_u32(buf *b, uint32_t v) {
    b_u8(b, (uint8_t)(v >> 24)); b_u8(b, (uint8_t)(v >> 16));
    b_u8(b, (uint8_t)(v >> 8));  b_u8(b, (uint8_t)(v & 0xFFu));
}
static void b_i32(buf *b, int32_t v) { b_u32(b, (uint32_t)v); }
static void b_bytes(buf *b, const void *src, size_t n) {
    if (n == 0u || !src) return;
    b_reserve(b, n);
    memcpy(b->data + b->len, src, n);
    b->len += n;
}

typedef struct sfnt_table {
    uint32_t tag;
    buf data;
} sfnt_table;

static void build_sfnt(buf *out, sfnt_table *tables, size_t count) {
    /* Sort tables by tag ascending. */
    for (size_t i = 0; i < count; ++i) {
        for (size_t j = i + 1; j < count; ++j) {
            if (tables[j].tag < tables[i].tag) {
                sfnt_table tmp = tables[i];
                tables[i] = tables[j];
                tables[j] = tmp;
            }
        }
    }
    b_u32(out, 0x00010000u);
    b_u16(out, (uint16_t)count);
    b_u16(out, 0u);
    b_u16(out, 0u);
    b_u16(out, 0u);

    size_t offset = 12u + count * 16u;
    for (size_t i = 0; i < count; ++i) {
        b_u32(out, tables[i].tag);
        b_u32(out, 0u); /* checksum */
        b_u32(out, (uint32_t)offset);
        b_u32(out, (uint32_t)tables[i].data.len);
        size_t padded = (tables[i].data.len + 3u) & ~(size_t)3u;
        offset += padded;
    }
    for (size_t i = 0; i < count; ++i) {
        b_bytes(out, tables[i].data.data, tables[i].data.len);
        while (out->len & 3u) b_u8(out, 0u);
    }
}

typedef struct synth_opts {
    bool include_fvar;
    bool include_opsz;
    bool extreme_fvar_range;
    bool include_avar;
    bool bad_avar;
    bool include_gvar;
    bool over_budget_gvar;
    bool shared_pts_gvar;
    bool bad_pt_index_gvar;
    bool repeated_pt_gvar;
    bool iup_equal_ref_diff_delta;
    bool composite_budget_overflow;
    int hvar_mode; /* 0=none, 1=fmt0, 2=fmt1, 3=direct, 4=overflow_clamp, 5=truncated, 6=bad_axis_count */
} synth_opts;

/* Build a 5-glyph synthetic TrueType variable font:
   gid 0: .notdef (empty)
   gid 1: space ' ' (empty, advance 300, lsb 0)
   gid 2: 'A' (simple 4-point rectangle: (100,0)-(500,0)-(500,700)-(100,700), advance 600, lsb 100)
   gid 3: 'B' (composite referencing gid 2 at XY=(50,0), advance 650, lsb 150)
   gid 4: 'C' (simple 4-point rectangle: (0,0)-(400,0)-(400,600)-(0,600), advance 500, lsb 0; used for overflow/underflow) */
static void build_synthetic_var_font(buf *out, const synth_opts *opt) {
    sfnt_table tbls[16];
    size_t nt = 0;

    /* head (54 bytes), upem=1000, indexToLocFormat=1 (long) */
    {
        buf b; b_init(&b);
        b_u32(&b, 0x00010000u); b_u32(&b, 0x00010000u); b_u32(&b, 0u); b_u32(&b, 0x5F0F3CF5u);
        b_u16(&b, 0u); b_u16(&b, 1000u);
        b_u32(&b, 0u); b_u32(&b, 0u); b_u32(&b, 0u); b_u32(&b, 0u);
        b_i16(&b, 0); b_i16(&b, 0); b_i16(&b, 600); b_i16(&b, 700);
        b_u16(&b, 0u); b_u16(&b, 8u); b_i16(&b, 2); b_i16(&b, 1); b_i16(&b, 0);
        tbls[nt++] = (sfnt_table){ 0x68656164u, b }; /* 'head' */
    }
    /* maxp (6 bytes), numGlyphs=5 */
    {
        buf b; b_init(&b);
        b_u32(&b, 0x00005000u); b_u16(&b, 5u);
        tbls[nt++] = (sfnt_table){ 0x6D617870u, b }; /* 'maxp' */
    }
    /* hhea (36 bytes), numOfLongHorMetrics=5 */
    {
        buf b; b_init(&b);
        b_u32(&b, 0x00010000u);
        b_i16(&b, 800); b_i16(&b, -200); b_i16(&b, 0);
        b_u16(&b, 700u); b_i16(&b, 0); b_i16(&b, 0); b_i16(&b, 600);
        b_i16(&b, 1); b_i16(&b, 0); b_i16(&b, 0);
        b_i16(&b, 0); b_i16(&b, 0); b_i16(&b, 0); b_i16(&b, 0);
        b_i16(&b, 0); b_u16(&b, 5u);
        tbls[nt++] = (sfnt_table){ 0x68686561u, b }; /* 'hhea' */
    }
    /* hmtx (5 * 4 = 20 bytes) */
    {
        buf b; b_init(&b);
        b_u16(&b, 500u); b_i16(&b, 0);   /* gid 0 */
        b_u16(&b, 300u); b_i16(&b, 0);   /* gid 1 (' ') */
        b_u16(&b, 600u); b_i16(&b, 100); /* gid 2 ('A') */
        b_u16(&b, 650u); b_i16(&b, 150); /* gid 3 ('B') */
        b_u16(&b, 65500u); b_i16(&b, -32750); /* gid 4 ('C') - near extremes for clamping test */
        tbls[nt++] = (sfnt_table){ 0x686D7478u, b }; /* 'hmtx' */
    }
    /* cmap Format 4: ' '->1, 'A'->2, 'B'->3, 'C'->4 */
    {
        buf b; b_init(&b);
        b_u16(&b, 0u); b_u16(&b, 1u); /* version, numTables */
        b_u16(&b, 3u); b_u16(&b, 1u); b_u32(&b, 12u); /* Windows Unicode BMP */
        /* Format 4 subtable: 3 segments: [0x20..0x20], [0x41..0x43], [0xFFFF..0xFFFF] */
        b_u16(&b, 4u); b_u16(&b, 14u + 3u * 8u + 2u); b_u16(&b, 0u);
        b_u16(&b, 6u); b_u16(&b, 4u); b_u16(&b, 1u); b_u16(&b, 2u);
        b_u16(&b, 0x0020u); b_u16(&b, 0x0043u); b_u16(&b, 0xFFFFu); /* endCodes */
        b_u16(&b, 0u); /* reservedPad */
        b_u16(&b, 0x0020u); b_u16(&b, 0x0041u); b_u16(&b, 0xFFFFu); /* startCodes */
        b_i16(&b, (int16_t)(1 - 0x20)); b_i16(&b, (int16_t)(2 - 0x41)); b_i16(&b, 1); /* idDeltas */
        b_u16(&b, 0u); b_u16(&b, 0u); b_u16(&b, 0u); /* idRangeOffsets */
        tbls[nt++] = (sfnt_table){ 0x636D6170u, b }; /* 'cmap' */
    }
    /* name table: family "SynthVar" so im_fontset can match it */
    {
        buf b; b_init(&b);
        const char *fam = "SynthVar";
        size_t flen = strlen(fam);
        b_u16(&b, 0u); b_u16(&b, 1u); b_u16(&b, 18u); /* format, count, stringOffset */
        b_u16(&b, 3u); b_u16(&b, 1u); b_u16(&b, 0x0409u); b_u16(&b, 1u);
        b_u16(&b, (uint16_t)(flen * 2u)); b_u16(&b, 0u);
        for (size_t i = 0; i < flen; ++i) b_u16(&b, (uint16_t)(uint8_t)fam[i]);
        tbls[nt++] = (sfnt_table){ 0x6E616D65u, b }; /* 'name' */
    }
    /* glyf + loca (format 1 = uint32) */
    {
        buf glyf, loca; b_init(&glyf); b_init(&loca);
        b_u32(&loca, 0u); /* gid 0 start (empty) */
        b_u32(&loca, 0u); /* gid 1 start (empty) */
        b_u32(&loca, (uint32_t)glyf.len); /* gid 2 ('A') start */
        /* gid 2: 1 contour, 4 points: p0=(100,0), p1=(500,0), p2=(500,700), p3=(100,700) */
        b_i16(&glyf, 1); b_i16(&glyf, 100); b_i16(&glyf, 0); b_i16(&glyf, 500); b_i16(&glyf, 700);
        b_u16(&glyf, 3u); /* endPtsOfContours[0] */
        b_u16(&glyf, 0u); /* instructionLength */
        /* flags: all on-curve (0x01), 16-bit deltas (0x00) */
        b_u8(&glyf, 0x01u); b_u8(&glyf, 0x01u); b_u8(&glyf, 0x01u); b_u8(&glyf, 0x01u);
        /* x deltas: +100, +400, 0, -400 */
        b_i16(&glyf, 100); b_i16(&glyf, 400); b_i16(&glyf, 0); b_i16(&glyf, -400);
        /* y deltas: 0, 0, +700, 0 */
        b_i16(&glyf, 0); b_i16(&glyf, 0); b_i16(&glyf, 700); b_i16(&glyf, 0);
        while (glyf.len & 3u) b_u8(&glyf, 0u);

        b_u32(&loca, (uint32_t)glyf.len); /* gid 3 ('B') composite start */
        b_i16(&glyf, -1); b_i16(&glyf, 150); b_i16(&glyf, 0); b_i16(&glyf, 550); b_i16(&glyf, 700);
        /* flags: ARG_1_AND_2_ARE_WORDS (0x0001) | ARGS_ARE_XY_VALUES (0x0002) */
        b_u16(&glyf, 0x0003u); b_u16(&glyf, 2u); /* comp gid 2 */
        b_i16(&glyf, 50); b_i16(&glyf, 0);
        while (glyf.len & 3u) b_u8(&glyf, 0u);

        b_u32(&loca, (uint32_t)glyf.len); /* gid 4 ('C') start */
        b_i16(&glyf, 1); b_i16(&glyf, 0); b_i16(&glyf, 0); b_i16(&glyf, 400); b_i16(&glyf, 600);
        b_u16(&glyf, 3u); b_u16(&glyf, 0u);
        b_u8(&glyf, 0x01u); b_u8(&glyf, 0x01u); b_u8(&glyf, 0x01u); b_u8(&glyf, 0x01u);
        b_i16(&glyf, 0); b_i16(&glyf, 400); b_i16(&glyf, 0); b_i16(&glyf, -400);
        b_i16(&glyf, 0); b_i16(&glyf, 0); b_i16(&glyf, 600); b_i16(&glyf, 0);
        while (glyf.len & 3u) b_u8(&glyf, 0u);

        b_u32(&loca, (uint32_t)glyf.len); /* end */
        tbls[nt++] = (sfnt_table){ 0x676C7966u, glyf }; /* 'glyf' */
        tbls[nt++] = (sfnt_table){ 0x6C6F6361u, loca }; /* 'loca' */
    }

    uint16_t naxes = opt->include_fvar ? (opt->include_opsz ? 2u : 1u) : 0u;
    /* fvar */
    if (opt->include_fvar) {
        buf b; b_init(&b);
        b_u16(&b, 1u); b_u16(&b, 0u); /* major, minor */
        b_u16(&b, 16u); b_u16(&b, 2u); /* axesArrayOffset, reserved */
        b_u16(&b, naxes); b_u16(&b, 20u); /* axisCount, axisSize */
        b_u16(&b, 0u); b_u16(&b, 4u + naxes * 4u); /* instanceCount, instanceSize */
        /* Axis 0: 'wght' 100..400..900 (or extreme INT32_MIN..0..INT32_MAX) */
        b_u32(&b, IM_FONT_AXIS_WGHT);
        if (opt->extreme_fvar_range) {
            b_i32(&b, INT32_MIN); b_i32(&b, 0); b_i32(&b, INT32_MAX);
        } else {
            b_i32(&b, 100 * IM_ONE); b_i32(&b, 400 * IM_ONE); b_i32(&b, 900 * IM_ONE);
        }
        b_u16(&b, 0u); b_u16(&b, 256u);
        if (opt->include_opsz) {
            /* Axis 1: 'opsz' 8..12..72 */
            b_u32(&b, IM_FONT_AXIS_OPSZ);
            b_i32(&b, 8 * IM_ONE); b_i32(&b, 12 * IM_ONE); b_i32(&b, 72 * IM_ONE);
            b_u16(&b, 0u); b_u16(&b, 257u);
        }
        tbls[nt++] = (sfnt_table){ 0x66766172u, b }; /* 'fvar' */
    }

    /* avar: non-linear map on wght: -1->-1, 0->0, 0.5(8192)->0.75(12288), 1->1 */
    if (opt->include_fvar && opt->include_avar) {
        buf b; b_init(&b);
        b_u16(&b, 1u); b_u16(&b, 0u); b_u16(&b, 0u); b_u16(&b, naxes);
        if (opt->bad_avar) {
            /* Non-monotonic fromCoordinate */
            b_u16(&b, 3u);
            b_i16(&b, -16384); b_i16(&b, -16384);
            b_i16(&b, 8192);   b_i16(&b, 8192);
            b_i16(&b, 0);      b_i16(&b, 0);
        } else {
            b_u16(&b, 4u);
            b_i16(&b, -16384); b_i16(&b, -16384);
            b_i16(&b, 0);      b_i16(&b, 0);
            b_i16(&b, 8192);   b_i16(&b, 12288);
            b_i16(&b, 16384);  b_i16(&b, 16384);
        }
        if (opt->include_opsz) {
            b_u16(&b, 0u); /* identity map for opsz */
        }
        tbls[nt++] = (sfnt_table){ 0x61766172u, b }; /* 'avar' */
    }

    /* gvar */
    if (opt->include_fvar && opt->include_gvar) {
        buf gdata[5];
        for (int i = 0; i < 5; ++i) b_init(&gdata[i]);

        /* gid 1 (' ', empty, 0 contour pts + 4 phantoms):
           Tuple 0 (shared 0 = wght +1.0): all points (4 phantoms): dx = [0, +60, 0, 0], dy = [0, 0, 0, 0]. */
        {
            buf ser; b_init(&ser);
            b_u8(&ser, 0x03u); b_i8(&ser, 0); b_i8(&ser, 60); b_i8(&ser, 0); b_i8(&ser, 0); /* dx */
            b_u8(&ser, 0x83u); /* 4 zero dy */
            b_u16(&gdata[1], 1u); /* 1 tuple, no shared pts -> all points */
            b_u16(&gdata[1], 8u); /* dataOffset */
            b_u16(&gdata[1], (uint16_t)ser.len);
            b_u16(&gdata[1], 0u); /* shared tuple 0 */
            b_bytes(&gdata[1], ser.data, ser.len);
            b_free(&ser);
        }

        /* gid 2 ('A', 4 contour pts + 4 phantoms = 8 pts):
           Default mode has 2 tuples:
             Tuple 0 (shared 0 = wght +1.0, private pts = [0, 2, 4, 5]):
               Touches p0 (orig x=100, dx=-20, dy=0) and p2 (orig x=500, dx=+80, dy=+40) plus phantoms p4 (dx=-10), p5 (dx=+90).
               Untouched p1=(500,0) interpolates via IUP to dx=+80, dy=0; untouched p3=(100,700) to dx=-20, dy=+40.
             Tuple 1 (embedded intermediate peak=(0.5,0), start=(0,0), end=(1.0,0), all pts):
               Adds dx=+20 to p1, p2, p5 at wght=650 (norm 0.5 without avar) and 0 at wght=900 (norm 1.0). */
        if (opt->over_budget_gvar) {
            uint16_t tcnt = 260u;
            b_u16(&gdata[2], tcnt);
            b_u16(&gdata[2], (uint16_t)(4u + tcnt * 4u));
            for (uint16_t t = 0; t < tcnt; ++t) {
                b_u16(&gdata[2], 0u); b_u16(&gdata[2], 0u);
            }
        } else if (opt->composite_budget_overflow) {
            /* 150 tuples on gid 2 (under 256) + 150 tuples on gid 3 composite -> aggregate 300 > 256 refused! */
            uint16_t tcnt = 150u;
            buf ser; b_init(&ser);
            b_u8(&ser, 0x87u); b_u8(&ser, 0x87u); /* 8 zero dx, 8 zero dy */
            b_u16(&gdata[2], tcnt);
            b_u16(&gdata[2], (uint16_t)(4u + tcnt * 4u));
            for (uint16_t t = 0; t < tcnt; ++t) {
                b_u16(&gdata[2], (uint16_t)ser.len); b_u16(&gdata[2], 0u);
            }
            for (uint16_t t = 0; t < tcnt; ++t) b_bytes(&gdata[2], ser.data, ser.len);
            b_free(&ser);
        } else if (opt->bad_pt_index_gvar) {
            /* Private point index 12 >= total_pts (8) -> must be refused. */
            buf ser; b_init(&ser);
            b_u8(&ser, 1u); b_u8(&ser, 0u); b_u8(&ser, 12u);
            b_u8(&ser, 0u); b_i8(&ser, 10);
            b_u8(&ser, 0u); b_i8(&ser, 0);
            b_u16(&gdata[2], 1u); b_u16(&gdata[2], 8u);
            b_u16(&gdata[2], (uint16_t)ser.len); b_u16(&gdata[2], 0x2000u);
            b_bytes(&gdata[2], ser.data, ser.len);
            b_free(&ser);
        } else if (opt->repeated_pt_gvar) {
            /* Repeated point 0 via zero increment: pts=[0, 0] with dx=[+15, +25] -> cumulative +40 on all contour pts via IUP. */
            buf ser; b_init(&ser);
            b_u8(&ser, 2u); b_u8(&ser, 1u); b_u8(&ser, 0u); b_u8(&ser, 0u);
            b_u8(&ser, 1u); b_i8(&ser, 15); b_i8(&ser, 25);
            b_u8(&ser, 0x81u); /* 2 zero dy */
            b_u16(&gdata[2], 1u); b_u16(&gdata[2], 8u);
            b_u16(&gdata[2], (uint16_t)ser.len); b_u16(&gdata[2], 0x2000u);
            b_bytes(&gdata[2], ser.data, ser.len);
            b_free(&ser);
        } else if (opt->iup_equal_ref_diff_delta) {
            /* Touch p0=(100,0) with dx=+20 and p3=(100,700) with dx=+60 (same orig X=100, different dx).
               Untouched p1=(500,0) and p2=(500,700) between p0 and p3 MUST get IUP dx=0 per OpenType gvar spec! */
            buf ser; b_init(&ser);
            b_u8(&ser, 2u); b_u8(&ser, 1u); b_u8(&ser, 0u); b_u8(&ser, 3u);
            b_u8(&ser, 1u); b_i8(&ser, 20); b_i8(&ser, 60);
            b_u8(&ser, 0x81u);
            b_u16(&gdata[2], 1u); b_u16(&gdata[2], 8u);
            b_u16(&gdata[2], (uint16_t)ser.len); b_u16(&gdata[2], 0x2000u);
            b_bytes(&gdata[2], ser.data, ser.len);
            b_free(&ser);
        } else if (opt->shared_pts_gvar) {
            /* Shared packed point numbers (0x8000): pts=[0, 2, 4, 5] shared across 1 tuple with dx=[-20, +80, -10, +90]. */
            buf shpts, ser0; b_init(&shpts); b_init(&ser0);
            b_u8(&shpts, 4u); b_u8(&shpts, 3u); b_u8(&shpts, 0u); b_u8(&shpts, 2u); b_u8(&shpts, 2u); b_u8(&shpts, 1u);
            b_u8(&ser0, 3u); b_i8(&ser0, -20); b_i8(&ser0, 80); b_i8(&ser0, -10); b_i8(&ser0, 90);
            b_u8(&ser0, 3u); b_i8(&ser0, 0); b_i8(&ser0, 40); b_i8(&ser0, 0); b_i8(&ser0, 0);
            b_u16(&gdata[2], 0x8001u); /* SHARED_POINT_NUMBERS | 1 tuple */
            b_u16(&gdata[2], 8u);
            b_u16(&gdata[2], (uint16_t)ser0.len); b_u16(&gdata[2], 0u); /* uses shared pts */
            b_bytes(&gdata[2], shpts.data, shpts.len);
            b_bytes(&gdata[2], ser0.data, ser0.len);
            b_free(&shpts); b_free(&ser0);
        } else {
            buf ser0, ser1; b_init(&ser0); b_init(&ser1);
            /* Tuple 0 private points: count=4, run of 4 bytes: deltas [0, +2, +2, +1] -> pts [0, 2, 4, 5] */
            b_u8(&ser0, 4u); b_u8(&ser0, 3u); b_u8(&ser0, 0u); b_u8(&ser0, 2u); b_u8(&ser0, 2u); b_u8(&ser0, 1u);
            /* Tuple 0 dx for [p0, p2, p4, p5]: [-20, +80, -10, +90] */
            b_u8(&ser0, 3u); b_i8(&ser0, -20); b_i8(&ser0, 80); b_i8(&ser0, -10); b_i8(&ser0, 90);
            /* Tuple 0 dy for [p0, p2, p4, p5]: [0, +40, 0, 0] */
            b_u8(&ser0, 3u); b_i8(&ser0, 0); b_i8(&ser0, 40); b_i8(&ser0, 0); b_i8(&ser0, 0);

            /* Tuple 1 all 8 points: dx=[0, +20, +20, 0, 0, +20, 0, 0], dy=all 0 */
            b_u8(&ser1, 7u);
            b_i8(&ser1, 0); b_i8(&ser1, 20); b_i8(&ser1, 20); b_i8(&ser1, 0);
            b_i8(&ser1, 0); b_i8(&ser1, 20); b_i8(&ser1, 0); b_i8(&ser1, 0);
            b_u8(&ser1, 0x87u); /* 8 zero dy */

            uint16_t hdr1_sz = (uint16_t)(4u + naxes * 6u);
            uint16_t data_off = (uint16_t)(4u + 4u + hdr1_sz);
            b_u16(&gdata[2], 2u);
            b_u16(&gdata[2], data_off);
            /* Tuple 0 header: shared tuple 0 + PRIVATE_POINT_NUMBERS (0x2000) */
            b_u16(&gdata[2], (uint16_t)ser0.len);
            b_u16(&gdata[2], 0x2000u);
            /* Tuple 1 header: EMBEDDED_PEAK (0x8000) | INTERMEDIATE (0x4000) */
            b_u16(&gdata[2], (uint16_t)ser1.len);
            b_u16(&gdata[2], 0xC000u);
            /* peak = (0.5, 0), start = (0, 0), end = (1.0, 0) */
            b_i16(&gdata[2], 8192); if (naxes > 1) b_i16(&gdata[2], 0);
            b_i16(&gdata[2], 0);    if (naxes > 1) b_i16(&gdata[2], 0);
            b_i16(&gdata[2], 16384); if (naxes > 1) b_i16(&gdata[2], 0);
            b_bytes(&gdata[2], ser0.data, ser0.len);
            b_bytes(&gdata[2], ser1.data, ser1.len);
            b_free(&ser0); b_free(&ser1);
        }

        /* gid 3 ('B', composite with 1 component + 4 phantoms = 5 pts): */
        if (opt->composite_budget_overflow) {
            uint16_t tcnt = 150u;
            buf ser; b_init(&ser);
            b_u8(&ser, 0x84u); b_u8(&ser, 0x84u); /* 5 zero dx, 5 zero dy */
            b_u16(&gdata[3], tcnt);
            b_u16(&gdata[3], (uint16_t)(4u + tcnt * 4u));
            for (uint16_t t = 0; t < tcnt; ++t) {
                b_u16(&gdata[3], (uint16_t)ser.len); b_u16(&gdata[3], 0u);
            }
            for (uint16_t t = 0; t < tcnt; ++t) b_bytes(&gdata[3], ser.data, ser.len);
            b_free(&ser);
        } else {
            buf ser; b_init(&ser);
            b_u8(&ser, 4u); b_i8(&ser, 30); b_i8(&ser, 0); b_i8(&ser, 100); b_i8(&ser, 0); b_i8(&ser, 0);
            b_u8(&ser, 4u); b_i8(&ser, 15); b_i8(&ser, 0); b_i8(&ser, 0); b_i8(&ser, 0); b_i8(&ser, 0);
            b_u16(&gdata[3], 1u);
            b_u16(&gdata[3], 8u);
            b_u16(&gdata[3], (uint16_t)ser.len);
            b_u16(&gdata[3], 0u);
            b_bytes(&gdata[3], ser.data, ser.len);
            b_free(&ser);
        }

        /* Assemble gvar table (flags=1 -> uint32 offsets). */
        buf b; b_init(&b);
        uint32_t offs_sz = 6u * 4u;
        uint32_t shared_off = 20u + offs_sz;
        uint32_t shared_sz = 2u * naxes * 2u; /* 2 shared tuples: (1,0) and (0,1) */
        uint32_t data_arr_off = shared_off + shared_sz;
        b_u16(&b, 1u); b_u16(&b, 0u); b_u16(&b, naxes); b_u16(&b, 2u);
        b_u32(&b, shared_off); b_u16(&b, 5u); b_u16(&b, 1u); b_u32(&b, data_arr_off);
        uint32_t cur = 0u;
        for (int i = 0; i < 5; ++i) {
            b_u32(&b, cur);
            cur += (uint32_t)gdata[i].len;
        }
        b_u32(&b, cur);
        /* Shared tuple 0: wght=+1.0, opsz=0 */
        b_i16(&b, 16384); if (naxes > 1) b_i16(&b, 0);
        /* Shared tuple 1: wght=0, opsz=+1.0 */
        b_i16(&b, 0);     if (naxes > 1) b_i16(&b, 16384);
        for (int i = 0; i < 5; ++i) {
            b_bytes(&b, gdata[i].data, gdata[i].len);
            b_free(&gdata[i]);
        }
        tbls[nt++] = (sfnt_table){ 0x67766172u, b }; /* 'gvar' */
    }

    /* HVAR */
    if (opt->include_fvar && opt->hvar_mode > 0) {
        buf b; b_init(&b);
        if (opt->hvar_mode == 5) {
            /* Truncated HVAR (only 12 bytes) */
            b_u16(&b, 1u); b_u16(&b, 0u); b_u32(&b, 20u); b_u32(&b, 0u);
        } else {
            /* ItemVariationStore with 2 regions (if opsz) or 1 region:
               Region 0: wght (0, 1, 1), opsz (0, 0, 0)
               Region 1: wght (0, 0, 0), opsz (0, 1, 1)
               ItemVariationData[0]: 5 items (one per glyph), wordDeltaCount = reg_cnt (int16 deltas)
                 item 0: wght +0,    opsz +0
                 item 1: wght +60,   opsz +20
                 item 2: wght +100,  opsz +50
                 item 3: wght +120,  opsz -40
                 item 4: wght +200 (or -70000 via long_words for underflow / +200 for overflow), opsz -100
               ItemVariationData[1] (for LSB mapping in mode 1): 5 items, item 2: wght -10, item 4: wght -200 */
            uint16_t reg_cnt = opt->include_opsz ? 2u : 1u;
            buf ivs; b_init(&ivs);
            uint32_t reg_list_off = 8u + 2u * 4u; /* 16 */
            uint32_t reg_list_sz = 4u + (uint32_t)reg_cnt * (uint32_t)naxes * 6u;
            uint32_t ivd0_off = reg_list_off + reg_list_sz;

            buf ivd0, ivd1; b_init(&ivd0); b_init(&ivd1);
            if (opt->hvar_mode == 4) {
                /* LONG_WORDS (0x8000 | reg_cnt): int32 deltas to test positive overflow (>65535) and negative underflow (<0). */
                b_u16(&ivd0, 5u); b_u16(&ivd0, (uint16_t)(0x8000u | reg_cnt)); b_u16(&ivd0, reg_cnt);
                for (uint16_t r = 0; r < reg_cnt; ++r) b_u16(&ivd0, r);
                int32_t d_w[5] = { 0, -50000, 100, 120, 50000 }; /* gid 1 underflows to 0, gid 4 overflows to 65535 */
                int32_t d_o[5] = { 0, 0, 50, -40, 0 };
                for (int i = 0; i < 5; ++i) {
                    b_i32(&ivd0, d_w[i]);
                    if (reg_cnt > 1) b_i32(&ivd0, d_o[i]);
                }
            } else {
                b_u16(&ivd0, 5u); b_u16(&ivd0, reg_cnt); b_u16(&ivd0, reg_cnt);
                for (uint16_t r = 0; r < reg_cnt; ++r) b_u16(&ivd0, r);
                int16_t d_w[5] = { 0, 60, 100, 120, 200 };
                int16_t d_o[5] = { 0, 20, 50, -40, -100 };
                for (int i = 0; i < 5; ++i) {
                    b_i16(&ivd0, d_w[i]);
                    if (reg_cnt > 1) b_i16(&ivd0, d_o[i]);
                }
            }

            /* ivd1 for LSB deltas */
            b_u16(&ivd1, 5u); b_u16(&ivd1, reg_cnt); b_u16(&ivd1, reg_cnt);
            for (uint16_t r = 0; r < reg_cnt; ++r) b_u16(&ivd1, r);
            int16_t l_w[5] = { 0, 0, -10, -20, -200 }; /* gid 4 lsb -32750 - 200 -> clamped to -32768 */
            int16_t l_o[5] = { 0, 0, 0, 0, 0 };
            for (int i = 0; i < 5; ++i) {
                b_i16(&ivd1, l_w[i]);
                if (reg_cnt > 1) b_i16(&ivd1, l_o[i]);
            }

            uint32_t ivd1_off = ivd0_off + (uint32_t)ivd0.len;
            b_u16(&ivs, 1u); b_u32(&ivs, reg_list_off); b_u16(&ivs, 2u);
            b_u32(&ivs, ivd0_off); b_u32(&ivs, ivd1_off);
            /* VariationRegionList (mode 6 writes mismatched axisCount = 0 to test refusal) */
            b_u16(&ivs, (opt->hvar_mode == 6) ? 0u : naxes); b_u16(&ivs, reg_cnt);
            /* Region 0: wght [0, 1, 1] */
            b_i16(&ivs, 0); b_i16(&ivs, 16384); b_i16(&ivs, 16384);
            if (naxes > 1) { b_i16(&ivs, 0); b_i16(&ivs, 0); b_i16(&ivs, 0); }
            /* Region 1: opsz [0, 1, 1] */
            if (reg_cnt > 1) {
                b_i16(&ivs, 0); b_i16(&ivs, 0); b_i16(&ivs, 0);
                b_i16(&ivs, 0); b_i16(&ivs, 16384); b_i16(&ivs, 16384);
            }
            b_bytes(&ivs, ivd0.data, ivd0.len);
            b_bytes(&ivs, ivd1.data, ivd1.len);
            b_free(&ivd0); b_free(&ivd1);

            buf adv_map, lsb_map; b_init(&adv_map); b_init(&lsb_map);
            uint32_t adv_map_off = 0u, lsb_map_off = 0u;
            if (opt->hvar_mode == 1 || opt->hvar_mode == 4) {
                /* Format 0 DeltaSetIndexMap: inner_bits=4 (0x03), entry_size=1 (0x00) */
                adv_map_off = 20u + (uint32_t)ivs.len;
                b_u8(&adv_map, 0u); b_u8(&adv_map, 0x03u); b_u16(&adv_map, 5u);
                for (uint8_t i = 0; i < 5u; ++i) b_u8(&adv_map, i); /* outer=0, inner=i */

                lsb_map_off = adv_map_off + (uint32_t)adv_map.len;
                b_u8(&lsb_map, 0u); b_u8(&lsb_map, 0x03u); b_u16(&lsb_map, 5u);
                for (uint8_t i = 0; i < 5u; ++i) b_u8(&lsb_map, (uint8_t)((1u << 4) | i)); /* outer=1, inner=i */
            } else if (opt->hvar_mode == 2) {
                /* Format 1 DeltaSetIndexMap: inner_bits=8 (0x07), entry_size=2 (0x10) */
                adv_map_off = 20u + (uint32_t)ivs.len;
                b_u8(&adv_map, 1u); b_u8(&adv_map, 0x17u); b_u32(&adv_map, 5u);
                for (uint16_t i = 0; i < 5u; ++i) b_u16(&adv_map, i);
            }
            /* mode 3: direct indexing (adv_map_off == 0, lsb_map_off == 0) */

            b_u16(&b, 1u); b_u16(&b, 0u);
            b_u32(&b, 20u); b_u32(&b, adv_map_off); b_u32(&b, lsb_map_off); b_u32(&b, 0u);
            b_bytes(&b, ivs.data, ivs.len);
            b_bytes(&b, adv_map.data, adv_map.len);
            b_bytes(&b, lsb_map.data, lsb_map.len);
            b_free(&ivs); b_free(&adv_map); b_free(&lsb_map);
        }
        tbls[nt++] = (sfnt_table){ 0x48564152u, b }; /* 'HVAR' */
    }

    build_sfnt(out, tbls, nt);
    for (size_t i = 0; i < nt; ++i) b_free(&tbls[i].data);
}

static int run_self_tests(void) {
    /* 1. Full variable font (fvar + avar + gvar + HVAR Format 0). */
    buf fb; b_init(&fb);
    synth_opts opt = { .include_fvar = true, .include_opsz = true, .include_avar = true,
                       .bad_avar = false, .include_gvar = true, .over_budget_gvar = false, .hvar_mode = 1 };
    build_synthetic_var_font(&fb, &opt);

    im_font f;
    CHECK(im_font_init(&f, fb.data, fb.len), "init synthetic var font");
    CHECK(im_font_axis_count(&f) == 2u, "axis count == 2");
    uint64_t base_id = f.face_id;
    CHECK(base_id == f.base_face_id && base_id != 0u, "base_face_id set");

    im_font_axis ax;
    CHECK(im_font_get_axis(&f, 0u, &ax) && ax.tag == IM_FONT_AXIS_WGHT &&
          ax.min_value == 100 * IM_ONE && ax.default_value == 400 * IM_ONE && ax.max_value == 900 * IM_ONE,
          "get axis 0 wght");
    CHECK(im_font_get_axis(&f, 1u, &ax) && ax.tag == IM_FONT_AXIS_OPSZ, "get axis 1 opsz");
    ax.tag = 0xDEADBEEFu;
    CHECK(!im_font_get_axis(&f, 2u, &ax) && ax.tag == 0u, "invalid axis index returns false and zeroes out");

    /* Default metrics (gid 2 'A'). */
    im_glyph_metrics gm_def;
    CHECK(im_font_glyph_metrics(&f, 2u, &gm_def), "default glyph 2 metrics");
    CHECK(gm_def.advance_width == 600u && gm_def.left_side_bearing == 100 &&
          gm_def.x_min == 100 && gm_def.x_max == 500 && gm_def.y_max == 700, "default glyph 2 values");

    /* Set wght=650 (linear norm 0.5 -> avar maps to 0.75 = 12288!) + duplicate tag last-write-wins + unknown tag. */
    im_font_axis_value req_avar[3] = {
        { IM_FONT_AXIS_WGHT, 100 * IM_ONE },
        { 0x5A5A5A5Au, 123 * IM_ONE }, /* unknown tag ignored */
        { IM_FONT_AXIS_WGHT, 650 * IM_ONE }, /* last-write-wins */
    };
    CHECK(im_font_set_variations(&f, req_avar, 3u), "set wght=650 with avar");
    CHECK(f.var_active && f.var_coords[0] == 12288 && f.var_coords[1] == 0, "avar maps 0.5 -> 0.75 (12288)");
    CHECK(f.face_id != base_id, "face_id changes when variation active");

    /* Set wght=999999 (clamped to 900 -> norm 16384). */
    im_font_axis_value req_max[1] = { { IM_FONT_AXIS_WGHT, INT32_MAX } };
    CHECK(im_font_set_variations(&f, req_max, 1u), "set wght=INT32_MAX clamps to 900");
    CHECK(f.var_coords[0] == 16384 && f.var_design_coords[0] == 900 * IM_ONE, "clamped to max");
    uint64_t bold_id = f.face_id;

    /* Verify HVAR advance + LSB + varied gvar IUP bbox for gid 2 at wght=900:
       p0: (100-20, 0)=(80, 0), p1: (500+80, 0)=(580, 0), p2: (500+80, 700+40)=(580, 740), p3: (100-20, 700+40)=(80, 740). */
    im_glyph_metrics gm_bold;
    CHECK(im_font_glyph_metrics(&f, 2u, &gm_bold), "bold glyph 2 metrics");
    CHECK(gm_bold.advance_width == 700u, "HVAR fmt0 adv 600 + 100 == 700");
    CHECK(gm_bold.left_side_bearing == 90, "HVAR fmt0 lsb 100 - 10 == 90");
    CHECK(gm_bold.x_min == 80 && gm_bold.x_max == 580 && gm_bold.y_min == 0 && gm_bold.y_max == 740,
          "gvar IUP varied bbox (80..580, 0..740)");

    /* Verify composite glyph 3 ('B') at wght=900:
       component gid 2 shifted by base (50,0) + gvar (+30,+15) = (+80,+15) -> x: 160..660, y: 15..755. */
    im_glyph_metrics gm_comp;
    CHECK(im_font_glyph_metrics(&f, 3u, &gm_comp), "bold composite glyph 3 metrics");
    CHECK(gm_comp.advance_width == 770u, "HVAR fmt0 composite adv 650 + 120 == 770");
    CHECK(gm_comp.x_min == 160 && gm_comp.x_max == 660 && gm_comp.y_min == 15 && gm_comp.y_max == 755,
          "gvar composite translation delta applied");

    /* Verify empty glyph 1 (' ') advance variation via HVAR: 300 + 60 = 360. */
    im_glyph_metrics gm_sp;
    CHECK(im_font_glyph_metrics(&f, 1u, &gm_sp), "bold space metrics");
    CHECK(gm_sp.is_empty && gm_sp.advance_width == 360u, "empty glyph HVAR advance variation");

    /* Optical size preserves active wght=900 and sets opsz = 40 * 3/4 = 30 pt! */
    CHECK(im_font_set_optical_size(&f, 40 * IM_ONE), "set optical size 40 DIP");
    CHECK(f.var_design_coords[0] == 900 * IM_ONE && f.var_design_coords[1] == 30 * IM_ONE,
          "optical size preserves wght and converts 40 DIP -> 30 pt");
    CHECK(f.var_opsz_explicit, "var_opsz_explicit set");
    CHECK(f.face_id != bold_id && f.face_id != base_id, "opsz changes face_id");

    /* A -> B -> A bit-identical restoration + unknown-only active-instance replacement semantics. */
    CHECK(im_font_reset_variations(&f), "reset variations");
    CHECK(!f.var_active && !f.var_opsz_explicit && f.face_id == base_id, "reset restores base_face_id");
    CHECK(im_font_set_variations(&f, req_max, 1u) && f.face_id == bold_id, "A->B->A bit-identical face_id");
    im_font_axis_value req_unknown[1] = { { 0x5A5A5A5Au, 100 * IM_ONE } };
    CHECK(im_font_set_variations(&f, req_unknown, 1u) && !f.var_active && f.face_id == base_id,
          "unknown-only set_variations replaces active state with defaults");
    CHECK(im_font_reset_variations(&f) && f.face_id == base_id, "reset again");

    /* 2. Intermediate tuple + no-avar test + gvar phantom fallback (no HVAR). */
    buf fb_nohvar; b_init(&fb_nohvar);
    synth_opts opt_nohvar = { .include_fvar = true, .include_opsz = false, .include_avar = false,
                              .bad_avar = false, .include_gvar = true, .over_budget_gvar = false, .hvar_mode = 0 };
    build_synthetic_var_font(&fb_nohvar, &opt_nohvar);
    im_font f_nh;
    CHECK(im_font_init(&f_nh, fb_nohvar.data, fb_nohvar.len), "init no-HVAR var font");
    /* Non-opsz font: im_font_set_optical_size returns false without mutating state. */
    uint64_t nh_id = f_nh.face_id;
    CHECK(!im_font_set_optical_size(&f_nh, 20 * IM_ONE) && f_nh.face_id == nh_id && !f_nh.var_active,
          "set_optical_size returns false on non-opsz font without mutation");
    /* At wght=650 (norm=0.5): tuple 0 scalar=0.5 (p0_dx=-10, p2_dx=+40, p4_dx=-5, p5_dx=+45),
       tuple 1 (intermediate peak=0.5) scalar=1.0 (p1_dx=+20, p2_dx=+20, p5_dx=+20) ->
       total x_min = 100-10 = 90, x_max = 500+40+20 = 560, adv_delta = (45+20)-(-5) = +70 -> adv = 670,
       phantom0_x = (100 - 100) + (-5) = -5 -> LSB = varied_x_min - phantom0_x = 90 - (-5) = 95! */
    im_font_axis_value mid_w[1] = { { IM_FONT_AXIS_WGHT, 650 * IM_ONE } };
    CHECK(im_font_set_variations(&f_nh, mid_w, 1u), "set wght=650 on no-HVAR font");
    im_glyph_metrics gm_mid;
    CHECK(im_font_glyph_metrics(&f_nh, 2u, &gm_mid), "no-HVAR intermediate metrics");
    CHECK(gm_mid.advance_width == 670u && gm_mid.left_side_bearing == 95 && gm_mid.x_max == 560,
          "gvar phantom fallback + intermediate tuple exact");
    /* At wght=900: varied_x_min=80, orig_phantom0_x=0, phantom0_dx=-10 -> LSB = 80 - (-10) = 90. */
    CHECK(im_font_set_variations(&f_nh, req_max, 1u), "set wght=900 on no-HVAR font");
    CHECK(im_font_glyph_metrics(&f_nh, 2u, &gm_mid) && gm_mid.left_side_bearing == 90,
          "no-HVAR phantom LSB = varied_x_min - varied_phantom0_x");
    /* Empty glyph 1 phantom fallback at wght=900: adv 300 + 60 = 360. */
    CHECK(im_font_glyph_metrics(&f_nh, 1u, &gm_sp) && gm_sp.is_empty && gm_sp.advance_width == 360u,
          "empty glyph gvar phantom fallback");
    b_free(&fb_nohvar);

    /* 3. HVAR Format 1, Direct indexing, and Overflow/Underflow clamping. */
    for (int mode = 2; mode <= 4; ++mode) {
        buf fm; b_init(&fm);
        synth_opts om = { .include_fvar = true, .include_opsz = true, .include_avar = false,
                          .bad_avar = false, .include_gvar = true, .over_budget_gvar = false, .hvar_mode = mode };
        build_synthetic_var_font(&fm, &om);
        im_font f2;
        CHECK(im_font_init(&f2, fm.data, fm.len), "init HVAR mode font");
        CHECK(im_font_set_variations(&f2, req_max, 1u), "set wght=900 HVAR mode");
        im_glyph_metrics gm;
        CHECK(im_font_glyph_metrics(&f2, 2u, &gm) && gm.advance_width == 700u, "HVAR mode gid 2 adv == 700");
        if (mode == 4) {
            CHECK(im_font_glyph_metrics(&f2, 1u, &gm) && gm.advance_width == 0u, "negative advance clamped to 0");
            CHECK(im_font_glyph_metrics(&f2, 4u, &gm) && gm.advance_width == 65535u && gm.left_side_bearing == INT16_MIN,
                  "positive advance clamped to UINT16_MAX and LSB clamped to INT16_MIN");
        }
        b_free(&fm);
    }

    /* 4. Glyph cache + im_glyph_cache_draw_axes pixel parity vs uncached & weight separation. */
    {
        uint32_t px_a[64 * 64], px_b[64 * 64], px_c[64 * 64];
        memset(px_a, 0, sizeof(px_a)); memset(px_b, 0, sizeof(px_b)); memset(px_c, 0, sizeof(px_c));
        im_surface sa = { .pixels = px_a, .width = 64, .height = 64, .stride = 64, .scale = IM_ONE };
        im_surface sb = { .pixels = px_b, .width = 64, .height = 64, .stride = 64, .scale = IM_ONE };
        im_surface sc = { .pixels = px_c, .width = 64, .height = 64, .stride = 64, .scale = IM_ONE };

        im_glyph_cache cache;
        CHECK(im_glyph_cache_init(&cache, T_ALLOC, 64u * 1024u), "init glyph cache");
        im_glyph_axis ax_reg[1] = { { IM_FONT_AXIS_WGHT, 400 * IM_ONE } };
        im_glyph_axis ax_bld[1] = { { IM_FONT_AXIS_WGHT, 900 * IM_ONE } };
        /* Draw default (400) and bold (900) through im_glyph_cache_draw_axes on unchanged default f. */
        CHECK(im_glyph_cache_draw_axes(&cache, &sa, T_ALLOC, &f, ax_reg, 1u, 2u, 4 * IM_ONE, 48 * IM_ONE, 40 * IM_ONE, 0xFFFFFFFFu),
              "draw_axes wght=400");
        CHECK(im_glyph_cache_draw_axes(&cache, &sb, T_ALLOC, &f, ax_bld, 1u, 2u, 4 * IM_ONE, 48 * IM_ONE, 40 * IM_ONE, 0xFFFFFFFFu),
              "draw_axes wght=900");
        /* Compare against uncached draw of bold im_font. */
        im_font f_bld = f;
        CHECK(im_font_set_variations(&f_bld, req_max, 1u), "set f_bld wght=900");
        CHECK(im_font_draw_glyph(&sc, T_ALLOC, &f_bld, 2u, 4 * IM_ONE, 48 * IM_ONE, 40 * IM_ONE, 0xFFFFFFFFu),
              "uncached bold draw");
        CHECK(memcmp(px_b, px_c, sizeof(px_b)) == 0, "draw_axes wght=900 matches uncached bold pixels exactly");
        CHECK(memcmp(px_a, px_b, sizeof(px_a)) != 0, "draw_axes wght=400 and wght=900 produce distinct pixels");
        im_glyph_cache_destroy(&cache);

        /* Oversized cache bypass (cache holds bucket table + entry metadata, too small for 40px coverage bitmap):
           must still draw bold pixels via use_font, never default font! */
        uint32_t px_ov[64 * 64];
        memset(px_ov, 0, sizeof(px_ov));
        im_surface sov = { .pixels = px_ov, .width = 64, .height = 64, .stride = 64, .scale = IM_ONE };
        im_glyph_cache tiny_cache;
        CHECK(im_glyph_cache_init(&tiny_cache, T_ALLOC, 1024u), "init tiny glyph cache for oversized bypass");
        CHECK(im_glyph_cache_draw_axes(&tiny_cache, &sov, T_ALLOC, &f, ax_bld, 1u, 2u, 4 * IM_ONE, 48 * IM_ONE, 40 * IM_ONE, 0xFFFFFFFFu),
              "oversized draw_axes wght=900");
        im_glyph_cache_stats st_ov;
        im_glyph_cache_get_stats(&tiny_cache, &st_ov);
        CHECK(st_ov.bypasses == 1u, "oversized draw triggered bypass");
        CHECK(memcmp(px_ov, px_c, sizeof(px_ov)) == 0, "oversized cache bypass renders exact bold pixels");
        im_glyph_cache_destroy(&tiny_cache);
    }

    /* 5. im_fontset_open_exact + single multi-run im_paragraph_build/draw mixed sizes sharing const im_font *. */
    {
        im_fontset fs;
        im_fontset_init(&fs, T_ALLOC);
        CHECK(im_fontset_add_memory(&fs, fb.data, fb.len, 1u) == 1u, "add SynthVar to fontset");
        im_font f_open;
        CHECK(im_fontset_open_exact(&fs, "SynthVar", 900u, IM_FONT_STRETCH_NORMAL, IM_FONT_SLOPE_NORMAL, &f_open, NULL),
              "fontset open_exact weight 900");
        CHECK(f_open.var_active && f_open.var_design_coords[0] == 900 * IM_ONE, "fontset auto-applied wght=900");
        im_fontset_destroy(&fs);

        /* Single multi-run paragraph with 12 DIP run and 40 DIP run sharing one const im_font *. */
        CHECK(!f.var_active && !f.var_opsz_explicit, "shared f starts at default");
        im_para_run runs[2];
        memset(runs, 0, sizeof(runs));
        runs[0].byte_start = 0u; runs[0].byte_end = 1u; runs[0].font = &f; runs[0].font_size = 12 * IM_ONE; runs[0].color = 0xFFFFFFFFu;
        runs[1].byte_start = 1u; runs[1].byte_end = 2u; runs[1].font = &f; runs[1].font_size = 40 * IM_ONE; runs[1].color = 0xFFFFFFFFu;
        im_para_style ps;
        memset(&ps, 0, sizeof(ps));
        im_paragraph para;
        CHECK(im_paragraph_build(&para, T_ALLOC, "AA", 2u, runs, 2u, &ps), "build mixed-size multi-run paragraph");
        CHECK(para.glyph_count == 2u, "2 glyphs in mixed-size paragraph");
        im_fixed w12 = para.glyphs[0].advance;
        im_fixed w40 = para.glyphs[1].advance;
        CHECK((int64_t)w40 * 12 > (int64_t)w12 * 40, "mixed-size paragraph auto-applies opsz per run");
        uint32_t px_p[64 * 64];
        memset(px_p, 0, sizeof(px_p));
        im_surface sp = { .pixels = px_p, .width = 64, .height = 64, .stride = 64, .scale = IM_ONE };
        CHECK(im_paragraph_draw(&sp, T_ALLOC, &para, 2 * IM_ONE, 4 * IM_ONE), "draw mixed-size paragraph");
        im_paragraph_destroy(&para);
        CHECK(!f.var_active && !f.var_opsz_explicit && f.face_id == base_id, "shared const im_font * never mutated");
    }

    /* 6. Malformed variation tables, edge-case OpenType rules, & complexity budget refusal. */
    {
        /* Extreme fvar range [INT32_MIN, 0, INT32_MAX] must normalize without signed overflow under UBSan. */
        buf ext_f; b_init(&ext_f);
        synth_opts o_ext = opt; o_ext.extreme_fvar_range = true; o_ext.include_avar = false;
        build_synthetic_var_font(&ext_f, &o_ext);
        im_font fext;
        CHECK(im_font_init(&fext, ext_f.data, ext_f.len), "init extreme fvar range font");
        im_font_axis_value req_min[1] = { { IM_FONT_AXIS_WGHT, INT32_MIN } };
        CHECK(im_font_set_variations(&fext, req_min, 1u) && fext.var_coords[0] == -16384, "extreme INT32_MIN normalizes to -16384");
        CHECK(im_font_set_variations(&fext, req_max, 1u) && fext.var_coords[0] == 16384, "extreme INT32_MAX normalizes to +16384");
        b_free(&ext_f);

        /* Shared packed point numbers (0x8000) produce exact same varied bbox as private points. */
        buf sh_b; b_init(&sh_b);
        synth_opts o_sh = opt; o_sh.shared_pts_gvar = true;
        build_synthetic_var_font(&sh_b, &o_sh);
        im_font fsh;
        CHECK(im_font_init(&fsh, sh_b.data, sh_b.len) && im_font_set_variations(&fsh, req_max, 1u), "init shared_pts gvar");
        im_glyph_metrics gm_sh;
        CHECK(im_font_glyph_metrics(&fsh, 2u, &gm_sh) && gm_sh.x_min == 80 && gm_sh.x_max == 580 && gm_sh.y_max == 740,
              "shared packed point numbers decode and IUP correctly");
        b_free(&sh_b);

        /* Repeated packed point numbers accumulate deltas (+15 + +25 = +40). */
        buf rep_b; b_init(&rep_b);
        synth_opts o_rep = opt; o_rep.repeated_pt_gvar = true;
        build_synthetic_var_font(&rep_b, &o_rep);
        im_font frep;
        CHECK(im_font_init(&frep, rep_b.data, rep_b.len) && im_font_set_variations(&frep, req_max, 1u), "init repeated_pt gvar");
        im_glyph_metrics gm_rep;
        CHECK(im_font_glyph_metrics(&frep, 2u, &gm_rep) && gm_rep.x_min == 140 && gm_rep.x_max == 540,
              "repeated packed point numbers accumulate cumulatively");
        b_free(&rep_b);

        /* IUP equal reference coordinates with different deltas -> untouched points get 0 delta (x_max stays 500). */
        buf eq_b; b_init(&eq_b);
        synth_opts o_eq = opt; o_eq.iup_equal_ref_diff_delta = true;
        build_synthetic_var_font(&eq_b, &o_eq);
        im_font feq;
        CHECK(im_font_init(&feq, eq_b.data, eq_b.len) && im_font_set_variations(&feq, req_max, 1u), "init iup_equal_ref gvar");
        im_glyph_metrics gm_eq;
        CHECK(im_font_glyph_metrics(&feq, 2u, &gm_eq) && gm_eq.x_min == 120 && gm_eq.x_max == 500,
              "IUP equal reference coords with different deltas give 0 to untouched points");
        b_free(&eq_b);

        /* Out-of-range packed point index (>= total_pts) -> fails closed with cleared path and zeroed metrics. */
        buf bpt_b; b_init(&bpt_b);
        synth_opts o_bpt = opt; o_bpt.bad_pt_index_gvar = true;
        build_synthetic_var_font(&bpt_b, &o_bpt);
        im_font fbpt;
        CHECK(im_font_init(&fbpt, bpt_b.data, bpt_b.len) && im_font_set_variations(&fbpt, req_max, 1u), "init bad_pt_index gvar");
        im_glyph_metrics gm_bpt; gm_bpt.advance_width = 555u;
        CHECK(!im_font_glyph_metrics(&fbpt, 2u, &gm_bpt) && gm_bpt.advance_width == 0u, "out-of-range packed point index refused");
        b_free(&bpt_b);

        /* Non-monotonic avar -> set_variations, fontset_open_exact, and text measure all refuse cleanly. */
        buf bad_av; b_init(&bad_av);
        synth_opts o_av = opt; o_av.bad_avar = true;
        build_synthetic_var_font(&bad_av, &o_av);
        im_font fav;
        CHECK(im_font_init(&fav, bad_av.data, bad_av.len), "init with bad avar");
        uint64_t fav_id = fav.face_id;
        CHECK(!im_font_set_variations(&fav, req_max, 1u), "non-monotonic avar refused");
        CHECK(!fav.var_active && fav.face_id == fav_id, "font unchanged after avar refusal");
        im_text_style st_bad = { .font = &fav, .font_size = 40 * IM_ONE, .color = 0xFFFFFFFFu };
        im_fixed wb = 0;
        CHECK(!im_text_layout_measure(T_ALLOC, "A", 1u, &st_bad, &wb, NULL), "text measure propagates malformed avar failure");
        im_fontset fs_bad;
        im_fontset_init(&fs_bad, T_ALLOC);
        CHECK(im_fontset_add_memory(&fs_bad, bad_av.data, bad_av.len, 1u) == 1u, "add bad avar font to fontset");
        im_font f_bad_open;
        CHECK(!im_fontset_open_exact(&fs_bad, "SynthVar", 700u, IM_FONT_STRETCH_NORMAL, IM_FONT_SLOPE_NORMAL, &f_bad_open, NULL),
              "fontset_open_exact propagates malformed avar failure");
        im_fontset_destroy(&fs_bad);
        b_free(&bad_av);

        /* Truncated HVAR & mismatched HVAR axisCount -> im_font_glyph_metrics fails closed with zeroed metrics. */
        for (int hm = 5; hm <= 6; ++hm) {
            buf bad_hv; b_init(&bad_hv);
            synth_opts o_hv = opt; o_hv.hvar_mode = hm;
            build_synthetic_var_font(&bad_hv, &o_hv);
            im_font fhv;
            CHECK(im_font_init(&fhv, bad_hv.data, bad_hv.len) && im_font_set_variations(&fhv, req_max, 1u),
                  "init with bad HVAR");
            im_glyph_metrics gm_bad;
            gm_bad.advance_width = 999u;
            CHECK(!im_font_glyph_metrics(&fhv, 2u, &gm_bad) && gm_bad.advance_width == 0u,
                  "bad HVAR fails closed with zeroed metrics");
            b_free(&bad_hv);
        }

        /* Over-budget gvar (>256 tuples) & aggregate composite budget overflow (150 + 150 = 300 > 256)
           plus unchanged glyph cache stats on malformed outline refusal. */
        for (int kind = 0; kind < 2; ++kind) {
            buf bad_gv; b_init(&bad_gv);
            synth_opts o_gv = opt;
            if (kind == 0) o_gv.over_budget_gvar = true;
            else o_gv.composite_budget_overflow = true;
            build_synthetic_var_font(&bad_gv, &o_gv);
            im_font fgv;
            CHECK(im_font_init(&fgv, bad_gv.data, bad_gv.len) && im_font_set_variations(&fgv, req_max, 1u),
                  "init with over-budget gvar");
            uint16_t target_gid = (kind == 0) ? 2u : 3u;
            im_path path;
            CHECK(im_path_init(&path, T_ALLOC, IM_FILL_NON_ZERO), "init path");
            CHECK(im_path_move_to(&path, IM_ONE, IM_ONE), "seed path");
            CHECK(!im_font_glyph_outline(&fgv, target_gid, 24 * IM_ONE, &path) && path.count == 0u,
                  "over-budget gvar fails closed and clears out_path");
            im_path_destroy(&path);
            im_glyph_metrics gm_gv;
            gm_gv.advance_width = 777u;
            CHECK(!im_font_glyph_metrics(&fgv, target_gid, &gm_gv) && gm_gv.advance_width == 0u,
                  "over-budget gvar fails closed in metrics with zeroed out");
            /* Zero-capacity cache bypass must NOT increment bypasses or mutate surface when outline fails! */
            uint32_t px_z[16 * 16];
            memset(px_z, 0x55, sizeof(px_z));
            uint32_t px_z_orig[16 * 16];
            memcpy(px_z_orig, px_z, sizeof(px_z));
            im_surface sz = { .pixels = px_z, .width = 16, .height = 16, .stride = 16, .scale = IM_ONE };
            im_glyph_cache zc;
            CHECK(im_glyph_cache_init(&zc, T_ALLOC, 0u), "init zero-cap cache");
            CHECK(!im_glyph_cache_draw(&zc, &sz, T_ALLOC, &fgv, target_gid, 2 * IM_ONE, 12 * IM_ONE, 12 * IM_ONE, 0xFFFFFFFFu),
                  "cache draw refuses over-budget gvar");
            im_glyph_cache_stats zst;
            im_glyph_cache_get_stats(&zc, &zst);
            CHECK(zst.bypasses == 0u && zst.misses == 0u && zst.rasterizations == 0u, "cache stats unchanged on refusal");
            CHECK(memcmp(px_z, px_z_orig, sizeof(px_z)) == 0, "surface unchanged on refusal");
            im_glyph_cache_destroy(&zc);
            b_free(&bad_gv);
        }
    }

    /* 7. Static font sanity (no fvar). */
    {
        buf st; b_init(&st);
        synth_opts o_st = { .include_fvar = false };
        build_synthetic_var_font(&st, &o_st);
        im_font fs;
        CHECK(im_font_init(&fs, st.data, st.len), "init static font");
        CHECK(im_font_axis_count(&fs) == 0u, "static font axis_count == 0");
        CHECK(im_font_set_variations(&fs, req_max, 1u) && !fs.var_active, "static font set_variations no-op");
        CHECK(!im_font_set_optical_size(&fs, 16 * IM_ONE), "static font set_optical_size false");
        b_free(&st);
    }

    b_free(&fb);
    printf("PASS: test_font_variable self-tests\n");
    return 0;
}

static int dump_seed(const char *path) {
    buf fb; b_init(&fb);
    synth_opts opt = { .include_fvar = true, .include_opsz = true, .include_avar = true,
                       .bad_avar = false, .include_gvar = true, .over_budget_gvar = false, .hvar_mode = 1 };
    build_synthetic_var_font(&fb, &opt);
    FILE *fp = fopen(path, "wb");
    if (!fp) { b_free(&fb); return 1; }
    size_t expect = fb.len;
    size_t w = fwrite(fb.data, 1u, expect, fp);
    fclose(fp);
    b_free(&fb);
    return (w == expect) ? 0 : 1;
}

static int probe_font(const char *path, int wght, int opsz_dip, int glyph_count) {
    FILE *fp = fopen(path, "rb");
    if (!fp) { fprintf(stderr, "cannot open %s\n", path); return 1; }
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (sz <= 0) { fclose(fp); return 1; }
    uint8_t *data = (uint8_t *)malloc((size_t)sz);
    if (!data) { fclose(fp); return 1; }
    if (fread(data, 1u, (size_t)sz, fp) != (size_t)sz) { free(data); fclose(fp); return 1; }
    fclose(fp);

    im_font f;
    if (!im_font_init(&f, data, (size_t)sz)) { fprintf(stderr, "im_font_init failed\n"); free(data); return 1; }
    uint16_t naxes = im_font_axis_count(&f);
    printf("UPEM %u NUM_GLYPHS %u AXES %u\n", f.metrics.units_per_em, f.metrics.num_glyphs, naxes);
    for (uint16_t i = 0; i < naxes; ++i) {
        im_font_axis ax;
        if (im_font_get_axis(&f, i, &ax)) {
            printf("AXIS %c%c%c%c %d %d %d\n",
                   (char)(ax.tag >> 24), (char)(ax.tag >> 16), (char)(ax.tag >> 8), (char)ax.tag,
                   ax.min_value, ax.default_value, ax.max_value);
        }
    }

    if (wght > 0) {
        im_font_axis_value req[1] = { { IM_FONT_AXIS_WGHT, (im_fixed)(wght * IM_ONE) } };
        if (!im_font_set_variations(&f, req, 1u)) { fprintf(stderr, "set_variations failed\n"); free(data); return 1; }
    }
    if (opsz_dip > 0) {
        if (!im_font_set_optical_size(&f, (im_fixed)(opsz_dip * IM_ONE))) {
            fprintf(stderr, "set_optical_size failed\n");
            free(data);
            return 1;
        }
    }

    int limit = glyph_count;
    if (limit > (int)f.metrics.num_glyphs) limit = (int)f.metrics.num_glyphs;
    for (int g = 0; g < limit; ++g) {
        im_glyph_metrics gm;
        if (!im_font_glyph_metrics(&f, (uint16_t)g, &gm)) {
            fprintf(stderr, "metrics failed for gid %d\n", g);
            free(data);
            return 1;
        }
        printf("ADV %d %u\n", g, gm.advance_width);
    }

    /* Dump design-unit outlines (size_px = units_per_em * IM_ONE) for representative glyphs. */
    const uint32_t cps[] = { 'A', 'B', 'S', 'g', 'e', 'W', '0', '8', '@', 0x00C1u, 0x00E9u };
    im_path p;
    if (!im_path_init(&p, T_ALLOC, IM_FILL_NON_ZERO)) { free(data); return 1; }
    im_fixed em_size = (im_fixed)((int32_t)f.metrics.units_per_em * IM_ONE);
    for (size_t i = 0; i < sizeof(cps) / sizeof(cps[0]); ++i) {
        uint16_t gid = im_font_glyph_index(&f, cps[i]);
        if (gid == 0u) continue;
        if (!im_font_glyph_outline(&f, gid, em_size, &p)) {
            fprintf(stderr, "outline failed for cp 0x%X gid %u\n", cps[i], gid);
            im_path_destroy(&p);
            free(data);
            return 1;
        }
        printf("OUTLINE %u %u\n", gid, p.count);
        for (uint32_t s = 0; s < p.count; ++s) {
            const im_path_seg *seg = &p.segs[s];
            if (seg->cmd == IM_PATH_MOVE) {
                printf("M %d %d\n", seg->x1, seg->y1);
            } else if (seg->cmd == IM_PATH_LINE) {
                printf("L %d %d\n", seg->x1, seg->y1);
            } else if (seg->cmd == IM_PATH_QUAD) {
                printf("Q %d %d %d %d\n", seg->x1, seg->y1, seg->x2, seg->y2);
            } else if (seg->cmd == IM_PATH_CLOSE) {
                printf("Z\n");
            }
        }
    }
    im_path_destroy(&p);
    free(data);
    return 0;
}

int main(int argc, char **argv) {
    if (argc == 3 && strcmp(argv[1], "--dump-seed") == 0) {
        return dump_seed(argv[2]);
    }
    if (argc == 6 && strcmp(argv[1], "--probe-font") == 0) {
        return probe_font(argv[2], atoi(argv[3]), atoi(argv[4]), atoi(argv[5]));
    }
    return run_self_tests();
}
