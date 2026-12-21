/* Impossible UI test fixture for D01 T02 s4 (Paragraph layout). */
#include <impossible/base.h>
#include <windows.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "font.h"
#include "paragraph.h"
#include "text.h"
#include "transform.h"

static void put_s(const char *s) {
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD n = 0;
    while (s[n]) ++n;
    DWORD w = 0;
    WriteFile(h, s, n, &w, NULL);
}

static void put_i64(int64_t v) {
    char buf[32], out[32];
    int n = 0;
    uint64_t u;
    if (v < 0) {
        put_s("-");
        u = (uint64_t)(-(v + 1)) + 1u;
    } else {
        u = (uint64_t)v;
    }
    if (u == 0) {
        put_s("0");
        return;
    }
    while (u > 0) {
        buf[n++] = (char)('0' + (u % 10u));
        u /= 10u;
    }
    for (int i = 0; i < n; ++i) out[i] = buf[n - 1 - i];
    out[n] = '\0';
    put_s(out);
}

static void *raw_alloc(size_t n) {
    return HeapAlloc(GetProcessHeap(), 0, n ? n : 1u);
}

static void raw_free(void *p) {
    if (p) HeapFree(GetProcessHeap(), 0, p);
}

static bool str_eq(const char *a, const char *b) {
    while (*a && *b) {
        if (*a != *b) return false;
        ++a;
        ++b;
    }
    return *a == *b;
}

static size_t str_len(const char *s) {
    size_t n = 0;
    while (s[n]) ++n;
    return n;
}

static int64_t parse_i64(const char *s) {
    bool neg = false;
    if (*s == '-') { neg = true; ++s; }
    int64_t v = 0;
    while (*s >= '0' && *s <= '9') {
        v = v * 10 + (*s - '0');
        ++s;
    }
    return neg ? -v : v;
}

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Tracking + injectable-OOM allocator. */
typedef struct track_alloc {
    size_t live;
    size_t alloc_calls;
    size_t fail_after; /* 0 = never fail */
} track_alloc;

static void *ta_alloc(void *ctx, size_t n) {
    track_alloc *t = (track_alloc *)ctx;
    ++t->alloc_calls;
    if (t->fail_after > 0 && t->alloc_calls >= t->fail_after) return NULL;
    void *p = raw_alloc(n ? n : 1u);
    if (p) t->live += n;
    return p;
}

static void *ta_realloc(void *ctx, void *p, size_t old_n, size_t new_n) {
    track_alloc *t = (track_alloc *)ctx;
    ++t->alloc_calls;
    if (t->fail_after > 0 && t->alloc_calls >= t->fail_after) return NULL;
    void *np = raw_alloc(new_n ? new_n : 1u);
    if (!np) return NULL;
    if (p) {
        size_t cp = old_n < new_n ? old_n : new_n;
        uint8_t *d = (uint8_t *)np;
        const uint8_t *s = (const uint8_t *)p;
        for (size_t i = 0; i < cp; ++i) d[i] = s[i];
        raw_free(p);
        t->live -= old_n;
    }
    t->live += new_n;
    return np;
}

static void ta_free(void *ctx, void *p, size_t old_n) {
    track_alloc *t = (track_alloc *)ctx;
    if (p) {
        raw_free(p);
        t->live -= old_n;
    }
}

static im_allocator make_alloc(track_alloc *t) {
    im_allocator a = { .alloc = ta_alloc, .realloc = ta_realloc, .free = ta_free, .ctx = t };
    return a;
}

static bool load_file_w(const wchar_t *path, uint8_t **out_buf, size_t *out_len) {
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(f, &sz) || sz.QuadPart <= 0 || sz.QuadPart > 64 * 1024 * 1024) {
        CloseHandle(f);
        return false;
    }
    size_t len = (size_t)sz.QuadPart;
    uint8_t *buf = (uint8_t *)raw_alloc(len);
    if (!buf) { CloseHandle(f); return false; }
    size_t got = 0;
    while (got < len) {
        DWORD chunk = 0;
        DWORD want = (DWORD)((len - got) > 0x100000u ? 0x100000u : (len - got));
        if (!ReadFile(f, buf + got, want, &chunk, NULL) || chunk == 0) {
            raw_free(buf);
            CloseHandle(f);
            return false;
        }
        got += chunk;
    }
    CloseHandle(f);
    *out_buf = buf;
    *out_len = len;
    return true;
}

static bool fail(const char *msg) {
    put_s("FAIL: ");
    put_s(msg);
    put_s("\n");
    return false;
}

static bool paragraphs_equal(const im_paragraph *a, const im_paragraph *b) {
    if (a->text_len != b->text_len || a->block_count != b->block_count ||
        a->line_count != b->line_count || a->glyph_count != b->glyph_count ||
        a->decor_count != b->decor_count || a->width != b->width ||
        a->height != b->height || a->effective_max_w != b->effective_max_w) {
        return false;
    }
    for (uint32_t i = 0; i < a->block_count; ++i) {
        const im_para_block *ba = &a->blocks[i], *bb = &b->blocks[i];
        if (ba->byte_start != bb->byte_start || ba->byte_end != bb->byte_end ||
            ba->byte_next != bb->byte_next || ba->line_start != bb->line_start ||
            ba->line_count != bb->line_count || ba->glyph_start != bb->glyph_start ||
            ba->glyph_count != bb->glyph_count || ba->decor_start != bb->decor_start ||
            ba->decor_count != bb->decor_count || ba->y_start != bb->y_start ||
            ba->height != bb->height || ba->max_line_width != bb->max_line_width ||
            ba->widest_token_w != bb->widest_token_w || ba->has_hard_break != bb->has_hard_break) {
            return false;
        }
    }
    for (uint32_t i = 0; i < a->text_len; ++i) {
        if (a->text[i] != b->text[i]) return false;
    }
    for (uint32_t i = 0; i < a->line_count; ++i) {
        const im_para_line *la = &a->lines[i], *lb = &b->lines[i];
        if (la->byte_start != lb->byte_start || la->byte_end != lb->byte_end ||
            la->glyph_start != lb->glyph_start || la->glyph_count != lb->glyph_count ||
            la->decor_start != lb->decor_start || la->decor_count != lb->decor_count ||
            la->x != lb->x || la->y != lb->y || la->width != lb->width ||
            la->full_width != lb->full_width || la->height != lb->height ||
            la->baseline != lb->baseline || la->trimmed != lb->trimmed ||
            la->hard_break_after != lb->hard_break_after) {
            return false;
        }
    }
    for (uint32_t i = 0; i < a->glyph_count; ++i) {
        const im_para_glyph *ga = &a->glyphs[i], *gb = &b->glyphs[i];
        if (ga->glyph_id != gb->glyph_id || ga->byte_offset != gb->byte_offset ||
            ga->byte_len != gb->byte_len || ga->x != gb->x || ga->y != gb->y ||
            ga->advance != gb->advance || ga->nominal_adv != gb->nominal_adv ||
            ga->is_ellipsis != gb->is_ellipsis) {
            return false;
        }
        const im_para_run *ra = &a->runs[ga->run_index];
        const im_para_run *rb = &b->runs[gb->run_index];
        if (ra->font != rb->font || ra->font_size != rb->font_size ||
            ra->color != rb->color || ra->decorations != rb->decorations) {
            return false;
        }
    }
    for (uint32_t i = 0; i < a->decor_count; ++i) {
        const im_para_decor_rect *da = &a->decors[i], *db = &b->decors[i];
        if (da->x != db->x || da->y != db->y || da->width != db->width ||
            da->height != db->height || da->color != db->color ||
            da->kind != db->kind || da->line_index != db->line_index) {
            return false;
        }
    }
    return true;
}

static uint32_t count_nonbg(const uint32_t *px, uint32_t n, uint32_t bg) {
    uint32_t c = 0;
    for (uint32_t i = 0; i < n; ++i) {
        if (px[i] != bg) ++c;
    }
    return c;
}

/* Build a minimal valid SFNT buffer from selawk by stripping or truncating post/OS2 tables. */
static bool test_font_decor_metrics(const uint8_t *sfnt, size_t sfnt_len, const im_font *selawk, const im_font *cascadia) {
    im_font_metrics ms = im_font_get_metrics(selawk);
    im_font_metrics mc = im_font_get_metrics(cascadia);
    if (ms.underline_thickness <= 0 || ms.strikeout_size <= 0) return fail("selawk decor metrics <= 0");
    if (mc.underline_thickness <= 0 || mc.strikeout_size <= 0) return fail("cascadia decor metrics <= 0");
    put_s("FONT_METRICS selawk u_pos="); put_i64(ms.underline_position);
    put_s(" u_thick="); put_i64(ms.underline_thickness);
    put_s(" s_pos="); put_i64(ms.strikeout_position);
    put_s(" s_size="); put_i64(ms.strikeout_size);
    put_s(" upem="); put_i64(ms.units_per_em);
    put_s("\n");

    /* Copy font and test: (a) truncated post (<12) refused; (b) truncated OS/2 (<30) refused;
       (c) renamed post & OS/2 (absent) falls back to documented defaults. */
    uint8_t *copy = (uint8_t *)raw_alloc(sfnt_len);
    if (!copy) return fail("oom font copy");
    for (size_t i = 0; i < sfnt_len; ++i) copy[i] = sfnt[i];

    uint16_t ntables = (uint16_t)(((uint16_t)copy[4] << 8) | copy[5]);
    size_t post_rec = 0, os2_rec = 0;
    for (uint16_t i = 0; i < ntables; ++i) {
        size_t r = 12u + (size_t)i * 16u;
        if (copy[r] == 'p' && copy[r+1] == 'o' && copy[r+2] == 's' && copy[r+3] == 't') post_rec = r;
        if (copy[r] == 'O' && copy[r+1] == 'S' && copy[r+2] == '/' && copy[r+3] == '2') os2_rec = r;
    }
    if (!post_rec || !os2_rec) { raw_free(copy); return fail("selawk missing post or OS/2"); }

    /* Truncate post length to 8 -> must refuse. */
    uint8_t saved_post_len[4] = { copy[post_rec+12], copy[post_rec+13], copy[post_rec+14], copy[post_rec+15] };
    copy[post_rec+12] = 0; copy[post_rec+13] = 0; copy[post_rec+14] = 0; copy[post_rec+15] = 8;
    im_font ftmp;
    if (im_font_init(&ftmp, copy, sfnt_len)) { raw_free(copy); return fail("truncated post accepted"); }
    for (int i = 0; i < 4; ++i) copy[post_rec+12+i] = saved_post_len[i];

    /* Truncate OS/2 length to 20 -> must refuse. */
    uint8_t saved_os2_len[4] = { copy[os2_rec+12], copy[os2_rec+13], copy[os2_rec+14], copy[os2_rec+15] };
    copy[os2_rec+12] = 0; copy[os2_rec+13] = 0; copy[os2_rec+14] = 0; copy[os2_rec+15] = 20;
    if (im_font_init(&ftmp, copy, sfnt_len)) { raw_free(copy); return fail("truncated OS/2 accepted"); }
    for (int i = 0; i < 4; ++i) copy[os2_rec+12+i] = saved_os2_len[i];

    /* Rename post and OS/2 to dummy tags -> absent fallback must apply. */
    copy[post_rec] = 'X';
    copy[os2_rec] = 'X';
    if (!im_font_init(&ftmp, copy, sfnt_len)) { raw_free(copy); return fail("absent post/OS2 init failed"); }
    im_font_metrics mf = im_font_get_metrics(&ftmp);
    int16_t exp_up = (int16_t)(-(int32_t)(mf.units_per_em / 10u));
    int16_t exp_ut = (int16_t)(mf.units_per_em / 20u);
    int16_t exp_sp = (int16_t)(mf.units_per_em / 3u);
    int16_t exp_ss = (int16_t)(mf.units_per_em / 20u);
    if (mf.underline_position != exp_up || mf.underline_thickness != exp_ut ||
        mf.strikeout_position != exp_sp || mf.strikeout_size != exp_ss) {
        raw_free(copy);
        return fail("absent post/OS2 fallback mismatch");
    }
    raw_free(copy);
    return true;
}

