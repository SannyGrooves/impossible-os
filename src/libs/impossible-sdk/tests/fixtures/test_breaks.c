/* Impossible UI: D01 T02 s3 test fixture for ui/breaks.{h,c} and parts/unicode bounded streaming. */
#include <impossible/base.h>
#include <windows.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "breaks.h"
#include "text.h"
#include "font.h"

static void write_str(DWORD handle_id, const char *s) {
    HANDLE h = GetStdHandle(handle_id);
    DWORD n = 0;
    while (s[n]) n++;
    DWORD written = 0;
    WriteFile(h, s, n, &written, NULL);
}

static void write_u64(DWORD handle_id, uint64_t v) {
    char buf[32];
    int i = 0;
    if (v == 0) {
        buf[i++] = '0';
    } else {
        while (v > 0) { buf[i++] = (char)('0' + (v % 10u)); v /= 10u; }
    }
    char out[32];
    for (int j = 0; j < i; j++) out[j] = buf[i - 1 - j];
    out[i] = '\0';
    write_str(handle_id, out);
}

static size_t slen(const char *s) {
    size_t n = 0;
    while (s[n]) n++;
    return n;
}

static bool streq(const char *a, const char *b) {
    size_t i = 0;
    while (a[i] && b[i]) {
        if (a[i] != b[i]) return false;
        i++;
    }
    return a[i] == 0 && b[i] == 0;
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

static void *h_realloc(IM_CONTEXT void *ctx, IM_MEMORY void *p, size_t old_n, size_t new_n) {
    heap_ctx *h = (heap_ctx *)ctx;
    if (!p) return h_alloc(ctx, new_n);
    if (new_n == 0u) {
        HeapFree(h->heap, 0, p);
        h->used -= old_n;
        return NULL;
    }
    void *q = HeapReAlloc(h->heap, 0, p, new_n);
    if (q) h->used = h->used - old_n + new_n;
    return q;
}

static void h_free(IM_CONTEXT void *ctx, IM_MEMORY void *p, size_t old_n) {
    heap_ctx *h = (heap_ctx *)ctx;
    if (!p) return;
    HeapFree(h->heap, 0, p);
    h->used -= old_n;
}

static int g_failures = 0;
#define CHECK(cond, msg) do { \
    if (!(cond)) { \
        write_str(STD_ERROR_HANDLE, "FAIL: " msg "\n"); \
        g_failures++; \
    } \
} while (0)

/* Feed utf8[0..len-1] in chunks of step bytes (or pseudo-random if step == 0) into im_breaks_stream
   with a tiny breaks_cap (cap_step) and collect all emitted breaks into out[0..out_cap-1]. */
static size_t run_stream_chunked(const char *utf8, size_t len, im_unicode_break_kind kind,
                                 uint32_t winui_flags, size_t chunk_step, size_t cap_step,
                                 bool insert_empty_chunks, uint8_t *out, size_t out_cap) {
    im_breaks_stream st;
    if (!im_breaks_stream_init(&st, kind, winui_flags)) return (size_t)-1;
    size_t pos = 0u;
    size_t total_out = 0u;
    uint32_t rng = 0x12345678u;
    uint8_t scratch[68];
    if (cap_step == 0u || cap_step > 64u) cap_step = 64u;
    for (size_t gi = 0u; gi < sizeof(scratch); gi++) scratch[gi] = 0xA5u;

    while (pos < len) {
        size_t take = chunk_step;
        if (take == 0u) {
            rng = rng * 1664525u + 1013904223u;
            take = 1u + (rng % 11u);
        }
        if (take > len - pos) take = len - pos;

        if (insert_empty_chunks) {
            size_t bc = 0u, bw = 0u;
            bool more = false;
            if (!im_breaks_stream_feed(&st, utf8 + pos, 0u, false, scratch, cap_step, &bc, &bw, &more)) {
                return (size_t)-1;
            }
            if (bw > cap_step || scratch[cap_step] != 0xA5u || total_out + bw > out_cap) return (size_t)-1;
            for (size_t k = 0u; k < bw; k++) out[total_out++] = scratch[k];
        }

        size_t sub_pos = 0u;
        while (sub_pos < take) {
            size_t bc = 0u, bw = 0u;
            bool more = false;
            if (!im_breaks_stream_feed(&st, utf8 + pos + sub_pos, take - sub_pos, false,
                                       scratch, cap_step, &bc, &bw, &more)) {
                return (size_t)-1;
            }
            if (bw > cap_step || scratch[cap_step] != 0xA5u || total_out + bw > out_cap) return (size_t)-1;
            for (size_t k = 0u; k < bw; k++) out[total_out++] = scratch[k];
            sub_pos += bc;
            if (bc == 0u && bw == 0u) return (size_t)-1; /* Must always make progress! */
        }
        pos += take;
    }

    /* Final flush with is_end = true until !more. */
    for (int guard = 0; guard < 100000; guard++) {
        size_t bc = 0u, bw = 0u;
        bool more = false;
        if (!im_breaks_stream_feed(&st, NULL, 0u, true, scratch, cap_step, &bc, &bw, &more)) {
            return (size_t)-1;
        }
        if (bw > cap_step || scratch[cap_step] != 0xA5u || total_out + bw > out_cap) return (size_t)-1;
        for (size_t k = 0u; k < bw; k++) out[total_out++] = scratch[k];
        if (!more) return total_out;
        if (bw == 0u) return (size_t)-1; /* Must always make progress while draining! */
    }
    return (size_t)-1;
}

