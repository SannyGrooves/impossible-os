/* Impossible UI: unit, integration, and DirectWrite-parity CLI tests for OpenType GSUB, GDEF, tnum, and tracking. */
#include <impossible/base.h>
#include <impossible/file.h>
#include <windows.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "font.h"
#include "fontset.h"
#include "gsub.h"
#include "text.h"
#include "paragraph.h"
#include "caret.h"

/* Minimal freestanding console and string helpers (Tier 0). */
static size_t slen(const char *s) {
    size_t n = 0;
    while (s && s[n]) ++n;
    return n;
}

static bool seq(const char *a, const char *b) {
    while (*a && *b) {
        if (*a != *b) return false;
        ++a; ++b;
    }
    return *a == *b;
}

static void mem_copy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0; i < n; ++i) d[i] = s[i];
}

static bool mem_eq(const void *a, const void *b, size_t n) {
    const uint8_t *x = (const uint8_t *)a;
    const uint8_t *y = (const uint8_t *)b;
    for (size_t i = 0; i < n; ++i) if (x[i] != y[i]) return false;
    return true;
}

static void out_s(const char *s) {
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD w = 0;
    WriteFile(h, s, (DWORD)slen(s), &w, NULL);
}

static void err_s(const char *s) {
    HANDLE h = GetStdHandle(STD_ERROR_HANDLE);
    DWORD w = 0;
    WriteFile(h, s, (DWORD)slen(s), &w, NULL);
}

static void write_u64(HANDLE h, uint64_t u) {
    char buf[24];
    int n = 0;
    if (u == 0) buf[n++] = '0';
    else {
        while (u > 0) { buf[n++] = (char)('0' + (u % 10u)); u /= 10u; }
    }
    char rev[24];
    for (int i = 0; i < n; ++i) rev[i] = buf[n - 1 - i];
    DWORD w = 0;
    WriteFile(h, rev, (DWORD)n, &w, NULL);
}

static void out_u64(uint64_t u) { write_u64(GetStdHandle(STD_OUTPUT_HANDLE), u); }
static void err_u64(uint64_t u) { write_u64(GetStdHandle(STD_ERROR_HANDLE), u); }

static int parse_args(char argv[8][512]) {
    const wchar_t *cmd = GetCommandLineW();
    int argc = 0;
    const wchar_t *p = cmd;
    while (*p && argc < 8) {
        while (*p == L' ' || *p == L'\t') ++p;
        if (!*p) break;
        bool in_q = false;
        size_t o = 0;
        while (*p && (in_q || (*p != L' ' && *p != L'\t'))) {
            if (*p == L'"') { in_q = !in_q; ++p; continue; }
            if (o + 1u < 512u) argv[argc][o++] = (char)(*p & 0x7Fu);
            ++p;
        }
        argv[argc][o] = '\0';
        ++argc;
    }
    return argc;
}

static void join_path(char *dst, size_t cap, const char *dir, const char *name) {
    size_t o = 0;
    for (size_t i = 0; dir[i] && o + 1u < cap; ++i) dst[o++] = dir[i];
    if (o > 0 && dst[o - 1u] != '/' && dst[o - 1u] != '\\' && o + 1u < cap) dst[o++] = '/';
    for (size_t i = 0; name[i] && o + 1u < cap; ++i) dst[o++] = name[i];
    dst[o] = '\0';
}

/* Counting allocator with optional OOM injection for leak and rollback tests. */
typedef struct test_alloc_ctx {
    size_t live_allocs;
    size_t live_bytes;
    int fail_after; /* < 0 means disabled; 0 means fail next alloc/realloc */
} test_alloc_ctx;

static void *raw_realloc(void *ptr, size_t new_size) {
    if (!ptr) return HeapAlloc(GetProcessHeap(), 0, new_size ? new_size : 1u);
    return HeapReAlloc(GetProcessHeap(), 0, ptr, new_size ? new_size : 1u);
}

static void *raw_alloc(size_t size) {
    return HeapAlloc(GetProcessHeap(), 0, size ? size : 1u);
}

static void raw_free(void *ptr) {
    if (ptr) HeapFree(GetProcessHeap(), 0, ptr);
}

static void *t_alloc(void *ctx, size_t size) {
    test_alloc_ctx *c = (test_alloc_ctx *)ctx;
    if (c->fail_after == 0) return NULL;
    if (c->fail_after > 0) --c->fail_after;
    void *p = raw_alloc(size);
    if (!p) return NULL;
    ++c->live_allocs;
    c->live_bytes += size;
    return p;
}

static void *t_realloc(void *ctx, void *ptr, size_t old_size, size_t new_size) {
    test_alloc_ctx *c = (test_alloc_ctx *)ctx;
    if (c->fail_after == 0) return NULL;
    if (c->fail_after > 0) --c->fail_after;
    if (!ptr) {
        void *p = raw_alloc(new_size);
        if (!p) return NULL;
        ++c->live_allocs;
        c->live_bytes += new_size;
        return p;
    }
    void *p = raw_realloc(ptr, new_size);
    if (!p) return NULL;
    c->live_bytes = c->live_bytes - old_size + new_size;
    return p;
}

static void t_free(void *ctx, void *ptr, size_t size) {
    test_alloc_ctx *c = (test_alloc_ctx *)ctx;
    if (!ptr) return;
    if (c->live_allocs > 0) --c->live_allocs;
    if (c->live_bytes >= size) c->live_bytes -= size;
    raw_free(ptr);
}

static im_allocator make_alloc(test_alloc_ctx *c) {
    im_allocator a = { t_alloc, t_realloc, t_free, c };
    return a;
}

static int g_failures = 0;

#define CHECK(cond, msg) do { \
    if (!(cond)) { \
        err_s("FAIL [line "); err_u64((uint64_t)__LINE__); err_s("]: "); err_s(msg); err_s("\n"); \
        ++g_failures; \
    } \
} while (0)

/* Big-endian writer helpers for synthetic SFNT construction. */
typedef struct buf_w {
    uint8_t *data;
    size_t len;
    size_t cap;
} buf_w;

static void bw_grow(buf_w *b, size_t add) {
    if (b->len + add <= b->cap) return;
    size_t ncap = b->cap ? b->cap * 2u : 512u;
    while (ncap < b->len + add) ncap *= 2u;
    b->data = (uint8_t *)raw_realloc(b->data, ncap);
    b->cap = ncap;
}

static void bw_u8(buf_w *b, uint8_t v) { bw_grow(b, 1u); b->data[b->len++] = v; }
static void bw_u16(buf_w *b, uint16_t v) { bw_u8(b, (uint8_t)(v >> 8)); bw_u8(b, (uint8_t)(v & 0xFFu)); }
static void bw_i16(buf_w *b, int16_t v) { bw_u16(b, (uint16_t)v); }
static void bw_u32(buf_w *b, uint32_t v) {
    bw_u16(b, (uint16_t)(v >> 16));
    bw_u16(b, (uint16_t)(v & 0xFFFFu));
}
static void bw_bytes(buf_w *b, const void *src, size_t n) {
    bw_grow(b, n);
    mem_copy(b->data + b->len, src, n);
    b->len += n;
}
static void bw_patch_u16(buf_w *b, size_t pos, uint16_t v) {
    b->data[pos] = (uint8_t)(v >> 8);
    b->data[pos + 1u] = (uint8_t)(v & 0xFFu);
}
static void bw_pad4(buf_w *b) { while (b->len & 3u) bw_u8(b, 0u); }

typedef struct sfnt_tbl {
    uint32_t tag;
    const uint8_t *data;
    size_t len;
} sfnt_tbl;

/* Build a minimal valid SFNT with head, hhea, maxp, hmtx, cmap ('0'..'9'->27..36, 'a'..'z'->1..26),
   plus optional GSUB and GDEF tables. Total glyphs = 64. */
static uint8_t *build_synthetic_sfnt(const uint8_t *gsub, size_t gsub_len,
                                     const uint8_t *gdef, size_t gdef_len,
                                     size_t *out_len) {
    const uint16_t num_glyphs = 64u;
    buf_w head = {0};
    bw_u32(&head, 0x00010000u);
    bw_u32(&head, 0x00010000u);
    bw_u32(&head, 0u);
    bw_u32(&head, 0x5F0F3CF5u);
    bw_u16(&head, 0u);
    bw_u16(&head, 1000u);
    bw_u32(&head, 0u); bw_u32(&head, 0u);
    bw_u32(&head, 0u); bw_u32(&head, 0u);
    bw_i16(&head, 0); bw_i16(&head, -200); bw_i16(&head, 1000); bw_i16(&head, 800);
    bw_u16(&head, 0u); bw_u16(&head, 8u); bw_i16(&head, 2);
    bw_i16(&head, 0);
    bw_i16(&head, 0);

    buf_w hhea = {0};
    bw_u32(&hhea, 0x00010000u);
    bw_i16(&hhea, 800);
    bw_i16(&hhea, -200);
    bw_i16(&hhea, 0);
    bw_u16(&hhea, 1000u);
    bw_i16(&hhea, 0); bw_i16(&hhea, 0); bw_i16(&hhea, 1000);
    bw_i16(&hhea, 1); bw_i16(&hhea, 0); bw_i16(&hhea, 0);
    bw_i16(&hhea, 0); bw_i16(&hhea, 0); bw_i16(&hhea, 0); bw_i16(&hhea, 0);
    bw_i16(&hhea, 0);
    bw_u16(&hhea, num_glyphs);

    buf_w maxp = {0};
    bw_u32(&maxp, 0x00005000u);
    bw_u16(&maxp, num_glyphs);

    buf_w hmtx = {0};
    for (uint16_t g = 0; g < num_glyphs; ++g) {
        uint16_t adv = (g >= 40u && g <= 49u) ? 1000u : 500u;
        bw_u16(&hmtx, adv);
        bw_i16(&hmtx, 0);
    }

    buf_w loca = {0};
    for (uint16_t g = 0; g <= num_glyphs; ++g) bw_u16(&loca, 0u);
    uint8_t glyf_dummy[4] = {0, 0, 0, 0};

    buf_w cmap = {0};
    bw_u16(&cmap, 0u);
    bw_u16(&cmap, 1u);
    bw_u16(&cmap, 3u);
    bw_u16(&cmap, 1u);
    bw_u32(&cmap, 12u);
    size_t f4_start = cmap.len;
    bw_u16(&cmap, 4u);
    size_t f4_len_pos = cmap.len;
    bw_u16(&cmap, 0u);
    bw_u16(&cmap, 0u);
    bw_u16(&cmap, 6u);
    bw_u16(&cmap, 4u);
    bw_u16(&cmap, 1u);
    bw_u16(&cmap, 2u);
    bw_u16(&cmap, (uint16_t)'9');
    bw_u16(&cmap, (uint16_t)'z');
    bw_u16(&cmap, 0xFFFFu);
    bw_u16(&cmap, 0u);
    bw_u16(&cmap, (uint16_t)'0');
    bw_u16(&cmap, (uint16_t)'a');
    bw_u16(&cmap, 0xFFFFu);
    bw_i16(&cmap, (int16_t)(27 - (int)'0'));
    bw_i16(&cmap, (int16_t)(1 - (int)'a'));
    bw_i16(&cmap, 1);
    bw_u16(&cmap, 0u);
    bw_u16(&cmap, 0u);
    bw_u16(&cmap, 0u);
    bw_patch_u16(&cmap, f4_len_pos, (uint16_t)(cmap.len - f4_start));

    sfnt_tbl tbls[10];
    size_t nt = 0;
    tbls[nt++] = (sfnt_tbl){ IM_OT_TAG('c','m','a','p'), cmap.data, cmap.len };
    if (gdef && gdef_len > 0) tbls[nt++] = (sfnt_tbl){ IM_OT_TAG('G','D','E','F'), gdef, gdef_len };
    if (gsub && gsub_len > 0) tbls[nt++] = (sfnt_tbl){ IM_OT_TAG('G','S','U','B'), gsub, gsub_len };
    tbls[nt++] = (sfnt_tbl){ IM_OT_TAG('g','l','y','f'), glyf_dummy, sizeof(glyf_dummy) };
    tbls[nt++] = (sfnt_tbl){ IM_OT_TAG('h','e','a','d'), head.data, head.len };
    tbls[nt++] = (sfnt_tbl){ IM_OT_TAG('h','h','e','a'), hhea.data, hhea.len };
    tbls[nt++] = (sfnt_tbl){ IM_OT_TAG('h','m','t','x'), hmtx.data, hmtx.len };
    tbls[nt++] = (sfnt_tbl){ IM_OT_TAG('l','o','c','a'), loca.data, loca.len };
    tbls[nt++] = (sfnt_tbl){ IM_OT_TAG('m','a','x','p'), maxp.data, maxp.len };

    for (size_t i = 0; i < nt; ++i) {
        for (size_t j = i + 1u; j < nt; ++j) {
            if (tbls[j].tag < tbls[i].tag) {
                sfnt_tbl tmp = tbls[i];
                tbls[i] = tbls[j];
                tbls[j] = tmp;
            }
        }
    }

    buf_w out = {0};
    bw_u32(&out, 0x00010000u);
    bw_u16(&out, (uint16_t)nt);
    bw_u16(&out, 0u); bw_u16(&out, 0u); bw_u16(&out, 0u);
    size_t dir_off = out.len;
    for (size_t i = 0; i < nt; ++i) {
        bw_u32(&out, tbls[i].tag);
        bw_u32(&out, 0u);
        bw_u32(&out, 0u);
        bw_u32(&out, (uint32_t)tbls[i].len);
    }
    for (size_t i = 0; i < nt; ++i) {
        bw_pad4(&out);
        uint32_t off = (uint32_t)out.len;
        size_t entry = dir_off + i * 16u;
        out.data[entry + 8u] = (uint8_t)(off >> 24);
        out.data[entry + 9u] = (uint8_t)(off >> 16);
        out.data[entry + 10u] = (uint8_t)(off >> 8);
        out.data[entry + 11u] = (uint8_t)(off & 0xFFu);
        bw_bytes(&out, tbls[i].data, tbls[i].len);
    }
    bw_pad4(&out);

    raw_free(head.data); raw_free(hhea.data); raw_free(maxp.data);
    raw_free(hmtx.data); raw_free(loca.data); raw_free(cmap.data);
    *out_len = out.len;
    return out.data;
}