static bool test_shared_baselines_and_shaping(im_allocator alloc, const im_font *selawk, const im_font *cascadia) {
    /* Mixed sizes in both orders share exact baseline and identical line height. */
    const char *txt = "SmallBIG";
    im_para_run r_ab[2] = {
        { 0, 5, selawk, 12 * IM_ONE, 0xFF111111u, 0, 0, true, 0, NULL, 0, 0, 0, NULL },
        { 5, 8, cascadia, 28 * IM_ONE, 0xFF222222u, 0, 0, true, 0, NULL, 0, 0, 0, NULL },
    };
    im_para_run r_ba[2] = {
        { 0, 3, cascadia, 28 * IM_ONE, 0xFF222222u, 0, 0, true, 0, NULL, 0, 0, 0, NULL },
        { 3, 8, selawk, 12 * IM_ONE, 0xFF111111u, 0, 0, true, 0, NULL, 0, 0, 0, NULL },
    };
    im_para_style st = { 0 };
    im_paragraph pa, pb;
    if (!im_paragraph_build(&pa, alloc, txt, 8, r_ab, 2, &st)) return fail("mixed ab build");
    if (!im_paragraph_build(&pb, alloc, "BIGSmall", 8, r_ba, 2, &st)) return fail("mixed ba build");
    if (pa.line_count != 1 || pb.line_count != 1) return fail("mixed line_count != 1");
    if (pa.lines[0].baseline != pb.lines[0].baseline || pa.lines[0].height != pb.lines[0].height) {
        return fail("mixed order baseline/height mismatch");
    }
    for (uint32_t i = 0; i < pa.glyph_count; ++i) {
        if (pa.glyphs[i].y != pa.lines[0].y + (int64_t)pa.lines[0].baseline) {
            return fail("pa glyph not on shared baseline");
        }
    }
    for (uint32_t i = 0; i < pb.glyph_count; ++i) {
        if (pb.glyphs[i].y != pb.lines[0].y + (int64_t)pb.lines[0].baseline) {
            return fail("pb glyph not on shared baseline");
        }
    }
    im_paragraph_destroy(&pa);
    im_paragraph_destroy(&pb);

    /* Paint-only split preserves kerning across "AV"; font switch splits kerning. */
    const char *av = "AV";
    im_para_run av1[1] = { { 0, 2, selawk, 24 * IM_ONE, 0xFF000000u, 0, 0, true, 0, NULL, 0, 0, 0, NULL } };
    im_para_run av2[2] = {
        { 0, 1, selawk, 24 * IM_ONE, 0xFFFF0000u, 0, IM_PARA_DEC_UNDERLINE, true, 0, NULL, 0, 0, 0, NULL },
        { 1, 2, selawk, 24 * IM_ONE, 0xFF0000FFu, 0, 0, true, 0, NULL, 0, 0, 0, NULL },
    };
    im_para_run av_font_split[2] = {
        { 0, 1, selawk, 24 * IM_ONE, 0xFFFF0000u, 0, 0, true, 0, NULL, 0, 0, 0, NULL },
        { 1, 2, cascadia, 24 * IM_ONE, 0xFF0000FFu, 0, 0, true, 0, NULL, 0, 0, 0, NULL },
    };
    im_paragraph p1, p2, p3;
    if (!im_paragraph_build(&p1, alloc, av, 2, av1, 1, &st)) return fail("av1");
    if (!im_paragraph_build(&p2, alloc, av, 2, av2, 2, &st)) return fail("av2");
    if (!im_paragraph_build(&p3, alloc, av, 2, av_font_split, 2, &st)) return fail("av3");
    if (p1.glyphs[1].x != p2.glyphs[1].x) return fail("paint-only split broke kerning");
    if (p3.glyphs[1].x != p3.glyphs[0].nominal_adv) return fail("font switch applied cross-font kerning");
    im_paragraph_destroy(&p1);
    im_paragraph_destroy(&p2);
    im_paragraph_destroy(&p3);
    return true;
}

