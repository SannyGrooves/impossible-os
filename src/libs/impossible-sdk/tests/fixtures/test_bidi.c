/* Impossible UI: comprehensive self-test and WinUI parity probe for D01 T02 s9 (Bidi, RTL caret/selection, FlowDirection). */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "bidi.h"
#include "breaks.h"
#include "caret.h"
#include "controls/textbox.h"
#include "font.h"
#include "layout.h"
#include "paragraph.h"
#include "states.h"
#include "text.h"
#include "tree.h"

#ifdef IM_HOST_TEST
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static void put_s(const char *s) { fputs(s, stdout); }
static void *raw_alloc(size_t n) { return malloc(n ? n : 1u); }
static void raw_free(void *p) { free(p); }
static uint8_t *read_all_file_utf8(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz < 0) { fclose(f); return NULL; }
    if (fseek(f, 0, SEEK_SET) != 0) { fclose(f); return NULL; }
    uint8_t *buf = (uint8_t *)raw_alloc((size_t)sz + 1u);
    if (!buf) { fclose(f); return NULL; }
    if (sz > 0 && fread(buf, 1u, (size_t)sz, f) != (size_t)sz) {
        raw_free(buf);
        fclose(f);
        return NULL;
    }
    buf[sz] = 0u;
    fclose(f);
    *out_len = (size_t)sz;
    return buf;
}
#else
#include <impossible/base.h>
#include <impossible/file.h>
#include <windows.h>
static void put_s(const char *s) {
    DWORD n = 0;
    while (s[n]) ++n;
    DWORD w = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, n, &w, NULL);
}
static void *raw_alloc(size_t n) { return HeapAlloc(GetProcessHeap(), 0, n ? n : 1u); }
static void raw_free(void *p) { if (p) HeapFree(GetProcessHeap(), 0, p); }
static uint8_t *read_all_file_utf8(const char *path, size_t *out_len) {
    char *data = NULL;
    size_t len = 0u;
    if (im_read(path, 32u * 1024u * 1024u, &data, &len) != IM_OK) return NULL;
    uint8_t *buf = (uint8_t *)raw_alloc(len + 1u);
    if (!buf) { im_free(data); return NULL; }
    for (size_t i = 0; i < len; ++i) buf[i] = (uint8_t)data[i];
    buf[len] = 0u;
    im_free(data);
    *out_len = len;
    return buf;
}
#endif

static size_t s_len(const char *s) { size_t n = 0; while (s && s[n]) ++n; return n; }
static bool s_eq(const char *a, const char *b) {
    size_t i = 0;
    while (a[i] && b[i]) { if (a[i] != b[i]) return false; ++i; }
    return a[i] == b[i];
}
static void put_i64(int64_t v) {
    char buf[32], rev[24];
    size_t n = 0, rn = 0;
    uint64_t u;
    if (v < 0) { buf[n++] = '-'; u = (uint64_t)(-(v + 1)) + 1u; }
    else { u = (uint64_t)v; }
    if (u == 0) rev[rn++] = '0';
    while (u > 0) { rev[rn++] = (char)('0' + (u % 10u)); u /= 10u; }
    while (rn > 0) buf[n++] = rev[--rn];
    buf[n] = '\0';
    put_s(buf);
}
static int64_t parse_i64(const char *s) {
    bool neg = false;
    size_t i = 0;
    if (s[0] == '-') { neg = true; i = 1; }
    int64_t v = 0;
    while (s[i] >= '0' && s[i] <= '9') { v = v * 10 + (s[i] - '0'); ++i; }
    return neg ? -v : v;
}
static bool fail(const char *msg) {
    put_s("FAIL: "); put_s(msg); put_s("\n");
    return false;
}

typedef struct track_alloc {
    int64_t live_blocks;
    int64_t live_bytes;
    int64_t alloc_count;
    int64_t fail_after; /* < 0 means never fail */
} track_alloc;

static void *tr_alloc(IM_CONTEXT void *ctx, size_t n) {
    track_alloc *t = (track_alloc *)ctx;
    if (t->fail_after >= 0 && t->alloc_count >= t->fail_after) return NULL;
    void *p = raw_alloc(n);
    if (!p) return NULL;
    ++t->alloc_count;
    ++t->live_blocks;
    t->live_bytes += (int64_t)n;
    return p;
}
static void *tr_realloc(IM_CONTEXT void *ctx, void *p, size_t old_n, size_t new_n) {
    track_alloc *t = (track_alloc *)ctx;
    if (!p) return tr_alloc(ctx, new_n);
    if (new_n == 0u) {
        raw_free(p);
        --t->live_blocks;
        t->live_bytes -= (int64_t)old_n;
        return NULL;
    }
    if (t->fail_after >= 0 && t->alloc_count >= t->fail_after) return NULL;
    void *q = raw_alloc(new_n);
    if (!q) return NULL;
    size_t c = (old_n < new_n) ? old_n : new_n;
    const uint8_t *s = (const uint8_t *)p;
    uint8_t *d = (uint8_t *)q;
    for (size_t i = 0; i < c; ++i) d[i] = s[i];
    raw_free(p);
    ++t->alloc_count;
    t->live_bytes += (int64_t)new_n - (int64_t)old_n;
    return q;
}
static void tr_free(IM_CONTEXT void *ctx, void *p, size_t n) {
    track_alloc *t = (track_alloc *)ctx;
    if (!p) return;
    raw_free(p);
    --t->live_blocks;
    t->live_bytes -= (int64_t)n;
}
static im_allocator make_track_alloc(track_alloc *t) {
    t->live_blocks = 0;
    t->live_bytes = 0;
    t->alloc_count = 0;
    t->fail_after = -1;
    im_allocator a = { tr_alloc, tr_realloc, tr_free, t };
    return a;
}

/* Build a minimal valid in-memory TrueType font with distinct advances for '(' (500) vs ')' (750),
   Latin, digits, Hebrew (U+05D0..U+05EA), Arabic (U+0627..U+064A), combining marks (0 advance), and ellipsis. */
static void put_be16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)(v & 0xFFu); }
static void put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu); p[3] = (uint8_t)(v & 0xFFu);
}

typedef struct synth_font_buf {
    uint8_t *data;
    size_t len;
    im_font font;
} synth_font_buf;

static bool build_synth_bidi_font(synth_font_buf *out) {
    /* Map 7 ranges:
       0: U+0020..U+007E (95 glyphs: gid 1..95)
       1: U+0300..U+0302 (3 combining marks: gid 96..98, adv=0)
       2: U+05B0..U+05B2 (3 Hebrew marks: gid 99..101, adv=0)
       3: U+05D0..U+05EA (27 Hebrew letters: gid 102..128)
       4: U+0627..U+064A (36 Arabic letters: gid 129..164)
       5: U+2026..U+2026 (ellipsis: gid 165)
       6: U+FFFF..U+FFFF (sentinel) */
    const uint16_t num_glyphs = 166u;
    const uint16_t seg_count = 7u;
    const uint16_t seg_starts[7] = { 0x0020u, 0x0300u, 0x05B0u, 0x05D0u, 0x0627u, 0x2026u, 0xFFFFu };
    const uint16_t seg_ends[7]   = { 0x007Eu, 0x0302u, 0x05B2u, 0x05EAu, 0x064Au, 0x2026u, 0xFFFFu };
    const uint16_t seg_gids[7]   = { 1u,      96u,     99u,     102u,    129u,    165u,    0u };

    const uint32_t head_len = 54u;
    const uint32_t hhea_len = 36u;
    const uint32_t maxp_len = 6u;
    const uint32_t hmtx_len = (uint32_t)num_glyphs * 4u;
    const uint32_t cmap_sub_len = 16u + (uint32_t)seg_count * 8u;
    const uint32_t cmap_len = 12u + cmap_sub_len;
    const uint32_t loca_len = ((uint32_t)num_glyphs + 1u) * 2u;
    const uint32_t glyf_len = 4u;

    const uint32_t num_tables = 7u;
    uint32_t off = 12u + num_tables * 16u;
    uint32_t off_cmap = off; off += (cmap_len + 3u) & ~3u;
    uint32_t off_glyf = off; off += (glyf_len + 3u) & ~3u;
    uint32_t off_head = off; off += (head_len + 3u) & ~3u;
    uint32_t off_hhea = off; off += (hhea_len + 3u) & ~3u;
    uint32_t off_hmtx = off; off += (hmtx_len + 3u) & ~3u;
    uint32_t off_loca = off; off += (loca_len + 3u) & ~3u;
    uint32_t off_maxp = off; off += (maxp_len + 3u) & ~3u;

    uint8_t *d = (uint8_t *)raw_alloc(off);
    if (!d) return false;
    for (uint32_t i = 0; i < off; ++i) d[i] = 0u;

    put_be32(d + 0, 0x00010000u);
    put_be16(d + 4, (uint16_t)num_tables);
    put_be16(d + 6, 64u);
    put_be16(d + 8, 2u);
    put_be16(d + 10, 48u);

    const char *tags[7] = { "cmap", "glyf", "head", "hhea", "hmtx", "loca", "maxp" };
    uint32_t offs[7] = { off_cmap, off_glyf, off_head, off_hhea, off_hmtx, off_loca, off_maxp };
    uint32_t lens[7] = { cmap_len, glyf_len, head_len, hhea_len, hmtx_len, loca_len, maxp_len };
    for (uint32_t i = 0; i < num_tables; ++i) {
        uint8_t *e = d + 12u + i * 16u;
        e[0] = (uint8_t)tags[i][0]; e[1] = (uint8_t)tags[i][1];
        e[2] = (uint8_t)tags[i][2]; e[3] = (uint8_t)tags[i][3];
        put_be32(e + 8, offs[i]);
        put_be32(e + 12, lens[i]);
    }

    /* head */
    uint8_t *hd = d + off_head;
    put_be32(hd + 0, 0x00010000u);
    put_be32(hd + 12, 0x5F0F3CF5u);
    put_be16(hd + 18, 1000u); /* unitsPerEm */
    put_be16(hd + 50, 0u);    /* indexToLocFormat = short */

    /* hhea */
    uint8_t *hh = d + off_hhea;
    put_be32(hh + 0, 0x00010000u);
    put_be16(hh + 4, 800u);            /* ascent */
    put_be16(hh + 6, (uint16_t)-200);  /* descent */
    put_be16(hh + 8, 0u);              /* lineGap */
    put_be16(hh + 34, num_glyphs);     /* numberOfHMetrics */

    /* maxp */
    uint8_t *mp = d + off_maxp;
    put_be32(mp + 0, 0x00005000u);
    put_be16(mp + 4, num_glyphs);

    /* hmtx */
    uint8_t *hm = d + off_hmtx;
    for (uint16_t g = 0; g < num_glyphs; ++g) {
        uint16_t adv = 600u;
        if (g >= 96u && g <= 101u) adv = 0u;           /* combining marks */
        else if (g == (uint16_t)('(' - 0x20u + 1u)) adv = 500u; /* '(' */
        else if (g == (uint16_t)(')' - 0x20u + 1u)) adv = 750u; /* ')' */
        else if (g == 1u) adv = 400u;                  /* space */
        else if (g == 165u) adv = 900u;                /* ellipsis */
        put_be16(hm + (uint32_t)g * 4u, adv);
        put_be16(hm + (uint32_t)g * 4u + 2u, 0u);
    }

    /* cmap format 4 */
    uint8_t *cm = d + off_cmap;
    put_be16(cm + 0, 0u);
    put_be16(cm + 2, 1u);
    put_be16(cm + 4, 3u);
    put_be16(cm + 6, 1u);
    put_be32(cm + 8, 12u);
    uint8_t *sub = cm + 12u;
    put_be16(sub + 0, 4u);
    put_be16(sub + 2, (uint16_t)cmap_sub_len);
    put_be16(sub + 6, (uint16_t)(seg_count * 2u));
    put_be16(sub + 8, 8u);
    put_be16(sub + 10, 2u);
    put_be16(sub + 12, (uint16_t)(seg_count * 2u - 8u));
    uint8_t *p_end = sub + 14u;
    uint8_t *p_start = p_end + seg_count * 2u + 2u;
    uint8_t *p_delta = p_start + seg_count * 2u;
    uint8_t *p_ro = p_delta + seg_count * 2u;
    for (uint16_t i = 0; i < seg_count; ++i) {
        put_be16(p_end + i * 2u, seg_ends[i]);
        put_be16(p_start + i * 2u, seg_starts[i]);
        int32_t delta = (i == seg_count - 1u) ? 1 : ((int32_t)seg_gids[i] - (int32_t)seg_starts[i]);
        put_be16(p_delta + i * 2u, (uint16_t)(delta & 0xFFFF));
        put_be16(p_ro + i * 2u, 0u);
    }

    if (!im_font_init(&out->font, d, off)) {
        raw_free(d);
        return false;
    }
    out->data = d;
    out->len = off;
    return true;
}

