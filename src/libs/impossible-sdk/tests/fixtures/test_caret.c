/* D01 T02 s5: self-test and WinUI live-comparison probe for ui/caret.{h,c}. */
#include <windows.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "caret.h"
#include "frame.h"
#include "host.h"

static void *raw_alloc(size_t n) { return HeapAlloc(GetProcessHeap(), 0, n ? n : 1u); }
static void raw_free(void *p) { if (p) HeapFree(GetProcessHeap(), 0, p); }

static void *t_alloc(IM_CONTEXT void *ctx, size_t n) { (void)ctx; return raw_alloc(n); }
static void *t_realloc(IM_CONTEXT void *ctx, void *p, size_t old_n, size_t new_n) {
    (void)ctx;
    if (!p) return raw_alloc(new_n);
    if (new_n == 0u) { raw_free(p); return NULL; }
    void *q = raw_alloc(new_n);
    if (!q) return NULL;
    size_t c = (old_n < new_n) ? old_n : new_n;
    const uint8_t *s = (const uint8_t *)p;
    uint8_t *d = (uint8_t *)q;
    for (size_t i = 0; i < c; ++i) d[i] = s[i];
    raw_free(p);
    return q;
}
static void t_free(IM_CONTEXT void *ctx, void *p, size_t n) { (void)ctx; (void)n; raw_free(p); }
static im_allocator make_alloc(void) {
    im_allocator a = { t_alloc, t_realloc, t_free, NULL };
    return a;
}

static size_t str_len(const char *s) { size_t n = 0; while (s[n]) ++n; return n; }
static bool str_eq(const char *a, const char *b) {
    size_t i = 0;
    while (a[i] && b[i]) { if (a[i] != b[i]) return false; ++i; }
    return a[i] == b[i];
}
static void put_s(const char *s) {
    DWORD w = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)str_len(s), &w, NULL);
}
static void put_i64(int64_t v) {
    char buf[32];
    size_t n = 0;
    uint64_t u;
    if (v < 0) { buf[n++] = '-'; u = (uint64_t)(-(v + 1)) + 1u; }
    else { u = (uint64_t)v; }
    char rev[24];
    size_t rn = 0;
    if (u == 0) rev[rn++] = '0';
    while (u > 0) { rev[rn++] = (char)('0' + (u % 10u)); u /= 10u; }
    while (rn > 0) buf[n++] = rev[--rn];
    DWORD w = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), buf, (DWORD)n, &w, NULL);
}
static bool fail(const char *msg) {
    put_s("FAIL: "); put_s(msg); put_s("\n");
    return false;
}

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
static int64_t parse_i64(const char *s) {
    bool neg = false;
    size_t i = 0;
    if (s[0] == '-') { neg = true; i = 1; }
    int64_t v = 0;
    while (s[i] >= '0' && s[i] <= '9') { v = v * 10 + (s[i] - '0'); ++i; }
    return neg ? -v : v;
}

static uint8_t *read_all_file_w(const wchar_t *path, size_t *out_len) {
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return NULL;
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(f, &sz) || sz.QuadPart <= 0 || sz.QuadPart > 64 * 1024 * 1024) {
        CloseHandle(f);
        return NULL;
    }
    size_t len = (size_t)sz.QuadPart;
    uint8_t *buf = (uint8_t *)raw_alloc(len);
    if (!buf) { CloseHandle(f); return NULL; }
    size_t got = 0;
    while (got < len) {
        DWORD chunk = 0;
        DWORD want = (DWORD)((len - got) > 0x100000u ? 0x100000u : (len - got));
        if (!ReadFile(f, buf + got, want, &chunk, NULL) || chunk == 0) {
            raw_free(buf);
            CloseHandle(f);
            return NULL;
        }
        got += chunk;
    }
    CloseHandle(f);
    *out_len = len;
    return buf;
}

static void narrow_arg(const wchar_t *w, char *out, size_t cap) {
    size_t i = 0;
    while (w[i] && i + 1u < cap) { out[i] = (char)(w[i] & 0x7Fu); ++i; }
    out[i] = '\0';
}

static uint32_t count_color(const uint32_t *px, uint32_t n, uint32_t rgb) {
    uint32_t c = 0;
    for (uint32_t i = 0; i < n; ++i) {
        if ((px[i] & 0x00FFFFFFu) == (rgb & 0x00FFFFFFu)) ++c;
    }
    return c;
}

