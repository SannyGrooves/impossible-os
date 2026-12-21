/* Test fixture for D01 T02 s1: bundled fonts, portable fontset matching, prefix damage fallback,
   Windows host font discovery, and WinUI 3 type ramp. Pure Tier 0. */
#include <impossible/base.h>
#include <impossible/fonts.h>
#include "fontset.h"
#include "theme.h"
#include <windows.h>

typedef struct heap_ctx {
    HANDLE heap;
    size_t used;
    size_t allocs;
} heap_ctx;

static void *h_alloc(void *ctx, size_t n) {
    heap_ctx *h = (heap_ctx *)ctx;
    if (n == 0) n = 1;
    void *p = HeapAlloc(h->heap, HEAP_ZERO_MEMORY, n);
    if (p) { h->used += n; h->allocs++; }
    return p;
}

static void *h_realloc(void *ctx, void *p, size_t old_n, size_t new_n) {
    heap_ctx *h = (heap_ctx *)ctx;
    if (!p) return h_alloc(ctx, new_n);
    if (new_n == 0) {
        HeapFree(h->heap, 0, p);
        h->used -= old_n;
        return NULL;
    }
    void *np = HeapReAlloc(h->heap, HEAP_ZERO_MEMORY, p, new_n);
    if (np) { h->used = h->used - old_n + new_n; }
    return np;
}

static void h_free(void *ctx, void *p, size_t old_n) {
    heap_ctx *h = (heap_ctx *)ctx;
    if (!p) return;
    HeapFree(h->heap, 0, p);
    h->used -= old_n;
}

static void write_str(DWORD handle_id, const char *s) {
    DWORD n = 0;
    while (s[n]) n++;
    DWORD w = 0;
    WriteFile(GetStdHandle(handle_id), s, n, &w, NULL);
}

static void write_u64(DWORD handle_id, uint64_t v) {
    char buf[32];
    int i = 0;
    if (v == 0) buf[i++] = '0';
    else {
        char rev[32];
        int r = 0;
        while (v > 0) { rev[r++] = (char)('0' + (v % 10u)); v /= 10u; }
        while (r > 0) buf[i++] = rev[--r];
    }
    buf[i] = '\0';
    write_str(handle_id, buf);
}

static void write_i32(DWORD handle_id, int32_t v) {
    if (v < 0) {
        write_str(handle_id, "-");
        write_u64(handle_id, (uint64_t)(-(int64_t)v));
    } else {
        write_u64(handle_id, (uint64_t)v);
    }
}

static bool wtok_eq(const wchar_t *a, const wchar_t *ae, const char *b) {
    while (a < ae && *b) {
        if ((uint32_t)*a != (uint32_t)(unsigned char)*b) return false;
        a++; b++;
    }
    return a == ae && *b == '\0';
}

static void wtok_copy(wchar_t *dst, size_t cap, const wchar_t *a, const wchar_t *ae) {
    size_t n = 0;
    while (a < ae && n + 1 < cap) { dst[n++] = *a++; }
    dst[n] = L'\0';
}

static size_t wlen(const wchar_t *s) {
    size_t n = 0;
    while (s && s[n]) n++;
    return n;
}

static bool join_w(wchar_t *dst, size_t cap, const wchar_t *dir, const wchar_t *leaf) {
    size_t dl = wlen(dir), ll = wlen(leaf);
    bool sep = (dl > 0 && dir[dl - 1] != L'\\' && dir[dl - 1] != L'/');
    if (dl + (sep ? 1u : 0u) + ll + 1u > cap) return false;
    size_t p = 0;
    for (size_t i = 0; i < dl; i++) dst[p++] = dir[i];
    if (sep) dst[p++] = L'\\';
    for (size_t i = 0; i < ll; i++) dst[p++] = leaf[i];
    dst[p] = L'\0';
    return true;
}

static bool read_file_w(const wchar_t *path, uint8_t **out_data, size_t *out_size) {
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(f, &sz) || sz.QuadPart <= 0) { CloseHandle(f); return false; }
    size_t total = (size_t)sz.QuadPart;
    uint8_t *buf = (uint8_t *)im_alloc(total);
    if (!buf) { CloseHandle(f); return false; }
    size_t got = 0;
    while (got < total) {
        DWORD nr = 0;
        if (!ReadFile(f, buf + got, (DWORD)(total - got), &nr, NULL) || nr == 0) {
            im_free(buf);
            CloseHandle(f);
            return false;
        }
        got += (size_t)nr;
    }
    CloseHandle(f);
    *out_data = buf;
    *out_size = total;
    return true;
}

static const wchar_t *k_bundled_files[10] = {
    L"selawk.ttf",
    L"selawkb.ttf",
    L"selawkl.ttf",
    L"selawksb.ttf",
    L"selawksl.ttf",
    L"CascadiaCode-Regular.ttf",
    L"CascadiaCode-Italic.ttf",
    L"CascadiaCode-SemiBold.ttf",
    L"CascadiaCode-Bold.ttf",
    L"CascadiaCode-BoldItalic.ttf",
};