static bool test_bidi_unit_and_edge_cases(void) {
    track_alloc ta;
    im_allocator alloc = make_track_alloc(&ta);

    /* Invalid base_dir and NULL output rejected with zero leaks. */
    im_bidi_para bp;
    if (im_bidi_is_valid_base_dir((im_bidi_base_dir)2)) return fail("invalid base_dir 2 accepted");
    if (im_bidi_is_valid_base_dir((im_bidi_base_dir)-2)) return fail("invalid base_dir -2 accepted");
    if (im_bidi_para_resolve(alloc, "abc", 3u, (im_bidi_base_dir)7, &bp)) return fail("bad base_dir should fail");
    if (ta.live_blocks != 0) return fail("leak on invalid base_dir");

    /* Empty text. */
    if (!im_bidi_para_resolve(alloc, "", 0u, IM_BIDI_BASE_RTL, &bp)) return fail("empty RTL resolve failed");
    if (bp.cp_count != 0u || bp.resolved_base != 1u || !bp.has_rtl) return fail("empty RTL state wrong");
    im_bidi_para_free(alloc, &bp);
    if (ta.live_blocks != 0) return fail("leak on empty resolve");

    /* Malformed UTF-8 maximal-subpart replacement preserving byte offsets. */
    const char bad[] = { 'A', (char)0xE0, (char)0x80, 'B' };
    if (!im_bidi_para_resolve(alloc, bad, sizeof(bad), IM_BIDI_BASE_LTR, &bp)) return fail("malformed utf8 failed");
    if (bp.cp_count != 4u || bp.cps[0] != 'A' || bp.cps[1] != 0xFFFDu || bp.cps[2] != 0xFFFDu || bp.cps[3] != 'B') {
        im_bidi_para_free(alloc, &bp);
        return fail("malformed utf8 maximal subpart wrong");
    }
    if (bp.byte_offsets[3] != 3u) {
        im_bidi_para_free(alloc, &bp);
        return fail("malformed utf8 byte offset wrong");
    }
    im_bidi_para_free(alloc, &bp);

    /* Bracket mirroring & directional format control classification. */
    if (im_bidi_mirror_cp('(', 1u) != ')') return fail("mirror '(' at odd level");
    if (im_bidi_mirror_cp('(', 0u) != '(') return fail("mirror '(' at even level");
    if (im_bidi_mirror_cp('[', 3u) != ']') return fail("mirror '[' at odd level");
    if (!im_bidi_is_format_control(0x200Fu) || !im_bidi_is_format_control(0x2067u) || !im_bidi_is_format_control(0x061Cu)) {
        return fail("format control classification");
    }
    if (im_bidi_is_format_control('A')) return fail("ASCII classified as format control");

    /* Deep UAX #9 nesting (130 nested RLIs + text + 130 PDIs). */
    char deep[130 * 3 + 4 + 130 * 3];
    size_t dpos = 0u;
    for (int i = 0; i < 130; ++i) { deep[dpos++] = (char)0xE2; deep[dpos++] = (char)0x81; deep[dpos++] = (char)0xA7; }
    deep[dpos++] = 'a'; deep[dpos++] = 'b';
    for (int i = 0; i < 130; ++i) { deep[dpos++] = (char)0xE2; deep[dpos++] = (char)0x81; deep[dpos++] = (char)0xA9; }
    if (!im_bidi_para_resolve(alloc, deep, dpos, IM_BIDI_BASE_LTR, &bp)) return fail("deep nesting failed");
    im_bidi_para_free(alloc, &bp);
    if (ta.live_blocks != 0) return fail("leak after deep nesting");

    /* Per-line L1/L2 reordering and im_bidi_line_runs cap guard. */
    const char *mixed = "ab \xD7\xA9\xD7\x9C 12";
    if (!im_bidi_para_resolve(alloc, mixed, s_len(mixed), IM_BIDI_BASE_LTR, &bp)) return fail("mixed resolve failed");
    uint8_t ll[16];
    size_t vo[16];
    if (!im_bidi_reorder_line(&bp, 0u, bp.cp_count, ll, vo)) {
        im_bidi_para_free(alloc, &bp);
        return fail("reorder_line failed");
    }
    uint32_t rcount = 0u;
    if (!im_bidi_line_runs(&bp, 0u, bp.cp_count, ll, vo, NULL, 0u, &rcount) || rcount < 3u) {
        im_bidi_para_free(alloc, &bp);
        return fail("line_runs count query failed");
    }
    im_bidi_line_run canary[2];
    canary[1].cp_start = 0xDEADBEEFu;
    uint32_t rcount2 = 0u;
    if (im_bidi_line_runs(&bp, 0u, bp.cp_count, ll, vo, canary, 1u, &rcount2)) {
        im_bidi_para_free(alloc, &bp);
        return fail("line_runs should fail when cap < required");
    }
    if (rcount2 != rcount || canary[1].cp_start != 0xDEADBEEFu) {
        im_bidi_para_free(alloc, &bp);
        return fail("line_runs wrote past cap");
    }
    im_bidi_para_free(alloc, &bp);
    if (ta.live_blocks != 0) return fail("leak in bidi unit tests");
    return true;
}

static bool para_equal(const im_paragraph *a, const im_paragraph *b) {
    if (a->line_count != b->line_count || a->glyph_count != b->glyph_count ||
        a->decor_count != b->decor_count || a->width != b->width || a->height != b->height) {
        return false;
    }
    for (uint32_t i = 0u; i < a->line_count; ++i) {
        if (a->lines[i].byte_start != b->lines[i].byte_start ||
            a->lines[i].byte_end != b->lines[i].byte_end ||
            a->lines[i].x != b->lines[i].x ||
            a->lines[i].width != b->lines[i].width ||
            a->lines[i].base_level != b->lines[i].base_level) return false;
    }
    for (uint32_t i = 0u; i < a->glyph_count; ++i) {
        if (a->glyphs[i].glyph_id != b->glyphs[i].glyph_id ||
            a->glyphs[i].byte_offset != b->glyphs[i].byte_offset ||
            a->glyphs[i].x != b->glyphs[i].x ||
            a->glyphs[i].advance != b->glyphs[i].advance ||
            a->glyphs[i].bidi_level != b->glyphs[i].bidi_level) return false;
    }
    return true;
}