/* 1. Caret rects, soft-wrap affinity, mixed-size, collapsed/soft-hyphen/trimmed, and normalize after edit. */
static bool test_caret_rects_and_normalize(im_allocator alloc, const im_font *selawk, const im_font *cascadia) {
    im_para_style st = { 0 };
    im_para_run r_empty[1] = { { 0, 0, selawk, 16 * IM_ONE, 0xFFFFFFFFu, 0, 0, true, 0, NULL, 0, 0, 0, NULL } };
    im_paragraph pe;
    if (!im_paragraph_build(&pe, alloc, "", 0, r_empty, 1, &st)) return fail("empty build");
    im_caret_rect cr;
    im_caret_pos p0 = { 0, IM_CARET_LEADING };
    if (!im_caret_rect_for_pos(&pe, p0, 2 * IM_ONE, &cr)) return fail("empty caret rect");
    if (cr.x != 0 || cr.y != 0 || cr.width != 2 * IM_ONE || cr.height != pe.lines[0].height || cr.line_index != 0) {
        return fail("empty caret rect values");
    }
    if (!im_caret_rect_for_pos(&pe, p0, 0, &cr) || cr.width != IM_ONE) {
        return fail("caret_width <= 0 default");
    }
    im_paragraph_destroy(&pe);

    /* Soft-wrap affinity: TRAILING stays at end of line 0; LEADING moves to start of line 1. */
    const char *wtxt = "alpha beta gamma";
    im_para_run rw[1] = { { 0, (uint32_t)str_len(wtxt), selawk, 16 * IM_ONE, 0xFFFFFFFFu, 0, 0, true, 0, NULL, 0, 0, 0, NULL } };
    im_para_style sw = { 0 };
    sw.max_width = 75 * IM_ONE;
    sw.wrap = IM_PARA_WRAP;
    im_paragraph pw;
    if (!im_paragraph_build(&pw, alloc, wtxt, str_len(wtxt), rw, 1, &sw)) return fail("wrap build");
    if (pw.line_count < 2) return fail("wrap needs >= 2 lines");
    uint32_t wrap_off = pw.lines[0].byte_end;
    if (pw.lines[1].byte_start != wrap_off) return fail("soft wrap boundary mismatch");
    im_caret_rect r_tr, r_ld;
    im_caret_pos pt = { wrap_off, IM_CARET_TRAILING };
    im_caret_pos pl = { wrap_off, IM_CARET_LEADING };
    if (!im_caret_rect_for_pos(&pw, pt, IM_ONE, &r_tr) || !im_caret_rect_for_pos(&pw, pl, IM_ONE, &r_ld)) {
        return fail("wrap caret rects");
    }
    if (r_tr.line_index != 0 || r_ld.line_index != 1) return fail("wrap affinity line mismatch");
    if (r_tr.x <= 0 || r_ld.x != 0) return fail("wrap affinity x mismatch");
    im_paragraph_destroy(&pw);

    /* Mixed-size runs: caret height matches unified line box across both runs. */
    const char *mtxt = "SmallBIG";
    im_para_run rm[2] = {
        { 0, 5, selawk, 12 * IM_ONE, 0xFFFFFFFFu, 0, 0, true, 0, NULL, 0, 0, 0, NULL },
        { 5, 8, cascadia, 28 * IM_ONE, 0xFFFFFFFFu, 0, 0, true, 0, NULL, 0, 0, 0, NULL },
    };
    im_paragraph pm;
    if (!im_paragraph_build(&pm, alloc, mtxt, 8, rm, 2, &st)) return fail("mixed build");
    im_caret_rect r_s, r_b;
    im_caret_pos ps = { 1, IM_CARET_LEADING };
    im_caret_pos pb = { 6, IM_CARET_LEADING };
    if (!im_caret_rect_for_pos(&pm, ps, IM_ONE, &r_s) || !im_caret_rect_for_pos(&pm, pb, IM_ONE, &r_b)) {
        return fail("mixed caret rects");
    }
    if (r_s.height != pm.lines[0].height || r_b.height != pm.lines[0].height || r_s.y != r_b.y) {
        return fail("mixed caret height/y mismatch");
    }
    im_paragraph_destroy(&pm);

    /* Collapsed whitespace: Right from byte 0 on "  a b  " advances through visible chars without underflow/stall. */
    const char *ctxt = "  a b  ";
    im_para_run rc[1] = { { 0, (uint32_t)str_len(ctxt), selawk, 16 * IM_ONE, 0xFFFFFFFFu, 0, 0, true, 0, NULL, 0, 0, 0, NULL } };
    im_para_style sc = { 0 };
    sc.whitespace = IM_PARA_WS_COLLAPSE;
    im_paragraph pc;
    if (!im_paragraph_build(&pc, alloc, ctxt, str_len(ctxt), rc, 1, &sc)) return fail("collapse build");
    im_caret_pos pc_mid = { 4, IM_CARET_LEADING };
    if (!im_caret_rect_for_pos(&pc, pc_mid, IM_ONE, &cr) || cr.x <= 0) return fail("collapse caret rect");
    im_caret_nav cnav;
    im_caret_nav_init(&cnav, (im_caret_pos){ 0, IM_CARET_LEADING });
    uint32_t prev_off = 0;
    for (int step = 0; step < 4; ++step) {
        if (!im_caret_move(&pc, &cnav, IM_CARET_MOVE_RIGHT, false, 0)) return fail("collapse right");
        if (cnav.active.byte_offset <= prev_off) return fail("collapse right stalled or underflowed");
        prev_off = cnav.active.byte_offset;
    }
    if (cnav.active.byte_offset != pc.text_len) return fail("collapse right did not reach text_len");
    im_paragraph_destroy(&pc);

    const char *shtxt = "co\xC2\xADop";
    im_para_run rsh[1] = { { 0, (uint32_t)str_len(shtxt), selawk, 16 * IM_ONE, 0xFFFFFFFFu, 0, 0, true, 0, NULL, 0, 0, 0, NULL } };
    im_paragraph psh;
    if (!im_paragraph_build(&psh, alloc, shtxt, str_len(shtxt), rsh, 1, &st)) return fail("shy build");
    im_caret_pos psh_pos = { 4, IM_CARET_LEADING }; /* right after soft hyphen */
    if (!im_caret_rect_for_pos(&psh, psh_pos, IM_ONE, &cr) || cr.x <= 0) return fail("shy caret rect");
    im_paragraph_destroy(&psh);

    const char *ttxt = "Hello wonderful world of typography";
    im_para_run rt[1] = { { 0, (uint32_t)str_len(ttxt), selawk, 16 * IM_ONE, 0xFFFFFFFFu, 0, 0, true, 0, NULL, 0, 0, 0, NULL } };
    im_para_style strim = { 0 };
    strim.max_width = 80 * IM_ONE;
    strim.max_lines = 1;
    strim.trim = IM_PARA_TRIM_CHAR_ELLIPSIS;
    im_paragraph pt_para;
    if (!im_paragraph_build(&pt_para, alloc, ttxt, str_len(ttxt), rt, 1, &strim)) return fail("trim build");
    im_caret_nav tnav;
    im_caret_nav_init(&tnav, p0);
    if (!im_caret_move(&pt_para, &tnav, IM_CARET_MOVE_DOC_END, false, 0)) return fail("trim doc end");
    if (tnav.active.byte_offset != pt_para.text_len) return fail("trim doc end offset");
    im_caret_rect cr_end, cr_left;
    if (!im_caret_rect_for_pos(&pt_para, tnav.active, IM_ONE, &cr_end) || cr_end.line_index != 0) return fail("trim doc end rect");
    if (!im_caret_move(&pt_para, &tnav, IM_CARET_MOVE_LEFT, false, 0)) return fail("trim left from end");
    if (!im_caret_rect_for_pos(&pt_para, tnav.active, IM_ONE, &cr_left) || cr_left.x >= cr_end.x) {
        return fail("trim left from Ctrl+End did not move visually left");
    }
    im_paragraph_destroy(&pt_para);

    /* Normalize after edit + combining mark + CRLF interior snap. */
    const char *ntxt = "e\xCC\x81\r\nxy";
    im_para_run rn[1] = { { 0, (uint32_t)str_len(ntxt), selawk, 16 * IM_ONE, 0xFFFFFFFFu, 0, 0, true, 0, NULL, 0, 0, 0, NULL } };
    im_paragraph pn;
    if (!im_paragraph_build(&pn, alloc, ntxt, str_len(ntxt), rn, 1, &st)) return fail("norm build");
    im_caret_pos in_comb = { 1, IM_CARET_LEADING }; /* inside e + combining acute (bytes 0..3) */
    if (im_caret_normalize_pos(&pn, in_comb).byte_offset != 0) return fail("norm combining failed");
    im_caret_pos in_crlf = { 4, IM_CARET_LEADING }; /* between \r (3) and \n (4) */
    if (im_caret_normalize_pos(&pn, in_crlf).byte_offset != 3) return fail("norm crlf failed");
    if (!im_paragraph_edit(&pn, 3, pn.text_len, NULL, 0, NULL, 0)) return fail("norm edit");
    im_caret_pos past = { 99, IM_CARET_TRAILING };
    im_caret_pos n_past = im_caret_normalize_pos(&pn, past);
    if (n_past.byte_offset != 3 || n_past.affinity != IM_CARET_LEADING) return fail("norm after edit failed");
    im_paragraph_destroy(&pn);
    return true;
}

