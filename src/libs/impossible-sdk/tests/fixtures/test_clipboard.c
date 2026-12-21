/* D07 T01 s2: clipboard pure codec/validator/40-bad-block tests (default, zero desktop clipboard access)
   plus explicit --live-clipboard and cross-process helper modes gated on IMPOSSIBLE_LIVE_CLIPBOARD=1. */
#include <impossible/base.h>
#include <impossible/clipboard.h>
#include <impossible/text.h>
#include <impossible/window.h>
#include <impossible/win_host.h>
#include "../../src/window_state.h"
#include "../../src/clipboard_parse.h"
#include "../../ui/host.h"
#include <windows.h>

static void write_str(const char *s) {
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD n = 0;
    while (s[n]) n++;
    DWORD w = 0;
    WriteFile(out, s, n, &w, NULL);
}

static void write_u64(uint64_t v) {
    char buf[24];
    int i = 0;
    if (v == 0) buf[i++] = '0';
    else {
        char rev[24];
        int r = 0;
        while (v > 0 && r < 24) { rev[r++] = (char)('0' + (v % 10)); v /= 10; }
        while (r > 0) buf[i++] = rev[--r];
    }
    buf[i] = '\0';
    write_str(buf);
}

#define CHECK(cond, msg) do { if (!(cond)) { write_str("FAIL: " msg "\n"); return 1; } } while (0)
#define CLIP_ALLOC(sz) HeapAlloc(GetProcessHeap(), 0, (sz))
#define CLIP_FREE(p) HeapFree(GetProcessHeap(), 0, (p))

static bool str_eq(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a && *b) { if (*a != *b) return false; a++; b++; }
    return *a == *b;
}

static size_t cstr_len(const char *s) {
    size_t n = 0;
    while (s && s[n]) n++;
    return n;
}

static uint64_t now_ms(void) {
    LARGE_INTEGER f = {0}, t = {0};
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return f.QuadPart > 0 ? (uint64_t)((t.QuadPart * 1000LL) / f.QuadPart) : 0u;
}

static bool live_clipboard_opt_in(void) {
    WCHAR val[8] = {0};
    DWORD n = GetEnvironmentVariableW(L"IMPOSSIBLE_LIVE_CLIPBOARD", val, 8);
    return n == 1u && val[0] == L'1';
}

#include "clipboard_pure_tests.inc"

static int test_pure_host_adapter(void) {
    CHECK(str_eq(im_clipboard_error_name(IM_CLIPBOARD_ERR_BUSY), "busy"), "busy error name");
    CHECK(str_eq(im_clipboard_error_name(IM_CLIPBOARD_ERR_MALFORMED), "malformed"), "malformed error name");
    CHECK(str_eq(im_clipboard_error_name(IM_CLIPBOARD_ERR_PARTIAL), "partial"), "partial error name");

    CHECK(!im_win_host_add_clipboard(NULL) && im_clipboard_last_error() == IM_CLIPBOARD_ERR_INVALID,
          "add_clipboard refuses NULL host");
    im_host v1 = {0};
    im_win_host_init(&v1, NULL);
    void *orig_now = (void *)v1.now_ms;
    v1.version = 1u;
    v1.size = IM_HOST_V1_SIZE;
    CHECK(!im_win_host_add_clipboard(&v1) && v1.clipboard_get_utf8 == NULL && (void *)v1.now_ms == orig_now,
          "add_clipboard refuses v1 host without mutating");
    im_host undersized = {0};
    im_win_host_init(&undersized, NULL);
    undersized.size = IM_HOST_V2_SIZE - 1u;
    CHECK(!im_win_host_add_clipboard(&undersized) && undersized.clipboard_get_utf8 == NULL,
          "add_clipboard refuses undersized v2 host");
    im_host h = {0};
    im_win_host_init(&h, NULL);
    CHECK(h.clipboard_get_utf8 == NULL && h.clipboard_set_utf8 == NULL, "Tier 1 host leaves clipboard empty");
    CHECK(im_win_host_add_clipboard(&h), "add_clipboard succeeds on v4 host");
    CHECK(h.clipboard_get_utf8 != NULL && h.clipboard_set_utf8 != NULL, "clipboard slots populated");
    CHECK(h.now_ms != NULL && h.alloc != NULL && h.set_cursor != NULL, "existing callbacks preserved");
    uint32_t t0 = im_host_now_ms(&h);
    Sleep(1);
    uint32_t t1 = im_host_now_ms(&h);
    CHECK(t1 >= t0, "non-clipboard callback now_ms works after attach");
    void *mem = im_host_alloc(&h, 32);
    CHECK(mem != NULL, "non-clipboard callback alloc works after attach");
    im_host_free(&h, mem, 32);
    return 0;
}

