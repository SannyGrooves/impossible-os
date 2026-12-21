/* Comprehensive synthetic & integration test suite for ui/gpos.c (D01 T02 s11). */
#include <assert.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "font.h"
#include "gpos.h"
#include "gsub.h"
#include "paragraph.h"
#include "text.h"

/* ---- Tracked allocator with optional OOM injection ---- */

typedef struct track_alloc {
    int64_t live;
    int64_t fail_at; /* <= 0 disables */
    int64_t calls;
} track_alloc;

static void *t_alloc(void *ctx, size_t n) {
    track_alloc *a = (track_alloc *)ctx;
    a->calls++;
    if (a->fail_at > 0 && a->calls == a->fail_at) return NULL;
    void *p = malloc(n ? n : 1u);
    if (p) a->live++;
    return p;
}

static void *t_realloc(void *ctx, void *p, size_t old_n, size_t new_n) {
    (void)old_n;
    track_alloc *a = (track_alloc *)ctx;
    a->calls++;
    if (a->fail_at > 0 && a->calls == a->fail_at) return NULL;
    void *q = realloc(p, new_n ? new_n : 1u);
    if (q && !p) a->live++;
    return q;
}

static void t_free(void *ctx, void *p, size_t old_n) {
    (void)old_n;
    if (!p) return;
    track_alloc *a = (track_alloc *)ctx;
    a->live--;
    free(p);
}

static im_allocator make_alloc(track_alloc *ta) {
    im_allocator al = { t_alloc, t_realloc, t_free, ta };
    return al;
}

/* ---- Big-endian byte writer ---- */

typedef struct buf_w {
    uint8_t *data;
    size_t len;
    size_t cap;
} buf_w;

static void bw_reserve(buf_w *b, size_t add) {
    if (b->len + add <= b->cap) return;
    size_t nc = b->cap ? b->cap * 2u : 256u;
    while (nc < b->len + add) nc *= 2u;
    b->data = (uint8_t *)realloc(b->data, nc);
    assert(b->data != NULL);
    b->cap = nc;
}

static void bw_u8(buf_w *b, uint8_t v) { bw_reserve(b, 1u); b->data[b->len++] = v; }
static void bw_u16(buf_w *b, uint16_t v) { bw_u8(b, (uint8_t)(v >> 8)); bw_u8(b, (uint8_t)v); }
static void bw_i16(buf_w *b, int16_t v) { bw_u16(b, (uint16_t)v); }
static void bw_u32(buf_w *b, uint32_t v) { bw_u16(b, (uint16_t)(v >> 16)); bw_u16(b, (uint16_t)v); }
static void bw_bytes(buf_w *b, const void *p, size_t n) { bw_reserve(b, n); memcpy(b->data + b->len, p, n); b->len += n; }
static void bw_patch_u16(buf_w *b, size_t off, uint16_t v) { b->data[off] = (uint8_t)(v >> 8); b->data[off + 1u] = (uint8_t)v; }
static void bw_patch_u32(buf_w *b, size_t off, uint32_t v) {
    b->data[off] = (uint8_t)(v >> 24); b->data[off + 1u] = (uint8_t)(v >> 16);
    b->data[off + 2u] = (uint8_t)(v >> 8); b->data[off + 3u] = (uint8_t)v;
}
static void bw_free(buf_w *b) { free(b->data); b->data = NULL; b->len = b->cap = 0u; }

/* ---- Minimal valid SFNT builder (head, hhea, maxp, hmtx, loca, glyf, cmap + optional GDEF/GSUB/GPOS/kern) ---- */

typedef struct sfnt_tbl {
    uint32_t tag;
    const uint8_t *data;
    size_t len;
} sfnt_tbl;

static uint8_t *build_sfnt(const uint16_t *advs, uint16_t nglyphs,
                           const uint32_t *cps, const uint16_t *gids, size_t nmap,
                           const uint8_t *gdef, size_t gdef_len,
                           const uint8_t *gsub, size_t gsub_len,
                           const uint8_t *gpos, size_t gpos_len,
                           const uint8_t *kern, size_t kern_len,
                           size_t *out_len) {
    /* head (54 bytes) */
    buf_w head = {0};
    bw_u32(&head, 0x00010000u); bw_u32(&head, 0u); bw_u32(&head, 0u); bw_u32(&head, 0x5F0F3CF5u);
    bw_u16(&head, 0u); bw_u16(&head, 1000u); /* unitsPerEm = 1000 */
    for (int i = 0; i < 4; i++) bw_u32(&head, 0u);
    bw_i16(&head, 0); bw_i16(&head, -200); bw_i16(&head, 1000); bw_i16(&head, 800);
    bw_u16(&head, 0u); bw_u16(&head, 8u); bw_i16(&head, 2); bw_i16(&head, 1); /* indexToLocFormat = 1 (long) */
    bw_i16(&head, 0);

    /* hhea (36 bytes) */
    buf_w hhea = {0};
    bw_u32(&hhea, 0x00010000u);
    bw_i16(&hhea, 800); bw_i16(&hhea, -200); bw_i16(&hhea, 0);
    bw_u16(&hhea, 1000u); bw_i16(&hhea, 0); bw_i16(&hhea, 0); bw_i16(&hhea, 1000);
    bw_i16(&hhea, 1); bw_i16(&hhea, 0); bw_i16(&hhea, 0);
    for (int i = 0; i < 4; i++) bw_i16(&hhea, 0);
    bw_i16(&hhea, 0); bw_u16(&hhea, nglyphs);

    /* maxp (6 bytes) */
    buf_w maxp = {0};
    bw_u32(&maxp, 0x00005000u); bw_u16(&maxp, nglyphs);

    /* hmtx */
    buf_w hmtx = {0};
    for (uint16_t i = 0; i < nglyphs; i++) {
        bw_u16(&hmtx, advs ? advs[i] : 600u);
        bw_i16(&hmtx, 0);
    }

    /* glyf + loca: each glyph is a simple 200x200 filled square so im_font_draw_glyph draws visible pixels! */
    buf_w glyf = {0}, loca = {0};
    for (uint16_t i = 0; i < nglyphs; i++) {
        bw_u32(&loca, (uint32_t)glyf.len);
        /* Simple 1-contour 4-point box (100,100)-(300,300) */
        bw_i16(&glyf, 1); /* numberOfContours */
        bw_i16(&glyf, 100); bw_i16(&glyf, 100); bw_i16(&glyf, 300); bw_i16(&glyf, 300);
        bw_u16(&glyf, 3u); /* endPtsOfContours[0] */
        bw_u16(&glyf, 0u); /* instructionLength */
        /* 4 flags: on-curve (0x01) */
        for (int p = 0; p < 4; p++) bw_u8(&glyf, 0x01u);
        /* dx: +100, +200, 0, -200 */
        bw_i16(&glyf, 100); bw_i16(&glyf, 200); bw_i16(&glyf, 0); bw_i16(&glyf, -200);
        /* dy: +100, 0, +200, 0 */
        bw_i16(&glyf, 100); bw_i16(&glyf, 0); bw_i16(&glyf, 200); bw_i16(&glyf, 0);
        while (glyf.len & 3u) bw_u8(&glyf, 0u);
    }
    bw_u32(&loca, (uint32_t)glyf.len);

    /* cmap format 12 */
    buf_w cmap = {0};
    bw_u16(&cmap, 0u); bw_u16(&cmap, 1u);
    bw_u16(&cmap, 3u); bw_u16(&cmap, 10u); bw_u32(&cmap, 12u);
    bw_u16(&cmap, 12u); bw_u16(&cmap, 0u);
    bw_u32(&cmap, (uint32_t)(16u + nmap * 12u)); bw_u32(&cmap, 0u); bw_u32(&cmap, (uint32_t)nmap);
    for (size_t i = 0; i < nmap; i++) {
        bw_u32(&cmap, cps[i]); bw_u32(&cmap, cps[i]); bw_u32(&cmap, gids[i]);
    }

    sfnt_tbl tbls[12];
    size_t nt = 0;
    tbls[nt++] = (sfnt_tbl){ IM_OT_TAG('c','m','a','p'), cmap.data, cmap.len };
    tbls[nt++] = (sfnt_tbl){ IM_OT_TAG('g','l','y','f'), glyf.data, glyf.len };
    tbls[nt++] = (sfnt_tbl){ IM_OT_TAG('h','e','a','d'), head.data, head.len };
    tbls[nt++] = (sfnt_tbl){ IM_OT_TAG('h','h','e','a'), hhea.data, hhea.len };
    tbls[nt++] = (sfnt_tbl){ IM_OT_TAG('h','m','t','x'), hmtx.data, hmtx.len };
    tbls[nt++] = (sfnt_tbl){ IM_OT_TAG('l','o','c','a'), loca.data, loca.len };
    tbls[nt++] = (sfnt_tbl){ IM_OT_TAG('m','a','x','p'), maxp.data, maxp.len };
    if (gdef && gdef_len) tbls[nt++] = (sfnt_tbl){ IM_OT_TAG('G','D','E','F'), gdef, gdef_len };
    if (gsub && gsub_len) tbls[nt++] = (sfnt_tbl){ IM_OT_TAG('G','S','U','B'), gsub, gsub_len };
    if (gpos && gpos_len) tbls[nt++] = (sfnt_tbl){ IM_OT_TAG('G','P','O','S'), gpos, gpos_len };
    if (kern && kern_len) tbls[nt++] = (sfnt_tbl){ IM_OT_TAG('k','e','r','n'), kern, kern_len };

    /* Sort tables by tag ascending. */
    for (size_t i = 0; i < nt; i++) {
        for (size_t j = i + 1; j < nt; j++) {
            if (tbls[j].tag < tbls[i].tag) {
                sfnt_tbl tmp = tbls[i]; tbls[i] = tbls[j]; tbls[j] = tmp;
            }
        }
    }

    buf_w out = {0};
    bw_u32(&out, 0x00010000u);
    bw_u16(&out, (uint16_t)nt);
    bw_u16(&out, 0u); bw_u16(&out, 0u); bw_u16(&out, 0u);
    size_t dir_off = out.len;
    for (size_t i = 0; i < nt; i++) {
        bw_u32(&out, tbls[i].tag); bw_u32(&out, 0u); bw_u32(&out, 0u); bw_u32(&out, (uint32_t)tbls[i].len);
    }
    for (size_t i = 0; i < nt; i++) {
        while (out.len & 3u) bw_u8(&out, 0u);
        bw_patch_u32(&out, dir_off + i * 16u + 8u, (uint32_t)out.len);
        bw_bytes(&out, tbls[i].data, tbls[i].len);
    }

    bw_free(&head); bw_free(&hhea); bw_free(&maxp); bw_free(&hmtx);
    bw_free(&glyf); bw_free(&loca); bw_free(&cmap);
    *out_len = out.len;
    return out.data;
}

/* Helper to wrap a single GPOS LookupList (with 1 script/feature -> lookup 0) into a GPOS v1.0 table. */
static void wrap_simple_gpos(buf_w *gpos, uint32_t script_tag, uint32_t feat_tag,
                             uint16_t lkp_type, uint16_t lkp_flag,
                             const uint8_t *sub, size_t sub_len, bool has_mf, uint16_t mf_set) {
    /* Header (10) + ScriptList (20) + FeatureList (14) + LookupList (4 + 6 + (has_mf?2:0) + sub_len) */
    bw_u32(gpos, 0x00010000u);
    bw_u16(gpos, 10u); /* ScriptList */
    bw_u16(gpos, 30u); /* FeatureList */
    bw_u16(gpos, 44u); /* LookupList */
    /* ScriptList @ 10 (20 bytes) */
    bw_u16(gpos, 1u); bw_u32(gpos, script_tag); bw_u16(gpos, 8u);
    bw_u16(gpos, 4u); bw_u16(gpos, 0u);
    bw_u16(gpos, 0u); bw_u16(gpos, 0xFFFFu); bw_u16(gpos, 1u); bw_u16(gpos, 0u);
    /* FeatureList @ 30 (14 bytes) */
    bw_u16(gpos, 1u); bw_u32(gpos, feat_tag); bw_u16(gpos, 8u);
    bw_u16(gpos, 0u); bw_u16(gpos, 1u); bw_u16(gpos, 0u);
    /* LookupList @ 44 */
    bw_u16(gpos, 1u); bw_u16(gpos, 4u);
    /* Lookup @ 48 */
    uint16_t hdr_sz = (uint16_t)(8u + (has_mf ? 2u : 0u));
    bw_u16(gpos, lkp_type); bw_u16(gpos, lkp_flag); bw_u16(gpos, 1u); bw_u16(gpos, hdr_sz);
    if (has_mf) bw_u16(gpos, mf_set);
    bw_bytes(gpos, sub, sub_len);
}

static im_gsub_glyph mk_g(uint16_t gid) {
    im_gsub_glyph g;
    memset(&g, 0, sizeof(g));
    g.glyph_id = gid;
    g.ligature_components = 1u;
    return g;
}