static int cmd_dump_matches(const wchar_t *fonts_dir, im_allocator alloc) {
    im_fontset fs;
    im_fontset_init(&fs, alloc);
    uint8_t *bufs[10] = { 0 };
    size_t sizes[10] = { 0 };
    wchar_t full[MAX_PATH * 2];

    for (uint32_t i = 0; i < 10u; i++) {
        if (!join_w(full, MAX_PATH * 2, fonts_dir, k_bundled_files[i]) ||
            !read_file_w(full, &bufs[i], &sizes[i])) {
            write_str(STD_ERROR_HANDLE, "FAIL: missing bundled font\n");
            for (uint32_t j = 0; j < 10u; j++) if (bufs[j]) im_free(bufs[j]);
            im_fontset_destroy(&fs);
            return 1;
        }
        if (im_fontset_add_memory(&fs, bufs[i], sizes[i], i) == 0u) {
            write_str(STD_ERROR_HANDLE, "FAIL: bundled font failed to load\n");
            for (uint32_t j = 0; j < 10u; j++) if (bufs[j]) im_free(bufs[j]);
            im_fontset_destroy(&fs);
            return 1;
        }
    }
    im_fontset_set_fallback(&fs, 0u);

    for (uint32_t i = 0; i < fs.count; i++) {
        const im_font_face_info *f = &fs.faces[i];
        write_str(STD_OUTPUT_HANDLE, "FACE ");
        write_u64(STD_OUTPUT_HANDLE, i);
        write_str(STD_OUTPUT_HANDLE, " ");
        write_u64(STD_OUTPUT_HANDLE, f->user_id);
        write_str(STD_OUTPUT_HANDLE, " \"");
        write_str(STD_OUTPUT_HANDLE, f->family);
        write_str(STD_OUTPUT_HANDLE, "\" ");
        write_u64(STD_OUTPUT_HANDLE, f->weight);
        write_str(STD_OUTPUT_HANDLE, " ");
        write_u64(STD_OUTPUT_HANDLE, f->stretch);
        write_str(STD_OUTPUT_HANDLE, " ");
        write_u64(STD_OUTPUT_HANDLE, (uint64_t)f->slope);
        write_str(STD_OUTPUT_HANDLE, "\n");
    }

    /* 200 deterministic (family, weight, stretch, slope) requests covering both families,
       weights 100..900 (including 350 SemiLight, 450, 500, 550, 650, 800), stretches 1..9, and all 3 slopes. */
    static const char *k_fams[2] = { "Selawik", "Cascadia Code" };
    static const uint16_t k_weights[10] = { 100, 200, 300, 350, 400, 500, 600, 700, 800, 900 };
    static const uint8_t k_stretches[5] = { 1, 3, 5, 7, 9 };
    uint32_t idx = 0u;
    for (int fi = 0; fi < 2; fi++) {
        for (int wi = 0; wi < 10; wi++) {
            for (int si = 0; si < 5; si++) {
                for (int pi = 0; pi < 2; pi++) {
                    im_font_slope sl = (pi == 0) ? IM_FONT_SLOPE_NORMAL :
                                       ((wi & 1) ? IM_FONT_SLOPE_OBLIQUE : IM_FONT_SLOPE_ITALIC);
                    int32_t slot = im_fontset_match(&fs, k_fams[fi], k_weights[wi], k_stretches[si], sl);
                    if (slot < 0) {
                        write_str(STD_ERROR_HANDLE, "FAIL: match returned -1\n");
                        for (uint32_t j = 0; j < 10u; j++) if (bufs[j]) im_free(bufs[j]);
                        im_fontset_destroy(&fs);
                        return 1;
                    }
                    const im_font_face_info *m = &fs.faces[slot];
                    write_str(STD_OUTPUT_HANDLE, "MATCH ");
                    write_u64(STD_OUTPUT_HANDLE, idx++);
                    write_str(STD_OUTPUT_HANDLE, " \"");
                    write_str(STD_OUTPUT_HANDLE, k_fams[fi]);
                    write_str(STD_OUTPUT_HANDLE, "\" ");
                    write_u64(STD_OUTPUT_HANDLE, k_weights[wi]);
                    write_str(STD_OUTPUT_HANDLE, " ");
                    write_u64(STD_OUTPUT_HANDLE, k_stretches[si]);
                    write_str(STD_OUTPUT_HANDLE, " ");
                    write_u64(STD_OUTPUT_HANDLE, (uint64_t)sl);
                    write_str(STD_OUTPUT_HANDLE, " -> ");
                    write_i32(STD_OUTPUT_HANDLE, slot);
                    write_str(STD_OUTPUT_HANDLE, " ");
                    write_u64(STD_OUTPUT_HANDLE, m->user_id);
                    write_str(STD_OUTPUT_HANDLE, " ");
                    write_u64(STD_OUTPUT_HANDLE, m->weight);
                    write_str(STD_OUTPUT_HANDLE, " ");
                    write_u64(STD_OUTPUT_HANDLE, m->stretch);
                    write_str(STD_OUTPUT_HANDLE, " ");
                    write_u64(STD_OUTPUT_HANDLE, (uint64_t)m->slope);
                    write_str(STD_OUTPUT_HANDLE, "\n");
                }
            }
        }
    }

    for (uint32_t j = 0; j < 10u; j++) if (bufs[j]) im_free(bufs[j]);
    im_fontset_destroy(&fs);
    return 0;
}

