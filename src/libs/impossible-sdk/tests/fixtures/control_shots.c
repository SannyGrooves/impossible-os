/* Draws every case of the reference program (16 button/accent cases and 10
   radius probes) and writes the raw BGRA pixels to standard output. Seven
   8-hex-digit ARGB accent shades may be passed on the command line (matching
   cases.json["accents"]); otherwise accents.h supplies the defaults. */
#include <impossible/base.h>
#include <windows.h>
#include "button.h"
#include "controls/listview.h"
#include "controls/textbox.h"
#include "controls/toggle.h"
#include "controls/tooltip.h"
#include "controls/title_bar.h"
#include "../../samples/gallery/caption_dump.h"
#include "controls/menu.h"
#include "controls/content_dialog.h"
#include "menu_flyout.h"
#include "font.h"
#include "text.h"
#include "gradient.h"
#include "layer.h"
#include "layout.h"
#include "path.h"
#include "shadow.h"
#include "states.h"
#include "tree.h"
#include "accents.h"
#include "path_theme_shots.h"

enum { MAX_W = 160, MAX_H = 128 };
static uint32_t pixels[MAX_W * MAX_H];
static uint32_t big_pixels[1260 * 1080];

static int hex_digit(wchar_t c) {
    if (c >= L'0' && c <= L'9') return c - L'0';
    if (c >= L'A' && c <= L'F') return 10 + (c - L'A');
    if (c >= L'a' && c <= L'f') return 10 + (c - L'a');
    return -1;
}

/* Returns 1 if 7 valid accent args were parsed, 0 if no args were passed, -1 if malformed. */
static int parse_accents(uint32_t out[7]) {
    const wchar_t *p = GetCommandLineW();
    if (!p) return 0;
    /* Skip executable name (quoted or unquoted). */
    while (*p == L' ' || *p == L'\t') p++;
    if (*p == L'"') {
        p++;
        while (*p && *p != L'"') p++;
        if (*p == L'"') p++;
    } else {
        while (*p && *p != L' ' && *p != L'\t') p++;
    }
    while (*p == L' ' || *p == L'\t') p++;
    if (!*p) return 0;
    uint32_t parsed[7];
    for (int i = 0; i < 7; i++) {
        while (*p == L' ' || *p == L'\t') p++;
        uint32_t value = 0;
        for (int j = 0; j < 8; j++) {
            int d = hex_digit(p[j]);
            if (d < 0) return -1;
            value = (value << 4) | (uint32_t)d;
        }
        p += 8;
        if (*p && *p != L' ' && *p != L'\t') return -1;
        parsed[i] = value;
    }
    while (*p == L' ' || *p == L'\t') p++;
    if (*p) return -1;
    for (int i = 0; i < 7; i++) out[i] = parsed[i];
    return 1;
}

static bool write_all(HANDLE out, const void *data, size_t size) {
    const uint8_t *bytes = (const uint8_t *)data;
    while (size > 0) {
        DWORD chunk = size > 65536 ? 65536 : (DWORD)size;
        DWORD done = 0;
        if (!WriteFile(out, bytes, chunk, &done, NULL) || done == 0) return false;
        bytes += done;
        size -= done;
    }
    return true;
}

bool gallery_page_title_bar(im_surface *surface, const im_font *font, im_allocator alloc,
                            const im_title_bar_options *example, im_engine_state *actual,
                            bool (*inspect)(im_title_bar *bar));

static uint8_t shot_arena[4 * 1024 * 1024];
static size_t shot_arena_used = 0;

static void *sa_alloc(void *ctx, size_t size) {
    (void)ctx;
    size = (size + 7u) & ~(size_t)7u;
    if (shot_arena_used + size > sizeof(shot_arena)) return NULL;
    void *p = &shot_arena[shot_arena_used];
    shot_arena_used += size;
    return p;
}

static void *sa_realloc(void *ctx, void *ptr, size_t old_size, size_t new_size) {
    void *n = sa_alloc(ctx, new_size);
    if (!n) return NULL;
    if (ptr && old_size > 0) {
        size_t c = old_size < new_size ? old_size : new_size;
        uint8_t *d = (uint8_t *)n;
        const uint8_t *s = (const uint8_t *)ptr;
        for (size_t i = 0; i < c; i++) d[i] = s[i];
    }
    return n;
}

static void sa_free(void *ctx, void *ptr, size_t size) {
    (void)ctx; (void)ptr; (void)size;
}

static int emit_clip_shots(HANDLE out) {
    static uint32_t big[192 * 192];
    static const struct { int num, den; } scales[4] = {{1, 1}, {3, 2}, {2, 1}, {3, 1}};
    im_allocator alloc = {sa_alloc, sa_realloc, sa_free, NULL};
    im_radii sq = {0, 0, 0, 0};

    /* 1. Oversized white fill clipped to rounded 48x48 r=8 centered in 64x64 at 100%, 150%, 200%, 300%. */
    for (int i = 0; i < 4; i++) {
        int w = 64 * scales[i].num / scales[i].den;
        int h = 64 * scales[i].num / scales[i].den;
        int bw = 48 * scales[i].num / scales[i].den;
        int bh = 48 * scales[i].num / scales[i].den;
        int left = (w - bw) / 2, top = (h - bh) / 2;
        im_fixed sc = (im_fixed)((int64_t)IM_ONE * scales[i].num / scales[i].den);
        im_fixed rad = (im_fixed)(8LL * sc);
        im_surface s = {big, w, h, w, {IM_DARK, {0}}, sc, NULL, NULL, NULL, false};
        for (int p = 0; p < w * h; p++) big[p] = 0;
        shot_arena_used = 0;
        im_layer_ctx ctx;
        if (!im_layer_init(&ctx, &s, alloc, sizeof(shot_arena))) return 1;
        if (!im_layer_push_clip_rounded(&ctx, (im_rect){left * IM_ONE, top * IM_ONE, (left + bw) * IM_ONE, (top + bh) * IM_ONE}, (im_radii){rad, rad, rad, rad})) return 1;
        im_fill_argb(&s, (im_rect){0, 0, w * IM_ONE, h * IM_ONE}, sq, 0xFFFFFFFF);
        im_layer_pop_clip(&ctx);
        im_layer_destroy(&ctx);
        if (!write_all(out, big, (size_t)w * (size_t)h * 4)) return 1;
    }

    /* 2. Clip + group-opacity scene at 100%, 150%, 200%, 300% (64x64 logical). */
    for (int i = 0; i < 4; i++) {
        int w = 64 * scales[i].num / scales[i].den;
        int h = 64 * scales[i].num / scales[i].den;
        im_fixed sc = (im_fixed)((int64_t)IM_ONE * scales[i].num / scales[i].den);
        im_fixed rad = (im_fixed)(8LL * sc);
        im_surface s = {big, w, h, w, {IM_DARK, {0}}, sc, NULL, NULL, NULL, false};
        for (int p = 0; p < w * h; p++) big[p] = 0x00202020;
        shot_arena_used = 0;
        im_layer_ctx ctx;
        if (!im_layer_init(&ctx, &s, alloc, sizeof(shot_arena))) return 1;
        im_rect clip_r = {(im_fixed)(12LL * sc), (im_fixed)(12LL * sc), (im_fixed)(52LL * sc), (im_fixed)(52LL * sc)};
        if (!im_layer_push_clip_rounded(&ctx, clip_r, (im_radii){rad, rad, rad, rad})) return 1;
        im_fill_argb(&s, (im_rect){0, 0, w * IM_ONE, h * IM_ONE}, sq, 0xFF183048);
        if (im_layer_push(&ctx, clip_r, 128u, false, sq) != IM_LAYER_OK) return 1;
        im_fill_argb(&s, (im_rect){(im_fixed)(16LL * sc), (im_fixed)(16LL * sc), (im_fixed)(40LL * sc), (im_fixed)(40LL * sc)}, sq, 0xFFFF0000);
        im_fill_argb(&s, (im_rect){(im_fixed)(24LL * sc), (im_fixed)(24LL * sc), (im_fixed)(48LL * sc), (im_fixed)(48LL * sc)}, sq, 0xFF0000FF);
        im_layer_pop(&ctx);
        im_layer_pop_clip(&ctx);
        im_layer_destroy(&ctx);
        if (!write_all(out, big, (size_t)w * (size_t)h * 4)) return 1;
    }

    /* 3. WinUI-matched rounded-clip + 0.5 opacity scene (oversized left-red + right-blue halves clipped by r=8 Border)
          at 100%, 150%, 200%, 300%, compared pixel-by-pixel against live WinUI in tests/test_live.py. */
    for (int i = 0; i < 4; i++) {
        int w = 64 * scales[i].num / scales[i].den;
        int h = 64 * scales[i].num / scales[i].den;
        im_fixed sc = (im_fixed)((int64_t)IM_ONE * scales[i].num / scales[i].den);
        im_fixed rad = (im_fixed)(8LL * sc);
        im_surface s = {big, w, h, w, {IM_DARK, {0}}, sc, NULL, NULL, NULL, false};
        for (int p = 0; p < w * h; p++) big[p] = 0x00202020;
        shot_arena_used = 0;
        im_layer_ctx ctx;
        if (!im_layer_init(&ctx, &s, alloc, sizeof(shot_arena))) return 1;
        im_rect clip_r = {(im_fixed)(12LL * sc), (im_fixed)(12LL * sc), (im_fixed)(52LL * sc), (im_fixed)(52LL * sc)};
        if (!im_layer_push_clip_rounded(&ctx, clip_r, (im_radii){rad, rad, rad, rad})) return 1;
        im_fill_argb(&s, (im_rect){0, 0, w * IM_ONE, h * IM_ONE}, sq, 0xFF183048);
        if (im_layer_push(&ctx, clip_r, 128u, false, sq) != IM_LAYER_OK) return 1;
        im_fill_argb(&s, (im_rect){(im_fixed)(12LL * sc), (im_fixed)(12LL * sc), (im_fixed)(32LL * sc), (im_fixed)(52LL * sc)}, sq, 0xFF602020);
        im_fill_argb(&s, (im_rect){(im_fixed)(32LL * sc), (im_fixed)(12LL * sc), (im_fixed)(52LL * sc), (im_fixed)(52LL * sc)}, sq, 0xFF202060);
        im_layer_pop(&ctx);
        im_layer_pop_clip(&ctx);
        im_layer_destroy(&ctx);
        if (!write_all(out, big, (size_t)w * (size_t)h * 4)) return 1;
    }
    return 0;
}