/* ---- Test 1: SinglePos Format 1 & Format 2 ---- */
static void test_single_pos(void) {
    track_alloc ta = {0};
    im_allocator al = make_alloc(&ta);
    uint16_t advs[4] = { 500, 600, 700, 800 };

    /* Format 1: cov={1,2}, vfmt=0x000F (xP=10, yP=20, xA=-30, yA=40) */
    buf_w sub = {0};
    bw_u16(&sub, 1u); bw_u16(&sub, 14u); bw_u16(&sub, 0x000Fu);
    bw_i16(&sub, 10); bw_i16(&sub, 20); bw_i16(&sub, -30); bw_i16(&sub, 40);
    bw_u16(&sub, 1u); bw_u16(&sub, 2u); bw_u16(&sub, 1u); bw_u16(&sub, 2u);

    buf_w gpos = {0};
    wrap_simple_gpos(&gpos, IM_OT_TAG('l','a','t','n'), IM_OT_TAG('d','i','s','t'), 1u, 0u, sub.data, sub.len, false, 0u);
    size_t flen = 0;
    uint8_t *fb = build_sfnt(advs, 4u, NULL, NULL, 0u, NULL, 0u, NULL, 0u, gpos.data, gpos.len, NULL, 0u, &flen);
    im_font font; assert(im_font_init(&font, fb, flen));
    im_gsub_glyph gs[3] = { mk_g(1u), mk_g(3u), mk_g(2u) };
    im_gpos_pos pos[3];
    assert(im_gpos_shape(&font, IM_OT_TAG('l','a','t','n'), 0u, NULL, 0u, true, 16 * IM_ONE, al, gs, 3u, pos, NULL, NULL));
    assert(pos[0].x_placement == 10 && pos[0].y_placement == 20 && pos[0].x_advance == -30 && pos[0].y_advance == 40);
    assert(pos[1].x_placement == 0 && pos[1].x_advance == 0);
    assert(pos[2].x_placement == 10 && pos[2].x_advance == -30);
    free(fb); bw_free(&sub); bw_free(&gpos);

    /* Format 2: cov={1,2}, vfmt=0x0005 (xP, xA), values: (5, -10), (-15, 25) */
    bw_u16(&sub, 2u); bw_u16(&sub, 16u); bw_u16(&sub, 0x0005u); bw_u16(&sub, 2u);
    bw_i16(&sub, 5); bw_i16(&sub, -10);
    bw_i16(&sub, -15); bw_i16(&sub, 25);
    bw_u16(&sub, 1u); bw_u16(&sub, 2u); bw_u16(&sub, 1u); bw_u16(&sub, 2u);
    wrap_simple_gpos(&gpos, IM_OT_TAG('l','a','t','n'), IM_OT_TAG('d','i','s','t'), 1u, 0u, sub.data, sub.len, false, 0u);
    fb = build_sfnt(advs, 4u, NULL, NULL, 0u, NULL, 0u, NULL, 0u, gpos.data, gpos.len, NULL, 0u, &flen);
    assert(im_font_init(&font, fb, flen));
    assert(im_gpos_shape(&font, IM_OT_TAG('l','a','t','n'), 0u, NULL, 0u, true, 16 * IM_ONE, al, gs, 3u, pos, NULL, NULL));
    assert(pos[0].x_placement == 5 && pos[0].x_advance == -10);
    assert(pos[2].x_placement == -15 && pos[2].x_advance == 25);
    free(fb); bw_free(&sub); bw_free(&gpos);
    assert(ta.live == 0);
}

/* ---- Test 2: PairPos Format 1 & Format 2 + overlapping pairs (vf2==0 vs vf2!=0) ---- */
static void test_pair_pos(void) {
    track_alloc ta = {0};
    im_allocator al = make_alloc(&ta);
    uint16_t advs[4] = { 600, 600, 600, 600 };

    /* Format 1 with vf1=0x0004 (xA), vf2=0: (1,2)->-80, (2,1)->-60 on sequence [1,2,1] -> BOTH pairs kern! */
    buf_w sub = {0};
    bw_u16(&sub, 1u); bw_u16(&sub, 14u); bw_u16(&sub, 0x0004u); bw_u16(&sub, 0u);
    bw_u16(&sub, 2u); bw_u16(&sub, 22u); bw_u16(&sub, 28u);
    /* cov @ 14 (8 bytes): {1, 2} */
    bw_u16(&sub, 1u); bw_u16(&sub, 2u); bw_u16(&sub, 1u); bw_u16(&sub, 2u);
    /* PairSet[0] @ 22 (6 bytes): 1 pair (2, -80) */
    bw_u16(&sub, 1u); bw_u16(&sub, 2u); bw_i16(&sub, -80);
    /* PairSet[1] @ 28 (6 bytes): 1 pair (1, -60) */
    bw_u16(&sub, 1u); bw_u16(&sub, 1u); bw_i16(&sub, -60);

    buf_w gpos = {0};
    wrap_simple_gpos(&gpos, IM_OT_TAG('l','a','t','n'), IM_OT_TAG('k','e','r','n'), 2u, 0u, sub.data, sub.len, false, 0u);
    size_t flen = 0;
    uint8_t *fb = build_sfnt(advs, 4u, NULL, NULL, 0u, NULL, 0u, NULL, 0u, gpos.data, gpos.len, NULL, 0u, &flen);
    im_font font; assert(im_font_init(&font, fb, flen));
    im_gsub_glyph gs[3] = { mk_g(1u), mk_g(2u), mk_g(1u) };
    im_gpos_pos pos[3];
    assert(im_gpos_shape(&font, IM_OT_TAG('l','a','t','n'), 0u, NULL, 0u, true, 16 * IM_ONE, al, gs, 3u, pos, NULL, NULL));
    assert(pos[0].x_advance == -80 && pos[1].x_advance == -60 && pos[2].x_advance == 0);
    /* Kerning disabled suppresses GPOS kern. */
    assert(im_gpos_shape(&font, IM_OT_TAG('l','a','t','n'), 0u, NULL, 0u, false, 16 * IM_ONE, al, gs, 3u, pos, NULL, NULL));
    assert(pos[0].x_advance == 0 && pos[1].x_advance == 0);
    free(fb); bw_free(&sub); bw_free(&gpos);

    /* Format 2 with vf1=0x0004, vf2=0x0001 (non-zero vf2 advances past second glyph!).
       Class1: gid1->1, gid2->0 (default class 0!). Class2: gid2->1, gid1->0.
       Matrix 2x2 of (xA1, xP2): (1,1)=(-50, 12), (0,0)=(-20, 0). Sequence [1,2,1] -> only (1,2) applies! */
    bw_u16(&sub, 2u); bw_u16(&sub, 32u); bw_u16(&sub, 0x0004u); bw_u16(&sub, 0x0001u);
    bw_u16(&sub, 40u); bw_u16(&sub, 48u); bw_u16(&sub, 2u); bw_u16(&sub, 2u);
    /* Matrix @ 16 (16 bytes): (0,0)=(-20,0), (0,1)=(0,0), (1,0)=(0,0), (1,1)=(-50,12) */
    bw_i16(&sub, -20); bw_i16(&sub, 0); bw_i16(&sub, 0); bw_i16(&sub, 0);
    bw_i16(&sub, 0); bw_i16(&sub, 0); bw_i16(&sub, -50); bw_i16(&sub, 12);
    /* cov @ 32 (8 bytes): {1, 2} */
    bw_u16(&sub, 1u); bw_u16(&sub, 2u); bw_u16(&sub, 1u); bw_u16(&sub, 2u);
    /* ClassDef1 @ 40 (8 bytes): fmt1 start=1 cnt=1 -> [1] */
    bw_u16(&sub, 1u); bw_u16(&sub, 1u); bw_u16(&sub, 1u); bw_u16(&sub, 1u);
    /* ClassDef2 @ 48 (8 bytes): fmt1 start=2 cnt=1 -> [1] */
    bw_u16(&sub, 1u); bw_u16(&sub, 2u); bw_u16(&sub, 1u); bw_u16(&sub, 1u);

    wrap_simple_gpos(&gpos, IM_OT_TAG('l','a','t','n'), IM_OT_TAG('k','e','r','n'), 2u, 0u, sub.data, sub.len, false, 0u);
    fb = build_sfnt(advs, 4u, NULL, NULL, 0u, NULL, 0u, NULL, 0u, gpos.data, gpos.len, NULL, 0u, &flen);
    assert(im_font_init(&font, fb, flen));
    assert(im_gpos_shape(&font, IM_OT_TAG('l','a','t','n'), 0u, NULL, 0u, true, 16 * IM_ONE, al, gs, 3u, pos, NULL, NULL));
    assert(pos[0].x_advance == -50 && pos[1].x_placement == 12 && pos[1].x_advance == 0);
    /* Also verify class 0 pair (2, 1) when starting at 2: */
    im_gsub_glyph gs2[2] = { mk_g(2u), mk_g(1u) };
    assert(im_gpos_shape(&font, IM_OT_TAG('l','a','t','n'), 0u, NULL, 0u, true, 16 * IM_ONE, al, gs2, 2u, pos, NULL, NULL));
    assert(pos[0].x_advance == -20);
    free(fb); bw_free(&sub); bw_free(&gpos);
    assert(ta.live == 0);
}

/* ---- Test 3: CursivePos Format 1 (both LTR and RTL directions) ---- */
static void test_cursive_pos(void) {
    track_alloc ta = {0};
    im_allocator al = make_alloc(&ta);
    uint16_t advs[3] = { 500, 500, 500 };

    /* Subtable: cov={1,2}, g1 exit=(400, 120), g2 entry=(50, 20) */
    buf_w sub = {0};
    bw_u16(&sub, 1u); bw_u16(&sub, 14u); bw_u16(&sub, 2u);
    bw_u16(&sub, 0u); bw_u16(&sub, 22u); /* g1: entry=0, exit=@22 */
    bw_u16(&sub, 28u); bw_u16(&sub, 0u); /* g2: entry=@28, exit=0 */
    /* cov @ 14 (8 bytes) */
    bw_u16(&sub, 1u); bw_u16(&sub, 2u); bw_u16(&sub, 1u); bw_u16(&sub, 2u);
    /* exit anchor @ 22: fmt1 (400, 120) */
    bw_u16(&sub, 1u); bw_i16(&sub, 400); bw_i16(&sub, 120);
    /* entry anchor @ 28: fmt1 (50, 20) */
    bw_u16(&sub, 1u); bw_i16(&sub, 50); bw_i16(&sub, 20);

    /* LTR (flag=0): g2.y_placement = exit.y - entry.y = +100 */
    buf_w gpos = {0};
    wrap_simple_gpos(&gpos, IM_OT_TAG('a','r','a','b'), IM_OT_TAG('c','u','r','s'), 3u, 0u, sub.data, sub.len, false, 0u);
    size_t flen = 0;
    uint8_t *fb = build_sfnt(advs, 3u, NULL, NULL, 0u, NULL, 0u, NULL, 0u, gpos.data, gpos.len, NULL, 0u, &flen);
    im_font font; assert(im_font_init(&font, fb, flen));
    im_gsub_glyph gs[2] = { mk_g(1u), mk_g(2u) };
    im_gpos_pos pos[2];
    assert(im_gpos_shape(&font, IM_OT_TAG('a','r','a','b'), 0u, NULL, 0u, true, 16 * IM_ONE, al, gs, 2u, pos, NULL, NULL));
    assert(pos[0].x_advance == -100 && pos[0].y_placement == 0);
    assert(pos[1].x_placement == -50 && pos[1].y_placement == 100);
    free(fb); bw_free(&gpos);

    /* RTL (flag=0x0001): g1.y_placement = entry.y - exit.y = -100 */
    wrap_simple_gpos(&gpos, IM_OT_TAG('a','r','a','b'), IM_OT_TAG('c','u','r','s'), 3u, 0x0001u, sub.data, sub.len, false, 0u);
    fb = build_sfnt(advs, 3u, NULL, NULL, 0u, NULL, 0u, NULL, 0u, gpos.data, gpos.len, NULL, 0u, &flen);
    assert(im_font_init(&font, fb, flen));
    assert(im_gpos_shape(&font, IM_OT_TAG('a','r','a','b'), 0u, NULL, 0u, true, 16 * IM_ONE, al, gs, 2u, pos, NULL, NULL));
    assert(pos[0].y_placement == -100 && pos[1].y_placement == 0);
    free(fb); bw_free(&sub); bw_free(&gpos);
    assert(ta.live == 0);
}