static int cmd_check_prefixes(const wchar_t *fonts_dir, im_allocator alloc) {
    uint8_t *bufs[10] = { 0 };
    size_t sizes[10] = { 0 };
    wchar_t full[MAX_PATH * 2];
    for (uint32_t i = 0; i < 10u; i++) {
        if (!join_w(full, MAX_PATH * 2, fonts_dir, k_bundled_files[i]) ||
            !read_file_w(full, &bufs[i], &sizes[i])) {
            write_str(STD_ERROR_HANDLE, "FAIL: missing bundled font for prefix test\n");
            for (uint32_t j = 0; j < 10u; j++) if (bufs[j]) im_free(bufs[j]);
            return 1;
        }
    }

    /* Set up a fontset with a distinct valid face (CascadiaCode-Regular, bufs[5]) at slot 0
       and designated fallback Selawik Regular (bufs[0]) at slot 1, so fallback must pick slot 1 (not slot 0). */
    im_fontset fs;
    im_fontset_init(&fs, alloc);
    if (im_fontset_add_memory(&fs, bufs[5], sizes[5], 5u) != 1u ||
        im_fontset_add_memory(&fs, bufs[0], sizes[0], 0u) != 1u) {
        write_str(STD_ERROR_HANDLE, "FAIL: fallback setup faces did not load\n");
        for (uint32_t j = 0; j < 10u; j++) if (bufs[j]) im_free(bufs[j]);
        im_fontset_destroy(&fs);
        return 1;
    }
    im_fontset_set_fallback(&fs, 1u);
    im_font fb_font;
    if (!im_font_init(&fb_font, bufs[0], sizes[0])) return 1;

    /* Full-length damaged-loca test: corrupt a loca offset past glyf_len on a full-length copy of selawk.ttf. */
    {
        uint8_t *bad_loca = (uint8_t *)im_alloc(sizes[0]);
        if (!bad_loca) return 1;
        for (size_t i = 0; i < sizes[0]; i++) bad_loca[i] = bufs[0][i];
        /* Locate 'loca' table and set its last entry to 0xFFFF (past glyf_len). */
        uint16_t nt = (uint16_t)(((uint16_t)bad_loca[4] << 8) | bad_loca[5]);
        bool corrupted = false;
        for (uint16_t ti = 0; ti < nt; ti++) {
            const uint8_t *rec = bad_loca + 12u + (size_t)ti * 16u;
            if (rec[0] == 'l' && rec[1] == 'o' && rec[2] == 'c' && rec[3] == 'a') {
                uint32_t loff = ((uint32_t)rec[8] << 24) | ((uint32_t)rec[9] << 16) | ((uint32_t)rec[10] << 8) | rec[11];
                uint32_t llen = ((uint32_t)rec[12] << 24) | ((uint32_t)rec[13] << 16) | ((uint32_t)rec[14] << 8) | rec[15];
                if (llen >= 4u && (size_t)loff + llen <= sizes[0]) {
                    bad_loca[loff + llen - 2u] = 0xFFu;
                    bad_loca[loff + llen - 1u] = 0xFFu;
                    corrupted = true;
                }
            }
        }
        if (!corrupted || im_fontset_add_memory(&fs, bad_loca, sizes[0], 99u) != 0u) {
            write_str(STD_ERROR_HANDLE, "FAIL: full-length damaged loca font was not refused\n");
            im_free(bad_loca);
            for (uint32_t j = 0; j < 10u; j++) if (bufs[j]) im_free(bufs[j]);
            im_fontset_destroy(&fs);
            return 1;
        }
        im_free(bad_loca);
    }

    /* Post-registration buffer corruption test (Finding 9): register a valid copy at slot 2, then corrupt
       its bytes in place; im_fontset_open_match must fall back to slot 1 and report *out_slot == 1. */
    {
        uint8_t *mut_copy = (uint8_t *)im_alloc(sizes[1]);
        if (!mut_copy) return 1;
        for (size_t i = 0; i < sizes[1]; i++) mut_copy[i] = bufs[1][i];
        im_fontset fs2;
        im_fontset_init(&fs2, alloc);
        if (im_fontset_add_memory(&fs2, bufs[5], sizes[5], 5u) != 1u ||
            im_fontset_add_memory(&fs2, bufs[0], sizes[0], 0u) != 1u ||
            im_fontset_add_memory(&fs2, mut_copy, sizes[1], 1u) != 1u) {
            im_free(mut_copy);
            im_fontset_destroy(&fs2);
            return 1;
        }
        im_fontset_set_fallback(&fs2, 1u);
        mut_copy[0] = 0x00u; mut_copy[1] = 0x00u; mut_copy[2] = 0x00u; mut_copy[3] = 0x00u;
        im_font opened;
        int32_t opened_slot = -1;
        if (!im_fontset_open_match(&fs2, "Selawik", 700u, 5u, IM_FONT_SLOPE_NORMAL, &opened, &opened_slot) ||
            opened_slot != 1 || opened.metrics.num_glyphs != fb_font.metrics.num_glyphs) {
            write_str(STD_ERROR_HANDLE, "FAIL: open_match did not report fallback slot 1 after corruption\n");
            im_free(mut_copy);
            im_fontset_destroy(&fs2);
            return 1;
        }
        im_fontset_destroy(&fs2);
        im_free(mut_copy);
    }

    /* Competing-widths + equal-distance slope tie-breaker test (Finding 2):
       clone selawk.ttf with OS/2.usWidthClass = 3 (Condensed) and 7 (Expanded) in the same family;
       stretch 1..5 must pick Condensed (dot-product tie-breaker / closer stretch), stretch 6..9 Expanded. */
    {
        uint8_t *cond = (uint8_t *)im_alloc(sizes[0]);
        uint8_t *expd = (uint8_t *)im_alloc(sizes[0]);
        if (!cond || !expd) return 1;
        for (size_t i = 0; i < sizes[0]; i++) { cond[i] = bufs[0][i]; expd[i] = bufs[0][i]; }
        uint16_t nt = (uint16_t)(((uint16_t)cond[4] << 8) | cond[5]);
        bool patched = false;
        for (uint16_t ti = 0; ti < nt; ti++) {
            const uint8_t *rec = cond + 12u + (size_t)ti * 16u;
            if (rec[0] == 'O' && rec[1] == 'S' && rec[2] == '/' && rec[3] == '2') {
                uint32_t ooff = ((uint32_t)rec[8] << 24) | ((uint32_t)rec[9] << 16) | ((uint32_t)rec[10] << 8) | rec[11];
                uint32_t olen = ((uint32_t)rec[12] << 24) | ((uint32_t)rec[13] << 16) | ((uint32_t)rec[14] << 8) | rec[15];
                if (olen >= 8u && (size_t)ooff + 8u <= sizes[0]) {
                    cond[ooff + 6u] = 0u; cond[ooff + 7u] = 3u; /* Condensed */
                    expd[ooff + 6u] = 0u; expd[ooff + 7u] = 7u; /* Expanded */
                    patched = true;
                }
            }
        }
        im_fontset fsw;
        im_fontset_init(&fsw, alloc);
        if (!patched ||
            im_fontset_add_memory(&fsw, expd, sizes[0], 7u) != 1u ||
            im_fontset_add_memory(&fsw, cond, sizes[0], 3u) != 1u) {
            write_str(STD_ERROR_HANDLE, "FAIL: width-competition setup failed\n");
            im_fontset_destroy(&fsw); im_free(cond); im_free(expd);
            return 1;
        }
        /* Expanded is slot 0, Condensed is slot 1.
           Request Condensed (3) -> must pick slot 1; Request Expanded (7) -> must pick slot 0;
           Request Normal (5, equidistant) -> wider Expanded (slot 0) wins tie-break (matching DirectWrite). */
        if (im_fontset_match(&fsw, "Selawik", 400u, 3u, IM_FONT_SLOPE_NORMAL) != 1 ||
            im_fontset_match(&fsw, "Selawik", 400u, 7u, IM_FONT_SLOPE_NORMAL) != 0 ||
            im_fontset_match(&fsw, "Selawik", 400u, 5u, IM_FONT_SLOPE_NORMAL) != 0) {
            write_str(STD_ERROR_HANDLE, "FAIL: competing-width stretch matching failed\n");
            im_fontset_destroy(&fsw); im_free(cond); im_free(expd);
            return 1;
        }
        im_fontset_destroy(&fsw);
        im_free(cond);
        im_free(expd);
    }

    uint64_t total_prefixes = 0u;
    uint64_t refused_prefixes = 0u;
    for (uint32_t fi = 0; fi < 10u; fi++) {
        size_t sz = sizes[fi];
        const uint8_t *data = bufs[fi];
        /* Test EVERY prefix 0..sz-1 of every bundled font through the public im_fontset_add_memory path,
           using a collection where NEITHER slot 0 (non-fallback) NOR slot 1 (designated fallback) has the
           damaged font's family, so every prefix must be refused and resolve to designated fallback slot 1. */
        im_fontset fs_fb;
        im_fontset_init(&fs_fb, alloc);
        uint32_t non_fb_idx = (fi < 5u) ? 8u : 1u; /* CascadiaCode-Bold for Selawik prefixes; selawkb for Cascadia prefixes */
        uint32_t fb_idx = (fi < 5u) ? 5u : 0u;     /* CascadiaCode-Regular for Selawik prefixes; selawk for Cascadia prefixes */
        const char *req_fam = (fi < 5u) ? "Selawik" : "Cascadia Code";
        im_font expected_fb_font;
        if (!im_font_init(&expected_fb_font, bufs[fb_idx], sizes[fb_idx]) ||
            im_fontset_add_memory(&fs_fb, bufs[non_fb_idx], sizes[non_fb_idx], non_fb_idx) != 1u ||
            im_fontset_add_memory(&fs_fb, bufs[fb_idx], sizes[fb_idx], fb_idx) != 1u) {
            im_fontset_destroy(&fs_fb);
            return 1;
        }
        im_fontset_set_fallback(&fs_fb, 1u);
        for (size_t p = 0; p < sz; p++) {
            total_prefixes++;
            if (im_fontset_add_memory(&fs_fb, data, p, 99u) == 0u) {
                refused_prefixes++;
            } else {
                write_str(STD_ERROR_HANDLE, "FAIL: add_memory accepted truncated prefix\n");
                im_fontset_destroy(&fs_fb);
                for (uint32_t j = 0; j < 10u; j++) if (bufs[j]) im_free(bufs[j]);
                im_fontset_destroy(&fs);
                return 1;
            }
            if (im_fontset_match(&fs_fb, req_fam, 400u, 5u, IM_FONT_SLOPE_NORMAL) != 1) {
                write_str(STD_ERROR_HANDLE, "FAIL: damaged prefix did not match designated fallback slot 1\n");
                im_fontset_destroy(&fs_fb);
                for (uint32_t j = 0; j < 10u; j++) if (bufs[j]) im_free(bufs[j]);
                im_fontset_destroy(&fs);
                return 1;
            }
            if (p < 128u || p + 128u >= sz || (p & 8191u) == 0u) {
                im_font opened;
                int32_t slot = -1;
                if (!im_fontset_open_match(&fs_fb, req_fam, 400u, 5u, IM_FONT_SLOPE_NORMAL, &opened, &slot) ||
                    slot != 1 || opened.metrics.num_glyphs != expected_fb_font.metrics.num_glyphs) {
                    write_str(STD_ERROR_HANDLE, "FAIL: damaged prefix did not open designated fallback slot 1\n");
                    im_fontset_destroy(&fs_fb);
                    for (uint32_t j = 0; j < 10u; j++) if (bufs[j]) im_free(bufs[j]);
                    im_fontset_destroy(&fs);
                    return 1;
                }
            }
        }
        im_fontset_destroy(&fs_fb);
    }

    /* Invalid 12-byte all-zero header must report 0 faces and be refused by registration. */
    {
        uint8_t zero12[12];
        for (int z = 0; z < 12; z++) zero12[z] = 0u;
        if (im_fontset_face_count(zero12, sizeof(zero12)) != 0u) {
            write_str(STD_ERROR_HANDLE, "FAIL: face_count accepted 12-byte zero header\n");
            for (uint32_t j = 0; j < 10u; j++) if (bufs[j]) im_free(bufs[j]);
            im_fontset_destroy(&fs);
            return 1;
        }
    }

    /* Full-length damaged cmap Format-4 (invalid segCountX2: 0, odd 3, out-of-bounds 0xFFFE)
       must be refused at registration so lookup falls back to designated fallback slot 1. */
    {
        size_t sz = sizes[0];
        uint8_t *bad = (uint8_t *)im_alloc(sz);
        if (!bad) {
            for (uint32_t j = 0; j < 10u; j++) if (bufs[j]) im_free(bufs[j]);
            im_fontset_destroy(&fs);
            return 1;
        }
        for (size_t k = 0; k < sz; k++) bad[k] = bufs[0][k];

        /* Locate cmap table and patch every Format-4 subtable's segCountX2 field. */
        uint16_t num_tables = (uint16_t)(((uint16_t)bad[4] << 8) | bad[5]);
        uint32_t cmap_off = 0u, cmap_len = 0u;
        for (uint16_t t = 0u; t < num_tables; t++) {
            size_t rec = 12u + (size_t)t * 16u;
            if (bad[rec] == 'c' && bad[rec + 1] == 'm' && bad[rec + 2] == 'a' && bad[rec + 3] == 'p') {
                cmap_off = ((uint32_t)bad[rec + 8] << 24) | ((uint32_t)bad[rec + 9] << 16) |
                           ((uint32_t)bad[rec + 10] << 8) | bad[rec + 11];
                cmap_len = ((uint32_t)bad[rec + 12] << 24) | ((uint32_t)bad[rec + 13] << 16) |
                           ((uint32_t)bad[rec + 14] << 8) | bad[rec + 15];
                break;
            }
        }
        static const uint16_t bad_segs[3] = { 0u, 3u, 0xFFFEu };
        im_font expected_fb;
        if (cmap_off == 0u || cmap_len < 4u || !im_font_init(&expected_fb, bufs[5], sizes[5])) {
            write_str(STD_ERROR_HANDLE, "FAIL: cannot locate cmap in selawk.ttf\n");
            im_free(bad);
            for (uint32_t j = 0; j < 10u; j++) if (bufs[j]) im_free(bufs[j]);
            im_fontset_destroy(&fs);
            return 1;
        }
        for (int bi = 0; bi < 3; bi++) {
            for (size_t k = 0; k < sz; k++) bad[k] = bufs[0][k];
            uint16_t nsub = (uint16_t)(((uint16_t)bad[cmap_off + 2] << 8) | bad[cmap_off + 3]);
            int patched = 0;
            for (uint16_t si = 0u; si < nsub; si++) {
                size_t srec = (size_t)cmap_off + 4u + (size_t)si * 8u;
                uint32_t rel = ((uint32_t)bad[srec + 4] << 24) | ((uint32_t)bad[srec + 5] << 16) |
                               ((uint32_t)bad[srec + 6] << 8) | bad[srec + 7];
                size_t sub = (size_t)cmap_off + (size_t)rel;
                uint16_t fmt = (uint16_t)(((uint16_t)bad[sub] << 8) | bad[sub + 1]);
                if (fmt == 4u) {
                    bad[sub + 6] = (uint8_t)(bad_segs[bi] >> 8);
                    bad[sub + 7] = (uint8_t)(bad_segs[bi] & 0xFFu);
                    patched++;
                }
            }
            im_fontset fs_cmap;
            im_fontset_init(&fs_cmap, alloc);
            im_fontset_add_memory(&fs_cmap, bufs[8], sizes[8], 8u);
            im_fontset_add_memory(&fs_cmap, bufs[5], sizes[5], 5u);
            im_fontset_set_fallback(&fs_cmap, 1u);
            im_font opened;
            int32_t slot = -1;
            if (patched == 0 ||
                im_fontset_add_memory(&fs_cmap, bad, sz, 77u) != 0u ||
                !im_fontset_open_match(&fs_cmap, "Selawik", 400u, 5u, IM_FONT_SLOPE_NORMAL, &opened, &slot) ||
                slot != 1 || opened.metrics.num_glyphs != expected_fb.metrics.num_glyphs) {
                write_str(STD_ERROR_HANDLE, "FAIL: damaged cmap Format-4 was not refused into designated fallback slot 1\n");
                im_fontset_destroy(&fs_cmap);
                im_free(bad);
                for (uint32_t j = 0; j < 10u; j++) if (bufs[j]) im_free(bufs[j]);
                im_fontset_destroy(&fs);
                return 1;
            }
            im_fontset_destroy(&fs_cmap);
        }

        /* Also verify a Format-4 segment with nonzero idRangeOffset pointing into idRangeOffset itself
           (before glyphIdArray) is refused at registration into designated fallback slot 1. */
        for (size_t k = 0; k < sz; k++) bad[k] = bufs[0][k];
        {
            uint16_t nsub = (uint16_t)(((uint16_t)bad[cmap_off + 2] << 8) | bad[cmap_off + 3]);
            int patched = 0;
            for (uint16_t si = 0u; si < nsub; si++) {
                size_t srec = (size_t)cmap_off + 4u + (size_t)si * 8u;
                uint32_t rel = ((uint32_t)bad[srec + 4] << 24) | ((uint32_t)bad[srec + 5] << 16) |
                               ((uint32_t)bad[srec + 6] << 8) | bad[srec + 7];
                size_t sub = (size_t)cmap_off + (size_t)rel;
                uint16_t fmt = (uint16_t)(((uint16_t)bad[sub] << 8) | bad[sub + 1]);
                if (fmt == 4u) {
                    uint16_t seg_x2 = (uint16_t)(((uint16_t)bad[sub + 6] << 8) | bad[sub + 7]);
                    size_t id_range_offs = sub + 14u + (size_t)seg_x2 * 3u + 2u;
                    /* Segment 0: set idRangeOffset = 2 (points to segment 1's idRangeOffset, before glyphIdArray). */
                    bad[id_range_offs + 0] = 0u;
                    bad[id_range_offs + 1] = 2u;
                    patched++;
                }
            }
            im_fontset fs_cmap;
            im_fontset_init(&fs_cmap, alloc);
            im_fontset_add_memory(&fs_cmap, bufs[8], sizes[8], 8u);
            im_fontset_add_memory(&fs_cmap, bufs[5], sizes[5], 5u);
            im_fontset_set_fallback(&fs_cmap, 1u);
            im_font opened;
            int32_t slot = -1;
            if (patched == 0 ||
                im_fontset_add_memory(&fs_cmap, bad, sz, 78u) != 0u ||
                !im_fontset_open_match(&fs_cmap, "Selawik", 400u, 5u, IM_FONT_SLOPE_NORMAL, &opened, &slot) ||
                slot != 1 || opened.metrics.num_glyphs != expected_fb.metrics.num_glyphs) {
                write_str(STD_ERROR_HANDLE, "FAIL: damaged cmap Format-4 idRangeOffset into offset array was not refused\n");
                im_fontset_destroy(&fs_cmap);
                im_free(bad);
                for (uint32_t j = 0; j < 10u; j++) if (bufs[j]) im_free(bufs[j]);
                im_fontset_destroy(&fs);
                return 1;
            }
            im_fontset_destroy(&fs_cmap);
        }
        im_free(bad);
    }

    write_str(STD_OUTPUT_HANDLE, "PREFIXES: total=");
    write_u64(STD_OUTPUT_HANDLE, total_prefixes);
    write_str(STD_OUTPUT_HANDLE, " refused=");
    write_u64(STD_OUTPUT_HANDLE, refused_prefixes);
    write_str(STD_OUTPUT_HANDLE, "\n");

    for (uint32_t j = 0; j < 10u; j++) if (bufs[j]) im_free(bufs[j]);
    im_fontset_destroy(&fs);
    return 0;
}

