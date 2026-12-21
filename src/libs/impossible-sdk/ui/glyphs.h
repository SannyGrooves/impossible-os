/* Impossible UI: portable fixed-point LRU glyph coverage cache.
   No OS calls, no floating point, no libc. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "draw.h"
#include "font.h"

#ifdef __cplusplus
extern "C" {
#endif

/* One resolved OpenType variation axis coordinate (tag in big-endian 4CC, value in 16.16 fixed point). */
typedef struct im_glyph_axis {
    uint32_t tag;
    im_fixed value;
} im_glyph_axis;

/* Observable counters and memory accounting for an im_glyph_cache. */
typedef struct im_glyph_cache_stats {
    uint64_t hits;
    uint64_t misses;
    uint64_t bypasses;
    uint64_t evictions;
    uint64_t rasterizations;
    size_t bytes_used;
    size_t max_bytes;
    uint32_t entry_count;
} im_glyph_cache_stats;

/* Opaque cached glyph entry owned internally by im_glyph_cache. */
struct im_glyph_entry;

/* O(1) hash + intrusive doubly-linked LRU glyph coverage cache bounded by max_bytes.
   Owned by the caller; detach any surface->glyphs pointer before calling im_glyph_cache_destroy. */
typedef struct im_glyph_cache {
    im_allocator alloc;
    size_t max_bytes;
    size_t bucket_bytes;
    size_t bytes_used;
    uint32_t bucket_count;
    uint32_t entry_count;
    struct im_glyph_entry **buckets;
    struct im_glyph_entry *lru_head; /* most recently used */
    struct im_glyph_entry *lru_tail; /* least recently used */
    im_glyph_cache_stats stats;
} im_glyph_cache;

/* Initialize a glyph cache backed by alloc with a strict byte ceiling of max_bytes
   (accounting for bucket table, entries, owned axis copies, and coverage buffers).
   A max_bytes too small to hold the bucket table or a single entry initializes a valid
   zero-capacity cache that bypasses all draws to the bounded outline path. */
bool im_glyph_cache_init(im_glyph_cache *cache, im_allocator alloc, size_t max_bytes);

/* Free all memory owned by cache and zero the struct. Caller must clear surface->glyphs first. */
void im_glyph_cache_destroy(im_glyph_cache *cache);

/* Evict and free all cached glyph entries while keeping the cache usable for subsequent draws. */
void im_glyph_cache_clear(im_glyph_cache *cache);

/* Evict and free all cached glyph entries belonging to face_id (from im_font.face_id). */
void im_glyph_cache_invalidate_face(im_glyph_cache *cache, uint64_t face_id);

/* Copy current cache statistics and memory usage into *out. */
void im_glyph_cache_get_stats(const im_glyph_cache *cache, im_glyph_cache_stats *out);

/* Reset cumulative hit/miss/bypass/eviction/rasterization counters to zero without evicting entries. */
void im_glyph_cache_reset_stats(im_glyph_cache *cache);

/* Compute the snapped device-space origin for (x, y) under tr if tr is NULL or a pure translation.
   Adds translation in 64-bit Q30 before rounding X to the nearest 1/4 pixel and Y to the nearest
   whole pixel (ties toward +infinity), returning cell_x, phase_x in [0, 3], and cell_y.
   Returns false when tr has scale, rotation, or skew (caller must use the unsnapped outline path). */
bool im_glyph_snap_device_origin(const struct im_transform *tr, im_fixed x, im_fixed y,
                                 int32_t *out_cell_x, uint8_t *out_phase_x, int32_t *out_cell_y);

/* Draw glyph_id from font at baseline origin (x, y) and size_px (16.16) with straight 0xAARRGGBB argb
   through cache (default empty axis set). */
bool im_glyph_cache_draw(im_glyph_cache *cache, im_surface *surface, im_allocator scratch_alloc,
                         const im_font *font, uint16_t glyph_id,
                         im_fixed x, im_fixed y, im_fixed size_px, uint32_t argb);

/* Draw glyph_id from font with explicit resolved axis coordinates axes[0..axis_count-1] through cache.
   Refuses (axis_count > 0 && axes == NULL) or duplicate axis tags without modifying surface or cache. */
bool im_glyph_cache_draw_axes(im_glyph_cache *cache, im_surface *surface, im_allocator scratch_alloc,
                              const im_font *font, const im_glyph_axis *axes, uint32_t axis_count,
                              uint16_t glyph_id, im_fixed x, im_fixed y, im_fixed size_px, uint32_t argb);

#ifdef __cplusplus
}
#endif