static bool test_paragraph_bidi_and_edits(const im_font *f) {
    track_alloc ta;
    im_allocator alloc = make_track_alloc(&ta);

    /* 1. Bracket mirroring at odd level changes glyph_id AND measured width ('(' = 500, ')' = 750). */
    const char *rtl_paren = "\xD7\xA9("; /* Hebrew shin + '(' */
    im_para_run r1 = { 0u, (uint32_t)s_len(rtl_paren), f, 20 * IM_ONE, 0xFFFFFFFFu, 0, IM_PARA_DEC_NONE, false, 0, NULL, 0, 0, 0, NULL };
    im_para_style st1 = { 0 };
    st1.base_dir = IM_BIDI_BASE_RTL;
    im_paragraph p1;
    if (!im_paragraph_build(&p1, alloc, rtl_paren, s_len(rtl_paren), &r1, 1u, &st1)) return fail("rtl_paren build");
    uint16_t gid_open = im_font_glyph_index(f, '(');
    uint16_t gid_close = im_font_glyph_index(f, ')');
    if (p1.glyph_count != 2u || p1.glyphs[1].glyph_id != gid_close || gid_open == gid_close) {
        im_paragraph_destroy(&p1);
        return fail("odd-level '(' was not mirrored to ')'");
    }
    /* Visual order in RTL: mirrored '(' is to the visual LEFT of shin! */
    if (p1.glyphs[1].x >= p1.glyphs[0].x) {
        im_paragraph_destroy(&p1);
        return fail("RTL visual x order wrong");
    }
    im_paragraph_destroy(&p1);

    /* 2. Directional format controls are invisible zero-width and preserve logical offsets. */
    const char *with_ctrl = "a\xE2\x80\x8F\xD7\xA9"; /* 'a' + RLM + shin */
    im_para_run r2 = { 0u, (uint32_t)s_len(with_ctrl), f, 20 * IM_ONE, 0xFFFFFFFFu, 0, IM_PARA_DEC_NONE, false, 0, NULL, 0, 0, 0, NULL };
    im_para_style st2 = { 0 };
    st2.base_dir = IM_BIDI_BASE_LTR;
    im_paragraph p2;
    if (!im_paragraph_build(&p2, alloc, with_ctrl, s_len(with_ctrl), &r2, 1u, &st2)) return fail("with_ctrl build");
    if (p2.glyph_count != 3u || p2.glyphs[1].font != NULL || p2.glyphs[1].advance != 0 || p2.glyphs[1].missing_cp != 0u) {
        im_paragraph_destroy(&p2);
        return fail("format control not invisible zero-width");
    }
    im_paragraph_destroy(&p2);

    /* 3. Combining mark stays attached to its RTL base cluster. */
    const char *rtl_mark = "\xD7\xA9\xD6\xB0\xD7\x9C"; /* shin + sheva + lamed */
    im_para_run r3 = { 0u, (uint32_t)s_len(rtl_mark), f, 20 * IM_ONE, 0xFFFFFFFFu, 0, IM_PARA_DEC_NONE, false, 0, NULL, 0, 0, 0, NULL };
    im_para_style st3 = { 0 };
    st3.base_dir = IM_BIDI_BASE_RTL;
    im_paragraph p3;
    if (!im_paragraph_build(&p3, alloc, rtl_mark, s_len(rtl_mark), &r3, 1u, &st3)) return fail("rtl_mark build");
    if (p3.glyph_count != 3u || p3.glyphs[0].x <= p3.glyphs[2].x || p3.glyphs[1].x < p3.glyphs[0].x) {
        im_paragraph_destroy(&p3);
        return fail("combining mark detached from RTL base");
    }
    im_paragraph_destroy(&p3);

    /* 4. RTL ellipsis trimming places ellipsis at visual left (x == ln->x). */
    const char *rtl_long = "\xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D \xD7\xA2\xD7\x95\xD7\x9C\xD7\x9D";
    im_para_run r4 = { 0u, (uint32_t)s_len(rtl_long), f, 20 * IM_ONE, 0xFFFFFFFFu, 0, IM_PARA_DEC_NONE, false, 0, NULL, 0, 0, 0, NULL };
    im_para_style st4 = { 0 };
    st4.base_dir = IM_BIDI_BASE_RTL;
    st4.max_width = 70 * IM_ONE;
    st4.align = IM_PARA_ALIGN_RIGHT;
    st4.wrap = IM_PARA_NO_WRAP;
    st4.trim = IM_PARA_TRIM_CHAR_ELLIPSIS;
    im_paragraph p4;
    if (!im_paragraph_build(&p4, alloc, rtl_long, s_len(rtl_long), &r4, 1u, &st4)) return fail("rtl_long trim build");
    if (!p4.lines[0].trimmed || p4.glyph_count < 2u) {
        im_paragraph_destroy(&p4);
        return fail("rtl_long was not trimmed");
    }
    const im_para_glyph *ell_g = &p4.glyphs[p4.glyph_count - 1u];
    if (!ell_g->is_ellipsis || ell_g->x >= p4.glyphs[0].x) {
        im_paragraph_destroy(&p4);
        return fail("RTL ellipsis not placed on visual left");
    }
    im_paragraph_destroy(&p4);

    /* 4b. RTL word-ellipsis trimming snaps cleanly to a word boundary on visual left. */
    const char *rtl_words = "\xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D \xD7\xA2\xD7\x95\xD7\x9C\xD7\x9D \xD7\x98\xD7\x95\xD7\x91"; /* "שלום עולם טוב" */
    im_para_run r4w = { 0u, (uint32_t)s_len(rtl_words), f, 20 * IM_ONE, 0xFFFFFFFFu, 0, IM_PARA_DEC_NONE, false, 0, NULL, 0, 0, 0, NULL };
    im_para_style st4w = st4;
    st4w.max_width = 120 * IM_ONE;
    st4w.trim = IM_PARA_TRIM_WORD_ELLIPSIS;
    im_paragraph p4w;
    if (!im_paragraph_build(&p4w, alloc, rtl_words, s_len(rtl_words), &r4w, 1u, &st4w)) return fail("rtl_words trim build");
    if (!p4w.lines[0].trimmed || p4w.glyph_count < 2u || p4w.lines[0].byte_end != 8u) {
        im_paragraph_destroy(&p4w);
        return fail("RTL word-ellipsis did not trim cleanly on first word boundary (byte 8)");
    }
    const im_para_glyph *ell_gw = &p4w.glyphs[p4w.glyph_count - 1u];
    if (!ell_gw->is_ellipsis || ell_gw->x >= p4w.glyphs[0].x) {
        im_paragraph_destroy(&p4w);
        return fail("RTL word-ellipsis not placed on visual left");
    }
    im_paragraph_destroy(&p4w);

    /* 4c. Wrapped multi-line AUTO incremental edit adding a strong RTL char at the tail must
       rebuild the whole block (flipping line 0 base_level to RTL) instead of stale intra_splice. */
    {
        const char *m_init = "111 222 333 444 555 666 777 888 999 ";
        const char *m_after = "111 222 333 444 555 666 777 888 999 \xD7\xA9";
        im_para_run rm1 = { 0u, (uint32_t)s_len(m_init), f, 20 * IM_ONE, 0xFFFFFFFFu, 0, IM_PARA_DEC_NONE, false, 0, NULL, 0, 0, 0, NULL };
        im_para_run rm2 = { 0u, (uint32_t)s_len(m_after), f, 20 * IM_ONE, 0xFFFFFFFFu, 0, IM_PARA_DEC_NONE, false, 0, NULL, 0, 0, 0, NULL };
        im_para_style stm = { 0 };
        stm.base_dir = IM_BIDI_BASE_AUTO;
        stm.max_width = 70 * IM_ONE;
        stm.wrap = IM_PARA_WRAP;
        im_paragraph pm_edit, pm_full;
        if (!im_paragraph_build(&pm_edit, alloc, m_init, s_len(m_init), &rm1, 1u, &stm)) return fail("pm_edit build");
        if (pm_edit.line_count <= 3u) {
            im_paragraph_destroy(&pm_edit);
            return fail("pm_edit expected >3 wrapped lines");
        }
        uint32_t edit_at = (uint32_t)s_len(m_init);
        if (!im_paragraph_edit(&pm_edit, edit_at, edit_at, "\xD7\xA9", 2u, NULL, 0u)) {
            im_paragraph_destroy(&pm_edit);
            return fail("pm_edit incremental edit failed");
        }
        if (!im_paragraph_build(&pm_full, alloc, m_after, s_len(m_after), &rm2, 1u, &stm)) {
            im_paragraph_destroy(&pm_edit);
            return fail("pm_full build");
        }
        bool eq = (pm_edit.line_count == pm_full.line_count && pm_edit.glyph_count == pm_full.glyph_count &&
                   pm_edit.lines[0].base_level == 1u && pm_full.lines[0].base_level == 1u);
        for (uint32_t gi = 0u; eq && gi < pm_edit.glyph_count; ++gi) {
            if (pm_edit.glyphs[gi].x != pm_full.glyphs[gi].x ||
                pm_edit.glyphs[gi].bidi_level != pm_full.glyphs[gi].bidi_level) {
                eq = false;
            }
        }
        im_paragraph_destroy(&pm_edit);
        im_paragraph_destroy(&pm_full);
        if (!eq) return fail("wrapped AUTO incremental edit diverged from full rebuild");
    }

    /* 5. Disjoint visual decorations for one styled run split across mixed LTR/RTL visual spans. */
    const char *dec_txt = "ab\xD7\xA9\xD7\x9C";
    im_para_run dec_runs[2] = {
        { 0u, 1u, f, 20 * IM_ONE, 0xFFFFFFFFu, 0, IM_PARA_DEC_NONE, false, 0, NULL, 0, 0, 0, NULL },
        { 1u, (uint32_t)s_len(dec_txt), f, 20 * IM_ONE, 0xFFFFFFFFu, 0x8000FF00u, IM_PARA_DEC_UNDERLINE, false, 0, NULL, 0, 0, 0, NULL }
    };
    /* Run 1 covers 'b' + shin + lamed, all contiguous visually (b, lamed, shin); split instead to 'b' + shin only: */
    im_para_run dec_runs2[3] = {
        { 0u, 1u, f, 20 * IM_ONE, 0xFFFFFFFFu, 0, IM_PARA_DEC_NONE, false, 0, NULL, 0, 0, 0, NULL },
        { 1u, 4u, f, 20 * IM_ONE, 0xFFFFFFFFu, 0, IM_PARA_DEC_UNDERLINE, false, 0, NULL, 0, 0, 0, NULL },
        { 4u, 6u, f, 20 * IM_ONE, 0xFFFFFFFFu, 0, IM_PARA_DEC_NONE, false, 0, NULL, 0, 0, 0, NULL }
    };
    (void)dec_runs;
    im_para_style st5 = { 0 };
    st5.base_dir = IM_BIDI_BASE_LTR;
    im_paragraph p5;
    if (!im_paragraph_build(&p5, alloc, dec_txt, s_len(dec_txt), dec_runs2, 3u, &st5)) return fail("dec_runs2 build");
    /* Visually: a, b (run 1), lamed (run 2), shin (run 1) -> run 1 MUST produce 2 disjoint positive-width underlines! */
    if (p5.decor_count != 2u || p5.decors[0].width <= 0 || p5.decors[1].width <= 0 ||
        p5.decors[0].x + p5.decors[0].width >= p5.decors[1].x) {
        im_paragraph_destroy(&p5);
        return fail("disjoint bidi decoration rects wrong");
    }
    im_paragraph_destroy(&p5);

    /* 6. Incremental im_paragraph_edit vs full rebuild equivalence (AUTO direction flip + hard-break split/merge). */
    const char *init_t = "123\nhello";
    im_para_run r6 = { 0u, (uint32_t)s_len(init_t), f, 20 * IM_ONE, 0xFFFFFFFFu, 0, IM_PARA_DEC_NONE, false, 0, NULL, 0, 0, 0, NULL };
    im_para_style st6 = { 0 };
    st6.base_dir = IM_BIDI_BASE_AUTO;
    st6.max_width = 200 * IM_ONE;
    st6.wrap = IM_PARA_WRAP;
    im_paragraph inc, full;
    if (!im_paragraph_build(&inc, alloc, init_t, s_len(init_t), &r6, 1u, &st6)) return fail("inc init build");
    if (inc.lines[0].base_level != 0u) { im_paragraph_destroy(&inc); return fail("AUTO neutral should default LTR"); }
    /* Insert strong Hebrew at byte 0 -> flips paragraph 0 to RTL while paragraph 1 stays LTR! */
    if (!im_paragraph_edit(&inc, 0u, 0u, "\xD7\xA9", 2u, NULL, 0u)) {
        im_paragraph_destroy(&inc);
        return fail("inc edit AUTO flip failed");
    }
    im_para_run rf = r6;
    rf.byte_end = inc.text_len;
    if (!im_paragraph_build(&full, alloc, inc.text, inc.text_len, &rf, 1u, &st6)) {
        im_paragraph_destroy(&inc);
        return fail("full build after AUTO flip failed");
    }
    if (!para_equal(&inc, &full) || inc.lines[0].base_level != 1u || inc.lines[1].base_level != 0u) {
        im_paragraph_destroy(&inc);
        im_paragraph_destroy(&full);
        return fail("incremental edit diverged from full rebuild on AUTO flip");
    }
    im_paragraph_destroy(&full);

    /* 7. Atomic OOM rollback on im_paragraph_edit leaves prior paragraph intact and leak-free. */
    int64_t saved_lines = inc.line_count;
    uint32_t saved_len = inc.text_len;
    for (int64_t f_at = 0; f_at < 25; ++f_at) {
        ta.alloc_count = 0;
        ta.fail_after = f_at;
        bool ok_e = im_paragraph_edit(&inc, 0u, 0u, "XYZ\n", 4u, NULL, 0u);
        ta.fail_after = -1;
        if (ok_e) {
            /* If it succeeded (past total allocs needed), undo it and stop. */
            if (!im_paragraph_edit(&inc, 0u, 4u, "", 0u, NULL, 0u)) {
                im_paragraph_destroy(&inc);
                return fail("undo after OOM loop failed");
            }
            break;
        }
        if (inc.line_count != (uint32_t)saved_lines || inc.text_len != saved_len) {
            im_paragraph_destroy(&inc);
            return fail("failed edit mutated prior paragraph");
        }
    }
    im_paragraph_destroy(&inc);

    /* 8. IM_PARA_WS_COLLAPSE collapses '\n' BEFORE bidi resolution so "\u05D0\u05D1\n\u05D2\u05D3" matches "\u05D0\u05D1 \u05D2\u05D3". */
    const char *col_nl = "\xD7\x90\xD7\x91\n\xD7\x92\xD7\x93";
    const char *col_sp = "\xD7\x90\xD7\x91 \xD7\x92\xD7\x93";
    im_para_run rc1 = { 0u, (uint32_t)s_len(col_nl), f, 20 * IM_ONE, 0xFFFFFFFFu, 0, IM_PARA_DEC_NONE, false, 0, NULL, 0, 0, 0, NULL };
    im_para_run rc2 = { 0u, (uint32_t)s_len(col_sp), f, 20 * IM_ONE, 0xFFFFFFFFu, 0, IM_PARA_DEC_NONE, false, 0, NULL, 0, 0, 0, NULL };
    im_para_style stc = { 0 };
    stc.base_dir = IM_BIDI_BASE_LTR;
    stc.whitespace = IM_PARA_WS_COLLAPSE;
    im_paragraph pc1, pc2;
    if (!im_paragraph_build(&pc1, alloc, col_nl, s_len(col_nl), &rc1, 1u, &stc) ||
        !im_paragraph_build(&pc2, alloc, col_sp, s_len(col_sp), &rc2, 1u, &stc)) {
        im_paragraph_destroy(&pc1);
        im_paragraph_destroy(&pc2);
        return fail("collapse bidi build failed");
    }
    if (!para_equal(&pc1, &pc2)) {
        im_paragraph_destroy(&pc1);
        im_paragraph_destroy(&pc2);
        return fail("IM_PARA_WS_COLLAPSE newline diverged from space bidi layout");
    }
    im_paragraph_destroy(&pc1);
    im_paragraph_destroy(&pc2);
    if (ta.live_blocks != 0) return fail("leak after paragraph bidi/OOM tests");
    return true;
}