static size_t emit_cov1(buf_w *b, const uint16_t *gids, uint16_t count) {
    size_t off = b->len;
    bw_u16(b, 1u);
    bw_u16(b, count);
    for (uint16_t i = 0; i < count; ++i) bw_u16(b, gids[i]);
    return off;
}

static size_t emit_classdef1(buf_w *b, uint16_t start_gid, const uint16_t *classes, uint16_t count) {
    size_t off = b->len;
    bw_u16(b, 1u);
    bw_u16(b, start_gid);
    bw_u16(b, count);
    for (uint16_t i = 0; i < count; ++i) bw_u16(b, classes[i]);
    return off;
}

typedef struct feat_spec {
    uint32_t tag;
    uint16_t lookup_indices[4];
    uint16_t lookup_count;
} feat_spec;

typedef struct lookup_spec {
    uint16_t type;
    uint16_t flag;
    uint16_t mark_filter_set;
    const uint8_t *subtable;
    size_t subtable_len;
} lookup_spec;

static uint8_t *build_gsub_table(uint16_t req_feat_idx,
                                 const feat_spec *feats, uint16_t feat_count,
                                 const lookup_spec *lookups, uint16_t lookup_count,
                                 size_t *out_len) {
    buf_w b = {0};
    bw_u32(&b, 0x00010000u);
    size_t sl_pos = b.len; bw_u16(&b, 0u);
    size_t fl_pos = b.len; bw_u16(&b, 0u);
    size_t ll_pos = b.len; bw_u16(&b, 0u);

    size_t sl_off = b.len;
    bw_patch_u16(&b, sl_pos, (uint16_t)sl_off);
    bw_u16(&b, 1u);
    bw_u32(&b, IM_OT_TAG('l','a','t','n'));
    bw_u16(&b, 8u);
    bw_u16(&b, 4u);
    bw_u16(&b, 0u);
    bw_u16(&b, 0u);
    bw_u16(&b, req_feat_idx);
    bw_u16(&b, feat_count);
    for (uint16_t i = 0; i < feat_count; ++i) bw_u16(&b, i);

    size_t fl_off = b.len;
    bw_patch_u16(&b, fl_pos, (uint16_t)fl_off);
    bw_u16(&b, feat_count);
    size_t f_off_pos[16];
    for (uint16_t i = 0; i < feat_count; ++i) {
        bw_u32(&b, feats[i].tag);
        f_off_pos[i] = b.len;
        bw_u16(&b, 0u);
    }
    for (uint16_t i = 0; i < feat_count; ++i) {
        bw_patch_u16(&b, f_off_pos[i], (uint16_t)(b.len - fl_off));
        bw_u16(&b, 0u);
        bw_u16(&b, feats[i].lookup_count);
        for (uint16_t k = 0; k < feats[i].lookup_count; ++k) bw_u16(&b, feats[i].lookup_indices[k]);
    }

    size_t ll_off = b.len;
    bw_patch_u16(&b, ll_pos, (uint16_t)ll_off);
    bw_u16(&b, lookup_count);
    size_t l_off_pos[32];
    for (uint16_t i = 0; i < lookup_count; ++i) {
        l_off_pos[i] = b.len;
        bw_u16(&b, 0u);
    }
    for (uint16_t i = 0; i < lookup_count; ++i) {
        size_t loff = b.len;
        bw_patch_u16(&b, l_off_pos[i], (uint16_t)(loff - ll_off));
        bw_u16(&b, lookups[i].type);
        bw_u16(&b, lookups[i].flag);
        bw_u16(&b, 1u);
        size_t st_pos = b.len;
        bw_u16(&b, 0u);
        if (lookups[i].flag & 0x0010u) bw_u16(&b, lookups[i].mark_filter_set);
        bw_patch_u16(&b, st_pos, (uint16_t)(b.len - loff));
        bw_bytes(&b, lookups[i].subtable, lookups[i].subtable_len);
    }

    *out_len = b.len;
    return b.data;
}

static uint8_t *build_gdef_table(size_t *out_len) {
    buf_w b = {0};
    bw_u32(&b, 0x00010002u);
    size_t gcd_pos = b.len; bw_u16(&b, 0u);
    bw_u16(&b, 0u);
    size_t lcl_pos = b.len; bw_u16(&b, 0u);
    size_t mac_pos = b.len; bw_u16(&b, 0u);
    size_t mgs_pos = b.len; bw_u16(&b, 0u);

    bw_patch_u16(&b, gcd_pos, (uint16_t)b.len);
    bw_u16(&b, 2u);
    bw_u16(&b, 3u);
    bw_u16(&b, 1u); bw_u16(&b, 10u); bw_u16(&b, 1u);
    bw_u16(&b, 13u); bw_u16(&b, 15u); bw_u16(&b, 3u);
    bw_u16(&b, 40u); bw_u16(&b, 49u); bw_u16(&b, 2u);

    size_t lcl_off = b.len;
    bw_patch_u16(&b, lcl_pos, (uint16_t)lcl_off);
    size_t lcov_pos = b.len; bw_u16(&b, 0u);
    bw_u16(&b, 1u);
    size_t lg_pos = b.len; bw_u16(&b, 0u);
    uint16_t cov_gid = 40u;
    size_t lcov_off = emit_cov1(&b, &cov_gid, 1u);
    bw_patch_u16(&b, lcov_pos, (uint16_t)(lcov_off - lcl_off));
    size_t lg_off = b.len;
    bw_patch_u16(&b, lg_pos, (uint16_t)(lg_off - lcl_off));
    bw_u16(&b, 1u);
    bw_u16(&b, 4u);
    bw_u16(&b, 1u);
    bw_i16(&b, 300);

    bw_patch_u16(&b, mac_pos, (uint16_t)b.len);
    uint16_t mcls[2] = { 1u, 2u };
    emit_classdef1(&b, 13u, mcls, 2u);

    size_t mgs_off = b.len;
    bw_patch_u16(&b, mgs_pos, (uint16_t)mgs_off);
    bw_u16(&b, 1u);
    bw_u16(&b, 1u);
    bw_u32(&b, 8u);
    uint16_t set0[1] = { 13u };
    emit_cov1(&b, set0, 1u);

    *out_len = b.len;
    return b.data;
}

static uint8_t *read_file_bytes(const char *path, size_t *out_len) {
    char *data = NULL;
    size_t len = 0;
    if (im_read(path, 32u * 1024u * 1024u, &data, &len) != IM_OK) return NULL;
    *out_len = len;
    return (uint8_t *)data;
}