/* ---------- Delayed-render owner window for P2 #6 ---------- */

static UINT g_delayed_fmt = 0u;
static int g_delayed_render_calls = 0;

static LRESULT CALLBACK delayed_owner_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_RENDERFORMAT && (UINT)wp == g_delayed_fmt) {
        g_delayed_render_calls++;
        HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, 11);
        if (h) {
            uint8_t *p = (uint8_t *)GlobalLock(h);
            if (p) {
                for (int i = 0; i < 11; i++) p[i] = (uint8_t)(0x30 + i);
                GlobalUnlock(h);
                SetClipboardData(g_delayed_fmt, h);
            } else {
                GlobalFree(h);
            }
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void dummy_paint(im_window *w, im_canvas *c) { (void)w; (void)c; }

static int test_live_clipboard(void) {
    /* A. Bound window, unbound, closed owner, empty vs absent, UTF-8 boundary truncation & retry-after-replacement */
    im_window win = { .title = L"ClipOwner", .width = 160, .height = 120, .paint = dummy_paint };
    CHECK(im_window_open(&win, false), "open clipboard owner window");

    im_host h_bound = {0};
    im_win_host_init(&h_bound, &win);
    CHECK(im_win_host_add_clipboard(&h_bound), "attach clipboard to bound host");

    CHECK(im_host_clipboard_set_utf8(&h_bound, "", 0) == IM_HOST_OK, "set empty text");
    size_t out_len = 99;
    CHECK(im_host_clipboard_get_utf8(&h_bound, NULL, 0, &out_len) == IM_HOST_OK && out_len == 0,
          "query empty text len == 0");
    char small_buf[8] = "abcdefg";
    CHECK(im_host_clipboard_get_utf8(&h_bound, small_buf, sizeof(small_buf), &out_len) == IM_HOST_OK &&
          out_len == 0 && small_buf[0] == '\0', "read empty text");

    CHECK(OpenClipboard(win.state->native) && EmptyClipboard() && CloseClipboard(), "empty clipboard");
    CHECK(im_host_clipboard_get_utf8(&h_bound, NULL, 0, &out_len) == IM_HOST_FAILED &&
          im_clipboard_last_error() == IM_CLIPBOARD_ERR_NO_DATA, "absent text reports NO_DATA");

    /* Multi-byte UTF-8 boundary truncation: 4-byte emoji in 4-byte buffer must NOT split UTF-8! */
    const char *emoji = "\xF0\x9F\x98\x80";
    CHECK(im_host_clipboard_set_utf8(&h_bound, emoji, 4) == IM_HOST_OK, "set 4-byte emoji");
    char b4[4] = { 'x', 'y', 'z', 'w' };
    CHECK(im_host_clipboard_get_utf8(&h_bound, b4, sizeof(b4), &out_len) == IM_HOST_OK &&
          out_len == 4 && b4[0] == '\0', "4-byte buffer does not split 4-byte UTF-8 emoji");
    char b5[5] = {0};
    CHECK(im_host_clipboard_get_utf8(&h_bound, b5, sizeof(b5), &out_len) == IM_HOST_OK &&
          out_len == 4 && str_eq(b5, emoji), "5-byte buffer receives full 4-byte emoji + NUL");

    /* Exact capacity, truncation, and retry-after-replacement */
    const char *s1 = "hello-world";
    CHECK(im_host_clipboard_set_utf8(&h_bound, s1, cstr_len(s1)) == IM_HOST_OK, "set s1");
    CHECK(im_host_clipboard_get_utf8(&h_bound, NULL, 0, &out_len) == IM_HOST_OK && out_len == 11, "query s1 len");
    char exact[12];
    CHECK(im_host_clipboard_get_utf8(&h_bound, exact, sizeof(exact), &out_len) == IM_HOST_OK &&
          out_len == 11 && str_eq(exact, s1), "exact capacity read");
    const char *s2 = "much-longer-replacement-\xF0\x9F\x98\x80";
    CHECK(im_clipboard_set_text(NULL, s2, cstr_len(s2)), "replace with longer text");
    CHECK(im_host_clipboard_get_utf8(&h_bound, exact, sizeof(exact), &out_len) == IM_HOST_OK &&
          out_len == cstr_len(s2) && out_len >= sizeof(exact), "retry sees new longer length");
    char retry_buf[64];
    CHECK(im_host_clipboard_get_utf8(&h_bound, retry_buf, sizeof(retry_buf), &out_len) == IM_HOST_OK &&
          out_len == cstr_len(s2) && str_eq(retry_buf, s2), "reallocated retry reads exact new text");

    /* Close owner window -> host still works via per-op HWND_MESSAGE fallback */
    CHECK(im_window_close(&win), "close clipboard owner window");
    CHECK(im_host_clipboard_set_utf8(&h_bound, "after-close", 11) == IM_HOST_OK, "set after owner close");
    CHECK(im_host_clipboard_get_utf8(&h_bound, retry_buf, sizeof(retry_buf), &out_len) == IM_HOST_OK &&
          str_eq(retry_buf, "after-close"), "get after owner close");

    /* B. Mixed clipboard with long non-ASCII registered name, CF_BITMAP, CF_UNICODETEXT, and delayed-render owner */
    HINSTANCE inst = GetModuleHandleW(NULL);
    WNDCLASSEXW dwc = { .cbSize = sizeof(dwc), .lpfnWndProc = delayed_owner_proc, .hInstance = inst, .lpszClassName = L"ImClipDelayedTest" };
    RegisterClassExW(&dwc);
    HWND d_hwnd = CreateWindowExW(0, L"ImClipDelayedTest", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, inst, NULL);
    CHECK(d_hwnd != NULL, "create delayed-render owner");

    /* Long non-ASCII registered format name (> 150 UTF-8 bytes) */
    char long_name[220];
    const char *pfx = "ImpossibleSDK.Long.";
    size_t lp = 0;
    for (size_t i = 0; pfx[i]; i++) long_name[lp++] = pfx[i];
    for (int r = 0; r < 50; r++) { long_name[lp++] = (char)0xE4; long_name[lp++] = (char)0xB8; long_name[lp++] = (char)0xAD; }
    long_name[lp] = '\0'; /* 19 + 150 = 169 UTF-8 bytes, 69 WCHARs */
    WCHAR wlong[128];
    size_t wl = 0;
    for (size_t i = 0; pfx[i]; i++) wlong[wl++] = (WCHAR)(uint8_t)pfx[i];
    for (int r = 0; r < 50; r++) wlong[wl++] = (WCHAR)0x4E2Du;
    wlong[wl] = 0;
    UINT long_fmt = RegisterClipboardFormatW(wlong);
    CHECK(long_fmt != 0u, "register long non-ASCII format");
    g_delayed_fmt = RegisterClipboardFormatW(L"ImpossibleSDK.DelayedRenderTest");
    CHECK(g_delayed_fmt != 0u, "register delayed format");
    g_delayed_render_calls = 0;

    HGLOBAL h_long = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, 7);
    uint8_t *rp = (uint8_t *)GlobalLock(h_long);
    for (int i = 0; i < 7; i++) rp[i] = (uint8_t)(0x40 + i);
    GlobalUnlock(h_long);
    uint32_t bmp_px[16] = {0};
    HBITMAP h_bmp = CreateBitmap(4, 4, 1, 32, bmp_px);
    CHECK(h_bmp != NULL, "create 4x4 bitmap");
    HGLOBAL h_txt = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, 4);
    uint8_t *tp = (uint8_t *)GlobalLock(h_txt);
    im_clip_wr16(tp, 'Z'); im_clip_wr16(tp + 2, 0);
    GlobalUnlock(h_txt);

    CHECK(OpenClipboard(d_hwnd) && EmptyClipboard(), "open+empty delayed owner");
    CHECK(SetClipboardData(long_fmt, h_long) != NULL, "publish long_fmt");
    CHECK(SetClipboardData(g_delayed_fmt, NULL) == NULL, "publish delayed format with NULL handle");
    CHECK(SetClipboardData(CF_BITMAP, h_bmp) != NULL, "publish CF_BITMAP");
    CHECK(SetClipboardData(CF_UNICODETEXT, h_txt) != NULL, "publish CF_UNICODETEXT");
    CloseClipboard();

    UINT win_ids[32];
    size_t win_n = 0;
    CHECK(OpenClipboard(d_hwnd), "open independent enum");
    for (UINT f = EnumClipboardFormats(0); f != 0 && win_n < 32; f = EnumClipboardFormats(f)) win_ids[win_n++] = f;
    CloseClipboard();

    im_clipboard_format_info *fmts = NULL;
    size_t fcount = 0;
    CHECK(im_clipboard_list_formats(NULL, &fmts, &fcount), "list_formats");
    CHECK(g_delayed_render_calls == 0, "list_formats did NOT trigger WM_RENDERFORMAT on delayed owner");
    CHECK(fcount == win_n, "list_formats count equals Windows EnumClipboardFormats");
    bool saw_long = false, saw_delayed = false, saw_bmp = false, saw_txt = false;
    for (size_t i = 0; i < fcount; i++) {
        CHECK(fmts[i].id == win_ids[i], "format ID matches Windows order");
        CHECK(!fmts[i].size_available && fmts[i].size_bytes == 0, "non-materializing enum leaves size_available=false");
        if (fmts[i].id == long_fmt) { CHECK(str_eq(fmts[i].name, long_name), "complete long non-ASCII format name preserved"); saw_long = true; }
        else if (fmts[i].id == g_delayed_fmt) { CHECK(str_eq(fmts[i].name, "ImpossibleSDK.DelayedRenderTest"), "delayed format name"); saw_delayed = true; }
        else if (fmts[i].id == CF_BITMAP) { CHECK(str_eq(fmts[i].name, "CF_BITMAP"), "CF_BITMAP name"); saw_bmp = true; }
        else if (fmts[i].id == CF_UNICODETEXT) { CHECK(str_eq(fmts[i].name, "CF_UNICODETEXT"), "CF_UNICODETEXT name"); saw_txt = true; }
    }
    CHECK(saw_long && saw_delayed && saw_bmp && saw_txt, "all four mixed formats observed");
    im_clipboard_free(fmts);

    /* Explicit size queries: CF_BITMAP unavailable, long_fmt & CF_UNICODETEXT available, delayed triggers render once */
    size_t qsz = 99;
    bool qavail = true;
    CHECK(im_clipboard_get_format_size(NULL, CF_BITMAP, &qsz, &qavail) && !qavail && qsz == 0, "CF_BITMAP size unavailable");
    CHECK(im_clipboard_get_format_size(NULL, long_fmt, &qsz, &qavail) && qavail && qsz >= 7, "long_fmt size available");
    CHECK(im_clipboard_get_format_size(NULL, CF_UNICODETEXT, &qsz, &qavail) && qavail && qsz >= 4, "CF_UNICODETEXT size available");
    CHECK(im_clipboard_get_format_size(NULL, g_delayed_fmt, &qsz, &qavail) && qavail && qsz >= 11 && g_delayed_render_calls == 1,
          "explicit size query on delayed format materializes once");
    DestroyWindow(d_hwnd);

    /* C. Live OS malformed CF_HDROP blocks (zero-initialized, non-zero tail on missing terminator) */
    im_window win2 = { .title = L"MalOwner", .width = 120, .height = 100, .paint = dummy_paint };
    CHECK(im_window_open(&win2, false), "open mal owner");
    uint8_t mal1[12] = {0};
    uint8_t mal2[24] = {0}; im_clip_wr32(mal2, 999u); im_clip_wr32(mal2 + 16, 1u);
    uint8_t mal3[32];
    for (int i = 0; i < 32; i++) mal3[i] = 0x41u; /* non-zero filler so GlobalSize rounding never supplies NUL */
    im_clip_wr32(mal3, 20u); im_clip_wr32(mal3 + 16, 1u); im_clip_wr16(mal3 + 20, 'X'); im_clip_wr16(mal3 + 22, 0);
    const uint8_t *mals[3] = { mal1, mal2, mal3 };
    const size_t mal_sz[3] = { sizeof(mal1), sizeof(mal2), sizeof(mal3) };
    for (int i = 0; i < 3; i++) {
        HGLOBAL hm = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, mal_sz[i]);
        size_t full_sz = (size_t)GlobalSize(hm);
        uint8_t *mp = (uint8_t *)GlobalLock(hm);
        if (i == 2) { for (size_t k = 0; k < full_sz; k++) mp[k] = 0x41u; }
        for (size_t k = 0; k < mal_sz[i]; k++) mp[k] = mals[i][k];
        GlobalUnlock(hm);
        CHECK(OpenClipboard(win2.state->native) && EmptyClipboard() && SetClipboardData(CF_HDROP, hm) != NULL && CloseClipboard(),
              "publish malformed CF_HDROP");
        im_clipboard_files files = { .paths = (char **)(uintptr_t)1, .count = 99 };
        CHECK(!im_clipboard_get_files(&win2, &files), "public get_files refuses malformed OS block");
        CHECK(im_clipboard_last_error() == IM_CLIPBOARD_ERR_MALFORMED && files.paths == NULL && files.count == 0,
              "malformed OS block reports MALFORMED and clears output");
    }

    /* D. Private format + plain-text fallback + zero-padding check + 3-stage fault injection */
    const uint8_t priv_payload[5] = { 0x00, 0x11, 0x22, 0xFF, 0x42 };
    CHECK(im_clipboard_set_private_with_text(&win2, "ImpossibleSDK.PrivateTest",
                                             priv_payload, sizeof(priv_payload),
                                             "plain-fallback", 14),
          "set private with text");
    uint8_t *got_priv = NULL;
    size_t got_priv_len = 0;
    CHECK(im_clipboard_get_private(&win2, "ImpossibleSDK.PrivateTest", &got_priv, &got_priv_len), "get private");
    CHECK(got_priv_len >= sizeof(priv_payload), "private len");
    for (size_t i = 0; i < sizeof(priv_payload); i++) CHECK(got_priv[i] == priv_payload[i], "private bytes match");
    for (size_t i = sizeof(priv_payload); i < got_priv_len; i++) CHECK(got_priv[i] == 0u, "trailing allocation padding is zeroed");
    im_clipboard_free(got_priv);
    char *got_txt = NULL;
    size_t got_txt_len = 0;
    CHECK(im_clipboard_get_text(&win2, &got_txt, &got_txt_len) && got_txt_len == 14 && str_eq(got_txt, "plain-fallback"),
          "plain-text fallback readable");
    im_clipboard_free(got_txt);

    /* Stage 1: prep failure before EmptyClipboard preserves prior clipboard */
    CHECK(im_clipboard_set_text(&win2, "prior-intact", 12), "seed prior-intact");
    im_win_clipboard_test_fail_stage(1);
    CHECK(!im_clipboard_set_private_with_text(&win2, "ImpossibleSDK.PrivateTest", priv_payload, 5, "new", 3),
          "stage 1 prep fail returns false");
    CHECK(im_clipboard_get_text(&win2, &got_txt, &got_txt_len) && str_eq(got_txt, "prior-intact"),
          "prior clipboard survives prep failure");
    im_clipboard_free(got_txt);

    /* Stage 2: 1st SetClipboardData fails -> IM_CLIPBOARD_ERR_SYSTEM */
    im_win_clipboard_test_fail_stage(2);
    CHECK(!im_clipboard_set_private_with_text(&win2, "ImpossibleSDK.PrivateTest", priv_payload, 5, "new", 3) &&
          im_clipboard_last_error() == IM_CLIPBOARD_ERR_SYSTEM,
          "stage 2 first SetClipboardData fail reports SYSTEM");

    /* Stage 3: leave partial publication on clipboard for independent-process reader verification */
    im_win_clipboard_test_fail_stage(3);
    CHECK(!im_clipboard_set_private_with_text(&win2, "ImpossibleSDK.PrivateTest", priv_payload, 5, "new", 3) &&
          im_clipboard_last_error() == IM_CLIPBOARD_ERR_PARTIAL,
          "stage 3 second SetClipboardData fail reports PARTIAL");

    CHECK(im_window_close(&win2), "close mal owner");
    write_str("test-clipboard live OK\n");
    return 0;
}

