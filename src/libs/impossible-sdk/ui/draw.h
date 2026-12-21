/* Impossible UI: drawing into a buffer of opaque pixels. Portable. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "theme.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Marks an untyped pointer to bytes the program owns or asked for; expands to nothing in C and C++. */
#ifndef IM_MEMORY
#define IM_MEMORY
#endif

/* Marks an untyped context pointer the caller or SDK passes back to itself; expands to nothing in C and C++. */
#ifndef IM_CONTEXT
#define IM_CONTEXT
#endif

/* Stretch mode matching WinUI Stretch (shared by Picture, Viewbox, and Path). */
typedef enum im_stretch {
    IM_STRETCH_NONE = 0,
    IM_STRETCH_FILL = 1,
    IM_STRETCH_UNIFORM = 2,
    IM_STRETCH_UNIFORM_TO_FILL = 3
} im_stretch;

/* Caller-supplied allocator callbacks used across Impossible UI for dynamic storage. */
typedef IM_MEMORY void *(*im_alloc_fn)(IM_CONTEXT void *ctx, size_t size);
typedef IM_MEMORY void *(*im_realloc_fn)(IM_CONTEXT void *ctx, IM_MEMORY void *ptr, size_t old_size, size_t new_size);
typedef void (*im_free_fn)(IM_CONTEXT void *ctx, IM_MEMORY void *ptr, size_t size);

/* Allocator table passed to UI functions that allocate dynamic storage. Every callback must be non-NULL. */
typedef struct im_allocator {
    im_alloc_fn alloc;
    im_realloc_fn realloc;
    im_free_fn free;
    IM_CONTEXT void *ctx;
} im_allocator;

/* A rectangle in pixels, 16.16 fixed point. */
typedef struct im_rect {
    im_fixed left, top, right, bottom; /* pixels */
} im_rect;

/* The four corner radii of a shape. */
typedef struct im_radii {
    im_fixed top_left, top_right, bottom_right, bottom_left;
} im_radii;

/* Where drawing goes, with the colours, scale and optional clip/layer/transform/glyph-cache state to use. */
struct im_layer_ctx;
struct im_transform;
struct im_glyph_cache;
typedef struct im_surface {
    uint32_t *pixels; /* 0x00RRGGBB, top row first */
    int width, height, stride;
    im_palette palette;
    im_fixed scale; /* 1.0 at 96 DPI */
    struct im_layer_ctx *layers; /* NULL when drawing directly without clips or layers */
    const struct im_transform *transform; /* NULL for identity; when set, shapes and masks transform through it */
    struct im_glyph_cache *glyphs; /* NULL when drawing glyphs uncached */
    bool premul_alpha; /* true when composing premultiplied 0xAARRGGBB over an active system backdrop */
} im_surface;

/* Pixel coverage (0 to IM_ONE) of a rounded rectangle at integer pixel (x, y),
   using WinUI's proportional corner clamping and Wang-formula Bezier flattening. */
uint32_t im_shape_coverage(im_rect shape, im_radii radii, int x, int y);

/* Return true when the 16.16 point (x, y) lies inside the rounded rectangle (shape, radii). */
bool im_shape_contains(im_rect shape, im_radii radii, im_fixed x, im_fixed y);

/* Fill a rounded rectangle with a straight (non-premultiplied) 0xAARRGGBB color,
   honoring surface->layers clips, group opacity, and active offscreen layers. */
void im_fill_argb(im_surface *surface, im_rect shape, im_radii radii, uint32_t argb);

/* Edges are smoothed. Adjacent corner radii that exceed their shared edge are
   partitioned proportionally along that edge, matching WinUI's geometry rule. */
void im_fill(im_surface *surface, im_rect shape, im_radii radii, enum im_brush_id brush);

/* The ring between a shape and the same shape inset by the thickness. The radii
   are those of the line's middle, as WinUI's CornerRadius is: half a thickness
   more outside, half less inside. A gradient runs over the outer shape. */
void im_stroke(im_surface *surface, im_rect shape, im_radii radii, im_fixed thickness, enum im_brush_id brush);

/* Stroke a rounded rectangle with a straight (non-premultiplied) 0xAARRGGBB color. */
void im_stroke_argb(im_surface *surface, im_rect shape, im_radii radii, im_fixed thickness, uint32_t argb);

/* Stroke a rounded rectangle with four independent edge thicknesses using a theme brush. */
void im_stroke_edges(im_surface *surface, im_rect shape, im_radii radii,
                     im_fixed left, im_fixed top, im_fixed right, im_fixed bottom, enum im_brush_id brush);

/* Stroke a rounded rectangle with four independent edge thicknesses using a straight 0xAARRGGBB color. */
void im_stroke_edges_argb(im_surface *surface, im_rect shape, im_radii radii,
                          im_fixed left, im_fixed top, im_fixed right, im_fixed bottom, uint32_t argb);

/* Draw an 8-bit alpha mask (e.g. a rasterized glyph) tinted with straight 0xAARRGGBB argb into dst_rect,
   honouring surface->transform (bilinear sampling) and surface->layers. */
void im_draw_alpha_mask(im_surface *surface, im_rect dst_rect, const uint8_t *alpha,
                        int width, int height, int stride_bytes, uint32_t argb);

/* Compute the local-space half-source-texel filter outset (pad_x, pad_y) in 16.16 fixed point that
   im_draw_alpha_mask can paint beyond dst_rect, so nodes hosting magnified masks can declare
   im_node_set_paint_outset for exact dirty-rectangle invalidation. */
void im_draw_alpha_mask_outset(im_fixed dst_w, im_fixed dst_h, int width, int height,
                               im_fixed *out_pad_x, im_fixed *out_pad_y);

/* The shape with every edge moved in by a distance. */
im_rect im_inset(im_rect shape, im_fixed by);

/* A corner radius moved out (or in, when negative) by a distance; square corners stay square. */
im_radii im_grow(im_radii radii, im_fixed by);

/* Optional host-supplied SIMD row kernels (must be bit-exact with scalar ui/draw.c). */
typedef struct im_draw_simd_ops {
    void (*fill_span_opaque)(uint32_t *dst, int count, uint32_t rgb24);
    void (*blend_span_const)(uint32_t *dst, int count, uint32_t color, uint32_t alpha);
} im_draw_simd_ops;

/* Dispatch counters recording how many spans executed each fast path vs plain pixels. */
typedef struct im_draw_stats {
    uint64_t opaque_spans;
    uint64_t const_spans;
    uint64_t simd_spans;
    uint64_t plain_pixels;
} im_draw_stats;

/* Install optional host SIMD row kernels (pass NULL to revert to portable scalar kernels).
   Requires quiescent drawing across all threads; the pointed-to table must remain alive and
   immutable until deselected and all outstanding draws complete. */
void im_draw_set_simd_ops(const im_draw_simd_ops *ops);

/* Return the currently installed SIMD ops table (or NULL when scalar portable mode is active). */
const im_draw_simd_ops *im_draw_get_simd_ops(void);

/* Enable or disable plain per-pixel reference mode (bypassing row fast paths and SIMD for parity tests).
   Requires quiescent drawing across all threads while switching modes. */
void im_draw_set_force_plain(bool force_plain);

/* Enable or disable atomic dispatch-counter recording (off by default for zero shared writes). */
void im_draw_set_stats_enabled(bool enabled);

/* Reset row-dispatch counters to zero. */
void im_draw_reset_stats(void);

/* Read current row-dispatch counters into out. */
void im_draw_get_stats(im_draw_stats *out);

#ifdef __cplusplus
}
#endif