static bool test_justify_and_trimming(im_allocator alloc, const im_font *selawk) {
    /* Justify: interior spaces expand with exact left-to-right +1 remainder; last line stays left-aligned. */
    const char *jtxt = "alpha beta gamma delta epsilon zeta eta theta";
    im_para_run r[1] = { { 0, (uint32_t)str_len(jtxt), selawk, 16 * IM_ONE, 0xFF000000u, 0, 0, true, 0, NULL, 0, 0, 0, NULL } };
    im_para_style st = { 0 };
    st.max_width = 160 * IM_ONE;
    st.wrap = IM_PARA_WRAP;
    st.align = IM_PARA_ALIGN_JUSTIFY;
    im_paragraph jp;
    if (!im_paragraph_build(&jp, alloc, jtxt, str_len(jtxt), r, 1, &st)) return fail("justify build");
    if (jp.line_count < 2) return fail("justify needs >= 2 lines");
    /* First line must fill exact max_width; last line must remain left-aligned (< max_width). */
    if (jp.lines[0].width != st.max_width) return fail("justify line 0 width != max_width");
    const im_para_line *l0 = &jp.lines[0];
    const im_para_glyph *last_vis = &jp.glyphs[l0->glyph_start + l0->glyph_count - 1u];
    while (last_vis > &jp.glyphs[l0->glyph_start] && jtxt[last_vis->byte_offset] == ' ') --last_vis;
    if (last_vis->x + (int64_t)last_vis->advance != st.max_width) return fail("justify right edge mismatch");
    if (jp.lines[jp.line_count - 1u].width >= st.max_width) return fail("justify last line expanded");
    /* Independently verify every interior glyph X to exact 16.16 fixed-point (<= 1/64 px) against Left baseline. */
    im_para_style st_l = st;
    st_l.align = IM_PARA_ALIGN_LEFT;
    im_paragraph jpl;
    if (!im_paragraph_build(&jpl, alloc, jtxt, str_len(jtxt), r, 1, &st_l)) return fail("justify left ref");
    const im_para_line *ll0 = &jpl.lines[0];
    if (ll0->glyph_count != l0->glyph_count) return fail("justify glyph count mismatch");
    uint32_t vis_e = ll0->glyph_count;
    while (vis_e > 0 && jpl.glyphs[ll0->glyph_start + vis_e - 1u].is_space) --vis_e;
    uint32_t sp_cnt = 0;
    uint32_t ch_gaps = 0;
    int64_t max_sp = 0;
    for (uint32_t i = 0; i < vis_e; ++i) {
        const im_para_glyph *g = &jpl.glyphs[ll0->glyph_start + i];
        if (g->is_space) { ++sp_cnt; max_sp += (int64_t)g->nominal_adv; }
        else if (i + 1u < vis_e) { ++ch_gaps; }
    }
    int64_t extra = (int64_t)st.max_width - (int64_t)ll0->width;
    int64_t sp_b = (extra <= max_sp) ? extra : max_sp;
    int64_t ch_b = extra - sp_b;
    int64_t exp_shift = 0;
    uint32_t si = 0, ci = 0;
    for (uint32_t i = 0; i < ll0->glyph_count; ++i) {
        const im_para_glyph *gl = &jpl.glyphs[ll0->glyph_start + i];
        const im_para_glyph *gj = &jp.glyphs[l0->glyph_start + i];
        if (gj->x != gl->x + exp_shift) return fail("justify interior glyph X mismatch");
        if (i < vis_e && gl->is_space) {
            exp_shift += sp_b / (int64_t)sp_cnt + ((int64_t)si < (sp_b % (int64_t)sp_cnt) ? 1 : 0);
            ++si;
        } else if (ch_b > 0 && i + 1u < vis_e) {
            exp_shift += ch_b / (int64_t)ch_gaps + ((int64_t)ci < (ch_b % (int64_t)ch_gaps) ? 1 : 0);
            ++ci;
        }
    }
    im_paragraph_destroy(&jpl);
    im_paragraph_destroy(&jp);

    /* Mixed 3-font-size justify: smaller spaces cap at 2x nominal_adv while full deficit is distributed with 0 shortfall. */
    const char *mj = "a b c d nextword";
    im_para_run rmj[3] = {
        { 0, 3, selawk, 8 * IM_ONE, 0xFF000000u, 0, 0, true, 0, NULL, 0, 0, 0, NULL },    /* small 8px space */
        { 3, 5, selawk, 16 * IM_ONE, 0xFF000000u, 0, 0, true, 0, NULL, 0, 0, 0, NULL },   /* medium 16px space */
        { 5, 16, selawk, 36 * IM_ONE, 0xFF000000u, 0, 0, true, 0, NULL, 0, 0, 0, NULL },  /* large 36px space */
    };
    im_para_style smj = { 0 };
    smj.max_width = 110 * IM_ONE;
    smj.wrap = IM_PARA_WRAP;
    smj.align = IM_PARA_ALIGN_JUSTIFY;
    im_paragraph pmj;
    if (!im_paragraph_build(&pmj, alloc, mj, str_len(mj), rmj, 3, &smj)) return fail("mixed justify build");
    if (pmj.line_count < 2) return fail("mixed justify needs >= 2 lines");
    const im_para_glyph *mj_last = &pmj.glyphs[pmj.lines[0].glyph_start + pmj.lines[0].glyph_count - 1u];
    while (mj_last > &pmj.glyphs[pmj.lines[0].glyph_start] && mj_last->is_space) --mj_last;
    if (mj_last->x + (int64_t)mj_last->advance != smj.max_width) return fail("mixed 3-size justify left line short");
    for (uint32_t i = 0; i < pmj.lines[0].glyph_count; ++i) {
        const im_para_glyph *g = &pmj.glyphs[pmj.lines[0].glyph_start + i];
        if (g->is_space && (int64_t)g->advance > (int64_t)g->nominal_adv * 2) {
            return fail("mixed justify space exceeded its own 2x nominal cap");
        }
    }
    im_paragraph_destroy(&pmj);

    /* Repeated equal caps straddling remainder boundary: [16, 8, 16, 36] across widths hitting all remainders 0..3. */
    const char *mjr = "a b c d e nextword";
    im_para_run rmjr[4] = {
        { 0, 2, selawk, 16 * IM_ONE, 0xFF000000u, 0, 0, true, 0, NULL, 0, 0, 0, NULL },   /* space 0: 16px */
        { 2, 4, selawk, 8 * IM_ONE, 0xFF000000u, 0, 0, true, 0, NULL, 0, 0, 0, NULL },    /* space 1: 8px */
        { 4, 6, selawk, 16 * IM_ONE, 0xFF000000u, 0, 0, true, 0, NULL, 0, 0, 0, NULL },   /* space 2: 16px (equal to space 0) */
        { 6, 18, selawk, 36 * IM_ONE, 0xFF000000u, 0, 0, true, 0, NULL, 0, 0, 0, NULL },  /* space 3: 36px */
    };
    im_para_style smjr = { 0 };
    smjr.wrap = IM_PARA_WRAP;
    smjr.align = IM_PARA_ALIGN_LEFT;
    smjr.max_width = 160 * IM_ONE;
    im_paragraph pmjr_base;
    if (!im_paragraph_build(&pmjr_base, alloc, mjr, str_len(mjr), rmjr, 4, &smjr)) return fail("repeated cap base");
    if (pmjr_base.line_count < 2) return fail("repeated cap base needs >= 2 lines");
    int64_t base_w = pmjr_base.lines[0].width;
    int64_t med_cap = 0;
    for (uint32_t i = 0; i < pmjr_base.lines[0].glyph_count; ++i) {
        const im_para_glyph *g = &pmjr_base.glyphs[pmjr_base.lines[0].glyph_start + i];
        if (g->is_space) { med_cap = (int64_t)g->nominal_adv; break; } /* space 0 is 16px */
    }
    im_paragraph_destroy(&pmjr_base);
    smjr.align = IM_PARA_ALIGN_JUSTIFY;
    for (int64_t delta = -2; delta <= 6; ++delta) {
        /* Deficit = 4 * med_cap + delta straddles q == med_cap with remainders 0, 1, 2, 3. */
        smjr.max_width = base_w + 4 * med_cap + delta;
        im_paragraph pmjr;
        if (!im_paragraph_build(&pmjr, alloc, mjr, str_len(mjr), rmjr, 4, &smjr)) return fail("repeated cap justify");
        if (pmjr.line_count < 2) { im_paragraph_destroy(&pmjr); return fail("repeated cap wrapped wrong"); }
        const im_para_glyph *rlast = &pmjr.glyphs[pmjr.lines[0].glyph_start + pmjr.lines[0].glyph_count - 1u];
        while (rlast > &pmjr.glyphs[pmjr.lines[0].glyph_start] && rlast->is_space) --rlast;
        if (rlast->x + (int64_t)rlast->advance != smjr.max_width) {
            im_paragraph_destroy(&pmjr);
            return fail("repeated equal-cap justify left line short");
        }
        for (uint32_t i = 0; i < pmjr.lines[0].glyph_count; ++i) {
            const im_para_glyph *g = &pmjr.glyphs[pmjr.lines[0].glyph_start + i];
            if (g->is_space && (int64_t)g->advance > (int64_t)g->nominal_adv * 2) {
                im_paragraph_destroy(&pmjr);
                return fail("repeated equal-cap space exceeded 2x nominal cap");
            }
        }
        im_paragraph_destroy(&pmjr);
    }

    /* Tier 2 justification must NOT insert space inside a decomposed grapheme cluster (e + U+0301). */
    const char *comb_j = "e\xCC\x81x y nextword";
    im_para_run rcomb_j[1] = { { 0, (uint32_t)str_len(comb_j), selawk, 16 * IM_ONE, 0xFF000000u, 0, 0, true, 0, NULL, 0, 0, 0, NULL } };
    im_para_style scomb_l = { 0 };
    scomb_l.max_width = 80 * IM_ONE; scomb_l.wrap = IM_PARA_WRAP; scomb_l.align = IM_PARA_ALIGN_LEFT;
    im_para_style scomb_j = scomb_l; scomb_j.align = IM_PARA_ALIGN_JUSTIFY;
    im_paragraph pcomb_l, pcomb_j;
    if (!im_paragraph_build(&pcomb_l, alloc, comb_j, str_len(comb_j), rcomb_j, 1, &scomb_l)) return fail("comb_l build");
    if (!im_paragraph_build(&pcomb_j, alloc, comb_j, str_len(comb_j), rcomb_j, 1, &scomb_j)) return fail("comb_j build");
    if (pcomb_l.line_count < 2 || pcomb_j.line_count < 2 || pcomb_l.lines[0].glyph_count < 2) return fail("comb_j lines");
    int64_t left_mark_dx = pcomb_l.glyphs[1].x - pcomb_l.glyphs[0].x;
    int64_t just_mark_dx = pcomb_j.glyphs[1].x - pcomb_j.glyphs[0].x;
    if (left_mark_dx != just_mark_dx) return fail("Tier 2 justify split decomposed grapheme cluster");
    im_paragraph_destroy(&pcomb_l);
    im_paragraph_destroy(&pcomb_j);

    /* Zero-gap single-word line stays left-aligned under Justify. */
    const char *zg = "Supercalifragilistic next";
    im_para_run rzg[1] = { { 0, (uint32_t)str_len(zg), selawk, 16 * IM_ONE, 0xFF000000u, 0, 0, true, 0, NULL, 0, 0, 0, NULL } };
    st.max_width = 160 * IM_ONE;
    im_paragraph pzg;
    if (!im_paragraph_build(&pzg, alloc, zg, str_len(zg), rzg, 1, &st)) return fail("zero-gap build");
    if (pzg.line_count != 2 || pzg.lines[0].x != 0) return fail("zero-gap justify broke");
    im_paragraph_destroy(&pzg);

    /* Character trimming with multiple spaces before next word must keep ellipsis right edge <= max_width. */
    const char *sptrim = "Hello        world";
    im_para_run rsp[1] = { { 0, (uint32_t)str_len(sptrim), selawk, 16 * IM_ONE, 0xFF000000u, 0, 0, true, 0, NULL, 0, 0, 0, NULL } };
    im_para_style ssp = { 0 };
    ssp.max_width = 70 * IM_ONE; ssp.wrap = IM_PARA_NO_WRAP; ssp.trim = IM_PARA_TRIM_CHAR_ELLIPSIS;
    im_paragraph psp;
    if (!im_paragraph_build(&psp, alloc, sptrim, str_len(sptrim), rsp, 1, &ssp)) return fail("space trim");
    const im_para_glyph *ellg = &psp.glyphs[psp.glyph_count - 1u];
    if (!ellg->is_ellipsis || ellg->x + (int64_t)ellg->advance > (int64_t)ssp.max_width) {
        return fail("char trim ellipsis exceeded max_width");
    }
    im_paragraph_destroy(&psp);

    /* Collapsed whitespace + Justify must expand normalized interior spaces identically to literal spaces. */
    const char *cj1 = "alpha   beta\tgamma\ndelta   epsilon   zeta";
    const char *cj2 = "alpha beta gamma delta epsilon zeta";
    im_para_run rcj1[1] = { { 0, (uint32_t)str_len(cj1), selawk, 16 * IM_ONE, 0xFF000000u, 0, 0, true, 0, NULL, 0, 0, 0, NULL } };
    im_para_run rcj2[1] = { { 0, (uint32_t)str_len(cj2), selawk, 16 * IM_ONE, 0xFF000000u, 0, 0, true, 0, NULL, 0, 0, 0, NULL } };
    im_para_style scj = { 0 };
    scj.max_width = 150 * IM_ONE; scj.wrap = IM_PARA_WRAP; scj.align = IM_PARA_ALIGN_JUSTIFY;
    scj.whitespace = IM_PARA_WS_COLLAPSE;
    im_paragraph pcj1, pcj2;
    if (!im_paragraph_build(&pcj1, alloc, cj1, str_len(cj1), rcj1, 1, &scj)) return fail("collapse justify 1");
    if (!im_paragraph_build(&pcj2, alloc, cj2, str_len(cj2), rcj2, 1, &scj)) return fail("collapse justify 2");
    if (pcj1.line_count != pcj2.line_count || pcj1.lines[0].width != scj.max_width ||
        pcj1.glyph_count != pcj2.glyph_count) {
        return fail("collapse justify line mismatch");
    }
    for (uint32_t i = 0; i < pcj1.glyph_count; ++i) {
        if (pcj1.glyphs[i].x != pcj2.glyphs[i].x) return fail("collapse justify glyph X mismatch");
    }
    im_paragraph_destroy(&pcj1);
    im_paragraph_destroy(&pcj2);

    /* CharacterEllipsis vs WordEllipsis differ on "Hello wonderful world", and MaxLines=2 preserves line 1. */
    const char *ttxt = "Hello wonderful world of fixed point typography";
    im_para_run rt[1] = { { 0, (uint32_t)str_len(ttxt), selawk, 16 * IM_ONE, 0xFF000000u, 0, 0, true, 0, NULL, 0, 0, 0, NULL } };
    im_para_style sc = { 0 }, sw = { 0 };
    sc.max_width = 110 * IM_ONE; sc.wrap = IM_PARA_NO_WRAP; sc.trim = IM_PARA_TRIM_CHAR_ELLIPSIS;
    sw.max_width = 110 * IM_ONE; sw.wrap = IM_PARA_NO_WRAP; sw.trim = IM_PARA_TRIM_WORD_ELLIPSIS;
    im_paragraph pc, pw;
    if (!im_paragraph_build(&pc, alloc, ttxt, str_len(ttxt), rt, 1, &sc)) return fail("trim char");
    if (!im_paragraph_build(&pw, alloc, ttxt, str_len(ttxt), rt, 1, &sw)) return fail("trim word");
    if (!pc.lines[0].trimmed || !pw.lines[0].trimmed) return fail("trim flag false");
    if (pc.lines[0].byte_end == pw.lines[0].byte_end) return fail("char vs word trim identical");
    if (!pc.glyphs[pc.glyph_count - 1u].is_ellipsis || pc.glyphs[pc.glyph_count - 1u].byte_len != 0) {
        return fail("ellipsis metadata wrong");
    }
    im_paragraph_destroy(&pc);
    im_paragraph_destroy(&pw);

    /* MaxLines = 2: line 0 untrimmed, line 1 trimmed, and editing to shorten restores untrimmed state. */
    im_para_style sm2 = { 0 };
    sm2.max_width = 120 * IM_ONE;
    sm2.wrap = IM_PARA_WRAP;
    sm2.max_lines = 2;
    sm2.trim = IM_PARA_TRIM_WORD_ELLIPSIS;
    im_paragraph pm2;
    if (!im_paragraph_build(&pm2, alloc, ttxt, str_len(ttxt), rt, 1, &sm2)) return fail("max_lines=2");
    if (pm2.line_count != 2 || pm2.lines[0].trimmed || !pm2.lines[1].trimmed) return fail("max_lines=2 trim wrong");
    if (!im_paragraph_edit(&pm2, 15, (uint32_t)str_len(ttxt), "", 0, NULL, 0)) return fail("max_lines=2 shorten edit");
    if (pm2.lines[pm2.line_count - 1u].trimmed) return fail("max_lines=2 still trimmed after shorten");
    im_paragraph_destroy(&pm2);
    return true;
}