static int emit_path_shots(HANDLE out) {
    static uint32_t buf[64 * 64];
    im_allocator alloc = {sa_alloc, sa_realloc, sa_free, NULL};
    im_radii sq = {0, 0, 0, 0};

    /* 1. Stroked Path: M 12,48 L 28,16 L 52,44 with Round start cap, Square end cap, Round join, thickness 6. */
    {
        for (int i = 0; i < 64 * 64; i++) buf[i] = 0x00202020u;
        im_surface s = {buf, 64, 64, 64, {IM_DARK, {0}}, IM_ONE, NULL, NULL, NULL, false};
        shot_arena_used = 0;
        im_path p;
        if (!im_path_init(&p, alloc, IM_FILL_EVEN_ODD)) return 1;
        im_path_move_to(&p, 12 * IM_ONE, 48 * IM_ONE);
        im_path_line_to(&p, 28 * IM_ONE, 16 * IM_ONE);
        im_path_line_to(&p, 52 * IM_ONE, 44 * IM_ONE);
        im_stroke_style st = {6 * IM_ONE, IM_CAP_ROUND, IM_CAP_SQUARE, IM_CAP_FLAT, IM_JOIN_ROUND, 10 * IM_ONE, NULL, 0u, 0};
        im_path_data pd = im_path_view(&p);
        if (!im_path_stroke_argb(&s, alloc, &pd, &st, 0xFFFFFFFFu)) return 1;
        im_path_destroy(&p);
        if (!write_all(out, buf, 64 * 64 * 4)) return 1;
    }

    /* 2. LinearGradientBrush on 48x32 centered Border in 64x64: (0,0)->(1,1) with translucent middle stop. */
    {
        for (int i = 0; i < 64 * 64; i++) buf[i] = 0x00202020u;
        im_surface s = {buf, 64, 64, 64, {IM_DARK, {0}}, IM_ONE, NULL, NULL, NULL, false};
        im_gradient_stop stops[3] = {
            {0, 0xFFFF2020u},
            {IM_ONE / 2, 0x8020FF20u},
            {IM_ONE, 0xFF2020FFu},
        };
        im_linear_gradient lg = {0, 0, IM_ONE, IM_ONE, IM_MAPPING_RELATIVE, IM_SPREAD_PAD, IM_GRAD_SPACE_SRGB, stops, 3u};
        im_gradient_fill_rect_linear(&s, (im_rect){8 * IM_ONE, 16 * IM_ONE, 56 * IM_ONE, 48 * IM_ONE}, sq, &lg);
        if (!write_all(out, buf, 64 * 64 * 4)) return 1;
    }

    /* 3. RadialGradientBrush on 48x32 centered Border: Center=(0.35,0.4), default Origin=(0.5,0.5), Rx=0.55, Ry=0.6,
          including translucent midpoint stop to discriminate straight vs premultiplied interpolation against live WinUI. */
    {
        for (int i = 0; i < 64 * 64; i++) buf[i] = 0x00202020u;
        im_surface s = {buf, 64, 64, 64, {IM_DARK, {0}}, IM_ONE, NULL, NULL, NULL, false};
        im_gradient_stop stops[3] = {
            {0, 0xFFFFFF40u},
            {IM_ONE / 2, 0x8020FF20u},
            {IM_ONE, 0xFF2040C0u},
        };
        im_radial_gradient rg = im_radial_gradient_default(stops, 3u);
        rg.center_x = (35 * IM_ONE + 50) / 100;
        rg.center_y = (40 * IM_ONE + 50) / 100;
        rg.radius_x = (55 * IM_ONE + 50) / 100;
        rg.radius_y = (60 * IM_ONE + 50) / 100;
        im_gradient_fill_rect_radial(&s, (im_rect){8 * IM_ONE, 16 * IM_ONE, 56 * IM_ONE, 48 * IM_ONE}, sq, &rg);
        if (!write_all(out, buf, 64 * 64 * 4)) return 1;
    }

    /* 4 & 5. Compiled <Path> filled and stroked with multi-stop theme brush AccentButtonBorderBrush in Light theme
       (compiled from tests/fixtures/path_theme_shots.xaml by tools/winui/templates.py -> path_theme_shots.h,
       rendered declaratively by im_states_draw_path_node with zero hand-authored brush/path tables). */
    {
        im_palette pal = {IM_LIGHT, {0}};
        shot_arena_used = 0;
        im_tree tree;
        if (!im_tree_init(&tree, alloc)) return 1;
        im_node *root = im_tree_instantiate_custom_template(
            &tree, &pal, &path_theme_shots_templates[0],
            path_theme_shots_tables.setters, path_theme_shots_tables.elements, path_theme_shots_tables.props, "root");
        if (!root) return 1;
        im_state_machine sm;
        im_states_init_custom(&sm, &path_theme_shots_templates[0], &path_theme_shots_tables, &pal);
        im_states_apply_to_tree(&sm, root, 0);
        im_layout_run(&tree, root, 64 * IM_ONE, 64 * IM_ONE, IM_ONE);
        im_node *pf = im_tree_find_by_name(root, "GradFillPath");
        im_node *ps = im_tree_find_by_name(root, "GradStrokePath");
        if (!pf || !ps) return 1;

        for (int i = 0; i < 64 * 64; i++) buf[i] = 0x00F3F3F3u;
        im_surface s = {buf, 64, 64, 64, pal, IM_ONE, NULL, NULL, NULL, false};
        if (!im_states_draw_path_node(&sm, pf, &s, alloc, NULL, 0)) return 1;
        if (!write_all(out, buf, 64 * 64 * 4)) return 1;

        for (int i = 0; i < 64 * 64; i++) buf[i] = 0x00F3F3F3u;
        if (!im_states_draw_path_node(&sm, ps, &s, alloc, NULL, 0)) return 1;
        if (!write_all(out, buf, 64 * 64 * 4)) return 1;
        im_tree_destroy_subtree(&tree, root);
    }
    return 0;
}

static int hex_digit_c(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    return -1;
}

static bool str_eq_c(const char *a, const char *b) {
    while (*a && *b) {
        if (*a != *b) return false;
        ++a; ++b;
    }
    return *a == *b;
}

static size_t str_len_c(const char *s) {
    size_t n = 0;
    while (s[n]) ++n;
    return n;
}

static bool copy_str_checked(char *dst, size_t cap, const char *src) {
    size_t i = 0;
    while (src[i]) {
        if (i + 1u >= cap) return false;
        dst[i] = src[i];
        ++i;
    }
    dst[i] = '\0';
    return true;
}

/* Decode lossless escaped strings (\\, \n, \r) used by --control-file for multiline/special text. */
static bool copy_str_unescaped_checked(char *dst, size_t cap, const char *src) {
    size_t o = 0;
    for (size_t i = 0; src[i]; ++i) {
        char ch = src[i];
        if (ch == '\\') {
            char nxt = src[i + 1u];
            if (nxt == 'n') { ch = '\n'; ++i; }
            else if (nxt == 'r') { ch = '\r'; ++i; }
            else if (nxt == '\\') { ch = '\\'; ++i; }
            else return false;
        }
        if (o + 1u >= cap) return false;
        dst[o++] = ch;
    }
    dst[o] = '\0';
    return true;
}

static bool utf8_to_utf16_checked(const char *s, wchar_t *out, size_t cap) {
    size_t n = 0;
    const unsigned char *p = (const unsigned char *)s;
    while (*p) {
        uint32_t cp = 0;
        if (*p < 0x80u) { cp = *p++; }
        else if ((*p & 0xE0u) == 0xC0u && (p[1] & 0xC0u) == 0x80u) {
            cp = ((uint32_t)(p[0] & 0x1Fu) << 6) | (uint32_t)(p[1] & 0x3Fu);
            if (cp < 0x80u) return false;
            p += 2;
        } else if ((*p & 0xF0u) == 0xE0u && (p[1] & 0xC0u) == 0x80u && (p[2] & 0xC0u) == 0x80u) {
            cp = ((uint32_t)(p[0] & 0x0Fu) << 12) | ((uint32_t)(p[1] & 0x3Fu) << 6) | (uint32_t)(p[2] & 0x3Fu);
            if (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu)) return false;
            p += 3;
        } else if ((*p & 0xF8u) == 0xF0u && (p[1] & 0xC0u) == 0x80u && (p[2] & 0xC0u) == 0x80u && (p[3] & 0xC0u) == 0x80u) {
            cp = ((uint32_t)(p[0] & 0x07u) << 18) | ((uint32_t)(p[1] & 0x3Fu) << 12) | ((uint32_t)(p[2] & 0x3Fu) << 6) | (uint32_t)(p[3] & 0x3Fu);
            if (cp < 0x10000u || cp > 0x10FFFFu) return false;
            p += 4;
        } else {
            return false;
        }
        if (cp <= 0xFFFFu) {
            if (n + 1u >= cap) return false;
            out[n++] = (wchar_t)cp;
        } else {
            if (n + 2u >= cap) return false;
            cp -= 0x10000u;
            out[n++] = (wchar_t)(0xD800u | (cp >> 10));
            out[n++] = (wchar_t)(0xDC00u | (cp & 0x3FFu));
        }
    }
    out[n] = L'\0';
    return true;
}

static bool parse_int_c(const char *s, int *out) {
    if (!s || !*s) return false;
    int sign = 1;
    if (*s == '-') { sign = -1; ++s; }
    if (!*s) return false;
    int64_t v = 0;
    while (*s) {
        if (*s < '0' || *s > '9') return false;
        v = v * 10 + (*s - '0');
        if (v > 1000000) return false;
        ++s;
    }
    *out = (int)(v * sign);
    return true;
}

/* Parse optional 7 accent hex args following a named flag (e.g. --stored-extra). */
static int parse_accents_after_flag(const wchar_t *flag, uint32_t out[7]) {
    const wchar_t *p = GetCommandLineW();
    if (!p) return 0;
    size_t flen = 0;
    while (flag[flen]) ++flen;
    while (*p) {
        while (*p == L' ' || *p == L'\t') ++p;
        if (!*p) return 0;
        const wchar_t *tok = p;
        if (*p == L'"') {
            ++p;
            while (*p && *p != L'"') ++p;
            if (*p == L'"') ++p;
        } else {
            while (*p && *p != L' ' && *p != L'\t') ++p;
        }
        size_t tlen = (size_t)(p - tok);
        if (tlen == flen) {
            bool match = true;
            for (size_t i = 0; i < flen; ++i) {
                if (tok[i] != flag[i]) { match = false; break; }
            }
            if (match) break;
        }
    }
    while (*p == L' ' || *p == L'\t') ++p;
    if (!*p) return 0;
    uint32_t parsed[7];
    for (int i = 0; i < 7; i++) {
        while (*p == L' ' || *p == L'\t') ++p;
        uint32_t value = 0;
        for (int j = 0; j < 8; j++) {
            int d = hex_digit(p[j]);
            if (d < 0) return -1;
            value = (value << 4) | (uint32_t)d;
        }
        p += 8;
        if (*p && *p != L' ' && *p != L'\t') return -1;
        parsed[i] = value;
    }
    while (*p == L' ' || *p == L'\t') ++p;
    if (*p) return -1;
    for (int i = 0; i < 7; i++) out[i] = parsed[i];
    return 1;
}