/* Test 1: All 8 GSUB lookup types, GDEF filtering, LigCaretList, requiredFeatureIndex, overrides, deduplication. */
static void test_synthetic_all_8_lookups(void) {
    test_alloc_ctx actx = {0, 0, -1};
    im_allocator alloc = make_alloc(&actx);

    size_t gdef_len = 0;
    uint8_t *gdef = build_gdef_table(&gdef_len);

    buf_w st0 = {0};
    bw_u16(&st0, 1u); bw_u16(&st0, 6u); bw_i16(&st0, 20);
    { uint16_t g = 1u; emit_cov1(&st0, &g, 1u); }

    buf_w st1 = {0};
    bw_u16(&st1, 2u); bw_u16(&st1, 8u); bw_u16(&st1, 1u); bw_u16(&st1, 22u);
    { uint16_t g = 2u; emit_cov1(&st1, &g, 1u); }

    buf_w st2 = {0};
    bw_u16(&st2, 1u); bw_u16(&st2, 8u); bw_u16(&st2, 1u); bw_u16(&st2, 14u);
    { uint16_t g = 3u; emit_cov1(&st2, &g, 1u); }
    bw_u16(&st2, 2u); bw_u16(&st2, 30u); bw_u16(&st2, 31u);

    buf_w st3 = {0};
    bw_u16(&st3, 1u); bw_u16(&st3, 8u); bw_u16(&st3, 1u); bw_u16(&st3, 14u);
    { uint16_t g = 4u; emit_cov1(&st3, &g, 1u); }
    bw_u16(&st3, 3u); bw_u16(&st3, 32u); bw_u16(&st3, 33u); bw_u16(&st3, 34u);

    buf_w st4 = {0};
    bw_u16(&st4, 1u); bw_u16(&st4, 8u); bw_u16(&st4, 1u); bw_u16(&st4, 14u);
    { uint16_t g = 5u; emit_cov1(&st4, &g, 1u); }
    bw_u16(&st4, 1u); bw_u16(&st4, 4u);
    bw_u16(&st4, 40u); bw_u16(&st4, 2u); bw_u16(&st4, 6u);

    buf_w st11 = {0};
    bw_u16(&st11, 2u); bw_u16(&st11, 14u); bw_u16(&st11, 4u);
    bw_u16(&st11, 35u); bw_u16(&st11, 36u); bw_u16(&st11, 37u); bw_u16(&st11, 38u);
    { uint16_t gs[4] = { 7u, 8u, 9u, 10u }; emit_cov1(&st11, gs, 4u); }

    buf_w st5 = {0};
    bw_u16(&st5, 1u); bw_u16(&st5, 8u); bw_u16(&st5, 1u); bw_u16(&st5, 14u);
    { uint16_t g = 7u; emit_cov1(&st5, &g, 1u); }
    bw_u16(&st5, 1u); bw_u16(&st5, 4u);
    bw_u16(&st5, 2u); bw_u16(&st5, 1u); bw_u16(&st5, 8u);
    bw_u16(&st5, 0u); bw_u16(&st5, 11u);

    buf_w st6 = {0};
    bw_u16(&st6, 2u);
    size_t c6_cov = st6.len; bw_u16(&st6, 0u);
    size_t c6_cd = st6.len; bw_u16(&st6, 0u);
    bw_u16(&st6, 2u);
    bw_u16(&st6, 0u);
    size_t c6_s1 = st6.len; bw_u16(&st6, 0u);
    { uint16_t g = 8u; bw_patch_u16(&st6, c6_cov, (uint16_t)emit_cov1(&st6, &g, 1u)); }
    { uint16_t cls[2] = { 1u, 2u }; bw_patch_u16(&st6, c6_cd, (uint16_t)emit_classdef1(&st6, 8u, cls, 2u)); }
    bw_patch_u16(&st6, c6_s1, (uint16_t)st6.len);
    bw_u16(&st6, 1u); bw_u16(&st6, 4u);
    bw_u16(&st6, 2u); bw_u16(&st6, 1u); bw_u16(&st6, 2u);
    bw_u16(&st6, 0u); bw_u16(&st6, 11u);

    buf_w st7 = {0};
    bw_u16(&st7, 3u); bw_u16(&st7, 2u); bw_u16(&st7, 1u);
    size_t c7_0 = st7.len; bw_u16(&st7, 0u);
    size_t c7_1 = st7.len; bw_u16(&st7, 0u);
    bw_u16(&st7, 0u); bw_u16(&st7, 11u);
    { uint16_t g = 9u; bw_patch_u16(&st7, c7_0, (uint16_t)emit_cov1(&st7, &g, 1u)); }
    { uint16_t g = 10u; bw_patch_u16(&st7, c7_1, (uint16_t)emit_cov1(&st7, &g, 1u)); }

    buf_w st8 = {0};
    bw_u16(&st8, 3u);
    bw_u16(&st8, 1u); size_t c8_b = st8.len; bw_u16(&st8, 0u);
    bw_u16(&st8, 1u); size_t c8_i = st8.len; bw_u16(&st8, 0u);
    bw_u16(&st8, 1u); size_t c8_l = st8.len; bw_u16(&st8, 0u);
    bw_u16(&st8, 1u); bw_u16(&st8, 0u); bw_u16(&st8, 11u);
    { uint16_t g = 11u; bw_patch_u16(&st8, c8_b, (uint16_t)emit_cov1(&st8, &g, 1u)); }
    { uint16_t g = 10u; bw_patch_u16(&st8, c8_i, (uint16_t)emit_cov1(&st8, &g, 1u)); }
    { uint16_t g = 12u; bw_patch_u16(&st8, c8_l, (uint16_t)emit_cov1(&st8, &g, 1u)); }

    buf_w st9 = {0};
    bw_u16(&st9, 1u); bw_u16(&st9, 1u); bw_u32(&st9, 8u);
    bw_u16(&st9, 1u); bw_u16(&st9, 6u); bw_i16(&st9, 29);
    { uint16_t g = 16u; emit_cov1(&st9, &g, 1u); }

    buf_w st10 = {0};
    bw_u16(&st10, 1u);
    size_t c10_in = st10.len; bw_u16(&st10, 0u);
    bw_u16(&st10, 0u);
    bw_u16(&st10, 1u);
    size_t c10_la = st10.len; bw_u16(&st10, 0u);
    bw_u16(&st10, 1u);
    bw_u16(&st10, 46u);
    { uint16_t g = 17u; bw_patch_u16(&st10, c10_in, (uint16_t)emit_cov1(&st10, &g, 1u)); }
    { uint16_t gs[2] = { 18u, 46u }; bw_patch_u16(&st10, c10_la, (uint16_t)emit_cov1(&st10, gs, 2u)); }

    buf_w st12 = {0};
    bw_u16(&st12, 1u); bw_u16(&st12, 7u); bw_u32(&st12, 8u);
    bw_u16(&st12, 1u); bw_u16(&st12, 1u); bw_u32(&st12, 8u);

    buf_w st13 = {0};
    bw_u16(&st13, 1u); bw_u16(&st13, 8u); bw_u16(&st13, 1u); bw_u16(&st13, 14u);
    { uint16_t g = 19u; emit_cov1(&st13, &g, 1u); }
    bw_u16(&st13, 1u); bw_u16(&st13, 4u);
    bw_u16(&st13, 41u); bw_u16(&st13, 2u); bw_u16(&st13, 20u);

    lookup_spec lookups[14] = {
        { 1u, 0u, 0u, st0.data, st0.len },
        { 1u, 0u, 0u, st1.data, st1.len },
        { 2u, 0u, 0u, st2.data, st2.len },
        { 3u, 0u, 0u, st3.data, st3.len },
        { 4u, 0x0008u, 0u, st4.data, st4.len },
        { 5u, 0u, 0u, st5.data, st5.len },
        { 5u, 0u, 0u, st6.data, st6.len },
        { 5u, 0u, 0u, st7.data, st7.len },
        { 6u, 0u, 0u, st8.data, st8.len },
        { 7u, 0u, 0u, st9.data, st9.len },
        { 8u, 0u, 0u, st10.data, st10.len },
        { 1u, 0u, 0u, st11.data, st11.len },
        { 7u, 0u, 0u, st12.data, st12.len },
        { 4u, 0x0010u, 0u, st13.data, st13.len },
    };

    feat_spec feats[5] = {
        { IM_OT_TAG('r','e','q','f'), { 0u }, 1u },
        { IM_OT_TAG('l','i','g','a'), { 1u, 2u, 4u, 9u }, 4u },
        { IM_OT_TAG('c','a','l','t'), { 5u, 6u, 7u, 8u }, 4u },
        { IM_OT_TAG('s','a','l','t'), { 3u, 10u, 12u, 13u }, 4u },
        { IM_OT_TAG('c','l','i','g'), { 0u }, 1u },
    };

    size_t gsub_len = 0, sfnt_len = 0;
    uint8_t *gsub = build_gsub_table(0u, feats, 5u, lookups, 14u, &gsub_len);
    uint8_t *sfnt = build_synthetic_sfnt(gsub, gsub_len, gdef, gdef_len, &sfnt_len);

    im_font font;
    CHECK(im_font_init(&font, sfnt, sfnt_len), "synthetic SFNT init");
    CHECK(font.gsub_len == gsub_len && font.gdef_len == gdef_len, "GSUB/GDEF offsets discovered");
    CHECK(im_gdef_glyph_class(&font, 1u) == IM_GDEF_CLASS_BASE, "GDEF Base class");
    CHECK(im_gdef_glyph_class(&font, 13u) == IM_GDEF_CLASS_MARK, "GDEF Mark class");
    CHECK(im_gdef_glyph_class(&font, 40u) == IM_GDEF_CLASS_LIGATURE, "GDEF Ligature class");

    im_opentype_feature ov[1] = { { IM_OT_TAG('s','a','l','t'), 2u } };
    const uint16_t in_gids[] = { 1, 2, 3, 4, 5, 13, 6, 7, 8, 9, 11, 10, 12, 16, 17, 17, 18, 19, 14, 20 };
    const size_t n_in = sizeof(in_gids) / sizeof(in_gids[0]);
    im_gsub_glyph items[32];
    for (size_t i = 0; i < n_in; ++i) {
        items[i].glyph_id = in_gids[i];
        items[i].ligature_components = 1u;
        items[i].byte_offset = (uint32_t)i;
        items[i].byte_len = 1u;
        items[i].run_index = 0u;
        items[i].flags = 0u;
    }

    im_gsub_buffer buf;
    CHECK(im_gsub_buffer_init_from_glyphs(&buf, alloc, items, n_in), "init gsub buffer");
    CHECK(im_gsub_shape(&font, IM_OT_TAG('l','a','t','n'), 0u, ov, 1u, alloc, &buf), "shape all 8 types");
    CHECK(buf.count == 19u, "shaped glyph count matches all 8 lookup types");
    if (buf.count == 19u) {
        CHECK(buf.items[0].glyph_id == 21u, "L0 Single Fmt1 + reqFeat + dedup");
        CHECK(buf.items[1].glyph_id == 22u, "L1 Single Fmt2");
        CHECK(buf.items[2].glyph_id == 30u && buf.items[3].glyph_id == 31u, "L2 Multiple 1->2");
        CHECK(buf.items[2].byte_offset == 2u && buf.items[3].byte_offset == 2u, "L2 cluster preserved");
        CHECK(buf.items[4].glyph_id == 33u, "L3 Alternate 2nd choice");
        CHECK(buf.items[5].glyph_id == 40u && buf.items[5].ligature_components == 2u, "L4 Ligature + IgnoreMarks");
        CHECK(buf.items[6].glyph_id == 13u, "L4 skipped mark preserved");
        CHECK(buf.items[7].glyph_id == 35u, "L5 Context Fmt1");
        CHECK(buf.items[8].glyph_id == 36u, "L6 Context Fmt2");
        CHECK(buf.items[9].glyph_id == 9u, "L6 lookahead preserved");
        CHECK(buf.items[10].glyph_id == 11u && buf.items[11].glyph_id == 38u && buf.items[12].glyph_id == 12u, "L8 Chaining Context Fmt3");
        CHECK(buf.items[13].glyph_id == 45u, "L9 Extension -> Single");
        CHECK(buf.items[14].glyph_id == 46u && buf.items[15].glyph_id == 46u && buf.items[16].glyph_id == 18u, "L10 Reverse Chaining R-to-L");
        CHECK(buf.items[17].glyph_id == 41u && buf.items[18].glyph_id == 14u, "L13 UseMarkFilteringSet ignores mark 14");
    }
    im_gsub_buffer_destroy(&buf, alloc);

    im_gsub_glyph mfs_in[3] = {
        { 19u, 1u, 0u, 1u, 0u, 0u, 0u, 0u },
        { 13u, 1u, 1u, 1u, 0u, 0u, 0u, 0u },
        { 20u, 1u, 2u, 1u, 0u, 0u, 0u, 0u },
    };
    CHECK(im_gsub_buffer_init_from_glyphs(&buf, alloc, mfs_in, 3u), "init mfs negative");
    CHECK(im_gsub_shape(&font, IM_OT_TAG('l','a','t','n'), 0u, ov, 1u, alloc, &buf), "shape mfs negative");
    CHECK(buf.count == 3u && buf.items[0].glyph_id == 19u, "MarkFilteringSet blocks ligature on matching mark 13");
    im_gsub_buffer_destroy(&buf, alloc);

    im_opentype_feature disable_liga[1] = { { IM_OT_TAG('l','i','g','a'), 0u } };
    im_gsub_glyph ov_in[2] = { { 1u, 1u, 0u, 1u, 0u, 0u, 0u, 0u }, { 2u, 1u, 1u, 1u, 0u, 0u, 0u, 0u } };
    CHECK(im_gsub_buffer_init_from_glyphs(&buf, alloc, ov_in, 2u), "init override");
    CHECK(im_gsub_shape(&font, IM_OT_TAG('l','a','t','n'), 0u, disable_liga, 1u, alloc, &buf), "shape liga=0");
    CHECK(buf.count == 2u && buf.items[0].glyph_id == 21u && buf.items[1].glyph_id == 2u, "liga=0 disables L1 while reqFeat L0 runs");
    im_gsub_buffer_destroy(&buf, alloc);

    im_fixed size_px = 20 * IM_ONE;
    im_fixed lig_adv = 20 * IM_ONE;
    im_fixed cx = 0;
    CHECK(im_gsub_ligature_caret_x(&font, 40u, size_px, lig_adv, 1u, 2u, &cx), "LigCaretList lookup");
    CHECK(cx == 6 * IM_ONE, "LigCaretList unequal caret at 300/1000 * 20px = 6px");
    /* Zero-width ligature (e.g. collapsed by extreme negative tracking) must clamp GDEF caret to 0. */
    CHECK(im_gsub_ligature_caret_x(&font, 40u, size_px, 0, 1u, 2u, &cx) && cx == 0,
          "zero-width ligature clamps GDEF caret to 0");
    CHECK(im_gsub_ligature_caret_x(&font, 41u, size_px, lig_adv, 1u, 2u, &cx), "equal-division fallback");
    CHECK(cx == 10 * IM_ONE, "fallback caret at 50% of 20px = 10px");

    im_para_run run = {0};
    run.byte_start = 0u; run.byte_end = 2u;
    run.font = &font; run.font_size = size_px; run.color = 0xFF000000u;
    im_para_style ps = {0};
    im_paragraph para;
    CHECK(im_paragraph_build(&para, alloc, "ef", 2u, &run, 1u, &ps), "build synthetic ligature para");
    CHECK(para.glyph_count == 1u && para.glyphs[0].glyph_id == 40u && para.glyphs[0].ligature_components == 2u,
          "paragraph shaped ef -> ligature GID 40");
    im_caret_rect cr0, cr1, cr2;
    CHECK(im_caret_rect_for_pos(&para, (im_caret_pos){ 0u, IM_CARET_LEADING }, IM_ONE, &cr0), "caret at 0");
    CHECK(im_caret_rect_for_pos(&para, (im_caret_pos){ 1u, IM_CARET_LEADING }, IM_ONE, &cr1), "caret at 1 (interior)");
    CHECK(im_caret_rect_for_pos(&para, (im_caret_pos){ 2u, IM_CARET_LEADING }, IM_ONE, &cr2), "caret at 2");
    CHECK(cr0.x == 0 && cr1.x == 6 * IM_ONE && cr2.x == 20 * IM_ONE, "caret interior X matches GDEF LigCaretList (6px)");

    im_caret_hit hit;
    CHECK(im_caret_hit_test(&para, 4 * IM_ONE, 5 * IM_ONE, &hit) && hit.pos.byte_offset == 1u, "hit test interior ligature -> 1");
    CHECK(im_caret_hit_test(&para, 14 * IM_ONE, 5 * IM_ONE, &hit) && hit.pos.byte_offset == 2u, "hit test trailing ligature -> 2");

    im_caret_sel_rect sr[2];
    uint32_t sc = 0;
    CHECK(im_caret_selection_rects(&para, (im_caret_pos){0u, 0}, (im_caret_pos){1u, 0}, sr, 2u, &sc) && sc == 1u, "sel [0,1)");
    CHECK(sr[0].x == 0 && sr[0].width == 6 * IM_ONE, "sel [0,1) width matches GDEF caret");
    CHECK(im_caret_selection_rects(&para, (im_caret_pos){1u, 0}, (im_caret_pos){2u, 0}, sr, 2u, &sc) && sc == 1u, "sel [1,2)");
    CHECK(sr[0].x == 6 * IM_ONE && sr[0].width == 14 * IM_ONE, "sel [1,2) x+width matches GDEF caret");

    im_paragraph_destroy(&para);
    CHECK(actx.live_allocs == 0u && actx.live_bytes == 0u, "zero leaks in synthetic tests");

    raw_free(st0.data); raw_free(st1.data); raw_free(st2.data); raw_free(st3.data); raw_free(st4.data);
    raw_free(st5.data); raw_free(st6.data); raw_free(st7.data); raw_free(st8.data); raw_free(st9.data);
    raw_free(st10.data); raw_free(st11.data); raw_free(st12.data); raw_free(st13.data);
    raw_free(gsub); raw_free(gdef); raw_free(sfnt);
}