/* ---- Test 4, 5, 6: MarkToBase, MarkToLigature (GSUB component ownership!), MarkToMark + GDEF filtering ---- */
static void test_mark_attachments(void) {
    track_alloc ta = {0};
    im_allocator al = make_alloc(&ta);
    /* Glyphs: 1=baseA (adv 600), 2=baseB (adv 600), 3=baseC (adv 600), 4=ligABC (adv 1200),
       5=mark1 (adv 0, attach_class=1), 6=mark2 (adv 0, attach_class=2), 7=mark3 (adv 0, attach_class=1) */
    uint16_t advs[8] = { 500, 600, 600, 600, 1200, 0, 0, 0 };

    /* GDEF v1.2: GlyphClassDef (1..3=Base(1), 4=Lig(2), 5..7=Mark(3)),
       MarkAttachClassDef (5->1, 6->2, 7->1), MarkGlyphSetsDef (set 0 = {5, 7}). */
    buf_w gdef = {0};
    bw_u32(&gdef, 0x00010002u);
    bw_u16(&gdef, 14u); /* GlyphClassDef */
    bw_u16(&gdef, 0u);  /* AttachList */
    bw_u16(&gdef, 0u);  /* LigCaretList */
    bw_u16(&gdef, 34u); /* MarkAttachClassDef */
    bw_u16(&gdef, 46u); /* MarkGlyphSetsDef */
    /* GlyphClassDef @ 14 (20 bytes): fmt1 start=1 cnt=7 -> [1,1,1,2,3,3,3] */
    bw_u16(&gdef, 1u); bw_u16(&gdef, 1u); bw_u16(&gdef, 7u);
    bw_u16(&gdef, 1u); bw_u16(&gdef, 1u); bw_u16(&gdef, 1u); bw_u16(&gdef, 2u);
    bw_u16(&gdef, 3u); bw_u16(&gdef, 3u); bw_u16(&gdef, 3u);
    /* MarkAttachClassDef @ 34 (12 bytes): fmt1 start=5 cnt=3 -> [1,2,1] */
    bw_u16(&gdef, 1u); bw_u16(&gdef, 5u); bw_u16(&gdef, 3u);
    bw_u16(&gdef, 1u); bw_u16(&gdef, 2u); bw_u16(&gdef, 1u);
    /* MarkGlyphSetsDef @ 46: fmt1 cnt=1, cov0@8 -> cov fmt1 {5, 7} */
    bw_u16(&gdef, 1u); bw_u16(&gdef, 1u); bw_u32(&gdef, 8u);
    bw_u16(&gdef, 1u); bw_u16(&gdef, 2u); bw_u16(&gdef, 5u); bw_u16(&gdef, 7u);

    /* GSUB: liga (flag=IGNORE_MARKS 0x0008): 1 + 2 + 3 -> 4 (3-component ligature!) */
    buf_w gsub = {0};
    bw_u32(&gsub, 0x00010000u); bw_u16(&gsub, 10u); bw_u16(&gsub, 30u); bw_u16(&gsub, 44u);
    bw_u16(&gsub, 1u); bw_u32(&gsub, IM_OT_TAG('l','a','t','n')); bw_u16(&gsub, 8u);
    bw_u16(&gsub, 4u); bw_u16(&gsub, 0u); bw_u16(&gsub, 0u); bw_u16(&gsub, 0xFFFFu); bw_u16(&gsub, 1u); bw_u16(&gsub, 0u);
    bw_u16(&gsub, 1u); bw_u32(&gsub, IM_OT_TAG('l','i','g','a')); bw_u16(&gsub, 8u);
    bw_u16(&gsub, 0u); bw_u16(&gsub, 1u); bw_u16(&gsub, 0u);
    bw_u16(&gsub, 1u); bw_u16(&gsub, 4u);
    bw_u16(&gsub, 4u); bw_u16(&gsub, 0x0008u); bw_u16(&gsub, 1u); bw_u16(&gsub, 8u);
    /* LigSubst subtable @ 56: fmt1 cov@8 cnt=1 set0@14; cov={1}; set: cnt=1 lig@4; lig: gid=4 compCnt=3 comps=[2,3] */
    bw_u16(&gsub, 1u); bw_u16(&gsub, 8u); bw_u16(&gsub, 1u); bw_u16(&gsub, 14u);
    bw_u16(&gsub, 1u); bw_u16(&gsub, 1u); bw_u16(&gsub, 1u);
    bw_u16(&gsub, 1u); bw_u16(&gsub, 4u);
    bw_u16(&gsub, 4u); bw_u16(&gsub, 3u); bw_u16(&gsub, 2u); bw_u16(&gsub, 3u);

    /* GPOS: 3 lookups: L0=MarkToBase (mark), L1=MarkToLigature (mark), L2=MarkToMark (mkmk, USE_MARK_FILTERING_SET set 0) */
    /* Build subtables first. */
    /* Sub0 (MarkToBase): markCov={5}, baseCov={1}, classCount=1, mark5=(100, 500), base1=(300, 700) */
    buf_w s0 = {0};
    bw_u16(&s0, 1u); bw_u16(&s0, 12u); bw_u16(&s0, 18u); bw_u16(&s0, 1u); bw_u16(&s0, 24u); bw_u16(&s0, 36u);
    bw_u16(&s0, 1u); bw_u16(&s0, 1u); bw_u16(&s0, 5u); /* mcov @ 12 */
    bw_u16(&s0, 1u); bw_u16(&s0, 1u); bw_u16(&s0, 1u); /* bcov @ 18 */
    bw_u16(&s0, 1u); bw_u16(&s0, 0u); bw_u16(&s0, 6u); bw_u16(&s0, 1u); bw_i16(&s0, 100); bw_i16(&s0, 500); /* marr @ 24 */
    bw_u16(&s0, 1u); bw_u16(&s0, 4u); bw_u16(&s0, 1u); bw_i16(&s0, 300); bw_i16(&s0, 700); /* barr @ 36 */

    /* Sub1 (MarkToLigature): markCov={5,6}, ligCov={4}, classCount=1,
       mark5=(0,0), mark6=(0,0); lig4 has 3 component anchors: c0=(200,700), c1=(600,750), c2=(1000,800) */
    buf_w s1 = {0};
    bw_u16(&s1, 1u); bw_u16(&s1, 12u); bw_u16(&s1, 20u); bw_u16(&s1, 1u); bw_u16(&s1, 26u); bw_u16(&s1, 42u);
    bw_u16(&s1, 1u); bw_u16(&s1, 2u); bw_u16(&s1, 5u); bw_u16(&s1, 6u); /* mcov @ 12 (8B) */
    bw_u16(&s1, 1u); bw_u16(&s1, 1u); bw_u16(&s1, 4u); /* lcov @ 20 (6B) */
    bw_u16(&s1, 2u); bw_u16(&s1, 0u); bw_u16(&s1, 10u); bw_u16(&s1, 0u); bw_u16(&s1, 10u); /* marr @ 26 (10B) */
    bw_u16(&s1, 1u); bw_i16(&s1, 0); bw_i16(&s1, 0); /* anchor @ 36 (6B) */
    /* larr @ 42: cnt=1, latt@4; latt @ 46: compCnt=3, c0@8, c1@14, c2@20 */
    bw_u16(&s1, 1u); bw_u16(&s1, 4u);
    bw_u16(&s1, 3u); bw_u16(&s1, 8u); bw_u16(&s1, 14u); bw_u16(&s1, 20u);
    bw_u16(&s1, 1u); bw_i16(&s1, 200); bw_i16(&s1, 700);
    bw_u16(&s1, 1u); bw_i16(&s1, 600); bw_i16(&s1, 750);
    bw_u16(&s1, 1u); bw_i16(&s1, 1000); bw_i16(&s1, 800);

    /* Sub2 (MarkToMark, USE_MARK_FILTERING_SET set 0 = {5,7}):
       m1Cov={7}, m2Cov={5}, classCount=1, m1=(100, 500), m2=(100, 650) -> dy=+150 over mark5, skipping intervening mark6! */
    buf_w s2 = {0};
    bw_u16(&s2, 1u); bw_u16(&s2, 12u); bw_u16(&s2, 18u); bw_u16(&s2, 1u); bw_u16(&s2, 24u); bw_u16(&s2, 36u);
    bw_u16(&s2, 1u); bw_u16(&s2, 1u); bw_u16(&s2, 7u);
    bw_u16(&s2, 1u); bw_u16(&s2, 1u); bw_u16(&s2, 5u);
    bw_u16(&s2, 1u); bw_u16(&s2, 0u); bw_u16(&s2, 6u); bw_u16(&s2, 1u); bw_i16(&s2, 100); bw_i16(&s2, 500);
    bw_u16(&s2, 1u); bw_u16(&s2, 4u); bw_u16(&s2, 1u); bw_i16(&s2, 100); bw_i16(&s2, 650);

    /* Assemble GPOS with 2 features: mark->{0,1}, mkmk->{2}. */
    buf_w gpos = {0};
    bw_u32(&gpos, 0x00010000u); bw_u16(&gpos, 10u); bw_u16(&gpos, 32u); bw_u16(&gpos, 60u);
    /* ScriptList @ 10 (22B): latn -> 2 feats (0, 1) */
    bw_u16(&gpos, 1u); bw_u32(&gpos, IM_OT_TAG('l','a','t','n')); bw_u16(&gpos, 8u);
    bw_u16(&gpos, 4u); bw_u16(&gpos, 0u);
    bw_u16(&gpos, 0u); bw_u16(&gpos, 0xFFFFu); bw_u16(&gpos, 2u); bw_u16(&gpos, 0u); bw_u16(&gpos, 1u);
    /* FeatureList @ 32 (28B): mark@14 (8B: 2 lkps 0,1), mkmk@22 (6B: 1 lkp 2) */
    bw_u16(&gpos, 2u);
    bw_u32(&gpos, IM_OT_TAG('m','a','r','k')); bw_u16(&gpos, 14u);
    bw_u32(&gpos, IM_OT_TAG('m','k','m','k')); bw_u16(&gpos, 22u);
    bw_u16(&gpos, 0u); bw_u16(&gpos, 2u); bw_u16(&gpos, 0u); bw_u16(&gpos, 1u);
    bw_u16(&gpos, 0u); bw_u16(&gpos, 1u); bw_u16(&gpos, 2u);
    /* LookupList @ 60: 3 lookups */
    size_t ll_base = gpos.len;
    bw_u16(&gpos, 3u);
    size_t lkp_offs_pos = gpos.len;
    bw_u16(&gpos, 0u); bw_u16(&gpos, 0u); bw_u16(&gpos, 0u);
    /* L0: Type 4 */
    bw_patch_u16(&gpos, lkp_offs_pos + 0u, (uint16_t)(gpos.len - ll_base));
    bw_u16(&gpos, 4u); bw_u16(&gpos, 0u); bw_u16(&gpos, 1u); bw_u16(&gpos, 8u);
    bw_bytes(&gpos, s0.data, s0.len);
    /* L1: Type 5 */
    bw_patch_u16(&gpos, lkp_offs_pos + 2u, (uint16_t)(gpos.len - ll_base));
    bw_u16(&gpos, 5u); bw_u16(&gpos, 0u); bw_u16(&gpos, 1u); bw_u16(&gpos, 8u);
    bw_bytes(&gpos, s1.data, s1.len);
    /* L2: Type 6 with USE_MARK_FILTERING_SET (0x0010), set 0 */
    bw_patch_u16(&gpos, lkp_offs_pos + 4u, (uint16_t)(gpos.len - ll_base));
    bw_u16(&gpos, 6u); bw_u16(&gpos, 0x0010u); bw_u16(&gpos, 1u); bw_u16(&gpos, 10u); bw_u16(&gpos, 0u);
    bw_bytes(&gpos, s2.data, s2.len);

    size_t flen = 0;
    uint8_t *fb = build_sfnt(advs, 8u, NULL, NULL, 0u, gdef.data, gdef.len, gsub.data, gsub.len, gpos.data, gpos.len, NULL, 0u, &flen);
    im_font font; assert(im_font_init(&font, fb, flen));

    /* (a) MarkToBase + MarkToMark with intervening filtered-out mark6: [1, 5, 6, 7] */
    im_gsub_glyph seq1[4] = { mk_g(1u), mk_g(5u), mk_g(6u), mk_g(7u) };
    im_gpos_pos pos1[4];
    assert(im_gpos_shape(&font, IM_OT_TAG('l','a','t','n'), 0u, NULL, 0u, true, 16 * IM_ONE, al, seq1, 4u, pos1, NULL, NULL));
    /* mark5 on base1: x = (300 - 100) - 600 = -400, y = 700 - 500 = +200 */
    assert(pos1[1].x_placement == -400 && pos1[1].y_placement == 200 && pos1[1].is_attached_mark);
    /* mark7 on mark5 (skipping mark6 via MarkFilteringSet): x = -400 + (100-100) - 0 = -400, y = 200 + (650-500) = +350 */
    assert(pos1[3].x_placement == -400 && pos1[3].y_placement == 350 && pos1[3].is_attached_mark);

    /* (b) GSUB ligature 1 + mark5 + 2 + mark6 + 3 + mark5 -> lig4 + mark5(c0) + mark6(c1) + mark5(c2)! */
    im_gsub_glyph raw_lig[6] = { mk_g(1u), mk_g(5u), mk_g(2u), mk_g(6u), mk_g(3u), mk_g(5u) };
    im_gsub_buffer gbuf;
    assert(im_gsub_buffer_init_from_glyphs(&gbuf, al, raw_lig, 6u));
    assert(im_gsub_shape(&font, IM_OT_TAG('l','a','t','n'), 0u, NULL, 0u, al, &gbuf));
    assert(gbuf.count == 4u && gbuf.items[0].glyph_id == 4u && gbuf.items[0].ligature_components == 3u);
    assert(gbuf.items[1].ligature_component == 0u);
    assert(gbuf.items[2].ligature_component == 1u);
    assert(gbuf.items[3].ligature_component == 2u);
    im_gpos_pos lpos[4];
    assert(im_gpos_shape(&font, IM_OT_TAG('l','a','t','n'), 0u, NULL, 0u, true, 16 * IM_ONE, al, gbuf.items, gbuf.count, lpos, NULL, NULL));
    /* lig4 adv=1200: c0=(200,700)->(-1000,700), c1=(600,750)->(-600,750), c2=(1000,800)->(-200,800) */
    assert(lpos[1].x_placement == -1000 && lpos[1].y_placement == 700);
    assert(lpos[2].x_placement == -600 && lpos[2].y_placement == 750);
    assert(lpos[3].x_placement == -200 && lpos[3].y_placement == 800);
    im_gsub_buffer_destroy(&gbuf, al);

    free(fb); bw_free(&gdef); bw_free(&gsub); bw_free(&gpos); bw_free(&s0); bw_free(&s1); bw_free(&s2);
    assert(ta.live == 0);
}