static bool test_caret_and_selection_bidi(const im_font *f) {
    track_alloc ta;
    im_allocator alloc = make_track_alloc(&ta);

    /* Mixed LTR+RTL line: "ab" (bytes 0..2) + shin (2..4) + lamed (4..6).
       Visual order left-to-right: a [0,12], b [12,24], lamed [24,36], shin [36,48]. */
    const char *txt = "ab\xD7\xA9\xD7\x9C";
    im_para_run r = { 0u, (uint32_t)s_len(txt), f, 20 * IM_ONE, 0xFFFFFFFFu, 0, IM_PARA_DEC_NONE, false, 0, NULL, 0, 0, 0, NULL };
    im_para_style st = { 0 };
    st.base_dir = IM_BIDI_BASE_LTR;
    im_paragraph p;
    if (!im_paragraph_build(&p, alloc, txt, s_len(txt), &r, 1u, &st)) return fail("caret mixed build");

    /* Dual affinity at direction boundary byte_offset = 2:
       TRAILING (after 'b') -> x = 24 px; LEADING (before shin) -> x = 48 px! */
    im_caret_rect r_tr, r_ld;
    if (!im_caret_rect_for_pos(&p, (im_caret_pos){ 2u, IM_CARET_TRAILING }, IM_ONE, &r_tr) ||
        !im_caret_rect_for_pos(&p, (im_caret_pos){ 2u, IM_CARET_LEADING }, IM_ONE, &r_ld)) {
        im_paragraph_destroy(&p);
        return fail("caret_rect_for_pos at boundary failed");
    }
    if (r_tr.x == r_ld.x || r_tr.x >= r_ld.x) {
        im_paragraph_destroy(&p);
        return fail("dual affinity at direction boundary did not separate visual edges");
    }

    /* Hit-testing RTL glyph shin [36,48]: right half (> 42) = leading (byte 2), left half (<= 42) = trailing (byte 4). */
    im_caret_hit h_right, h_left;
    int64_t mid_y = p.lines[0].y + (int64_t)p.lines[0].height / 2;
    if (!im_caret_hit_test(&p, 45 * IM_ONE, mid_y, &h_right) ||
        !im_caret_hit_test(&p, 39 * IM_ONE, mid_y, &h_left)) {
        im_paragraph_destroy(&p);
        return fail("hit_test on RTL glyph failed");
    }
    if (h_right.pos.byte_offset != 2u || h_right.is_trailing ||
        h_left.pos.byte_offset != 4u || !h_left.is_trailing) {
        im_paragraph_destroy(&p);
        return fail("RTL midpoint hit_test halves wrong");
    }

    /* Visual Right navigation across the entire line must move strictly left-to-right in X and terminate. */
    im_caret_nav nav;
    im_caret_nav_init(&nav, (im_caret_pos){ 0u, IM_CARET_LEADING });
    im_caret_rect prev_r;
    im_caret_rect_for_pos(&p, nav.active, IM_ONE, &prev_r);
    int steps = 0;
    for (int s = 0; s < 16; ++s) {
        im_caret_move(&p, &nav, IM_CARET_MOVE_RIGHT, false, 0);
        im_caret_rect cur_r;
        im_caret_rect_for_pos(&p, nav.active, IM_ONE, &cur_r);
        if (cur_r.x == prev_r.x) break;
        if (cur_r.x < prev_r.x) {
            im_paragraph_destroy(&p);
            return fail("visual Right moved backward in X");
        }
        prev_r = cur_r;
        ++steps;
    }
    if (steps != 4) {
        im_paragraph_destroy(&p);
        return fail("visual Right step count != 4");
    }

    /* Disjoint multi-rectangle selection: bytes [1, 4) = 'b' + shin -> 2 disjoint visual rects ([12,24] and [36,48])! */
    uint32_t cnt = 0u;
    if (!im_caret_selection_rects(&p, (im_caret_pos){ 1u, IM_CARET_LEADING }, (im_caret_pos){ 4u, IM_CARET_LEADING },
                                  NULL, 0u, &cnt) || cnt != 2u) {
        im_paragraph_destroy(&p);
        return fail("disjoint selection count != 2");
    }
    im_caret_sel_rect rects[3];
    rects[1].x = 0x12345678;
    uint32_t cnt_small = 0u;
    if (im_caret_selection_rects(&p, (im_caret_pos){ 1u, IM_CARET_LEADING }, (im_caret_pos){ 4u, IM_CARET_LEADING },
                                 rects, 1u, &cnt_small)) {
        im_paragraph_destroy(&p);
        return fail("selection_rects should fail when cap < required");
    }
    if (cnt_small != 2u || rects[1].x != 0x12345678) {
        im_paragraph_destroy(&p);
        return fail("selection_rects wrote past cap");
    }
    if (!im_caret_selection_rects(&p, (im_caret_pos){ 1u, IM_CARET_LEADING }, (im_caret_pos){ 4u, IM_CARET_LEADING },
                                  rects, 3u, &cnt) || cnt != 2u) {
        im_paragraph_destroy(&p);
        return fail("selection_rects full fetch failed");
    }
    if (rects[0].x + rects[0].width >= rects[1].x) {
        im_paragraph_destroy(&p);
        return fail("selection rects not disjoint left-to-right");
    }

    /* Draw selection and verify the gap pixel between rects[0] and rects[1] is unpainted while both rects are painted. */
    uint32_t px[64 * 32];
    for (size_t i = 0; i < 64 * 32; ++i) px[i] = 0xFF000000u;
    im_surface surf = { .pixels = px, .width = 64, .height = 32, .stride = 64, .scale = IM_ONE };
    if (!im_caret_draw_selection(&surf, &p, (im_caret_pos){ 1u, IM_CARET_LEADING },
                                 (im_caret_pos){ 4u, IM_CARET_LEADING }, 0, 0, 0xFF00FF00u)) {
        im_paragraph_destroy(&p);
        return fail("im_caret_draw_selection failed");
    }
    int32_t x_in0 = (int32_t)((rects[0].x + rects[0].width / 2) >> 16);
    int32_t x_gap = (int32_t)((rects[0].x + rects[0].width + (rects[1].x - (rects[0].x + rects[0].width)) / 2) >> 16);
    int32_t x_in1 = (int32_t)((rects[1].x + rects[1].width / 2) >> 16);
    int32_t y_in = 10;
    if ((px[y_in * 64 + x_in0] & 0x00FFFFFFu) != 0x0000FF00u ||
        (px[y_in * 64 + x_gap] & 0x00FFFFFFu) != 0x00000000u ||
        (px[y_in * 64 + x_in1] & 0x00FFFFFFu) != 0x0000FF00u) {
        im_paragraph_destroy(&p);
        return fail("draw_selection did not match disjoint selection_rects");
    }

    im_paragraph_destroy(&p);

    /* Visual Left on Hebrew in an LTR paragraph ("\u05D0\u05D1") must reach visual left edge cleanly without cycling! */
    const char *he_ltr = "\xD7\x90\xD7\x91";
    im_para_run rh = { 0u, (uint32_t)s_len(he_ltr), f, 20 * IM_ONE, 0xFFFFFFFFu, 0, IM_PARA_DEC_NONE, false, 0, NULL, 0, 0, 0, NULL };
    im_para_style sth = { 0 };
    sth.base_dir = IM_BIDI_BASE_LTR;
    im_paragraph ph;
    if (!im_paragraph_build(&ph, alloc, he_ltr, s_len(he_ltr), &rh, 1u, &sth)) return fail("he_ltr build");
    im_caret_nav nh;
    im_caret_nav_init(&nh, (im_caret_pos){ 0u, IM_CARET_LEADING }); /* visual right edge of Hebrew in LTR */
    im_caret_rect rh_prev;
    im_caret_rect_for_pos(&ph, nh.active, IM_ONE, &rh_prev);
    int left_steps = 0;
    for (int s = 0; s < 8; ++s) {
        im_caret_move(&ph, &nh, IM_CARET_MOVE_LEFT, false, 0);
        im_caret_rect rh_cur;
        im_caret_rect_for_pos(&ph, nh.active, IM_ONE, &rh_cur);
        if (rh_cur.x == rh_prev.x) break;
        if (rh_cur.x > rh_prev.x) {
            im_paragraph_destroy(&ph);
            return fail("visual Left cycled back to visual right on Hebrew-in-LTR");
        }
        rh_prev = rh_cur;
        ++left_steps;
    }
    if (left_steps != 2) {
        im_paragraph_destroy(&ph);
        return fail("visual Left step count != 2 on Hebrew-in-LTR");
    }
    /* Outside-left hit-test on Hebrew-in-LTR must land on visual left edge (byte 4, trailing), NOT jump to right! */
    im_caret_hit h_out_l;
    if (!im_caret_hit_test(&ph, -20 * IM_ONE, ph.lines[0].y + (int64_t)ph.lines[0].height / 2, &h_out_l)) {
        im_paragraph_destroy(&ph);
        return fail("outside-left hit_test on he_ltr failed");
    }
    im_caret_rect r_out_l;
    im_caret_rect_for_pos(&ph, h_out_l.pos, IM_ONE, &r_out_l);
    if (h_out_l.pos.byte_offset != 4u || r_out_l.x != ph.lines[0].x) {
        im_paragraph_destroy(&ph);
        return fail("outside-left hit_test on Hebrew-in-LTR jumped to wrong edge");
    }
    im_paragraph_destroy(&ph);

    /* Ctrl+Right across mixed LTR+Hebrew+LTR ("abc \u05D0\u05D1\u05D2 def") must advance monotonically to end without cycling. */
    const char *mix_words = "abc \xD7\x90\xD7\x91\xD7\x92 def";
    im_para_run rmw = { 0u, (uint32_t)s_len(mix_words), f, 20 * IM_ONE, 0xFFFFFFFFu, 0, IM_PARA_DEC_NONE, false, 0, NULL, 0, 0, 0, NULL };
    im_paragraph pmw;
    if (!im_paragraph_build(&pmw, alloc, mix_words, s_len(mix_words), &rmw, 1u, &sth)) return fail("mix_words build");
    im_caret_nav nmw;
    im_caret_nav_init(&nmw, (im_caret_pos){ 0u, IM_CARET_LEADING });
    uint32_t prev_off = 0u;
    for (int s = 0; s < 16; ++s) {
        im_caret_move(&pmw, &nmw, IM_CARET_MOVE_WORD_RIGHT, false, 0);
        if (nmw.active.byte_offset < prev_off) {
            im_paragraph_destroy(&pmw);
            return fail("Ctrl+Right cycled backward on mixed words");
        }
        prev_off = nmw.active.byte_offset;
        if (prev_off == pmw.text_len) break;
    }
    if (prev_off != pmw.text_len) {
        im_paragraph_destroy(&pmw);
        return fail("Ctrl+Right did not reach end of mixed words");
    }
    im_paragraph_destroy(&pmw);

    /* Invisible LRM inside LTR ("a\u200Eb") must not create a phantom extra caret stop. */
    const char *lrm_s = "a\xE2\x80\x8E" "b";
    im_para_run rl = { 0u, (uint32_t)s_len(lrm_s), f, 20 * IM_ONE, 0xFFFFFFFFu, 0, IM_PARA_DEC_NONE, false, 0, NULL, 0, 0, 0, NULL };
    im_paragraph pl;
    if (!im_paragraph_build(&pl, alloc, lrm_s, s_len(lrm_s), &rl, 1u, &sth)) return fail("lrm_s build");
    im_caret_nav nl;
    im_caret_nav_init(&nl, (im_caret_pos){ 0u, IM_CARET_LEADING });
    im_caret_rect rl_prev;
    im_caret_rect_for_pos(&pl, nl.active, IM_ONE, &rl_prev);
    int lrm_steps = 0;
    for (int s = 0; s < 8; ++s) {
        im_caret_move(&pl, &nl, IM_CARET_MOVE_RIGHT, false, 0);
        im_caret_rect rl_cur;
        im_caret_rect_for_pos(&pl, nl.active, IM_ONE, &rl_cur);
        if (rl_cur.x == rl_prev.x) break;
        rl_prev = rl_cur;
        ++lrm_steps;
    }
    if (lrm_steps != 2) {
        im_paragraph_destroy(&pl);
        return fail("invisible LRM created phantom caret stop");
    }
    im_paragraph_destroy(&pl);

    /* Regression (Finding 1): Visual Right/Left and Ctrl+Right/Ctrl+Left across opposite-direction
       AUTO hard paragraphs ("a\n\xD7\x90\xD7\x91" and "\xD7\x90\xD7\x91\na") must be acyclic and reach the far end. */
    const char *auto_cases[2] = { "a\n\xD7\x90\xD7\x91", "\xD7\x90\xD7\x91\na" };
    for (int ac = 0; ac < 2; ++ac) {
        const char *as = auto_cases[ac];
        size_t alen = s_len(as);
        im_para_run ra = { 0u, (uint32_t)alen, f, 20 * IM_ONE, 0xFFFFFFFFu, 0, IM_PARA_DEC_NONE, false, 0, NULL, 0, 0, 0, NULL };
        im_para_style sta = { 0 };
        sta.base_dir = IM_BIDI_BASE_AUTO;
        im_paragraph pa;
        if (!im_paragraph_build(&pa, alloc, as, alen, &ra, 1u, &sta)) return fail("auto hard-break build");
        if (pa.line_count != 2u || pa.lines[0].base_level == pa.lines[1].base_level) {
            im_paragraph_destroy(&pa);
            return fail("auto hard-break expected opposite base levels");
        }
        bool doc_rtl = (pa.lines[0].base_level != 0u);
        im_caret_move_kind fwd_k = doc_rtl ? IM_CARET_MOVE_LEFT : IM_CARET_MOVE_RIGHT;
        im_caret_move_kind bwd_k = doc_rtl ? IM_CARET_MOVE_RIGHT : IM_CARET_MOVE_LEFT;
        im_caret_nav na;
        im_caret_nav_init(&na, (im_caret_pos){ 0u, IM_CARET_LEADING });
        uint32_t seen_b[16];
        uint8_t seen_a[16];
        int seen_n = 0;
        seen_b[seen_n] = na.active.byte_offset;
        seen_a[seen_n] = (uint8_t)na.active.affinity;
        ++seen_n;
        bool reached_line1 = false;
        for (int s = 0; s < 16; ++s) {
            im_caret_pos prev = na.active;
            im_caret_move(&pa, &na, fwd_k, false, 0);
            if (na.active.byte_offset == prev.byte_offset && na.active.affinity == prev.affinity) break;
            for (int k = 0; k < seen_n; ++k) {
                if (seen_b[k] == na.active.byte_offset && seen_a[k] == (uint8_t)na.active.affinity) {
                    im_paragraph_destroy(&pa);
                    return fail("visual walk cycled across opposite-direction AUTO hard break");
                }
            }
            if (seen_n < 16) {
                seen_b[seen_n] = na.active.byte_offset;
                seen_a[seen_n] = (uint8_t)na.active.affinity;
                ++seen_n;
            }
            im_caret_rect cr;
            if (im_caret_rect_for_pos(&pa, na.active, IM_ONE, &cr) && cr.line_index == 1u) reached_line1 = true;
        }
        if (!reached_line1) {
            im_paragraph_destroy(&pa);
            return fail("visual forward walk did not cross opposite-direction AUTO hard break");
        }
        /* Walk back in reverse direction without cycling and reach line 0. */
        seen_n = 0;
        bool reached_line0 = false;
        for (int s = 0; s < 16; ++s) {
            im_caret_pos prev = na.active;
            im_caret_move(&pa, &na, bwd_k, false, 0);
            if (na.active.byte_offset == prev.byte_offset && na.active.affinity == prev.affinity) break;
            for (int k = 0; k < seen_n; ++k) {
                if (seen_b[k] == na.active.byte_offset && seen_a[k] == (uint8_t)na.active.affinity) {
                    im_paragraph_destroy(&pa);
                    return fail("reverse visual walk cycled across opposite-direction AUTO hard break");
                }
            }
            if (seen_n < 16) {
                seen_b[seen_n] = na.active.byte_offset;
                seen_a[seen_n] = (uint8_t)na.active.affinity;
                ++seen_n;
            }
            im_caret_rect cr;
            if (im_caret_rect_for_pos(&pa, na.active, IM_ONE, &cr) && cr.line_index == 0u) reached_line0 = true;
        }
        if (!reached_line0) {
            im_paragraph_destroy(&pa);
            return fail("reverse visual walk did not return to line 0 across AUTO hard break");
        }
        /* Ctrl+Forward across opposite-direction AUTO hard break must reach text_len monotonically. */
        im_caret_move_kind wfwd_k = doc_rtl ? IM_CARET_MOVE_WORD_LEFT : IM_CARET_MOVE_WORD_RIGHT;
        im_caret_nav_init(&na, (im_caret_pos){ 0u, IM_CARET_LEADING });
        uint32_t prev_b = 0u;
        for (int s = 0; s < 8; ++s) {
            im_caret_move(&pa, &na, wfwd_k, false, 0);
            if (na.active.byte_offset < prev_b) {
                im_paragraph_destroy(&pa);
                return fail("Ctrl+Right/Left reversed across opposite-direction AUTO hard break");
            }
            prev_b = na.active.byte_offset;
            if (prev_b == (uint32_t)alen) break;
        }
        if (na.active.byte_offset != (uint32_t)alen) {
            im_paragraph_destroy(&pa);
            return fail("Ctrl+Right/Left did not reach end across AUTO hard break");
        }
        im_paragraph_destroy(&pa);
    }

    /* Regression (Finding 2): Selecting only the hard break on a nonempty RTL line or mixed LTR line
       must paint the 1px stub at the line's logical end caret X, not its visual start. */
    {
        const char *rtl_nl = "\xD7\x90\xD7\x91\n\xD7\x92\xD7\x93"; /* "אב\nגד", '\n' at byte 4..5 */
        im_para_run rrn = { 0u, (uint32_t)s_len(rtl_nl), f, 20 * IM_ONE, 0xFFFFFFFFu, 0, IM_PARA_DEC_NONE, false, 0, NULL, 0, 0, 0, NULL };
        im_para_style strn = { 0 };
        strn.base_dir = IM_BIDI_BASE_RTL;
        im_paragraph prn;
        if (!im_paragraph_build(&prn, alloc, rtl_nl, s_len(rtl_nl), &rrn, 1u, &strn)) return fail("rtl_nl build");
        im_caret_rect end_r;
        im_caret_rect_for_pos(&prn, (im_caret_pos){ 4u, IM_CARET_LEADING }, IM_ONE, &end_r);
        im_caret_sel_rect srs[4];
        uint32_t scnt = 0u;
        im_caret_selection_rects(&prn, (im_caret_pos){ 4u, IM_CARET_LEADING },
                                 (im_caret_pos){ 5u, IM_CARET_LEADING }, srs, 4u, &scnt);
        if (scnt != 1u || srs[0].line_index != 0u || srs[0].x != end_r.x) {
            im_paragraph_destroy(&prn);
            return fail("RTL newline-only selection stub not placed at logical end caret X");
        }
        im_paragraph_destroy(&prn);

        const char *mix_nl = "a \xD7\x90\xD7\x91\nc"; /* "a אב\nc", '\n' at byte 6..7 */
        im_para_run rmn = { 0u, (uint32_t)s_len(mix_nl), f, 20 * IM_ONE, 0xFFFFFFFFu, 0, IM_PARA_DEC_NONE, false, 0, NULL, 0, 0, 0, NULL };
        im_para_style stmn = { 0 };
        stmn.base_dir = IM_BIDI_BASE_LTR;
        im_paragraph pmn;
        if (!im_paragraph_build(&pmn, alloc, mix_nl, s_len(mix_nl), &rmn, 1u, &stmn)) return fail("mix_nl build");
        im_caret_rect_for_pos(&pmn, (im_caret_pos){ 6u, IM_CARET_LEADING }, IM_ONE, &end_r);
        scnt = 0u;
        im_caret_selection_rects(&pmn, (im_caret_pos){ 6u, IM_CARET_LEADING },
                                 (im_caret_pos){ 7u, IM_CARET_LEADING }, srs, 4u, &scnt);
        if (scnt != 1u || srs[0].line_index != 0u || srs[0].x != end_r.x) {
            im_paragraph_destroy(&pmn);
            return fail("mixed LTR newline-only selection stub not placed at logical end caret X");
        }
        im_paragraph_destroy(&pmn);
    }

    /* Regression (Finding 4): Selecting an entire long mixed line with >64 alternating RTL/LTR groups
       followed by a long Hebrew tail must coalesce in one pass into 1 selection rect. */
    {
        char long_buf[1600];
        size_t lp = 0u;
        for (int g = 0; g < 70 && lp + 6u < sizeof(long_buf); ++g) {
            long_buf[lp++] = '\xD7'; long_buf[lp++] = '\x90';
            long_buf[lp++] = '\xD7'; long_buf[lp++] = '\x91';
            long_buf[lp++] = 'a';
        }
        for (int h = 0; h < 200 && lp + 3u < sizeof(long_buf); ++h) {
            long_buf[lp++] = '\xD7'; long_buf[lp++] = '\x90';
        }
        long_buf[lp] = '\0';
        im_para_run rlong = { 0u, (uint32_t)lp, f, 20 * IM_ONE, 0xFFFFFFFFu, 0, IM_PARA_DEC_NONE, false, 0, NULL, 0, 0, 0, NULL };
        im_para_style stlong = { 0 };
        stlong.base_dir = IM_BIDI_BASE_LTR;
        im_paragraph plong;
        if (!im_paragraph_build(&plong, alloc, long_buf, lp, &rlong, 1u, &stlong)) return fail("long mixed sel build");
        im_caret_sel_rect srs[4];
        uint32_t scnt = 0u;
#ifdef IM_HOST_TEST
        extern uint64_t im_caret_sel_cluster_visits;
        im_caret_sel_cluster_visits = 0u;
#endif
        im_caret_selection_rects(&plong, (im_caret_pos){ 0u, IM_CARET_LEADING },
                                 (im_caret_pos){ (uint32_t)lp, IM_CARET_LEADING }, srs, 4u, &scnt);
        if (scnt != 1u || srs[0].width <= 0) {
            im_paragraph_destroy(&plong);
            return fail("long alternating mixed full-line selection did not coalesce to 1 rect");
        }
#ifdef IM_HOST_TEST
        /* 70*3 + 200 = 410 clusters; linear O(N) enumeration visits each cluster exactly once (<= 450). */
        if (im_caret_sel_cluster_visits == 0u || im_caret_sel_cluster_visits > 450u) {
            im_paragraph_destroy(&plong);
            return fail("long alternating mixed selection exceeded linear O(N) cluster visit bound");
        }
#endif
        im_paragraph_destroy(&plong);
    }

    if (ta.live_blocks != 0) return fail("leak in caret bidi test");
    return true;
}