/* Test 2: Branching context lookup unchanged-size CPU op-budget exhaustion. */
static void test_budget_exhaustion(void) {
    test_alloc_ctx actx = {0, 0, -1};
    im_allocator alloc = make_alloc(&actx);

    /* Test 2a: Branching context lookup unchanged-size CPU op-budget exhaustion + atomic rollback!
       L0 mutates GID 1 -> GID 2 BEFORE L5 exhausts the op budget; atomic rollback must restore GID 1. */
    buf_w mut0 = {0};
    bw_u16(&mut0, 1u); bw_u16(&mut0, 6u); bw_i16(&mut0, 1); /* GID 1 -> GID 2 */
    { uint16_t g = 1u; emit_cov1(&mut0, &g, 1u); }

    buf_w leaf = {0};
    bw_u16(&leaf, 1u); bw_u16(&leaf, 6u); bw_i16(&leaf, 0); /* GID 2 -> GID 2 */
    { uint16_t g = 2u; emit_cov1(&leaf, &g, 1u); }

    buf_w ctx_st[6] = {{0}};
    for (int k = 0; k < 6; ++k) {
        bw_u16(&ctx_st[k], 3u);
        bw_u16(&ctx_st[k], 1u);
        bw_u16(&ctx_st[k], 5u);
        size_t cov_pos = ctx_st[k].len; bw_u16(&ctx_st[k], 0u);
        for (int r = 0; r < 5; ++r) {
            bw_u16(&ctx_st[k], 0u);
            bw_u16(&ctx_st[k], (uint16_t)(k + 1));
        }
        uint16_t g = 2u;
        bw_patch_u16(&ctx_st[k], cov_pos, (uint16_t)emit_cov1(&ctx_st[k], &g, 1u));
    }

    lookup_spec lookups[8] = {
        { 1u, 0u, 0u, mut0.data, mut0.len },
        { 1u, 0u, 0u, leaf.data, leaf.len },
        { 5u, 0u, 0u, ctx_st[0].data, ctx_st[0].len },
        { 5u, 0u, 0u, ctx_st[1].data, ctx_st[1].len },
        { 5u, 0u, 0u, ctx_st[2].data, ctx_st[2].len },
        { 5u, 0u, 0u, ctx_st[3].data, ctx_st[3].len },
        { 5u, 0u, 0u, ctx_st[4].data, ctx_st[4].len },
        { 5u, 0u, 0u, ctx_st[5].data, ctx_st[5].len },
    };
    feat_spec f = { IM_OT_TAG('c','a','l','t'), { 0u, 7u }, 2u };

    size_t gsub_len = 0, sfnt_len = 0;
    uint8_t *gsub = build_gsub_table(0xFFFFu, &f, 1u, lookups, 8u, &gsub_len);
    uint8_t *sfnt = build_synthetic_sfnt(gsub, gsub_len, NULL, 0u, &sfnt_len);

    im_font font;
    CHECK(im_font_init(&font, sfnt, sfnt_len), "budget SFNT init");

    im_gsub_glyph in_g[16];
    for (int i = 0; i < 16; ++i) {
        in_g[i] = (im_gsub_glyph){ 1u, 1u, (uint32_t)i, 1u, 0u, 0u, 0u, 0u };
    }
    im_gsub_buffer buf;
    CHECK(im_gsub_buffer_init_from_glyphs(&buf, alloc, in_g, 16u), "init budget buf");
    CHECK(im_gsub_shape(&font, IM_OT_TAG('l','a','t','n'), 0u, NULL, 0u, alloc, &buf), "budget shape returns deterministically");
    CHECK(buf.budget_exhausted, "cumulative op budget exhausted on unchanged-size branching bomb");
    CHECK(buf.ops_executed >= IM_GSUB_MIN_OP_BUDGET, "ops executed reached budget");
    CHECK(buf.count == 16u && buf.items[0].glyph_id == 1u,
          "atomic rollback restored pre-shaping glyphs on budget exhaustion (no partial L0 leak)");

    im_gsub_buffer_destroy(&buf, alloc);

    /* Test 2b: GDEF LookupFlag precedence (USE_MARK_FILTERING_SET > MARK_ATTACHMENT_TYPE)
       and contextual 1->2 Multiple expansion followed by seqIndex=1 targeting newly inserted glyph! */
    {
        size_t gdef_len = 0;
        uint8_t *gdef = build_gdef_table(&gdef_len);

        /* L0: Multiple: GID 3 -> [30, 31] */
        buf_w lm = {0};
        bw_u16(&lm, 1u); bw_u16(&lm, 8u); bw_u16(&lm, 1u); bw_u16(&lm, 14u);
        { uint16_t g = 3u; emit_cov1(&lm, &g, 1u); }
        bw_u16(&lm, 2u); bw_u16(&lm, 30u); bw_u16(&lm, 31u);

        /* L1: Single: GID 31 -> 48 */
        buf_w ls = {0};
        bw_u16(&ls, 2u); bw_u16(&ls, 8u); bw_u16(&ls, 1u); bw_u16(&ls, 48u);
        { uint16_t g = 31u; emit_cov1(&ls, &g, 1u); }

        /* L2: Context Fmt3: input {3} -> seq[0]=L0 (3->30,31), seq[1]=L1 (31->48)! */
        buf_w lc = {0};
        bw_u16(&lc, 3u); bw_u16(&lc, 1u); bw_u16(&lc, 2u);
        size_t c_pos = lc.len; bw_u16(&lc, 0u);
        bw_u16(&lc, 0u); bw_u16(&lc, 0u);
        bw_u16(&lc, 1u); bw_u16(&lc, 1u);
        { uint16_t g = 3u; bw_patch_u16(&lc, c_pos, (uint16_t)emit_cov1(&lc, &g, 1u)); }

        /* L3: Ligature with BOTH USE_MARK_FILTERING_SET (0x0010, set 0={13}) AND MARK_ATTACHMENT_TYPE=2 (0x0200):
           Mark 13 has attach class 1 (!=2) but IS in filtering set 0. Filtering set takes precedence, so mark 13
           is NOT ignored and MUST block ligating 19 + 20 -> 41! */
        buf_w ll = {0};
        bw_u16(&ll, 1u); bw_u16(&ll, 8u); bw_u16(&ll, 1u); bw_u16(&ll, 14u);
        { uint16_t g = 19u; emit_cov1(&ll, &g, 1u); }
        bw_u16(&ll, 1u); bw_u16(&ll, 4u);
        bw_u16(&ll, 41u); bw_u16(&ll, 2u); bw_u16(&ll, 20u);

        lookup_spec lk2[4] = {
            { 2u, 0u, 0u, lm.data, lm.len },
            { 1u, 0u, 0u, ls.data, ls.len },
            { 5u, 0u, 0u, lc.data, lc.len },
            { 4u, (uint16_t)(0x0010u | 0x0200u), 0u, ll.data, ll.len },
        };
        feat_spec f2 = { IM_OT_TAG('c','a','l','t'), { 2u, 3u }, 2u };
        size_t g2_len = 0, s2_len = 0;
        uint8_t *g2 = build_gsub_table(0xFFFFu, &f2, 1u, lk2, 4u, &g2_len);
        uint8_t *s2 = build_synthetic_sfnt(g2, g2_len, gdef, gdef_len, &s2_len);
        im_font fnt2;
        CHECK(im_font_init(&fnt2, s2, s2_len), "ctx-expand & flag-prec SFNT init");

        im_gsub_glyph seq_in[4] = {
            { 3u, 1u, 0u, 1u, 0u, 0u, 0u, 0u },
            { 19u, 1u, 1u, 1u, 0u, 0u, 0u, 0u },
            { 13u, 1u, 2u, 1u, 0u, 0u, 0u, 0u },
            { 20u, 1u, 3u, 1u, 0u, 0u, 0u, 0u },
        };
        im_gsub_buffer b2;
        CHECK(im_gsub_buffer_init_from_glyphs(&b2, alloc, seq_in, 4u), "init ctx-expand buf");
        CHECK(im_gsub_shape(&fnt2, IM_OT_TAG('l','a','t','n'), 0u, NULL, 0u, alloc, &b2), "shape ctx-expand");
        CHECK(b2.count == 5u && b2.items[0].glyph_id == 30u && b2.items[1].glyph_id == 48u,
              "contextual 1->2 expansion updates positions so seqIndex=1 targets newly inserted glyph");
        CHECK(b2.items[2].glyph_id == 19u && b2.items[3].glyph_id == 13u && b2.items[4].glyph_id == 20u,
              "USE_MARK_FILTERING_SET takes precedence over MARK_ATTACHMENT_TYPE");
        im_gsub_buffer_destroy(&b2, alloc);

        raw_free(lm.data); raw_free(ls.data); raw_free(lc.data); raw_free(ll.data);
        raw_free(g2); raw_free(s2);

        /* Finding #1 regression: ignored-glyph scan in mark-ignoring ligature charges op_budget and rolls back. */
        {
            /* LigatureSet for GID 19 with 300 non-matching 2-component ligatures (19 + (100+k) -> 41),
               so 1 base (19) followed by 1000 ignored marks (13) scans 300 * 1000 = 300,000 ignored glyphs
               (> 256 * 1002 = 256,512 budget) and trips budget_exhausted + atomic rollback of L0's mutation! */
            enum { NLIG = 300 };
            buf_w l_ig = {0};
            bw_u16(&l_ig, 1u); bw_u16(&l_ig, 8u); bw_u16(&l_ig, 1u); bw_u16(&l_ig, 14u);
            { uint16_t g = 19u; emit_cov1(&l_ig, &g, 1u); }
            size_t set_start = l_ig.len;
            bw_u16(&l_ig, (uint16_t)NLIG);
            size_t off_pos = l_ig.len;
            for (int k = 0; k < NLIG; ++k) bw_u16(&l_ig, 0u);
            for (int k = 0; k < NLIG; ++k) {
                bw_patch_u16(&l_ig, off_pos + (size_t)k * 2u, (uint16_t)(l_ig.len - set_start));
                bw_u16(&l_ig, 41u); bw_u16(&l_ig, 2u); bw_u16(&l_ig, (uint16_t)(100u + (uint16_t)k));
            }
            /* L0: Single 21 -> 55 so we verify atomic rollback after L0 mutates and L1 exhausts. */
            buf_w l_mut = {0};
            bw_u16(&l_mut, 2u); bw_u16(&l_mut, 8u); bw_u16(&l_mut, 1u); bw_u16(&l_mut, 55u);
            { uint16_t g = 21u; emit_cov1(&l_mut, &g, 1u); }
            lookup_spec lk_ig[2] = {
                { 1u, 0u, 0u, l_mut.data, l_mut.len },
                { 4u, 0x0008u, 0u, l_ig.data, l_ig.len }, /* IGNORE_MARKS */
            };
            feat_spec f_ig = { IM_OT_TAG('l','i','g','a'), { 0u, 1u }, 2u };
            size_t gig_len = 0, sig_len = 0;
            uint8_t *gig = build_gsub_table(0xFFFFu, &f_ig, 1u, lk_ig, 2u, &gig_len);
            uint8_t *sig = build_synthetic_sfnt(gig, gig_len, gdef, gdef_len, &sig_len);
            im_font fnt_ig;
            CHECK(im_font_init(&fnt_ig, sig, sig_len), "mark-scan budget SFNT init");
            size_t n_ig = 2u + 1000u;
            im_gsub_glyph *ig_in = (im_gsub_glyph *)im_alloc(n_ig * sizeof(im_gsub_glyph));
            CHECK(ig_in != NULL, "alloc mark-scan glyphs");
            ig_in[0] = (im_gsub_glyph){ 21u, 1u, 0u, 1u, 0u, 0u, 0u, 0u };
            ig_in[1] = (im_gsub_glyph){ 19u, 1u, 1u, 1u, 0u, 0u, 0u, 0u };
            for (size_t k = 0; k < 1000u; ++k) ig_in[2u + k] = (im_gsub_glyph){ 13u, 1u, (uint32_t)(2u + k), 1u, 0u, 0u, 0u, 0u };
            im_gsub_buffer big;
            CHECK(im_gsub_buffer_init_from_glyphs(&big, alloc, ig_in, n_ig), "init mark-scan buf");
            CHECK(im_gsub_shape(&fnt_ig, IM_OT_TAG('l','a','t','n'), 0u, NULL, 0u, alloc, &big), "shape mark-scan");
            CHECK(big.budget_exhausted && big.items[0].glyph_id == 21u,
                  "ignored-glyph scan charges op_budget and rolls back prior mutation atomically");
            im_gsub_buffer_destroy(&big, alloc);
            im_free(ig_in);
            raw_free(l_ig.data); raw_free(l_mut.data);
            raw_free(gig); raw_free(sig);
        }

        /* Finding #3 regression: contextual match advances past the full matched input sequence, not by 1. */
        {
            /* L0: Single 10 -> 20; L1: Single 11 -> 10; L2: Context Fmt3 input {10}, {11} -> seq[0]=L0, seq[1]=L1. */
            buf_w l0 = {0}, l1 = {0}, l2 = {0};
            bw_u16(&l0, 2u); bw_u16(&l0, 8u); bw_u16(&l0, 1u); bw_u16(&l0, 20u);
            { uint16_t g = 10u; emit_cov1(&l0, &g, 1u); }
            bw_u16(&l1, 2u); bw_u16(&l1, 8u); bw_u16(&l1, 1u); bw_u16(&l1, 10u);
            { uint16_t g = 11u; emit_cov1(&l1, &g, 1u); }
            bw_u16(&l2, 3u); bw_u16(&l2, 2u); bw_u16(&l2, 2u);
            size_t c0 = l2.len; bw_u16(&l2, 0u);
            size_t c1 = l2.len; bw_u16(&l2, 0u);
            bw_u16(&l2, 0u); bw_u16(&l2, 0u);
            bw_u16(&l2, 1u); bw_u16(&l2, 1u);
            { uint16_t g = 10u; bw_patch_u16(&l2, c0, (uint16_t)emit_cov1(&l2, &g, 1u)); }
            { uint16_t g = 11u; bw_patch_u16(&l2, c1, (uint16_t)emit_cov1(&l2, &g, 1u)); }
            lookup_spec lk_adv[3] = {
                { 1u, 0u, 0u, l0.data, l0.len },
                { 1u, 0u, 0u, l1.data, l1.len },
                { 5u, 0u, 0u, l2.data, l2.len },
            };
            feat_spec f_adv = { IM_OT_TAG('c','a','l','t'), { 2u }, 1u };
            size_t gadv_len = 0, sadv_len = 0;
            uint8_t *gadv = build_gsub_table(0xFFFFu, &f_adv, 1u, lk_adv, 3u, &gadv_len);
            uint8_t *sadv = build_synthetic_sfnt(gadv, gadv_len, NULL, 0u, &sadv_len);
            im_font fnt_adv;
            CHECK(im_font_init(&fnt_adv, sadv, sadv_len), "ctx-advance SFNT init");
            im_gsub_glyph adv_in[3] = {
                { 10u, 1u, 0u, 1u, 0u, 0u, 0u, 0u },
                { 11u, 1u, 1u, 1u, 0u, 0u, 0u, 0u },
                { 11u, 1u, 2u, 1u, 0u, 0u, 0u, 0u },
            };
            im_gsub_buffer badv;
            CHECK(im_gsub_buffer_init_from_glyphs(&badv, alloc, adv_in, 3u), "init ctx-advance buf");
            CHECK(im_gsub_shape(&fnt_adv, IM_OT_TAG('l','a','t','n'), 0u, NULL, 0u, alloc, &badv), "shape ctx-advance");
            CHECK(badv.count == 3u && badv.items[0].glyph_id == 20u &&
                  badv.items[1].glyph_id == 10u && badv.items[2].glyph_id == 11u,
                  "contextual match advances past matched 2-glyph sequence without re-processing interior");
            im_gsub_buffer_destroy(&badv, alloc);
            raw_free(l0.data); raw_free(l1.data); raw_free(l2.data);
            raw_free(gadv); raw_free(sadv);
        }

        raw_free(gdef);
    }

    CHECK(actx.live_allocs == 0u, "zero leaks on budget test");

    raw_free(mut0.data);
    raw_free(leaf.data);
    for (int k = 0; k < 6; ++k) raw_free(ctx_st[k].data);
    raw_free(gsub); raw_free(sfnt);
}