/* ---- Test 7, 8, 9: ContextPos (1,2,3), ChainingContextPos (1,2,3), ExtensionPos (9 + nested 9 rejected) ---- */
static void test_context_chaining_and_extension(void) {
    track_alloc ta = {0};
    im_allocator al = make_alloc(&ta);
    uint16_t advs[5] = { 500, 600, 600, 600, 600 };

    /* L0 = SinglePos (xA = -77 on cov {2}); L1 = ContextPos Fmt3 (cov{1}, cov{2} -> L0 at seq 1);
       L2 = ChainingContextPos Fmt3 (back cov{3}, in cov{2}, look cov{4} -> L0 at seq 0);
       L3 = ExtensionPos Fmt1 -> SinglePos (yP = +55 on cov {3});
       L4 = ExtensionPos Fmt1 -> nested Type 9 (must be safely rejected). */
    buf_w sub0 = {0};
    bw_u16(&sub0, 1u); bw_u16(&sub0, 8u); bw_u16(&sub0, 0x0004u); bw_i16(&sub0, -77);
    bw_u16(&sub0, 1u); bw_u16(&sub0, 1u); bw_u16(&sub0, 2u);

    buf_w sub1 = {0}; /* ContextPos Fmt3: gcnt=2 pcnt=1 cov0@14 cov1@20 rec=(1,0) */
    bw_u16(&sub1, 3u); bw_u16(&sub1, 2u); bw_u16(&sub1, 1u);
    bw_u16(&sub1, 14u); bw_u16(&sub1, 20u);
    bw_u16(&sub1, 1u); bw_u16(&sub1, 0u);
    bw_u16(&sub1, 1u); bw_u16(&sub1, 1u); bw_u16(&sub1, 1u);
    bw_u16(&sub1, 1u); bw_u16(&sub1, 1u); bw_u16(&sub1, 2u);

    buf_w sub2 = {0}; /* ChainingContextPos Fmt3: back={3}, in={2}, look={4} -> rec(0, 0) */
    bw_u16(&sub2, 3u);
    bw_u16(&sub2, 1u); bw_u16(&sub2, 20u);
    bw_u16(&sub2, 1u); bw_u16(&sub2, 26u);
    bw_u16(&sub2, 1u); bw_u16(&sub2, 32u);
    bw_u16(&sub2, 1u); bw_u16(&sub2, 0u); bw_u16(&sub2, 0u);
    bw_u16(&sub2, 1u); bw_u16(&sub2, 1u); bw_u16(&sub2, 3u);
    bw_u16(&sub2, 1u); bw_u16(&sub2, 1u); bw_u16(&sub2, 2u);
    bw_u16(&sub2, 1u); bw_u16(&sub2, 1u); bw_u16(&sub2, 4u);

    buf_w sub3 = {0}; /* ExtensionPos Fmt1 -> Type 1 @ +8 (yP=+55 on cov {3}) */
    bw_u16(&sub3, 1u); bw_u16(&sub3, 1u); bw_u32(&sub3, 8u);
    bw_u16(&sub3, 1u); bw_u16(&sub3, 8u); bw_u16(&sub3, 0x0002u); bw_i16(&sub3, 55);
    bw_u16(&sub3, 1u); bw_u16(&sub3, 1u); bw_u16(&sub3, 3u);

    buf_w sub4 = {0}; /* ExtensionPos Fmt1 -> nested Type 9 (invalid, must be ignored) */
    bw_u16(&sub4, 1u); bw_u16(&sub4, 9u); bw_u32(&sub4, 8u);
    bw_u16(&sub4, 1u); bw_u16(&sub4, 1u); bw_u32(&sub4, 8u);

    buf_w gpos = {0};
    bw_u32(&gpos, 0x00010000u); bw_u16(&gpos, 10u); bw_u16(&gpos, 30u); bw_u16(&gpos, 50u);
    bw_u16(&gpos, 1u); bw_u32(&gpos, IM_OT_TAG('l','a','t','n')); bw_u16(&gpos, 8u);
    bw_u16(&gpos, 4u); bw_u16(&gpos, 0u); bw_u16(&gpos, 0u); bw_u16(&gpos, 0xFFFFu); bw_u16(&gpos, 1u); bw_u16(&gpos, 0u);
    /* FeatureList @ 30 (20B): dist -> 4 lookups [1, 2, 3, 4] (not 0 directly!) */
    bw_u16(&gpos, 1u); bw_u32(&gpos, IM_OT_TAG('d','i','s','t')); bw_u16(&gpos, 8u);
    bw_u16(&gpos, 0u); bw_u16(&gpos, 4u); bw_u16(&gpos, 1u); bw_u16(&gpos, 2u); bw_u16(&gpos, 3u); bw_u16(&gpos, 4u);
    size_t ll = gpos.len;
    bw_u16(&gpos, 5u);
    size_t lp = gpos.len;
    for (int i = 0; i < 5; i++) bw_u16(&gpos, 0u);
    const buf_w *subs[5] = { &sub0, &sub1, &sub2, &sub3, &sub4 };
    const uint16_t types[5] = { 1u, 7u, 8u, 9u, 9u };
    for (int i = 0; i < 5; i++) {
        bw_patch_u16(&gpos, lp + (size_t)i * 2u, (uint16_t)(gpos.len - ll));
        bw_u16(&gpos, types[i]); bw_u16(&gpos, 0u); bw_u16(&gpos, 1u); bw_u16(&gpos, 8u);
        bw_bytes(&gpos, subs[i]->data, subs[i]->len);
    }

    size_t flen = 0;
    uint8_t *fb = build_sfnt(advs, 5u, NULL, NULL, 0u, NULL, 0u, NULL, 0u, gpos.data, gpos.len, NULL, 0u, &flen);
    im_font font; assert(im_font_init(&font, fb, flen));
    im_gsub_glyph gs[5] = { mk_g(1u), mk_g(2u), mk_g(3u), mk_g(2u), mk_g(4u) };
    im_gpos_pos pos[5];
    assert(im_gpos_shape(&font, IM_OT_TAG('l','a','t','n'), 0u, NULL, 0u, true, 16 * IM_ONE, al, gs, 5u, pos, NULL, NULL));
    assert(pos[1].x_advance == -77); /* ContextPos */
    assert(pos[2].y_placement == 55); /* ExtensionPos */
    assert(pos[3].x_advance == -77); /* ChainingContextPos */

    free(fb); bw_free(&sub0); bw_free(&sub1); bw_free(&sub2); bw_free(&sub3); bw_free(&sub4); bw_free(&gpos);
    assert(ta.live == 0);
}

/* ---- Test 10: Legacy kern Format 0 & Format 2, additive & override, vertical ignored, precedence ---- */
static void test_legacy_kern_and_precedence(void) {
    track_alloc ta = {0};
    im_allocator al = make_alloc(&ta);
    uint16_t advs[5] = { 600, 600, 600, 600, 600 };

    /* Build kern table with 4 subtables:
       S0: Format 0 horizontal additive: (1,2)->-40, (2,3)->-30
       S1: Format 0 vertical (cov=0x0000): (1,2)->-999 (MUST be ignored!)
       S2: Format 2 horizontal additive: leftClass(1->row1), rightClass(2->col1), cell(1,1)=-25, default(0,0)=-10
       S3: Format 0 horizontal OVERRIDE (cov=0x0009): (2,3)->-111 (replaces -30!) */
    buf_w s0 = {0};
    bw_u16(&s0, 0u); bw_u16(&s0, 26u); bw_u16(&s0, 0x0001u);
    bw_u16(&s0, 2u); bw_u16(&s0, 12u); bw_u16(&s0, 1u); bw_u16(&s0, 0u);
    bw_u16(&s0, 1u); bw_u16(&s0, 2u); bw_i16(&s0, -40);
    bw_u16(&s0, 2u); bw_u16(&s0, 3u); bw_i16(&s0, -30);

    buf_w s1 = {0};
    bw_u16(&s1, 0u); bw_u16(&s1, 20u); bw_u16(&s1, 0x0000u); /* vertical! */
    bw_u16(&s1, 1u); bw_u16(&s1, 6u); bw_u16(&s1, 0u); bw_u16(&s1, 0u);
    bw_u16(&s1, 1u); bw_u16(&s1, 2u); bw_i16(&s1, -999);

    /* Format 2: header(6) + fmt2_hdr(8) + lcls(6) + rcls(6) + array(8 = 2x2 i16) = 34 bytes.
       lcls @ 14: first=1, n=1, [arr_off+4 = 30]; rcls @ 20: first=2, n=1, [2]; array @ 26: [[-10, 0], [0, -25]] */
    buf_w s2 = {0};
    bw_u16(&s2, 0u); bw_u16(&s2, 34u); bw_u16(&s2, 0x0201u); /* fmt=2, horiz=1 */
    bw_u16(&s2, 4u); bw_u16(&s2, 14u); bw_u16(&s2, 20u); bw_u16(&s2, 26u);
    bw_u16(&s2, 1u); bw_u16(&s2, 1u); bw_u16(&s2, 30u);
    bw_u16(&s2, 2u); bw_u16(&s2, 1u); bw_u16(&s2, 2u);
    bw_i16(&s2, -10); bw_i16(&s2, 0);
    bw_i16(&s2, 0); bw_i16(&s2, -25);

    buf_w s3 = {0};
    bw_u16(&s3, 0u); bw_u16(&s3, 20u); bw_u16(&s3, 0x0009u); /* horiz + override */
    bw_u16(&s3, 1u); bw_u16(&s3, 6u); bw_u16(&s3, 0u); bw_u16(&s3, 0u);
    bw_u16(&s3, 2u); bw_u16(&s3, 3u); bw_i16(&s3, -111);

    buf_w kern = {0};
    bw_u16(&kern, 0u); bw_u16(&kern, 4u);
    bw_bytes(&kern, s0.data, s0.len);
    bw_bytes(&kern, s1.data, s1.len);
    bw_bytes(&kern, s2.data, s2.len);
    bw_bytes(&kern, s3.data, s3.len);

    size_t flen = 0;
    uint8_t *fb = build_sfnt(advs, 5u, NULL, NULL, 0u, NULL, 0u, NULL, 0u, NULL, 0u, kern.data, kern.len, &flen);
    im_font font; assert(im_font_init(&font, fb, flen));
    im_gsub_glyph gs[4] = { mk_g(1u), mk_g(2u), mk_g(3u), mk_g(4u) };
    im_gpos_pos pos[4];
    assert(im_gpos_shape(&font, IM_OT_TAG('l','a','t','n'), 0u, NULL, 0u, true, 16 * IM_ONE, al, gs, 4u, pos, NULL, NULL));
    assert(pos[0].x_advance == -65);  /* -40 (fmt0) + -25 (fmt2) */
    assert(pos[1].x_advance == -111); /* -30 + -10 overridden to -111 */
    assert(pos[2].x_advance == -10);  /* default class (0,0) = -10 */

    /* Explicit kern=0 override suppresses legacy kern too. */
    im_opentype_feature foff = { IM_OT_TAG('k','e','r','n'), 0u };
    assert(im_gpos_shape(&font, IM_OT_TAG('l','a','t','n'), 0u, &foff, 1u, true, 16 * IM_ONE, al, gs, 4u, pos, NULL, NULL));
    assert(pos[0].x_advance == 0 && pos[1].x_advance == 0 && pos[2].x_advance == 0);
    /* enable_kerning=false suppresses legacy kern even if kern=1 feature is passed. */
    im_opentype_feature fon = { IM_OT_TAG('k','e','r','n'), 1u };
    assert(im_gpos_shape(&font, IM_OT_TAG('l','a','t','n'), 0u, &fon, 1u, false, 16 * IM_ONE, al, gs, 4u, pos, NULL, NULL));
    assert(pos[0].x_advance == 0 && pos[1].x_advance == 0);
    free(fb);

    /* When GPOS has active 'kern' (even if pair doesn't match), legacy kern MUST NOT run! */
    buf_w psub = {0};
    bw_u16(&psub, 1u); bw_u16(&psub, 12u); bw_u16(&psub, 0x0004u); bw_u16(&psub, 0u);
    bw_u16(&psub, 1u); bw_u16(&psub, 18u);
    bw_u16(&psub, 1u); bw_u16(&psub, 1u); bw_u16(&psub, 4u); /* cov={4} only */
    bw_u16(&psub, 1u); bw_u16(&psub, 4u); bw_i16(&psub, -5);
    buf_w gpos = {0};
    wrap_simple_gpos(&gpos, IM_OT_TAG('l','a','t','n'), IM_OT_TAG('k','e','r','n'), 2u, 0u, psub.data, psub.len, false, 0u);
    fb = build_sfnt(advs, 5u, NULL, NULL, 0u, NULL, 0u, NULL, 0u, gpos.data, gpos.len, kern.data, kern.len, &flen);
    assert(im_font_init(&font, fb, flen));
    assert(im_gpos_shape(&font, IM_OT_TAG('l','a','t','n'), 0u, NULL, 0u, true, 16 * IM_ONE, al, gs, 4u, pos, NULL, NULL));
    assert(pos[0].x_advance == 0 && pos[1].x_advance == 0); /* legacy kern suppressed! */
    /* On a script ('grek') where GPOS has no active kern, legacy kern DOES fall back: */
    assert(im_gpos_shape(&font, IM_OT_TAG('g','r','e','k'), 0u, NULL, 0u, true, 16 * IM_ONE, al, gs, 4u, pos, NULL, NULL));
    assert(pos[0].x_advance == -65);
    free(fb); bw_free(&psub); bw_free(&gpos);
    bw_free(&s0); bw_free(&s1); bw_free(&s2); bw_free(&s3); bw_free(&kern);
    assert(ta.live == 0);
}

