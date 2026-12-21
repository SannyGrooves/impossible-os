/* Impossible SDK: pure clipboard codecs, DROPFILES validator, and standard format table.
   Header-only, zero OS calls, zero libc dependency so src/clipboard.c and Linux/Windows unit tests share one implementation. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum im_clip_parse_status {
    IM_CLIP_PARSE_OK = 0,
    IM_CLIP_PARSE_INVALID = 1,
    IM_CLIP_PARSE_MALFORMED = 2,
    IM_CLIP_PARSE_TOO_LARGE = 3,
    IM_CLIP_PARSE_OOM = 4,
} im_clip_parse_status;

/* Maximum safety cap for a single clipboard payload (128 MiB: comfortably holds 10M+ 4-byte UTF-8 chars). */
#define IM_CLIP_MAX_BYTES ((size_t)128u * 1024u * 1024u)

static inline uint16_t im_clip_rd16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t im_clip_rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void im_clip_wr16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static inline void im_clip_wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

/* Decode one strict UTF-8 codepoint (rejects overlongs, surrogates, > U+10FFFF, truncated, and NUL). */
static inline bool im_clip_decode_utf8_one(const uint8_t *s, size_t len, size_t *pos, uint32_t *out_cp) {
    if (*pos >= len) return false;
    uint8_t b0 = s[*pos];
    if (b0 == 0u) return false; /* embedded NUL disallowed in clipboard text/paths */
    if (b0 < 0x80u) {
        *out_cp = b0;
        (*pos) += 1u;
        return true;
    }
    if ((b0 & 0xE0u) == 0xC0u) {
        if (*pos + 2u > len) return false;
        uint8_t b1 = s[*pos + 1u];
        if ((b1 & 0xC0u) != 0x80u) return false;
        uint32_t cp = ((uint32_t)(b0 & 0x1Fu) << 6) | (uint32_t)(b1 & 0x3Fu);
        if (cp < 0x80u) return false;
        *out_cp = cp;
        (*pos) += 2u;
        return true;
    }
    if ((b0 & 0xF0u) == 0xE0u) {
        if (*pos + 3u > len) return false;
        uint8_t b1 = s[*pos + 1u], b2 = s[*pos + 2u];
        if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u) return false;
        uint32_t cp = ((uint32_t)(b0 & 0x0Fu) << 12) | ((uint32_t)(b1 & 0x3Fu) << 6) | (uint32_t)(b2 & 0x3Fu);
        if (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu)) return false;
        *out_cp = cp;
        (*pos) += 3u;
        return true;
    }
    if ((b0 & 0xF8u) == 0xF0u) {
        if (*pos + 4u > len) return false;
        uint8_t b1 = s[*pos + 1u], b2 = s[*pos + 2u], b3 = s[*pos + 3u];
        if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u || (b3 & 0xC0u) != 0x80u) return false;
        uint32_t cp = ((uint32_t)(b0 & 0x07u) << 18) | ((uint32_t)(b1 & 0x3Fu) << 12) |
                      ((uint32_t)(b2 & 0x3Fu) << 6) | (uint32_t)(b3 & 0x3Fu);
        if (cp < 0x10000u || cp > 0x10FFFFu) return false;
        *out_cp = cp;
        (*pos) += 4u;
        return true;
    }
    return false;
}

static inline size_t im_clip_encode_utf8_one(uint32_t cp, uint8_t out[4]) {
    if (cp < 0x80u) {
        out[0] = (uint8_t)cp;
        return 1u;
    }
    if (cp < 0x800u) {
        out[0] = (uint8_t)(0xC0u | (cp >> 6));
        out[1] = (uint8_t)(0x80u | (cp & 0x3Fu));
        return 2u;
    }
    if (cp < 0x10000u) {
        out[0] = (uint8_t)(0xE0u | (cp >> 12));
        out[1] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
        out[2] = (uint8_t)(0x80u | (cp & 0x3Fu));
        return 3u;
    }
    out[0] = (uint8_t)(0xF0u | (cp >> 18));
    out[1] = (uint8_t)(0x80u | ((cp >> 12) & 0x3Fu));
    out[2] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
    out[3] = (uint8_t)(0x80u | (cp & 0x3Fu));
    return 4u;
}