static int cmd_check_host(const wchar_t *fonts_dir, const wchar_t *empty_dir, const wchar_t *mixed_dir) {
    wchar_t sel_path[MAX_PATH * 2];
    uint8_t *sel_data = NULL;
    size_t sel_size = 0u;
    if (!join_w(sel_path, MAX_PATH * 2, fonts_dir, L"selawk.ttf") ||
        !read_file_w(sel_path, &sel_data, &sel_size)) {
        write_str(STD_ERROR_HANDLE, "FAIL: cannot read selawk.ttf\n");
        return 1;
    }

    /* 1. Ask the Windows host for Segoe UI Variable, TTC face-index > 0 (Cambria Math),
          and localized non-ASCII UTF-8 family name (MS Gothic Japanese alias). */
    im_win_font_buffer host_buf = { NULL, 0u, 0u };
    bool found_segoe_var = im_win_fonts_find_family("Segoe UI Variable", &host_buf);
    if (found_segoe_var) {
        if (!im_fontset_face_has_family(host_buf.data, host_buf.size, 0u, "Segoe UI Variable")) {
            write_str(STD_ERROR_HANDLE, "FAIL: host Segoe UI Variable family mismatch\n");
            im_win_font_buffer_free(&host_buf);
            im_free(sel_data);
            return 1;
        }
        write_str(STD_OUTPUT_HANDLE, "HOST_SEGOE_VAR=FOUND bytes=");
        write_u64(STD_OUTPUT_HANDLE, host_buf.size);
        write_str(STD_OUTPUT_HANDLE, "\n");
        im_win_font_buffer_free(&host_buf);
    } else {
        write_str(STD_OUTPUT_HANDLE, "HOST_SEGOE_VAR=ABSENT\n");
    }

    if (im_win_fonts_find_family("Cambria Math", &host_buf)) {
        im_font cm_font;
        if (host_buf.face_index == 0u ||
            !im_font_init_face(&cm_font, host_buf.data, host_buf.size, host_buf.face_index) ||
            !im_fontset_face_has_family(host_buf.data, host_buf.size, host_buf.face_index, "Cambria Math")) {
            write_str(STD_ERROR_HANDLE, "FAIL: Cambria Math matched face_index did not open Cambria Math\n");
            im_win_font_buffer_free(&host_buf);
            im_free(sel_data);
            return 1;
        }
        write_str(STD_OUTPUT_HANDLE, "HOST_CAMBRIA_MATH=FOUND face_index=");
        write_u64(STD_OUTPUT_HANDLE, host_buf.face_index);
        write_str(STD_OUTPUT_HANDLE, "\n");
        im_win_font_buffer_free(&host_buf);
    } else {
        write_str(STD_OUTPUT_HANDLE, "HOST_CAMBRIA_MATH=ABSENT\n");
    }

    /* UTF-8 for U+FF2D U+FF33 U+0020 U+30B4 U+30B7 U+30C3 U+30AF ("MS Gothic" fullwidth Japanese alias). */
    static const char k_ms_gothic_jp[] = "\xEF\xBC\xAD\xEF\xBC\xB3 \xE3\x82\xB4\xE3\x82\xB7\xE3\x83\x83\xE3\x82\xAF";
    if (im_win_fonts_find_family(k_ms_gothic_jp, &host_buf)) {
        write_str(STD_OUTPUT_HANDLE, "HOST_MSGOTHIC_JP=FOUND\n");
        im_win_font_buffer_free(&host_buf);
    } else {
        write_str(STD_OUTPUT_HANDLE, "HOST_MSGOTHIC_JP=ABSENT\n");
    }

    /* 2. Absence of Segoe UI Variable in empty_dir must fall back cleanly to Selawik. */
    im_win_font_buffer fb_buf = { NULL, 0u, 0u };
    bool used_fb = false;
    if (!im_win_fonts_resolve_or_fallback(empty_dir, "Segoe UI Variable", sel_data, sel_size, &fb_buf, &used_fb) ||
        !used_fb || fb_buf.size != sel_size) {
        write_str(STD_ERROR_HANDLE, "FAIL: absence did not fall back to Selawik\n");
        im_win_font_buffer_free(&fb_buf);
        im_free(sel_data);
        return 1;
    }
    for (size_t i = 0; i < sel_size; i++) {
        if (fb_buf.data[i] != sel_data[i]) {
            write_str(STD_ERROR_HANDLE, "FAIL: fallback bytes differ from Selawik\n");
            im_win_font_buffer_free(&fb_buf);
            im_free(sel_data);
            return 1;
        }
    }
    im_win_font_buffer_free(&fb_buf);

    /* 3. Deterministic positive host lookup (Finding 7): mixed_dir has unrelated 00_aaa_other.ttf first
          and renamed zz_renamed_target.ttf (Selawik) second; must find Selawik bytes, not the first file. */
    if (mixed_dir && mixed_dir[0]) {
        used_fb = true;
        if (!im_win_fonts_resolve_or_fallback(mixed_dir, "Selawik", sel_data, sel_size, &fb_buf, &used_fb) ||
            used_fb || fb_buf.size != sel_size) {
            write_str(STD_ERROR_HANDLE, "FAIL: mixed_dir did not find renamed Selawik\n");
            im_win_font_buffer_free(&fb_buf);
            im_free(sel_data);
            return 1;
        }
        for (size_t i = 0; i < sel_size; i++) {
            if (fb_buf.data[i] != sel_data[i]) {
                write_str(STD_ERROR_HANDLE, "FAIL: mixed_dir returned wrong font file\n");
                im_win_font_buffer_free(&fb_buf);
                im_free(sel_data);
                return 1;
            }
        }
        im_win_font_buffer_free(&fb_buf);
    }

    im_free(sel_data);
    write_str(STD_OUTPUT_HANDLE, "HOST_FALLBACK=OK\n");
    return 0;
}