static bool extract_arg_after(const wchar_t *flag, wchar_t *out, size_t cap) {
    const wchar_t *p = GetCommandLineW();
    if (!p) return false;
    size_t flen = 0;
    while (flag[flen]) ++flen;
    while (*p) {
        while (*p == L' ' || *p == L'\t') ++p;
        if (!*p) return false;
        const wchar_t *tok = p;
        if (*p == L'"') {
            ++p;
            while (*p && *p != L'"') ++p;
            if (*p == L'"') ++p;
        } else {
            while (*p && *p != L' ' && *p != L'\t') ++p;
        }
        size_t tlen = (size_t)(p - tok);
        if (tlen == flen) {
            bool match = true;
            for (size_t i = 0; i < flen; ++i) {
                if (tok[i] != flag[i]) { match = false; break; }
            }
            if (match) {
                while (*p == L' ' || *p == L'\t') ++p;
                if (!*p) return false;
                bool quoted = (*p == L'"');
                if (quoted) ++p;
                size_t n = 0;
                while (*p && (quoted ? (*p != L'"') : (*p != L' ' && *p != L'\t'))) {
                    if (n + 1u < cap) out[n++] = *p;
                    ++p;
                }
                out[n] = L'\0';
                return n > 0;
            }
        }
    }
    return false;
}

/* Emit the 10 non-legacy stored Button cases in tests/reference/cases.json. */
static int emit_stored_extra(HANDLE out) {
    uint32_t accents[7] = ACCENTS;
    if (parse_accents_after_flag(L"--stored-extra", accents) < 0) return 2;
    im_allocator alloc = {sa_alloc, sa_realloc, sa_free, NULL};

    static const struct {
        int theme;
        int state;
        int scale_num;
        int scale_den;
        bool rtl;
    } extra[10] = {
        {0, IM_REST,     3, 2, false}, /* button-Normal-Dark-s150 */
        {0, IM_REST,     2, 1, false}, /* button-Normal-Dark-s200 */
        {0, IM_REST,     3, 1, false}, /* button-Normal-Dark-s300 */
        {1, IM_REST,     3, 2, false}, /* button-Normal-Light-s150 */
        {1, IM_REST,     2, 1, false}, /* button-Normal-Light-s200 */
        {1, IM_REST,     3, 1, false}, /* button-Normal-Light-s300 */
        {0, IM_DISABLED, 1, 1, false}, /* button-ReallyDisabled-Dark */
        {0, IM_REST,     1, 1, true},  /* button-Normal-Dark-RTL */
        {0, IM_REST,     3, 2, false}, /* button-Icon-Dark-s150 */
        {0, IM_REST,     1, 1, false}, /* button-Script-Dark */
    };
    for (int idx = 0; idx < 10; ++idx) {
        int w = 160 * extra[idx].scale_num / extra[idx].scale_den;
        int h = 64 * extra[idx].scale_num / extra[idx].scale_den;
        im_fixed sc = (im_fixed)((int64_t)IM_ONE * extra[idx].scale_num / extra[idx].scale_den);
        im_surface s = {big_pixels, w, h, w, {extra[idx].theme ? IM_LIGHT : IM_DARK, {0}}, sc, NULL, NULL, NULL, false};
        for (int k = 0; k < 7; ++k) s.palette.slot[k] = accents[k];
        uint32_t bg = extra[idx].theme ? 0xFFF3F3F3u : 0xFF202020u;
        for (int p = 0; p < w * h; ++p) big_pixels[p] = bg;

        im_rect r;
        if (extra[idx].rtl) {
            /* Derive RTL button placement through im_layout_run with IM_FLOW_RTL + IM_ALIGN_LEFT. */
            shot_arena_used = 0;
            im_tree tree;
            if (!im_tree_init(&tree, alloc)) return 1;
            im_node *root = im_tree_create_node(&tree, IM_ELEM_GRID, "root");
            im_node *btn = im_tree_create_node(&tree, IM_ELEM_BORDER, "btn");
            if (!root || !btn) return 1;
            im_node_set_flow_direction(root, IM_FLOW_RTL);
            btn->width = 120 * IM_ONE;
            btn->height = 32 * IM_ONE;
            btn->h_align = IM_ALIGN_START;
            btn->v_align = IM_ALIGN_CENTER;
            im_tree_append_child(&tree, root, btn);
            im_layout_run(&tree, root, 160 * IM_ONE, 64 * IM_ONE, sc);
            r = btn->absolute_rect;
            im_tree_destroy(&tree);
        } else {
            r = (im_rect){
                (im_fixed)(20LL * sc), (im_fixed)(16LL * sc),
                (im_fixed)(140LL * sc), (im_fixed)(48LL * sc)
            };
        }
        im_draw_button(&s, r, IM_BUTTON, (im_button_state)extra[idx].state);
        if (idx == 8) {
            /* button-Icon-Dark-s150: layout and render the centered 12x12 icon child via im_layout_run. */
            shot_arena_used = 0;
            im_tree itree;
            if (!im_tree_init(&itree, alloc)) return 1;
            im_node *iroot = im_tree_create_node(&itree, IM_ELEM_GRID, "root");
            im_node *ibtn = im_tree_create_node(&itree, IM_ELEM_BORDER, "btn");
            im_node *iico = im_tree_create_node(&itree, IM_ELEM_BORDER, "icon");
            if (!iroot || !ibtn || !iico) return 1;
            ibtn->width = 120 * IM_ONE; ibtn->height = 32 * IM_ONE;
            ibtn->h_align = IM_ALIGN_CENTER; ibtn->v_align = IM_ALIGN_CENTER;
            iico->width = 12 * IM_ONE; iico->height = 12 * IM_ONE;
            iico->h_align = IM_ALIGN_CENTER; iico->v_align = IM_ALIGN_CENTER;
            im_tree_append_child(&itree, iroot, ibtn);
            im_tree_append_child(&itree, ibtn, iico);
            im_layout_run(&itree, iroot, 160 * IM_ONE, 64 * IM_ONE, sc);
            im_rect ir_dip = iico->absolute_rect;
            im_rect ir = {
                (im_fixed)(((int64_t)ir_dip.left * sc) >> 16),
                (im_fixed)(((int64_t)ir_dip.top * sc) >> 16),
                (im_fixed)(((int64_t)ir_dip.right * sc) >> 16),
                (im_fixed)(((int64_t)ir_dip.bottom * sc) >> 16)
            };
            im_radii r0 = {0, 0, 0, 0};
            im_fill(&s, ir, r0, IM_BRUSH_TextFillColorPrimaryBrush);
            im_tree_destroy(&itree);
        }
        for (int p = 0; p < w * h; ++p) big_pixels[p] |= 0xFF000000u;
        if (!write_all(out, big_pixels, (size_t)w * (size_t)h * 4u)) return 1;
    }
    return 0;
}

/* Emit the SDK-measured logical icon rectangle (x y w h in 16.16 DIPs) for button-Icon-Dark-s150. */
static int emit_stored_icon_rect(HANDLE out) {
    im_allocator alloc = {sa_alloc, sa_realloc, sa_free, NULL};
    shot_arena_used = 0;
    im_tree itree;
    if (!im_tree_init(&itree, alloc)) return 1;
    im_node *iroot = im_tree_create_node(&itree, IM_ELEM_GRID, "root");
    im_node *ibtn = im_tree_create_node(&itree, IM_ELEM_BORDER, "btn");
    im_node *iico = im_tree_create_node(&itree, IM_ELEM_BORDER, "icon");
    if (!iroot || !ibtn || !iico) return 1;
    ibtn->width = 120 * IM_ONE; ibtn->height = 32 * IM_ONE;
    ibtn->h_align = IM_ALIGN_CENTER; ibtn->v_align = IM_ALIGN_CENTER;
    iico->width = 12 * IM_ONE; iico->height = 12 * IM_ONE;
    iico->h_align = IM_ALIGN_CENTER; iico->v_align = IM_ALIGN_CENTER;
    im_tree_append_child(&itree, iroot, ibtn);
    im_tree_append_child(&itree, ibtn, iico);
    im_layout_run(&itree, iroot, 160 * IM_ONE, 64 * IM_ONE, IM_ONE);
    int32_t rect_vals[4] = {
        iico->absolute_rect.left,
        iico->absolute_rect.top,
        iico->absolute_rect.right - iico->absolute_rect.left,
        iico->absolute_rect.bottom - iico->absolute_rect.top
    };
    im_tree_destroy(&itree);
    return write_all(out, rect_vals, sizeof(rect_vals)) ? 0 : 1;
}

typedef struct lv_shot_items {
    char items[16][64];
    uint32_t count;
} lv_shot_items;

static bool lv_shot_get_item(void *ctx, uint32_t index, im_list_item *out_item) {
    const lv_shot_items *li = (const lv_shot_items *)ctx;
    if (!li || !out_item || index >= li->count) return false;
    out_item->text = li->items[index];
    out_item->text_len = str_len_c(li->items[index]);
    out_item->disabled = false;
    out_item->is_placeholder = false;
    return true;
}

static bool write_caption(const void *data, size_t size) {
    return write_all(GetStdHandle(STD_OUTPUT_HANDLE),data,size);
}

static bool inspect_caption(im_title_bar *bar) {
    return gallery_dump_caption(bar,write_caption);
}

/* A window with the caption as its sole control enters the bar before a slot takes focus. */
static bool inspect_hosted_caption(im_title_bar *bar) {
    return im_peer_set_focus(bar->tree,bar->peer)==IM_PEER_OK && inspect_caption(bar);
}

bool gallery_page_menu(im_surface *surface, const im_menu_options *options, const im_menu_item *items,
                       size_t count, const im_input_event *events, size_t event_count, bool (*inspect)(im_menu *));

typedef struct menu_actions {
    int32_t clicks, last, step;
    HANDLE out;
    im_menu_flyout *flyout;
    im_peer_id anchor;
    bool error;
} menu_actions;