/* Measure UTF-16 code units (excluding NUL) needed for a strict UTF-8 string. */
static inline im_clip_parse_status im_clip_utf8_to_utf16_len(const char *utf8, size_t len, size_t *out_u16_units) {
    if (!out_u16_units) return IM_CLIP_PARSE_INVALID;
    *out_u16_units = 0u;
    if (!utf8 && len > 0u) return IM_CLIP_PARSE_INVALID;
    if (len > IM_CLIP_MAX_BYTES) return IM_CLIP_PARSE_TOO_LARGE;
    const uint8_t *s = (const uint8_t *)utf8;
    size_t pos = 0u, units = 0u;
    while (pos < len) {
        uint32_t cp = 0u;
        if (!im_clip_decode_utf8_one(s, len, &pos, &cp)) return IM_CLIP_PARSE_INVALID;
        size_t add = (cp >= 0x10000u) ? 2u : 1u;
        if (units > (IM_CLIP_MAX_BYTES / 2u) - 1u - add) return IM_CLIP_PARSE_TOO_LARGE;
        units += add;
    }
    *out_u16_units = units;
    return IM_CLIP_PARSE_OK;
}

/* Convert a validated UTF-8 string into UTF-16LE bytes (including trailing 0x0000). */
static inline im_clip_parse_status im_clip_utf8_to_utf16_bytes(const char *utf8, size_t len,
                                                               uint8_t *dst, size_t dst_bytes, size_t *out_bytes) {
    size_t units = 0u;
    im_clip_parse_status st = im_clip_utf8_to_utf16_len(utf8, len, &units);
    if (st != IM_CLIP_PARSE_OK) return st;
    size_t need = (units + 1u) * 2u;
    if (out_bytes) *out_bytes = need;
    if (!dst || dst_bytes < need) return IM_CLIP_PARSE_TOO_LARGE;
    const uint8_t *s = (const uint8_t *)utf8;
    size_t pos = 0u, off = 0u;
    while (pos < len) {
        uint32_t cp = 0u;
        if (!im_clip_decode_utf8_one(s, len, &pos, &cp)) return IM_CLIP_PARSE_INVALID;
        if (cp >= 0x10000u) {
            uint32_t v = cp - 0x10000u;
            im_clip_wr16(dst + off, (uint16_t)(0xD800u + (v >> 10)));
            off += 2u;
            im_clip_wr16(dst + off, (uint16_t)(0xDC00u + (v & 0x3FFu)));
            off += 2u;
        } else {
            im_clip_wr16(dst + off, (uint16_t)cp);
            off += 2u;
        }
    }
    im_clip_wr16(dst + off, 0u);
    return IM_CLIP_PARSE_OK;
}

/* Validate a CF_UNICODETEXT raw byte block bounded by block_bytes and compute its UTF-8 byte length (excluding NUL). */
static inline im_clip_parse_status im_clip_validate_unicodetext(const uint8_t *block, size_t block_bytes,
                                                                size_t *out_u16_units, size_t *out_utf8_len) {
    if (!out_u16_units || !out_utf8_len) return IM_CLIP_PARSE_INVALID;
    *out_u16_units = 0u;
    *out_utf8_len = 0u;
    if (!block || block_bytes < 2u) return IM_CLIP_PARSE_MALFORMED;
    if (block_bytes > IM_CLIP_MAX_BYTES) return IM_CLIP_PARSE_TOO_LARGE;
    size_t max_units = block_bytes / 2u;
    size_t u = 0u, utf8_len = 0u;
    bool found_nul = false;
    while (u < max_units) {
        uint16_t w = im_clip_rd16(block + u * 2u);
        if (w == 0u) {
            found_nul = true;
            break;
        }
        uint32_t cp = 0u;
        if (w >= 0xD800u && w <= 0xDBFFu) {
            if (u + 1u >= max_units) return IM_CLIP_PARSE_MALFORMED;
            uint16_t w2 = im_clip_rd16(block + (u + 1u) * 2u);
            if (w2 < 0xDC00u || w2 > 0xDFFFu) return IM_CLIP_PARSE_MALFORMED;
            cp = 0x10000u + (((uint32_t)(w - 0xD800u) << 10) | (uint32_t)(w2 - 0xDC00u));
            u += 2u;
        } else if (w >= 0xDC00u && w <= 0xDFFFu) {
            return IM_CLIP_PARSE_MALFORMED;
        } else {
            cp = w;
            u += 1u;
        }
        uint8_t tmp[4];
        size_t add = im_clip_encode_utf8_one(cp, tmp);
        if (utf8_len > IM_CLIP_MAX_BYTES - 1u - add) return IM_CLIP_PARSE_TOO_LARGE;
        utf8_len += add;
    }
    if (!found_nul) return IM_CLIP_PARSE_MALFORMED;
    *out_u16_units = u;
    *out_utf8_len = utf8_len;
    return IM_CLIP_PARSE_OK;
}