static bool test_layout_and_textbox_rtl(const im_font *f) {
    track_alloc ta;
    im_allocator alloc = make_track_alloc(&ta);

    /* 1. Element-level FlowDirection mirroring on im_tree + im_layout_arrange. */
    im_tree tree;
    if (!im_tree_init(&tree, alloc)) return fail("tree init");
    im_node *root = im_tree_create_node(&tree, IM_ELEM_BORDER, NULL);
    im_node *child = im_tree_create_node(&tree, IM_ELEM_BORDER, NULL);
    if (!root || !child || !im_tree_append_child(&tree, root, child)) {
        im_tree_destroy(&tree);
        return fail("tree nodes");
    }
    tree.root = root;
    im_node_set_size(root, 200 * IM_ONE, 100 * IM_ONE);
    im_node_set_size(child, 50 * IM_ONE, 40 * IM_ONE);
    im_node_set_alignment(child, IM_ALIGN_START, IM_ALIGN_START);
    im_node_set_margin(child, (im_thickness){ 10 * IM_ONE, 5 * IM_ONE, 0, 0 });

    im_layout_measure(&tree, root, (im_size){ 200 * IM_ONE, 100 * IM_ONE }, IM_ONE);
    im_layout_arrange(&tree, root, (im_rect){ 0, 0, 200 * IM_ONE, 100 * IM_ONE }, IM_ONE);
    if (child->absolute_rect.left != 10 * IM_ONE || child->absolute_rect.right != 60 * IM_ONE) {
        im_tree_destroy(&tree);
        return fail("LTR child rect wrong");
    }

    im_node_set_flow_direction(root, IM_FLOW_RTL);
    im_layout_measure(&tree, root, (im_size){ 200 * IM_ONE, 100 * IM_ONE }, IM_ONE);
    im_layout_arrange(&tree, root, (im_rect){ 0, 0, 200 * IM_ONE, 100 * IM_ONE }, IM_ONE);
    /* Mirrored in 200px parent: [200 - 10 - 50, 200 - 10] = [140, 190]! */
    if (child->absolute_rect.left != 140 * IM_ONE || child->absolute_rect.right != 190 * IM_ONE) {
        im_tree_destroy(&tree);
        return fail("RTL mirrored child rect wrong");
    }

    /* 2. TextBox attached to node: FlowDirection flip invalidates cached paragraph & flips base_dir. */
    im_palette pal = { .theme = IM_DARK };
    im_textbox tb;
    if (!im_textbox_init(&tb, alloc, NULL, &pal)) {
        im_tree_destroy(&tree);
        return fail("textbox init");
    }
    im_textbox_attach_node(&tb, child, &pal);
    im_textbox_set_font(&tb, f, 20 * IM_ONE);
    if (!im_textbox_set_text(&tb, "\xD7\xA9\xD7\x9C", 4u, 0u)) {
        im_textbox_destroy(&tb);
        im_tree_destroy(&tree);
        return fail("textbox set_text");
    }
    im_rect bounds = { 0, 0, 200 * IM_ONE, 40 * IM_ONE };
    im_input_event ev = { 0 };
    ev.kind = IM_INPUT_POINTER_DOWN;
    ev.dev_x = 180;
    ev.dev_y = 20;
    bool rep = false;
    (void)im_textbox_handle_event(&tb, &ev, bounds, IM_ONE, NULL, 10u, &rep);
    if (!tb.para_valid || tb.para.style.base_dir != IM_BIDI_BASE_RTL || tb.para.style.align != IM_PARA_ALIGN_RIGHT) {
        im_textbox_destroy(&tb);
        im_tree_destroy(&tree);
        return fail("RTL textbox did not build RTL paragraph");
    }
    /* RTL clear button must anchor to the visual left edge (bounds.left + 2) instead of right edge. */
    im_rect del_rtl = im_textbox_delete_button_rect(&tb, bounds);
    if (del_rtl.left != bounds.left + 2 * IM_ONE) {
        im_textbox_destroy(&tb);
        im_tree_destroy(&tree);
        return fail("RTL textbox delete button not mirrored to visual left");
    }
    /* RTL overflow scroll: long Hebrew text in narrow TextBox must allow negative scroll_x to keep caret visible. */
    const char *long_he = "\xD7\xA9\xD7\x9C\xD7\x95\xD7\x9D \xD7\xA2\xD7\x95\xD7\x9C\xD7\x9D \xD7\x91\xD7\x93\xD7\x99\xD7\xA7\xD7\x94 \xD7\x9E\xD7\xA1\xD7\xA4\xD7\xA8 \xD7\x98\xD7\xA7\xD7\xA1\xD7\x98";
    if (!im_textbox_set_text(&tb, long_he, s_len(long_he), 12u)) {
        im_textbox_destroy(&tb);
        im_tree_destroy(&tree);
        return fail("RTL overflow set_text");
    }
    uint32_t tb_px[200 * 40];
    for (size_t i = 0; i < 200 * 40; ++i) tb_px[i] = 0u;
    im_surface tb_surf = { .pixels = tb_px, .width = 200, .height = 40, .stride = 200, .scale = IM_ONE };
    tb_surf.palette = pal;
    im_textbox_set_focus(&tb, true, 14u);
    (void)im_textbox_draw(&tb, &tb_surf, bounds, 16u);
    if (!tb.para_valid || tb.scroll_x >= 0) {
        im_textbox_destroy(&tb);
        im_tree_destroy(&tree);
        return fail("RTL overflow TextBox did not scroll to negative x for logical end caret");
    }
    /* OOM during FlowDirection rebuild must preserve the prior valid paragraph. */
    im_node_set_flow_direction(root, IM_FLOW_LTR);
    ta.alloc_count = 0;
    ta.fail_after = 0;
    (void)im_textbox_handle_event(&tb, &ev, bounds, IM_ONE, NULL, 18u, &rep);
    ta.fail_after = -1;
    if (!tb.para_valid || tb.para.style.base_dir != IM_BIDI_BASE_RTL) {
        im_textbox_destroy(&tb);
        im_tree_destroy(&tree);
        return fail("OOM during TextBox FlowDirection rebuild destroyed prior paragraph");
    }
    /* Verify FlowDirection cache invalidation when inner_w is identical (read-only hides DeleteButton). */
    im_node_set_flow_direction(root, IM_FLOW_RTL);
    im_textbox_set_read_only(&tb, true, 19u);
    (void)im_textbox_handle_event(&tb, &ev, bounds, IM_ONE, NULL, 19u, &rep);
    if (!tb.para_valid || tb.para.style.base_dir != IM_BIDI_BASE_RTL) {
        im_textbox_destroy(&tb);
        im_tree_destroy(&tree);
        return fail("RTL read-only textbox paragraph invalid");
    }
    im_node_set_flow_direction(root, IM_FLOW_LTR);
    (void)im_textbox_handle_event(&tb, &ev, bounds, IM_ONE, NULL, 20u, &rep);
    if (!tb.para_valid || tb.para.style.base_dir != IM_BIDI_BASE_LTR || tb.para.style.align != IM_PARA_ALIGN_LEFT) {
        im_textbox_destroy(&tb);
        im_tree_destroy(&tree);
        return fail("FlowDirection change did not invalidate TextBox cached paragraph");
    }
    /* Safe refusal under initial-layout OOM on font-backed TextBox: text-area click (x=60, outside clear button)
       and key move must preserve BOTH selection endpoints untouched, then recover when memory is available. */
    im_textbox tb_oom;
    if (!im_textbox_init(&tb_oom, alloc, NULL, &pal)) {
        im_textbox_destroy(&tb);
        im_tree_destroy(&tree);
        return fail("tb_oom init");
    }
    im_textbox_set_font(&tb_oom, f, 20 * IM_ONE);
    if (!im_textbox_set_text(&tb_oom, "ab\xD7\xA9\xD7\x9C", 6u, 0u)) {
        im_textbox_destroy(&tb_oom);
        im_textbox_destroy(&tb);
        im_tree_destroy(&tree);
        return fail("tb_oom set_text");
    }
    im_textbox_set_selection_utf8(&tb_oom, 1u, 4u);
    im_input_event text_click = { 0 };
    text_click.kind = IM_INPUT_POINTER_DOWN;
    text_click.dev_x = 60;
    text_click.dev_y = 20;
    ta.alloc_count = 0;
    ta.fail_after = 0;
    (void)im_textbox_handle_event(&tb_oom, &text_click, bounds, IM_ONE, NULL, 25u, &rep);
    im_input_event key_ev = { 0 };
    key_ev.kind = IM_INPUT_KEY_DOWN;
    key_ev.key = 0x27u; /* VK_RIGHT */
    (void)im_textbox_handle_event(&tb_oom, &key_ev, bounds, IM_ONE, NULL, 26u, &rep);
    ta.fail_after = -1;
    if (tb_oom.para_valid || tb_oom.nav.anchor.byte_offset != 1u || tb_oom.nav.active.byte_offset != 4u) {
        im_textbox_destroy(&tb_oom);
        im_textbox_destroy(&tb);
        im_tree_destroy(&tree);
        return fail("font-backed TextBox under OOM did not preserve both selection endpoints");
    }
    /* Recovery once memory is available: text-area click rebuilds paragraph and updates caret. */
    (void)im_textbox_handle_event(&tb_oom, &text_click, bounds, IM_ONE, NULL, 27u, &rep);
    if (!tb_oom.para_valid || tb_oom.nav.anchor.byte_offset != tb_oom.nav.active.byte_offset) {
        im_textbox_destroy(&tb_oom);
        im_textbox_destroy(&tb);
        im_tree_destroy(&tree);
        return fail("TextBox did not recover after OOM cleared");
    }
    im_textbox_destroy(&tb_oom);
    im_textbox_destroy(&tb);
    im_tree_destroy(&tree);
    if (ta.live_blocks != 0) return fail("leak in layout/textbox RTL test");
    return true;
}