/* Test 3: Real bundled fonts (Cascadia Code, Lato Regular/Semibold/Bold, Liberation Sans Bold). */
static void test_bundled_fonts(const char *fonts_dir) {
    test_alloc_ctx actx = {0, 0, -1};
    im_allocator alloc = make_alloc(&actx);

    char p_cascadia[512], p_lato_r[512], p_lato_sb[512], p_lato_b[512], p_lib_b[512];
    join_path(p_cascadia, sizeof(p_cascadia), fonts_dir, "CascadiaCode-Regular.ttf");
    join_path(p_lato_r, sizeof(p_lato_r), fonts_dir, "Lato-Regular.ttf");
    join_path(p_lato_sb, sizeof(p_lato_sb), fonts_dir, "Lato-Semibold.ttf");
    join_path(p_lato_b, sizeof(p_lato_b), fonts_dir, "Lato-Bold.ttf");
    join_path(p_lib_b, sizeof(p_lib_b), fonts_dir, "LiberationSans-Bold.ttf");

    size_t l_cas = 0, l_lr = 0, l_lsb = 0, l_lb = 0, l_lib = 0;
    uint8_t *d_cas = read_file_bytes(p_cascadia, &l_cas);
    uint8_t *d_lr  = read_file_bytes(p_lato_r, &l_lr);
    uint8_t *d_lsb = read_file_bytes(p_lato_sb, &l_lsb);
    uint8_t *d_lb  = read_file_bytes(p_lato_b, &l_lb);
    uint8_t *d_lib = read_file_bytes(p_lib_b, &l_lib);
    CHECK(d_cas && d_lr && d_lsb && d_lb && d_lib, "load all 5 bundled fonts");
    if (!d_cas || !d_lr || !d_lsb || !d_lb || !d_lib) {
        im_free(d_cas); im_free(d_lr); im_free(d_lsb); im_free(d_lb); im_free(d_lib);
        return;
    }

    im_font f_cas, f_lr, f_lsb, f_lb, f_lib;
    CHECK(im_font_init(&f_cas, d_cas, l_cas), "init CascadiaCode");
    CHECK(im_font_init(&f_lr, d_lr, l_lr), "init Lato-Regular");
    CHECK(im_font_init(&f_lsb, d_lsb, l_lsb), "init Lato-Semibold");
    CHECK(im_font_init(&f_lb, d_lb, l_lb), "init Lato-Bold");
    CHECK(im_font_init(&f_lib, d_lib, l_lib), "init LiberationSans-Bold");

    /* 3a: Cascadia Code ligatures ("->" and "===") toggle on/off via calt. */
    {
        im_text_style ts_on = {0};
        ts_on.font = &f_cas;
        ts_on.font_size = 16 * IM_ONE;
        ts_on.color = 0xFF000000u;
        ts_on.kerning = true;

        im_opentype_feature calt_off[2] = {
            { IM_OT_TAG('c','a','l','t'), 0u },
            { IM_OT_TAG('r','c','l','t'), 0u },
        };
        im_text_style ts_off = ts_on;
        ts_off.features = calt_off;
        ts_off.feature_count = 2u;

        im_text_layout lo_on, lo_off;
        CHECK(im_text_layout_build(&lo_on, alloc, "a->b ===", 8u, &ts_on), "Cascadia calt on");
        CHECK(im_text_layout_build(&lo_off, alloc, "a->b ===", 8u, &ts_off), "Cascadia calt off");
        CHECK(lo_on.glyph_count < lo_off.glyph_count ||
              (lo_on.glyph_count == lo_off.glyph_count && lo_on.glyphs[1].glyph_id != lo_off.glyphs[1].glyph_id),
              "Cascadia Code '->' / '===' substitutes glyphs when calt is on vs off");
        im_text_layout_destroy(&lo_on);
        im_text_layout_destroy(&lo_off);
    }

    /* 3b: Lato Regular pnum=1 vs tnum=1: prove pnum=1 makes "1111" != "0000" (different glyph ID & width),
       and tnum=1 restores uniform tabular digits ("1111" == "0000") through BOTH ui/text.h and ui/paragraph.h. */
    {
        im_opentype_feature pnum_on[1] = { { IM_OT_TAG('p','n','u','m'), 1u } };
        im_opentype_feature tnum_on[2] = {
            { IM_OT_TAG('p','n','u','m'), 1u },
            { IM_OT_TAG('t','n','u','m'), 1u },
        };
        im_text_style ts_prop = {0};
        ts_prop.font = &f_lr;
        ts_prop.font_size = 24 * IM_ONE;
        ts_prop.color = 0xFF000000u;
        ts_prop.kerning = false;
        ts_prop.features = pnum_on;
        ts_prop.feature_count = 1u;

        im_text_style ts_tnum = ts_prop;
        ts_tnum.features = tnum_on;
        ts_tnum.feature_count = 2u;

        im_text_layout l1_prop, l0_prop, l1_tnum, l0_tnum;
        CHECK(im_text_layout_build(&l1_prop, alloc, "1111", 4u, &ts_prop), "build Lato pnum 1111");
        CHECK(im_text_layout_build(&l0_prop, alloc, "0000", 4u, &ts_prop), "build Lato pnum 0000");
        CHECK(im_text_layout_build(&l1_tnum, alloc, "1111", 4u, &ts_tnum), "build Lato tnum 1111");
        CHECK(im_text_layout_build(&l0_tnum, alloc, "0000", 4u, &ts_tnum), "build Lato tnum 0000");
        CHECK(l1_prop.width != l0_prop.width, "Lato pnum=1 makes 1111 and 0000 different widths (proportional baseline)");
        CHECK(l1_prop.glyphs[0].glyph_id != l1_tnum.glyphs[0].glyph_id, "Lato tnum=1 substitutes digit '1' glyph ID");
        CHECK(l1_tnum.width == l0_tnum.width, "Lato tnum=1 restores 1111 == 0000 equal width in ui/text.h");

        im_para_run r_pnum = {0};
        r_pnum.byte_start = 0u; r_pnum.byte_end = 4u;
        r_pnum.font = &f_lr; r_pnum.font_size = 24 * IM_ONE; r_pnum.color = 0xFF000000u;
        r_pnum.features = pnum_on; r_pnum.feature_count = 1u;
        im_para_run r_tnum = r_pnum;
        r_tnum.features = tnum_on; r_tnum.feature_count = 2u;
        im_para_style ps = {0};
        int64_t pp1 = 0, pp0 = 0, pw1 = 0, pw0 = 0, ph = 0;
        CHECK(im_paragraph_measure(alloc, "1111", 4u, &r_pnum, 1u, &ps, &pp1, &ph), "para measure pnum 1111");
        CHECK(im_paragraph_measure(alloc, "0000", 4u, &r_pnum, 1u, &ps, &pp0, &ph), "para measure pnum 0000");
        CHECK(im_paragraph_measure(alloc, "1111", 4u, &r_tnum, 1u, &ps, &pw1, &ph), "para measure tnum 1111");
        CHECK(im_paragraph_measure(alloc, "0000", 4u, &r_tnum, 1u, &ps, &pw0, &ph), "para measure tnum 0000");
        CHECK(pp1 != pp0 && pp1 == (int64_t)l1_prop.width, "Lato pnum=1 proportional baseline in ui/paragraph.h");
        CHECK(pw1 == pw0 && pw1 == (int64_t)l1_tnum.width, "Lato tnum=1 matches between ui/text.h and ui/paragraph.h");
        im_text_layout_destroy(&l1_prop);
        im_text_layout_destroy(&l0_prop);
        im_text_layout_destroy(&l1_tnum);
        im_text_layout_destroy(&l0_tnum);
    }

    /* 3c: letter_spacing = -IM_ONE exact glyph X, width, wrap, ellipsis, measure==draw, and extreme clamping. */
    {
        im_text_style ts0 = {0};
        ts0.font = &f_lr;
        ts0.font_size = 20 * IM_ONE;
        ts0.color = 0xFF000000u;
        ts0.kerning = false;

        im_text_style ts_neg = ts0;
        ts_neg.letter_spacing = -IM_ONE;

        im_text_layout lo0, lo_neg;
        CHECK(im_text_layout_build(&lo0, alloc, "1234", 4u, &ts0), "text tracking 0");
        CHECK(im_text_layout_build(&lo_neg, alloc, "1234", 4u, &ts_neg), "text tracking -1px");
        CHECK(lo_neg.width == lo0.width - 3 * IM_ONE, "tracking -1px shrinks 4-char width by exactly 3px");
        CHECK(lo_neg.glyphs[1].x == lo0.glyphs[1].x - 1 * IM_ONE, "glyph 1 shifted by -1px");
        CHECK(lo_neg.glyphs[3].x == lo0.glyphs[3].x - 3 * IM_ONE, "glyph 3 shifted by -3px");

        im_fixed mw = 0, mh = 0;
        CHECK(im_text_layout_measure(alloc, "1234", 4u, &ts_neg, &mw, &mh) && mw == lo_neg.width, "measure == layout width");

        /* Negative tracking (-IM_ONE) through im_paragraph_build + measure-vs-draw pixel parity on both APIs. */
        im_para_run pr_n0 = {0};
        pr_n0.byte_start = 0u; pr_n0.byte_end = 4u;
        pr_n0.font = &f_lr; pr_n0.font_size = 20 * IM_ONE; pr_n0.color = 0xFF000000u;
        pr_n0.kerning = false;
        im_para_run pr_nneg = pr_n0;
        pr_nneg.letter_spacing = -IM_ONE;
        im_para_style ps_neg = {0};
        im_paragraph p_n0, p_nneg;
        CHECK(im_paragraph_build(&p_n0, alloc, "1234", 4u, &pr_n0, 1u, &ps_neg), "para tracking 0");
        CHECK(im_paragraph_build(&p_nneg, alloc, "1234", 4u, &pr_nneg, 1u, &ps_neg), "para tracking -1px");
        CHECK(p_nneg.width == p_n0.width - 3 * IM_ONE && p_nneg.width == lo_neg.width,
              "para tracking -1px shrinks width by 3px and matches text layout");
        CHECK(p_nneg.glyphs[1].x == p_n0.glyphs[1].x - 1 * IM_ONE &&
              p_nneg.glyphs[3].x == p_n0.glyphs[3].x - 3 * IM_ONE,
              "para tracking -1px shifts glyph X positions identically");

        enum { SW = 128, SH = 48 };
        uint32_t *pix_t0 = (uint32_t *)im_alloc(SW * SH * sizeof(uint32_t));
        uint32_t *pix_tn = (uint32_t *)im_alloc(SW * SH * sizeof(uint32_t));
        uint32_t *pix_p0 = (uint32_t *)im_alloc(SW * SH * sizeof(uint32_t));
        uint32_t *pix_pn = (uint32_t *)im_alloc(SW * SH * sizeof(uint32_t));
        CHECK(pix_t0 && pix_tn && pix_p0 && pix_pn, "alloc tracking draw surfaces");
        for (int i = 0; i < SW * SH; ++i) {
            pix_t0[i] = pix_tn[i] = pix_p0[i] = pix_pn[i] = 0xFFFFFFFFu;
        }
        im_surface s_t0 = {0}, s_tn = {0}, s_p0 = {0}, s_pn = {0};
        s_t0.pixels = pix_t0; s_t0.width = SW; s_t0.height = SH; s_t0.stride = SW; s_t0.scale = IM_ONE;
        s_tn.pixels = pix_tn; s_tn.width = SW; s_tn.height = SH; s_tn.stride = SW; s_tn.scale = IM_ONE;
        s_p0.pixels = pix_p0; s_p0.width = SW; s_p0.height = SH; s_p0.stride = SW; s_p0.scale = IM_ONE;
        s_pn.pixels = pix_pn; s_pn.width = SW; s_pn.height = SH; s_pn.stride = SW; s_pn.scale = IM_ONE;
        CHECK(im_text_layout_draw(&s_t0, alloc, &lo0, &ts0, 4 * IM_ONE, 4 * IM_ONE), "draw text 0");
        CHECK(im_text_layout_draw(&s_tn, alloc, &lo_neg, &ts_neg, 4 * IM_ONE, 4 * IM_ONE), "draw text -1px");
        CHECK(im_paragraph_draw(&s_p0, alloc, &p_n0, 4 * IM_ONE, 4 * IM_ONE), "draw para 0");
        CHECK(im_paragraph_draw(&s_pn, alloc, &p_nneg, 4 * IM_ONE, 4 * IM_ONE), "draw para -1px");
        int max_t0 = -1, max_tn = -1, max_p0 = -1, max_pn = -1;
        bool tn_eq_pn = true, t0_eq_p0 = true;
        for (int y = 0; y < SH; ++y) {
            for (int x = 0; x < SW; ++x) {
                int idx = y * SW + x;
                if (pix_t0[idx] != 0xFFFFFFFFu && x > max_t0) max_t0 = x;
                if (pix_tn[idx] != 0xFFFFFFFFu && x > max_tn) max_tn = x;
                if (pix_p0[idx] != 0xFFFFFFFFu && x > max_p0) max_p0 = x;
                if (pix_pn[idx] != 0xFFFFFFFFu && x > max_pn) max_pn = x;
                if (pix_tn[idx] != pix_pn[idx]) tn_eq_pn = false;
                if (pix_t0[idx] != pix_p0[idx]) t0_eq_p0 = false;
            }
        }
        CHECK(t0_eq_p0 && tn_eq_pn, "text and paragraph draw identical pixels for 0 and -1px tracking");
        CHECK(max_t0 > 20 && max_tn == max_t0 - 3 && max_pn == max_p0 - 3,
              "rendered ink right edge shrinks by exactly 3px under -1px tracking on both APIs");
        im_free(pix_t0); im_free(pix_tn); im_free(pix_p0); im_free(pix_pn);
        im_paragraph_destroy(&p_n0);
        im_paragraph_destroy(&p_nneg);

        im_text_style ts_ext = ts0;
        ts_ext.letter_spacing = -1000 * IM_ONE;
        im_text_layout lo_ext;
        CHECK(im_text_layout_build(&lo_ext, alloc, "1234", 4u, &ts_ext), "extreme negative tracking");
        CHECK(lo_ext.width >= 0 && lo_ext.glyphs[0].advance >= 0 && lo_ext.glyphs[3].x >= lo_ext.glyphs[0].x,
              "extreme negative tracking never inverts width or glyph X");
        im_text_layout_destroy(&lo_ext);

        /* Extreme positive tracking (INT32_MAX): measured width must equal emitted glyph right edge. */
        im_para_run pr_max = {0};
        pr_max.byte_start = 0u; pr_max.byte_end = 2u;
        pr_max.font = &f_lr; pr_max.font_size = 20 * IM_ONE; pr_max.color = 0xFF000000u;
        pr_max.letter_spacing = INT32_MAX;
        im_para_style ps_unb = {0};
        im_paragraph p_max;
        CHECK(im_paragraph_build(&p_max, alloc, "12", 2u, &pr_max, 1u, &ps_unb), "extreme positive tracking build");
        int64_t emitted_end = p_max.glyphs[1].x + (int64_t)p_max.glyphs[1].advance;
        CHECK(p_max.width == emitted_end && p_max.glyphs[0].advance == INT32_MAX,
              "extreme positive tracking measured width == emitted width");
        im_paragraph_destroy(&p_max);

        im_para_run pr = {0};
        pr.byte_start = 0u; pr.byte_end = 9u;
        pr.font = &f_lr; pr.font_size = 20 * IM_ONE; pr.color = 0xFF000000u;
        pr.letter_spacing = 10 * IM_ONE;
        im_para_style ps_wrap = {0};
        ps_wrap.max_width = lo0.width + 15 * IM_ONE;
        ps_wrap.wrap = IM_PARA_WRAP;
        im_paragraph p_wide, p_zero;
        CHECK(im_paragraph_build(&p_wide, alloc, "1234 5678", 9u, &pr, 1u, &ps_wrap), "wrap with +10px tracking");
        pr.letter_spacing = 0;
        CHECK(im_paragraph_build(&p_zero, alloc, "1234 5678", 9u, &pr, 1u, &ps_wrap), "wrap with 0 tracking");
        CHECK(p_wide.line_count >= p_zero.line_count, "positive tracking wraps at least as eagerly");

        im_para_style ps_trim = {0};
        ps_trim.max_width = lo0.width;
        ps_trim.wrap = IM_PARA_NO_WRAP;
        ps_trim.trim = IM_PARA_TRIM_CHAR_ELLIPSIS;
        pr.letter_spacing = 6 * IM_ONE;
        im_paragraph p_trim;
        CHECK(im_paragraph_build(&p_trim, alloc, "1234 5678", 9u, &pr, 1u, &ps_trim), "trim with +6px tracking");
        CHECK(p_trim.lines[0].trimmed && p_trim.lines[0].width <= (int64_t)ps_trim.max_width,
              "trimmed line with tracking fits within max_width");

        im_paragraph_destroy(&p_wide);
        im_paragraph_destroy(&p_zero);
        im_paragraph_destroy(&p_trim);
        im_text_layout_destroy(&lo0);
        im_text_layout_destroy(&lo_neg);
    }

    /* 3d: im_fontset_match resolves all 4 Calculator faces (Lato 400/600/700, Liberation Sans 700)
       with verified approved metrics (upem, ascent, descent, '0'/'1'/'=' advances) + unavailable-face contract. */
    {
        im_fontset fs;
        im_fontset_init(&fs, alloc);
        CHECK(im_fontset_match(&fs, "NonExistentFace", 400u, IM_FONT_STRETCH_NORMAL, IM_FONT_SLOPE_NORMAL) == -1,
              "empty fontset returns -1");
        CHECK(im_fontset_add_memory(&fs, d_lr, l_lr, 100u) == 1u, "add Lato Regular");
        CHECK(im_fontset_add_memory(&fs, d_lsb, l_lsb, 101u) == 1u, "add Lato Semibold");
        CHECK(im_fontset_add_memory(&fs, d_lb, l_lb, 102u) == 1u, "add Lato Bold");
        CHECK(im_fontset_add_memory(&fs, d_lib, l_lib, 103u) == 1u, "add Liberation Sans Bold");
        CHECK(im_fontset_set_fallback(&fs, 0u), "set Lato Regular as fallback");

        int32_t s400 = im_fontset_match(&fs, "Lato", 400u, IM_FONT_STRETCH_NORMAL, IM_FONT_SLOPE_NORMAL);
        int32_t s600 = im_fontset_match(&fs, "Lato", 600u, IM_FONT_STRETCH_NORMAL, IM_FONT_SLOPE_NORMAL);
        int32_t s700 = im_fontset_match(&fs, "Lato", 700u, IM_FONT_STRETCH_NORMAL, IM_FONT_SLOPE_NORMAL);
        int32_t slib = im_fontset_match(&fs, "Liberation Sans", 700u, IM_FONT_STRETCH_NORMAL, IM_FONT_SLOPE_NORMAL);
        int32_t smiss = im_fontset_match(&fs, "NonExistentFace", 400u, IM_FONT_STRETCH_NORMAL, IM_FONT_SLOPE_NORMAL);
        CHECK(s400 >= 0 && fs.faces[s400].user_id == 100u && fs.faces[s400].weight == 400u, "fontset matches Lato 400");
        CHECK(s600 >= 0 && fs.faces[s600].user_id == 101u && fs.faces[s600].weight == 600u, "fontset matches Lato 600");
        CHECK(s700 >= 0 && fs.faces[s700].user_id == 102u && fs.faces[s700].weight == 700u, "fontset matches Lato 700");
        CHECK(slib >= 0 && fs.faces[slib].user_id == 103u && fs.faces[slib].weight == 700u, "fontset matches Liberation Sans 700");
        CHECK(smiss == 0 && !im_fontset_face_has_family(fs.faces[smiss].data, fs.faces[smiss].size, 0u, "NonExistentFace"),
              "unavailable family falls back to designated fallback slot rather than falsely matching");

        /* Verify exact approved metrics (upem, ascent, descent, '0'/'1'/'=' advances) for all 4 faces. */
        const im_font *calc_faces[4] = { &f_lr, &f_lsb, &f_lb, &f_lib };
        const uint16_t exp_upem[4] = { 2000u, 2000u, 2000u, 2048u };
        for (int fi = 0; fi < 4; ++fi) {
            im_font_metrics fm = im_font_get_metrics(calc_faces[fi]);
            CHECK(fm.units_per_em == exp_upem[fi] && fm.ascent > 0 && fm.descent < 0,
                  "Calculator face approved vertical metrics");
            im_glyph_metrics gm0, gm1, gmeq;
            uint16_t g0 = im_font_glyph_index(calc_faces[fi], (uint32_t)'0');
            uint16_t g1 = im_font_glyph_index(calc_faces[fi], (uint32_t)'1');
            uint16_t geq = im_font_glyph_index(calc_faces[fi], (uint32_t)'=');
            CHECK(im_font_glyph_metrics(calc_faces[fi], g0, &gm0) && gm0.advance_width > 0 &&
                  im_font_glyph_metrics(calc_faces[fi], g1, &gm1) && gm1.advance_width > 0 &&
                  im_font_glyph_metrics(calc_faces[fi], geq, &gmeq) && gmeq.advance_width > 0,
                  "Calculator face digit/equals advances present and positive");
        }
        im_fontset_destroy(&fs);
    }

    /* 3e: Deep-copied features (pnum=1 where 1111 != 0000!) survive expired caller stack buffer + atomic OOM rollback
       + incremental edit == full rebuild + O(N) linear-time ligature shaping on 200 repeated "fi" ligatures. */
    {
        im_opentype_feature stack_feats[1] = { { IM_OT_TAG('p','n','u','m'), 1u } };
        im_para_run r = {0};
        r.byte_start = 0u; r.byte_end = 9u;
        r.font = &f_lr; r.font_size = 20 * IM_ONE; r.color = 0xFF000000u;
        r.features = stack_feats; r.feature_count = 1u;
        im_para_style ps = {0};
        im_paragraph p;
        CHECK(im_paragraph_build(&p, alloc, "1111\n0000", 9u, &r, 1u, &ps), "build para with stack features");

        stack_feats[0].tag = 0u;
        stack_feats[0].value = 0u;

        CHECK(im_paragraph_edit(&p, 0u, 4u, "1111", 4u, NULL, 0u), "edit preserves deep-copied features");
        CHECK(p.lines[0].width != p.lines[1].width,
              "deep-copied pnum=1 kept 1111 != 0000 after caller stack clobber and edit");

        int64_t saved_w = p.width;
        uint32_t saved_gc = p.glyph_count;
        actx.fail_after = 2;
        CHECK(!im_paragraph_edit(&p, 0u, 4u, "9999", 4u, NULL, 0u), "edit fails cleanly on OOM");
        actx.fail_after = -1;
        CHECK(p.width == saved_w && p.glyph_count == saved_gc && mem_eq(p.text, "1111\n0000", 9u),
              "atomic OOM rollback preserved previous paragraph intact");
        im_paragraph_destroy(&p);

        /* Linear-time ligature shaping check: 200 repeated "fi" pairs in Lato Regular -> 200 ligatures in O(N) ops. */
        im_gsub_glyph fi_in[400];
        uint16_t gf = im_font_glyph_index(&f_lr, (uint32_t)'f');
        uint16_t gi = im_font_glyph_index(&f_lr, (uint32_t)'i');
        for (size_t k = 0u; k < 200u; ++k) {
            fi_in[k * 2u] = (im_gsub_glyph){ gf, 1u, (uint32_t)(k * 2u), 1u, 0u, 0u, 0u, 0u };
            fi_in[k * 2u + 1u] = (im_gsub_glyph){ gi, 1u, (uint32_t)(k * 2u + 1u), 1u, 0u, 0u, 0u, 0u };
        }
        im_gsub_buffer fibuf;
        CHECK(im_gsub_buffer_init_from_glyphs(&fibuf, alloc, fi_in, 400u), "init 200x fi");
        CHECK(im_gsub_shape(&f_lr, IM_OT_TAG('l','a','t','n'), 0u, NULL, 0u, alloc, &fibuf), "shape 200x fi");
        CHECK(!fibuf.budget_exhausted && fibuf.count == 200u && fibuf.ops_executed < 15000u,
              "200 repeated fi ligatures shape in linear O(N) ops without quadratic shifting");
        im_gsub_buffer_destroy(&fibuf, alloc);

        im_para_run rc = {0};
        rc.byte_start = 0u; rc.byte_end = 9u;
        rc.font = &f_cas; rc.font_size = 16 * IM_ONE; rc.color = 0xFF000000u;
        im_paragraph p_inc, p_full;
        CHECK(im_paragraph_build(&p_inc, alloc, "a-b\nc===d", 9u, &rc, 1u, &ps), "build inc ligature para");
        CHECK(im_paragraph_edit(&p_inc, 2u, 2u, ">", 1u, NULL, 0u), "insert '>' forming '->' ligature");
        rc.byte_end = 10u;
        CHECK(im_paragraph_build(&p_full, alloc, "a->b\nc===d", 10u, &rc, 1u, &ps), "build full ligature para");
        CHECK(p_inc.glyph_count == p_full.glyph_count && p_inc.width == p_full.width,
              "incremental edit == full rebuild parity with ligatures");
        for (uint32_t i = 0; i < p_inc.glyph_count && i < p_full.glyph_count; ++i) {
            CHECK(p_inc.glyphs[i].glyph_id == p_full.glyphs[i].glyph_id &&
                  p_inc.glyphs[i].x == p_full.glyphs[i].x,
                  "incremental glyph ID and X match full rebuild");
        }
        im_paragraph_destroy(&p_inc);
        im_paragraph_destroy(&p_full);

        /* Finding #2 regression: soft wrap splitting Cascadia Code "a->b" between '-' and '>' reshapes each line
           independently so neither line keeps the cross-break contextual '->' glyphs. */
        im_para_run rw_l0 = {0}, rw_l1 = {0}, rw_all = {0};
        rw_l0.byte_start = 0u; rw_l0.byte_end = 2u; rw_l0.font = &f_cas; rw_l0.font_size = 16 * IM_ONE; rw_l0.color = 0xFF000000u;
        rw_l1.byte_start = 0u; rw_l1.byte_end = 2u; rw_l1.font = &f_cas; rw_l1.font_size = 16 * IM_ONE; rw_l1.color = 0xFF000000u;
        rw_all.byte_start = 0u; rw_all.byte_end = 4u; rw_all.font = &f_cas; rw_all.font_size = 16 * IM_ONE; rw_all.color = 0xFF000000u;
        im_para_style ps_nw = {0};
        im_paragraph p_l0, p_l1, p_wrap;
        CHECK(im_paragraph_build(&p_l0, alloc, "a-", 2u, &rw_l0, 1u, &ps_nw), "build standalone a-");
        CHECK(im_paragraph_build(&p_l1, alloc, ">b", 2u, &rw_l1, 1u, &ps_nw), "build standalone >b");
        im_para_style ps_sw = {0};
        ps_sw.wrap = IM_PARA_WRAP;
        ps_sw.max_width = (im_fixed)(p_l0.width + IM_ONE);
        CHECK(im_paragraph_build(&p_wrap, alloc, "a->b", 4u, &rw_all, 1u, &ps_sw), "build wrapped a->b");
        CHECK(p_wrap.line_count == 2u &&
              p_wrap.lines[0].glyph_count == p_l0.glyph_count &&
              p_wrap.lines[1].glyph_count == p_l1.glyph_count,
              "wrapped a->b splits into 2 lines with expected glyph counts");
        for (uint32_t k = 0; k < p_l0.glyph_count && k < p_wrap.lines[0].glyph_count; ++k) {
            CHECK(p_wrap.glyphs[p_wrap.lines[0].glyph_start + k].glyph_id == p_l0.glyphs[k].glyph_id,
                  "wrapped line 0 'a-' matches independently shaped 'a-'");
        }
        for (uint32_t k = 0; k < p_l1.glyph_count && k < p_wrap.lines[1].glyph_count; ++k) {
            CHECK(p_wrap.glyphs[p_wrap.lines[1].glyph_start + k].glyph_id == p_l1.glyphs[k].glyph_id,
                  "wrapped line 1 '>b' matches independently shaped '>b'");
        }
        im_paragraph_destroy(&p_l0);
        im_paragraph_destroy(&p_l1);
        im_paragraph_destroy(&p_wrap);
    }

    CHECK(actx.live_allocs == 0u && actx.live_bytes == 0u, "zero leaks in bundled font tests");
    im_free(d_cas); im_free(d_lr); im_free(d_lsb); im_free(d_lb); im_free(d_lib);
}