/* 2. Pixel-by-pixel hit testing, cross-run combining cluster, tabs, trailing spaces, ellipsis. */
static bool test_hit_testing(im_allocator alloc, const im_font *selawk, const im_font *cascadia) {
    im_para_style st = { 0 };
    const char *txt = "Hello world";
    im_para_run r[1] = { { 0, (uint32_t)str_len(txt), selawk, 16 * IM_ONE, 0xFFFFFFFFu, 0, 0, true, 0, NULL, 0, 0, 0, NULL } };
    im_paragraph p;
    if (!im_paragraph_build(&p, alloc, txt, str_len(txt), r, 1, &st)) return fail("hit build");

    int64_t mid_y = p.lines[0].y + (int64_t)p.lines[0].height / 2;
    uint32_t prev_off = 0;
    for (int px = -4; px <= 120; ++px) {
        im_caret_hit h;
        if (!im_caret_hit_test(&p, (int64_t)px * IM_ONE, mid_y, &h)) return fail("hit sweep");
        if (h.pos.byte_offset < prev_off) return fail("hit sweep non-monotonic");
        prev_off = h.pos.byte_offset;
        if (px < 0 && h.inside_line) return fail("left of line marked inside");
    }
    if (prev_off != p.text_len) return fail("hit sweep did not reach end");
    /* Midpoint tie rule on glyph 0 ('H'): <= mid -> 0, > mid -> 1. */
    int64_t g0_mid = p.glyphs[0].x + (int64_t)p.glyphs[0].advance / 2;
    im_caret_hit h_le, h_gt;
    if (!im_caret_hit_test(&p, g0_mid, mid_y, &h_le) || !im_caret_hit_test(&p, g0_mid + 1, mid_y, &h_gt)) {
        return fail("hit midpoint tie");
    }
    if (h_le.pos.byte_offset != 0 || h_le.is_trailing) return fail("hit <= mid not leading");
    if (h_gt.pos.byte_offset != 1 || !h_gt.is_trailing) return fail("hit > mid not trailing");
    im_paragraph_destroy(&p);

    /* Cross-run combining sequence ("e" in run 0, "\xCC\x81" in run 1) grouped as one cluster (bytes 0..3). */
    const char *cr_txt = "e\xCC\x81x";
    im_para_run rcr[2] = {
        { 0, 1, selawk, 20 * IM_ONE, 0xFFFF0000u, 0, 0, true, 0, NULL, 0, 0, 0, NULL },
        { 1, 4, cascadia, 20 * IM_ONE, 0xFF00FF00u, 0, 0, true, 0, NULL, 0, 0, 0, NULL },
    };
    im_paragraph pcr;
    if (!im_paragraph_build(&pcr, alloc, cr_txt, 4, rcr, 2, &st)) return fail("cross-run comb build");
    int64_t cr_y = pcr.lines[0].y + (int64_t)pcr.lines[0].height / 2;
    for (int px = 0; px < 40; ++px) {
        im_caret_hit h;
        if (!im_caret_hit_test(&pcr, (int64_t)px * IM_ONE, cr_y, &h)) return fail("cross-run comb hit");
        if (h.pos.byte_offset == 1 || h.pos.byte_offset == 2) return fail("hit split cross-run combining cluster");
    }
    im_paragraph_destroy(&pcr);

    /* Ellipsis / trimmed line hit test: click inside painted ellipsis reports inside_line=true and valid boundary. */
    const char *etxt = "Supercalifragilistic";
    im_para_run re[1] = { { 0, (uint32_t)str_len(etxt), selawk, 16 * IM_ONE, 0xFFFFFFFFu, 0, 0, true, 0, NULL, 0, 0, 0, NULL } };
    im_para_style se = { 0 };
    se.max_width = 44 * IM_ONE;
    se.trim = IM_PARA_TRIM_CHAR_ELLIPSIS;
    se.max_lines = 1;
    im_paragraph pe;
    if (!im_paragraph_build(&pe, alloc, etxt, str_len(etxt), re, 1, &se)) return fail("ellipsis-only build");
    im_caret_hit he, he_past;
    const im_para_glyph *ellg = &pe.glyphs[pe.glyph_count - 1u];
    if (!im_caret_hit_test(&pe, ellg->x + (int64_t)ellg->advance / 2, pe.lines[0].y + 4 * IM_ONE, &he)) return fail("ellipsis hit");
    if (!he.inside_line || he.pos.byte_offset > pe.text_len) return fail("hit inside painted ellipsis not inside_line");
    if (!im_caret_hit_test(&pe, 120 * IM_ONE, pe.lines[0].y + 4 * IM_ONE, &he_past) || he_past.inside_line) {
        return fail("hit far past ellipsis marked inside_line");
    }
    im_paragraph_destroy(&pe);

    /* Wrapped lines + inter-line gap + above/below clamping. */
    const char *ml = "alpha beta\ngamma delta";
    im_para_run rml[1] = { { 0, (uint32_t)str_len(ml), selawk, 16 * IM_ONE, 0xFFFFFFFFu, 0, 0, true, 0, NULL, 0, 0, 0, NULL } };
    im_paragraph pml;
    if (!im_paragraph_build(&pml, alloc, ml, str_len(ml), rml, 1, &st)) return fail("ml hit build");
    im_caret_hit h_above, h_below;
    if (!im_caret_hit_test(&pml, 10 * IM_ONE, -20 * IM_ONE, &h_above) || h_above.line_index != 0 || h_above.inside_line) {
        return fail("hit above");
    }
    if (!im_caret_hit_test(&pml, 10 * IM_ONE, pml.height + 50 * IM_ONE, &h_below) || h_below.line_index != 1 || h_below.inside_line) {
        return fail("hit below");
    }
    im_paragraph_destroy(&pml);
    return true;
}

/* 3. Keyboard navigation: CRLF crossings, Shift reversal, non-Shift collapse, sticky X, Ctrl+Up/Down, PageUp/Down. */
static bool test_keyboard_navigation(im_allocator alloc, const im_font *selawk) {
    im_para_style st = { 0 };

    /* a\r\n\r\nb: forward and backward crossings treat each \r\n as ONE step, including Shift extension. */
    const char *crlf_txt = "a\r\n\r\nb"; /* bytes: 'a'=0, \r=1, \n=2, \r=3, \n=4, 'b'=5, len=6 */
    im_para_run rc[1] = { { 0, 6, selawk, 16 * IM_ONE, 0xFFFFFFFFu, 0, 0, true, 0, NULL, 0, 0, 0, NULL } };
    im_paragraph pc;
    if (!im_paragraph_build(&pc, alloc, crlf_txt, 6, rc, 1, &st)) return fail("crlf nav build");
    const uint32_t exp_fwd[5] = { 0, 1, 3, 5, 6 };
    im_caret_nav nav;
    im_caret_nav_init(&nav, (im_caret_pos){ 0, IM_CARET_LEADING });
    for (int i = 1; i < 5; ++i) {
        if (!im_caret_move(&pc, &nav, IM_CARET_MOVE_RIGHT, true, 0)) return fail("crlf shift+right");
        if (nav.active.byte_offset != exp_fwd[i] || nav.anchor.byte_offset != 0) return fail("crlf shift+right offset");
    }
    for (int i = 3; i >= 0; --i) {
        if (!im_caret_move(&pc, &nav, IM_CARET_MOVE_LEFT, true, 0)) return fail("crlf shift+left");
        if (nav.active.byte_offset != exp_fwd[i] || nav.anchor.byte_offset != 0) return fail("crlf shift+left offset");
    }
    /* Ctrl+Down / Ctrl+Up through empty middle block: 0 -> 3 -> 5 -> 6, then 6 -> 5 -> 3 -> 0. */
    im_caret_nav_init(&nav, (im_caret_pos){ 0, IM_CARET_LEADING });
    im_caret_move(&pc, &nav, IM_CARET_MOVE_PARA_DOWN, false, 0);
    if (nav.active.byte_offset != 3) return fail("para down to empty block");
    im_caret_move(&pc, &nav, IM_CARET_MOVE_PARA_DOWN, false, 0);
    if (nav.active.byte_offset != 5) return fail("para down from empty block");
    im_caret_move(&pc, &nav, IM_CARET_MOVE_PARA_DOWN, false, 0);
    if (nav.active.byte_offset != 6) return fail("para down to end");
    im_caret_move(&pc, &nav, IM_CARET_MOVE_PARA_UP, false, 0);
    if (nav.active.byte_offset != 5) return fail("para up inside last block");
    im_caret_move(&pc, &nav, IM_CARET_MOVE_PARA_UP, false, 0);
    if (nav.active.byte_offset != 3) return fail("para up to empty block");
    im_caret_move(&pc, &nav, IM_CARET_MOVE_PARA_UP, false, 0);
    if (nav.active.byte_offset != 0) return fail("para up to start");
    im_paragraph_destroy(&pc);

    /* Non-Shift collapse from both directions + Shift reversal through anchor. */
    const char *stxt = "hello world";
    im_para_run rs[1] = { { 0, 11, selawk, 16 * IM_ONE, 0xFFFFFFFFu, 0, 0, true, 0, NULL, 0, 0, 0, NULL } };
    im_paragraph ps;
    if (!im_paragraph_build(&ps, alloc, stxt, 11, rs, 1, &st)) return fail("sel nav build");
    im_caret_nav_init(&nav, (im_caret_pos){ 5, IM_CARET_LEADING });
    im_caret_move(&ps, &nav, IM_CARET_MOVE_RIGHT, true, 0);
    im_caret_move(&ps, &nav, IM_CARET_MOVE_RIGHT, true, 0);
    if (nav.anchor.byte_offset != 5 || nav.active.byte_offset != 7) return fail("shift+right fwd");
    /* Reverse back through anchor 5 to 3. */
    for (int k = 0; k < 4; ++k) im_caret_move(&ps, &nav, IM_CARET_MOVE_LEFT, true, 0);
    if (nav.anchor.byte_offset != 5 || nav.active.byte_offset != 3) return fail("shift reversal through anchor");
    /* Non-Shift Right collapses backward selection [3, 5] to max (5). */
    im_caret_move(&ps, &nav, IM_CARET_MOVE_RIGHT, false, 0);
    if (nav.anchor.byte_offset != 5 || nav.active.byte_offset != 5) return fail("collapse backward sel right");
    /* Forward selection [5, 8], non-Shift Left collapses to min (5). */
    for (int k = 0; k < 3; ++k) im_caret_move(&ps, &nav, IM_CARET_MOVE_RIGHT, true, 0);
    im_caret_move(&ps, &nav, IM_CARET_MOVE_LEFT, false, 0);
    if (nav.anchor.byte_offset != 5 || nav.active.byte_offset != 5) return fail("collapse forward sel left");
    im_paragraph_destroy(&ps);

    /* Sticky preferred_x across long -> short -> long lines + PageDown/PageUp. */
    const char *vtxt = "abcdefghij\nx\nabcdefghij\nl4\nl5\nl6\nl7\nl8";
    im_para_run rv[1] = { { 0, (uint32_t)str_len(vtxt), selawk, 16 * IM_ONE, 0xFFFFFFFFu, 0, 0, true, 0, NULL, 0, 0, 0, NULL } };
    im_paragraph pv;
    if (!im_paragraph_build(&pv, alloc, vtxt, str_len(vtxt), rv, 1, &st)) return fail("vert nav build");
    im_caret_nav_init(&nav, (im_caret_pos){ 8, IM_CARET_LEADING }); /* near end of line 0 */
    im_caret_move(&pv, &nav, IM_CARET_MOVE_DOWN, false, 0); /* line 1 ("x") */
    im_caret_rect r1, r2;
    im_caret_rect_for_pos(&pv, nav.active, IM_ONE, &r1);
    if (r1.line_index != 1) return fail("down to short line");
    im_caret_move(&pv, &nav, IM_CARET_MOVE_DOWN, false, 0); /* line 2 ("abcdefghij") */
    im_caret_rect_for_pos(&pv, nav.active, IM_ONE, &r2);
    if (r2.line_index != 2 || nav.active.byte_offset < 19) return fail("sticky preferred_x lost across short line");
    /* PageDown with viewport = 3 lines, then PageUp back to top. */
    int64_t vh = (int64_t)pv.lines[0].height * 3;
    im_caret_move(&pv, &nav, IM_CARET_MOVE_PAGE_DOWN, false, vh);
    im_caret_rect rpd;
    im_caret_rect_for_pos(&pv, nav.active, IM_ONE, &rpd);
    if (rpd.line_index <= 3) return fail("page down did not advance multiple lines");
    im_caret_move(&pv, &nav, IM_CARET_MOVE_PAGE_UP, false, vh * 4);
    im_caret_rect rpu;
    im_caret_rect_for_pos(&pv, nav.active, IM_ONE, &rpu);
    if (rpu.line_index != 0) return fail("page up did not return to line 0");
    im_paragraph_destroy(&pv);
    return true;
}