/* Decode a validated CF_UNICODETEXT raw byte block into a NUL-terminated UTF-8 buffer of size >= utf8_len + 1. */
static inline im_clip_parse_status im_clip_decode_unicodetext(const uint8_t *block, size_t block_bytes,
                                                              char *dst, size_t dst_cap, size_t *out_utf8_len) {
    size_t u16_units = 0u, utf8_len = 0u;
    im_clip_parse_status st = im_clip_validate_unicodetext(block, block_bytes, &u16_units, &utf8_len);
    if (st != IM_CLIP_PARSE_OK) return st;
    if (out_utf8_len) *out_utf8_len = utf8_len;
    if (!dst || dst_cap < utf8_len + 1u) return IM_CLIP_PARSE_TOO_LARGE;
    size_t u = 0u, out_pos = 0u;
    while (u < u16_units) {
        uint16_t w = im_clip_rd16(block + u * 2u);
        uint32_t cp = w;
        if (w >= 0xD800u && w <= 0xDBFFu) {
            uint16_t w2 = im_clip_rd16(block + (u + 1u) * 2u);
            cp = 0x10000u + (((uint32_t)(w - 0xD800u) << 10) | (uint32_t)(w2 - 0xDC00u));
            u += 2u;
        } else {
            u += 1u;
        }
        uint8_t tmp[4];
        size_t n = im_clip_encode_utf8_one(cp, tmp);
        for (size_t i = 0u; i < n; i++) dst[out_pos++] = (char)tmp[i];
    }
    dst[out_pos] = '\0';
    return IM_CLIP_PARSE_OK;
}

/* Optional converter from an active ANSI code-page byte slice (non-NUL bytes) to UTF-8.
   When out_utf8 is NULL, measures the UTF-8 byte length (excluding NUL) into *out_len.
   When out_utf8 is non-NULL, writes *out_len UTF-8 bytes into out_utf8 (capacity out_cap). */
typedef bool (*im_clip_ansi_to_utf8_fn)(void *ctx, const uint8_t *ansi, size_t ansi_len,
                                        char *out_utf8, size_t out_cap, size_t *out_len);

/* Built-in Windows-1252 (CP1252) decoder for portable tests and fallback when no OS mapper is supplied. */
static inline bool im_clip_cp1252_to_utf8(void *ctx, const uint8_t *ansi, size_t ansi_len,
                                          char *out_utf8, size_t out_cap, size_t *out_len) {
    (void)ctx;
    static const uint16_t cp1252_80_9f[32] = {
        0x20ACu, 0x0081u, 0x201Au, 0x0192u, 0x201Eu, 0x2026u, 0x2020u, 0x2021u,
        0x02C6u, 0x2030u, 0x0160u, 0x2039u, 0x0152u, 0x008Du, 0x017Du, 0x008Fu,
        0x0090u, 0x2018u, 0x2019u, 0x201Cu, 0x201Du, 0x2022u, 0x2013u, 0x2014u,
        0x02DCu, 0x2122u, 0x0161u, 0x203Au, 0x0153u, 0x009Du, 0x017Eu, 0x0178u
    };
    size_t pos = 0u;
    for (size_t i = 0u; i < ansi_len; i++) {
        uint8_t c = ansi[i];
        uint32_t cp = (c >= 0x80u && c <= 0x9Fu) ? (uint32_t)cp1252_80_9f[c - 0x80u] : (uint32_t)c;
        uint8_t tmp[4];
        size_t n = im_clip_encode_utf8_one(cp, tmp);
        if (pos > IM_CLIP_MAX_BYTES - 1u - n) return false;
        if (out_utf8) {
            if (pos + n > out_cap) return false;
            for (size_t k = 0u; k < n; k++) out_utf8[pos + k] = (char)tmp[k];
        }
        pos += n;
    }
    if (out_len) *out_len = pos;
    return true;
}

/* Measure and strictly validate a CF_HDROP (DROPFILES, fWide=1 or fWide=0) block bounded by block_bytes.
   Refuses truncated headers (< 20 bytes), pFiles < 20, pFiles > block_bytes, odd pFiles for fWide=1,
   missing string/list terminators, lone UTF-16 surrogates, and empty lists (0 paths).
   For fWide=0, uses ansi_fn (defaulting to CP1252 when NULL) to convert each ANSI path slice. */
