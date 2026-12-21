/* Impossible UI: portable font collection, metadata parser, and DirectWrite-compatible face matching.
   Portable: integers only, no system calls, no C library. */
#include "fontset.h"
#include "font_variable.h"

static void fs_zero(void *dst, size_t n) {
    uint8_t *p = (uint8_t *)dst;
    for (size_t i = 0; i < n; i++) p[i] = 0u;
}

static uint16_t rd_u16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t rd_u32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static char ascii_lower(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static size_t str_len_max(const char *s, size_t cap) {
    size_t n = 0;
    while (n < cap && s[n]) n++;
    return n;
}

static void str_copy_cap(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0) return;
    size_t i = 0;
    if (src) {
        while (i + 1 < cap && src[i]) {
            dst[i] = src[i];
            i++;
        }
    }
    dst[i] = '\0';
}

static bool fs_find_table(const uint8_t *data, size_t size, uint32_t sfnt_off, uint32_t tag,
                          uint32_t *out_off, uint32_t *out_len) {
    if (sfnt_off > size || size - sfnt_off < 12u) return false;
    uint16_t num_tables = rd_u16(data + sfnt_off + 4u);
    if (num_tables == 0u || num_tables > 512u) return false;
    size_t dir_bytes = (size_t)num_tables * 16u;
    if (size - sfnt_off - 12u < dir_bytes) return false;
    const uint8_t *rec = data + sfnt_off + 12u;
    for (uint16_t i = 0; i < num_tables; i++, rec += 16) {
        if (rd_u32(rec) == tag) {
            uint32_t off = rd_u32(rec + 8u);
            uint32_t len = rd_u32(rec + 12u);
            if ((size_t)off > size || (size_t)len > size - (size_t)off) return false;
            *out_off = off;
            *out_len = len;
            return true;
        }
    }
    return false;
}

static bool fs_valid_sfnt_tag(uint32_t tag) {
    return tag == 0x00010000u || tag == 0x74727565u /* 'true' */ || tag == 0x4F54544Fu /* 'OTTO' */;
}

static bool fs_get_sfnt_offset(const uint8_t *data, size_t size, uint32_t face_index,
                               uint32_t *out_off, uint32_t *out_face_count) {
    if (!data || size < 12u) return false;
    uint32_t tag = rd_u32(data);
    if (tag == 0x74746366u /* 'ttcf' */) {
        uint32_t num_faces = rd_u32(data + 8u);
        if (num_faces == 0u || num_faces > 256u) return false;
        if (face_index >= num_faces) return false;
        if ((size_t)12u + (size_t)num_faces * 4u > size) return false;
        uint32_t off = rd_u32(data + 12u + (size_t)face_index * 4u);
        if (off > size || size - off < 12u) return false;
        if (!fs_valid_sfnt_tag(rd_u32(data + off))) return false;
        *out_off = off;
        if (out_face_count) *out_face_count = num_faces;
        return true;
    }
    if (!fs_valid_sfnt_tag(tag)) return false;
    if (face_index != 0u) return false;
    *out_off = 0u;
    if (out_face_count) *out_face_count = 1u;
    return true;
}