/* 4. Two-pass selection rects, equal-offset opposite affinity, reversal symmetry, and >32,767 px clipped draw. */
static bool test_selection_and_draw(im_allocator alloc, const im_font *selawk) {
    im_para_style st = { 0 };
    const char *txt = "abc\n\ndef"; /* line 0: 0..3, line 1 (empty): 4..4, line 2: 5..8 */
    im_para_run r[1] = { { 0, 8, selawk, 16 * IM_ONE, 0xFFFFFFFFu, 0, 0, true, 0, NULL, 0, 0, 0, NULL } };
    im_paragraph p;
    if (!im_paragraph_build(&p, alloc, txt, 8, r, 1, &st)) return fail("sel build");

    /* Equal byte offset with opposite wrap affinities -> 0 rects. */
    uint32_t cnt = 99;
    im_caret_pos eq_a = { 2, IM_CARET_LEADING };
    im_caret_pos eq_b = { 2, IM_CARET_TRAILING };
    if (!im_caret_selection_rects(&p, eq_a, eq_b, NULL, 0, &cnt) || cnt != 0) return fail("equal offset not 0 rects");

    /* Selection ending exactly at line 1 start (0..4): only line 0 (exact line width, no extra stub), NOT line 1. */
    im_caret_sel_rect s04[2];
    if (!im_caret_selection_rects(&p, (im_caret_pos){ 0, IM_CARET_LEADING }, (im_caret_pos){ 4, IM_CARET_LEADING }, s04, 2, &cnt)) {
        return fail("sel count query");
    }
    if (cnt != 1) return fail("sel ending at next line start highlighted next line");
    if (s04[0].width != p.lines[0].full_width) return fail("non-empty line added extra newline stub");

    /* Selection across empty middle line (1..7): 3 rects (line 0, empty line 1 stub, line 2). */
    im_caret_sel_rect fwd[4], rev[4];
    if (!im_caret_selection_rects(&p, (im_caret_pos){ 1, IM_CARET_LEADING }, (im_caret_pos){ 7, IM_CARET_LEADING }, NULL, 0, &cnt) || cnt != 3) {
        return fail("3-line empty middle count");
    }
    /* Undersized buffer returns false while still writing required count 3. */
    uint32_t under_cnt = 0;
    if (im_caret_selection_rects(&p, (im_caret_pos){ 1, IM_CARET_LEADING }, (im_caret_pos){ 7, IM_CARET_LEADING }, fwd, 2, &under_cnt)) {
        return fail("undersized sel buffer succeeded");
    }
    if (under_cnt != 3) return fail("undersized sel buffer wrong count");
    if (!im_caret_selection_rects(&p, (im_caret_pos){ 1, IM_CARET_LEADING }, (im_caret_pos){ 7, IM_CARET_LEADING }, fwd, 4, &cnt) || cnt != 3) {
        return fail("fwd sel rects");
    }
    if (!im_caret_selection_rects(&p, (im_caret_pos){ 7, IM_CARET_LEADING }, (im_caret_pos){ 1, IM_CARET_LEADING }, rev, 4, &cnt) || cnt != 3) {
        return fail("rev sel rects");
    }
    for (uint32_t i = 0; i < 3; ++i) {
        if (fwd[i].x != rev[i].x || fwd[i].y != rev[i].y || fwd[i].width != rev[i].width ||
            fwd[i].height != rev[i].height || fwd[i].line_index != rev[i].line_index) {
            return fail("reversed selection not identical");
        }
        if (fwd[i].width <= 0) return fail("empty middle line selection stub zero width");
    }
    if (fwd[1].width != IM_ONE) return fail("empty middle line stub not 1 DIP");
    im_paragraph_destroy(&p);

    /* Tall document (>48,000 px > 32,767 px) scrolled into 128x64 viewport at nonzero origin: verify actual pixels! */
    const uint32_t nlines = 3000;
    size_t tlen = (size_t)nlines * 5u;
    char *tall = (char *)raw_alloc(tlen + 1u);
    if (!tall) return fail("tall alloc");
    for (uint32_t i = 0; i < nlines; ++i) {
        tall[i * 5u + 0u] = 'L'; tall[i * 5u + 1u] = 'i'; tall[i * 5u + 2u] = 'n'; tall[i * 5u + 3u] = 'e';
        tall[i * 5u + 4u] = (i + 1u < nlines) ? '\n' : '!';
    }
    im_para_run rtall[1] = { { 0, (uint32_t)tlen, selawk, 16 * IM_ONE, 0xFFFFFFFFu, 0, 0, true, 0, NULL, 0, 0, 0, NULL } };
    im_paragraph ptall;
    if (!im_paragraph_build(&ptall, alloc, tall, tlen, rtall, 1, &st)) return fail("tall build");
    raw_free(tall);
    if (ptall.lines[nlines - 1u].y <= (int64_t)32767 * IM_ONE) return fail("tall doc did not exceed 32767 px");

    const uint32_t sw = 128, sh = 64;
    uint32_t *px = (uint32_t *)raw_alloc(sw * sh * sizeof(uint32_t));
    for (uint32_t i = 0; i < sw * sh; ++i) px[i] = 0xFF000000u;
    im_surface surf = { px, sw, sh, sw, { .theme = IM_DARK }, IM_ONE, NULL, NULL, NULL, false };
    int64_t ox = 10 * IM_ONE;
    int64_t oy = -ptall.lines[nlines - 1u].y + 8 * IM_ONE;
    im_caret_pos sa = { (nlines - 1u) * 5u, IM_CARET_LEADING };
    im_caret_pos sb = { (nlines - 1u) * 5u + 4u, IM_CARET_LEADING };
    if (!im_caret_draw_selection(&surf, &ptall, sa, sb, ox, oy, 0xFF0044AAu)) return fail("tall draw selection");
    if (!im_caret_draw_caret(&surf, &ptall, sb, 2 * IM_ONE, ox, oy, 0xFFFF2200u)) return fail("tall draw caret");
    if (count_color(px, sw * sh, 0x000044AAu) == 0) return fail("tall selection drew 0 pixels");
    if (count_color(px, sw * sh, 0x00FF2200u) == 0) return fail("tall caret drew 0 pixels");

    /* Transformed surface: local x = -10 px translated +20 px onto surface must NOT be clipped prematurely. */
    im_transform tx = im_transform_translate(20 * IM_ONE, 0);
    for (uint32_t i = 0; i < sw * sh; ++i) px[i] = 0xFF000000u;
    im_surface tsurf = { px, sw, sh, sw, { .theme = IM_DARK }, IM_ONE, NULL, NULL, NULL, false };
    tsurf.transform = &tx;
    if (!im_caret_draw_selection(&tsurf, &ptall, sa, sb, -10 * IM_ONE, oy, 0xFF0044AAu)) return fail("xform draw selection");
    if (!im_caret_draw_caret(&tsurf, &ptall, sa, 2 * IM_ONE, -10 * IM_ONE, oy, 0xFFFF2200u)) return fail("xform draw caret");
    if (count_color(px, sw * sh, 0x000044AAu) == 0) return fail("xform selection clipped prematurely");
    if (count_color(px, sw * sh, 0x00FF2200u) == 0) return fail("xform caret clipped prematurely");
    raw_free(px);
    im_paragraph_destroy(&ptall);
    return true;
}