static int run_self_test(im_allocator alloc) {
    /* 1. Navigation edge contracts: empty, byte 0, len, pos > len, interior scalar, combining cluster, ZWJ, RI, CRLF. */
    CHECK(im_breaks_next_grapheme("", 0u, 0u) == 0u, "next_grapheme empty == 0");
    CHECK(im_breaks_prev_grapheme("", 0u, 0u) == 0u, "prev_grapheme empty == 0");
    CHECK(im_breaks_next_word("", 0u, 0u) == 0u, "next_word empty == 0");
    CHECK(im_breaks_prev_word("", 0u, 0u) == 0u, "prev_word empty == 0");

    /* "e\xCC\x81" (e + U+0301 combining acute, 3 bytes) + "x" (1 byte) = 4 bytes. */
    const char *comb = "e\xCC\x81x";
    CHECK(im_breaks_next_grapheme(comb, 4u, 0u) == 3u, "next_grapheme skips combining mark");
    CHECK(im_breaks_next_grapheme(comb, 4u, 1u) == 3u, "next_grapheme interior cluster snaps to end");
    CHECK(im_breaks_next_grapheme(comb, 4u, 2u) == 3u, "next_grapheme interior multibyte snaps to end");
    CHECK(im_breaks_next_grapheme(comb, 4u, 3u) == 4u, "next_grapheme moves across x");
    CHECK(im_breaks_next_grapheme(comb, 4u, 4u) == 4u, "next_grapheme at end stays at end");
    CHECK(im_breaks_next_grapheme(comb, 4u, 99u) == 4u, "next_grapheme past end clamps to len");
    CHECK(im_breaks_prev_grapheme(comb, 4u, 0u) == 0u, "prev_grapheme at 0 stays 0");
    CHECK(im_breaks_prev_grapheme(comb, 4u, 1u) == 0u, "prev_grapheme interior cluster snaps to start");
    CHECK(im_breaks_prev_grapheme(comb, 4u, 2u) == 0u, "prev_grapheme interior multibyte snaps to start");
    CHECK(im_breaks_prev_grapheme(comb, 4u, 3u) == 0u, "prev_grapheme at cluster end goes to 0");
    CHECK(im_breaks_prev_grapheme(comb, 4u, 4u) == 3u, "prev_grapheme from end goes to x");
    CHECK(im_breaks_prev_grapheme(comb, 4u, 99u) == 3u, "prev_grapheme past end clamps then steps");

    /* CRLF is one grapheme cluster. */
    const char *crlf = "a\r\nb";
    CHECK(im_breaks_next_grapheme(crlf, 4u, 1u) == 3u, "next_grapheme treats CRLF as one cluster");
    CHECK(im_breaks_prev_grapheme(crlf, 4u, 3u) == 1u, "prev_grapheme treats CRLF as one cluster");

    /* Word navigation edge contracts. */
    const char *words = "hello   world\r\nnext";
    size_t wlen = slen(words);
    CHECK(im_breaks_next_word(words, wlen, 0u) == 8u, "next_word hello -> world");
    CHECK(im_breaks_next_word(words, wlen, 2u) == 8u, "next_word interior hello -> world");
    CHECK(im_breaks_next_word(words, wlen, 8u) == 13u, "next_word world -> CRLF");
    CHECK(im_breaks_next_word(words, wlen, 13u) == 15u, "next_word CRLF -> next");
    CHECK(im_breaks_next_word(words, wlen, 15u) == wlen, "next_word next -> end");
    CHECK(im_breaks_next_word(words, wlen, wlen) == wlen, "next_word at end stays end");
    CHECK(im_breaks_prev_word(words, wlen, 0u) == 0u, "prev_word at 0 stays 0");
    CHECK(im_breaks_prev_word(words, wlen, 8u) == 0u, "prev_word from world -> hello");
    CHECK(im_breaks_prev_word(words, wlen, 10u) == 8u, "prev_word interior world -> world start");
    CHECK(im_breaks_prev_word(words, wlen, wlen) == 15u, "prev_word from end -> next");

    /* Trailing apostrophe ("dogs'"): Ctrl+Right must stop at byte 4 before EOF, symmetric with Ctrl+Left. */
    const char *dogs = "dogs'";
    CHECK(im_breaks_next_word(dogs, 5u, 0u) == 4u, "next_word dogs' 0 -> 4 (trailing apostrophe stop)");
    CHECK(im_breaks_next_word(dogs, 5u, 4u) == 5u, "next_word dogs' 4 -> 5");
    CHECK(im_breaks_prev_word(dogs, 5u, 5u) == 4u, "prev_word dogs' 5 -> 4");
    CHECK(im_breaks_prev_word(dogs, 5u, 4u) == 0u, "prev_word dogs' 4 -> 0");

    /* 2. Stream edge contracts: empty input, empty chunks, truncated UTF-8 at EOF -> U+FFFD + exact byte offsets. */
    {
        uint8_t eb[8];
        size_t n = run_stream_chunked("", 0u, IM_BREAK_KIND_GRAPHEME, 0u, 1u, 4u, true, eb, sizeof(eb));
        CHECK(n == 1u && eb[0] == IM_BREAK_ALLOW, "empty grapheme stream emits [ALLOW]");
        n = run_stream_chunked("", 0u, IM_BREAK_KIND_WORD, 0u, 1u, 4u, true, eb, sizeof(eb));
        CHECK(n == 1u && eb[0] == IM_BREAK_ALLOW, "empty word stream emits [ALLOW]");
        n = run_stream_chunked("", 0u, IM_BREAK_KIND_LINE, IM_BREAK_WINUI_ALL, 1u, 4u, true, eb, sizeof(eb));
        CHECK(n == 1u && eb[0] == IM_BREAK_MUST, "empty line stream emits [MUST] (LB3)");

        /* Truncated 3-byte UTF-8 sequence "\xE2\x82" after 'A': maximal subpart emits ONE U+FFFD at byte 1..3. */
        const char trunc[3] = { 'A', (char)0xE2, (char)0x82 };
        uint32_t tc0 = 0u, tc1 = 0u;
        size_t tl0 = im_utf8_decode(trunc, 3u, &tc0);
        size_t tl1 = im_utf8_decode(trunc + tl0, 3u - tl0, &tc1);
        CHECK(tl0 == 1u && tc0 == 'A' && tl1 == 2u && tc1 == 0xFFFDu && (tl0 + tl1) == 3u,
              "truncated UTF-8 maximal-subpart offsets are (0..1='A', 1..3=U+FFFD)");
        n = run_stream_chunked(trunc, 3u, IM_BREAK_KIND_GRAPHEME, 0u, 1u, 1u, true, eb, sizeof(eb));
        CHECK(n == 3u && eb[0] == IM_BREAK_ALLOW && eb[1] == IM_BREAK_ALLOW && eb[2] == IM_BREAK_ALLOW,
              "truncated UTF-8 at EOF flushes maximal-subpart U+FFFD + final break at offsets (0,1,3)");

        /* Deferred line-break quote lookahead + WinUI backslash/slash adjustments with 1-byte cap (guard canary!). */
        static const char *k_defer_lines[4] = {
            "a\"\\b",
            "a\"\xCC\x81\xCC\x81\\b",
            "a\"/2",
            "a\"\xCC\x81\xCC\x81",
        };
        for (int di = 0; di < 4; di++) {
            const char *ds = k_defer_lines[di];
            size_t dlen = slen(ds);
            uint32_t dcps[32];
            size_t dcnt = 0u;
            for (size_t o = 0u; o < dlen; ) o += im_utf8_decode(ds + o, dlen - o, &dcps[dcnt++]);
            uint8_t dw[33], ds_out[33];
            CHECK(im_breaks_line(dcps, dcnt, dw, sizeof(dw)), "whole deferred line breaks");
            size_t got_d = run_stream_chunked(ds, dlen, IM_BREAK_KIND_LINE, IM_BREAK_WINUI_ALL, 1u, 1u, true, ds_out, sizeof(ds_out));
            bool ok_d = (got_d == dcnt + 1u);
            for (size_t i = 0u; ok_d && i < got_d; i++) if (ds_out[i] != dw[i]) ok_d = false;
            CHECK(ok_d, "1-byte cap deferred line stream matches whole-buffer im_breaks_line with WinUI diffs");
        }
    }

    /* 3. Bounded streaming parity across arbitrary chunk cuts (1, 3, 7, random) vs whole-buffer for all 3 kinds. */
    const char *sample =
        "Hello, world! item-123 https://example.com/2026/01/path C:\\Users\\Test\r\n"
        "Caf\xC3\xA9 e\xCC\x81 \xF0\x9F\x87\xBA\xF0\x9F\x87\xB8 \xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA7 "
        "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E don't can't 1,234.56\n";
    size_t sl = slen(sample);
    uint32_t cps[512];
    size_t cp_count = 0u;
    for (size_t o = 0u; o < sl; ) {
        o += im_utf8_decode(sample + o, sl - o, &cps[cp_count++]);
    }
    uint8_t whole_g[513], whole_w[513], whole_l[513], st_out[513];
    CHECK(im_breaks_grapheme(cps, cp_count, whole_g, sizeof(whole_g)), "whole grapheme breaks");
    CHECK(im_breaks_word(cps, cp_count, whole_w, sizeof(whole_w)), "whole word breaks");
    CHECK(im_breaks_line(cps, cp_count, whole_l, sizeof(whole_l)), "whole line breaks");

    static const size_t k_steps[4] = { 1u, 3u, 7u, 0u };
    for (int si = 0; si < 4; si++) {
        size_t ng = run_stream_chunked(sample, sl, IM_BREAK_KIND_GRAPHEME, 0u, k_steps[si], 5u, true, st_out, sizeof(st_out));
        bool eq_g = (ng == cp_count + 1u);
        for (size_t i = 0u; eq_g && i < ng; i++) if (st_out[i] != whole_g[i]) eq_g = false;
        CHECK(eq_g, "streamed grapheme breaks == whole-buffer breaks");

        size_t nw = run_stream_chunked(sample, sl, IM_BREAK_KIND_WORD, 0u, k_steps[si], 5u, true, st_out, sizeof(st_out));
        bool eq_w = (nw == cp_count + 1u);
        for (size_t i = 0u; eq_w && i < nw; i++) if (st_out[i] != whole_w[i]) eq_w = false;
        CHECK(eq_w, "streamed word breaks == whole-buffer breaks");

        size_t nl = run_stream_chunked(sample, sl, IM_BREAK_KIND_LINE, IM_BREAK_WINUI_ALL, k_steps[si], 5u, true, st_out, sizeof(st_out));
        bool eq_l = (nl == cp_count + 1u);
        for (size_t i = 0u; eq_l && i < nl; i++) if (st_out[i] != whole_l[i]) eq_l = false;
        CHECK(eq_l, "streamed line breaks == whole-buffer breaks");
    }

    /* 4. Pending combining-mark run LARGER than scratch (1024 combining marks after "a'" with 16-byte scratch!)
          resolved both by a following letter ('b') and by EOF! */
    {
        const size_t N_MARKS = 1024u;
        size_t max_bytes = 2u + N_MARKS * 2u + 1u;
        char *long_utf8 = (char *)alloc.alloc(alloc.ctx, max_bytes);
        uint32_t *long_cps = (uint32_t *)alloc.alloc(alloc.ctx, (N_MARKS + 3u) * sizeof(uint32_t));
        uint8_t *whole_b = (uint8_t *)alloc.alloc(alloc.ctx, N_MARKS + 4u);
        uint8_t *stream_b = (uint8_t *)alloc.alloc(alloc.ctx, N_MARKS + 4u);
        CHECK(long_utf8 && long_cps && whole_b && stream_b, "alloc long combining-mark buffers");
        if (long_utf8 && long_cps && whole_b && stream_b) {
            for (int mode = 0; mode < 2; mode++) {
                size_t p = 0u;
                long_utf8[p++] = 'a';
                long_utf8[p++] = '\'';
                for (size_t m = 0u; m < N_MARKS; m++) {
                    long_utf8[p++] = (char)0xCC;
                    long_utf8[p++] = (char)0x81; /* U+0301 */
                }
                if (mode == 0) long_utf8[p++] = 'b';
                size_t lc = 0u;
                for (size_t o = 0u; o < p; ) o += im_utf8_decode(long_utf8 + o, p - o, &long_cps[lc++]);
                CHECK(im_breaks_word(long_cps, lc, whole_b, N_MARKS + 4u), "whole long combining-mark word breaks");
                size_t got = run_stream_chunked(long_utf8, p, IM_BREAK_KIND_WORD, 0u, 7u, 16u, false, stream_b, N_MARKS + 4u);
                bool ok_m = (got == lc + 1u);
                for (size_t i = 0u; ok_m && i < got; i++) if (stream_b[i] != whole_b[i]) ok_m = false;
                CHECK(ok_m, "bounded 16-byte scratch drained 1024-mark pending run identically to whole-buffer");
            }
        }
        alloc.free(alloc.ctx, stream_b, N_MARKS + 4u);
        alloc.free(alloc.ctx, whole_b, N_MARKS + 4u);
        alloc.free(alloc.ctx, long_cps, (N_MARKS + 3u) * sizeof(uint32_t));
        alloc.free(alloc.ctx, long_utf8, max_bytes);
    }

    /* 5. Multi-megabyte streaming check in fixed 64-byte scratch memory (zero heap allocation). */
    {
        im_breaks_stream st;
        CHECK(im_breaks_stream_init(&st, IM_BREAK_KIND_LINE, IM_BREAK_WINUI_ALL), "init 4MB stream");
        const char *chunk = "The quick brown fox jumps over item-42 at https://example.com/2026/01.\n";
        size_t clen = slen(chunk); /* 71 bytes */
        uint8_t brk_buf[64];
        size_t total_breaks = 0u;
        size_t reps = 60000u; /* ~4.26 MB */
        bool ok_mb = true;
        for (size_t r = 0u; r < reps && ok_mb; r++) {
            size_t sub = 0u;
            while (sub < clen) {
                size_t bc = 0u, bw = 0u;
                bool more = false;
                if (!im_breaks_stream_feed(&st, chunk + sub, clen - sub, false, brk_buf, sizeof(brk_buf), &bc, &bw, &more)) {
                    ok_mb = false;
                    break;
                }
                sub += bc;
                total_breaks += bw;
            }
        }
        while (ok_mb) {
            size_t bc = 0u, bw = 0u;
            bool more = false;
            if (!im_breaks_stream_feed(&st, NULL, 0u, true, brk_buf, sizeof(brk_buf), &bc, &bw, &more)) {
                ok_mb = false;
                break;
            }
            total_breaks += bw;
            if (!more) break;
        }
        CHECK(ok_mb && total_breaks == reps * clen + 1u, "4.26MB stream completed in 64-byte scratch with exact break count");
    }

    /* 6. Named WinUI adjustment checks: IM_BREAK_WINUI_DIFF_BACKSLASH_BEFORE and IM_BREAK_WINUI_DIFF_SLASH_BEFORE_DIGIT. */
    {
        uint32_t path_u[10] = { 'U', 's', 'e', 'r', 's', '\\', 'D', 'e', 'm', 'o' };
        uint8_t p_raw[11], p_win[11];
        CHECK(im_breaks_line_with_flags(path_u, 10u, IM_BREAK_WINUI_NONE, p_raw, 11u), "raw backslash path");
        CHECK(im_breaks_line_with_flags(path_u, 10u, IM_BREAK_WINUI_DIFF_BACKSLASH_BEFORE, p_win, 11u), "winui backslash path");
        CHECK(p_raw[5] == IM_BREAK_NONE && p_win[5] == IM_BREAK_ALLOW && p_win[6] == IM_BREAK_NONE,
              "IM_BREAK_WINUI_DIFF_BACKSLASH_BEFORE breaks before '\\' instead of after");

        uint32_t url_u[16] = { 'e','x','a','m','p','l','e','/','2','0','2','6','/','d','o','c' };
        uint8_t u_raw[17], u_win[17];
        CHECK(im_breaks_line_with_flags(url_u, 16u, IM_BREAK_WINUI_NONE, u_raw, 17u), "raw slash-digit");
        CHECK(im_breaks_line_with_flags(url_u, 16u, IM_BREAK_WINUI_DIFF_SLASH_BEFORE_DIGIT, u_win, 17u), "winui slash-digit");
        CHECK(u_raw[8] == IM_BREAK_ALLOW && u_win[8] == IM_BREAK_NONE && u_win[13] == IM_BREAK_ALLOW,
              "IM_BREAK_WINUI_DIFF_SLASH_BEFORE_DIGIT inhibits break after '/' before digit while preserving '/doc'");
    }

    return g_failures == 0 ? 0 : 1;
}