static bool utf8_to_wpath(const char *path, WCHAR *wpath, size_t wcap) {
    if (!path || !wpath || wcap == 0u) return false;
    size_t n = cstr_len(path);
    uint8_t bytes[1024];
    size_t out_b = 0u;
    if (im_clip_utf8_to_utf16_bytes(path, n, bytes, sizeof(bytes), &out_b) != IM_CLIP_PARSE_OK) return false;
    size_t units = out_b / 2u;
    if (units > wcap) return false;
    for (size_t i = 0; i < units; i++) wpath[i] = (WCHAR)im_clip_rd16(bytes + i * 2u);
    return true;
}

static bool read_all_file(const char *path, uint8_t **out_buf, size_t *out_len) {
    WCHAR wpath[512];
    if (!utf8_to_wpath(path, wpath, 512)) return false;
    HANDLE f = CreateFileW(wpath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz = {0};
    if (!GetFileSizeEx(f, &sz) || sz.QuadPart < 0 || (uint64_t)sz.QuadPart > IM_CLIP_MAX_BYTES) {
        CloseHandle(f);
        return false;
    }
    HANDLE heap = GetProcessHeap();
    size_t len = (size_t)sz.QuadPart;
    uint8_t *buf = (uint8_t *)HeapAlloc(heap, 0, len > 0 ? len : 1u);
    if (!buf) { CloseHandle(f); return false; }
    size_t got = 0;
    while (got < len) {
        DWORD chunk = (DWORD)((len - got) > (1u << 24) ? (1u << 24) : (len - got));
        DWORD rd = 0;
        if (!ReadFile(f, buf + got, chunk, &rd, NULL) || rd == 0) {
            HeapFree(heap, 0, buf);
            CloseHandle(f);
            return false;
        }
        got += rd;
    }
    CloseHandle(f);
    *out_buf = buf;
    *out_len = len;
    return true;
}

static bool write_all_file(const char *path, const uint8_t *buf, size_t len) {
    WCHAR wpath[512];
    if (!utf8_to_wpath(path, wpath, 512)) return false;
    HANDLE f = CreateFileW(wpath, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return false;
    size_t put = 0;
    while (put < len) {
        DWORD chunk = (DWORD)((len - put) > (1u << 24) ? (1u << 24) : (len - put));
        DWORD wr = 0;
        if (!WriteFile(f, buf + put, chunk, &wr, NULL) || wr == 0) {
            CloseHandle(f);
            return false;
        }
        put += wr;
    }
    CloseHandle(f);
    return true;
}

static uint32_t parse_u32(const char *s) {
    uint32_t v = 0;
    while (s && *s >= '0' && *s <= '9') { v = v * 10u + (uint32_t)(*s - '0'); s++; }
    return v;
}

int im_main(void) {
    int argc = 0;
    char **argv = im_args(&argc);
    int rc = 0;

    if (argc >= 2) {
        /* Refuse EVERY mutating/live helper mode unless IMPOSSIBLE_LIVE_CLIPBOARD=1 is explicitly set. */
        if (!live_clipboard_opt_in()) {
            write_str("REFUSED: set IMPOSSIBLE_LIVE_CLIPBOARD=1 to run mutating clipboard tests\n");
            if (argv) im_args_free(argv);
            return 77;
        }
        if (str_eq(argv[1], "--live-clipboard")) {
            rc = test_live_clipboard();
        } else if (argc >= 3 && str_eq(argv[1], "--verify-partial")) {
            /* Independent-process verification of stage 3 partial publication: private payload matches, text absent. */
            const uint8_t want[5] = { 0x00, 0x11, 0x22, 0xFF, 0x42 };
            uint8_t *got = NULL;
            size_t glen = 0;
            bool ok = im_clipboard_get_private(NULL, argv[2], &got, &glen) && glen >= 5;
            if (ok) {
                for (size_t i = 0; i < 5; i++) if (got[i] != want[i]) ok = false;
                for (size_t i = 5; i < glen; i++) if (got[i] != 0u) ok = false;
            }
            im_clipboard_free(got);
            char *txt = NULL;
            size_t tlen = 0;
            if (im_clipboard_get_text(NULL, &txt, &tlen) || im_clipboard_last_error() != IM_CLIPBOARD_ERR_NO_DATA) {
                im_clipboard_free(txt);
                ok = false;
            }
            rc = ok ? 0 : 71;
        } else if (argc >= 3 && str_eq(argv[1], "--write-text-file")) {
            uint8_t *buf = NULL;
            size_t len = 0;
            if (!read_all_file(argv[2], &buf, &len)) rc = 10;
            else {
                im_host h = {0};
                im_win_host_init(&h, NULL);
                if (!im_win_host_add_clipboard(&h)) rc = 11;
                else rc = (im_host_clipboard_set_utf8(&h, (const char *)buf, len) == IM_HOST_OK) ? 0 : 12;
                HeapFree(GetProcessHeap(), 0, buf);
            }
        } else if (argc >= 3 && str_eq(argv[1], "--read-text-file")) {
            im_host h = {0};
            im_win_host_init(&h, NULL);
            size_t need = 0;
            if (!im_win_host_add_clipboard(&h)) rc = 20;
            else if (im_host_clipboard_get_utf8(&h, NULL, 0, &need) != IM_HOST_OK) rc = 21;
            else {
                HANDLE heap = GetProcessHeap();
                char *buf = (char *)HeapAlloc(heap, 0, need + 1u);
                if (!buf) rc = 22;
                else {
                    size_t got = 0;
                    im_host_result r = im_host_clipboard_get_utf8(&h, buf, need + 1u, &got);
                    rc = (r == IM_HOST_OK && got == need && write_all_file(argv[2], (const uint8_t *)buf, got)) ? 0 : 23;
                    HeapFree(heap, 0, buf);
                }
            }
        } else if (argc >= 3 && str_eq(argv[1], "--write-files-from")) {
            uint8_t *raw = NULL;
            size_t len = 0;
            if (!read_all_file(argv[2], &raw, &len)) rc = 30;
            else {
                const char *paths[32];
                size_t n = 0, start = 0;
                for (size_t i = 0; i <= len && n < 32; i++) {
                    if (i == len || raw[i] == '\n') {
                        size_t end = i;
                        if (end > start && raw[end - 1] == '\r') end--;
                        if (end > start) {
                            char *p = (char *)HeapAlloc(GetProcessHeap(), 0, (end - start) + 1u);
                            for (size_t k = 0; k < end - start; k++) p[k] = (char)raw[start + k];
                            p[end - start] = '\0';
                            paths[n++] = p;
                        }
                        start = i + 1;
                    }
                }
                bool ok = im_clipboard_set_files(NULL, paths, n);
                for (size_t i = 0; i < n; i++) HeapFree(GetProcessHeap(), 0, (void *)paths[i]);
                HeapFree(GetProcessHeap(), 0, raw);
                rc = ok ? 0 : 31;
            }
        } else if (argc >= 3 && str_eq(argv[1], "--read-files-to")) {
            im_clipboard_files files = {0};
            if (!im_clipboard_get_files(NULL, &files)) rc = 40;
            else {
                size_t total = 0;
                for (size_t i = 0; i < files.count; i++) total += cstr_len(files.paths[i]) + 1u;
                uint8_t *out = (uint8_t *)HeapAlloc(GetProcessHeap(), 0, total > 0 ? total : 1u);
                size_t pos = 0;
                for (size_t i = 0; i < files.count; i++) {
                    size_t l = cstr_len(files.paths[i]);
                    for (size_t k = 0; k < l; k++) out[pos++] = (uint8_t)files.paths[i][k];
                    out[pos++] = '\n';
                }
                rc = write_all_file(argv[2], out, pos) ? 0 : 41;
                HeapFree(GetProcessHeap(), 0, out);
                im_clipboard_files_free(&files);
            }
        } else if (argc >= 4 && str_eq(argv[1], "--hold-ms")) {
            uint32_t ms = parse_u32(argv[2]);
            im_window win = { .title = L"Hold", .width = 64, .height = 64, .paint = dummy_paint };
            if (!im_window_open(&win, false)) rc = 50;
            else if (!OpenClipboard(win.state->native)) { im_window_close(&win); rc = 51; }
            else {
                write_all_file(argv[3], (const uint8_t *)"ready", 5);
                Sleep(ms);
                CloseClipboard();
                im_window_close(&win);
                rc = 0;
            }
        } else if (argc >= 4 && str_eq(argv[1], "--reject-malformed-and-wait")) {
            /* Publish malformed CF_HDROP, reject via public im_clipboard_get_files, then stay alive until done_file
               so an independent process proves the clipboard was unlocked while this reader is still running. */
            im_window win = { .title = L"MalHold", .width = 80, .height = 80, .paint = dummy_paint };
            WCHAR wdone[512];
            if (!utf8_to_wpath(argv[3], wdone, 512) || !im_window_open(&win, false)) {
                rc = 72;
            } else {
                uint8_t mal[24] = {0};
                im_clip_wr32(mal, 999u);
                im_clip_wr32(mal + 16, 1u);
                HGLOBAL hm = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(mal));
                uint8_t *mp = hm ? (uint8_t *)GlobalLock(hm) : NULL;
                bool pub = false;
                if (mp) {
                    for (size_t k = 0; k < sizeof(mal); k++) mp[k] = mal[k];
                    GlobalUnlock(hm);
                    if (OpenClipboard(win.state->native) && EmptyClipboard() && SetClipboardData(CF_HDROP, hm) != NULL) {
                        CloseClipboard();
                        pub = true;
                    } else {
                        CloseClipboard();
                        GlobalFree(hm);
                    }
                }
                im_clipboard_files files = { .paths = (char **)(uintptr_t)1, .count = 99 };
                bool rej = pub && !im_clipboard_get_files(&win, &files) &&
                           im_clipboard_last_error() == IM_CLIPBOARD_ERR_MALFORMED &&
                           files.paths == NULL && files.count == 0;
                if (!rej) {
                    rc = 73;
                } else {
                    write_all_file(argv[2], (const uint8_t *)"rejected", 8);
                    uint64_t t0 = now_ms();
                    while (GetFileAttributesW(wdone) == INVALID_FILE_ATTRIBUTES) {
                        if (now_ms() - t0 > 15000u) { rc = 74; break; }
                        Sleep(5);
                    }
                }
                im_window_close(&win);
            }
        } else if (argc >= 4 && str_eq(argv[1], "--wait-then-try-set-text")) {
            /* Already-running contender waits for holder's ready file, then immediately contends for clipboard. */
            uint64_t wait_start = now_ms();
            WCHAR wready[512];
            if (!utf8_to_wpath(argv[2], wready, 512)) { rc = 62; }
            else {
                while (GetFileAttributesW(wready) == INVALID_FILE_ATTRIBUTES) {
                    if (now_ms() - wait_start > 10000u) { rc = 61; break; }
                    Sleep(1);
                }
            }
            if (rc == 0) {
                uint64_t t0 = now_ms();
                bool ok = im_clipboard_set_text(NULL, argv[3], cstr_len(argv[3]));
                uint64_t dt = now_ms() - t0;
                if (ok) { write_str("OK "); write_u64(dt); write_str("\n"); rc = 0; }
                else { write_str("ERR "); write_str(im_clipboard_error_name(im_clipboard_last_error())); write_str(" "); write_u64(dt); write_str("\n"); rc = 60; }
            }
        } else if (argc >= 3 && str_eq(argv[1], "--try-set-text")) {
            uint64_t t0 = now_ms();
            bool ok = im_clipboard_set_text(NULL, argv[2], cstr_len(argv[2]));
            uint64_t dt = now_ms() - t0;
            if (ok) { write_str("OK "); write_u64(dt); write_str("\n"); rc = 0; }
            else { write_str("ERR "); write_str(im_clipboard_error_name(im_clipboard_last_error())); write_str(" "); write_u64(dt); write_str("\n"); rc = 60; }
        } else {
            rc = 78;
        }
        if (argv) im_args_free(argv);
        return rc;
    }

    if (argv) im_args_free(argv);
    if (run_shared_pure_clipboard_tests() != 0) return 1;
    if (test_pure_host_adapter() != 0) return 2;
    write_str("test-clipboard pure OK\n");
    return 0;
}