/* 5. Fake-clock recording host blink verification (custom rate, fallback, 0/UINT32_MAX, typing pause, refusal, focus). */
typedef struct rec_host_ctx {
    uint32_t blink_ms;
    im_host_result blink_res;
    uint32_t req_count;
    uint32_t last_delay;
    uint32_t cancel_count;
    bool refuse_next_req;
} rec_host_ctx;

static im_host_result rec_caret_blink_ms(IM_CONTEXT void *ctx, uint32_t *out_ms) {
    rec_host_ctx *rc = (rec_host_ctx *)ctx;
    if (rc->blink_res != IM_HOST_OK) return rc->blink_res;
    *out_ms = rc->blink_ms;
    return IM_HOST_OK;
}
static bool rec_request(IM_CONTEXT void *ctx, uint32_t delay_ms) {
    rec_host_ctx *rc = (rec_host_ctx *)ctx;
    if (rc->refuse_next_req) { rc->refuse_next_req = false; return false; }
    rc->req_count++;
    rc->last_delay = delay_ms;
    return true;
}
static void rec_cancel(IM_CONTEXT void *ctx) {
    rec_host_ctx *rc = (rec_host_ctx *)ctx;
    rc->cancel_count++;
}

static bool test_blink_state_machine(im_allocator alloc, const im_font *selawk) {
    rec_host_ctx rc = { 250u, IM_HOST_OK, 0, 0, 0, false };
    im_host host = { 0 };
    host.version = IM_HOST_VERSION;
    host.size = (uint32_t)sizeof(host);
    host.ctx = &rc;
    host.caret_blink_ms = rec_caret_blink_ms;

    /* Absent / failed host falls back to IM_HOST_DEFAULT_CARET_BLINK_MS (530 ms). */
    im_caret_blink bl;
    im_caret_blink_init(&bl, NULL, 1000u);
    if (bl.period_ms != IM_HOST_DEFAULT_CARET_BLINK_MS || bl.steady) return fail("NULL host fallback");
    rc.blink_res = IM_HOST_UNSUPPORTED;
    im_caret_blink_init(&bl, &host, 1000u);
    if (bl.period_ms != IM_HOST_DEFAULT_CARET_BLINK_MS || bl.steady) return fail("failed host fallback");

    /* 0 and UINT32_MAX disable blinking (steady, visible when focused, 0 wake requests). */
    rc.blink_res = IM_HOST_OK;
    rc.blink_ms = UINT32_MAX;
    im_caret_blink_init(&bl, &host, 1000u);
    im_caret_blink_set_focus(&bl, &host, true, 1000u);
    bool dirty = false;
    if (!im_caret_blink_step(&bl, 5000u, &dirty, rec_request, rec_cancel, &rc)) return fail("steady step");
    if (!bl.visible || dirty || rc.req_count != 0) return fail("UINT32_MAX blinked or armed wake");
    rc.blink_ms = 0u;
    im_caret_blink_set_focus(&bl, &host, true, 5000u);
    if (!bl.steady || !bl.visible) return fail("0ms not steady");

    /* Custom 250 ms rate: focus gain -> arms 250 ms -> activity at 1249 pauses -> toggles off at 1499 -> on at 1749. */
    rc.blink_ms = 250u;
    rc.req_count = 0; rc.cancel_count = 0;
    im_caret_blink_init(&bl, &host, 1000u);
    im_caret_blink_set_focus(&bl, &host, true, 1000u);
    if (!im_caret_blink_step(&bl, 1000u, &dirty, rec_request, rec_cancel, &rc)) return fail("arm 250");
    if (rc.req_count != 1 || rc.last_delay != 250u || !bl.visible || dirty) return fail("initial arm state");

    /* Activity 1 ms before expiry resets deadline: at 1250 (when prior one-shot fired), blink MUST re-arm a new wake! */
    im_caret_blink_notify_activity(&bl, 1249u);
    if (!im_caret_blink_step(&bl, 1250u, &dirty, rec_request, rec_cancel, &rc) || !bl.visible || dirty) {
        return fail("activity did not pause blink at 1250");
    }
    if (rc.req_count != 2 || rc.last_delay != 249u) return fail("expired one-shot after activity did not re-arm wake");
    if (!im_caret_blink_step(&bl, 1498u, &dirty, rec_request, rec_cancel, &rc) || !bl.visible || dirty) {
        return fail("activity did not hold until 1498");
    }

    /* Request refusal at 1499 does NOT flip visible; retry at 1499 flips visible -> false and arms next 250 ms. */
    rc.refuse_next_req = true;
    if (im_caret_blink_step(&bl, 1499u, &dirty, rec_request, rec_cancel, &rc)) return fail("refusal returned true");
    if (!bl.visible || dirty || bl.wake_armed) return fail("refusal mutated visible");
    if (!im_caret_blink_step(&bl, 1499u, &dirty, rec_request, rec_cancel, &rc) || bl.visible || !dirty) {
        return fail("toggle off failed");
    }
    /* Pixel verification of off vs on state. */
    im_para_style st = { 0 };
    im_para_run r[1] = { { 0, 2, selawk, 16 * IM_ONE, 0xFFFFFFFFu, 0, 0, true, 0, NULL, 0, 0, 0, NULL } };
    im_paragraph p;
    if (!im_paragraph_build(&p, alloc, "Hi", 2, r, 1, &st)) return fail("blink para");
    uint32_t fb[32 * 32];
    im_surface surf = { fb, 32, 32, 32, { .theme = IM_DARK }, IM_ONE, NULL, NULL, NULL, false };
    for (uint32_t i = 0; i < 32 * 32; ++i) fb[i] = 0xFF000000u;
    if (bl.visible) im_caret_draw_caret(&surf, &p, (im_caret_pos){ 1, IM_CARET_LEADING }, 2 * IM_ONE, 0, 0, 0xFFFFFFFFu);
    if (count_color(fb, 32 * 32, 0x00FFFFFFu) != 0) return fail("off blink drew pixels");

    if (!im_caret_blink_step(&bl, 1749u, &dirty, rec_request, rec_cancel, &rc) || !bl.visible || !dirty) {
        return fail("toggle on failed");
    }
    if (bl.visible) im_caret_draw_caret(&surf, &p, (im_caret_pos){ 1, IM_CARET_LEADING }, 2 * IM_ONE, 0, 0, 0xFFFFFFFFu);
    if (count_color(fb, 32 * 32, 0x00FFFFFFu) == 0) return fail("on blink drew 0 pixels");
    im_paragraph_destroy(&p);

    /* Focus loss cancels armed wake once; a second step while unfocused does NOT call cancel again (preserves repaints). */
    im_caret_blink_set_focus(&bl, &host, false, 1800u);
    if (bl.visible) return fail("focus loss left visible");
    im_caret_blink_step(&bl, 1800u, &dirty, rec_request, rec_cancel, &rc);
    if (rc.cancel_count != 1) return fail("focus loss did not cancel armed wake");
    im_caret_blink_step(&bl, 1900u, &dirty, rec_request, rec_cancel, &rc);
    if (rc.cancel_count != 1) return fail("unfocused step clobbered external cancel");

    /* Cooperative shared-timer coordination: arm blink, mark frame dirty (external repaint), lose focus -> MUST NOT cancel! */
    im_frame_scheduler sched;
    im_frame_init(&sched, 16u);
    im_dirty_list dlist;
    im_dirty_init(&dlist, 128, 64);
    rc.req_count = 0; rc.cancel_count = 0;
    im_caret_blink_init(&bl, &host, 2000u);
    im_caret_blink_set_focus(&bl, &host, true, 2000u);
    if (!im_caret_blink_step_with_frame(&bl, &sched, &dlist, false, 2000u, &dirty, rec_request, rec_cancel, &rc)) {
        return fail("shared arm blink");
    }
    if (rc.req_count != 1 || rc.last_delay != 250u) return fail("shared initial blink delay");
    /* External component marks frame dirty, then caret loses focus: repaint must survive with 0 cancels! */
    im_frame_mark_dirty(&sched);
    im_caret_blink_set_focus(&bl, &host, false, 2050u);
    if (!im_caret_blink_step_with_frame(&bl, &sched, &dlist, false, 2050u, &dirty, rec_request, rec_cancel, &rc)) {
        return fail("shared step after focus loss");
    }
    if (rc.cancel_count != 0 || rc.last_delay != 0u) return fail("focus loss cancelled pending repaint");
    /* After paint completes, both frame and caret are idle (no spurious cancel of already-fired paint). */
    uint64_t gen = im_frame_begin_paint(&sched);
    im_frame_on_painted(&sched, gen, 2060u);
    im_caret_blink_step_with_frame(&bl, &sched, &dlist, false, 2060u, &dirty, rec_request, rec_cancel, &rc);
    if (rc.cancel_count != 0) return fail("spurious cancel after completed paint");
    /* Case B: caret arms wake, an external component issues a direct request_fn(25) WITHOUT touching sched,
       then caret loses focus -> MUST NOT cancel the external component's timer (cancel_count == 0, last_delay == 25)! */
    im_caret_blink_set_focus(&bl, &host, true, 2100u);
    im_caret_blink_step_with_frame(&bl, &sched, &dlist, false, 2100u, &dirty, rec_request, rec_cancel, &rc);
    if (!rec_request(&rc, 25u)) return fail("external direct request");
    uint32_t ext_reqs = rc.req_count;
    im_caret_blink_set_focus(&bl, &host, false, 2120u);
    im_caret_blink_step_with_frame(&bl, &sched, &dlist, false, 2120u, &dirty, rec_request, rec_cancel, &rc);
    if (rc.cancel_count != 0 || rc.req_count != ext_reqs || rc.last_delay != 25u) {
        return fail("focus loss cancelled external direct repaint");
    }

    /* Case C1 (in-flight paint during settlement): animation starts after idle interval while caret is 1 ms from
       blinking -> 1 ms wins over 16 ms and was_animating is recorded. A paint starts BEFORE settlement, then
       animation settles -> acknowledging that earlier in-flight token leaves needs_final_frame set and the next
       step schedules an immediate delay-0 follow-up repaint. */
    im_caret_blink_set_focus(&bl, &host, true, 2200u);
    bl.last_toggle_ms = 1951u; /* 249 ms elapsed out of 250 ms -> 1 ms remaining */
    bl.last_activity_ms = 1951u;
    sched.last_request_ms = 2000u; /* idle interval >= 16 ms: im_frame_step will request full 16 ms */
    sched.pending_request = false;
    if (!im_caret_blink_step_with_frame(&bl, &sched, &dlist, true, 2200u, &dirty, rec_request, rec_cancel, &rc)) {
        return fail("earliest deadline step failed");
    }
    if (rc.last_delay != 1u) return fail("animation delayed earlier 1ms caret blink");
    uint64_t in_flight_gen = im_frame_begin_paint(&sched);
    im_caret_blink_set_focus(&bl, &host, false, 2201u);
    im_caret_blink_step_with_frame(&bl, &sched, &dlist, false, 2201u, &dirty, rec_request, rec_cancel, &rc);
    if (!sched.needs_final_frame) return fail("settled animation did not record needs_final_frame");
    im_frame_on_painted(&sched, in_flight_gen, 2201u);
    if (!sched.needs_final_frame) return fail("in-flight paint consumed final frame");
    if (!im_caret_blink_step_with_frame(&bl, &sched, &dlist, false, 2201u, &dirty, rec_request, rec_cancel, &rc)) {
        return fail("in-flight paint ack after settlement lost final repaint");
    }
    if (rc.last_delay != 0u) return fail("in-flight settlement final repaint not immediate");
    im_frame_on_painted(&sched, im_frame_begin_paint(&sched), 2202u);

    /* Case C2 (pending wake delivered AFTER settlement): paint begins after settlement, so im_frame_begin_paint
       captures the settled generation and im_frame_on_painted consumes needs_final_frame with no redundant repaint. */
    im_caret_blink_set_focus(&bl, &host, true, 2240u);
    bl.last_toggle_ms = 1991u;
    bl.last_activity_ms = 1991u;
    if (!im_caret_blink_step_with_frame(&bl, &sched, &dlist, true, 2240u, &dirty, rec_request, rec_cancel, &rc)) {
        return fail("C2 earliest deadline step failed");
    }
    if (rc.last_delay != 1u) return fail("C2 animation delayed 1ms caret blink");
    im_caret_blink_set_focus(&bl, &host, false, 2241u);
    im_caret_blink_step_with_frame(&bl, &sched, &dlist, false, 2241u, &dirty, rec_request, rec_cancel, &rc);
    if (!sched.needs_final_frame) return fail("C2 settled animation did not record needs_final_frame");
    uint64_t post_settle_gen = im_frame_begin_paint(&sched);
    im_frame_on_painted(&sched, post_settle_gen, 2241u);
    if (sched.needs_final_frame) return fail("C2 post-settle paint did not consume needs_final_frame");
    uint32_t reqs_after_c2 = rc.req_count;
    im_caret_blink_step_with_frame(&bl, &sched, &dlist, false, 2242u, &dirty, rec_request, rec_cancel, &rc);
    if (rc.req_count != reqs_after_c2) return fail("C2 post-settle paint scheduled redundant repaint");

    /* Case D: cancel_fn receives real caller ctx (NOT stack-local mux) when dirty-list damage is cleared before delivery. */
    im_dirty_add(&dlist, (im_irect){ 0, 0, 10, 10 });
    im_caret_blink_set_focus(&bl, &host, true, 2300u);
    if (!im_caret_blink_step_with_frame(&bl, &sched, &dlist, false, 2300u, &dirty, rec_request, rec_cancel, &rc)) {
        return fail("dirty-list schedule failed");
    }
    if (rc.last_delay != 0u || !sched.pending_request) return fail("dirty-list did not schedule immediate wake");
    /* Case E: while immediate delay-0 wake is pending, stepping 1 ms later with caret due in 4 ms MUST NOT replace it! */
    bl.last_toggle_ms = 2055u; /* 246 ms elapsed at 2301 -> 4 ms remaining */
    bl.last_activity_ms = 2055u;
    uint32_t reqs_before_e = rc.req_count;
    im_caret_blink_step_with_frame(&bl, &sched, &dlist, false, 2301u, &dirty, rec_request, rec_cancel, &rc);
    if (rc.req_count != reqs_before_e) return fail("caret timer postponed already-posted immediate repaint");
    /* Clear dirty list and lose focus -> im_frame_step cancels via mux and passes real &rc to rec_cancel! */
    im_dirty_clear(&dlist);
    im_caret_blink_set_focus(&bl, &host, false, 2302u);
    uint32_t cancels_before_d = rc.cancel_count;
    im_caret_blink_step_with_frame(&bl, &sched, &dlist, false, 2302u, &dirty, rec_request, rec_cancel, &rc);
    if (rc.cancel_count != cancels_before_d + 1u) return fail("cancel_fn did not receive real caller ctx");
    return true;
}