/* ---- Test 11: Op budget exhaustion (0 adjustments succeeded) + extreme overflow under UBSan + OOM ---- */
static void test_budget_overflow_and_oom(void) {
    track_alloc ta = {0};
    im_allocator al = make_alloc(&ta);
    uint16_t advs[4] = { 600, 600, 600, 600 };

    /* Extreme overflow check: SinglePos applying INT16_MAX (32767) and INT16_MIN (-32768) safely. */
    buf_w sub = {0};
    bw_u16(&sub, 1u); bw_u16(&sub, 10u); bw_u16(&sub, 0x0005u);
    bw_i16(&sub, 32767); bw_i16(&sub, -32768);
    bw_u16(&sub, 1u); bw_u16(&sub, 1u); bw_u16(&sub, 1u);
    buf_w gpos = {0};
    wrap_simple_gpos(&gpos, IM_OT_TAG('l','a','t','n'), IM_OT_TAG('d','i','s','t'), 1u, 0u, sub.data, sub.len, false, 0u);
    size_t flen = 0;
    uint8_t *fb = build_sfnt(advs, 4u, NULL, NULL, 0u, NULL, 0u, NULL, 0u, gpos.data, gpos.len, NULL, 0u, &flen);
    im_font font; assert(im_font_init(&font, fb, flen));
    im_gsub_glyph gs[2] = { mk_g(1u), mk_g(1u) };
    im_gpos_pos pos[2];
    assert(im_gpos_shape(&font, IM_OT_TAG('l','a','t','n'), 0u, NULL, 0u, true, 16 * IM_ONE, al, gs, 2u, pos, NULL, NULL));
    assert(pos[0].x_placement == 32767 && pos[0].x_advance == -32768);

    /* OOM at each allocation site returns false with zero leaks. */
    for (int f = 1; f <= 5; f++) {
        ta.calls = 0; ta.fail_at = f;
        bool r = im_gpos_shape(&font, IM_OT_TAG('l','a','t','n'), 0u, NULL, 0u, true, 16 * IM_ONE, al, gs, 2u, pos, NULL, NULL);
        if (f <= 4) assert(!r);
        assert(ta.live == 0);
    }
    ta.fail_at = 0;
    free(fb); bw_free(&sub); bw_free(&gpos);

    /* Budget exhaustion where NO adjustment succeeds: 100 lookups x 200 subtables on 20 glyphs (>65536 ops)
       plus a legacy kern table that MUST NOT be applied after exhaustion! */
    buf_w kern = {0};
    bw_u16(&kern, 0u); bw_u16(&kern, 1u);
    bw_u16(&kern, 0u); bw_u16(&kern, 20u); bw_u16(&kern, 0x0001u);
    bw_u16(&kern, 1u); bw_u16(&kern, 6u); bw_u16(&kern, 0u); bw_u16(&kern, 0u);
    bw_u16(&kern, 1u); bw_u16(&kern, 1u); bw_i16(&kern, -99);

    buf_w egpos = {0};
    bw_u32(&egpos, 0x00010000u); bw_u16(&egpos, 10u); bw_u16(&egpos, 30u); bw_u16(&egpos, 256u);
    bw_u16(&egpos, 1u); bw_u32(&egpos, IM_OT_TAG('l','a','t','n')); bw_u16(&egpos, 8u);
    bw_u16(&egpos, 4u); bw_u16(&egpos, 0u); bw_u16(&egpos, 0u); bw_u16(&egpos, 0xFFFFu); bw_u16(&egpos, 1u); bw_u16(&egpos, 0u);
    /* FeatureList @ 30: dist -> 100 lookups [0..99] */
    bw_u16(&egpos, 1u); bw_u32(&egpos, IM_OT_TAG('d','i','s','t')); bw_u16(&egpos, 8u);
    bw_u16(&egpos, 0u); bw_u16(&egpos, 100u);
    for (uint16_t i = 0; i < 100u; i++) bw_u16(&egpos, i);
    while (egpos.len < 256u) bw_u8(&egpos, 0u);
    /* LookupList @ 240: 100 lookups all pointing to 1 shared lookup with 50 empty subtables (cov={3}, never matches gid 1) */
    size_t ll = egpos.len;
    bw_u16(&egpos, 100u);
    uint16_t shared_lkp_rel = (uint16_t)(2u + 100u * 2u);
    for (uint16_t i = 0; i < 100u; i++) bw_u16(&egpos, shared_lkp_rel);
    assert(egpos.len - ll == shared_lkp_rel);
    bw_u16(&egpos, 1u); bw_u16(&egpos, 0u); bw_u16(&egpos, 50u);
    uint16_t sub_rel = (uint16_t)(6u + 50u * 2u);
    for (uint16_t i = 0; i < 50u; i++) bw_u16(&egpos, sub_rel);
    /* Unmatched SinglePos subtable (cov={3}) */
    bw_u16(&egpos, 1u); bw_u16(&egpos, 8u); bw_u16(&egpos, 0x0004u); bw_i16(&egpos, -10);
    bw_u16(&egpos, 1u); bw_u16(&egpos, 1u); bw_u16(&egpos, 3u);

    fb = build_sfnt(advs, 4u, NULL, NULL, 0u, NULL, 0u, NULL, 0u, egpos.data, egpos.len, kern.data, kern.len, &flen);
    assert(im_font_init(&font, fb, flen));
    im_gsub_glyph seq20[20];
    im_gpos_pos pos20[20];
    for (int i = 0; i < 20; i++) seq20[i] = mk_g(1u);
    uint32_t ops = 0u;
    bool exh = false;
    assert(im_gpos_shape(&font, IM_OT_TAG('l','a','t','n'), 0u, NULL, 0u, true, 16 * IM_ONE, al, seq20, 20u, pos20, &ops, &exh));
    assert(exh == true && ops == IM_GPOS_MIN_OP_BUDGET);
    for (int i = 0; i < 20; i++) {
        assert(pos20[i].x_advance == 0 && pos20[i].x_placement == 0 && pos20[i].y_placement == 0);
    }
    free(fb); bw_free(&egpos); bw_free(&kern);
    assert(ta.live == 0);
}