static bool test_wide_coords_and_decor_pixels(im_allocator alloc, const im_font *selawk) {
    /* 1) Long 5,000-glyph decorated NoWrap line (> 32,768 px wide) never saturates X and keeps
          scrolled highlight + underline visible in the middle of the line. */
    size_t nchars = 5000;
    char *long_line = (char *)raw_alloc(nchars);
    if (!long_line) return fail("oom long_line");
    for (size_t i = 0; i < nchars; ++i) long_line[i] = (char)('A' + (i % 26));
    im_para_run rl[1] = { { 0, (uint32_t)nchars, selawk, 16 * IM_ONE, 0xFFFFFFFFu, 0xFF003388u,
                            IM_PARA_DEC_HIGHLIGHT | IM_PARA_DEC_UNDERLINE, false, 0, NULL, 0, 0, 0, NULL } };
    im_para_style sl = { 0 };
    sl.wrap = IM_PARA_NO_WRAP;
    im_paragraph pl;
    if (!im_paragraph_build(&pl, alloc, long_line, nchars, rl, 1, &sl)) return fail("long line build");
    if (pl.glyph_count != nchars) return fail("long line glyph_count");
    int64_t gx_prev = pl.glyphs[nchars - 2].x;
    int64_t gx_last = pl.glyphs[nchars - 1].x;
    if (gx_last <= (int64_t)32768 * IM_ONE) return fail("long line did not exceed 32768 px");
    if (gx_last - gx_prev != (int64_t)pl.glyphs[nchars - 2].advance) return fail("long line X saturated");

    uint32_t sw = 128, sh = 40;
    uint32_t *px = (uint32_t *)raw_alloc((size_t)sw * sh * 4u);
    if (!px) return fail("oom px");
    for (uint32_t i = 0; i < sw * sh; ++i) px[i] = 0xFF000000u;
    im_surface surf = { px, (int32_t)sw, (int32_t)sh, (int32_t)sw, {0}, IM_ONE, NULL, NULL, NULL, false };
    /* Scroll into the middle (~20,000 px) and verify highlight + glyphs both paint. */
    if (!im_paragraph_draw(&surf, alloc, &pl, -(int64_t)20000 * IM_ONE, 4 * IM_ONE)) return fail("long line mid draw");
    uint32_t mid_hi = 0, mid_fg = 0;
    for (uint32_t i = 0; i < sw * sh; ++i) {
        if ((px[i] & 0x00FFFFFFu) == 0x00003388u) ++mid_hi;
        if ((px[i] & 0x00FFFFFFu) == 0x00FFFFFFu) ++mid_fg;
    }
    if (mid_hi == 0 || mid_fg == 0) return fail("long line mid scrolled highlight/glyph missing");
    for (uint32_t i = 0; i < sw * sh; ++i) px[i] = 0xFF000000u;
    if (!im_paragraph_draw(&surf, alloc, &pl, -gx_last + 16 * IM_ONE, 4 * IM_ONE)) return fail("long line draw");
    if (count_nonbg(px, sw * sh, 0xFF000000u) == 0) return fail("long line tail drew 0 pixels");
    im_paragraph_destroy(&pl);
    raw_free(long_line);

    /* 2) Isolated decoration pixel proof: highlight-only, underline-only, strikethrough-only each add distinct pixels. */
    const char *dtxt = "Hello";
    im_para_run r_plain[1] = { { 0, 5, selawk, 20 * IM_ONE, 0xFFFFFFFFu, 0, 0, true, 0, NULL, 0, 0, 0, NULL } };
    im_para_run r_hi[1] = { { 0, 5, selawk, 20 * IM_ONE, 0xFFFFFFFFu, 0xFF0044AAu, IM_PARA_DEC_HIGHLIGHT, true, 0, NULL, 0, 0, 0, NULL } };
    im_para_run r_ul[1] = { { 0, 5, selawk, 20 * IM_ONE, 0xFFFFFFFFu, 0, IM_PARA_DEC_UNDERLINE, true, 0, NULL, 0, 0, 0, NULL } };
    im_para_run r_st[1] = { { 0, 5, selawk, 20 * IM_ONE, 0xFFFFFFFFu, 0, IM_PARA_DEC_STRIKETHROUGH, true, 0, NULL, 0, 0, 0, NULL } };
    im_para_style sd = { 0 };
    im_paragraph p_plain, p_hi, p_ul, p_st;
    if (!im_paragraph_build(&p_plain, alloc, dtxt, 5, r_plain, 1, &sd)) return fail("dec plain");
    if (!im_paragraph_build(&p_hi, alloc, dtxt, 5, r_hi, 1, &sd)) return fail("dec hi");
    if (!im_paragraph_build(&p_ul, alloc, dtxt, 5, r_ul, 1, &sd)) return fail("dec ul");
    if (!im_paragraph_build(&p_st, alloc, dtxt, 5, r_st, 1, &sd)) return fail("dec st");

    /* Verify emitted decoration rectangles match exact font metric formulas (x, y, width, height). */
    im_font_metrics fm = im_font_get_metrics(selawk);
    im_fixed exp_u_pos = im_font_scale_units(selawk, fm.underline_position, 20 * IM_ONE);
    im_fixed exp_u_thick = im_font_scale_units(selawk, fm.underline_thickness, 20 * IM_ONE);
    if (exp_u_thick <= 0) exp_u_thick = 1;
    im_fixed exp_s_pos = im_font_scale_units(selawk, fm.strikeout_position, 20 * IM_ONE);
    im_fixed exp_s_size = im_font_scale_units(selawk, fm.strikeout_size, 20 * IM_ONE);
    if (exp_s_size <= 0) exp_s_size = 1;
    if (p_hi.decor_count != 1 || p_hi.decors[0].kind != IM_PARA_DECOR_HIGHLIGHT ||
        p_hi.decors[0].x != p_hi.lines[0].x || p_hi.decors[0].y != p_hi.lines[0].y ||
        p_hi.decors[0].width != p_hi.lines[0].width || p_hi.decors[0].height != p_hi.lines[0].height) {
        return fail("highlight decor rect geometry mismatch");
    }
    int64_t ul_base = p_ul.lines[0].y + (int64_t)p_ul.lines[0].baseline;
    if (p_ul.decor_count != 1 || p_ul.decors[0].kind != IM_PARA_DECOR_UNDERLINE ||
        p_ul.decors[0].x != p_ul.lines[0].x || p_ul.decors[0].y != ul_base - (int64_t)exp_u_pos ||
        p_ul.decors[0].width != p_ul.lines[0].width || p_ul.decors[0].height != exp_u_thick) {
        return fail("underline decor rect metric mismatch");
    }
    int64_t st_base = p_st.lines[0].y + (int64_t)p_st.lines[0].baseline;
    if (p_st.decor_count != 1 || p_st.decors[0].kind != IM_PARA_DECOR_STRIKETHROUGH ||
        p_st.decors[0].x != p_st.lines[0].x || p_st.decors[0].y != st_base - (int64_t)exp_s_pos ||
        p_st.decors[0].width != p_st.lines[0].width || p_st.decors[0].height != exp_s_size) {
        return fail("strikethrough decor rect metric mismatch");
    }

    for (uint32_t i = 0; i < sw * sh; ++i) px[i] = 0xFF000000u;
    if (!im_paragraph_draw(&surf, alloc, &p_plain, 8 * IM_ONE, 4 * IM_ONE)) return fail("draw plain");
    uint32_t plain_lit = count_nonbg(px, sw * sh, 0xFF000000u);

    for (uint32_t i = 0; i < sw * sh; ++i) px[i] = 0xFF000000u;
    if (!im_paragraph_draw(&surf, alloc, &p_hi, 8 * IM_ONE, 4 * IM_ONE)) return fail("draw hi");
    uint32_t hi_px = 0, hi_fg = 0;
    for (uint32_t i = 0; i < sw * sh; ++i) {
        if ((px[i] & 0x00FFFFFFu) == 0x000044AAu) ++hi_px;
        if ((px[i] & 0x00FFFFFFu) == 0x00FFFFFFu) ++hi_fg;
    }
    if (hi_px == 0 || hi_fg == 0) return fail("highlight-only pixels missing");

    for (uint32_t i = 0; i < sw * sh; ++i) px[i] = 0xFF000000u;
    if (!im_paragraph_draw(&surf, alloc, &p_ul, 8 * IM_ONE, 4 * IM_ONE)) return fail("draw ul");
    uint32_t ul_lit = count_nonbg(px, sw * sh, 0xFF000000u);
    if (ul_lit <= plain_lit) return fail("underline-only added no pixels");

    for (uint32_t i = 0; i < sw * sh; ++i) px[i] = 0xFF000000u;
    if (!im_paragraph_draw(&surf, alloc, &p_st, 8 * IM_ONE, 4 * IM_ONE)) return fail("draw st");
    uint32_t st_lit = count_nonbg(px, sw * sh, 0xFF000000u);
    if (st_lit <= plain_lit) return fail("strikethrough-only added no pixels");

    im_paragraph_destroy(&p_plain);
    im_paragraph_destroy(&p_hi);
    im_paragraph_destroy(&p_ul);
    im_paragraph_destroy(&p_st);

    /* 3) ui/text.c wrapper: build once, free source, draw twice in two different colors. */
    char *heap_txt = (char *)raw_alloc(6);
    for (int i = 0; i < 6; ++i) heap_txt[i] = dtxt[i];
    im_text_style ts = { selawk, 20 * IM_ONE, 0, 0, IM_TEXT_ALIGN_LEFT, IM_TEXT_NO_WRAP, 0xFFFF0000u, true, 0, NULL, 0, 0, 0, NULL, IM_BIDI_BASE_LTR };
    im_text_layout tl;
    if (!im_text_layout_build(&tl, alloc, heap_txt, 5, &ts)) return fail("wrapper build");
    raw_free(heap_txt);
    for (uint32_t i = 0; i < sw * sh; ++i) px[i] = 0xFF000000u;
    if (!im_text_layout_draw(&surf, alloc, &tl, &ts, 4 * IM_ONE, 4 * IM_ONE)) return fail("wrapper draw 1");
    uint32_t red_sum = 0;
    for (uint32_t i = 0; i < sw * sh; ++i) red_sum += (px[i] >> 16) & 0xFFu;
    ts.color = 0xFF00FF00u;
    for (uint32_t i = 0; i < sw * sh; ++i) px[i] = 0xFF000000u;
    if (!im_text_layout_draw(&surf, alloc, &tl, &ts, 4 * IM_ONE, 4 * IM_ONE)) return fail("wrapper draw 2");
    uint32_t green_sum = 0, red_sum2 = 0;
    for (uint32_t i = 0; i < sw * sh; ++i) {
        green_sum += (px[i] >> 8) & 0xFFu;
        red_sum2 += (px[i] >> 16) & 0xFFu;
    }
    if (red_sum == 0 || green_sum == 0 || red_sum2 != 0) return fail("wrapper draw-time color ignored");
    im_text_layout_destroy(&tl);
    raw_free(px);
    return true;
}