static inline im_clip_parse_status im_clip_validate_dropfiles_ex(const uint8_t *block, size_t block_bytes,
                                                                 im_clip_ansi_to_utf8_fn ansi_fn, void *ansi_ctx,
                                                                 size_t *out_count, size_t *out_total_utf8_with_nuls) {
    if (!out_count || !out_total_utf8_with_nuls) return IM_CLIP_PARSE_INVALID;
    *out_count = 0u;
    *out_total_utf8_with_nuls = 0u;
    if (!block || block_bytes < 20u) return IM_CLIP_PARSE_MALFORMED;
    if (block_bytes > IM_CLIP_MAX_BYTES) return IM_CLIP_PARSE_TOO_LARGE;
    uint32_t p_files = im_clip_rd32(block + 0u);
    uint32_t f_wide = im_clip_rd32(block + 16u);
    if (p_files < 20u || (size_t)p_files > block_bytes) return IM_CLIP_PARSE_MALFORMED;
    size_t pos = (size_t)p_files;
    size_t count = 0u, total_bytes = 0u;
    im_clip_ansi_to_utf8_fn use_ansi = ansi_fn ? ansi_fn : im_clip_cp1252_to_utf8;

    if (f_wide != 0u) {
        if ((p_files & 1u) != 0u) return IM_CLIP_PARSE_MALFORMED;
        if (block_bytes - pos < 2u) return IM_CLIP_PARSE_MALFORMED;
        for (;;) {
            if (pos + 2u > block_bytes) return IM_CLIP_PARSE_MALFORMED;
            uint16_t first = im_clip_rd16(block + pos);
            if (first == 0u) break; /* list terminator */
            size_t path_utf8 = 0u;
            bool ended = false;
            while (pos + 2u <= block_bytes) {
                uint16_t w = im_clip_rd16(block + pos);
                pos += 2u;
                if (w == 0u) {
                    ended = true;
                    break;
                }
                uint32_t cp = w;
                if (w >= 0xD800u && w <= 0xDBFFu) {
                    if (pos + 2u > block_bytes) return IM_CLIP_PARSE_MALFORMED;
                    uint16_t w2 = im_clip_rd16(block + pos);
                    if (w2 < 0xDC00u || w2 > 0xDFFFu) return IM_CLIP_PARSE_MALFORMED;
                    cp = 0x10000u + (((uint32_t)(w - 0xD800u) << 10) | (uint32_t)(w2 - 0xDC00u));
                    pos += 2u;
                } else if (w >= 0xDC00u && w <= 0xDFFFu) {
                    return IM_CLIP_PARSE_MALFORMED;
                }
                uint8_t tmp[4];
                size_t add = im_clip_encode_utf8_one(cp, tmp);
                if (path_utf8 > IM_CLIP_MAX_BYTES - 1u - add) return IM_CLIP_PARSE_TOO_LARGE;
                path_utf8 += add;
            }
            if (!ended) return IM_CLIP_PARSE_MALFORMED;
            if (total_bytes > IM_CLIP_MAX_BYTES - (path_utf8 + 1u)) return IM_CLIP_PARSE_TOO_LARGE;
            total_bytes += path_utf8 + 1u;
            count++;
        }
    } else {
        if (block_bytes - pos < 1u) return IM_CLIP_PARSE_MALFORMED;
        for (;;) {
            if (pos >= block_bytes) return IM_CLIP_PARSE_MALFORMED;
            if (block[pos] == 0u) break; /* list terminator */
            size_t start = pos;
            bool ended = false;
            while (pos < block_bytes) {
                if (block[pos] == 0u) {
                    ended = true;
                    break;
                }
                pos++;
            }
            if (!ended) return IM_CLIP_PARSE_MALFORMED;
            size_t slice_len = pos - start;
            pos++; /* consume string NUL */
            size_t path_utf8 = 0u;
            if (!use_ansi(ansi_ctx, block + start, slice_len, NULL, 0u, &path_utf8)) {
                return IM_CLIP_PARSE_MALFORMED;
            }
            if (total_bytes > IM_CLIP_MAX_BYTES - (path_utf8 + 1u)) return IM_CLIP_PARSE_TOO_LARGE;
            total_bytes += path_utf8 + 1u;
            count++;
        }
    }
    if (count == 0u) return IM_CLIP_PARSE_MALFORMED;
    *out_count = count;
    *out_total_utf8_with_nuls = total_bytes;
    return IM_CLIP_PARSE_OK;
}