/* ---- Test 12: Paragraph + im_text_layout integration (GPOS-only font, pixel parity, caret, colour-split, soft-hyphen, wrap/trim pullback, letter_spacing, OOM rollback) ---- */
static void test_paragraph_and_text_integration(void) {
    track_alloc ta = {0};
    im_allocator al = make_alloc(&ta);
    /* Map: ' '(0x20)->4, 'A'(0x41)->1, 'V'(0x56)->2, U+0301(mark)->3, U+2026(ellipsis)->4 */
    uint16_t advs[5] = { 500, 600, 600, 0, 300 };
    uint32_t cps[5] = { 0x0020u, 0x0041u, 0x0056u, 0x0301u, 0x2026u };
    uint16_t gids[5] = { 4u, 1u, 2u, 3u, 4u };

    /* GDEF: 1,2=Base(1), 3=Mark(3) */
    buf_w gdef = {0};
    bw_u32(&gdef, 0x00010000u); bw_u16(&gdef, 12u); bw_u16(&gdef, 0u); bw_u16(&gdef, 0u); bw_u16(&gdef, 0u);
    bw_u16(&gdef, 1u); bw_u16(&gdef, 1u); bw_u16(&gdef, 3u); bw_u16(&gdef, 1u); bw_u16(&gdef, 1u); bw_u16(&gdef, 3u);

    /* GPOS (NO GSUB!): L0=PairPos(kern: 'A','V' -> -200, 'A',' ' -> -200), L1=MarkToBase(mark: 3 on 1 -> base(300, 500), mark(100, 200)) */
    buf_w s0 = {0};
    bw_u16(&s0, 1u); bw_u16(&s0, 12u); bw_u16(&s0, 0x0004u); bw_u16(&s0, 0u);
    bw_u16(&s0, 1u); bw_u16(&s0, 18u);
    bw_u16(&s0, 1u); bw_u16(&s0, 1u); bw_u16(&s0, 1u);
    bw_u16(&s0, 2u); bw_u16(&s0, 2u); bw_i16(&s0, -200); bw_u16(&s0, 4u); bw_i16(&s0, -200);

    buf_w s1 = {0};
    bw_u16(&s1, 1u); bw_u16(&s1, 12u); bw_u16(&s1, 18u); bw_u16(&s1, 1u); bw_u16(&s1, 24u); bw_u16(&s1, 36u);
    bw_u16(&s1, 1u); bw_u16(&s1, 1u); bw_u16(&s1, 3u);
    bw_u16(&s1, 1u); bw_u16(&s1, 1u); bw_u16(&s1, 1u);
    bw_u16(&s1, 1u); bw_u16(&s1, 0u); bw_u16(&s1, 6u); bw_u16(&s1, 1u); bw_i16(&s1, 100); bw_i16(&s1, 200);
    bw_u16(&s1, 1u); bw_u16(&s1, 4u); bw_u16(&s1, 1u); bw_i16(&s1, 300); bw_i16(&s1, 500);

    buf_w gpos = {0};
    bw_u32(&gpos, 0x00010000u); bw_u16(&gpos, 10u); bw_u16(&gpos, 32u); bw_u16(&gpos, 58u);
    bw_u16(&gpos, 1u); bw_u32(&gpos, IM_OT_TAG('l','a','t','n')); bw_u16(&gpos, 8u);
    bw_u16(&gpos, 4u); bw_u16(&gpos, 0u); bw_u16(&gpos, 0u); bw_u16(&gpos, 0xFFFFu); bw_u16(&gpos, 2u); bw_u16(&gpos, 0u); bw_u16(&gpos, 1u);
    bw_u16(&gpos, 2u);
    bw_u32(&gpos, IM_OT_TAG('k','e','r','n')); bw_u16(&gpos, 14u);
    bw_u32(&gpos, IM_OT_TAG('m','a','r','k')); bw_u16(&gpos, 20u);
    bw_u16(&gpos, 0u); bw_u16(&gpos, 1u); bw_u16(&gpos, 0u);
    bw_u16(&gpos, 0u); bw_u16(&gpos, 1u); bw_u16(&gpos, 1u);
    size_t ll = gpos.len;
    bw_u16(&gpos, 2u);
    size_t lp = gpos.len;
    bw_u16(&gpos, 0u); bw_u16(&gpos, 0u);
    bw_patch_u16(&gpos, lp + 0u, (uint16_t)(gpos.len - ll));
    bw_u16(&gpos, 2u); bw_u16(&gpos, 0u); bw_u16(&gpos, 1u); bw_u16(&gpos, 8u); bw_bytes(&gpos, s0.data, s0.len);
    bw_patch_u16(&gpos, lp + 2u, (uint16_t)(gpos.len - ll));
    bw_u16(&gpos, 4u); bw_u16(&gpos, 0u); bw_u16(&gpos, 1u); bw_u16(&gpos, 8u); bw_bytes(&gpos, s1.data, s1.len);

    size_t flen = 0;
    uint8_t *fb = build_sfnt(advs, 5u, cps, gids, 5u, gdef.data, gdef.len, NULL, 0u, gpos.data, gpos.len, NULL, 0u, &flen);
    im_font font; assert(im_font_init(&font, fb, flen));

    /* (a) Pixel-identical rendering of marked string "A\xCC\x81" through im_paragraph_draw AND im_text_layout_draw! */
    const char *mstr = "A\xCC\x81";
    size_t mlen = strlen(mstr);
    im_para_run pr = {0};
    pr.byte_start = 0u; pr.byte_end = (uint32_t)mlen; pr.font = &font; pr.font_size = 20 * IM_ONE;
    pr.color = 0xFFFFFFFFu; pr.kerning = true; pr.letter_spacing = 4 * IM_ONE; /* tracking must NOT shift attached mark! */
    im_para_style ps = {0};
    im_paragraph para;
    assert(im_paragraph_build(&para, al, mstr, mlen, &pr, 1u, &ps));
    assert(para.glyph_count == 2u);
    /* Mark x_offset = (-400/1000)*20px = -8px, y_offset = (+300/1000)*20px = +6px; logical pen x of mark = 12px (no tracking!). */
    assert(para.glyphs[1].x == 12 * IM_ONE);
    assert(para.glyphs[1].x_offset == -8 * IM_ONE && para.glyphs[1].y_offset == 6 * IM_ONE);

    im_text_style ts = {0};
    ts.font = &font; ts.font_size = 20 * IM_ONE; ts.color = 0xFFFFFFFFu; ts.kerning = true; ts.letter_spacing = 4 * IM_ONE;
    im_text_layout tl;
    assert(im_text_layout_build(&tl, al, mstr, mlen, &ts));
    assert(tl.glyph_count == 2u);
    assert(tl.glyphs[1].x == 12 * IM_ONE && tl.glyphs[1].x_offset == -8 * IM_ONE && tl.glyphs[1].y_offset == 6 * IM_ONE);

    uint32_t px1[64 * 40], px2[64 * 40];
    memset(px1, 0, sizeof(px1)); memset(px2, 0, sizeof(px2));
    im_surface surf1 = { .pixels = px1, .width = 64, .height = 40, .stride = 64, .scale = IM_ONE };
    im_surface surf2 = { .pixels = px2, .width = 64, .height = 40, .stride = 64, .scale = IM_ONE };
    assert(im_paragraph_draw(&surf1, al, &para, 4 * IM_ONE, 4 * IM_ONE));
    assert(im_text_layout_draw(&surf2, al, &tl, &ts, 4 * IM_ONE, 4 * IM_ONE));
    assert(memcmp(px1, px2, sizeof(px1)) == 0);
    int non_zero = 0;
    for (int i = 0; i < 64 * 40; i++) if (px1[i]) non_zero++;
    assert(non_zero > 0);
    im_text_layout_destroy(&tl);

    /* (b) OOM rollback on im_paragraph_edit leaves existing para intact and drawable! */
    im_para_run er = pr; er.byte_start = 0u; er.byte_end = 1u;
    ta.calls = 0; ta.fail_at = 1;
    assert(!im_paragraph_edit(&para, 0u, 1u, "V", 1u, &er, 1u));
    ta.fail_at = 0;
    assert(para.glyph_count == 2u && para.glyphs[1].y_offset == 6 * IM_ONE);
    uint32_t px_after[64 * 40];
    memset(px_after, 0, sizeof(px_after));
    im_surface surf_after = { .pixels = px_after, .width = 64, .height = 40, .stride = 64, .scale = IM_ONE };
    assert(im_paragraph_draw(&surf_after, al, &para, 4 * IM_ONE, 4 * IM_ONE));
    assert(memcmp(px1, px_after, sizeof(px1)) == 0);
    im_paragraph_destroy(&para);

    /* (c) Colour-only split "AV" shares GPOS kerning (-200 -> 400 = 8px) AND honors kern=0 override! */
    im_para_run cr[2] = { pr, pr };
    cr[0].byte_start = 0u; cr[0].byte_end = 1u; cr[0].color = 0xFFFF0000u; cr[0].letter_spacing = 0;
    cr[1].byte_start = 1u; cr[1].byte_end = 2u; cr[1].color = 0xFF00FF00u; cr[1].letter_spacing = 0;
    assert(im_paragraph_build(&para, al, "AV", 2u, cr, 2u, &ps));
    assert(para.glyph_count == 2u && para.glyphs[0].advance == 8 * IM_ONE);
    im_paragraph_destroy(&para);

    im_opentype_feature k_off = { IM_OT_TAG('k','e','r','n'), 0u };
    cr[0].features = &k_off; cr[0].feature_count = 1u;
    cr[1].features = &k_off; cr[1].feature_count = 1u;
    assert(im_paragraph_build(&para, al, "AV", 2u, cr, 2u, &ps));
    assert(para.glyph_count == 2u && para.glyphs[0].advance == 12 * IM_ONE);
    im_paragraph_destroy(&para);

    /* (d) Unbroken soft hyphen "A\xC2\xADV" still kerns ('A' advance = 8px)! */
    const char *shy = "A\xC2\xADV";
    pr.byte_start = 0u; pr.byte_end = (uint32_t)strlen(shy); pr.letter_spacing = 0;
    assert(im_paragraph_build(&para, al, shy, strlen(shy), &pr, 1u, &ps));
    assert(para.glyph_count == 2u && para.glyphs[0].advance == 8 * IM_ONE);
    im_paragraph_destroy(&para);

    /* (e) Wrapped line where breaking "AV" removes -200 kern (growing 'A' from 8px to 12px):
       with max_width = 10px, "AV" cannot fit on line 1 (8+12=20>10), and when broken after 'A',
       'A' is oversized (12>10) so single-grapheme exception keeps 'A' on line 1 and 'V' on line 2!
       With "AA V" (A=12, A+V=8+12) and max_width = 20px, "AAV" has width 12+8+12=32 -> break before V gives "AA" (24>20) -> retreats to "A" (12<=20)! */
    const char *wrap_s = "AAV";
    pr.byte_start = 0u; pr.byte_end = 3u;
    ps.max_width = 20 * IM_ONE;
    ps.wrap = IM_PARA_WRAP;
    assert(im_paragraph_build(&para, al, wrap_s, 3u, &pr, 1u, &ps));
    assert(para.line_count >= 2u);
    assert(para.lines[0].width <= 20 * IM_ONE);
    im_paragraph_destroy(&para);

    /* (e2) No-wrap & wrapped MaxLines=1 & word-ellipsis post-reshape pullback:
       In "AAV", before reshaping 'A'(12px) + 'A'(kerned before 'V' = 8px) = 20px; + ellipsis(6px) = 26px <= 28px!
       After reshaping "AA" without 'V', 'A'(12px) + 'A'(12px) = 24px; + ellipsis(6px) = 30px > 28px!
       Post-reshape revalidation MUST retreat from "AA" to "A", giving 12px + 6px = 18px <= 28px (2 glyphs: 'A' + '…')! */
    pr.byte_start = 0u; pr.byte_end = 3u;
    ps.max_width = 28 * IM_ONE;
    ps.wrap = IM_PARA_NO_WRAP;
    ps.trim = IM_PARA_TRIM_CHAR_ELLIPSIS;
    assert(im_paragraph_build(&para, al, "AAV", 3u, &pr, 1u, &ps));
    assert(para.line_count == 1u);
    assert(para.glyph_count == 2u && para.glyphs[0].glyph_id == 1u && para.glyphs[1].is_ellipsis);
    assert(para.lines[0].width == 18 * IM_ONE);
    im_paragraph_destroy(&para);

    /* Wrapped MaxLines=1 character-ellipsis pullback on "AAV" with max_width=28px (28 < 32 so wraps/trims): */
    ps.max_width = 28 * IM_ONE;
    ps.max_lines = 1u;
    ps.wrap = IM_PARA_WRAP;
    ps.trim = IM_PARA_TRIM_CHAR_ELLIPSIS;
    assert(im_paragraph_build(&para, al, "AAV", 3u, &pr, 1u, &ps));
    assert(para.line_count == 1u);
    assert(para.glyph_count == 2u && para.glyphs[0].glyph_id == 1u && para.glyphs[1].is_ellipsis);
    assert(para.lines[0].width == 18 * IM_ONE);
    im_paragraph_destroy(&para);

    /* Word-ellipsis pullback crossing a legal word boundary on "A A V":
       PairPos('A',' ') = -200 (-4px), so before reshape: 'A'(8) + ' '(6) + 'A'(8) = 22px + '…'(6) = 28px <= 30px!
       Initial word cut at legal break after "A A" picks "A A"; after reshaping "A A" without the trailing ' ',
       the second 'A' loses its -4px kern and grows to 12px: 'A'(8) + ' '(6) + 'A'(12) = 26px + '…'(6) = 32px > 30px!
       Post-reshape word-ellipsis pullback MUST retreat to "A"+"…" = 12px + 6px = 18px <= 30px! */
    pr.byte_start = 0u; pr.byte_end = 5u;
    ps.max_width = 30 * IM_ONE;
    ps.max_lines = 1u;
    ps.wrap = IM_PARA_NO_WRAP;
    ps.trim = IM_PARA_TRIM_WORD_ELLIPSIS;
    assert(im_paragraph_build(&para, al, "A A V", 5u, &pr, 1u, &ps));
    assert(para.line_count == 1u);
    assert(para.glyph_count == 2u && para.glyphs[0].glyph_id == 1u && para.glyphs[1].is_ellipsis);
    assert(para.lines[0].width == 18 * IM_ONE);
    im_paragraph_destroy(&para);

    /* (f) Mixed script detection: ASCII '[' and '_' return DFLT so Greek + '[' + Greek stays in one segment! */
    assert(im_gsub_detect_script('[') == IM_OT_TAG('D','F','L','T'));
    assert(im_gsub_detect_script('_') == IM_OT_TAG('D','F','L','T'));
    assert(im_gsub_detect_script(0x03B1u) == IM_OT_TAG('g','r','e','k'));

    free(fb); bw_free(&gdef); bw_free(&gpos); bw_free(&s0); bw_free(&s1);
    assert(ta.live == 0);
}

/* ---- Test 13: Round 1 regressions (Device ppem=0 & PairSet base, 3-glyph cursive, cycle exhaustion,
   legacy override + GPOS dist, invalid GPOS kern lookup fallback, Context/Chaining Format 1 & 2) ---- */