static bool parse_move_kind(const char *s, im_caret_move_kind *out) {
    if (str_eq(s, "L")) { *out = IM_CARET_MOVE_LEFT; return true; }
    if (str_eq(s, "R")) { *out = IM_CARET_MOVE_RIGHT; return true; }
    if (str_eq(s, "WL")) { *out = IM_CARET_MOVE_WORD_LEFT; return true; }
    if (str_eq(s, "WR")) { *out = IM_CARET_MOVE_WORD_RIGHT; return true; }
    if (str_eq(s, "U")) { *out = IM_CARET_MOVE_UP; return true; }
    if (str_eq(s, "D")) { *out = IM_CARET_MOVE_DOWN; return true; }
    if (str_eq(s, "H")) { *out = IM_CARET_MOVE_LINE_HOME; return true; }
    if (str_eq(s, "E")) { *out = IM_CARET_MOVE_LINE_END; return true; }
    if (str_eq(s, "DH")) { *out = IM_CARET_MOVE_DOC_HOME; return true; }
    if (str_eq(s, "DE")) { *out = IM_CARET_MOVE_DOC_END; return true; }
    if (str_eq(s, "PU")) { *out = IM_CARET_MOVE_PARA_UP; return true; }
    if (str_eq(s, "PD")) { *out = IM_CARET_MOVE_PARA_DOWN; return true; }
    if (str_eq(s, "PGU")) { *out = IM_CARET_MOVE_PAGE_UP; return true; }
    if (str_eq(s, "PGD")) { *out = IM_CARET_MOVE_PAGE_DOWN; return true; }
    return false;
}