static inline im_clip_parse_status im_clip_validate_dropfiles(const uint8_t *block, size_t block_bytes,
                                                              size_t *out_count, size_t *out_total_utf8_with_nuls) {
    return im_clip_validate_dropfiles_ex(block, block_bytes, NULL, NULL, out_count, out_total_utf8_with_nuls);
}

/* Decode a validated DROPFILES block into caller-provided path pointer array and flat string arena. */
static inline im_clip_parse_status im_clip_decode_dropfiles_ex(const uint8_t *block, size_t block_bytes,
                                                               im_clip_ansi_to_utf8_fn ansi_fn, void *ansi_ctx,
                                                               char **out_paths, size_t max_paths,
                                                               char *arena, size_t arena_cap, size_t *out_count) {
    size_t count = 0u, total_bytes = 0u;
    im_clip_parse_status st = im_clip_validate_dropfiles_ex(block, block_bytes, ansi_fn, ansi_ctx, &count, &total_bytes);
    if (st != IM_CLIP_PARSE_OK) return st;
    if (out_count) *out_count = count;
    if (!out_paths || !arena || max_paths < count || arena_cap < total_bytes) return IM_CLIP_PARSE_TOO_LARGE;

    uint32_t p_files = im_clip_rd32(block + 0u);
    uint32_t f_wide = im_clip_rd32(block + 16u);
    size_t pos = (size_t)p_files;
    size_t aoff = 0u;
    im_clip_ansi_to_utf8_fn use_ansi = ansi_fn ? ansi_fn : im_clip_cp1252_to_utf8;

    for (size_t idx = 0u; idx < count; idx++) {
        out_paths[idx] = arena + aoff;
        if (f_wide != 0u) {
            for (;;) {
                uint16_t w = im_clip_rd16(block + pos);
                pos += 2u;
                if (w == 0u) break;
                uint32_t cp = w;
                if (w >= 0xD800u && w <= 0xDBFFu) {
                    uint16_t w2 = im_clip_rd16(block + pos);
                    pos += 2u;
                    cp = 0x10000u + (((uint32_t)(w - 0xD800u) << 10) | (uint32_t)(w2 - 0xDC00u));
                }
                uint8_t tmp[4];
                size_t n = im_clip_encode_utf8_one(cp, tmp);
                for (size_t i = 0u; i < n; i++) arena[aoff++] = (char)tmp[i];
            }
        } else {
            size_t start = pos;
            while (block[pos] != 0u) pos++;
            size_t slice_len = pos - start;
            pos++;
            size_t wrote = 0u;
            if (!use_ansi(ansi_ctx, block + start, slice_len, arena + aoff, arena_cap - aoff, &wrote)) {
                return IM_CLIP_PARSE_MALFORMED;
            }
            aoff += wrote;
        }
        arena[aoff++] = '\0';
    }
    return IM_CLIP_PARSE_OK;
}

static inline im_clip_parse_status im_clip_decode_dropfiles(const uint8_t *block, size_t block_bytes,
                                                            char **out_paths, size_t max_paths,
                                                            char *arena, size_t arena_cap, size_t *out_count) {
    return im_clip_decode_dropfiles_ex(block, block_bytes, NULL, NULL, out_paths, max_paths, arena, arena_cap, out_count);
}

/* Measure byte size of a Unicode (fWide=1) DROPFILES block for count UTF-8 paths. */
static inline im_clip_parse_status im_clip_measure_dropfiles_wide(const char *const *utf8_paths, size_t count,
                                                                  size_t *out_bytes) {
    if (!out_bytes) return IM_CLIP_PARSE_INVALID;
    *out_bytes = 0u;
    if (!utf8_paths || count == 0u) return IM_CLIP_PARSE_INVALID;
    size_t total = 20u + 2u; /* DROPFILES header + trailing list NUL */
    for (size_t i = 0u; i < count; i++) {
        if (!utf8_paths[i]) return IM_CLIP_PARSE_INVALID;
        size_t len = 0u;
        while (utf8_paths[i][len] != '\0') len++;
        if (len == 0u) return IM_CLIP_PARSE_INVALID;
        size_t units = 0u;
        im_clip_parse_status st = im_clip_utf8_to_utf16_len(utf8_paths[i], len, &units);
        if (st != IM_CLIP_PARSE_OK) return st;
        size_t add = (units + 1u) * 2u;
        if (total > IM_CLIP_MAX_BYTES - add) return IM_CLIP_PARSE_TOO_LARGE;
        total += add;
    }
    *out_bytes = total;
    return IM_CLIP_PARSE_OK;
}