static void test_round1_regressions(void) {
    track_alloc ta = {0};
    im_allocator al = make_alloc(&ta);
    uint16_t advs[5] = { 500, 600, 600, 600, 600 };

    /* (a) PairPos Format 1 Device table offset relative to PairSet + ppem=0 (<0.5px) division-by-zero guard! */
    buf_w psub = {0};
    /* PairPosFmt1: fmt=1 cov@12 vf1=0x0014(xA + xPlaDev) vf2=0 psetCnt=1 pset0@18 */
    bw_u16(&psub, 1u); bw_u16(&psub, 12u); bw_u16(&psub, 0x0014u); bw_u16(&psub, 0u);
    bw_u16(&psub, 1u); bw_u16(&psub, 18u);
    /* cov @ 12 (6B): {1} */
    bw_u16(&psub, 1u); bw_u16(&psub, 1u); bw_u16(&psub, 1u);
    /* PairSet @ 18: pvCnt=1, second=2, xA=-50, xPlaDev=8 (relative to PairSet@18 -> Device@26!) */
    bw_u16(&psub, 1u); bw_u16(&psub, 2u); bw_i16(&psub, -50); bw_u16(&psub, 8u);
    /* Device @ 26 (startSize=0, endSize=16, deltaFormat=3 (8-bit), delta[0]=+2, delta[16]=+2) */
    bw_u16(&psub, 0u); bw_u16(&psub, 16u); bw_u16(&psub, 3u);
    for (int w = 0; w < 9; w++) bw_u16(&psub, 0x0202u);

    buf_w gpos = {0};
    wrap_simple_gpos(&gpos, IM_OT_TAG('l','a','t','n'), IM_OT_TAG('k','e','r','n'), 2u, 0u, psub.data, psub.len, false, 0u);
    size_t flen = 0;
    uint8_t *fb = build_sfnt(advs, 5u, NULL, NULL, 0u, NULL, 0u, NULL, 0u, gpos.data, gpos.len, NULL, 0u, &flen);
    im_font font; assert(im_font_init(&font, fb, flen));
    im_gsub_glyph gs2[2] = { mk_g(1u), mk_g(2u) };
    im_gpos_pos pos2[2];
    /* Sub-0.5px font size (rounds to ppem=0): must NOT divide by zero! */
    assert(im_gpos_shape(&font, IM_OT_TAG('l','a','t','n'), 0u, NULL, 0u, true, 1, al, gs2, 2u, pos2, NULL, NULL));
    assert(pos2[0].x_advance == -50 && pos2[0].x_placement == 0);
    /* At 16px: Device delta=+2px * 1000/16 = +125 font units! */
    assert(im_gpos_shape(&font, IM_OT_TAG('l','a','t','n'), 0u, NULL, 0u, true, 16 * IM_ONE, al, gs2, 2u, pos2, NULL, NULL));
    assert(pos2[0].x_advance == -50 && pos2[0].x_placement == 125);
    free(fb); bw_free(&psub); bw_free(&gpos);

    /* (b) 3-glyph CursivePos horizontal alignment: g1 exit=(400,0), g2 entry=(50,0) exit=(450,0), g3 entry=(20,0).
       g2 shifts x_place=-50, so its shifted exit is 450-50=400 -> g2.x_adv = 400 - 600 = -200! */
    buf_w csub = {0};
    bw_u16(&csub, 1u); bw_u16(&csub, 18u); bw_u16(&csub, 3u);
    bw_u16(&csub, 0u); bw_u16(&csub, 28u);  /* g1: exit@28 */
    bw_u16(&csub, 34u); bw_u16(&csub, 40u); /* g2: entry@34, exit@40 */
    bw_u16(&csub, 46u); bw_u16(&csub, 0u);  /* g3: entry@46 */
    bw_u16(&csub, 1u); bw_u16(&csub, 3u); bw_u16(&csub, 1u); bw_u16(&csub, 2u); bw_u16(&csub, 3u);
    bw_u16(&csub, 1u); bw_i16(&csub, 400); bw_i16(&csub, 0);
    bw_u16(&csub, 1u); bw_i16(&csub, 50);  bw_i16(&csub, 0);
    bw_u16(&csub, 1u); bw_i16(&csub, 450); bw_i16(&csub, 0);
    bw_u16(&csub, 1u); bw_i16(&csub, 20);  bw_i16(&csub, 0);
    wrap_simple_gpos(&gpos, IM_OT_TAG('a','r','a','b'), IM_OT_TAG('c','u','r','s'), 3u, 0u, csub.data, csub.len, false, 0u);
    fb = build_sfnt(advs, 5u, NULL, NULL, 0u, NULL, 0u, NULL, 0u, gpos.data, gpos.len, NULL, 0u, &flen);
    assert(im_font_init(&font, fb, flen));
    im_gsub_glyph gs3[3] = { mk_g(1u), mk_g(2u), mk_g(3u) };
    im_gpos_pos pos3[3];
    assert(im_gpos_shape(&font, IM_OT_TAG('a','r','a','b'), 0u, NULL, 0u, true, 16 * IM_ONE, al, gs3, 3u, pos3, NULL, NULL));
    assert(pos3[0].x_advance == -200); /* 400 - 600 */
    assert(pos3[1].x_placement == -50 && pos3[1].x_advance == -200); /* (450 + -50) - 600 = -200 */
    assert(pos3[2].x_placement == -20);
    free(fb); bw_free(&gpos);

    /* (c) Opposing cursive cycle (L0 LTR g2->g1, L1 RTL g1->g2): must deterministically exhaust and zero output! */
    bw_u32(&gpos, 0x00010000u); bw_u16(&gpos, 10u); bw_u16(&gpos, 30u); bw_u16(&gpos, 46u);
    bw_u16(&gpos, 1u); bw_u32(&gpos, IM_OT_TAG('a','r','a','b')); bw_u16(&gpos, 8u);
    bw_u16(&gpos, 4u); bw_u16(&gpos, 0u); bw_u16(&gpos, 0u); bw_u16(&gpos, 0xFFFFu); bw_u16(&gpos, 1u); bw_u16(&gpos, 0u);
    bw_u16(&gpos, 1u); bw_u32(&gpos, IM_OT_TAG('c','u','r','s')); bw_u16(&gpos, 8u);
    bw_u16(&gpos, 0u); bw_u16(&gpos, 2u); bw_u16(&gpos, 0u); bw_u16(&gpos, 1u);
    size_t ll = gpos.len;
    bw_u16(&gpos, 2u); size_t lp = gpos.len; bw_u16(&gpos, 0u); bw_u16(&gpos, 0u);
    bw_patch_u16(&gpos, lp + 0u, (uint16_t)(gpos.len - ll));
    bw_u16(&gpos, 3u); bw_u16(&gpos, 0x0000u); bw_u16(&gpos, 1u); bw_u16(&gpos, 8u); bw_bytes(&gpos, csub.data, csub.len);
    bw_patch_u16(&gpos, lp + 2u, (uint16_t)(gpos.len - ll));
    bw_u16(&gpos, 3u); bw_u16(&gpos, 0x0001u); bw_u16(&gpos, 1u); bw_u16(&gpos, 8u); bw_bytes(&gpos, csub.data, csub.len);
    fb = build_sfnt(advs, 5u, NULL, NULL, 0u, NULL, 0u, NULL, 0u, gpos.data, gpos.len, NULL, 0u, &flen);
    assert(im_font_init(&font, fb, flen));
    bool exh = false;
    assert(im_gpos_shape(&font, IM_OT_TAG('a','r','a','b'), 0u, NULL, 0u, true, 16 * IM_ONE, al, gs2, 2u, pos2, NULL, &exh));
    assert(exh == true && pos2[0].x_advance == 0 && pos2[1].x_placement == 0);
    free(fb); bw_free(&csub); bw_free(&gpos);

    /* (d) Legacy override kern preserves unrelated GPOS 'dist' (+100) AND invalid GPOS 'kern' lookup (99) falls back to legacy kern (-30)! */
    buf_w dsub = {0};
    bw_u16(&dsub, 1u); bw_u16(&dsub, 8u); bw_u16(&dsub, 0x0004u); bw_i16(&dsub, 100);
    bw_u16(&dsub, 1u); bw_u16(&dsub, 1u); bw_u16(&dsub, 1u);
    bw_u32(&gpos, 0x00010000u); bw_u16(&gpos, 10u); bw_u16(&gpos, 32u); bw_u16(&gpos, 58u);
    bw_u16(&gpos, 1u); bw_u32(&gpos, IM_OT_TAG('l','a','t','n')); bw_u16(&gpos, 8u);
    bw_u16(&gpos, 4u); bw_u16(&gpos, 0u); bw_u16(&gpos, 0u); bw_u16(&gpos, 0xFFFFu); bw_u16(&gpos, 2u); bw_u16(&gpos, 0u); bw_u16(&gpos, 1u);
    bw_u16(&gpos, 2u);
    bw_u32(&gpos, IM_OT_TAG('d','i','s','t')); bw_u16(&gpos, 14u);
    bw_u32(&gpos, IM_OT_TAG('k','e','r','n')); bw_u16(&gpos, 20u);
    bw_u16(&gpos, 0u); bw_u16(&gpos, 1u); bw_u16(&gpos, 0u);
    bw_u16(&gpos, 0u); bw_u16(&gpos, 1u); bw_u16(&gpos, 99u); /* invalid lookup index! */
    bw_u16(&gpos, 1u); bw_u16(&gpos, 4u);
    bw_u16(&gpos, 1u); bw_u16(&gpos, 0u); bw_u16(&gpos, 1u); bw_u16(&gpos, 8u); bw_bytes(&gpos, dsub.data, dsub.len);

    buf_w kern = {0};
    bw_u16(&kern, 0u); bw_u16(&kern, 1u);
    bw_u16(&kern, 0u); bw_u16(&kern, 20u); bw_u16(&kern, 0x0009u); /* horiz + override */
    bw_u16(&kern, 1u); bw_u16(&kern, 6u); bw_u16(&kern, 0u); bw_u16(&kern, 0u);
    bw_u16(&kern, 1u); bw_u16(&kern, 2u); bw_i16(&kern, -30);

    fb = build_sfnt(advs, 5u, NULL, NULL, 0u, NULL, 0u, NULL, 0u, gpos.data, gpos.len, kern.data, kern.len, &flen);
    assert(im_font_init(&font, fb, flen));
    assert(im_gpos_shape(&font, IM_OT_TAG('l','a','t','n'), 0u, NULL, 0u, true, 16 * IM_ONE, al, gs2, 2u, pos2, NULL, NULL));
    assert(pos2[0].x_advance == 70); /* +100 (GPOS dist) + -30 (legacy kern override) = +70! */
    free(fb); bw_free(&dsub); bw_free(&gpos); bw_free(&kern);

    /* (e) ContextPos Format 1 (glyph rule) & Format 2 (class rule), plus ChainingContextPos Format 1 & Format 2! */
    {
        /* L0 = SinglePos (xA = -33 on cov {2}).
           L1 = ContextPos Fmt1: cov{1}, rule [1, 2] -> L0 at seq 1.
           L2 = ContextPos Fmt2: cov{1}, classDef(1->1, 2->2), rule [cls1, cls2] -> L0 at seq 1.
           L3 = ChainingContextPos Fmt1: cov{2}, back=[3], in=[2], look=[4] -> L0 at seq 0.
           L4 = ChainingContextPos Fmt2: cov{2}, classDef(3->1, 2->1, 4->1), back=[cls1], in=[cls1], look=[cls1] -> L0 at seq 0. */
        buf_w s0 = {0};
        bw_u16(&s0, 1u); bw_u16(&s0, 8u); bw_u16(&s0, 0x0004u); bw_i16(&s0, -33);
        bw_u16(&s0, 1u); bw_u16(&s0, 1u); bw_u16(&s0, 2u);

        /* ContextPos Fmt1: fmt=1 cov@8 cnt=1 rset0@14; cov={1}@8(6B); rset@14: cnt=1 rule@4; rule@18: gcnt=2 pcnt=1 in1=2 rec=(1,0) */
        buf_w s1 = {0};
        bw_u16(&s1, 1u); bw_u16(&s1, 8u); bw_u16(&s1, 1u); bw_u16(&s1, 14u);
        bw_u16(&s1, 1u); bw_u16(&s1, 1u); bw_u16(&s1, 1u);
        bw_u16(&s1, 1u); bw_u16(&s1, 4u);
        bw_u16(&s1, 2u); bw_u16(&s1, 1u); bw_u16(&s1, 2u); bw_u16(&s1, 1u); bw_u16(&s1, 0u);

        /* ContextPos Fmt2: fmt=2 cov@12 cd@18 cnt=2 cset0=0 cset1@28; cov={1}@12(6B); cd@18(10B): fmt1 start=1 cnt=2 [1,2]; cset1@28: cnt=1 rule@4; rule: gcnt=2 pcnt=1 cls1=2 rec=(1,0) */
        buf_w s2 = {0};
        bw_u16(&s2, 2u); bw_u16(&s2, 12u); bw_u16(&s2, 18u); bw_u16(&s2, 2u); bw_u16(&s2, 0u); bw_u16(&s2, 28u);
        bw_u16(&s2, 1u); bw_u16(&s2, 1u); bw_u16(&s2, 1u);
        bw_u16(&s2, 1u); bw_u16(&s2, 1u); bw_u16(&s2, 2u); bw_u16(&s2, 1u); bw_u16(&s2, 2u);
        bw_u16(&s2, 1u); bw_u16(&s2, 4u);
        bw_u16(&s2, 2u); bw_u16(&s2, 1u); bw_u16(&s2, 2u); bw_u16(&s2, 1u); bw_u16(&s2, 0u);

        /* ChainingContextPos Fmt1: fmt=1 cov@8 cnt=1 rset0@14; cov={2}@8(6B); rset@14: cnt=1 rule@4; rule: bcnt=1 [3], icnt=1, lcnt=1 [4], pcnt=1 rec=(0,0) */
        buf_w s3 = {0};
        bw_u16(&s3, 1u); bw_u16(&s3, 8u); bw_u16(&s3, 1u); bw_u16(&s3, 14u);
        bw_u16(&s3, 1u); bw_u16(&s3, 1u); bw_u16(&s3, 2u);
        bw_u16(&s3, 1u); bw_u16(&s3, 4u);
        bw_u16(&s3, 1u); bw_u16(&s3, 3u); bw_u16(&s3, 1u); bw_u16(&s3, 1u); bw_u16(&s3, 4u);
        bw_u16(&s3, 1u); bw_u16(&s3, 0u); bw_u16(&s3, 0u);

        /* ChainingContextPos Fmt2: fmt=2 cov@16 bcd@22 icd@22 lcd@22 cnt=2 cset0=0 cset1@36; cov={2}@16(6B);
           cd@22(14B): fmt1 start=1 cnt=4 [0,1,1,1] (gids 2,3,4->cls1); cset1@36: cnt=1 rule@4; rule: bcnt=1[1] icnt=1 lcnt=1[1] pcnt=1 rec=(0,0) */
        buf_w s4 = {0};
        bw_u16(&s4, 2u); bw_u16(&s4, 16u); bw_u16(&s4, 22u); bw_u16(&s4, 22u); bw_u16(&s4, 22u);
        bw_u16(&s4, 2u); bw_u16(&s4, 0u); bw_u16(&s4, 36u);
        bw_u16(&s4, 1u); bw_u16(&s4, 1u); bw_u16(&s4, 2u);
        bw_u16(&s4, 1u); bw_u16(&s4, 1u); bw_u16(&s4, 4u); bw_u16(&s4, 0u); bw_u16(&s4, 1u); bw_u16(&s4, 1u); bw_u16(&s4, 1u);
        bw_u16(&s4, 1u); bw_u16(&s4, 4u);
        bw_u16(&s4, 1u); bw_u16(&s4, 1u); bw_u16(&s4, 1u); bw_u16(&s4, 1u); bw_u16(&s4, 1u);
        bw_u16(&s4, 1u); bw_u16(&s4, 0u); bw_u16(&s4, 0u);

        bw_u32(&gpos, 0x00010000u); bw_u16(&gpos, 10u); bw_u16(&gpos, 30u); bw_u16(&gpos, 50u);
        bw_u16(&gpos, 1u); bw_u32(&gpos, IM_OT_TAG('l','a','t','n')); bw_u16(&gpos, 8u);
        bw_u16(&gpos, 4u); bw_u16(&gpos, 0u); bw_u16(&gpos, 0u); bw_u16(&gpos, 0xFFFFu); bw_u16(&gpos, 1u); bw_u16(&gpos, 0u);
        bw_u16(&gpos, 1u); bw_u32(&gpos, IM_OT_TAG('d','i','s','t')); bw_u16(&gpos, 8u);
        bw_u16(&gpos, 0u); bw_u16(&gpos, 4u); bw_u16(&gpos, 1u); bw_u16(&gpos, 2u); bw_u16(&gpos, 3u); bw_u16(&gpos, 4u);
        size_t cll = gpos.len; bw_u16(&gpos, 5u); size_t clp = gpos.len;
        for (int i = 0; i < 5; i++) bw_u16(&gpos, 0u);
        const buf_w *cs[5] = { &s0, &s1, &s2, &s3, &s4 };
        const uint16_t ct[5] = { 1u, 7u, 7u, 8u, 8u };
        for (int i = 0; i < 5; i++) {
            bw_patch_u16(&gpos, clp + (size_t)i * 2u, (uint16_t)(gpos.len - cll));
            bw_u16(&gpos, ct[i]); bw_u16(&gpos, 0u); bw_u16(&gpos, 1u); bw_u16(&gpos, 8u);
            bw_bytes(&gpos, cs[i]->data, cs[i]->len);
        }
        fb = build_sfnt(advs, 5u, NULL, NULL, 0u, NULL, 0u, NULL, 0u, gpos.data, gpos.len, NULL, 0u, &flen);
        assert(im_font_init(&font, fb, flen));
        im_gsub_glyph seq5[5] = { mk_g(1u), mk_g(2u), mk_g(3u), mk_g(2u), mk_g(4u) };
        im_gpos_pos p5[5];
        assert(im_gpos_shape(&font, IM_OT_TAG('l','a','t','n'), 0u, NULL, 0u, true, 16 * IM_ONE, al, seq5, 5u, p5, NULL, NULL));
        assert(p5[1].x_advance == -66); /* ContextPos Fmt1 (-33) + Fmt2 (-33) */
        assert(p5[3].x_advance == -66); /* ChainingContextPos Fmt1 (-33) + Fmt2 (-33) */
        free(fb); bw_free(&s0); bw_free(&s1); bw_free(&s2); bw_free(&s3); bw_free(&s4); bw_free(&gpos);
    }

    /* (f) GPOS v1.1 FeatureVariations + GDEF v1.3 ItemVariationStore VariationIndex (0x8000)! */
    {
        /* GDEF v1.3 with ItemVariationStore: 1 axis, 1 region (0, 16384, 16384), 1 data subtable (outer=0, inner=0 -> delta=+40) */
        buf_w gdef = {0};
        bw_u32(&gdef, 0x00010003u);
        bw_u16(&gdef, 0u); bw_u16(&gdef, 0u); bw_u16(&gdef, 0u); bw_u16(&gdef, 0u); bw_u16(&gdef, 0u);
        bw_u32(&gdef, 18u); /* itemVarStoreOffset @ 18 */
        /* IVS @ 18: fmt=1, regList@12(30), dataCnt=1, data0@22(40) */
        bw_u16(&gdef, 1u); bw_u32(&gdef, 12u); bw_u16(&gdef, 1u); bw_u32(&gdef, 22u);
        /* VarRegionList @ 30 (10B): axisCnt=1, regCnt=1, (0, 16384, 16384) */
        bw_u16(&gdef, 1u); bw_u16(&gdef, 1u); bw_i16(&gdef, 0); bw_i16(&gdef, 16384); bw_i16(&gdef, 16384);
        /* ItemVariationData @ 40: itemCnt=1, wordDeltaCnt=1, regIdxCnt=1, regIdx[0]=0, delta[0]=+40 */
        bw_u16(&gdef, 1u); bw_u16(&gdef, 1u); bw_u16(&gdef, 1u); bw_u16(&gdef, 0u); bw_i16(&gdef, 40);

        /* GPOS v1.1:
           L0 = SinglePos (xA=+10, xAdvDevice -> VariationIndex(outer=0, inner=0) = +40 at coord=16384)
           L1 = SinglePos (xA=+200)
           FeatureVariations: when axis0 in [8192, 16384], substitute feature 0 ('dist') with L1! */
        buf_w l0 = {0};
        bw_u16(&l0, 1u); bw_u16(&l0, 10u); bw_u16(&l0, 0x0044u); /* xA + xAdvDevice */
        bw_i16(&l0, 10); bw_u16(&l0, 16u); /* VariationIndex @ 16 */
        bw_u16(&l0, 1u); bw_u16(&l0, 1u); bw_u16(&l0, 1u); /* cov @ 10 (6B) */
        bw_u16(&l0, 0u); bw_u16(&l0, 0u); bw_u16(&l0, 0x8000u); /* VariationIndex(0,0) @ 16 */

        buf_w l1 = {0};
        bw_u16(&l1, 1u); bw_u16(&l1, 8u); bw_u16(&l1, 0x0004u); bw_i16(&l1, 200);
        bw_u16(&l1, 1u); bw_u16(&l1, 1u); bw_u16(&l1, 1u);

        bw_u32(&gpos, 0x00010001u); /* v1.1 */
        bw_u16(&gpos, 14u); /* ScriptList */
        bw_u16(&gpos, 34u); /* FeatureList */
        bw_u16(&gpos, 48u); /* LookupList */
        size_t fv_hdr_off = gpos.len; bw_u32(&gpos, 0u); /* FeatureVariations */
        /* ScriptList @ 14 (20B) */
        bw_u16(&gpos, 1u); bw_u32(&gpos, IM_OT_TAG('l','a','t','n')); bw_u16(&gpos, 8u);
        bw_u16(&gpos, 4u); bw_u16(&gpos, 0u); bw_u16(&gpos, 0u); bw_u16(&gpos, 0xFFFFu); bw_u16(&gpos, 1u); bw_u16(&gpos, 0u);
        /* FeatureList @ 34 (14B): feat 0 'dist' -> L0 */
        bw_u16(&gpos, 1u); bw_u32(&gpos, IM_OT_TAG('d','i','s','t')); bw_u16(&gpos, 8u);
        bw_u16(&gpos, 0u); bw_u16(&gpos, 1u); bw_u16(&gpos, 0u);
        /* LookupList @ 48: L0, L1 */
        size_t vll = gpos.len; bw_u16(&gpos, 2u); size_t vlp = gpos.len; bw_u16(&gpos, 0u); bw_u16(&gpos, 0u);
        bw_patch_u16(&gpos, vlp + 0u, (uint16_t)(gpos.len - vll));
        bw_u16(&gpos, 1u); bw_u16(&gpos, 0u); bw_u16(&gpos, 1u); bw_u16(&gpos, 8u); bw_bytes(&gpos, l0.data, l0.len);
        bw_patch_u16(&gpos, vlp + 2u, (uint16_t)(gpos.len - vll));
        bw_u16(&gpos, 1u); bw_u16(&gpos, 0u); bw_u16(&gpos, 1u); bw_u16(&gpos, 8u); bw_bytes(&gpos, l1.data, l1.len);
        /* FeatureVariations @ end: maj=1, min=0, recCnt=1, cset@16, fsub@30 */
        size_t fv_base = gpos.len;
        bw_patch_u32(&gpos, fv_hdr_off, (uint32_t)fv_base);
        bw_u16(&gpos, 1u); bw_u16(&gpos, 0u); bw_u32(&gpos, 1u);
        bw_u32(&gpos, 16u); bw_u32(&gpos, 30u);
        /* ConditionSet @ +16 (14B): cnt=1, cond0@6; cond0: fmt=1 axis=0 min=8192 max=16384 */
        bw_u16(&gpos, 1u); bw_u32(&gpos, 6u);
        bw_u16(&gpos, 1u); bw_u16(&gpos, 0u); bw_i16(&gpos, 8192); bw_i16(&gpos, 16384);
        /* FeatureTableSubstitution @ +30: maj=1 min=0 cnt=1, (featIdx=0, alt@12); altFeature: params=0 lkpCnt=1 lkp[0]=1 */
        bw_u16(&gpos, 1u); bw_u16(&gpos, 0u); bw_u16(&gpos, 1u);
        bw_u16(&gpos, 0u); bw_u32(&gpos, 12u);
        bw_u16(&gpos, 0u); bw_u16(&gpos, 1u); bw_u16(&gpos, 1u);

        fb = build_sfnt(advs, 5u, NULL, NULL, 0u, gdef.data, gdef.len, NULL, 0u, gpos.data, gpos.len, NULL, 0u, &flen);
        assert(im_font_init(&font, fb, flen));
        font.var_axis_count = 1u;
        /* At coord=4096 (0.25): FeatureVariations does NOT match -> L0 runs: +10 + IVS(+40 * 0.25 = +10) = +20! */
        font.var_coords[0] = 4096;
        assert(im_gpos_shape(&font, IM_OT_TAG('l','a','t','n'), 0u, NULL, 0u, true, 16 * IM_ONE, al, gs2, 1u, pos2, NULL, NULL));
        assert(pos2[0].x_advance == 20);
        /* At coord=16384 (1.0): FeatureVariations DOES match -> L1 runs: +200! */
        font.var_coords[0] = 16384;
        assert(im_gpos_shape(&font, IM_OT_TAG('l','a','t','n'), 0u, NULL, 0u, true, 16 * IM_ONE, al, gs2, 1u, pos2, NULL, NULL));
        assert(pos2[0].x_advance == 200);
        free(fb); bw_free(&gdef); bw_free(&l0); bw_free(&l1); bw_free(&gpos);
    }

    /* (g) Non-cyclic excessive attachment depth (> IM_GPOS_MAX_ATTACH_DEPTH=32): 36 stacked marks -> budget_exhausted & zeroed! */
    {
        buf_w msub = {0};
        bw_u16(&msub, 1u); bw_u16(&msub, 12u); bw_u16(&msub, 18u); bw_u16(&msub, 1u); bw_u16(&msub, 24u); bw_u16(&msub, 36u);
        bw_u16(&msub, 1u); bw_u16(&msub, 1u); bw_u16(&msub, 1u);
        bw_u16(&msub, 1u); bw_u16(&msub, 1u); bw_u16(&msub, 1u);
        bw_u16(&msub, 1u); bw_u16(&msub, 0u); bw_u16(&msub, 6u); bw_u16(&msub, 1u); bw_i16(&msub, 0); bw_i16(&msub, 0);
        bw_u16(&msub, 1u); bw_u16(&msub, 4u); bw_u16(&msub, 1u); bw_i16(&msub, 0); bw_i16(&msub, 100);
        wrap_simple_gpos(&gpos, IM_OT_TAG('l','a','t','n'), IM_OT_TAG('m','k','m','k'), 6u, 0u, msub.data, msub.len, false, 0u);
        fb = build_sfnt(advs, 5u, NULL, NULL, 0u, NULL, 0u, NULL, 0u, gpos.data, gpos.len, NULL, 0u, &flen);
        assert(im_font_init(&font, fb, flen));
        im_gsub_glyph chain[36];
        im_gpos_pos cpos[36];
        for (int i = 0; i < 36; i++) chain[i] = mk_g(1u);
        bool deep_exh = false;
        assert(im_gpos_shape(&font, IM_OT_TAG('l','a','t','n'), 0u, NULL, 0u, true, 16 * IM_ONE, al, chain, 36u, cpos, NULL, &deep_exh));
        assert(deep_exh == true);
        for (int i = 0; i < 36; i++) assert(cpos[i].y_placement == 0 && cpos[i].x_placement == 0);
        free(fb); bw_free(&msub); bw_free(&gpos);
    }

    assert(ta.live == 0);
}

int main(void) {
    test_single_pos();
    test_pair_pos();
    test_cursive_pos();
    test_mark_attachments();
    test_context_chaining_and_extension();
    test_legacy_kern_and_precedence();
    test_budget_overflow_and_oom();
    test_paragraph_and_text_integration();
    test_round1_regressions();
    printf("TEST_GPOS_ALL_OK\n");
    return 0;
}