/* Probe mode: --probe <font_path> <base_dir:0|1|-1> <max_width_px> <text_file>
   Outputs line-by-line visual glyph order (byte offsets) and mirrored codepoints for WinUI parity comparison. */
static int run_probe(const char *font_path, int base_dir_i, int64_t max_w_px, const char *text_path) {
    size_t flen = 0u, tlen = 0u;
    uint8_t *fdata = read_all_file_utf8(font_path, &flen);
    uint8_t *tdata = read_all_file_utf8(text_path, &tlen);
    if (!fdata || !tdata) {
        if (fdata) raw_free(fdata);
        if (tdata) raw_free(tdata);
        return 2;
    }
    im_font font;
    if (!im_font_init(&font, fdata, flen)) {
        raw_free(fdata);
        raw_free(tdata);
        return 3;
    }
    track_alloc ta;
    im_allocator alloc = make_track_alloc(&ta);
    im_para_run run = { 0u, (uint32_t)tlen, &font, 20 * IM_ONE, 0xFFFFFFFFu, 0, IM_PARA_DEC_NONE, false, 0, NULL, 0, 0, 0, NULL };
    im_para_style st = { 0 };
    st.max_width = (max_w_px > 0) ? (im_fixed)(max_w_px * IM_ONE) : 0;
    st.wrap = (max_w_px > 0) ? IM_PARA_WRAP : IM_PARA_NO_WRAP;
    st.base_dir = (im_bidi_base_dir)base_dir_i;
    im_paragraph p;
    if (!im_paragraph_build(&p, alloc, (const char *)tdata, tlen, &run, 1u, &st)) {
        raw_free(fdata);
        raw_free(tdata);
        return 4;
    }
    put_s("LINES "); put_i64((int64_t)p.line_count); put_s("\n");
    for (uint32_t li = 0u; li < p.line_count; ++li) {
        const im_para_line *ln = &p.lines[li];
        put_s("LINE "); put_i64((int64_t)li);
        put_s(" base="); put_i64((int64_t)ln->base_level);
        put_s(" bytes="); put_i64((int64_t)ln->byte_start); put_s(".."); put_i64((int64_t)ln->byte_end);
        put_s(" glyphs="); put_i64((int64_t)ln->glyph_count); put_s("\n");
        for (uint32_t gi = 0u; gi < ln->glyph_count; ++gi) {
            const im_para_glyph *g = &p.glyphs[ln->glyph_start + gi];
            put_s("  G "); put_i64((int64_t)g->byte_offset);
            put_s(" len="); put_i64((int64_t)g->byte_len);
            put_s(" lvl="); put_i64((int64_t)g->bidi_level);
            put_s(" x="); put_i64(g->x);
            put_s(" adv="); put_i64((int64_t)g->advance);
            put_s(" gid="); put_i64((int64_t)g->glyph_id);
            put_s("\n");
        }
    }
    im_paragraph_destroy(&p);
    raw_free(fdata);
    raw_free(tdata);
    return (ta.live_blocks == 0) ? 0 : 5;
}