/* Write a Unicode (fWide=1) DROPFILES block into dst (of size >= measured bytes). */
static inline im_clip_parse_status im_clip_build_dropfiles_wide(const char *const *utf8_paths, size_t count,
                                                                uint8_t *dst, size_t dst_bytes, size_t *out_bytes) {
    size_t need = 0u;
    im_clip_parse_status st = im_clip_measure_dropfiles_wide(utf8_paths, count, &need);
    if (st != IM_CLIP_PARSE_OK) return st;
    if (out_bytes) *out_bytes = need;
    if (!dst || dst_bytes < need) return IM_CLIP_PARSE_TOO_LARGE;
    im_clip_wr32(dst + 0u, 20u); /* pFiles */
    im_clip_wr32(dst + 4u, 0u);  /* pt.x */
    im_clip_wr32(dst + 8u, 0u);  /* pt.y */
    im_clip_wr32(dst + 12u, 0u); /* fNC */
    im_clip_wr32(dst + 16u, 1u); /* fWide = TRUE */
    size_t off = 20u;
    for (size_t i = 0u; i < count; i++) {
        size_t len = 0u;
        while (utf8_paths[i][len] != '\0') len++;
        size_t wrote = 0u;
        st = im_clip_utf8_to_utf16_bytes(utf8_paths[i], len, dst + off, dst_bytes - off, &wrote);
        if (st != IM_CLIP_PARSE_OK) return st;
        off += wrote;
    }
    im_clip_wr16(dst + off, 0u); /* final list terminator */
    return IM_CLIP_PARSE_OK;
}

/* Return the standard Win32 clipboard format name for predefined CF_* IDs, or NULL if not predefined. */
static inline const char *im_clip_standard_format_name(uint32_t id) {
    switch (id) {
        case 1u:     return "CF_TEXT";
        case 2u:     return "CF_BITMAP";
        case 3u:     return "CF_METAFILEPICT";
        case 4u:     return "CF_SYLK";
        case 5u:     return "CF_DIF";
        case 6u:     return "CF_TIFF";
        case 7u:     return "CF_OEMTEXT";
        case 8u:     return "CF_DIB";
        case 9u:     return "CF_PALETTE";
        case 10u:    return "CF_PENDATA";
        case 11u:    return "CF_RIFF";
        case 12u:    return "CF_WAVE";
        case 13u:    return "CF_UNICODETEXT";
        case 14u:    return "CF_ENHMETAFILE";
        case 15u:    return "CF_HDROP";
        case 16u:    return "CF_LOCALE";
        case 17u:    return "CF_DIBV5";
        case 0x0080u: return "CF_OWNERDISPLAY";
        case 0x0081u: return "CF_DSPTEXT";
        case 0x0082u: return "CF_DSPBITMAP";
        case 0x0083u: return "CF_DSPMETAFILEPICT";
        case 0x008Eu: return "CF_DSPENHMETAFILE";
        default:     return NULL;
    }
}

/* True for predefined Win32 clipboard formats whose handle is NOT an HGLOBAL memory block. */
static inline bool im_clip_format_is_non_memory(uint32_t id) {
    return id == 2u /* CF_BITMAP */ ||
           id == 9u /* CF_PALETTE */ ||
           id == 14u /* CF_ENHMETAFILE */ ||
           id == 0x0080u /* CF_OWNERDISPLAY */ ||
           id == 0x0082u /* CF_DSPBITMAP */ ||
           id == 0x008Eu /* CF_DSPENHMETAFILE */;
}

/* Format a fallback label "Format #<id>" into dst (null-terminated). */
static inline void im_clip_format_fallback_name(uint32_t id, char *dst, size_t cap) {
    if (!dst || cap == 0u) return;
    const char prefix[] = "Format #";
    size_t pos = 0u;
    for (size_t i = 0u; prefix[i] && pos + 1u < cap; i++) dst[pos++] = prefix[i];
    char rev[16];
    size_t rn = 0u;
    uint32_t v = id;
    if (v == 0u) {
        rev[rn++] = '0';
    } else {
        while (v > 0u && rn < sizeof(rev)) {
            rev[rn++] = (char)('0' + (v % 10u));
            v /= 10u;
        }
    }
    while (rn > 0u && pos + 1u < cap) dst[pos++] = rev[--rn];
    dst[pos] = '\0';
}