static uint8_t *read_file_all(const wchar_t *path, im_allocator alloc, size_t *out_size) {
    *out_size = 0u;
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return NULL;
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(f, &sz) || sz.QuadPart <= 0 || sz.QuadPart > 64 * 1024 * 1024) {
        CloseHandle(f);
        return NULL;
    }
    size_t n = (size_t)sz.QuadPart;
    uint8_t *buf = (uint8_t *)alloc.alloc(alloc.ctx, n + 1u);
    if (!buf) { CloseHandle(f); return NULL; }
    DWORD got = 0;
    BOOL ok = ReadFile(f, buf, (DWORD)n, &got, NULL);
    CloseHandle(f);
    if (!ok || got != (DWORD)n) {
        alloc.free(alloc.ctx, buf, n + 1u);
        return NULL;
    }
    buf[n] = 0u;
    *out_size = n;
    return buf;
}

static size_t hex_decode(const char *hex, size_t hlen, char *out, size_t out_cap) {
    size_t o = 0u;
    for (size_t i = 0u; i + 1u < hlen && o < out_cap; i += 2u) {
        uint8_t hi = (uint8_t)hex[i], lo = (uint8_t)hex[i + 1u];
        hi = (hi >= '0' && hi <= '9') ? (uint8_t)(hi - '0') : (uint8_t)((hi | 32u) - 'a' + 10u);
        lo = (lo >= '0' && lo <= '9') ? (uint8_t)(lo - '0') : (uint8_t)((lo | 32u) - 'a' + 10u);
        out[o++] = (char)((hi << 4) | lo);
    }
    return o;
}