static void menu_event(menu_actions *actions, int32_t kind, int32_t slot) {
    int32_t event[]={kind,slot,actions->step};
    if (!write_all(actions->out,event,sizeof(event))) actions->error=true;
}

static void menu_focus(im_peer_tree *tree, const im_peer_event *event, IM_CONTEXT void *ctx) {
    (void)tree;
    if (event->kind!=IM_PEER_EVENT_FOCUS_CHANGED || event->peer==IM_PEER_NONE) return;
    menu_actions *actions=ctx;
    if (event->peer==actions->anchor) { menu_event(actions,-1,0); return; }
    for (size_t d=0; d<IM_POPUP_MAX_OPEN; ++d) {
        im_menu_level *level=actions->flyout->levels[d];
        if (!level || !level->rows) continue;
        for (size_t j=0; j<level->count; ++j) {
            if (event->peer!=level->rows[j].peer) continue;
            menu_event(actions,-1,(int32_t)(100*d+j+1));
            return;
        }
    }
    actions->error=true;
}

static bool menu_selected(im_menu *menu, im_menu_action action, size_t index, IM_CONTEXT void *ctx) {
    im_menu_level *level=menu->ctx;
    menu_actions *actions=ctx;
    if (action!=IM_MENU_EXECUTE) return false;
    ++actions->clicks;
    actions->last=(int32_t)(level->depth*100+index+1);
    menu_event(actions,-2,actions->last);
    return true;
}

static void menu_command_selected(im_command *command, IM_CONTEXT void *parameter, IM_CONTEXT void *ctx) {
    (void)command;
    menu_actions *actions=ctx;
    ++actions->clicks;
    actions->last=*(int32_t *)parameter;
    menu_event(actions,-2,actions->last);
}

static bool menu_script(HANDLE out, im_menu_options options, im_menu_item *items, unsigned count,
                        const int *keys, unsigned length) {
    im_peer_tree tree;
    if (im_peer_tree_init(&tree,options.alloc)!=IM_PEER_OK) return false;
    im_peer_desc owner={.role=IM_ROLE_BUTTON,.state_flags=IM_PEER_STATE_ENABLED|IM_PEER_STATE_KEYBOARD_FOCUSABLE};
    im_peer_id anchor;
    bool ok=im_peer_create(&tree,IM_PEER_NONE,&owner,&anchor)==IM_PEER_OK && im_peer_set_focus(&tree,anchor)==IM_PEER_OK;
    if (!ok) { im_peer_tree_destroy(&tree); return false; }
    im_popup_manager manager;
    im_popup_manager_init(&manager,options.alloc,1024*1024,&tree,anchor);
    menu_actions actions={0};
    im_menu_flyout flyout={.manager=&manager,.source=items,.count=count,.options=options,
        .fallback=menu_selected,.ctx=&actions,.work={0,0,900*IM_ONE,700*IM_ONE}};
    im_command command;
    im_command_init(&command,options.alloc);
    im_menu_binding binding={0};
    int32_t slot=0;
    for (unsigned i=0; i<count; ++i) {
        if (!items[i].access_key) continue;
        if (slot || !im_command_set_access_key(&command,"N")) { ok=false; break; }
        slot=(int32_t)i+1;
        im_command_set_handlers(&command,menu_command_selected,&actions,NULL,NULL);
        binding=(im_menu_binding){.item=&items[i],.command=&command,.parameter=&slot};
        flyout.bindings=&binding;
        flyout.binding_count=1;
    }
    uint64_t listener;
    actions=(menu_actions){.out=out,.anchor=anchor,.flyout=&flyout};
    ok=ok && im_peer_add_listener(&tree,menu_focus,&actions,&listener)==IM_PEER_OK &&
        im_menu_flyout_open(&flyout,(im_rect){400*IM_ONE,0,401*IM_ONE,IM_ONE},0);
    for (unsigned i=0; ok && i<=length; ++i) {
        if (i && keys[i-1]==-2) {
            im_input_event chord={.kind=IM_INPUT_KEY_DOWN,.mods=IM_INPUT_MOD_ALT,.key=IM_VK_MENU};
            if (!slot || !im_menu_flyout_input(&flyout,&chord,IM_ONE)) { ok=false; break; }
            chord.kind=IM_INPUT_KEY_UP;
            chord.mods=0;
            if (!im_menu_flyout_input(&flyout,&chord,IM_ONE) || !flyout.depth ||
                !im_access_key_is_active(&flyout.levels[0]->access)) { ok=false; break; }
            chord.kind=IM_INPUT_KEY_DOWN;
            chord.key='N';
            if (!im_menu_flyout_input(&flyout,&chord,IM_ONE)) { ok=false; break; }
            chord.kind=IM_INPUT_KEY_UP;
            (void)im_menu_flyout_input(&flyout,&chord,IM_ONE);
        } else if (i && keys[i-1]<=0) {
            im_menu_level *parent=flyout.levels[0];
            if (flyout.depth!=1 || !count || items[count-1].kind!=IM_MENU_SUBMENU) { ok=false; break; }
            im_rect row=parent->rows[count-1].bounds;
            im_input_event move={.kind=IM_INPUT_POINTER_MOVE,.device=IM_DEVICE_MOUSE,.timestamp_ms=i*2000,
                .dev_x=parent->bounds.left+(row.left+row.right)/2,.dev_y=parent->bounds.top+(row.top+row.bottom)/2};
            if (!im_menu_flyout_input(&flyout,&move,IM_ONE)) { ok=false; break; }
            if (keys[i-1]==-1) {
                move.kind=IM_INPUT_POINTER_DOWN;
                if (!im_menu_flyout_input(&flyout,&move,IM_ONE)) { ok=false; break; }
                move.kind=IM_INPUT_POINTER_UP;
                if (!im_menu_flyout_input(&flyout,&move,IM_ONE) || flyout.depth!=2) { ok=false; break; }
            } else if (im_menu_flyout_tick(&flyout,parent->popup,move.timestamp_ms+120) || flyout.depth!=1 ||
                !im_menu_flyout_tick(&flyout,parent->popup,move.timestamp_ms+750) || flyout.depth!=2) {
                ok=false;
                break;
            } else {
                im_menu_level *child=flyout.levels[1];
                if (count<2 || (child->bounds.left<parent->bounds.left)!=options.rtl) { ok=false; break; }
                im_rect neighbour=parent->rows[count-2].bounds;
                move.dev_x=parent->bounds.left+neighbour.left+(neighbour.right-neighbour.left)*(options.rtl?1:4)/5;
                move.dev_y=parent->bounds.top+(neighbour.top+neighbour.bottom)/2;
                move.timestamp_ms+=750;
                if (!im_menu_flyout_input(&flyout,&move,IM_ONE) || !parent->departing || flyout.depth!=2) { ok=false; break; }
                move.timestamp_ms+=100;
                im_rect target=child->rows[0].bounds;
                move.dev_x=child->bounds.left+(target.left+target.right)/2;
                move.dev_y=child->bounds.top+(target.top+target.bottom)/2;
                if (!im_menu_flyout_input(&flyout,&move,IM_ONE)) { ok=false; break; }
                (void)im_menu_flyout_tick(&flyout,parent->popup,move.timestamp_ms+550);
                if (flyout.depth!=2 || parent->departing || tree.focused_peer!=child->rows[0].peer) { ok=false; break; }
            }
        } else if (i) {
            im_input_event e={.kind=IM_INPUT_KEY_DOWN,.key=keys[i-1],.timestamp_ms=i*2000};
            (void)im_menu_flyout_input(&flyout,&e,IM_ONE);
            if (e.key=='N') {
                im_input_event text={.kind=IM_INPUT_TEXT,.codepoint='n',.timestamp_ms=e.timestamp_ms};
                (void)im_menu_flyout_input(&flyout,&text,IM_ONE);
            }
            e.kind=IM_INPUT_KEY_UP;
            (void)im_menu_flyout_input(&flyout,&e,IM_ONE);
        }
        int32_t focus=tree.focused_peer==anchor ? 0 : -1;
        for (size_t d=0; d<flyout.depth; ++d) {
            im_menu_level *level=flyout.levels[d];
            for (size_t j=0; j<level->count; ++j)
                if (tree.focused_peer==level->rows[j].peer) focus=(int32_t)(d*100+j+1);
        }
        int32_t snapshot[]={focus,actions.clicks,actions.last};
        ok=!actions.error && focus>=0 && write_all(out,snapshot,sizeof(snapshot));
        ++actions.step;
    }
    ok=ok && !flyout.depth && tree.focused_peer==anchor;
    im_menu_flyout_close(&flyout);
    im_command_destroy(&command);
    im_popup_manager_destroy(&manager);
    im_peer_tree_destroy(&tree);
    return ok;
}

static bool write_menu_identity(HANDLE out, const im_peer_info *info) {
    const char *id = info->automation_id ? info->automation_id : "";
    return info->inventory_id && write_all(out,info->inventory_id,str_len_c(info->inventory_id)+1) &&
           write_all(out,id,str_len_c(id)+1);
}

static bool inspect_menu(im_menu *menu) {
    im_peer_tree *tree=menu->tree;
    im_peer_id root=menu->peer;
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    uint32_t count = (uint32_t)menu->count;
    im_peer_info presenter;
    bool ok = tree && write_all(out,&menu->layout.width,sizeof(im_fixed)) &&
              write_all(out,&menu->layout.height,sizeof(im_fixed)) && write_all(out,&count,sizeof(count)) &&
              im_peer_get_info(tree,root,&presenter)==IM_PEER_OK && write_menu_identity(out,&presenter);
    for (size_t i=0; ok && i<menu->count; ++i) {
        im_menu_row *row = &menu->rows[i];
        if (menu->items[i].kind==IM_MENU_SEPARATOR) {
            ok=row->peer==IM_PEER_NONE && write_all(out,&row->bounds,sizeof(row->bounds));
            continue;
        }
        im_peer_info info;
        char text[256];
        size_t len;
        if (im_peer_get_info(tree,row->peer,&info) != IM_PEER_OK || info.parent != root ||
            im_peer_compute_name(tree,row->peer,text,sizeof(text),&len) != IM_PEER_OK || len>=sizeof(text)) {
            ok = false;
            break;
        }
        info.bounds.left-=menu->peer_left;
        info.bounds.right-=menu->peer_left;
        info.bounds.top-=menu->peer_top;
        info.bounds.bottom-=menu->peer_top;
        const im_rect boxes[] = {row->bounds,row->primary,row->secondary,row->check,row->icon,
                                 row->label,row->hint,row->chevron,info.bounds};
        uint32_t flags[] = { !!(info.effective_state_flags & IM_PEER_STATE_ENABLED),
                            !!(info.effective_state_flags & IM_PEER_STATE_FOCUSED),info.pattern_mask };
        const char *role = info.role == IM_ROLE_MENUITEM ? "MenuItem" : info.role == IM_ROLE_SEPARATOR ? "Separator" : NULL;
        int32_t values[2]={-1,-1};
        if (info.pattern_mask & IM_PAT_TOGGLE) {
            im_peer_toggle_state state;
            if (im_peer_get_toggle_state(tree,row->peer,&state)!=IM_PEER_OK) { ok=false; break; }
            values[0]=(int32_t)state;
        }
        if (info.pattern_mask & IM_PAT_EXPAND_COLLAPSE) {
            im_peer_expand_state state;
            if (im_peer_get_expand_state(tree,row->peer,&state)!=IM_PEER_OK) { ok=false; break; }
            values[1]=(int32_t)state;
        }
        ok = role && write_menu_identity(out,&info) && write_all(out,values,sizeof(values)) &&
             write_all(out,boxes,sizeof(boxes)) && write_all(out,flags,sizeof(flags)) &&
             write_all(out,role,str_len_c(role)+1) && write_all(out,text,len+1);
    }
    return ok;
}