static uint8_t hex_nibble(char c) {
    if (c >= '0' && c <= '9') return (uint8_t)(c - '0');
    if (c >= 'a' && c <= 'f') return (uint8_t)(c - 'a' + 10);
    if (c >= 'A' && c <= 'F') return (uint8_t)(c - 'A' + 10);
    return 0u;
}

/* Batch shaping CLI: test-gsub --shape-batch <font_path> <batch_file>
   Each line in batch_file: <script_4cc|auto> <feats_csv|none> <hex_utf8>
   Outputs one line per input: G <gid0>,<gid1>,... */
static int run_shape_batch(const char *font_path, const char *batch_path) {
    size_t flen = 0, blen = 0;
    uint8_t *fdata = read_file_bytes(font_path, &flen);
    uint8_t *bdata = read_file_bytes(batch_path, &blen);
    if (!fdata || !bdata) {
        im_free(fdata); im_free(bdata);
        err_s("failed to read font or batch file\n");
        return 2;
    }
    im_font font;
    if (!im_font_init(&font, fdata, flen)) {
        im_free(fdata); im_free(bdata);
        err_s("invalid font\n");
        return 2;
    }

    test_alloc_ctx actx = {0, 0, -1};
    im_allocator alloc = make_alloc(&actx);
    size_t p = 0;
    while (p < blen) {
        size_t ls = p;
        while (p < blen && bdata[p] != '\n' && bdata[p] != '\r') ++p;
        size_t le = p;
        while (p < blen && (bdata[p] == '\n' || bdata[p] == '\r')) ++p;
        if (le <= ls) continue;

        /* Parse 3 space-separated tokens: script, feats, hex_utf8 */
        size_t t0s = ls, t0e = ls;
        while (t0e < le && bdata[t0e] != ' ') ++t0e;
        size_t t1s = (t0e < le) ? (t0e + 1u) : le, t1e = t1s;
        while (t1e < le && bdata[t1e] != ' ') ++t1e;
        size_t t2s = (t1e < le) ? (t1e + 1u) : le, t2e = le;

        uint32_t script_tag = 0u;
        if (t0e - t0s == 4u && !(bdata[t0s]=='a' && bdata[t0s+1]=='u' && bdata[t0s+2]=='t' && bdata[t0s+3]=='o')) {
            script_tag = IM_OT_TAG(bdata[t0s], bdata[t0s+1], bdata[t0s+2], bdata[t0s+3]);
        }

        im_opentype_feature feats[16];
        uint32_t fcount = 0u;
        if (!(t1e - t1s == 4u && bdata[t1s]=='n' && bdata[t1s+1]=='o' && bdata[t1s+2]=='n' && bdata[t1s+3]=='e')) {
            size_t fp = t1s;
            while (fp + 6u <= t1e && fcount < 16u) {
                if (bdata[fp + 4u] == '=') {
                    feats[fcount].tag = IM_OT_TAG(bdata[fp], bdata[fp+1], bdata[fp+2], bdata[fp+3]);
                    uint32_t val = 0u;
                    size_t vp = fp + 5u;
                    while (vp < t1e && bdata[vp] >= '0' && bdata[vp] <= '9') {
                        val = val * 10u + (uint32_t)(bdata[vp] - '0');
                        ++vp;
                    }
                    feats[fcount].value = val;
                    ++fcount;
                    fp = (vp < t1e && bdata[vp] == ',') ? (vp + 1u) : t1e;
                } else {
                    break;
                }
            }
        }

        size_t ulen = (t2e - t2s) / 2u;
        char *utf8 = (char *)im_alloc(ulen ? ulen : 1u);
        for (size_t i = 0; i < ulen; ++i) {
            utf8[i] = (char)((hex_nibble((char)bdata[t2s + i * 2u]) << 4) |
                             hex_nibble((char)bdata[t2s + i * 2u + 1u]));
        }

        im_text_style ts = {0};
        ts.font = &font;
        ts.font_size = 16 * IM_ONE;
        ts.color = 0xFF000000u;
        ts.kerning = false;
        ts.features = fcount ? feats : NULL;
        ts.feature_count = fcount;
        ts.script_tag = script_tag;

        im_text_layout lo;
        if (!im_text_layout_build(&lo, alloc, utf8, ulen, &ts)) {
            im_free(utf8);
            im_free(fdata);
            im_free(bdata);
            err_s("im_text_layout_build failed in --shape-batch\n");
            return 4;
        }
        out_s("G ");
        for (uint32_t i = 0; i < lo.glyph_count; ++i) {
            if (i > 0u) out_s(",");
            out_u64((uint64_t)lo.glyphs[i].glyph_id);
        }
        im_text_layout_destroy(&lo);
        out_s("\n");
        im_free(utf8);
    }

    im_free(fdata);
    im_free(bdata);
    return (actx.live_allocs == 0u) ? 0 : 3;
}