static int cmd_check_width_dir(const wchar_t *width_dir, im_allocator alloc) {
    im_fontset fs;
    im_fontset_init(&fs, alloc);
    static const wchar_t *k_wfiles[2] = { L"selawk_exp.ttf", L"selawk_cond.ttf" };
    uint8_t *bufs[2] = { 0 };
    size_t sizes[2] = { 0 };
    wchar_t full[MAX_PATH * 2];
    for (uint32_t i = 0; i < 2u; i++) {
        if (!join_w(full, MAX_PATH * 2, width_dir, k_wfiles[i]) ||
            !read_file_w(full, &bufs[i], &sizes[i]) ||
            im_fontset_add_memory(&fs, bufs[i], sizes[i], i) != 1u) {
            write_str(STD_ERROR_HANDLE, "FAIL: width_dir font load failed\n");
            for (uint32_t j = 0; j < 2u; j++) if (bufs[j]) im_free(bufs[j]);
            im_fontset_destroy(&fs);
            return 1;
        }
    }
    for (uint8_t s = 1u; s <= 9u; s++) {
        int32_t slot = im_fontset_match(&fs, "Selawik", 400u, s, IM_FONT_SLOPE_NORMAL);
        if (slot < 0) return 1;
        write_str(STD_OUTPUT_HANDLE, "WMATCH ");
        write_u64(STD_OUTPUT_HANDLE, s);
        write_str(STD_OUTPUT_HANDLE, " ");
        write_u64(STD_OUTPUT_HANDLE, fs.faces[slot].stretch);
        write_str(STD_OUTPUT_HANDLE, "\n");
    }
    for (uint32_t j = 0; j < 2u; j++) if (bufs[j]) im_free(bufs[j]);
    im_fontset_destroy(&fs);
    return 0;
}