/* Format per line in nav-scripts file: <hex_utf8> <start_byte> <comma_separated_keys: R,L,CR,CL>\n */
static int run_nav_scripts(const wchar_t *path, im_allocator alloc) {
    size_t fsz = 0u;
    uint8_t *raw = read_file_all(path, alloc, &fsz);
    if (!raw) {
        write_str(STD_ERROR_HANDLE, "FAIL: cannot read nav-scripts file\n");
        return 1;
    }
    char text_buf[4096];
    size_t p = 0u;
    while (p < fsz) {
        size_t line_end = p;
        while (line_end < fsz && raw[line_end] != '\n') line_end++;
        size_t trimmed_end = line_end;
        if (trimmed_end > p && raw[trimmed_end - 1u] == '\r') trimmed_end--;
        if (trimmed_end > p) {
            /* Split: hex_utf8 SP start_byte SP keys */
            size_t sp1 = p;
            while (sp1 < trimmed_end && raw[sp1] != ' ') sp1++;
            size_t sp2 = (sp1 < trimmed_end) ? sp1 + 1u : trimmed_end;
            while (sp2 < trimmed_end && raw[sp2] != ' ') sp2++;
            size_t tlen = hex_decode((const char *)raw + p, sp1 - p, text_buf, sizeof(text_buf));
            size_t pos = 0u;
            for (size_t k = sp1 + 1u; k < sp2; k++) {
                if (raw[k] >= '0' && raw[k] <= '9') pos = pos * 10u + (size_t)(raw[k] - '0');
            }
            write_str(STD_OUTPUT_HANDLE, "NAV");
            size_t kp = (sp2 < trimmed_end) ? sp2 + 1u : trimmed_end;
            while (kp < trimmed_end) {
                size_t ke = kp;
                while (ke < trimmed_end && raw[ke] != ',') ke++;
                size_t kl = ke - kp;
                if (kl == 1u && raw[kp] == 'R') pos = im_breaks_next_grapheme(text_buf, tlen, pos);
                else if (kl == 1u && raw[kp] == 'L') pos = im_breaks_prev_grapheme(text_buf, tlen, pos);
                else if (kl == 2u && raw[kp] == 'C' && raw[kp + 1u] == 'R') pos = im_breaks_next_word(text_buf, tlen, pos);
                else if (kl == 2u && raw[kp] == 'C' && raw[kp + 1u] == 'L') pos = im_breaks_prev_word(text_buf, tlen, pos);
                write_str(STD_OUTPUT_HANDLE, " ");
                write_u64(STD_OUTPUT_HANDLE, (uint64_t)pos);
                kp = (ke < trimmed_end) ? ke + 1u : trimmed_end;
            }
            write_str(STD_OUTPUT_HANDLE, "\n");
        }
        p = (line_end < fsz) ? line_end + 1u : fsz;
    }
    alloc.free(alloc.ctx, raw, fsz + 1u);
    return 0;
}