static size_t encode_utf8_cp(uint32_t cp, char *dst, size_t cap, size_t out) {
    if (cp < 0x80u) {
        if (out + 1u < cap) dst[out++] = (char)cp;
    } else if (cp < 0x800u) {
        if (out + 2u < cap) {
            dst[out++] = (char)(0xC0u | (cp >> 6));
            dst[out++] = (char)(0x80u | (cp & 0x3Fu));
        }
    } else if (cp < 0x10000u) {
        if (out + 3u < cap) {
            dst[out++] = (char)(0xE0u | (cp >> 12));
            dst[out++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
            dst[out++] = (char)(0x80u | (cp & 0x3Fu));
        }
    } else if (cp <= 0x10FFFFu) {
        if (out + 4u < cap) {
            dst[out++] = (char)(0xF0u | (cp >> 18));
            dst[out++] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
            dst[out++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
            dst[out++] = (char)(0x80u | (cp & 0x3Fu));
        }
    }
    return out;
}

static void decode_utf16be_to_utf8(const uint8_t *src, size_t bytes, char *dst, size_t cap) {
    size_t out = 0;
    for (size_t i = 0; i + 1 < bytes && out + 1 < cap; i += 2) {
        uint32_t ch = rd_u16(src + i);
        if (ch == 0u) continue;
        if (ch >= 0xD800u && ch <= 0xDBFFu && i + 3 < bytes) {
            uint32_t lo = rd_u16(src + i + 2);
            if (lo >= 0xDC00u && lo <= 0xDFFFu) {
                ch = 0x10000u + (((ch - 0xD800u) << 10) | (lo - 0xDC00u));
                i += 2;
            }
        }
        out = encode_utf8_cp(ch, dst, cap, out);
    }
    dst[out] = '\0';
}

/* Complete Apple MacRoman (0x80..0xFF) to Unicode scalar table. */
static const uint16_t k_macroman_to_unicode[128] = {
    0x00C4,0x00C5,0x00C7,0x00C9,0x00D1,0x00D6,0x00DC,0x00E1,0x00E0,0x00E2,0x00E4,0x00E3,0x00E5,0x00E7,0x00E9,0x00E8,
    0x00EA,0x00EB,0x00ED,0x00EC,0x00EE,0x00EF,0x00F1,0x00F3,0x00F2,0x00F4,0x00F6,0x00F5,0x00FA,0x00F9,0x00FB,0x00FC,
    0x2020,0x00B0,0x00A2,0x00A3,0x00A7,0x2022,0x00B6,0x00DF,0x00AE,0x00A9,0x2122,0x00B4,0x00A8,0x2260,0x00C6,0x00D8,
    0x221E,0x00B1,0x2264,0x2265,0x00A5,0x00B5,0x2202,0x2211,0x220F,0x03C0,0x222B,0x00AA,0x00BA,0x03A9,0x00E6,0x00F8,
    0x00BF,0x00A1,0x00AC,0x221A,0x0192,0x2248,0x2206,0x00AB,0x00BB,0x2026,0x00A0,0x00C0,0x00C3,0x00D5,0x0152,0x0153,
    0x2013,0x2014,0x201C,0x201D,0x2018,0x2019,0x00F7,0x25CA,0x00FF,0x0178,0x2044,0x20AC,0x2039,0x203A,0xFB01,0xFB02,
    0x2021,0x00B7,0x201A,0x201E,0x2030,0x00C2,0x00CA,0x00C1,0x00CB,0x00C8,0x00CD,0x00CE,0x00CF,0x00CC,0x00D3,0x00D4,
    0xF8FF,0x00D2,0x00DA,0x00DB,0x00D9,0x0131,0x02C6,0x02DC,0x00AF,0x02D8,0x02D9,0x02DA,0x00B8,0x02DD,0x02DB,0x02C7,
};

static void decode_macroman_to_utf8(const uint8_t *src, size_t bytes, char *dst, size_t cap) {
    size_t out = 0;
    for (size_t i = 0; i < bytes && out + 1 < cap; i++) {
        uint8_t ch = src[i];
        if (ch == 0u) continue;
        uint32_t cp = (ch < 0x80u) ? (uint32_t)ch : (uint32_t)k_macroman_to_unicode[ch - 0x80u];
        out = encode_utf8_cp(cp, dst, cap, out);
    }
    dst[out] = '\0';
}

/* Streaming exact comparison of a full SFNT name record against family_utf8 with zero length cap. */
static bool record_matches_utf8(const uint8_t *src, size_t bytes, bool is_macroman, const char *want) {
    size_t wi = 0u;
    if (is_macroman) {
        for (size_t i = 0; i < bytes; i++) {
            uint8_t ch = src[i];
            if (ch == 0u) continue;
            uint32_t cp = (ch < 0x80u) ? (uint32_t)ch : (uint32_t)k_macroman_to_unicode[ch - 0x80u];
            char u8[5];
            size_t n = encode_utf8_cp(cp, u8, sizeof(u8), 0u);
            for (size_t k = 0; k < n; k++) {
                if (want[wi] == '\0' || ascii_lower(want[wi]) != ascii_lower(u8[k])) return false;
                wi++;
            }
        }
    } else {
        for (size_t i = 0; i + 1 < bytes; i += 2) {
            uint32_t cp = rd_u16(src + i);
            if (cp == 0u) continue;
            if (cp >= 0xD800u && cp <= 0xDBFFu && i + 3 < bytes) {
                uint32_t lo = rd_u16(src + i + 2);
                if (lo >= 0xDC00u && lo <= 0xDFFFu) {
                    cp = 0x10000u + (((cp - 0xD800u) << 10) | (lo - 0xDC00u));
                    i += 2;
                }
            }
            char u8[5];
            size_t n = encode_utf8_cp(cp, u8, sizeof(u8), 0u);
            for (size_t k = 0; k < n; k++) {
                if (want[wi] == '\0' || ascii_lower(want[wi]) != ascii_lower(u8[k])) return false;
                wi++;
            }
        }
    }
    return want[wi] == '\0';
}

static bool fs_read_name_id(const uint8_t *data, uint32_t name_off, uint32_t name_len,
                            uint16_t want_id, char *dst, size_t cap) {
    if (name_len < 6u) return false;
    uint16_t count = rd_u16(data + name_off + 2u);
    uint16_t str_off = rd_u16(data + name_off + 4u);
    if ((uint32_t)str_off > name_len) return false;
    if (6u + (uint32_t)count * 12u > name_len) return false;

    int best_rank = -1;
    uint16_t best_plat = 0u;
    uint32_t best_off = 0u, best_len = 0u;

    for (uint16_t i = 0; i < count; i++) {
        const uint8_t *rec = data + name_off + 6u + (uint32_t)i * 12u;
        uint16_t plat = rd_u16(rec + 0u);
        uint16_t enc  = rd_u16(rec + 2u);
        uint16_t lang = rd_u16(rec + 4u);
        uint16_t nid  = rd_u16(rec + 6u);
        uint16_t len  = rd_u16(rec + 8u);
        uint16_t off  = rd_u16(rec + 10u);
        if (nid != want_id || len == 0u) continue;
        uint32_t abs_rel = (uint32_t)str_off + (uint32_t)off;
        if (abs_rel > name_len || (uint32_t)len > name_len - abs_rel) continue;

        int rank = -1;
        if (plat == 3u && (enc == 1u || enc == 10u)) {
            rank = (lang == 0x0409u) ? 4 : 3;
        } else if (plat == 0u) {
            rank = 2;
        } else if (plat == 1u && enc == 0u) {
            rank = (lang == 0u) ? 1 : 0;
        }
        if (rank > best_rank) {
            best_rank = rank;
            best_plat = plat;
            best_off = name_off + abs_rel;
            best_len = len;
        }
    }
    if (best_rank < 0) return false;
    if (best_plat == 1u) {
        decode_macroman_to_utf8(data + best_off, best_len, dst, cap);
    } else {
        decode_utf16be_to_utf8(data + best_off, best_len, dst, cap);
    }
    return dst[0] != '\0';
}

uint32_t im_fontset_face_count(const uint8_t *data, size_t size) {
    uint32_t off = 0u, count = 0u;
    if (!fs_get_sfnt_offset(data, size, 0u, &off, &count)) return 0u;
    return count;
}

static bool fs_face_has_family_unchecked(const uint8_t *data, size_t size, uint32_t face_index,
                                         const char *family_utf8) {
    uint32_t sfnt_off = 0u;
    if (!fs_get_sfnt_offset(data, size, face_index, &sfnt_off, NULL)) return false;
    uint32_t name_off = 0u, name_len = 0u;
    if (!fs_find_table(data, size, sfnt_off, 0x6E616D65u /* 'name' */, &name_off, &name_len) || name_len < 6u) {
        return false;
    }
    uint16_t count = rd_u16(data + name_off + 2u);
    uint16_t str_off = rd_u16(data + name_off + 4u);
    if ((uint32_t)str_off > name_len || 6u + (uint32_t)count * 12u > name_len) return false;
    for (uint16_t i = 0; i < count; i++) {
        const uint8_t *rec = data + name_off + 6u + (uint32_t)i * 12u;
        uint16_t plat = rd_u16(rec + 0u);
        uint16_t enc  = rd_u16(rec + 2u);
        uint16_t nid  = rd_u16(rec + 6u);
        uint16_t len  = rd_u16(rec + 8u);
        uint16_t off  = rd_u16(rec + 10u);
        if ((nid != 1u && nid != 16u && nid != 21u) || len == 0u) continue;
        uint32_t abs_rel = (uint32_t)str_off + (uint32_t)off;
        if (abs_rel > name_len || (uint32_t)len > name_len - abs_rel) continue;
        bool is_mac = false;
        if (plat == 3u && (enc == 1u || enc == 10u)) {
            is_mac = false;
        } else if (plat == 0u) {
            is_mac = false;
        } else if (plat == 1u && enc == 0u) {
            is_mac = true;
        } else {
            continue;
        }
        if (record_matches_utf8(data + name_off + abs_rel, len, is_mac, family_utf8)) return true;
    }
    return false;
}

bool im_fontset_face_has_family(const uint8_t *data, size_t size, uint32_t face_index, const char *family_utf8) {
    if (!data || size < 12u || !family_utf8 || !family_utf8[0]) return false;
    if (!im_font_validate_face(data, size, face_index)) return false;
    return fs_face_has_family_unchecked(data, size, face_index, family_utf8);
}

bool im_fontset_inspect_face(const uint8_t *data, size_t size, uint32_t face_index, im_font_face_info *out) {
    if (!out) return false;
    fs_zero(out, sizeof(*out));
    if (!data || size < 12u) return false;

    /* Full structural validation through im_font_validate_face guarantees damaged/truncated faces are refused
       without hashing whole font collections on every discovery probe. */
    if (!im_font_validate_face(data, size, face_index)) {
        return false;
    }

    uint32_t sfnt_off = 0u;
    if (!fs_get_sfnt_offset(data, size, face_index, &sfnt_off, NULL)) {
        return false;
    }

    /* Read family names: prefer WWS family (21), then Typographic family (16), then Legacy family (1). */
    uint32_t name_off = 0u, name_len = 0u;
    if (fs_find_table(data, size, sfnt_off, 0x6E616D65u /* 'name' */, &name_off, &name_len)) {
        (void)fs_read_name_id(data, name_off, name_len, 1u, out->legacy_family, sizeof(out->legacy_family));
        if (!fs_read_name_id(data, name_off, name_len, 21u, out->family, sizeof(out->family))) {
            if (!fs_read_name_id(data, name_off, name_len, 16u, out->family, sizeof(out->family))) {
                str_copy_cap(out->family, sizeof(out->family), out->legacy_family);
            }
        }
    }
    if (out->family[0] == '\0') {
        str_copy_cap(out->family, sizeof(out->family), "Unnamed");
    }
    if (out->legacy_family[0] == '\0') {
        str_copy_cap(out->legacy_family, sizeof(out->legacy_family), out->family);
    }

    /* Read weight, stretch, and slope from OS/2 (falling back to head.macStyle). */
    uint16_t weight = 400u;
    uint8_t stretch = IM_FONT_STRETCH_NORMAL;
    im_font_slope slope = IM_FONT_SLOPE_NORMAL;
    bool has_os2 = false;

    uint32_t os2_off = 0u, os2_len = 0u;
    if (fs_find_table(data, size, sfnt_off, 0x4F532F32u /* 'OS/2' */, &os2_off, &os2_len) && os2_len >= 64u) {
        has_os2 = true;
        uint16_t w = rd_u16(data + os2_off + 4u);
        uint16_t wd = rd_u16(data + os2_off + 6u);
        uint16_t fsel = rd_u16(data + os2_off + 62u);
        if (w >= 1u && w <= 999u) weight = w;
        else if (w >= 1000u) weight = 999u;
        if (wd >= 1u && wd <= 9u) stretch = (uint8_t)wd;
        if (fsel & 0x0200u) slope = IM_FONT_SLOPE_OBLIQUE;
        else if (fsel & 0x0001u) slope = IM_FONT_SLOPE_ITALIC;
    }

    uint32_t head_off = 0u, head_len = 0u;
    if (fs_find_table(data, size, sfnt_off, 0x68656164u /* 'head' */, &head_off, &head_len) && head_len >= 46u) {
        uint16_t mac_style = rd_u16(data + head_off + 44u);
        if (!has_os2 && (mac_style & 0x0001u)) weight = 700u;
        if (slope == IM_FONT_SLOPE_NORMAL && (mac_style & 0x0002u)) slope = IM_FONT_SLOPE_ITALIC;
    }

    out->weight = weight;
    out->stretch = stretch;
    out->slope = slope;
    out->face_index = face_index;
    out->data = data;
    out->size = size;
    out->valid = true;
    return true;
}

void im_fontset_init(im_fontset *fs, im_allocator alloc) {
    if (!fs) return;
    fs_zero(fs, sizeof(*fs));
    fs->alloc = alloc;
    fs->fallback_index = -1;
}

void im_fontset_destroy(im_fontset *fs) {
    if (!fs) return;
    if (fs->faces && fs->alloc.free) {
        fs->alloc.free(fs->alloc.ctx, fs->faces, (size_t)fs->capacity * sizeof(im_font_face_info));
    }
    fs_zero(fs, sizeof(*fs));
    fs->fallback_index = -1;
}

static bool fs_push_face(im_fontset *fs, const im_font_face_info *info) {
    if (fs->count >= fs->capacity) {
        uint32_t new_cap = (fs->capacity == 0u) ? 8u : (fs->capacity * 2u);
        if (new_cap < fs->capacity) return false;
        size_t old_bytes = (size_t)fs->capacity * sizeof(im_font_face_info);
        size_t new_bytes = (size_t)new_cap * sizeof(im_font_face_info);
        im_font_face_info *nf = NULL;
        if (fs->alloc.realloc && fs->faces) {
            nf = (im_font_face_info *)fs->alloc.realloc(fs->alloc.ctx, fs->faces, old_bytes, new_bytes);
        } else if (fs->alloc.alloc) {
            nf = (im_font_face_info *)fs->alloc.alloc(fs->alloc.ctx, new_bytes);
            if (nf && fs->faces) {
                const uint8_t *src = (const uint8_t *)fs->faces;
                uint8_t *dst = (uint8_t *)nf;
                for (size_t i = 0; i < old_bytes; i++) dst[i] = src[i];
                if (fs->alloc.free) fs->alloc.free(fs->alloc.ctx, fs->faces, old_bytes);
            }
        }
        if (!nf) return false;
        fs->faces = nf;
        fs->capacity = new_cap;
    }
    fs->faces[fs->count++] = *info;
    return true;
}

uint32_t im_fontset_add_memory(im_fontset *fs, const uint8_t *data, size_t size, uint32_t user_id) {
    if (!fs || !data || size < 12u) return 0u;
    uint32_t sfnt_off = 0u, num_faces = 1u;
    if (!fs_get_sfnt_offset(data, size, 0u, &sfnt_off, &num_faces)) return 0u;
    uint32_t added = 0u;
    for (uint32_t fi = 0u; fi < num_faces; fi++) {
        im_font_face_info info;
        if (im_fontset_inspect_face(data, size, fi, &info)) {
            info.user_id = user_id;
            if (fs_push_face(fs, &info)) {
                added++;
            }
        }
    }
    return added;
}

bool im_fontset_set_fallback(im_fontset *fs, uint32_t slot) {
    if (!fs || slot >= fs->count || !fs->faces[slot].valid) return false;
    fs->fallback_index = (int32_t)slot;
    return true;
}

/* DirectWrite WWS attribute vector matching (Microsoft DirectWrite Font Selection Model, exact integer math):
   Map each (stretch, style, weight) into 3D space relative to Normal/Regular (5, 0, 400):
     X = (stretch - 5) * 1100   (11 per stretch step)
     Y = style * 700            (7 per style step: Normal=0, Oblique=1, Italic=2)
     Z = (weight - 400) * 5     (5 per 100 weight units)
   Primary key: squared Euclidean distance |C - R|^2 (smaller wins).
   Secondary key: dot product (C - R) . R (smaller wins, e.g. for Oblique R=(0,700,0), Normal gives -490000 < Italic +490000).
   Tertiary key: |dx|, |dy|, |dz|, then coordinate sign preference. */
typedef struct wws_score {
    int64_t dist2;
    int64_t dot;
    int32_t stretch_abs;
    int32_t slope_abs;
    int32_t weight_abs;
    int32_t dir_penalty;
} wws_score;

static wws_score score_face(const im_font_face_info *f, uint16_t req_w, uint8_t req_s, im_font_slope req_p) {
    int64_t rx = ((int64_t)req_s - 5) * 1100;
    int64_t ry = (int64_t)req_p * 700;
    int64_t rz = ((int64_t)req_w - 400) * 5;

    int64_t cx = ((int64_t)f->stretch - 5) * 1100;
    int64_t cy = (int64_t)f->slope * 700;
    int64_t cz = ((int64_t)f->weight - 400) * 5;

    int64_t dx = cx - rx;
    int64_t dy = cy - ry;
    int64_t dz = cz - rz;

    int64_t dist2 = dx * dx + dy * dy + dz * dz;
    /* DirectWrite WWS dot-product tie-breaker: along weight and stretch axes, prefer moving
       further in the requested direction away from Regular/Normal (larger dot); for Oblique style
       with equidistant Normal and Italic, prefer Normal (simulated oblique beats cursive italic). */
    int64_t dot = dx * rx - dy * ry + dz * rz;

    int32_t as = (int32_t)(dx < 0 ? -dx : dx);
    int32_t ap = (int32_t)(dy < 0 ? -dy : dy);
    int32_t aw = (int32_t)(dz < 0 ? -dz : dz);

    int32_t dir_pen = 0;
    if (dx < 0) dir_pen += 4;
    if (dy > 0) dir_pen += 2;
    if (dz > 0 && req_w < 500u) dir_pen += 1;
    else if (dz < 0 && req_w >= 500u) dir_pen += 1;

    wws_score sc = { dist2, dot, as, ap, aw, dir_pen };
    return sc;
}

static bool score_better(wws_score a, wws_score b) {
    if (a.dist2 != b.dist2) return a.dist2 < b.dist2;
    if (a.dot != b.dot) return a.dot > b.dot;
    if (a.stretch_abs != b.stretch_abs) return a.stretch_abs < b.stretch_abs;
    if (a.slope_abs != b.slope_abs) return a.slope_abs < b.slope_abs;
    if (a.weight_abs != b.weight_abs) return a.weight_abs < b.weight_abs;
    return a.dir_penalty < b.dir_penalty;
}

int32_t im_fontset_match_exact(const im_fontset *fs, const char *family, uint16_t weight,
                               uint8_t stretch, im_font_slope slope) {
    if (!fs || fs->count == 0u || !family || family[0] == '\0') return -1;
    if (weight < 1u) weight = 400u;
    if (weight > 999u) weight = 999u;
    if (stretch < 1u || stretch > 9u) stretch = IM_FONT_STRETCH_NORMAL;

    int32_t best_slot = -1;
    wws_score best = { 0, 0, 0, 0, 0, 0 };
    for (uint32_t i = 0u; i < fs->count; i++) {
        const im_font_face_info *f = &fs->faces[i];
        if (!f->valid) continue;
        if (!fs_face_has_family_unchecked(f->data, f->size, f->face_index, family)) continue;
        wws_score sc = score_face(f, weight, stretch, slope);
        if (best_slot < 0 || score_better(sc, best)) {
            best_slot = (int32_t)i;
            best = sc;
        }
    }
    return best_slot;
}

static bool fs_apply_variable_weight(im_font *font, uint16_t weight) {
    if (!font || font->var_axis_count == 0u) return true;
    if (!im_font_has_axis(font, IM_FONT_AXIS_WGHT)) return true;
    uint16_t w = (weight < 1u) ? 400u : (weight > 999u ? 999u : weight);
    im_font_axis_value ax = { IM_FONT_AXIS_WGHT, (im_fixed)((int32_t)w * IM_ONE) };
    return im_font_set_variations(font, &ax, 1u);
}

bool im_fontset_open_exact(const im_fontset *fs, const char *family, uint16_t weight,
                           uint8_t stretch, im_font_slope slope, im_font *out_font, int32_t *out_slot) {
    if (out_slot) *out_slot = -1;
    if (!fs || !out_font) return false;
    int32_t slot = im_fontset_match_exact(fs, family, weight, stretch, slope);
    if (slot < 0) return false;
    const im_font_face_info *f = &fs->faces[slot];
    if (!im_font_init_face(out_font, f->data, f->size, f->face_index)) return false;
    if (!fs_apply_variable_weight(out_font, weight)) {
        *out_font = (im_font){0};
        return false;
    }
    if (out_slot) *out_slot = slot;
    return true;
}

int32_t im_fontset_match(const im_fontset *fs, const char *family, uint16_t weight,
                         uint8_t stretch, im_font_slope slope) {
    if (!fs || fs->count == 0u) return -1;
    int32_t exact = im_fontset_match_exact(fs, family, weight, stretch, slope);
    if (exact >= 0) return exact;
    if (fs->fallback_index >= 0 && (uint32_t)fs->fallback_index < fs->count && fs->faces[fs->fallback_index].valid) {
        return fs->fallback_index;
    }
    for (uint32_t i = 0u; i < fs->count; i++) {
        if (fs->faces[i].valid) return (int32_t)i;
    }
    return -1;
}

static bool fs_open_with_slot(const im_fontset *fs, int32_t slot, im_font *out_font, int32_t *out_opened_slot) {
    if (out_opened_slot) *out_opened_slot = -1;
    if (!fs || !out_font) return false;
    if (slot >= 0 && (uint32_t)slot < fs->count && fs->faces[slot].valid) {
        const im_font_face_info *f = &fs->faces[slot];
        if (im_font_init_face(out_font, f->data, f->size, f->face_index)) {
            if (out_opened_slot) *out_opened_slot = slot;
            return true;
        }
    }
    if (fs->fallback_index >= 0 && (uint32_t)fs->fallback_index < fs->count &&
        fs->fallback_index != slot && fs->faces[fs->fallback_index].valid) {
        const im_font_face_info *fb = &fs->faces[fs->fallback_index];
        if (im_font_init_face(out_font, fb->data, fb->size, fb->face_index)) {
            if (out_opened_slot) *out_opened_slot = fs->fallback_index;
            return true;
        }
    }
    for (uint32_t i = 0u; i < fs->count; i++) {
        if ((int32_t)i == slot || (int32_t)i == fs->fallback_index) continue;
        if (fs->faces[i].valid && im_font_init_face(out_font, fs->faces[i].data, fs->faces[i].size, fs->faces[i].face_index)) {
            if (out_opened_slot) *out_opened_slot = (int32_t)i;
            return true;
        }
    }
    return false;
}

bool im_fontset_open(const im_fontset *fs, int32_t slot, im_font *out_font) {
    return fs_open_with_slot(fs, slot, out_font, NULL);
}

bool im_fontset_open_match(const im_fontset *fs, const char *family, uint16_t weight,
                           uint8_t stretch, im_font_slope slope, im_font *out_font, int32_t *out_slot) {
    int32_t slot = im_fontset_match(fs, family, weight, stretch, slope);
    if (!fs_open_with_slot(fs, slot, out_font, out_slot)) return false;
    if (!fs_apply_variable_weight(out_font, weight)) {
        *out_font = (im_font){0};
        if (out_slot) *out_slot = -1;
        return false;
    }
    return true;
}

/* Keep str_len_max referenced cleanly if unused. */
size_t im_fontset_family_name_len(const im_font_face_info *face) {
    return face ? str_len_max(face->family, sizeof(face->family)) : 0u;
}