static int cmd_check_env_host(const wchar_t *family_w, const wchar_t *want_idx_w) {
    char fam[512];
    size_t out = 0u;
    for (size_t i = 0u; family_w && family_w[i] && out + 4u < sizeof(fam); i++) {
        uint32_t cp = (uint32_t)family_w[i];
        if (cp >= 0xD800u && cp <= 0xDBFFu && family_w[i + 1u] >= 0xDC00u && family_w[i + 1u] <= 0xDFFFu) {
            cp = 0x10000u + (((cp - 0xD800u) << 10) | ((uint32_t)family_w[++i] - 0xDC00u));
        }
        if (cp < 0x80u) {
            fam[out++] = (char)cp;
        } else if (cp < 0x800u) {
            fam[out++] = (char)(0xC0u | (cp >> 6));
            fam[out++] = (char)(0x80u | (cp & 0x3Fu));
        } else if (cp < 0x10000u) {
            fam[out++] = (char)(0xE0u | (cp >> 12));
            fam[out++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
            fam[out++] = (char)(0x80u | (cp & 0x3Fu));
        } else {
            fam[out++] = (char)(0xF0u | (cp >> 18));
            fam[out++] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
            fam[out++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
            fam[out++] = (char)(0x80u | (cp & 0x3Fu));
        }
    }
    fam[out] = '\0';
    if (out == 0u) return 1;
    uint32_t want_idx = 0u;
    for (const wchar_t *p = want_idx_w; p && *p; p++) {
        if (*p >= L'0' && *p <= L'9') want_idx = want_idx * 10u + (uint32_t)(*p - L'0');
    }
    im_win_font_buffer buf = { NULL, 0u, 0u };
    if (!im_win_fonts_find_family(fam, &buf)) {
        write_str(STD_ERROR_HANDLE, "FAIL: env host lookup did not find family\n");
        return 1;
    }
    im_font f;
    bool ok = (buf.face_index == want_idx) &&
              im_font_init_face(&f, buf.data, buf.size, buf.face_index) &&
              im_fontset_face_has_family(buf.data, buf.size, buf.face_index, fam);
    im_win_font_buffer_free(&buf);
    if (!ok) {
        write_str(STD_ERROR_HANDLE, "FAIL: env host lookup face_index or validation mismatch\n");
        return 1;
    }
    write_str(STD_OUTPUT_HANDLE, "ENV_HOST=OK\n");
    return 0;
}

static int cmd_check_localized_names(const wchar_t *loc_dir, im_allocator alloc) {
    /* Load 3 patched fonts:
       slot 0 = macroman_cafe.ttf (MacRoman 0x8E -> "Café")
       slot 1 = long_alpha.ttf    (200-char shared prefix + "Alpha")
       slot 2 = long_beta.ttf     (200-char shared prefix + "Beta")
       slot 3 = fallback_selawk.ttf (designated fallback = slot 3) */
    static const wchar_t *k_lfiles[4] = {
        L"macroman_cafe.ttf", L"long_alpha.ttf", L"long_beta.ttf", L"fallback_selawk.ttf"
    };
    uint8_t *bufs[4] = { 0 };
    size_t sizes[4] = { 0 };
    wchar_t full[MAX_PATH * 2];
    im_fontset fs;
    im_fontset_init(&fs, alloc);
    for (uint32_t i = 0; i < 4u; i++) {
        if (!join_w(full, MAX_PATH * 2, loc_dir, k_lfiles[i]) ||
            !read_file_w(full, &bufs[i], &sizes[i]) ||
            im_fontset_add_memory(&fs, bufs[i], sizes[i], i) != 1u) {
            write_str(STD_ERROR_HANDLE, "FAIL: localized test font load failed\n");
            for (uint32_t j = 0; j < 4u; j++) if (bufs[j]) im_free(bufs[j]);
            im_fontset_destroy(&fs);
            return 1;
        }
    }
    im_fontset_set_fallback(&fs, 3u);

    char shared[201];
    for (int i = 0; i < 200; i++) shared[i] = 'L';
    shared[200] = '\0';
    char name_a[216], name_b[216];
    for (int i = 0; i < 200; i++) { name_a[i] = 'L'; name_b[i] = 'L'; }
    name_a[200]='A'; name_a[201]='l'; name_a[202]='p'; name_a[203]='h'; name_a[204]='a'; name_a[205]='\0';
    name_b[200]='B'; name_b[201]='e'; name_b[202]='t'; name_b[203]='a'; name_b[204]='\0';

    /* 1. Accented MacRoman "Café" (Caf + U+00E9 = 0xC3 0xA9) must match slot 0. */
    if (im_fontset_match(&fs, "Caf\xC3\xA9", 400u, 5u, IM_FONT_SLOPE_NORMAL) != 0) {
        write_str(STD_ERROR_HANDLE, "FAIL: MacRoman accented Cafe did not match slot 0\n");
        for (uint32_t j = 0; j < 4u; j++) if (bufs[j]) im_free(bufs[j]);
        im_fontset_destroy(&fs);
        return 1;
    }
    /* 2. Long >200-byte names sharing a 200-byte prefix must match slots 1 and 2 distinctly,
          and the 200-byte shared prefix alone must NOT match either (resolving to fallback slot 3). */
    if (im_fontset_match(&fs, name_a, 400u, 5u, IM_FONT_SLOPE_NORMAL) != 1 ||
        im_fontset_match(&fs, name_b, 400u, 5u, IM_FONT_SLOPE_NORMAL) != 2 ||
        im_fontset_match(&fs, shared, 400u, 5u, IM_FONT_SLOPE_NORMAL) != 3) {
        write_str(STD_ERROR_HANDLE, "FAIL: long shared-prefix family matching failed\n");
        for (uint32_t j = 0; j < 4u; j++) if (bufs[j]) im_free(bufs[j]);
        im_fontset_destroy(&fs);
        return 1;
    }

    for (uint32_t j = 0; j < 4u; j++) if (bufs[j]) im_free(bufs[j]);
    im_fontset_destroy(&fs);
    write_str(STD_OUTPUT_HANDLE, "LOCALIZED_NAMES=OK\n");
    return 0;
}

static int cmd_check_type_ramp(void) {
    for (int i = 0; i < IM_TYPE_RAMP_COUNT; i++) {
        const im_type_ramp_style *s = im_type_ramp((enum im_type_ramp_id)i);
        write_str(STD_OUTPUT_HANDLE, "RAMP ");
        write_str(STD_OUTPUT_HANDLE, s->name);
        write_str(STD_OUTPUT_HANDLE, " size=");
        write_i32(STD_OUTPUT_HANDLE, s->font_size);
        write_str(STD_OUTPUT_HANDLE, " lh=");
        write_i32(STD_OUTPUT_HANDLE, s->line_height);
        write_str(STD_OUTPUT_HANDLE, " weight=");
        write_u64(STD_OUTPUT_HANDLE, s->font_weight);
        write_str(STD_OUTPUT_HANDLE, " trim=");
        write_u64(STD_OUTPUT_HANDLE, s->trim_side_bearings);
        write_str(STD_OUTPUT_HANDLE, "\n");
    }
    return 0;
}

int im_main(void) {
    heap_ctx hctx = { GetProcessHeap(), 0u, 0u };
    im_allocator alloc = { h_alloc, h_realloc, h_free, &hctx };

    wchar_t arg1[MAX_PATH] = { 0 }, arg2[MAX_PATH] = { 0 }, arg3[MAX_PATH] = { 0 }, arg4[MAX_PATH] = { 0 };
    const wchar_t *cmd = GetCommandLineW();
    int tok = 0;
    while (cmd && *cmd) {
        while (*cmd == L' ' || *cmd == L'\t') cmd++;
        if (!*cmd) break;
        const wchar_t *s = cmd, *e = cmd;
        if (*cmd == L'"') {
            cmd++; s = cmd;
            while (*cmd && *cmd != L'"') cmd++;
            e = cmd;
            if (*cmd == L'"') cmd++;
        } else {
            while (*cmd && *cmd != L' ' && *cmd != L'\t') cmd++;
            e = cmd;
        }
        if (tok == 1) wtok_copy(arg1, MAX_PATH, s, e);
        else if (tok == 2) wtok_copy(arg2, MAX_PATH, s, e);
        else if (tok == 3) wtok_copy(arg3, MAX_PATH, s, e);
        else if (tok == 4) wtok_copy(arg4, MAX_PATH, s, e);
        tok++;
    }

    int rc = 1;
    if (wtok_eq(arg1, arg1 + wlen(arg1), "--dump-matches")) {
        rc = cmd_dump_matches(arg2, alloc);
    } else if (wtok_eq(arg1, arg1 + wlen(arg1), "--check-prefixes")) {
        rc = cmd_check_prefixes(arg2, alloc);
    } else if (wtok_eq(arg1, arg1 + wlen(arg1), "--check-host")) {
        rc = cmd_check_host(arg2, arg3, arg4);
    } else if (wtok_eq(arg1, arg1 + wlen(arg1), "--check-width-dir")) {
        rc = cmd_check_width_dir(arg2, alloc);
    } else if (wtok_eq(arg1, arg1 + wlen(arg1), "--check-env-host")) {
        rc = cmd_check_env_host(arg2, arg3);
    } else if (wtok_eq(arg1, arg1 + wlen(arg1), "--check-localized-names")) {
        rc = cmd_check_localized_names(arg2, alloc);
    } else if (wtok_eq(arg1, arg1 + wlen(arg1), "--check-type-ramp")) {
        rc = cmd_check_type_ramp();
    } else {
        write_str(STD_ERROR_HANDLE, "usage: test-fontset <--dump-matches|--check-prefixes|--check-host|--check-type-ramp> ...\n");
        return 2;
    }
    if (rc == 0 && hctx.used != 0u) {
        write_str(STD_ERROR_HANDLE, "FAIL: memory leak in test-fontset\n");
        return 3;
    }
    return rc;
}