/* Format per line in layout-batch file: <wrap:0|1|2> <width_px> <size_px> <hex_utf8>\n */
static int run_layout_batch(const wchar_t *font_path, const wchar_t *batch_path, im_allocator alloc) {
    size_t font_sz = 0u, batch_sz = 0u;
    uint8_t *font_data = read_file_all(font_path, alloc, &font_sz);
    uint8_t *raw = read_file_all(batch_path, alloc, &batch_sz);
    if (!font_data || !raw) {
        write_str(STD_ERROR_HANDLE, "FAIL: cannot read font or batch file\n");
        if (font_data) alloc.free(alloc.ctx, font_data, font_sz + 1u);
        if (raw) alloc.free(alloc.ctx, raw, batch_sz + 1u);
        return 1;
    }
    im_font font;
    if (!im_font_init(&font, font_data, font_sz)) {
        write_str(STD_ERROR_HANDLE, "FAIL: im_font_init failed\n");
        alloc.free(alloc.ctx, font_data, font_sz + 1u);
        alloc.free(alloc.ctx, raw, batch_sz + 1u);
        return 1;
    }
    char text_buf[4096];
    size_t p = 0u;
    while (p < batch_sz) {
        size_t line_end = p;
        while (line_end < batch_sz && raw[line_end] != '\n') line_end++;
        size_t te = line_end;
        if (te > p && raw[te - 1u] == '\r') te--;
        if (te > p) {
            size_t s1 = p; while (s1 < te && raw[s1] != ' ') s1++;
            size_t s2 = (s1 < te) ? s1 + 1u : te; while (s2 < te && raw[s2] != ' ') s2++;
            size_t s3 = (s2 < te) ? s2 + 1u : te; while (s3 < te && raw[s3] != ' ') s3++;
            int wrap = 1, width_px = 200, size_px = 14;
            if (s1 > p) wrap = raw[p] - '0';
            width_px = 0;
            for (size_t k = s1 + 1u; k < s2; k++) width_px = width_px * 10 + (raw[k] - '0');
            size_px = 0;
            for (size_t k = s2 + 1u; k < s3; k++) size_px = size_px * 10 + (raw[k] - '0');
            size_t tlen = (s3 < te) ? hex_decode((const char *)raw + s3 + 1u, te - (s3 + 1u), text_buf, sizeof(text_buf)) : 0u;

            im_text_style st = {
                .font = &font,
                .font_size = (im_fixed)(size_px * IM_ONE),
                .line_height = 0,
                .max_width = (im_fixed)(width_px * IM_ONE),
                .align = IM_TEXT_ALIGN_LEFT,
                .wrap = (im_text_wrap)wrap,
                .color = 0xFFFFFFFFu,
                .kerning = true,
            };
            im_text_layout lay;
            if (!im_text_layout_build(&lay, alloc, text_buf, tlen, &st)) {
                write_str(STD_ERROR_HANDLE, "FAIL: im_text_layout_build failed\n");
                alloc.free(alloc.ctx, font_data, font_sz + 1u);
                alloc.free(alloc.ctx, raw, batch_sz + 1u);
                return 1;
            }
            write_str(STD_OUTPUT_HANDLE, "LINES");
            for (uint32_t li = 0u; li < lay.line_count; li++) {
                write_str(STD_OUTPUT_HANDLE, " ");
                write_u64(STD_OUTPUT_HANDLE, lay.lines[li].byte_start);
                write_str(STD_OUTPUT_HANDLE, ":");
                write_u64(STD_OUTPUT_HANDLE, lay.lines[li].byte_end);
            }
            write_str(STD_OUTPUT_HANDLE, "\n");
            im_text_layout_destroy(&lay);
        }
        p = (line_end < batch_sz) ? line_end + 1u : batch_sz;
    }
    alloc.free(alloc.ctx, font_data, font_sz + 1u);
    alloc.free(alloc.ctx, raw, batch_sz + 1u);
    return 0;
}