static int hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static size_t decode_hex_utf8(const char *hex, char *out, size_t cap) {
    size_t n = 0u;
    while (hex[0] && hex[1] && n + 1u < cap) {
        int hi = hex_nibble(hex[0]);
        int lo = hex_nibble(hex[1]);
        if (hi < 0 || lo < 0) break;
        out[n++] = (char)((hi << 4) | lo);
        hex += 2;
    }
    out[n] = '\0';
    return n;
}

/* Batch mode: --bidi-batch <font_path> <batch_file>
   Supports lines:
     BIDI <base_dir:0|1|-1> <max_width_px> <font_size_px> <hex_utf8>
     BIDI_SEL <base_dir:0|1|-1> <max_width_px> <font_size_px> <a_byte> <b_byte> <hex_utf8> */
static int run_bidi_batch(const char *font_path, const char *batch_path) {
    size_t flen = 0u, blen = 0u;
    uint8_t *fdata = read_all_file_utf8(font_path, &flen);
    uint8_t *bdata = read_all_file_utf8(batch_path, &blen);
    if (!fdata || !bdata) {
        if (fdata) raw_free(fdata);
        if (bdata) raw_free(bdata);
        return 2;
    }
    im_font font;
    if (!im_font_init(&font, fdata, flen)) {
        raw_free(fdata);
        raw_free(bdata);
        return 3;
    }
    track_alloc ta;
    im_allocator alloc = make_track_alloc(&ta);
    char utf8[4096];
    size_t pos = 0u;
    uint32_t case_idx = 0u;
    while (pos < blen) {
        size_t eol = pos;
        while (eol < blen && bdata[eol] != '\n' && bdata[eol] != '\r') ++eol;
        if (eol > pos) {
            char line[8192];
            size_t llen = eol - pos;
            if (llen >= sizeof(line)) llen = sizeof(line) - 1u;
            for (size_t i = 0; i < llen; ++i) line[i] = (char)bdata[pos + i];
            line[llen] = '\0';
            char *toks[8];
            int nt = 0;
            char *q = line;
            while (*q && nt < 8) {
                while (*q == ' ' || *q == '\t') ++q;
                if (!*q) break;
                toks[nt++] = q;
                while (*q && *q != ' ' && *q != '\t') ++q;
                if (*q) *q++ = '\0';
            }
            if (nt >= 5 && s_eq(toks[0], "BIDI")) {
                int bdir = (int)parse_i64(toks[1]);
                int64_t mw = parse_i64(toks[2]);
                int64_t fsz = parse_i64(toks[3]);
                size_t tlen = decode_hex_utf8(toks[4], utf8, sizeof(utf8));
                im_para_run run = { 0u, (uint32_t)tlen, &font, (im_fixed)(fsz * IM_ONE), 0xFFFFFFFFu, 0, IM_PARA_DEC_NONE, true, 0, NULL, 0, 0, 0, NULL };
                im_para_style st = { 0 };
                st.max_width = (mw > 0) ? (im_fixed)(mw * IM_ONE) : 0;
                st.wrap = (mw > 0) ? IM_PARA_WRAP : IM_PARA_NO_WRAP;
                st.align = (bdir == 1) ? IM_PARA_ALIGN_RIGHT : IM_PARA_ALIGN_LEFT;
                st.base_dir = (im_bidi_base_dir)bdir;
                im_paragraph p;
                if (!im_paragraph_build(&p, alloc, utf8, tlen, &run, 1u, &st)) {
                    raw_free(fdata); raw_free(bdata); return 4;
                }
                put_s("BIDI "); put_i64((int64_t)case_idx); put_s(" "); put_i64((int64_t)p.line_count); put_s("\n");
                for (uint32_t li = 0u; li < p.line_count; ++li) {
                    const im_para_line *ln = &p.lines[li];
                    put_s("L "); put_i64((int64_t)ln->base_level); put_s(" ");
                    put_i64((int64_t)ln->byte_start); put_s(" "); put_i64((int64_t)ln->byte_end);
                    for (uint32_t gi = 0u; gi < ln->glyph_count; ++gi) {
                        const im_para_glyph *g = &p.glyphs[ln->glyph_start + gi];
                        if (g->is_ellipsis || g->byte_len == 0u || (g->font == NULL && g->missing_cp == 0u && g->advance == 0)) continue;
                        put_s(" "); put_i64((int64_t)g->byte_offset); put_s(":"); put_i64(g->x); put_s(":"); put_i64((int64_t)g->bidi_level);
                    }
                    put_s("\n");
                }
                im_paragraph_destroy(&p);
                ++case_idx;
            } else if (nt >= 7 && s_eq(toks[0], "BIDI_SEL")) {
                int bdir = (int)parse_i64(toks[1]);
                int64_t mw = parse_i64(toks[2]);
                int64_t fsz = parse_i64(toks[3]);
                uint32_t a_b = (uint32_t)parse_i64(toks[4]);
                uint32_t b_b = (uint32_t)parse_i64(toks[5]);
                size_t tlen = decode_hex_utf8(toks[6], utf8, sizeof(utf8));
                im_para_run run = { 0u, (uint32_t)tlen, &font, (im_fixed)(fsz * IM_ONE), 0xFFFFFFFFu, 0, IM_PARA_DEC_NONE, true, 0, NULL, 0, 0, 0, NULL };
                im_para_style st = { 0 };
                st.max_width = (mw > 0) ? (im_fixed)(mw * IM_ONE) : 0;
                st.wrap = (mw > 0) ? IM_PARA_WRAP : IM_PARA_NO_WRAP;
                st.align = (bdir == 1) ? IM_PARA_ALIGN_RIGHT : IM_PARA_ALIGN_LEFT;
                st.base_dir = (im_bidi_base_dir)bdir;
                im_paragraph p;
                if (!im_paragraph_build(&p, alloc, utf8, tlen, &run, 1u, &st)) {
                    raw_free(fdata); raw_free(bdata); return 4;
                }
                im_caret_sel_rect rects[32];
                uint32_t cnt = 0u;
                (void)im_caret_selection_rects(&p, (im_caret_pos){ a_b, IM_CARET_LEADING },
                                               (im_caret_pos){ b_b, IM_CARET_LEADING }, rects, 32u, &cnt);
                put_s("SEL "); put_i64((int64_t)cnt);
                for (uint32_t ri = 0u; ri < cnt && ri < 32u; ++ri) {
                    put_s(" "); put_i64((int64_t)rects[ri].line_index);
                    put_s(":"); put_i64(rects[ri].x);
                    put_s(":"); put_i64(rects[ri].width);
                }
                put_s("\n");
                im_paragraph_destroy(&p);
            } else if (nt >= 5 && s_eq(toks[0], "BIDI_CARET")) {
                int bdir = (int)parse_i64(toks[1]);
                int64_t mw = parse_i64(toks[2]);
                int64_t fsz = parse_i64(toks[3]);
                size_t tlen = decode_hex_utf8(toks[4], utf8, sizeof(utf8));
                im_para_run run = { 0u, (uint32_t)tlen, &font, (im_fixed)(fsz * IM_ONE), 0xFFFFFFFFu, 0, IM_PARA_DEC_NONE, true, 0, NULL, 0, 0, 0, NULL };
                im_para_style st = { 0 };
                st.max_width = (mw > 0) ? (im_fixed)(mw * IM_ONE) : 0;
                st.wrap = (mw > 0) ? IM_PARA_WRAP : IM_PARA_NO_WRAP;
                st.align = (bdir == 1) ? IM_PARA_ALIGN_RIGHT : IM_PARA_ALIGN_LEFT;
                st.base_dir = (im_bidi_base_dir)bdir;
                im_paragraph p;
                if (!im_paragraph_build(&p, alloc, utf8, tlen, &run, 1u, &st)) {
                    raw_free(fdata); raw_free(bdata); return 4;
                }
                /* Emit visual Right traversal starting from visual leftmost stop (Home in LTR, End in RTL)
                   and logical Home/End caret X coordinates. */
                im_caret_nav nav;
                im_caret_nav_init(&nav, (im_caret_pos){ 0u, IM_CARET_LEADING });
                im_caret_rect r_home, r_end;
                (void)im_caret_move(&p, &nav, IM_CARET_MOVE_LINE_HOME, false, 0);
                (void)im_caret_rect_for_pos(&p, nav.active, IM_ONE, &r_home);
                (void)im_caret_move(&p, &nav, IM_CARET_MOVE_LINE_END, false, 0);
                (void)im_caret_rect_for_pos(&p, nav.active, IM_ONE, &r_end);
                /* Walk visual Right from visual left edge (x = -1000 px hit-test). */
                im_caret_hit h0;
                (void)im_caret_hit_test(&p, -1000 * IM_ONE, p.lines[0].y + (int64_t)p.lines[0].height / 2, &h0);
                im_caret_nav_init(&nav, h0.pos);
                put_s("CARET home="); put_i64(r_home.x);
                put_s(" end="); put_i64(r_end.x);
                put_s(" walk=");
                im_caret_rect prev_r;
                (void)im_caret_rect_for_pos(&p, nav.active, IM_ONE, &prev_r);
                put_i64((int64_t)nav.active.byte_offset); put_s(":"); put_i64((int64_t)nav.active.affinity);
                for (int s = 0; s < 128; ++s) {
                    (void)im_caret_move(&p, &nav, IM_CARET_MOVE_RIGHT, false, 0);
                    im_caret_rect cur_r;
                    (void)im_caret_rect_for_pos(&p, nav.active, IM_ONE, &cur_r);
                    if (cur_r.x == prev_r.x && cur_r.line_index == prev_r.line_index) break;
                    put_s(","); put_i64((int64_t)nav.active.byte_offset); put_s(":"); put_i64((int64_t)nav.active.affinity);
                    prev_r = cur_r;
                }
                if (nt >= 6 && toks[5][0]) {
                    im_caret_nav knav;
                    im_caret_nav_init(&knav, (im_caret_pos){ 0u, IM_CARET_LEADING });
                    im_caret_rect sr0;
                    (void)im_caret_rect_for_pos(&p, knav.active, IM_ONE, &sr0);
                    put_s(" start_x="); put_i64(sr0.x);
                    put_s(" steps=");
                    const char *ap = toks[5];
                    bool first_st = true;
                    while (*ap) {
                        const char *ae = ap;
                        while (*ae && *ae != ',') ++ae;
                        size_t alen = (size_t)(ae - ap);
                        bool shift = (alen > 2u && ap[0] == 'S' && ap[1] == '+');
                        const char *mv = shift ? (ap + 2) : ap;
                        size_t mlen = shift ? (alen - 2u) : alen;
                        im_caret_move_kind mk = IM_CARET_MOVE_RIGHT;
                        bool valid_mk = true;
                        if (mlen == 1u && mv[0] == 'L') mk = IM_CARET_MOVE_LEFT;
                        else if (mlen == 1u && mv[0] == 'R') mk = IM_CARET_MOVE_RIGHT;
                        else if (mlen == 2u && mv[0] == 'W' && mv[1] == 'L') mk = IM_CARET_MOVE_WORD_LEFT;
                        else if (mlen == 2u && mv[0] == 'W' && mv[1] == 'R') mk = IM_CARET_MOVE_WORD_RIGHT;
                        else if (mlen == 1u && mv[0] == 'U') mk = IM_CARET_MOVE_UP;
                        else if (mlen == 1u && mv[0] == 'D') mk = IM_CARET_MOVE_DOWN;
                        else if (mlen == 1u && mv[0] == 'H') mk = IM_CARET_MOVE_LINE_HOME;
                        else if (mlen == 1u && mv[0] == 'E') mk = IM_CARET_MOVE_LINE_END;
                        else valid_mk = false;
                        if (valid_mk) (void)im_caret_move(&p, &knav, mk, shift, 0);
                        im_caret_rect sr;
                        (void)im_caret_rect_for_pos(&p, knav.active, IM_ONE, &sr);
                        if (!first_st) put_s(",");
                        first_st = false;
                        put_i64((int64_t)knav.active.byte_offset); put_s(":");
                        put_i64((int64_t)knav.active.affinity); put_s(":");
                        put_i64((int64_t)sr.line_index); put_s(":");
                        put_i64(sr.x);
                        ap = (*ae == ',') ? (ae + 1) : ae;
                    }
                }
                put_s("\n");
                im_paragraph_destroy(&p);
            }
        }
        pos = eol;
        while (pos < blen && (bdata[pos] == '\n' || bdata[pos] == '\r')) ++pos;
    }
    raw_free(fdata);
    raw_free(bdata);
    return (ta.live_blocks == 0) ? 0 : 5;
}