static int run_probe(const wchar_t *spec_path, const im_font *f0, const im_font *f1) {
    (void)f1;
    im_allocator alloc = make_alloc();
    size_t len = 0;
    uint8_t *buf = read_all_file_w(spec_path, &len);
    if (!buf) return 1;
    size_t pos = 0;
    while (pos < len) {
        size_t nl = pos;
        while (nl < len && buf[nl] != '\n' && buf[nl] != '\r') ++nl;
        if (nl > pos) {
            size_t ll = nl - pos;
            char *line = (char *)raw_alloc(ll + 1u);
            for (size_t i = 0; i < ll; ++i) line[i] = (char)buf[pos + i];
            line[ll] = '\0';
            char *toks[16];
            int nt = 0;
            size_t p = 0;
            while (p < ll && nt < 16) {
                while (p < ll && line[p] == ' ') ++p;
                if (p >= ll) break;
                toks[nt++] = &line[p];
                while (p < ll && line[p] != ' ') ++p;
                if (p < ll) line[p++] = '\0';
            }
            bool valid_kind = (nt > 0) && (
                              (str_eq(toks[0], "C") && nt >= 4) ||
                              (str_eq(toks[0], "H") && nt >= 5) ||
                              (str_eq(toks[0], "W") && nt >= 5) ||
                              (str_eq(toks[0], "S") && nt >= 6) ||
                              (str_eq(toks[0], "K") && nt >= 6) ||
                              (str_eq(toks[0], "MK") && nt >= 6));
            if (valid_kind) {
                im_fixed mw = (im_fixed)parse_i64(toks[1]);
                im_fixed fsz = (im_fixed)parse_i64(toks[2]);
                const char *hex = str_eq(toks[0], "C") ? toks[3]
                    : (str_eq(toks[0], "H") ? toks[4]
                    : (str_eq(toks[0], "W") ? toks[4]
                    : (str_eq(toks[0], "S") ? toks[5] : toks[4])));
                if (str_eq(toks[0], "H") && parse_i64(toks[3]) <= 0) {
                    put_s("ERR\n");
                    raw_free(line);
                    pos = nl;
                    while (pos < len && (buf[pos] == '\n' || buf[pos] == '\r')) ++pos;
                    continue;
                }
                size_t tlen = str_eq(hex, "-") ? 0 : (str_len(hex) / 2u);
                char *txt = (char *)raw_alloc(tlen + 1u);
                for (size_t i = 0; i < tlen; ++i) {
                    txt[i] = (char)((hex_val(hex[2*i]) << 4) | hex_val(hex[2*i + 1]));
                }
                txt[tlen] = '\0';
                im_para_style st = { 0 };
                st.max_width = mw;
                st.wrap = (mw > 0) ? IM_PARA_WRAP : IM_PARA_NO_WRAP;
                im_para_run runs[3] = {0};
                uint32_t run_count = 1u;
                runs[0] = (im_para_run){ 0, (uint32_t)tlen, f0, fsz, 0xFFFFFFFFu, 0, 0, true, 0, NULL, 0, 0, 0, NULL };
                if (str_eq(toks[0], "MK")) {
                    /* Three-line mixed-height paragraph: line 0 at fsz, line 1 at 28 px, line 2 at fsz. */
                    size_t nl1 = 0, nl2 = 0;
                    while (nl1 < tlen && txt[nl1] != '\n') ++nl1;
                    nl2 = (nl1 < tlen) ? (nl1 + 1u) : tlen;
                    while (nl2 < tlen && txt[nl2] != '\n') ++nl2;
                    if (nl1 < tlen && nl2 < tlen) {
                        runs[0] = (im_para_run){ 0, (uint32_t)(nl1 + 1u), f0, fsz, 0xFFFFFFFFu, 0, 0, true, 0, NULL, 0, 0, 0, NULL };
                        runs[1] = (im_para_run){ (uint32_t)(nl1 + 1u), (uint32_t)(nl2 + 1u), f0, 28 * IM_ONE, 0xFFFFFFFFu, 0, 0, true, 0, NULL, 0, 0, 0, NULL };
                        runs[2] = (im_para_run){ (uint32_t)(nl2 + 1u), (uint32_t)tlen, f0, fsz, 0xFFFFFFFFu, 0, 0, true, 0, NULL, 0, 0, 0, NULL };
                        run_count = 3u;
                    }
                }
                im_paragraph para;
                if (!im_paragraph_build(&para, alloc, txt, tlen, runs, run_count, &st)) {
                    put_s("ERR\n");
                } else if (str_eq(toks[0], "C")) {
                    put_s("CARET");
                    im_caret_pos cur = { 0, IM_CARET_LEADING };
                    for (;;) {
                        im_caret_rect cr;
                        im_caret_rect_for_pos(&para, cur, IM_ONE, &cr);
                        put_s(" "); put_i64(cur.byte_offset);
                        put_s(":"); put_i64(cr.x); put_s(":"); put_i64(cr.y);
                        put_s(":"); put_i64(cr.height); put_s(":"); put_i64(cr.line_index);
                        if (cur.byte_offset >= para.text_len) break;
                        im_caret_nav n;
                        im_caret_nav_init(&n, cur);
                        im_caret_move(&para, &n, IM_CARET_MOVE_RIGHT, false, 0);
                        if (n.active.byte_offset == cur.byte_offset) break;
                        cur = n.active;
                    }
                    put_s("\n");
                } else if (str_eq(toks[0], "H") && nt >= 5) {
                    int64_t step_px = parse_i64(toks[3]);
                    int64_t end_x = para.lines[0].x + para.lines[0].full_width;
                    int64_t max_x = ((end_x + IM_ONE - 1) / IM_ONE) * IM_ONE + 4 * IM_ONE;
                    int64_t mid_y = para.lines[0].y + (int64_t)para.lines[0].height / 2;
                    put_s("HIT");
                    for (int64_t x = 0; x <= max_x; x += step_px) {
                        im_caret_hit h;
                        im_caret_hit_test(&para, x, mid_y, &h);
                        put_s(" "); put_i64(x); put_s(":"); put_i64(h.pos.byte_offset);
                    }
                    put_s("\n");
                } else if (str_eq(toks[0], "W") && nt >= 5) {
                    uint32_t boff = (uint32_t)parse_i64(toks[3]);
                    im_caret_rect cl, ct;
                    im_caret_rect_for_pos(&para, (im_caret_pos){ boff, IM_CARET_LEADING }, IM_ONE, &cl);
                    im_caret_rect_for_pos(&para, (im_caret_pos){ boff, IM_CARET_TRAILING }, IM_ONE, &ct);
                    put_s("WRAP ");
                    put_i64(cl.x); put_s(":"); put_i64(cl.y); put_s(":"); put_i64(cl.line_index);
                    put_s(" ");
                    put_i64(ct.x); put_s(":"); put_i64(ct.y); put_s(":"); put_i64(ct.line_index);
                    put_s("\n");
                } else if (str_eq(toks[0], "S") && nt >= 6) {
                    uint32_t ab = (uint32_t)parse_i64(toks[3]);
                    uint32_t bb = (uint32_t)parse_i64(toks[4]);
                    im_caret_sel_rect rects[64];
                    uint32_t cnt = 0;
                    im_caret_selection_rects(&para, (im_caret_pos){ ab, IM_CARET_LEADING },
                                             (im_caret_pos){ bb, IM_CARET_LEADING }, rects, 64, &cnt);
                    put_s("SEL "); put_i64(cnt);
                    for (uint32_t i = 0; i < cnt && i < 64; ++i) {
                        put_s(" "); put_i64(rects[i].line_index);
                        put_s(":"); put_i64(rects[i].x); put_s(":"); put_i64(rects[i].y);
                        put_s(":"); put_i64(rects[i].width); put_s(":"); put_i64(rects[i].height);
                    }
                    put_s("\n");
                } else if ((str_eq(toks[0], "K") || str_eq(toks[0], "MK")) && nt >= 6) {
                    int64_t vh = parse_i64(toks[3]);
                    const char *acts = toks[5];
                    im_caret_nav nav;
                    im_caret_nav_init(&nav, (im_caret_pos){ 0, IM_CARET_LEADING });
                    put_s("KEY");
                    size_t ap = 0, alen = str_len(acts);
                    while (ap < alen) {
                        size_t sep = ap;
                        while (sep < alen && acts[sep] != ',') ++sep;
                        char act[16];
                        size_t klen = sep - ap;
                        if (klen >= sizeof(act)) klen = sizeof(act) - 1u;
                        for (size_t i = 0; i < klen; ++i) act[i] = acts[ap + i];
                        act[klen] = '\0';
                        bool shift = (act[0] == 'S' && act[1] == '+');
                        const char *mv = shift ? (act + 2) : act;
                        im_caret_move_kind mk;
                        if (parse_move_kind(mv, &mk)) {
                            im_caret_move(&para, &nav, mk, shift, vh);
                            im_caret_rect cr;
                            im_caret_rect_for_pos(&para, nav.active, IM_ONE, &cr);
                            put_s(" "); put_i64(nav.anchor.byte_offset);
                            put_s(":"); put_i64(nav.active.byte_offset);
                            put_s(":"); put_i64(cr.line_index);
                        }
                        ap = (sep < alen) ? (sep + 1u) : alen;
                    }
                    put_s("\n");
                }
                im_paragraph_destroy(&para);
                raw_free(txt);
            }
            raw_free(line);
        }
        pos = nl;
        while (pos < len && (buf[pos] == '\n' || buf[pos] == '\r')) ++pos;
    }
    raw_free(buf);
    return 0;
}