static bool render_menu(im_surface *surface, im_menu_options *options, im_menu_item *items, size_t count,
                        const char *state, bool dump) {
    im_menu_layout layout;
    im_menu_row rows[16];
    if (str_eq_c(state,"DefaultPadding")) {
        im_peer_tree tree;
        if (im_peer_tree_init(&tree,options->alloc)!=IM_PEER_OK) return false;
        im_popup_manager manager;
        im_popup_manager_init(&manager,options->alloc,1024*1024,&tree,IM_PEER_NONE);
        im_menu_flyout flyout={.manager=&manager,.source=items,.count=count,.options=*options,
            .work={0,0,900*IM_ONE,700*IM_ONE}};
        im_menu_context context;
        im_menu_context_init(&context,&flyout,(im_rect){0});
        im_input_event touch={.kind=IM_INPUT_POINTER_DOWN,.device=IM_DEVICE_TOUCH,.pointer_id=1,
            .timestamp_ms=100,.dev_x=20*surface->scale,.dev_y=20*surface->scale};
        (void)im_menu_context_input(&context,&touch,surface->scale);
        bool ok=!flyout.depth && im_menu_context_frame(&context,600);
        touch.kind=IM_INPUT_POINTER_UP;
        touch.timestamp_ms=1000;
        ok=ok && im_menu_context_input(&context,&touch,surface->scale) && context.requests==1 && flyout.depth==1;
        if (ok) {
            im_menu *opened=&flyout.levels[0]->menu;
            ok=opened->options.touch && im_menu_draw(opened,surface,0,0,2000) && (!dump || inspect_menu(opened));
        }
        im_menu_flyout_close(&flyout);
        im_popup_manager_destroy(&manager);
        im_peer_tree_destroy(&tree);
        return ok;
    }
    if (!im_menu_measure(options,items,count,&layout,rows)) return false;
    bool press = str_eq_c(state,"Pressed") || str_eq_c(state,"PrimaryPressed") || str_eq_c(state,"SecondaryPressed");
    bool expand = str_eq_c(state,"SubMenuOpened");
    bool secondary = str_eq_c(state,"SecondaryPressed") || str_eq_c(state,"SecondaryPointerOver") ||
                     (expand && items[0].kind == IM_MENU_SPLIT);
    im_rect box = secondary ? rows[0].secondary : rows[0].primary;
    im_input_event event = {
        .kind=press ? IM_INPUT_POINTER_DOWN : IM_INPUT_POINTER_MOVE,.device=IM_DEVICE_MOUSE,.pointer_id=1,
        .dev_x=(im_fixed)(((int64_t)box.left+box.right)*surface->scale/(2*IM_ONE)),
        .dev_y=(im_fixed)(((int64_t)box.top+box.bottom)*surface->scale/(2*IM_ONE))
    };
    bool hover = str_eq_c(state,"PointerOver") || str_eq_c(state,"PrimaryPointerOver") || secondary;
    if (expand) event = (im_input_event){.kind=IM_INPUT_KEY_DOWN,.key=options->rtl && !options->winui_navigation ? IM_VK_LEFT : IM_VK_RIGHT};
    return gallery_page_menu(surface,options,items,count,&event,press || hover || expand, dump ? inspect_menu : NULL);
}

/* Render a single control described by a UTF-8 key=value spec file (--control-file <path>). */
bool gallery_page_content_dialog(im_surface *, const im_dialog_options *, const im_dialog_paint *,
                                 const im_input_event *, size_t, uint32_t, im_dialog_window *,
                                 bool (*)(im_content_dialog *));

typedef struct dialog_shot {
    HANDLE out;
    im_peer_tree *tree;
    im_peer_id anchor;
    int steps[16], count, flags, length;
    int32_t log[96];
    bool overflow;
} dialog_shot;

static void dialog_record(dialog_shot *shot, int32_t code) {
    if (shot->length==96) shot->overflow=true;
    else shot->log[shot->length++]=code;
}

static im_dialog_response dialog_notify(im_content_dialog *d, im_dialog_event event, im_dialog_result result,
                                        uint64_t token, IM_CONTEXT void *ctx) {
    (void)token;
    dialog_shot *shot=ctx;
    switch (event) {
    case IM_DIALOG_OPENED: dialog_record(shot,1); break;
    case IM_DIALOG_CLICK:
        dialog_record(shot,2+(int32_t)d->button);
        if (shot->flags & 512) return IM_DIALOG_DEFER;
        break;
    case IM_DIALOG_CLOSING:
        dialog_record(shot,5+(int32_t)result);
        if (shot->flags & 1024) return IM_DIALOG_DEFER;
        break;
    case IM_DIALOG_CLOSED: dialog_record(shot,8+(int32_t)result); break;
    }
    return IM_DIALOG_ALLOW;
}

static bool dialog_focus(dialog_shot *shot, im_content_dialog *d) {
    im_peer_id active=shot->tree->focused_peer;
    if (active==IM_PEER_NONE) return false;
    if (!d->owner) {
        if (active!=shot->anchor) return false;
        dialog_record(shot,13);
    } else if (active==d->peer) dialog_record(shot,14);
    else {
        if (d->focus>=IM_DIALOG_CONTENT || d->actions[d->focus]!=active) return false;
        dialog_record(shot,15+(int32_t)d->focus);
    }
    return true;
}

static bool inspect_dialog(im_content_dialog *d) {
    dialog_shot *shot=d->options.ctx;
    if (!d->owner) return !shot->count;
    im_peer_info info;
    if (im_peer_get_info(d->tree,d->peer,&info)!=IM_PEER_OK || info.role!=IM_ROLE_WINDOW ||
        !(info.effective_state_flags & IM_PEER_STATE_MODAL)) return false;
    if (!info.inventory_id || !str_eq_c(info.inventory_id,IM_CONTENT_DIALOG_INVENTORY_ID)) return false;
    char name[256]={0}, actions[3][256]={0};
    size_t n;
    if (im_peer_compute_name(d->tree,d->peer,name,sizeof(name),&n)!=IM_PEER_OK || n>=sizeof(name)) return false;
    im_rect rects[]={info.bounds,d->layout.title,d->layout.content,d->layout.commands,{0},{0},{0}};
    uint32_t enabled=0;
    for (unsigned i=0;i<3;++i) {
        if (!d->actions[i]) continue;
        if (im_peer_get_info(d->tree,d->actions[i],&info)!=IM_PEER_OK || info.role!=IM_ROLE_BUTTON ||
            !(info.pattern_mask & IM_PAT_INVOKE)) return false;
        if (info.parent!=d->peer || !info.inventory_id || !str_eq_c(info.inventory_id,"controls:Button") ||
            im_peer_compute_name(d->tree,d->actions[i],actions[i],sizeof(actions[i]),&n)!=IM_PEER_OK ||
            n>=sizeof(actions[i])) return false;
        rects[i+4]=info.bounds;
        if (info.effective_state_flags & IM_PEER_STATE_ENABLED) enabled |= 1u<<i;
    }
    if (d->options.buttons[1].disabled) {
        im_peer_id focused = d->tree->focused_peer;
        int before = shot->length;
        if (im_peer_invoke(d->tree,d->actions[1])!=IM_PEER_ERR_DISABLED || !d->owner ||
            shot->length!=before || d->tree->focused_peer!=focused) return false;
        dialog_record(shot,21);
    }
    if (shot->count && !dialog_focus(shot,d)) return false;
    for (int i=0;i<shot->count;++i) {
        shot->flags=shot->steps[i];
        im_input_event key={.kind=IM_INPUT_KEY_DOWN,.key=(uint32_t)(shot->flags&255),
            .mods=(shot->flags&256) ? IM_INPUT_MOD_SHIFT : 0};
        if (!im_content_dialog_input(d,&key,false)) return false;
        if (key.key==32) {
            key.kind=IM_INPUT_KEY_UP;
            if (!im_content_dialog_input(d,&key,false)) return false;
        }
        if (shot->flags & (512|1024)) {
            if (!d->deferred || !im_content_dialog_complete(d,d->token,false)) return false;
            dialog_record(shot,shot->flags&512 ? 11 : 12);
        }
        if (!dialog_focus(shot,d)) return false;
    }
    if (shot->count && !d->owner) dialog_record(shot,18+(int32_t)d->result);
    return !shot->overflow && (!shot->count || !d->owner) &&
        write_all(shot->out,name,sizeof(name)) && write_all(shot->out,rects,sizeof(rects)) &&
        write_all(shot->out,&enabled,sizeof(enabled)) &&
        write_all(shot->out,actions[0],str_len_c(actions[0])+1) &&
        write_all(shot->out,actions[1],str_len_c(actions[1])+1) &&
        write_all(shot->out,actions[2],str_len_c(actions[2])+1) &&
        write_all(shot->out,d->showing_state,str_len_c(d->showing_state)+1) &&
        write_all(shot->out,shot->log,(size_t)shot->length*sizeof(int32_t));
}