static int run_all_tests(int argc, char **argv) {
    if (argc >= 6 && s_eq(argv[1], "--probe")) {
        return run_probe(argv[2], (int)parse_i64(argv[3]), parse_i64(argv[4]), argv[5]);
    }
    if (argc >= 4 && s_eq(argv[1], "--bidi-batch")) {
        return run_bidi_batch(argv[2], argv[3]);
    }
    synth_font_buf sfb = { 0 };
    if (!build_synth_bidi_font(&sfb)) return 1;
    bool ok = test_bidi_unit_and_edge_cases() &&
              test_paragraph_bidi_and_edits(&sfb.font) &&
              test_caret_and_selection_bidi(&sfb.font) &&
              test_layout_and_textbox_rtl(&sfb.font);
    raw_free(sfb.data);
    if (!ok) return 1;
    put_s("PASS\n");
    return 0;
}

#ifdef IM_HOST_TEST
int main(int argc, char **argv) {
    return run_all_tests(argc, argv);
}
#else
int im_main(void) {
    const wchar_t *cmd = GetCommandLineW();
    char *argv[16];
    char buf[2048];
    int argc = 0;
    size_t bi = 0u;
    const wchar_t *p = cmd;
    while (*p && argc < 16) {
        while (*p == L' ' || *p == L'\t') ++p;
        if (!*p) break;
        bool q = (*p == L'"');
        if (q) ++p;
        argv[argc++] = &buf[bi];
        while (*p && (q ? (*p != L'"') : (*p != L' ' && *p != L'\t'))) {
            uint32_t cp = (uint32_t)(uint16_t)*p++;
            if (cp >= 0xD800u && cp <= 0xDBFFu && *p >= 0xDC00 && *p <= 0xDFFF) {
                cp = 0x10000u + (((cp - 0xD800u) << 10) | ((uint32_t)(uint16_t)*p++ - 0xDC00u));
            }
            if (cp < 0x80u) {
                if (bi + 1u < sizeof(buf)) buf[bi++] = (char)cp;
            } else if (cp < 0x800u) {
                if (bi + 2u < sizeof(buf)) {
                    buf[bi++] = (char)(0xC0u | (cp >> 6));
                    buf[bi++] = (char)(0x80u | (cp & 0x3Fu));
                }
            } else if (cp < 0x10000u) {
                if (bi + 3u < sizeof(buf)) {
                    buf[bi++] = (char)(0xE0u | (cp >> 12));
                    buf[bi++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
                    buf[bi++] = (char)(0x80u | (cp & 0x3Fu));
                }
            } else {
                if (bi + 4u < sizeof(buf)) {
                    buf[bi++] = (char)(0xF0u | (cp >> 18));
                    buf[bi++] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
                    buf[bi++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
                    buf[bi++] = (char)(0x80u | (cp & 0x3Fu));
                }
            }
        }
        if (bi < sizeof(buf)) buf[bi++] = '\0';
        if (q && *p == L'"') ++p;
    }
    return run_all_tests(argc, argv);
}
#endif