static bool test_incremental_10k_and_random_edits(im_allocator alloc, const im_font *selawk, const im_font *cascadia) {
    /* 1) 10,000-line document (~160,000 px tall): non-saturated baselines, viewport draw, tail edit < 10 measured lines. */
    uint32_t nlines = 10000;
    size_t line_len = 8; /* "line XX\n" */
    size_t total_len = (size_t)nlines * line_len;
    char *doc = (char *)raw_alloc(total_len);
    if (!doc) return fail("oom 10k doc");
    for (uint32_t i = 0; i < nlines; ++i) {
        char *p = doc + (size_t)i * line_len;
        p[0] = 'l'; p[1] = 'i'; p[2] = 'n'; p[3] = 'e'; p[4] = ' ';
        p[5] = (char)('0' + ((i / 10u) % 10u));
        p[6] = (char)('0' + (i % 10u));
        p[7] = (i + 1u == nlines) ? '!' : '\n';
    }
    im_para_run r10k[1] = { { 0, (uint32_t)total_len, selawk, 16 * IM_ONE, 0xFFFFFFFFu, 0, 0, true, 0, NULL, 0, 0, 0, NULL } };
    im_para_style s10k = { 0 };
    s10k.max_width = 400 * IM_ONE;
    s10k.wrap = IM_PARA_WRAP;
    im_paragraph p10k;
    if (!im_paragraph_build(&p10k, alloc, doc, total_len, r10k, 1, &s10k)) return fail("10k build");
    if (p10k.line_count != nlines) return fail("10k line_count");
    int64_t y_last = p10k.lines[nlines - 1u].y;
    int64_t y_prev = p10k.lines[nlines - 2u].y;
    if (y_last <= (int64_t)100000 * IM_ONE) return fail("10k height saturated");
    if (y_last - y_prev != (int64_t)p10k.lines[nlines - 2u].height) return fail("10k tail spacing wrong");

    /* Draw line 9,999 scrolled into a 128x40 viewport. */
    uint32_t sw = 128, sh = 40;
    uint32_t *px = (uint32_t *)raw_alloc((size_t)sw * sh * 4u);
    if (!px) return fail("oom 10k px");
    for (uint32_t i = 0; i < sw * sh; ++i) px[i] = 0xFF000000u;
    im_surface surf = { px, (int32_t)sw, (int32_t)sh, (int32_t)sw, {0}, IM_ONE, NULL, NULL, NULL, false };
    if (!im_paragraph_draw(&surf, alloc, &p10k, 4 * IM_ONE, -y_last + 4 * IM_ONE)) return fail("10k tail draw");
    if (count_nonbg(px, sw * sh, 0xFF000000u) == 0) return fail("10k tail drew 0 pixels");
    raw_free(px);

    /* Edit at the end of 10,000 lines (including with nonbinding max_lines = 10001):
       measured lines must be < 10 and match full build. */
    s10k.max_lines = 10001;
    p10k.style.max_lines = 10001;
    if (!im_paragraph_edit(&p10k, (uint32_t)(total_len - 1u), (uint32_t)total_len, " edited", 7, NULL, 0)) {
        return fail("10k tail edit");
    }
    if (p10k.last_measured_lines == 0 || p10k.last_measured_lines >= 10u) {
        return fail("10k tail edit measured_lines >= 10");
    }
    im_paragraph p10k_ref;
    im_para_run r10k_ref[1] = { { 0, p10k.text_len, selawk, 16 * IM_ONE, 0xFFFFFFFFu, 0, 0, true, 0, NULL, 0, 0, 0, NULL } };
    if (!im_paragraph_build(&p10k_ref, alloc, p10k.text, p10k.text_len, r10k_ref, 1, &s10k)) return fail("10k ref");
    if (!paragraphs_equal(&p10k, &p10k_ref)) return fail("10k edit != full build");
    im_paragraph_destroy(&p10k_ref);
    im_paragraph_destroy(&p10k);

    /* Single soft-wrapped paragraph spanning > 10,000 display lines (zero newlines): tail edit must measure < 10 lines
       and match a fresh full layout bit-for-bit. */
    for (uint32_t i = 0; i < nlines; ++i) {
        doc[i * 8u + 7u] = (i + 1u == nlines) ? '!' : ' ';
    }
    im_para_style s10k_sw = { 0 };
    s10k_sw.max_width = 70 * IM_ONE; /* wraps ~1 word ("line NN ") per display line -> >= 10,000 display lines */
    s10k_sw.wrap = IM_PARA_WRAP;
    im_paragraph p10k_sw;
    if (!im_paragraph_build(&p10k_sw, alloc, doc, total_len, r10k, 1, &s10k_sw)) return fail("10k soft-wrap build");
    if (p10k_sw.block_count != 1u || p10k_sw.line_count < 10000u) return fail("10k soft-wrap needs 1 block >= 10000 lines");
    if (!im_paragraph_edit(&p10k_sw, (uint32_t)(total_len - 1u), (uint32_t)total_len, " edited", 7, NULL, 0)) {
        return fail("10k soft-wrap tail edit");
    }
    if (p10k_sw.last_measured_lines == 0 || p10k_sw.last_measured_lines >= 10u) {
        return fail("10k soft-wrap tail edit measured_lines >= 10");
    }
    im_paragraph p10k_sw_ref;
    im_para_run r10k_sw_ref[1] = { { 0, p10k_sw.text_len, selawk, 16 * IM_ONE, 0xFFFFFFFFu, 0, 0, true, 0, NULL, 0, 0, 0, NULL } };
    if (!im_paragraph_build(&p10k_sw_ref, alloc, p10k_sw.text, p10k_sw.text_len, r10k_sw_ref, 1, &s10k_sw)) {
        return fail("10k soft-wrap ref");
    }
    if (!paragraphs_equal(&p10k_sw, &p10k_sw_ref)) return fail("10k soft-wrap edit != full build");
    im_paragraph_destroy(&p10k_sw_ref);

    /* Second edit on the already-spliced paragraph + Enter insertion at tail (both < 10 measured lines and exact block parity). */
    if (!im_paragraph_edit(&p10k_sw, p10k_sw.text_len - 1u, p10k_sw.text_len, "\nnew", 4, NULL, 0)) {
        return fail("10k soft-wrap second edit with newline");
    }
    if (p10k_sw.last_measured_lines == 0 || p10k_sw.last_measured_lines >= 10u) {
        return fail("10k soft-wrap newline edit measured_lines >= 10");
    }
    im_paragraph p10k_sw_ref2;
    im_para_run r10k_sw_ref2[1] = { { 0, p10k_sw.text_len, selawk, 16 * IM_ONE, 0xFFFFFFFFu, 0, 0, true, 0, NULL, 0, 0, 0, NULL } };
    if (!im_paragraph_build(&p10k_sw_ref2, alloc, p10k_sw.text, p10k_sw.text_len, r10k_sw_ref2, 1, &s10k_sw)) {
        return fail("10k soft-wrap ref2");
    }
    if (!paragraphs_equal(&p10k_sw, &p10k_sw_ref2)) return fail("10k soft-wrap newline edit != full build");
    im_paragraph_destroy(&p10k_sw_ref2);
    im_paragraph_destroy(&p10k_sw);
    raw_free(doc);

    /* Single 10,000-line CJK soft-wrapped paragraph (no ASCII spaces, breaks between ideographs): tail edit < 10 lines. */
    size_t cjk_chars = 20002u;
    size_t cjk_len = cjk_chars * 3u;
    char *cjk_doc = (char *)raw_alloc(cjk_len + 1u);
    if (!cjk_doc) return fail("oom cjk doc");
    for (size_t i = 0; i < cjk_chars; ++i) {
        cjk_doc[i * 3u + 0u] = (char)0xE4;
        cjk_doc[i * 3u + 1u] = (char)0xB8;
        cjk_doc[i * 3u + 2u] = (char)0xAD; /* U+4E2D */
    }
    im_para_run rcjk[1] = { { 0, (uint32_t)cjk_len, selawk, 16 * IM_ONE, 0xFFFFFFFFu, 0, 0, true, 0, NULL, 0, 0, 0, NULL } };
    im_para_style scjk = { 0 };
    scjk.max_width = 24 * IM_ONE; /* wraps ~2 glyphs per display line -> >= 10,000 display lines */
    scjk.wrap = IM_PARA_WRAP;
    im_paragraph pcjk;
    if (!im_paragraph_build(&pcjk, alloc, cjk_doc, cjk_len, rcjk, 1, &scjk)) return fail("10k cjk build");
    if (pcjk.block_count != 1u || pcjk.line_count < 10000u) return fail("10k cjk needs 1 block >= 10000 lines");
    if (!im_paragraph_edit(&pcjk, (uint32_t)cjk_len, (uint32_t)cjk_len, "!", 1, NULL, 0)) return fail("10k cjk edit");
    if (pcjk.last_measured_lines == 0 || pcjk.last_measured_lines >= 10u) return fail("10k cjk edit measured_lines >= 10");
    im_paragraph pcjk_ref;
    im_para_run rcjk_ref[1] = { { 0, pcjk.text_len, selawk, 16 * IM_ONE, 0xFFFFFFFFu, 0, 0, true, 0, NULL, 0, 0, 0, NULL } };
    if (!im_paragraph_build(&pcjk_ref, alloc, pcjk.text, pcjk.text_len, rcjk_ref, 1, &scjk)) return fail("10k cjk ref");
    if (!paragraphs_equal(&pcjk, &pcjk_ref)) return fail("10k cjk edit != full build");
    im_paragraph_destroy(&pcjk_ref);
    im_paragraph_destroy(&pcjk);
    raw_free(cjk_doc);

    /* Single 10,000-line soft-wrapped paragraph under IM_PARA_WS_COLLAPSE: appending non-whitespace at tail < 10 lines. */
    char *cdoc = (char *)raw_alloc(total_len + 1u);
    if (!cdoc) return fail("oom collapse 10k");
    for (uint32_t i = 0; i < nlines; ++i) {
        char *p = cdoc + i * 8u;
        p[0] = 'w'; p[1] = 'o'; p[2] = 'r'; p[3] = 'd'; p[4] = ' ';
        p[5] = (char)('0' + ((i / 10u) % 10u));
        p[6] = (char)('0' + (i % 10u));
        p[7] = (i + 1u == nlines) ? '!' : ' ';
    }
    im_para_run rcdoc[1] = { { 0, (uint32_t)total_len, selawk, 16 * IM_ONE, 0xFFFFFFFFu, 0, 0, true, 0, NULL, 0, 0, 0, NULL } };
    im_para_style scdoc = { 0 };
    scdoc.max_width = 70 * IM_ONE;
    scdoc.wrap = IM_PARA_WRAP;
    scdoc.whitespace = IM_PARA_WS_COLLAPSE;
    im_paragraph pcdoc;
    if (!im_paragraph_build(&pcdoc, alloc, cdoc, total_len, rcdoc, 1, &scdoc)) return fail("collapse 10k build");
    if (pcdoc.block_count != 1u || pcdoc.line_count < 10000u) return fail("collapse 10k needs 1 block >= 10000 lines");
    if (!im_paragraph_edit(&pcdoc, (uint32_t)total_len, (uint32_t)total_len, "Z", 1, NULL, 0)) {
        return fail("collapse 10k tail edit");
    }
    if (pcdoc.last_measured_lines == 0 || pcdoc.last_measured_lines >= 10u) {
        return fail("collapse 10k tail edit measured_lines >= 10");
    }
    im_paragraph pcdoc_ref;
    im_para_run rcdoc_ref[1] = { { 0, pcdoc.text_len, selawk, 16 * IM_ONE, 0xFFFFFFFFu, 0, 0, true, 0, NULL, 0, 0, 0, NULL } };
    if (!im_paragraph_build(&pcdoc_ref, alloc, pcdoc.text, pcdoc.text_len, rcdoc_ref, 1, &scdoc)) {
        return fail("collapse 10k ref");
    }
    if (!paragraphs_equal(&pcdoc, &pcdoc_ref)) return fail("collapse 10k edit != full build");
    im_paragraph_destroy(&pcdoc_ref);
    im_paragraph_destroy(&pcdoc);
    raw_free(cdoc);

    /* Multi-block Collapse incremental edit: "a\u2028 bc" + append "d" must preserve interior space after U+2028. */
    const char *u2028_s = "a\xE2\x80\xA8 bc";
    im_para_run ru28[1] = { { 0, (uint32_t)str_len(u2028_s), selawk, 16 * IM_ONE, 0xFFFFFFFFu, 0, 0, true, 0, NULL, 0, 0, 0, NULL } };
    im_para_style su28 = { 0 };
    su28.max_width = 200 * IM_ONE;
    su28.wrap = IM_PARA_WRAP;
    su28.whitespace = IM_PARA_WS_COLLAPSE;
    im_paragraph pu28;
    if (!im_paragraph_build(&pu28, alloc, u2028_s, str_len(u2028_s), ru28, 1, &su28)) return fail("u2028 collapse build");
    if (!im_paragraph_edit(&pu28, pu28.text_len, pu28.text_len, "d", 1, NULL, 0)) return fail("u2028 collapse edit");
    im_paragraph pu28_ref;
    im_para_run ru28_ref[1] = { { 0, pu28.text_len, selawk, 16 * IM_ONE, 0xFFFFFFFFu, 0, 0, true, 0, NULL, 0, 0, 0, NULL } };
    if (!im_paragraph_build(&pu28_ref, alloc, pu28.text, pu28.text_len, ru28_ref, 1, &su28)) return fail("u2028 collapse ref");
    if (!paragraphs_equal(&pu28, &pu28_ref)) return fail("u2028 collapse incremental edit dropped interior space");
    im_paragraph_destroy(&pu28_ref);
    im_paragraph_destroy(&pu28);

    /* 1b) Editing run 0 to a larger font invalidates default tab width in later hard paragraphs. */
    const char *tabdoc = "first\n\tsecond";
    im_para_run rtd[1] = { { 0, (uint32_t)str_len(tabdoc), selawk, 12 * IM_ONE, 0xFF000000u, 0, 0, true, 0, NULL, 0, 0, 0, NULL } };
    im_para_style std_tab = { 0 };
    std_tab.max_width = 400 * IM_ONE;
    std_tab.wrap = IM_PARA_WRAP;
    im_paragraph ptd;
    if (!im_paragraph_build(&ptd, alloc, tabdoc, str_len(tabdoc), rtd, 1, &std_tab)) return fail("tabdoc build");
    im_para_run big_r0[1] = { { 0, 3, selawk, 32 * IM_ONE, 0xFF000000u, 0, 0, true, 0, NULL, 0, 0, 0, NULL } };
    if (!im_paragraph_edit(&ptd, 0, 0, "BIG", 3, big_r0, 1)) return fail("tabdoc r0 edit");
    im_paragraph ptd_ref;
    if (!im_paragraph_build(&ptd_ref, alloc, ptd.text, ptd.text_len, ptd.runs, ptd.run_count, &std_tab)) return fail("tabdoc ref");
    if (!paragraphs_equal(&ptd, &ptd_ref)) return fail("tabdoc r0 edit != full build");
    im_paragraph_destroy(&ptd_ref);
    im_paragraph_destroy(&ptd);

    /* 1c) Editing another paragraph preserves post-justification para.width. */
    const char *jdoc = "alpha beta gamma delta epsilon zeta\nlast";
    im_para_run rjd[1] = { { 0, (uint32_t)str_len(jdoc), selawk, 16 * IM_ONE, 0xFF000000u, 0, 0, true, 0, NULL, 0, 0, 0, NULL } };
    im_para_style sjd = { 0 };
    sjd.max_width = 160 * IM_ONE; sjd.wrap = IM_PARA_WRAP; sjd.align = IM_PARA_ALIGN_JUSTIFY;
    im_paragraph pjd;
    if (!im_paragraph_build(&pjd, alloc, jdoc, str_len(jdoc), rjd, 1, &sjd)) return fail("jdoc build");
    if (!im_paragraph_edit(&pjd, pjd.text_len, pjd.text_len, "!", 1, NULL, 0)) return fail("jdoc edit");
    im_paragraph pjd_ref;
    if (!im_paragraph_build(&pjd_ref, alloc, pjd.text, pjd.text_len, pjd.runs, pjd.run_count, &sjd)) return fail("jdoc ref");
    if (!paragraphs_equal(&pjd, &pjd_ref)) return fail("jdoc edit width != full build");
    im_paragraph_destroy(&pjd_ref);
    im_paragraph_destroy(&pjd);

    /* 2) WrapWholeWords widest-token grow, tie, shrink, remove, and reverse. */
    const char *www = "short words here\nsecond line";
    im_para_run rwww[1] = { { 0, (uint32_t)str_len(www), selawk, 16 * IM_ONE, 0xFF000000u, 0, 0, true, 0, NULL, 0, 0, 0, NULL } };
    im_para_style swww = { 0 };
    swww.max_width = 70 * IM_ONE;
    swww.wrap = IM_PARA_WRAP_WHOLE_WORDS;
    im_paragraph pwww;
    if (!im_paragraph_build(&pwww, alloc, www, str_len(www), rwww, 1, &swww)) return fail("www build");
    uint32_t orig_lines = pwww.line_count;
    /* Grow a wide token on line 2 -> widens effective_max_w -> line 1 reflows to fewer lines! */
    const char *wide_tok = " SUPERWIDEUNBREAKABLETOKEN";
    if (!im_paragraph_edit(&pwww, pwww.text_len, pwww.text_len, wide_tok, str_len(wide_tok), NULL, 0)) {
        return fail("www grow");
    }
    if (pwww.effective_max_w <= swww.max_width) return fail("www grow did not widen effective_max_w");
    im_paragraph pwww_ref;
    im_para_run rwref[1] = { { 0, pwww.text_len, selawk, 16 * IM_ONE, 0xFF000000u, 0, 0, true, 0, NULL, 0, 0, 0, NULL } };
    if (!im_paragraph_build(&pwww_ref, alloc, pwww.text, pwww.text_len, rwref, 1, &swww)) return fail("www grow ref");
    if (!paragraphs_equal(&pwww, &pwww_ref)) return fail("www grow != full");
    im_paragraph_destroy(&pwww_ref);

    /* Remove the wide token -> effective_max_w shrinks back and line_count restores to orig_lines. */
    if (!im_paragraph_edit(&pwww, (uint32_t)str_len(www), pwww.text_len, "", 0, NULL, 0)) return fail("www shrink");
    if (pwww.line_count != orig_lines || pwww.effective_max_w != swww.max_width) return fail("www shrink did not restore");
    /* Local edit under WrapWholeWords with unchanged effective_max_w bounds BOTH lines and tokens measured. */
    if (!im_paragraph_edit(&pwww, pwww.text_len, pwww.text_len, " ok", 3, NULL, 0)) return fail("www local");
    if (pwww.last_measured_lines >= 10u || pwww.last_measured_tokens > 10u) return fail("www local token bound exceeded");
    im_paragraph_destroy(&pwww);

    /* 3) 50 deterministic random edits (including styled pastes with new_runs != NULL) vs fresh build. */
    const char *seed_txt = "Alpha beta\r\ngamma delta\nepsilon zeta";
    im_para_run rseed[2] = {
        { 0, 12, selawk, 16 * IM_ONE, 0xFF111111u, 0, IM_PARA_DEC_UNDERLINE, true, 0, NULL, 0, 0, 0, NULL },
        { 12, (uint32_t)str_len(seed_txt), cascadia, 18 * IM_ONE, 0xFF222222u, 0, 0, true, 0, NULL, 0, 0, 0, NULL },
    };
    im_para_style srand_st = { 0 };
    srand_st.max_width = 140 * IM_ONE;
    srand_st.wrap = IM_PARA_WRAP;
    im_paragraph pr;
    if (!im_paragraph_build(&pr, alloc, seed_txt, str_len(seed_txt), rseed, 2, &srand_st)) return fail("rand init");
    const char *inserts[6] = { "", " foo ", "\n", "\r\n", "bar baz", "!" };
    uint32_t rng = 0x12345678u;
    for (int step = 0; step < 50; ++step) {
        rng = rng * 1664525u + 1013904223u;
        uint32_t a = pr.text_len ? (rng % (pr.text_len + 1u)) : 0;
        rng = rng * 1664525u + 1013904223u;
        uint32_t b = pr.text_len ? (rng % (pr.text_len + 1u)) : 0;
        if (a > b) { uint32_t tmp = a; a = b; b = tmp; }
        const char *ins = inserts[(rng >> 8) % 6u];
        size_t ilen = str_len(ins);
        im_para_run styled_ins[1] = { { 0, (uint32_t)ilen, cascadia, 20 * IM_ONE, 0xFFAA2200u, 0, IM_PARA_DEC_STRIKETHROUGH, true, 0, NULL, 0, 0, 0, NULL } };
        bool use_styled = (ilen > 0 && (step % 4 == 0));
        if (!im_paragraph_edit(&pr, a, b, ins, ilen, use_styled ? styled_ins : NULL, use_styled ? 1u : 0u)) {
            return fail("rand edit failed");
        }
        im_paragraph pref;
        if (!im_paragraph_build(&pref, alloc, pr.text, pr.text_len, pr.runs, pr.run_count, &srand_st)) {
            return fail("rand ref build");
        }
        if (!paragraphs_equal(&pr, &pref)) return fail("rand edit != full build");
        im_paragraph_destroy(&pref);
    }

    /* 4) Invalid edit (interior UTF-8 offset) and OOM edit leave prior paragraph intact. */
    const char *u8 = "A\xC3\xA9""B"; /* "AéB", byte 2 is interior of é */
    im_para_run ru8[1] = { { 0, 4, selawk, 16 * IM_ONE, 0xFF000000u, 0, 0, true, 0, NULL, 0, 0, 0, NULL } };
    im_paragraph pu8;
    if (!im_paragraph_build(&pu8, alloc, u8, 4, ru8, 1, &srand_st)) return fail("u8 build");
    if (im_paragraph_edit(&pu8, 2, 3, "X", 1, NULL, 0)) return fail("interior utf8 edit accepted");
    if (pu8.text_len != 4 || pu8.line_count != 1) return fail("u8 corrupted after rejected edit");

    /* OOM during edit -> fails cleanly and prior paragraph stays intact and retryable. */
    track_alloc oom_ta = { 0, 0, 0 };
    im_allocator oom_a = make_alloc(&oom_ta);
    im_paragraph poom;
    if (!im_paragraph_build(&poom, oom_a, "Hello world", 11,
                            &(im_para_run){ 0, 11, selawk, 16 * IM_ONE, 0xFF000000u, 0, 0, true, 0, NULL, 0, 0, 0, NULL }, 1, &srand_st)) {
        return fail("oom init");
    }
    oom_ta.fail_after = oom_ta.alloc_calls + 2u;
    if (im_paragraph_edit(&poom, 5, 5, " brave new", 10, NULL, 0)) return fail("oom edit unexpectedly succeeded");
    if (poom.text_len != 11 || poom.line_count != 1) return fail("oom edit corrupted prior paragraph");
    oom_ta.fail_after = 0;
    if (!im_paragraph_edit(&poom, 5, 5, " brave new", 10, NULL, 0)) return fail("oom retry edit failed");
    im_paragraph_destroy(&poom);
    if (oom_ta.live != 0) return fail("oom allocator leaked bytes");

    im_paragraph_destroy(&pu8);
    im_paragraph_destroy(&pr);
    return true;
}

