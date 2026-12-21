/* Impossible SDK: Windows host font lookup with bundled fallback (Tier 0). */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <impossible/base.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Heap-allocated font file bytes returned by im_win_fonts_* lookups; release with im_win_font_buffer_free. */
typedef struct im_win_font_buffer {
    IM_MEMORY uint8_t *data;
    size_t size;
    uint32_t face_index; /* Matched face index within a TrueType Collection, or 0 for single-face SFNT. */
} im_win_font_buffer;

/* Release a font buffer returned by im_win_fonts_* and zero its fields. */
void im_win_font_buffer_free(im_win_font_buffer *buf);

/* Search a single directory for an installed TrueType/OpenType font matching family_utf8 (case-insensitive).
   Returns true and populates out_buf on match; returns false if absent or damaged. */
bool im_win_fonts_find_family_in_dir(const wchar_t *dir_path, const char *family_utf8, im_win_font_buffer *out_buf);

/* Search Windows system and per-user Fonts directories (%WINDIR%\Fonts and %LOCALAPPDATA%\Microsoft\Windows\Fonts)
   for an installed font matching family_utf8 (e.g. "Segoe UI Variable"). Returns true on match. */
bool im_win_fonts_find_family(const char *family_utf8, im_win_font_buffer *out_buf);

/* Resolve family_utf8 from override_dir (if non-NULL) or Windows Fonts directories; when absent or damaged,
   fall back to a validated copy of fallback_data[0..fallback_size-1] (e.g. bundled Selawik) and set *out_used_fallback. */
bool im_win_fonts_resolve_or_fallback(const wchar_t *override_dir, const char *family_utf8,
                                      const uint8_t *fallback_data, size_t fallback_size,
                                      im_win_font_buffer *out_buf, bool *out_used_fallback);

/* Forward declarations of portable UI types defined in ui/draw.h, ui/fontset.h, and ui/fallback.h. */
struct im_allocator;
struct im_fontset;
struct im_font_fallback;

/* Owned Windows host font byte buffers backing an im_font_fallback chain built by im_win_fonts_load_fallback.
   Caller must keep store alive while out_chain and any layouts/paragraphs built from it are used.
   All internal allocations (host file buffers, buffer table, and temporary slots) use the caller's
   im_allocator passed to im_win_fonts_load_fallback. */
typedef struct im_win_font_fallback_store {
    im_win_font_buffer *buffers;
    uint32_t count;
    uint32_t capacity;
    IM_MEMORY void *(*alloc_fn)(IM_CONTEXT void *ctx, size_t size);
    void (*free_fn)(IM_CONTEXT void *ctx, IM_MEMORY void *ptr, size_t size);
    IM_CONTEXT void *alloc_ctx;
} im_win_font_fallback_store;

/* Release all host font buffers held by store and zero its fields. */
void im_win_font_fallback_store_destroy(im_win_font_fallback_store *store);

/* Parse fallback_json (fonts/fallback.json schema v1), resolve each unique configured family in a single
   directory pass against host Windows Fonts (override_dir if non-NULL, else %WINDIR%\Fonts and
   %LOCALAPPDATA%\Microsoft\Windows\Fonts, refusing reparse points and damaged files) with optional
   bundled_fs fallback (host takes precedence; absent families are skipped without a gap), and populate
   out_chain atomically. On failure, both *out_store and *out_chain are left untouched. */
bool im_win_fonts_load_fallback(im_win_font_fallback_store *out_store,
                                struct im_font_fallback *out_chain,
                                const struct im_allocator *alloc,
                                const char *fallback_json, size_t fallback_json_len,
                                const wchar_t *override_dir,
                                const struct im_fontset *bundled_fs);

#ifdef __cplusplus
}
#endif
