/* Impossible UI: portable script/coverage font fallback, JSON order parser, and missing-glyph hex box. */
#include "fallback.h"
#include "breaks.h"
#include "fontset.h"
#include "text.h"
#include "unicode.h"

static void fb_zero(void *p, size_t n) {
    uint8_t *b = (uint8_t *)p;
    for (size_t i = 0; i < n; ++i) b[i] = 0;
}

static void fb_copy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0; i < n; ++i) d[i] = s[i];
}

static char fb_ascii_lower(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static bool fb_ascii_ieq(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a && *b) {
        if (fb_ascii_lower(*a) != fb_ascii_lower(*b)) return false;
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

static bool fb_str_eq(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a && *b) {
        if (*a != *b) return false;
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

static size_t fb_str_len_bounded(const char *s, size_t cap) {
    if (!s) return 0u;
    size_t n = 0u;
    while (n < cap && s[n] != '\0') ++n;
    return n;
}

static bool fb_copy_family(char dst[64], const char *src) {
    if (!src || src[0] == '\0') return false;
    size_t n = fb_str_len_bounded(src, 64u);
    if (n == 0u || n >= 64u) return false;
    fb_zero(dst, 64u);
    fb_copy(dst, src, n);
    return true;
}

static im_fixed fb_sat_add(im_fixed a, im_fixed b) {
    int64_t s = (int64_t)a + (int64_t)b;
    if (s > INT32_MAX) return INT32_MAX;
    if (s < INT32_MIN) return INT32_MIN;
    return (im_fixed)s;
}

uint16_t im_fallback_script_from_name(const char *name) {
    if (!name || name[0] == '\0') return 0u;
    /* Unicode 16.0 has < 200 scripts; scan until im_unicode_script_name returns "Unknown". */
    for (uint16_t id = 1u; id < 512u; ++id) {
        const char *sn = im_unicode_script_name(id);
        if (!sn || fb_str_eq(sn, "Unknown")) break;
        if (fb_ascii_ieq(sn, name)) return id;
    }
    return 0u;
}

static uint16_t fb_script_common_id(void) {
    /* Pure O(1) immutable table lookup: U+0020 SPACE always has script Common. */
    return im_unicode_script(0x0020u);
}

static uint16_t fb_script_inherited_id(void) {
    /* Pure O(1) immutable table lookup: U+0301 COMBINING ACUTE ACCENT always has script Inherited. */
    return im_unicode_script(0x0301u);
}

static bool fb_is_neutral_script(uint16_t sc) {
    return sc == 0u || sc == fb_script_common_id() || sc == fb_script_inherited_id();
}

bool im_fallback_is_non_rendering(uint32_t cp) {
    im_general_category gc = im_unicode_general_category(cp);
    if (gc == IM_GC_CC || gc == IM_GC_CF || gc == IM_GC_ZL || gc == IM_GC_ZP) return true;
    if (cp >= 0xFE00u && cp <= 0xFE0Fu) return true; /* variation selectors */
    if (cp >= 0xE0100u && cp <= 0xE01EFu) return true; /* variation selectors supplement */
    return false;
}

void im_fallback_list_init(im_fallback_list *list, im_allocator alloc) {
    if (!list) return;
    fb_zero(list, sizeof(*list));
    list->alloc = alloc;
}

void im_fallback_list_destroy(im_fallback_list *list) {
    if (!list) return;
    if (list->rules && list->alloc.free) {
        list->alloc.free(list->alloc.ctx, list->rules, (size_t)list->capacity * sizeof(im_fallback_rule));
    }
    fb_zero(list, sizeof(*list));
}

bool im_fallback_list_add_rule(im_fallback_list *list, uint16_t script_id, const char *family) {
    if (!list || !list->alloc.alloc || !list->alloc.realloc || !list->alloc.free) return false;
    if (list->count >= IM_FALLBACK_MAX_RULES) return false;
    char clean[64];
    if (!fb_copy_family(clean, family)) return false;

    if (list->count >= list->capacity) {
        uint32_t ncap = list->capacity ? list->capacity * 2u : 16u;
        if (ncap > IM_FALLBACK_MAX_RULES) ncap = IM_FALLBACK_MAX_RULES;
        if (ncap <= list->count) return false;
        size_t old_bytes = (size_t)list->capacity * sizeof(im_fallback_rule);
        size_t new_bytes = (size_t)ncap * sizeof(im_fallback_rule);
        im_fallback_rule *nr = (im_fallback_rule *)list->alloc.realloc(list->alloc.ctx, list->rules, old_bytes, new_bytes);
        if (!nr) return false;
        list->rules = nr;
        list->capacity = ncap;
    }
    im_fallback_rule *r = &list->rules[list->count++];
    r->script_id = script_id;
    fb_copy(r->family, clean, 64u);
    return true;
}

/* ---------------- Strict bounded JSON parser for fonts/fallback.json ---------------- */

typedef struct fb_json_cur {
    const char *src;
    size_t len;
    size_t pos;
    uint32_t depth;
} fb_json_cur;

static void j_skip_ws(fb_json_cur *c) {
    while (c->pos < c->len) {
        char ch = c->src[c->pos];
        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
            ++c->pos;
        } else {
            break;
        }
    }
}

static bool j_consume(fb_json_cur *c, char expected) {
    j_skip_ws(c);
    if (c->pos >= c->len || c->src[c->pos] != expected) return false;
    ++c->pos;
    return true;
}

static bool j_hex4(fb_json_cur *c, uint32_t *out) {
    if (c->pos + 4u > c->len) return false;
    uint32_t v = 0u;
    for (int i = 0; i < 4; ++i) {
        char ch = c->src[c->pos++];
        uint32_t d;
        if (ch >= '0' && ch <= '9') d = (uint32_t)(ch - '0');
        else if (ch >= 'a' && ch <= 'f') d = 10u + (uint32_t)(ch - 'a');
        else if (ch >= 'A' && ch <= 'F') d = 10u + (uint32_t)(ch - 'A');
        else return false;
        v = (v << 4) | d;
    }
    *out = v;
    return true;
}

static bool j_append_utf8(char *out, size_t cap, size_t *io_len, uint32_t cp) {
    if (cp == 0u || cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) return false;
    uint8_t buf[4];
    size_t n = 0u;
    if (cp < 0x80u) {
        buf[0] = (uint8_t)cp;
        n = 1u;
    } else if (cp < 0x800u) {
        buf[0] = (uint8_t)(0xC0u | (cp >> 6));
        buf[1] = (uint8_t)(0x80u | (cp & 0x3Fu));
        n = 2u;
    } else if (cp < 0x10000u) {
        buf[0] = (uint8_t)(0xE0u | (cp >> 12));
        buf[1] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
        buf[2] = (uint8_t)(0x80u | (cp & 0x3Fu));
        n = 3u;
    } else {
        buf[0] = (uint8_t)(0xF0u | (cp >> 18));
        buf[1] = (uint8_t)(0x80u | ((cp >> 12) & 0x3Fu));
        buf[2] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
        buf[3] = (uint8_t)(0x80u | (cp & 0x3Fu));
        n = 4u;
    }
    if (*io_len + n >= cap) return false;
    for (size_t i = 0; i < n; ++i) out[(*io_len)++] = (char)buf[i];
    return true;
}

static bool j_parse_string(fb_json_cur *c, char *out, size_t cap) {
    j_skip_ws(c);
    if (c->pos >= c->len || c->src[c->pos] != '"') return false;
    ++c->pos;
    size_t olen = 0u;
    while (c->pos < c->len) {
        uint8_t b = (uint8_t)c->src[c->pos];
        if (b == '"') {
            ++c->pos;
            out[olen] = '\0';
            return true;
        }
        if (b < 0x20u) return false; /* unescaped control char or embedded NUL */
        if (b == '\\') {
            ++c->pos;
            if (c->pos >= c->len) return false;
            char esc = c->src[c->pos++];
            switch (esc) {
                case '"':  if (!j_append_utf8(out, cap, &olen, '"')) return false; break;
                case '\\': if (!j_append_utf8(out, cap, &olen, '\\')) return false; break;
                case '/':  if (!j_append_utf8(out, cap, &olen, '/')) return false; break;
                case 'b':  if (!j_append_utf8(out, cap, &olen, 0x08u)) return false; break;
                case 'f':  if (!j_append_utf8(out, cap, &olen, 0x0Cu)) return false; break;
                case 'n':  if (!j_append_utf8(out, cap, &olen, 0x0Au)) return false; break;
                case 'r':  if (!j_append_utf8(out, cap, &olen, 0x0Du)) return false; break;
                case 't':  if (!j_append_utf8(out, cap, &olen, 0x09u)) return false; break;
                case 'u': {
                    uint32_t u1 = 0u;
                    if (!j_hex4(c, &u1)) return false;
                    if (u1 == 0u) return false; /* reject embedded NUL */
                    if (u1 >= 0xDC00u && u1 <= 0xDFFFu) return false; /* lone low surrogate */
                    uint32_t cp = u1;
                    if (u1 >= 0xD800u && u1 <= 0xDBFFu) {
                        if (c->pos + 2u > c->len || c->src[c->pos] != '\\' || c->src[c->pos + 1u] != 'u') return false;
                        c->pos += 2u;
                        uint32_t u2 = 0u;
                        if (!j_hex4(c, &u2) || u2 < 0xDC00u || u2 > 0xDFFFu) return false;
                        cp = 0x10000u + (((u1 - 0xD800u) << 10) | (u2 - 0xDC00u));
                    }
                    if (!j_append_utf8(out, cap, &olen, cp)) return false;
                    break;
                }
                default: return false;
            }
        } else if (b < 0x80u) {
            if (olen + 1u >= cap) return false;
            out[olen++] = (char)b;
            ++c->pos;
        } else {
            /* Strict UTF-8 validation: reject invalid bytes instead of silently replacing with U+FFFD. */
            uint32_t cp = 0u;
            size_t step = im_utf8_decode(c->src + c->pos, c->len - c->pos, &cp);
            if (step < 2u || cp == 0xFFFDu) {
                /* Only permit explicit valid U+FFFD sequence EF BF BD. */
                if (!(step == 3u && (uint8_t)c->src[c->pos] == 0xEFu &&
                      (uint8_t)c->src[c->pos + 1u] == 0xBFu && (uint8_t)c->src[c->pos + 2u] == 0xBDu)) {
                    return false;
                }
            }
            if (!j_append_utf8(out, cap, &olen, cp)) return false;
            c->pos += step;
        }
    }
    return false;
}

static bool j_parse_uint(fb_json_cur *c, uint32_t *out) {
    j_skip_ws(c);
    if (c->pos >= c->len) return false;
    char first = c->src[c->pos];
    if (first < '0' || first > '9') return false;
    uint64_t val = 0u;
    if (first == '0') {
        ++c->pos;
        if (c->pos < c->len && c->src[c->pos] >= '0' && c->src[c->pos] <= '9') return false;
    } else {
        while (c->pos < c->len && c->src[c->pos] >= '0' && c->src[c->pos] <= '9') {
            val = val * 10u + (uint64_t)(c->src[c->pos++] - '0');
            if (val > UINT32_MAX) return false;
        }
    }
    /* Reject fractional or exponent suffixes for integer fields. */
    if (c->pos < c->len && (c->src[c->pos] == '.' || c->src[c->pos] == 'e' || c->src[c->pos] == 'E')) {
        return false;
    }
    *out = (uint32_t)val;
    return true;
}

static bool j_parse_family_array(fb_json_cur *c, im_fallback_list *tmp, uint16_t script_id) {
    if (c->depth >= IM_FALLBACK_MAX_DEPTH) return false;
    if (!j_consume(c, '[')) return false;
    ++c->depth;
    j_skip_ws(c);
    if (c->pos < c->len && c->src[c->pos] == ']') {
        ++c->pos;
        --c->depth;
        return true;
    }
    for (;;) {
        char fam[64];
        if (!j_parse_string(c, fam, sizeof(fam))) return false;
        if (fam[0] == '\0') return false;
        if (!im_fallback_list_add_rule(tmp, script_id, fam)) return false;
        j_skip_ws(c);
        if (c->pos >= c->len) return false;
        if (c->src[c->pos] == ',') {
            ++c->pos;
            continue;
        }
        if (c->src[c->pos] == ']') {
            ++c->pos;
            --c->depth;
            return true;
        }
        return false;
    }
}

bool im_fallback_list_parse_json(im_fallback_list *list, im_allocator alloc,
                                 const char *json, size_t len) {
    if (!list || !json || len == 0u || len > IM_FALLBACK_MAX_JSON_BYTES) return false;
    if (!alloc.alloc || !alloc.realloc || !alloc.free) return false;

    im_fallback_list tmp;
    im_fallback_list_init(&tmp, alloc);

    fb_json_cur cur = { json, len, 0u, 0u };
    bool seen_version = false;
    bool seen_default = false;
    bool seen_scripts = false;
    uint32_t version = 0u;

    if (!j_consume(&cur, '{')) goto fail;
    ++cur.depth;
    j_skip_ws(&cur);
    if (cur.pos < cur.len && cur.src[cur.pos] == '}') goto fail; /* missing version */

    for (;;) {
        char key[64];
        if (!j_parse_string(&cur, key, sizeof(key))) goto fail;
        if (!j_consume(&cur, ':')) goto fail;

        if (fb_str_eq(key, "version")) {
            if (seen_version) goto fail;
            seen_version = true;
            if (!j_parse_uint(&cur, &version) || version != 1u) goto fail;
        } else if (fb_str_eq(key, "default")) {
            if (seen_default) goto fail;
            seen_default = true;
            if (!j_parse_family_array(&cur, &tmp, 0u)) goto fail;
        } else if (fb_str_eq(key, "scripts")) {
            if (seen_scripts) goto fail;
            seen_scripts = true;
            if (cur.depth >= IM_FALLBACK_MAX_DEPTH) goto fail;
            if (!j_consume(&cur, '{')) goto fail;
            ++cur.depth;
            j_skip_ws(&cur);
            if (cur.pos < cur.len && cur.src[cur.pos] == '}') {
                ++cur.pos;
                --cur.depth;
            } else {
                uint16_t seen_sc[IM_FALLBACK_MAX_RULES];
                uint32_t seen_sc_count = 0u;
                for (;;) {
                    char sname[64];
                    if (!j_parse_string(&cur, sname, sizeof(sname))) goto fail;
                    if (!j_consume(&cur, ':')) goto fail;
                    uint16_t sid = im_fallback_script_from_name(sname);
                    if (sid == 0u) goto fail; /* unknown script name */
                    for (uint32_t i = 0; i < seen_sc_count; ++i) {
                        if (seen_sc[i] == sid) goto fail; /* duplicate script key */
                    }
                    if (seen_sc_count >= IM_FALLBACK_MAX_RULES) goto fail;
                    seen_sc[seen_sc_count++] = sid;
                    if (!j_parse_family_array(&cur, &tmp, sid)) goto fail;
                    j_skip_ws(&cur);
                    if (cur.pos >= cur.len) goto fail;
                    if (cur.src[cur.pos] == ',') {
                        ++cur.pos;
                        continue;
                    }
                    if (cur.src[cur.pos] == '}') {
                        ++cur.pos;
                        --cur.depth;
                        break;
                    }
                    goto fail;
                }
            }
        } else {
            goto fail; /* unknown top-level key */
        }

        j_skip_ws(&cur);
        if (cur.pos >= cur.len) goto fail;
        if (cur.src[cur.pos] == ',') {
            ++cur.pos;
            continue;
        }
        if (cur.src[cur.pos] == '}') {
            ++cur.pos;
            --cur.depth;
            break;
        }
        goto fail;
    }

    j_skip_ws(&cur);
    if (cur.pos != cur.len || !seen_version) goto fail;

    /* Atomic swap into caller's list (frees any prior valid list only after full success). */
    im_fallback_list_destroy(list);
    *list = tmp;
    return true;

fail:
    im_fallback_list_destroy(&tmp);
    return false;
}

/* ---------------- Runtime pointer-stable fallback chain ---------------- */

void im_font_fallback_init(im_font_fallback *fb, im_allocator alloc) {
    if (!fb) return;
    fb_zero(fb, sizeof(*fb));
    fb->alloc = alloc;
}

void im_font_fallback_destroy(im_font_fallback *fb) {
    if (!fb) return;
    if (fb->alloc.free) {
        im_fallback_owned_font *node = fb->owned_fonts;
        while (node) {
            im_fallback_owned_font *next = node->next;
            fb->alloc.free(fb->alloc.ctx, node, sizeof(im_fallback_owned_font));
            node = next;
        }
        if (fb->entries) {
            fb->alloc.free(fb->alloc.ctx, fb->entries, (size_t)fb->capacity * sizeof(im_fallback_entry));
        }
    }
    fb_zero(fb, sizeof(*fb));
}

bool im_font_fallback_add(im_font_fallback *fb, uint16_t script_id, const char *family, const im_font *font) {
    if (!fb || !font || !font->data) return false;
    if (!fb->alloc.alloc || !fb->alloc.realloc || !fb->alloc.free) return false;
    if (fb->count >= IM_FALLBACK_MAX_RULES) return false;

    if (fb->count >= fb->capacity) {
        uint32_t ncap = fb->capacity ? fb->capacity * 2u : 16u;
        if (ncap > IM_FALLBACK_MAX_RULES) ncap = IM_FALLBACK_MAX_RULES;
        if (ncap <= fb->count) return false;
        size_t old_bytes = (size_t)fb->capacity * sizeof(im_fallback_entry);
        size_t new_bytes = (size_t)ncap * sizeof(im_fallback_entry);
        im_fallback_entry *ne = (im_fallback_entry *)fb->alloc.realloc(fb->alloc.ctx, fb->entries, old_bytes, new_bytes);
        if (!ne) return false;
        fb->entries = ne;
        fb->capacity = ncap;
    }

    im_fallback_entry *e = &fb->entries[fb->count++];
    fb_zero(e, sizeof(*e));
    e->script_id = script_id;
    e->font = font;
    if (family && family[0] != '\0') {
        size_t n = fb_str_len_bounded(family, 63u);
        fb_copy(e->family, family, n);
    }
    ++fb->generation;
    return true;
}

static const im_font *fb_find_owned_face(const im_font_fallback *fb, const im_font *cand) {
    for (const im_fallback_owned_font *n = fb->owned_fonts; n; n = n->next) {
        if (n->font.data == cand->data && n->font.size == cand->size && n->font.face_id == cand->face_id) {
            return &n->font;
        }
    }
    return NULL;
}

bool im_font_fallback_add_owned(im_font_fallback *fb, uint16_t script_id, const char *family, const im_font *font) {
    if (!fb || !font || !font->data) return false;
    if (!fb->alloc.alloc || !fb->alloc.realloc || !fb->alloc.free) return false;
    if (fb->count >= IM_FALLBACK_MAX_RULES) return false;

    const im_font *existing = fb_find_owned_face(fb, font);
    if (existing) {
        return im_font_fallback_add(fb, script_id, family, existing);
    }

    im_fallback_owned_font *node = (im_fallback_owned_font *)fb->alloc.alloc(fb->alloc.ctx, sizeof(im_fallback_owned_font));
    if (!node) return false;
    node->font = *font;
    node->next = fb->owned_fonts;
    fb->owned_fonts = node;

    if (!im_font_fallback_add(fb, script_id, family, &node->font)) {
        fb->owned_fonts = node->next;
        fb->alloc.free(fb->alloc.ctx, node, sizeof(im_fallback_owned_font));
        return false;
    }
    return true;
}

bool im_font_fallback_build_from_fontset(im_font_fallback *fb, im_allocator alloc,
                                         const im_fallback_list *list, const struct im_fontset *fs,
                                         uint16_t weight, uint8_t stretch, uint8_t slope) {
    if (!fb || !list || !fs) return false;
    if (!alloc.alloc || !alloc.realloc || !alloc.free) return false;

    im_font_fallback tmp;
    im_font_fallback_init(&tmp, alloc);

    for (uint32_t i = 0; i < list->count; ++i) {
        const im_fallback_rule *rule = &list->rules[i];
        im_font opened;
        if (!im_fontset_open_exact(fs, rule->family, weight, stretch, (im_font_slope)slope, &opened, NULL)) {
            /* Absent or damaged configured family: skip cleanly without leaving a gap. */
            continue;
        }
        if (!im_font_fallback_add_owned(&tmp, rule->script_id, rule->family, &opened)) {
            im_font_fallback_destroy(&tmp);
            return false;
        }
    }

    uint64_t next_gen = fb->generation + 1u;
    im_font_fallback_destroy(fb);
    tmp.generation = next_gen;
    *fb = tmp;
    return true;
}

/* ---------------- Grapheme-atomic cluster resolution & run splitting ---------------- */

static bool fb_font_covers_all(const im_font *font, const uint32_t *cps, size_t cp_count) {
    if (!font || !font->data) return false;
    for (size_t i = 0; i < cp_count; ++i) {
        if (im_fallback_is_non_rendering(cps[i])) continue;
        if (im_font_glyph_index(font, cps[i]) == 0u) return false;
    }
    return true;
}

static uint32_t fb_first_rendering_cp(const uint32_t *cps, size_t cp_count) {
    for (size_t i = 0; i < cp_count; ++i) {
        if (!im_fallback_is_non_rendering(cps[i])) return cps[i];
    }
    return 0u;
}

const im_font *im_fallback_resolve_cluster(const im_font *primary, const im_font_fallback *fb,
                                           const uint32_t *cps, size_t cp_count,
                                           uint16_t script_id, uint32_t *out_missing_cp) {
    if (out_missing_cp) *out_missing_cp = 0u;
    if (!cps || cp_count == 0u) return primary;

    uint32_t base_cp = fb_first_rendering_cp(cps, cp_count);
    if (base_cp == 0u) {
        /* Purely non-rendering cluster (control, joiner, VS, soft hyphen): keep primary, never tofu. */
        return primary;
    }

    /* Pass 1: primary covers the entire grapheme cluster. */
    if (fb_font_covers_all(primary, cps, cp_count)) return primary;

    /* Private Use Area (Gc=Co) is private to the primary font: never fall back to unrelated PUA glyphs in another font. */
    if (im_unicode_general_category(base_cp) == IM_GC_CO) {
        if (out_missing_cp) *out_missing_cp = base_cp;
        return NULL;
    }

    /* Pass 2: script-specific fallback entries covering the entire grapheme cluster. */
    if (fb && !fb_is_neutral_script(script_id)) {
        for (uint32_t i = 0; i < fb->count; ++i) {
            if (fb->entries[i].script_id != script_id) continue;
            if (fb_font_covers_all(fb->entries[i].font, cps, cp_count)) return fb->entries[i].font;
        }
    }

    /* Pass 3: Common script entries (when cluster script is Common) then default (script_id == 0) entries. */
    if (fb) {
        uint16_t common_id = fb_script_common_id();
        if (script_id == common_id && common_id != 0u) {
            for (uint32_t i = 0; i < fb->count; ++i) {
                if (fb->entries[i].script_id != common_id) continue;
                if (fb_font_covers_all(fb->entries[i].font, cps, cp_count)) return fb->entries[i].font;
            }
        }
        for (uint32_t i = 0; i < fb->count; ++i) {
            if (fb->entries[i].script_id != 0u) continue;
            if (fb_font_covers_all(fb->entries[i].font, cps, cp_count)) return fb->entries[i].font;
        }
    }

    /* Pass 4: no single font covers every scalar in the cluster; keep the grapheme atomic by
       selecting the first font that covers the base rendering scalar (never splitting base + mark). */
    if (primary && primary->data && im_font_glyph_index(primary, base_cp) != 0u) return primary;
    if (fb && !fb_is_neutral_script(script_id)) {
        for (uint32_t i = 0; i < fb->count; ++i) {
            if (fb->entries[i].script_id != script_id) continue;
            if (fb->entries[i].font && im_font_glyph_index(fb->entries[i].font, base_cp) != 0u) {
                return fb->entries[i].font;
            }
        }
    }
    if (fb) {
        uint16_t common_id = fb_script_common_id();
        if (script_id == common_id && common_id != 0u) {
            for (uint32_t i = 0; i < fb->count; ++i) {
                if (fb->entries[i].script_id != common_id) continue;
                if (fb->entries[i].font && im_font_glyph_index(fb->entries[i].font, base_cp) != 0u) {
                    return fb->entries[i].font;
                }
            }
        }
        for (uint32_t i = 0; i < fb->count; ++i) {
            if (fb->entries[i].script_id != 0u) continue;
            if (fb->entries[i].font && im_font_glyph_index(fb->entries[i].font, base_cp) != 0u) {
                return fb->entries[i].font;
            }
        }
    }

    if (out_missing_cp) *out_missing_cp = base_cp;
    return NULL;
}

static uint16_t fb_cluster_raw_script(const uint32_t *cps, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        uint16_t sc = im_unicode_script(cps[i]);
        if (!fb_is_neutral_script(sc)) return sc;
    }
    return fb_script_common_id();
}

bool im_fallback_split_runs(const im_font *primary, const im_font_fallback *fb,
                            const char *utf8, size_t utf8_len, im_allocator alloc,
                            im_fallback_run **out_runs, uint32_t *out_count) {
    if (!out_runs || !out_count) return false;
    *out_runs = NULL;
    *out_count = 0u;
    if (!alloc.alloc || !alloc.realloc || !alloc.free) return false;
    if (!utf8 && utf8_len > 0u) return false;
    if (utf8_len > (size_t)(UINT32_MAX - 1u)) return false;
    if (utf8_len == 0u) return true;

    /* Pass 1: count decoded scalars. */
    size_t cp_count = 0u;
    for (size_t pos = 0u; pos < utf8_len; ) {
        uint32_t cp = 0u;
        size_t step = im_utf8_decode(utf8 + pos, utf8_len - pos, &cp);
        if (step == 0u) break;
        pos += step;
        ++cp_count;
    }
    if (cp_count == 0u) return true;

    if (cp_count > SIZE_MAX / sizeof(uint32_t) - 1u) return false;
    uint32_t *cps = (uint32_t *)alloc.alloc(alloc.ctx, cp_count * sizeof(uint32_t));
    uint32_t *offs = (uint32_t *)alloc.alloc(alloc.ctx, (cp_count + 1u) * sizeof(uint32_t));
    uint8_t *gbreaks = (uint8_t *)alloc.alloc(alloc.ctx, (cp_count + 1u) * sizeof(uint8_t));
    if (!cps || !offs || !gbreaks) {
        if (cps) alloc.free(alloc.ctx, cps, cp_count * sizeof(uint32_t));
        if (offs) alloc.free(alloc.ctx, offs, (cp_count + 1u) * sizeof(uint32_t));
        if (gbreaks) alloc.free(alloc.ctx, gbreaks, (cp_count + 1u) * sizeof(uint8_t));
        return false;
    }

    size_t idx = 0u;
    for (size_t pos = 0u; pos < utf8_len; ) {
        uint32_t cp = 0u;
        size_t step = im_utf8_decode(utf8 + pos, utf8_len - pos, &cp);
        if (step == 0u) break;
        cps[idx] = cp;
        offs[idx] = (uint32_t)pos;
        pos += step;
        ++idx;
    }
    offs[idx] = (uint32_t)utf8_len;

    if (!im_breaks_grapheme(cps, cp_count, gbreaks, cp_count + 1u)) {
        alloc.free(alloc.ctx, cps, cp_count * sizeof(uint32_t));
        alloc.free(alloc.ctx, offs, (cp_count + 1u) * sizeof(uint32_t));
        alloc.free(alloc.ctx, gbreaks, (cp_count + 1u) * sizeof(uint8_t));
        return false;
    }

    /* Count grapheme clusters so we can resolve contextual scripts cleanly. */
    size_t cluster_count = 0u;
    for (size_t i = 0u; i < cp_count; ) {
        size_t j = i + 1u;
        while (j < cp_count && gbreaks[j] == 0u) ++j;
        ++cluster_count;
        i = j;
    }

    uint16_t *cluster_scripts = (uint16_t *)alloc.alloc(alloc.ctx, cluster_count * sizeof(uint16_t));
    im_fallback_run *runs = (im_fallback_run *)alloc.alloc(alloc.ctx, cluster_count * sizeof(im_fallback_run));
    if (!cluster_scripts || !runs) {
        if (cluster_scripts) alloc.free(alloc.ctx, cluster_scripts, cluster_count * sizeof(uint16_t));
        if (runs) alloc.free(alloc.ctx, runs, cluster_count * sizeof(im_fallback_run));
        alloc.free(alloc.ctx, cps, cp_count * sizeof(uint32_t));
        alloc.free(alloc.ctx, offs, (cp_count + 1u) * sizeof(uint32_t));
        alloc.free(alloc.ctx, gbreaks, (cp_count + 1u) * sizeof(uint8_t));
        return false;
    }

    /* Extract raw cluster scripts, then resolve neutral (Common/Inherited) clusters contextually. */
    size_t ci = 0u;
    uint16_t first_specific = 0u;
    for (size_t i = 0u; i < cp_count; ) {
        size_t j = i + 1u;
        while (j < cp_count && gbreaks[j] == 0u) ++j;
        uint16_t sc = fb_cluster_raw_script(cps + i, j - i);
        cluster_scripts[ci] = sc;
        if (first_specific == 0u && !fb_is_neutral_script(sc)) first_specific = sc;
        ++ci;
        i = j;
    }
    uint16_t cur_sc = first_specific ? first_specific : fb_script_common_id();
    for (size_t k = 0u; k < cluster_count; ++k) {
        if (!fb_is_neutral_script(cluster_scripts[k])) {
            cur_sc = cluster_scripts[k];
        } else {
            cluster_scripts[k] = cur_sc;
        }
    }

    uint32_t rcount = 0u;
    ci = 0u;
    for (size_t i = 0u; i < cp_count; ) {
        size_t j = i + 1u;
        while (j < cp_count && gbreaks[j] == 0u) ++j;
        uint16_t sc = cluster_scripts[ci++];
        uint32_t missing_cp = 0u;
        const im_font *chosen = im_fallback_resolve_cluster(primary, fb, cps + i, j - i, sc, &missing_cp);
        uint32_t bstart = offs[i];
        uint32_t bend = offs[j];

        /* Coalesce adjacent covered clusters sharing (font, script). Never coalesce font == NULL. */
        if (chosen != NULL && rcount > 0u &&
            runs[rcount - 1u].font == chosen && runs[rcount - 1u].script == sc) {
            runs[rcount - 1u].byte_end = bend;
        } else {
            runs[rcount].byte_start = bstart;
            runs[rcount].byte_end = bend;
            runs[rcount].font = chosen;
            runs[rcount].script = sc;
            runs[rcount].first_missing_cp = missing_cp;
            ++rcount;
        }
        i = j;
    }

    /* Shrink-to-fit runs array so caller frees with (*out_count) * sizeof(im_fallback_run). */
    if (rcount < cluster_count) {
        im_fallback_run *shrunk = (im_fallback_run *)alloc.realloc(
            alloc.ctx, runs, cluster_count * sizeof(im_fallback_run), (size_t)rcount * sizeof(im_fallback_run));
        if (shrunk) runs = shrunk;
        else {
            /* If realloc fails on shrink, copy into exact-sized buffer or fail cleanly. */
            im_fallback_run *exact = (im_fallback_run *)alloc.alloc(alloc.ctx, (size_t)rcount * sizeof(im_fallback_run));
            if (!exact) {
                alloc.free(alloc.ctx, runs, cluster_count * sizeof(im_fallback_run));
                alloc.free(alloc.ctx, cluster_scripts, cluster_count * sizeof(uint16_t));
                alloc.free(alloc.ctx, cps, cp_count * sizeof(uint32_t));
                alloc.free(alloc.ctx, offs, (cp_count + 1u) * sizeof(uint32_t));
                alloc.free(alloc.ctx, gbreaks, (cp_count + 1u) * sizeof(uint8_t));
                return false;
            }
            fb_copy(exact, runs, (size_t)rcount * sizeof(im_fallback_run));
            alloc.free(alloc.ctx, runs, cluster_count * sizeof(im_fallback_run));
            runs = exact;
        }
    }

    alloc.free(alloc.ctx, cluster_scripts, cluster_count * sizeof(uint16_t));
    alloc.free(alloc.ctx, cps, cp_count * sizeof(uint32_t));
    alloc.free(alloc.ctx, offs, (cp_count + 1u) * sizeof(uint32_t));
    alloc.free(alloc.ctx, gbreaks, (cp_count + 1u) * sizeof(uint8_t));

    *out_runs = runs;
    *out_count = rcount;
    return true;
}

/* ---------------- Portable missing-glyph hex box (tofu) ---------------- */

/* 3x5 bitmap glyphs for hex digits 0..F (5 rows, bits 2..0 left-to-right). */
static const uint8_t k_hex_3x5[16][5] = {
    { 0x7, 0x5, 0x5, 0x5, 0x7 }, /* 0 */
    { 0x2, 0x6, 0x2, 0x2, 0x7 }, /* 1 */
    { 0x7, 0x1, 0x7, 0x4, 0x7 }, /* 2 */
    { 0x7, 0x1, 0x7, 0x1, 0x7 }, /* 3 */
    { 0x5, 0x5, 0x7, 0x1, 0x1 }, /* 4 */
    { 0x7, 0x4, 0x7, 0x1, 0x7 }, /* 5 */
    { 0x7, 0x4, 0x7, 0x5, 0x7 }, /* 6 */
    { 0x7, 0x1, 0x2, 0x2, 0x2 }, /* 7 */
    { 0x7, 0x5, 0x7, 0x5, 0x7 }, /* 8 */
    { 0x7, 0x5, 0x7, 0x1, 0x7 }, /* 9 */
    { 0x2, 0x5, 0x7, 0x5, 0x5 }, /* A */
    { 0x6, 0x5, 0x6, 0x5, 0x6 }, /* B */
    { 0x7, 0x4, 0x4, 0x4, 0x7 }, /* C */
    { 0x6, 0x5, 0x5, 0x5, 0x6 }, /* D */
    { 0x7, 0x4, 0x6, 0x4, 0x7 }, /* E */
    { 0x7, 0x4, 0x6, 0x4, 0x4 }, /* F */
};

static void fb_missing_box_geom(im_fixed font_size, uint32_t cp,
                                im_fixed *out_adv_fx, int32_t *out_box_w_px, int32_t *out_box_h_px) {
    bool six = (cp > 0xFFFFu);
    int cols = six ? 3 : 2;
    /* Frame width must hold 1px left+right border + 1px inner pad each side + 3px/col + 1px gap. */
    int32_t min_box_w = cols * 3 + (cols - 1) + 4; /* 11 px for 4-digit, 15 px for 6-digit */
    int32_t min_box_h = 5 * 2 + 1 + 4;             /* 15 px */
    int64_t raw_adv_fx = six ? (int64_t)font_size : (((int64_t)font_size * 3 + 2) / 4);
    int32_t adv_px = (int32_t)((raw_adv_fx + (IM_ONE / 2)) >> 16);
    if (adv_px < min_box_w + 2) adv_px = min_box_w + 2; /* 1 px left + 1 px right margin around frame */
    int32_t box_w = adv_px - 2;
    int32_t box_h = (int32_t)((((int64_t)font_size * 9 + 5) / 10 + (IM_ONE / 2)) >> 16);
    if (box_h < min_box_h) box_h = min_box_h;
    int64_t adv_fx = (int64_t)adv_px * (int64_t)IM_ONE;
    if (adv_fx > INT32_MAX) adv_fx = INT32_MAX;
    if (out_adv_fx) *out_adv_fx = (im_fixed)adv_fx;
    if (out_box_w_px) *out_box_w_px = box_w;
    if (out_box_h_px) *out_box_h_px = box_h;
}

im_fixed im_fallback_missing_glyph_advance(im_fixed font_size, uint32_t cp) {
    if (font_size <= 0) return 0;
    im_fixed adv = 0;
    fb_missing_box_geom(font_size, cp, &adv, NULL, NULL);
    return adv;
}

bool im_fallback_draw_missing_glyph(im_surface *surface, im_fixed x, im_fixed y,
                                    im_fixed font_size, uint32_t argb, uint32_t cp) {
    if (!surface || font_size <= 0) return false;
    if (cp > 0x10FFFFu) cp = 0xFFFDu;

    bool six = (cp > 0xFFFFu);
    int cols = six ? 3 : 2;
    im_fixed px = IM_ONE;
    int32_t box_w_px = 0, box_h_px = 0;
    fb_missing_box_geom(font_size, cp, NULL, &box_w_px, &box_h_px);

    /* Snap box origin to whole pixels so the 1 px border and 3x5 hex digits are crisp at any baseline. */
    im_fixed sx_snap = (im_fixed)((((int64_t)x + (IM_ONE / 2)) >> 16) << 16);
    im_fixed sy_snap = (im_fixed)((((int64_t)y + (IM_ONE / 2)) >> 16) << 16);
    im_fixed bx = fb_sat_add(sx_snap, px);
    im_fixed ascent_fx = (im_fixed)(((int64_t)box_h_px * 85 / 100) * (int64_t)IM_ONE);
    im_fixed by = fb_sat_add(sy_snap, -ascent_fx);
    im_fixed bw = (im_fixed)((int64_t)box_w_px * (int64_t)IM_ONE);
    im_fixed bh = (im_fixed)((int64_t)box_h_px * (int64_t)IM_ONE);
    im_radii zr = { 0, 0, 0, 0 };

    /* 1 px rectangular border. */
    im_fill_argb(surface, (im_rect){ bx, by, fb_sat_add(bx, bw), fb_sat_add(by, px) }, zr, argb);
    im_fill_argb(surface, (im_rect){ bx, fb_sat_add(by, bh - px), fb_sat_add(bx, bw), fb_sat_add(by, bh) }, zr, argb);
    im_fill_argb(surface, (im_rect){ bx, by, fb_sat_add(bx, px), fb_sat_add(by, bh) }, zr, argb);
    im_fill_argb(surface, (im_rect){ fb_sat_add(bx, bw - px), by, fb_sat_add(bx, bw), fb_sat_add(by, bh) }, zr, argb);

    /* Compute integer pixel scale for the 2x2 (4-digit) or 3x2 (6-digit) hex grid inside the border. */
    int32_t inner_w = box_w_px - 4;
    int32_t inner_h = box_h_px - 4;
    int32_t grid_w_units = cols * 3 + (cols - 1);
    int32_t grid_h_units = 2 * 5 + 1;
    int32_t scale_x = inner_w / grid_w_units;
    int32_t scale_y = inner_h / grid_h_units;
    int32_t cell = scale_x < scale_y ? scale_x : scale_y;
    if (cell < 1) cell = 1;

    int32_t drawn_w = grid_w_units * cell;
    int32_t drawn_h = grid_h_units * cell;
    int32_t pad_x = 2 + (inner_w - drawn_w) / 2;
    int32_t pad_y = 2 + (inner_h - drawn_h) / 2;
    if (pad_x < 1) pad_x = 1;
    if (pad_y < 1) pad_y = 1;

    uint8_t digits[6];
    int ndigits = six ? 6 : 4;
    for (int d = 0; d < ndigits; ++d) {
        int shift = (ndigits - 1 - d) * 4;
        digits[d] = (uint8_t)((cp >> shift) & 0xFu);
    }

    for (int d = 0; d < ndigits; ++d) {
        int row = d / cols;
        int col = d % cols;
        int32_t dx_px = pad_x + col * 4 * cell;
        int32_t dy_px = pad_y + row * 6 * cell;
        uint8_t val = digits[d];
        for (int r = 0; r < 5; ++r) {
            uint8_t bits = k_hex_3x5[val][r];
            for (int c = 0; c < 3; ++c) {
                if ((bits & (uint8_t)(1u << (2 - c))) == 0u) continue;
                im_fixed rx0 = fb_sat_add(bx, (im_fixed)((int64_t)(dx_px + c * cell) * (int64_t)IM_ONE));
                im_fixed ry0 = fb_sat_add(by, (im_fixed)((int64_t)(dy_px + r * cell) * (int64_t)IM_ONE));
                im_fixed rx1 = fb_sat_add(rx0, (im_fixed)((int64_t)cell * (int64_t)IM_ONE));
                im_fixed ry1 = fb_sat_add(ry0, (im_fixed)((int64_t)cell * (int64_t)IM_ONE));
                im_fill_argb(surface, (im_rect){ rx0, ry0, rx1, ry1 }, zr, argb);
            }
        }
    }
    return true;
}