static bool render_dialog(im_surface *surface, im_dialog_options *options, im_dialog_paint *paint,
                          dialog_shot *shot, bool hidden) {
    im_peer_tree tree;
    shot->tree=&tree;
    if (im_peer_tree_init(&tree,paint->alloc)!=IM_PEER_OK) return false;
    im_peer_desc anchor={.role=IM_ROLE_BUTTON,.state_flags=IM_PEER_STATE_ENABLED|IM_PEER_STATE_KEYBOARD_FOCUSABLE};
    bool ok=im_peer_create(&tree,IM_PEER_NONE,&anchor,&shot->anchor)==IM_PEER_OK &&
        im_peer_set_focus(&tree,shot->anchor)==IM_PEER_OK;
    im_popup_manager manager;
    im_popup_manager_init(&manager,paint->alloc,1024*1024,&tree,shot->anchor);
    im_dialog_window owner={.manager=&manager};
    im_layer_ctx layers;
    if (ok && im_layer_init(&layers,surface,paint->alloc,sizeof(shot_arena))) {
        im_input_event esc={.kind=IM_INPUT_KEY_DOWN,.key=27};
        ok=gallery_page_content_dialog(surface,options,paint,&esc,hidden ? 1 : 0,1000,&owner,inspect_dialog);
        im_layer_destroy(&layers);
    } else ok=false;
    im_popup_manager_destroy(&manager);
    im_peer_tree_destroy(&tree);
    return ok;
}