int im_main(void) {
    const wchar_t *cmd = GetCommandLineW();
    wchar_t args[8][512];
    int argc = 0;
    const wchar_t *p = cmd;
    while (*p && argc < 8) {
        while (*p == L' ' || *p == L'\t') ++p;
        if (!*p) break;
        bool q = (*p == L'"');
        if (q) ++p;
        size_t o = 0;
        while (*p && (q ? (*p != L'"') : (*p != L' ' && *p != L'\t')) && o + 1u < 512u) {
            args[argc][o++] = *p++;
        }
        if (q && *p == L'"') ++p;
        args[argc][o] = L'\0';
        ++argc;
    }
    if (argc < 4) {
        put_s("usage: test-caret (--self-test | --probe <spec>) <selawk.ttf> <cascadia.ttf>\n");
        return 2;
    }
    char mode[64];
    narrow_arg(args[1], mode, sizeof(mode));
    bool probe = str_eq(mode, "--probe");
    const wchar_t *f1_path = probe ? args[3] : args[2];
    const wchar_t *f2_path = probe ? args[4] : args[3];
    if (probe && argc < 5) return 2;

    size_t l1 = 0, l2 = 0;
    uint8_t *b1 = read_all_file_w(f1_path, &l1);
    uint8_t *b2 = read_all_file_w(f2_path, &l2);
    if (!b1 || !b2) { put_s("FAIL: font load\n"); return 1; }
    im_font f1, f2;
    if (!im_font_init(&f1, b1, l1) || !im_font_init(&f2, b2, l2)) { put_s("FAIL: font init\n"); return 1; }

    int rc = 0;
    if (probe) {
        rc = run_probe(args[2], &f1, &f2);
    } else {
        im_allocator alloc = make_alloc();
        if (!test_caret_rects_and_normalize(alloc, &f1, &f2) ||
            !test_hit_testing(alloc, &f1, &f2) ||
            !test_keyboard_navigation(alloc, &f1) ||
            !test_selection_and_draw(alloc, &f1) ||
            !test_blink_state_machine(alloc, &f1)) {
            rc = 1;
        } else {
            put_s("PASS\n");
        }
    }
    raw_free(b1);
    raw_free(b2);
    return rc;
}