static void narrow_arg(const wchar_t *w, char *out, size_t cap) {
    size_t i = 0u;
    while (w[i] && i + 1u < cap) { out[i] = (char)w[i]; i++; }
    out[i] = '\0';
}

int im_main(void) {
    heap_ctx hctx = { GetProcessHeap(), 0u };
    im_allocator alloc = { h_alloc, h_realloc, h_free, &hctx };

    const wchar_t *cmd = GetCommandLineW();
    wchar_t args[4][MAX_PATH * 2];
    int argc = 0;
    const wchar_t *p = cmd;
    while (*p && argc < 4) {
        while (*p == L' ' || *p == L'\t') p++;
        if (!*p) break;
        bool q = (*p == L'"');
        if (q) p++;
        size_t o = 0u;
        while (*p && (q ? (*p != L'"') : (*p != L' ' && *p != L'\t'))) {
            if (o + 1u < MAX_PATH * 2) args[argc][o++] = *p;
            p++;
        }
        if (q && *p == L'"') p++;
        args[argc][o] = L'\0';
        argc++;
    }

    int rc = 0;
    if (argc >= 3) {
        char mode[64];
        narrow_arg(args[1], mode, sizeof(mode));
        if (streq(mode, "--nav-scripts")) {
            rc = run_nav_scripts(args[2], alloc);
        } else if (streq(mode, "--layout-batch") && argc >= 4) {
            rc = run_layout_batch(args[2], args[3], alloc);
        } else {
            rc = run_self_test(alloc);
        }
    } else {
        rc = run_self_test(alloc);
    }

    if (hctx.used != 0u) {
        write_str(STD_ERROR_HANDLE, "FAIL: test_breaks leaked memory\n");
        return 1;
    }
    if (rc == 0 && argc < 3) {
        write_str(STD_OUTPUT_HANDLE, "test_breaks: ALL PASSED\n");
    }
    return rc;
}