/* Batch probe mode for Python 60-case whitespace/tab table and live WinUI 3 comparisons.
   Input file lines:
   align wrap trim ws max_w_fx max_lines def_tab_fx tab_stops_csv hex_text
   or MULTI: M align wrap trim ws max_w_fx max_lines run_count [font_idx size_fx hex_run]... */
static int run_probe(im_allocator alloc, const im_font *selawk, const im_font *cascadia, const wchar_t *spec_path) {
    uint8_t *buf = NULL;
    size_t len = 0;
    if (!load_file_w(spec_path, &buf, &len)) return 1;
    size_t pos = 0;
    while (pos < len) {
        size_t nl = pos;
        while (nl < len && buf[nl] != '\n' && buf[nl] != '\r') ++nl;
        if (nl > pos) {
            /* Null-terminate line in a scratch buffer. */
            size_t llen = nl - pos;
            char *line = (char *)raw_alloc(llen + 1u);
            if (!line) { raw_free(buf); return 1; }
            for (size_t i = 0; i < llen; ++i) line[i] = (char)buf[pos + i];
            line[llen] = '\0';

            /* Tokenize by space. */
            char *toks[64];
            int nt = 0;
            char *p = line;
            while (*p && nt < 64) {
                while (*p == ' ') ++p;
                if (!*p) break;
                toks[nt++] = p;
                while (*p && *p != ' ') ++p;
                if (*p) *p++ = '\0';
            }

            if (nt >= 9 && str_eq(toks[0], "S")) {
                im_para_style st = { 0 };
                st.align = (im_para_align)parse_i64(toks[1]);
                st.wrap = (im_para_wrap)parse_i64(toks[2]);
                st.trim = (im_para_trim)parse_i64(toks[3]);
                st.whitespace = (im_para_whitespace)parse_i64(toks[4]);
                st.max_width = (im_fixed)parse_i64(toks[5]);
                st.max_lines = (uint32_t)parse_i64(toks[6]);
                st.default_tab_width = (im_fixed)parse_i64(toks[7]);
                im_fixed stops[16];
                uint32_t nstops = 0;
                if (!str_eq(toks[8], "-")) {
                    char *sp = toks[8];
                    while (*sp && nstops < 16) {
                        stops[nstops++] = (im_fixed)parse_i64(sp);
                        while (*sp && *sp != ',') ++sp;
                        if (*sp == ',') ++sp;
                    }
                    st.tab_stops = stops;
                    st.tab_stop_count = nstops;
                }
                im_fixed fsize = (nt >= 11) ? (im_fixed)parse_i64(toks[9]) : (16 * IM_ONE);
                const char *hex = (nt >= 11) ? toks[10] : (nt >= 10 ? toks[9] : "");
                if (str_eq(hex, "-")) hex = "";
                size_t hlen = str_len(hex);
                size_t tlen = hlen / 2u;
                char *txt = (char *)raw_alloc(tlen ? tlen : 1u);
                for (size_t i = 0; i < tlen; ++i) {
                    txt[i] = (char)((hex_val(hex[2*i]) << 4) | hex_val(hex[2*i + 1]));
                }
                im_para_run r[1] = { { 0, (uint32_t)tlen, selawk, fsize, 0xFF000000u, 0, 0, true, 0, NULL, 0, 0, 0, NULL } };
                im_paragraph para;
                if (!im_paragraph_build(&para, alloc, txt, tlen, r, 1, &st)) {
                    put_s("ERR\n");
                } else {
                    put_s("RES ");
                    put_i64(para.line_count);
                    put_s(" ");
                    put_i64(para.width);
                    put_s(" ");
                    put_i64(para.height);
                    for (uint32_t li = 0; li < para.line_count; ++li) {
                        const im_para_line *ln = &para.lines[li];
                        put_s(" | ");
                        put_i64(ln->byte_start); put_s(":"); put_i64(ln->byte_end);
                        put_s(","); put_i64(ln->x); put_s(","); put_i64(ln->y);
                        put_s(","); put_i64(ln->width); put_s(","); put_i64(ln->full_width);
                        put_s(","); put_i64(ln->height); put_s(","); put_i64(ln->baseline);
                        put_s(","); put_i64(ln->trimmed ? 1 : 0);
                        for (uint32_t gi = 0; gi < ln->glyph_count; ++gi) {
                            const im_para_glyph *g = &para.glyphs[ln->glyph_start + gi];
                            put_s(" g"); put_i64(g->byte_offset);
                            put_s(":"); put_i64(g->x);
                            put_s(":"); put_i64(g->advance);
                            put_s(":"); put_i64(g->is_ellipsis ? 1 : 0);
                        }
                    }
                    put_s("\n");
                    im_paragraph_destroy(&para);
                }
                raw_free(txt);
            } else if ((nt >= 8 && str_eq(toks[0], "M")) || (nt >= 9 && str_eq(toks[0], "MS"))) {
                bool is_scaled = str_eq(toks[0], "MS");
                int base_tok = is_scaled ? 2 : 1;
                uint32_t scale_pct = is_scaled ? (uint32_t)parse_i64(toks[1]) : 100u;
                im_para_style st = { 0 };
                st.align = (im_para_align)parse_i64(toks[base_tok + 0]);
                st.wrap = (im_para_wrap)parse_i64(toks[base_tok + 1]);
                st.trim = (im_para_trim)parse_i64(toks[base_tok + 2]);
                st.max_width = (im_fixed)parse_i64(toks[base_tok + 3]);
                st.max_lines = (uint32_t)parse_i64(toks[base_tok + 4]);
                int64_t rc64 = parse_i64(toks[base_tok + 5]);
                int run_tok = base_tok + 6;
                if (rc64 <= 0 || rc64 > 16 || nt < run_tok + (int)rc64 * 3) {
                    put_s("ERR\n");
                    raw_free(line);
                    pos = nl;
                    while (pos < len && (buf[pos] == '\n' || buf[pos] == '\r')) ++pos;
                    continue;
                }
                uint32_t rc = (uint32_t)rc64;
                im_para_run runs[16] = {0};
                size_t total_t = 0;
                for (uint32_t i = 0; i < rc; ++i) {
                    const char *hex = toks[run_tok + i * 3 + 2];
                    if (!str_eq(hex, "-")) total_t += str_len(hex) / 2u;
                }
                char *txt = (char *)raw_alloc(total_t ? total_t : 1u);
                if (!txt) {
                    put_s("ERR\n");
                    raw_free(line);
                    pos = nl;
                    while (pos < len && (buf[pos] == '\n' || buf[pos] == '\r')) ++pos;
                    continue;
                }
                uint32_t off = 0;
                for (uint32_t i = 0; i < rc && i < 16; ++i) {
                    int fidx = (int)parse_i64(toks[run_tok + i * 3]);
                    im_fixed fsz = (im_fixed)parse_i64(toks[run_tok + i * 3 + 1]);
                    const char *hex = toks[run_tok + i * 3 + 2];
                    size_t rl = str_eq(hex, "-") ? 0 : (str_len(hex) / 2u);
                    runs[i].byte_start = off;
                    for (size_t k = 0; k < rl; ++k) {
                        txt[off++] = (char)((hex_val(hex[2*k]) << 4) | hex_val(hex[2*k + 1]));
                    }
                    runs[i].byte_end = off;
                    runs[i].font = (fidx == 1) ? cascadia : selawk;
                    runs[i].font_size = fsz;
                    runs[i].color = 0xFF000000u;
                    runs[i].highlight_color = 0;
                    runs[i].decorations = 0;
                    runs[i].kerning = true;
                }
                if (is_scaled) {
                    im_para_run scaled_runs[16] = {0};
                    im_para_style scaled_st = st;
                    im_paragraph_apply_text_scale(runs, scaled_runs, rc, &st, &scaled_st, scale_pct);
                    for (uint32_t i = 0; i < rc; ++i) runs[i] = scaled_runs[i];
                    st = scaled_st;
                }
                im_paragraph para;
                if (!im_paragraph_build(&para, alloc, txt, total_t, runs, rc, &st)) {
                    put_s("ERR\n");
                } else {
                    put_s("RES ");
                    put_i64(para.line_count); put_s(" "); put_i64(para.width); put_s(" "); put_i64(para.height);
                    for (uint32_t li = 0; li < para.line_count; ++li) {
                        const im_para_line *ln = &para.lines[li];
                        put_s(" | ");
                        put_i64(ln->byte_start); put_s(":"); put_i64(ln->byte_end);
                        put_s(","); put_i64(ln->x); put_s(","); put_i64(ln->y);
                        put_s(","); put_i64(ln->width); put_s(","); put_i64(ln->full_width);
                        put_s(","); put_i64(ln->height); put_s(","); put_i64(ln->baseline);
                        put_s(","); put_i64(ln->trimmed ? 1 : 0);
                        for (uint32_t gi = 0; gi < ln->glyph_count; ++gi) {
                            const im_para_glyph *g = &para.glyphs[ln->glyph_start + gi];
                            put_s(" g"); put_i64(g->byte_offset);
                            put_s(":"); put_i64(g->x);
                            put_s(":"); put_i64(g->y);
                            put_s(":"); put_i64(g->run_index);
                            put_s(":"); put_i64(g->is_ellipsis ? 1 : 0);
                        }
                    }
                    put_s("\n");
                    im_paragraph_destroy(&para);
                }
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

static void narrow_arg(const wchar_t *w, char *out, size_t cap) {
    size_t i = 0;
    while (w[i] && i + 1u < cap) { out[i] = (char)(w[i] & 0x7Fu); ++i; }
    out[i] = '\0';
}

int im_main(void) {
    const wchar_t *cmd = GetCommandLineW();
    wchar_t args[6][MAX_PATH * 2];
    int argc = 0;
    const wchar_t *p = cmd;
    while (*p && argc < 6) {
        while (*p == L' ' || *p == L'\t') ++p;
        if (!*p) break;
        bool q = (*p == L'"');
        if (q) ++p;
        size_t o = 0;
        while (*p && (q ? (*p != L'"') : (*p != L' ' && *p != L'\t'))) {
            if (o + 1u < MAX_PATH * 2) args[argc][o++] = *p;
            ++p;
        }
        if (q && *p == L'"') ++p;
        args[argc][o] = L'\0';
        ++argc;
    }
    if (argc < 4) {
        put_s("usage: test-paragraph (--self-test | --probe <spec>) <selawk.ttf> <cascadia.ttf>\n");
        return 2;
    }
    char mode[64];
    narrow_arg(args[1], mode, sizeof(mode));
    const wchar_t *f1_path = args[2];
    const wchar_t *f2_path = args[3];
    if (str_eq(mode, "--probe") && argc >= 5) {
        f1_path = args[3];
        f2_path = args[4];
    }

    uint8_t *b1 = NULL, *b2 = NULL;
    size_t l1 = 0, l2 = 0;
    if (!load_file_w(f1_path, &b1, &l1) || !load_file_w(f2_path, &b2, &l2)) {
        put_s("FAIL: load fonts\n");
        return 1;
    }
    im_font selawk, cascadia;
    if (!im_font_init(&selawk, b1, l1) || !im_font_init(&cascadia, b2, l2)) {
        put_s("FAIL: init fonts\n");
        return 1;
    }

    track_alloc ta = { 0, 0, 0 };
    im_allocator alloc = make_alloc(&ta);

    int rc = 0;
    if (str_eq(mode, "--self-test")) {
        if (!test_font_decor_metrics(b1, l1, &selawk, &cascadia) ||
            !test_shared_baselines_and_shaping(alloc, &selawk, &cascadia) ||
            !test_justify_and_trimming(alloc, &selawk) ||
            !test_wide_coords_and_decor_pixels(alloc, &selawk) ||
            !test_incremental_10k_and_random_edits(alloc, &selawk, &cascadia)) {
            rc = 1;
        } else if (ta.live != 0) {
            put_s("FAIL: live bytes != 0: "); put_i64((int64_t)ta.live); put_s("\n");
            rc = 1;
        } else {
            put_s("PASS\n");
        }
    } else if (str_eq(mode, "--probe") && argc >= 5) {
        rc = run_probe(alloc, &selawk, &cascadia, args[2]);
        if (ta.live != 0) {
            put_s("FAIL: probe leaked bytes\n");
            rc = 1;
        }
    } else {
        put_s("FAIL: unknown mode\n");
        rc = 2;
    }

    raw_free(b1);
    raw_free(b2);
    return rc;
}