static int emit_control_file(HANDLE out) {
    wchar_t wpath[512];
    if (!extract_arg_after(L"--control-file", wpath, 512)) return 3;
    HANDLE hf = CreateFileW(wpath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hf == INVALID_HANDLE_VALUE) return 3;
    static char spec_buf[16384];
    DWORD got = 0;
    BOOL ok = ReadFile(hf, spec_buf, sizeof(spec_buf) - 1u, &got, NULL);
    CloseHandle(hf);
    if (!ok || got == 0) return 3;
    spec_buf[got] = '\0';

    char kind[32] = "";
    char theme_s[16] = "Dark";
    char flow_s[16] = "LeftToRight";
    char state_s[40] = "Normal";
    char title[256] = "", subtitle[256] = "";
    char halign_s[16] = "Center";
    int scale_pct = 100;
    int frame_w = 160, frame_h = 64;
    int ctrl_w = 120, ctrl_h = 32;
    int is_on = 0;
    int is_checked = 0;
    int shadow_elev = 32;
    int back = 0, pane = 0, left_header = 0, right_header = 0, icon = 0, inactive = 0;
    int left_inset = 0, right_inset = 0, caption_dump = 0, caption_hosted = 0, caption_accent = 0;
    char content[256] = "";
    char on_content[128] = "On";
    char off_content[128] = "Off";
    char text_val[256] = "";
    char placeholder[256] = "";
    char font_path[512] = "", semibold_path[512]="", dialog_name[256]="";
    dialog_shot dialog={.out=out};
    int dialog_default=0, dialog_full=0, dialog_secondary=1;
    im_menu_item menu[16] = {0}, child[] = {{.label="Child"},{.label="Other"}};
    char hints[16][128];
    unsigned menu_count = 0, key_count = 0;
    int menu_keys[32];
    bool menu_dump = false;
    lv_shot_items lv_items;
    lv_items.count = 0;
    uint32_t accents[7] = ACCENTS;

    char *p = spec_buf;
    while (*p) {
        char *line = p;
        while (*p && *p != '\n' && *p != '\r') ++p;
        if (*p) *p++ = '\0';
        while (*p == '\n' || *p == '\r') ++p;
        if (!*line || *line == '#') continue;
        char *eq = line;
        while (*eq && *eq != '=') ++eq;
        if (*eq != '=') return 3;
        *eq = '\0';
        const char *k = line;
        const char *v = eq + 1;
        if (str_eq_c(k, "kind")) { if (!copy_str_checked(kind, sizeof(kind), v)) return 3; }
        else if (str_eq_c(k, "theme")) { if (!copy_str_checked(theme_s, sizeof(theme_s), v)) return 3; }
        else if (str_eq_c(k, "flow")) { if (!copy_str_checked(flow_s, sizeof(flow_s), v)) return 3; }
        else if (str_eq_c(k, "state")) { if (!copy_str_checked(state_s, sizeof(state_s), v)) return 3; }
        else if (str_eq_c(k, "halign")) { if (!copy_str_checked(halign_s, sizeof(halign_s), v)) return 3; }
        else if (str_eq_c(k, "scale_pct")) { if (!parse_int_c(v, &scale_pct)) return 3; }
        else if (str_eq_c(k, "frame_w")) { if (!parse_int_c(v, &frame_w)) return 3; }
        else if (str_eq_c(k, "frame_h")) { if (!parse_int_c(v, &frame_h)) return 3; }
        else if (str_eq_c(k, "ctrl_w")) { if (!parse_int_c(v, &ctrl_w)) return 3; }
        else if (str_eq_c(k, "ctrl_h")) { if (!parse_int_c(v, &ctrl_h)) return 3; }
        else if (str_eq_c(k, "is_on")) { if (!parse_int_c(v, &is_on) || (is_on != 0 && is_on != 1)) return 3; }
        else if (str_eq_c(k, "is_checked")) { if (!parse_int_c(v, &is_checked) || (is_checked != 0 && is_checked != 1)) return 3; }
        else if (str_eq_c(k, "shadow_elevation")) { if (!parse_int_c(v, &shadow_elev) || shadow_elev < 0 || shadow_elev > 128) return 3; }
        else if (str_eq_c(k, "back")) { if (!parse_int_c(v, &back) || back < 0 || back > 1) return 3; }
        else if (str_eq_c(k, "pane")) { if (!parse_int_c(v, &pane) || pane < 0 || pane > 1) return 3; }
        else if (str_eq_c(k, "left_header")) { if (!parse_int_c(v, &left_header) || left_header < 0 || left_header > 1) return 3; }
        else if (str_eq_c(k, "right_header")) { if (!parse_int_c(v, &right_header) || right_header < 0 || right_header > 1) return 3; }
        else if (str_eq_c(k, "icon")) { if (!parse_int_c(v, &icon) || icon < 0 || icon > 1) return 3; }
        else if (str_eq_c(k, "inactive")) { if (!parse_int_c(v, &inactive) || inactive < 0 || inactive > 1) return 3; }
        else if (str_eq_c(k, "caption_accent")) { if (!str_eq_c(v, "1")) return 3; caption_accent = 1; }
        else if (str_eq_c(k, "caption_hosted")) { if (!str_eq_c(v, "1")) return 3; caption_hosted = 1; }
        else if (str_eq_c(k, "caption_dump")) { if (!str_eq_c(v, "1")) return 3; caption_dump = 1; }
        else if (str_eq_c(k, "left_inset")) { if (!parse_int_c(v, &left_inset) || left_inset < 0 || left_inset > 2400) return 3; }
        else if (str_eq_c(k, "right_inset")) { if (!parse_int_c(v, &right_inset) || right_inset < 0 || right_inset > 2400) return 3; }
        else if (str_eq_c(k, "title")) { if (!copy_str_unescaped_checked(title, sizeof(title), v)) return 3; }
        else if (str_eq_c(k, "subtitle")) { if (!copy_str_unescaped_checked(subtitle, sizeof(subtitle), v)) return 3; }
        else if (str_eq_c(k, "content")) { if (!copy_str_unescaped_checked(content, sizeof(content), v)) return 3; }
        else if (str_eq_c(k, "on_content")) { if (!copy_str_unescaped_checked(on_content, sizeof(on_content), v)) return 3; }
        else if (str_eq_c(k, "off_content")) { if (!copy_str_unescaped_checked(off_content, sizeof(off_content), v)) return 3; }
        else if (str_eq_c(k, "text")) { if (!copy_str_unescaped_checked(text_val, sizeof(text_val), v)) return 3; }
        else if (str_eq_c(k, "placeholder")) { if (!copy_str_unescaped_checked(placeholder, sizeof(placeholder), v)) return 3; }
        else if (str_eq_c(k, "font")) { if (!copy_str_checked(font_path, sizeof(font_path), v)) return 3; }
        else if (str_eq_c(k,"semibold")) { if (!copy_str_checked(semibold_path,sizeof(semibold_path),v)) return 3; }
        else if (str_eq_c(k,"dialog_name")) { if (!copy_str_unescaped_checked(dialog_name,sizeof(dialog_name),v)) return 3; }
        else if (str_eq_c(k,"dialog_default")) { if (!parse_int_c(v,&dialog_default) || dialog_default<0 || dialog_default>3) return 3; }
        else if (str_eq_c(k,"dialog_full")) { if (!parse_int_c(v,&dialog_full) || dialog_full<0 || dialog_full>1) return 3; }
        else if (str_eq_c(k,"dialog_secondary")) { if (!parse_int_c(v,&dialog_secondary) || dialog_secondary<0 || dialog_secondary>1) return 3; }
        else if (str_eq_c(k,"dialog_step")) {
            int step;
            if (dialog.count>=16 || !parse_int_c(v,&step) || step<=0 || step>=1536) return 3;
            dialog.steps[dialog.count++]=step;
        }
        else if (str_eq_c(k,"menu_dump")) { if (!str_eq_c(v,"1")) return 3; menu_dump=true; }
        else if (str_eq_c(k,"menu_click") || str_eq_c(k,"menu_access_n")) {
            if (key_count>=32 || !str_eq_c(v,"1")) return 3;
            menu_keys[key_count++]=str_eq_c(k,"menu_click") ? -1 : -2;
        }
        else if (str_eq_c(k,"menu_hover")) {
            if (key_count>=32 || !str_eq_c(v,"1")) return 3;
            menu_keys[key_count++]=0;
        }
        else if (str_eq_c(k,"menu_key")) {
            int key;
            if (key_count>=32 || !parse_int_c(v,&key) || key<1 || key>255) return 3;
            menu_keys[key_count++]=key;
        }
        else if (str_eq_c(k,"menu_kind")) {
            int item;
            if (menu_count>=16 || !parse_int_c(v,&item) || item<0 || item>IM_MENU_SEPARATOR) return 3;
            im_menu_item *m = &menu[menu_count++];
            m->kind = (im_menu_kind)item;
            if (item==IM_MENU_SUBMENU || item==IM_MENU_SPLIT) { m->children=child; m->count=2; }
        } else if (menu_count && str_eq_c(k,"menu_access")) {
            if (*v && !str_eq_c(v,"N")) return 3;
            menu[menu_count-1].access_key=*v ? 'N' : 0;
        } else if (menu_count && str_eq_c(k,"menu_hint")) {
            if (!copy_str_unescaped_checked(hints[menu_count-1],sizeof(hints[0]),v)) return 3;
            menu[menu_count-1].hint=hints[menu_count-1];
        } else if (menu_count && (str_eq_c(k,"menu_disabled") || str_eq_c(k,"menu_checked") || str_eq_c(k,"menu_icon"))) {
            if (!str_eq_c(v,"0") && !str_eq_c(v,"1")) return 3;
            im_menu_item *m = &menu[menu_count-1];
            if (str_eq_c(k,"menu_disabled")) m->disabled=*v=='1';
            if (str_eq_c(k,"menu_checked")) m->checked=*v=='1';
            if (str_eq_c(k,"menu_icon") && *v=='1') m->icon=IM_ICON_CALCULATOR;
        }
        else if (str_eq_c(k, "item")) {
            if (lv_items.count >= 16u) return 3;
            if (!copy_str_unescaped_checked(lv_items.items[lv_items.count], sizeof(lv_items.items[0]), v)) return 3;
            ++lv_items.count;
        } else if (str_eq_c(k, "accents")) {
            const char *ap = v;
            for (int i = 0; i < 7; ++i) {
                uint32_t val = 0;
                for (int j = 0; j < 8; ++j) {
                    int d = hex_digit_c(ap[j]);
                    if (d < 0) return 3;
                    val = (val << 4) | (uint32_t)d;
                }
                ap += 8;
                if (i < 6) { if (*ap != ',') return 3; ++ap; }
                accents[i] = val;
            }
            if (*ap) return 3;
        } else {
            return 3;
        }
    }

    /* Match reference/App.xaml.cs:2038-2040: Dark uses #202020, Light and Default use #F3F3F3. */
    int theme = 0;
    if (str_eq_c(theme_s, "Contrast") && (str_eq_c(kind, "TitleBar") || str_eq_c(kind,"MenuFlyout") || str_eq_c(kind,"ContentDialog"))) theme = IM_CONTRAST;
    else if (str_eq_c(theme_s, "Dark")) theme = 0;
    else if (str_eq_c(theme_s, "Light") || str_eq_c(theme_s, "Default")) theme = 1;
    else return 3;

    bool rtl = false;
    if (str_eq_c(flow_s, "LeftToRight")) rtl = false;
    else if (str_eq_c(flow_s, "RightToLeft")) rtl = true;
    else return 3;

    if (!str_eq_c(halign_s, "Center") && !str_eq_c(halign_s, "Left") && !str_eq_c(halign_s, "Right")) return 3;
    if (scale_pct < 50 || scale_pct > 400) return 3;
    if (frame_w < 1 || frame_h < 1 || frame_w > (str_eq_c(kind, "TitleBar") ? 2400 :
        str_eq_c(kind,"ContentDialog") ? 1260 : 640) || frame_h > (str_eq_c(kind,"ContentDialog") ? 1080 : 256)) return 3;
    if ((size_t)frame_w * (size_t)frame_h > sizeof(big_pixels) / sizeof(big_pixels[0])) return 3;
    if (ctrl_w < 1 || ctrl_h < 1) return 3;

    /* Optional TTF font for rendering distinct labels/text/items. */
    static uint8_t font_buf[1536 * 1024];
    im_font font_obj;
    const im_font *font_ptr = NULL;
    if (font_path[0]) {
        wchar_t wfpath[512];
        if (!utf8_to_utf16_checked(font_path, wfpath, 512)) return 3;
        HANDLE hff = CreateFileW(wfpath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (hff == INVALID_HANDLE_VALUE) return 3;
        DWORD fgot = 0;
        BOOL fok = ReadFile(hff, font_buf, sizeof(font_buf), &fgot, NULL);
        CloseHandle(hff);
        if (!fok || fgot == 0 || !im_font_init(&font_obj, font_buf, (size_t)fgot)) return 3;
        font_ptr = &font_obj;
    }

    im_fixed sc = (im_fixed)(((int64_t)IM_ONE * scale_pct + 50) / 100);
    im_palette pal = {(im_theme)theme, {0}};
    for (int k = 0; k < 7; ++k) pal.slot[k] = accents[k];
    if (theme == IM_CONTRAST) {
        pal.slot[IM_SLOT_COLOR_WINDOW] = accents[0];
        pal.slot[IM_SLOT_COLOR_WINDOW_TEXT] = accents[1];
        pal.slot[IM_SLOT_COLOR_BUTTON_FACE] = accents[2];
        pal.slot[IM_SLOT_COLOR_BUTTON_TEXT] = accents[3];
        pal.slot[IM_SLOT_COLOR_HIGHLIGHT] = accents[4];
        pal.slot[IM_SLOT_COLOR_HIGHLIGHT_TEXT] = accents[5];
        pal.slot[IM_SLOT_COLOR_GRAY_TEXT] = accents[6];
        pal.slot[IM_SLOT_COLOR_DISABLED_TEXT] = accents[6];
    }
    im_surface s = {big_pixels, frame_w, frame_h, frame_w, pal, sc, NULL, NULL, NULL, false};
    uint32_t bg = theme ? 0xFFF3F3F3u : 0xFF202020u;
    if (theme == IM_CONTRAST) bg = pal.slot[IM_SLOT_COLOR_WINDOW];
    for (int i = 0; i < frame_w * frame_h; ++i) big_pixels[i] = bg;

    int log_fw = (frame_w * 100 + scale_pct / 2) / scale_pct;
    int log_fh = (frame_h * 100 + scale_pct / 2) / scale_pct;
    int cx = (log_fw - ctrl_w) / 2;
    if (str_eq_c(halign_s, "Left")) cx = rtl ? (log_fw - ctrl_w) : 0;
    else if (str_eq_c(halign_s, "Right")) cx = rtl ? 0 : (log_fw - ctrl_w);
    int cy = (log_fh - ctrl_h) / 2;
    im_rect bounds_dip = {cx * IM_ONE, cy * IM_ONE, (cx + ctrl_w) * IM_ONE, (cy + ctrl_h) * IM_ONE};
    im_rect bounds_px = {
        (im_fixed)((int64_t)cx * sc), (im_fixed)((int64_t)cy * sc),
        (im_fixed)((int64_t)(cx + ctrl_w) * sc), (im_fixed)((int64_t)(cy + ctrl_h) * sc)
    };
    im_allocator alloc = {sa_alloc, sa_realloc, sa_free, NULL};
    shot_arena_used = 0;

    if (str_eq_c(kind, "Button") || str_eq_c(kind, "AccentButton")) {
        im_button_state bs = IM_REST;
        if (str_eq_c(state_s, "PointerOver")) bs = IM_HOVER;
        else if (str_eq_c(state_s, "Pressed")) bs = IM_PRESSED;
        else if (str_eq_c(state_s, "Disabled")) bs = IM_DISABLED;
        else if (!str_eq_c(state_s, "Normal")) return 3;
        im_draw_button(&s, bounds_px, str_eq_c(kind, "AccentButton") ? IM_BUTTON_ACCENT : IM_BUTTON, bs);
    } else if (str_eq_c(kind, "ToggleSwitch")) {
        im_toggle tg;
        im_toggle_init(&tg, &pal);
        im_toggle_set_rtl(&tg, rtl);
        im_toggle_set_labels(&tg, font_ptr, NULL, 0u, on_content, str_len_c(on_content), off_content, str_len_c(off_content));
        im_toggle_set_on(&tg, is_on != 0, 0u);
        if (str_eq_c(state_s, "Disabled")) im_toggle_set_enabled(&tg, false, 0u);
        else if (str_eq_c(state_s, "PointerOver")) im_toggle_set_hover(&tg, true, 0u);
        else if (!str_eq_c(state_s, "Normal")) return 3;
        im_toggle_draw(&tg, &s, bounds_dip, alloc, 1000u);
    } else if (str_eq_c(kind, "TextBox")) {
        im_textbox tb;
        if (!im_textbox_init(&tb, alloc, NULL, &pal)) return 1;
        if (font_ptr) im_textbox_set_font(&tb, font_ptr, 14 * IM_ONE);
        im_textbox_set_labels(&tb, placeholder, str_len_c(placeholder), NULL, 0u);
        if (text_val[0]) (void)im_textbox_set_text(&tb, text_val, str_len_c(text_val), 0u);
        if (str_eq_c(state_s, "Disabled")) im_textbox_set_enabled(&tb, false, 0u);
        else if (str_eq_c(state_s, "PointerOver")) im_textbox_set_hover(&tb, true, 0u);
        else if (!str_eq_c(state_s, "Normal")) { im_textbox_destroy(&tb); return 3; }
        im_textbox_draw(&tb, &s, bounds_dip, 1000u);
        im_textbox_destroy(&tb);
    } else if (str_eq_c(kind, "ListView")) {
        im_listview lv;
        if (!im_listview_init(&lv, alloc, &pal)) return 1;
        if (font_ptr) im_listview_set_font(&lv, font_ptr);
        im_listview_set_items(&lv, lv_items.count, lv_shot_get_item, &lv_items);
        im_listview_set_row_count(&lv, lv_items.count, bounds_dip.bottom - bounds_dip.top);
        if (str_eq_c(state_s, "Disabled")) im_listview_set_enabled(&lv, false);
        else if (!str_eq_c(state_s, "Normal") && !str_eq_c(state_s, "PointerOver")) { im_listview_destroy(&lv); return 3; }
        im_listview_draw(&lv, &s, bounds_dip, 1000u);
        im_listview_destroy(&lv);
    } else if (str_eq_c(kind, "ContentDialog")) {
        static uint8_t bold_buf[1536*1024];
        im_font bold;
        wchar_t path[512];
        if (!font_ptr || lv_items.count!=3 || !utf8_to_utf16_checked(semibold_path,path,512)) return 3;
        HANDLE file=CreateFileW(path,GENERIC_READ,FILE_SHARE_READ,NULL,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,NULL);
        if (file==INVALID_HANDLE_VALUE) return 3;
        DWORD bytes=0;
        BOOL read=ReadFile(file,bold_buf,sizeof(bold_buf),&bytes,NULL);
        CloseHandle(file);
        if (!read || !bytes || !im_font_init(&bold,bold_buf,bytes)) return 3;
        im_fixed body=im_font_scale_units(font_ptr,font_ptr->metrics.ascent-font_ptr->metrics.descent,14*IM_ONE);
        im_fixed head=im_font_scale_units(&bold,bold.metrics.ascent-bold.metrics.descent,20*IM_ONE);
        /* WinUI rounds the desired size up at the reference host's 100% DPI. */
        head=(head+IM_ONE-1)/IM_ONE*IM_ONE;
        body=(body+IM_ONE-1)/IM_ONE*IM_ONE;
        const im_fixed *padding=im_value(&pal,IM_VALUE_ButtonPadding);
        const im_fixed *border=im_value(&pal,IM_VALUE_ButtonBorderThemeThickness);
        im_dialog_measure measure={.palette=pal,.width=log_fw*IM_ONE,.height=log_fh*IM_ONE,.scale=sc,
            .title_height=title[0] ? head : 0,.content_height=content[0] ? body : 0,.full=dialog_full!=0,
            .button_height=body+padding[1]+padding[3]+border[1]+border[3]};
        im_text_style heading={.font=&bold,.font_size=20*IM_ONE,.kerning=true};
        if (title[0] && !im_text_layout_measure(alloc,title,str_len_c(title),&heading,&measure.title_width,NULL)) return 1;
        for (const char *c=content; *c; ++c) if (*c=='\n') measure.content_height+=body;
        im_dialog_options options={.title=title[0] ? title : NULL,.content=content,.measure=&measure,.rtl=rtl,
            .accessible_name=dialog_name[0] ? dialog_name : NULL,.default_button=(im_dialog_default)dialog_default,
            .in_place=!str_eq_c(state_s,"DialogShowingWithoutSmokeLayer"),.external_smoke=true,
            .accent_border=str_eq_c(state_s,"AccentColorBorder"),
            .reduced_motion=true,.notify=dialog_notify,.ctx=&dialog};
        for (int i=0;i<3;++i) options.buttons[i].label=lv_items.items[i];
        options.buttons[1].disabled=!dialog_secondary;
        im_dialog_paint paint={.alloc=alloc,.body=font_ptr,.semibold=&bold,.text_scale=100};
        if (!render_dialog(&s,&options,&paint,&dialog,str_eq_c(state_s,"DialogHidden"))) return 1;
    } else if (str_eq_c(kind, "MenuFlyout")) {
        if (!font_ptr || menu_count != lv_items.count) return 3;
        for (unsigned i=0; i<menu_count; ++i) menu[i].label=lv_items.items[i];
        im_menu_options options = {.alloc=alloc,.font=font_ptr,.palette=pal,.rtl=rtl,.text_scale=100,.winui_navigation=true,.keep_touch_minimum=true,
                                   .max_width=log_fw*IM_ONE,.max_height=log_fh*IM_ONE};
        if (key_count) return menu_script(out,options,menu,menu_count,menu_keys,key_count) ? 0 : 1;
        /* MenuPointer sends mouse movement before ShowAt in the reference. */
        options.pointer_open=true;
        if (!render_menu(&s,&options,menu,menu_count,state_s,menu_dump)) return 1;
    } else if (str_eq_c(kind, "TitleBar")) {
        if (!font_ptr || ctrl_w != log_fw || ctrl_h != log_fh) return 3;
        im_title_bar_options options = {
            .width = ctrl_w * IM_ONE, .title = title, .subtitle = subtitle, .flow_rtl = rtl,
            .left_inset = left_inset * IM_ONE, .right_inset = right_inset * IM_ONE,
            .left = {left_header != 0, 64 * IM_ONE, 30 * IM_ONE},
            .right = {right_header != 0, 64 * IM_ONE, 30 * IM_ONE},
            .content = {content[0] != 0, 160 * IM_ONE, 32 * IM_ONE},
            .icon = icon ? IM_ICON_CALCULATOR : IM_ICON_NONE,
            .back = back != 0, .pane = pane != 0, .inactive = inactive != 0,
            .accent_title_bars = caption_accent != 0, .caption = {.kerning = true}, .text_scale = 100
        };
        im_engine_state actual;
        if (!gallery_page_title_bar(&s, font_ptr, alloc, &options, &actual, caption_dump ? (caption_hosted ? inspect_hosted_caption : inspect_caption) : NULL)) return 1;
        if (!str_eq_c(state_s, "Normal")) {
            /* This fixture links the kit provider. Read the actual machine after drawing. */
            im_state_machine sm;
            for (size_t k = 0; k < sizeof(sm); ++k) ((unsigned char *)&sm)[k] = ((unsigned char *)actual.opaque)[k];
            bool matched = false;
            for (unsigned i = 0; i < im_templates[IM_TEMPLATE_TITLE_BAR].group_count; ++i) {
                const char *entered = im_states_current(&sm, i);
                if (entered && str_eq_c(state_s, entered)) matched = true;
            }
            if (!matched) return 3;
        }
    } else if (str_eq_c(kind, "ToolTip")) {
        im_tooltip_service svc;
        im_tooltip_service_init(&svc);
        im_tooltip tt;
        im_tooltip_init(&tt, &pal, &svc);
        im_tooltip_set_allocator(&tt, alloc);
        im_tooltip_set_rtl(&tt, rtl);
        im_tooltip_set_reduced_motion(&tt, true);
        im_tooltip_set_text(&tt, font_ptr, content, str_len_c(content));
        tt.owner_rect = bounds_dip;
        tt.work_area = (im_rect){0, 0, log_fw * IM_ONE, log_fh * IM_ONE};
        if (str_eq_c(state_s, "Opened")) {
            (void)im_tooltip_on_owner_focus(&tt, true, 0u);
            im_tooltip_paint(&tt, &s, 1000u);
        } else if (!str_eq_c(state_s, "Closed")) {
            return 3;
        }
    } else if (str_eq_c(kind, "CheckBox")) {
        im_button_state state = IM_REST;
        if (str_eq_c(state_s, "PointerOver")) state = IM_HOVER;
        else if (str_eq_c(state_s, "Pressed")) state = IM_PRESSED;
        else if (str_eq_c(state_s, "Disabled")) state = IM_DISABLED;
        else if (!str_eq_c(state_s, "Normal")) return 3;
        if (!im_draw_check_box(&s, bounds_px, state, is_checked != 0, rtl, alloc)) return 3;
    } else if (str_eq_c(kind, "Popup")) {
        if (!str_eq_c(state_s, "Normal")) return 3;
        im_radii r8 = {
            (im_fixed)(8LL * sc), (im_fixed)(8LL * sc),
            (im_fixed)(8LL * sc), (im_fixed)(8LL * sc)
        };
        if (shadow_elev > 0) {
            im_shadow_cache scache;
            im_shadow_cache_init(&scache, alloc, 0u);
            (void)im_shadow_draw(&s, &scache, bounds_px, r8, (im_fixed)(shadow_elev * IM_ONE));
            im_shadow_cache_destroy(&scache);
        }
        im_fill(&s, bounds_px, r8, IM_BRUSH_SolidBackgroundFillColorBaseBrush);
        im_stroke(&s, bounds_px, r8, sc, IM_BRUSH_SurfaceStrokeColorFlyoutBrush);
    } else {
        return 3;
    }

    for (int i = 0; i < frame_w * frame_h; ++i) big_pixels[i] |= 0xFF000000u;
    if (!write_all(out, big_pixels, (size_t)frame_w * (size_t)frame_h * 4u)) return 1;
    return 0;
}

int im_main(void) {
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (im_has_argument(L"--clip-shots")) return emit_clip_shots(out);
    if (im_has_argument(L"--path-shots")) return emit_path_shots(out);
    if (im_has_argument(L"--stored-extra")) return emit_stored_extra(out);
    if (im_has_argument(L"--stored-icon-rect")) return emit_stored_icon_rect(out);
    if (im_has_argument(L"--control-file")) return emit_control_file(out);
    uint32_t accents[7] = ACCENTS;
    if (parse_accents(accents) < 0) return 2;
    static const im_fixed pad = IM_ONE;
    for (int theme = 0; theme < 2; theme++)
        for (int style = 0; style < 2; style++)
            for (int state = 0; state < 4; state++) {
                enum { W = 160, H = 64 };
                im_surface surface = {pixels, W, H, W, {theme ? IM_LIGHT : IM_DARK, {0}}, IM_ONE, NULL, NULL, NULL, false};
                for (int k = 0; k < 7; k++) surface.palette.slot[k] = accents[k];
                for (int i = 0; i < W * H; i++) pixels[i] = theme ? 0xF3F3F3 : 0x202020;
                im_draw_button(&surface, (im_rect){20 * pad, 16 * pad, 140 * pad, 48 * pad}, (im_button_style)style, (im_button_state)state);
                if (!write_all(out, pixels, (size_t)W * H * 4)) return 1;
            }

    static const struct {
        int logical_w, logical_h, box_w, box_h;
        int radii[4];
        int scale_num, scale_den;
    } probes[] = {
        {64, 64, 48, 48, {4, 4, 4, 4}, 1, 1},
        {64, 64, 48, 48, {4, 4, 4, 4}, 3, 2},
        {64, 64, 48, 48, {4, 4, 4, 4}, 2, 1},
        {64, 64, 48, 48, {8, 8, 8, 8}, 1, 1},
        {64, 64, 48, 48, {8, 8, 8, 8}, 3, 2},
        {64, 64, 48, 48, {8, 8, 8, 8}, 2, 1},
        {64, 64, 48, 48, {16, 16, 16, 16}, 1, 1},
        {64, 64, 48, 48, {16, 16, 16, 16}, 3, 2},
        {64, 64, 48, 48, {16, 16, 16, 16}, 2, 1},
        {64, 64, 40, 20, {16, 0, 0, 0}, 1, 1},
    };
    const enum im_brush_id white = IM_BRUSH_TextFillColorPrimaryBrush;
    for (size_t idx = 0; idx < sizeof probes / sizeof probes[0]; idx++) {
        int w = probes[idx].logical_w * probes[idx].scale_num / probes[idx].scale_den;
        int h = probes[idx].logical_h * probes[idx].scale_num / probes[idx].scale_den;
        int bw = probes[idx].box_w * probes[idx].scale_num / probes[idx].scale_den;
        int bh = probes[idx].box_h * probes[idx].scale_num / probes[idx].scale_den;
        int left = (w - bw) / 2;
        int top = (h - bh) / 2;
        im_fixed scale = (im_fixed)((int64_t)IM_ONE * probes[idx].scale_num / probes[idx].scale_den);
        im_surface surface = {pixels, w, h, w, {IM_DARK, {0}}, scale, NULL, NULL, NULL, false};
        for (int i = 0; i < w * h; i++) pixels[i] = 0;
        im_radii radii = {
            (im_fixed)((int64_t)probes[idx].radii[0] * scale),
            (im_fixed)((int64_t)probes[idx].radii[1] * scale),
            (im_fixed)((int64_t)probes[idx].radii[2] * scale),
            (im_fixed)((int64_t)probes[idx].radii[3] * scale),
        };
        im_fill(&surface, (im_rect){left * IM_ONE, top * IM_ONE, (left + bw) * IM_ONE, (top + bh) * IM_ONE}, radii, white);
        if (!write_all(out, pixels, (size_t)w * (size_t)h * 4)) return 1;
    }
    return 0;
}