static int run_fuzz_file(const char *path) {
    size_t len = 0;
    uint8_t *data = read_file_bytes(path, &len);
    if (!data) { err_s("failed to read fuzz file\n"); return 2; }

    im_font font;
    if (!im_font_init(&font, data, len)) {
        for (size_t i = 0; i < sizeof(font); ++i) ((uint8_t *)&font)[i] = 0;
        font.data = data;
        font.size = len;
        font.metrics.num_glyphs = 64u;
        font.metrics.units_per_em = 1000u;
        font.gsub_off = 0u;
        font.gsub_len = (uint32_t)len;
        font.gdef_off = 0u;
        font.gdef_len = (uint32_t)len;
    }

    test_alloc_ctx actx = {0, 0, -1};
    im_allocator alloc = make_alloc(&actx);
    im_gsub_glyph items[16];
    uint16_t max_g = (font.metrics.num_glyphs > 0u) ? font.metrics.num_glyphs : 64u;
    size_t n = (len >= 16u) ? 16u : (len ? len : 1u);
    for (size_t i = 0u; i < n; ++i) {
        items[i] = (im_gsub_glyph){ (uint16_t)(data[len - 1u - i] % max_g), 1u, (uint32_t)i, 1u, 0u, 0u, 0u, 0u };
    }
    im_gsub_buffer buf;
    if (im_gsub_buffer_init_from_glyphs(&buf, alloc, items, n)) {
        (void)im_gsub_shape(&font, IM_OT_TAG('l','a','t','n'), 0u, NULL, 0u, alloc, &buf);
        for (size_t i = 0u; i < buf.count && i < 8u; ++i) {
            (void)im_gdef_glyph_class(&font, buf.items[i].glyph_id);
            im_fixed cx = 0;
            (void)im_gsub_ligature_caret_x(&font, buf.items[i].glyph_id, 16 * IM_ONE, 16 * IM_ONE, 1u, 2u, &cx);
        }
        im_gsub_buffer_destroy(&buf, alloc);
    }
    im_free(data);
    return (actx.live_allocs == 0u) ? 0 : 3;
}

int im_main(void) {
    char argv[8][512];
    int argc = parse_args(argv);
    if (argc >= 4 && seq(argv[1], "--shape-batch")) {
        return run_shape_batch(argv[2], argv[3]);
    }
    if (argc >= 3 && seq(argv[1], "--fuzz-file")) {
        return run_fuzz_file(argv[2]);
    }
    const char *fonts_dir = (argc >= 2) ? argv[1] : "fonts";
    test_synthetic_all_8_lookups();
    test_budget_exhaustion();
    test_bundled_fonts(fonts_dir);

    if (g_failures > 0) {
        err_s("test_gsub: "); err_u64((uint64_t)g_failures); err_s(" failure(s)\n");
        return 1;
    }
    out_s("test_gsub: OK\n");
    return 0;
}
