/* Impossible UI: fixed-point vector paths, arcs, strokes and analytic fill rasterization. Portable. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "draw.h"
#include "transform.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Vector path segment command kind shared by compiled template tables and runtime paths. */
typedef enum im_path_cmd {
    IM_PATH_MOVE = 0,
    IM_PATH_LINE = 1,
    IM_PATH_QUAD = 2,
    IM_PATH_CUBIC = 3,
    IM_PATH_ARC = 4,
    IM_PATH_CLOSE = 5
} im_path_cmd;

/* One fixed-point vector path segment shared by im_path_data and im_template_path_segs
   so static compiled template paths render with zero per-draw allocation or copying. */
typedef struct im_path_seg {
    im_path_cmd cmd;
    im_fixed x1, y1;
    im_fixed x2, y2;
    im_fixed x3, y3;
    im_fixed angle_deg;
    bool large_arc;
    bool sweep;
} im_path_seg;

/* Path interior fill rule matching WinUI FillRule. */
typedef enum im_fill_rule {
    IM_FILL_EVEN_ODD = 0,
    IM_FILL_NON_ZERO = 1
} im_fill_rule;

/* Stroke line cap shape matching WinUI PenLineCap. */
typedef enum im_line_cap {
    IM_CAP_FLAT = 0,
    IM_CAP_SQUARE = 1,
    IM_CAP_ROUND = 2,
    IM_CAP_TRIANGLE = 3
} im_line_cap;

/* Stroke line join shape matching WinUI PenLineJoin. */
typedef enum im_line_join {
    IM_JOIN_MITER = 0,
    IM_JOIN_BEVEL = 1,
    IM_JOIN_ROUND = 2
} im_line_join;

/* Read-only view of a fixed-point vector path (usable with static compiled tables without allocation).
   im_path_cmd and im_path_seg are defined in template.h (included via tree.h) so compiled tables
   bind directly into im_path_data without copying. */
typedef struct im_path_data {
    const im_path_seg *segs;
    uint32_t count;
    im_fill_rule fill_rule;
} im_path_data;

/* Growable fixed-point vector path backed by a caller-supplied allocator. */
typedef struct im_path {
    im_allocator alloc;
    im_path_seg *segs;
    uint32_t count;
    uint32_t cap;
    im_fill_rule fill_rule;
} im_path;

/* Stroke expansion parameters matching WinUI Shape stroke properties.
   dash_array and dash_offset are expressed in multiples of thickness (matching WinUI StrokeDashArray). */
typedef struct im_stroke_style {
    im_fixed thickness;
    im_line_cap start_cap;
    im_line_cap end_cap;
    im_line_cap dash_cap;
    im_line_join line_join;
    im_fixed miter_limit; /* <= 0 defaults to WinUI 10.0 */
    const im_fixed *dash_array;
    uint32_t dash_count;
    im_fixed dash_offset;
} im_stroke_style;

/* Per-pixel shader callback receiving local-space Q30 coordinates and returning straight 0xAARRGGBB. */
typedef uint32_t (*im_path_shader_fn)(IM_CONTEXT void *ctx, int64_t lx_q30, int64_t ly_q30);

/* Initialise an empty growable path with a caller-supplied allocator and fill rule. */
bool im_path_init(im_path *path, im_allocator alloc, im_fill_rule fill_rule);

/* Release all memory owned by path. */
void im_path_destroy(im_path *path);

/* Remove all segments from path while keeping its allocated buffer. */
void im_path_clear(im_path *path);

/* Return a read-only im_path_data view of path. */
im_path_data im_path_view(const im_path *path);

/* Append a MoveTo command starting a new subpath at (x, y). */
bool im_path_move_to(im_path *path, im_fixed x, im_fixed y);

/* Append a LineTo command to (x, y). */
bool im_path_line_to(im_path *path, im_fixed x, im_fixed y);

/* Append a quadratic Bezier curve with control point (cx, cy) and end point (x, y). */
bool im_path_quad_to(im_path *path, im_fixed cx, im_fixed cy, im_fixed x, im_fixed y);

/* Append a cubic Bezier curve with control points (c1x, c1y), (c2x, c2y) and end point (x, y). */
bool im_path_cubic_to(im_path *path, im_fixed c1x, im_fixed c1y, im_fixed c2x, im_fixed c2y, im_fixed x, im_fixed y);

/* Append an SVG/WinUI endpoint-parameterized elliptical arc to (x, y). */
bool im_path_arc_to(im_path *path, im_fixed rx, im_fixed ry, im_fixed x_axis_rot_deg,
                    bool large_arc, bool sweep, im_fixed x, im_fixed y);

/* Append an elliptical arc parameterized by center (cx, cy), radii (rx, ry), start_deg and sweep_deg
   (16.16 degrees, clockwise in screen coordinates: 0 = +X, 90 = +Y), split into <= 45-degree cubic
   Bezier segments using exact Q30 trigonometry. If move_to_start is true, emits MoveTo at the start
   point; otherwise LineTo connects from the current point. */
bool im_path_arc_angles(im_path *path, im_fixed cx, im_fixed cy, im_fixed rx, im_fixed ry,
                        im_fixed start_deg, im_fixed sweep_deg, bool move_to_start);

/* Append a ClosePath command closing the current subpath. */
bool im_path_close(im_path *path);

/* Compute the local axis-aligned bounding box of path. Returns false if path is empty. */
bool im_path_bounds(const im_path_data *path, im_rect *out_bounds);

/* Forward declaration of an element tree node for path intrinsic bounds updates. */
struct im_node;

/* Update a Path node's intrinsic_width and intrinsic_height from compiled path segments (including
   stroke thickness extent when stroked), invalidating measure when the natural extent changes. */
void im_node_set_path_intrinsic_bounds(struct im_node *node, const im_path_seg *segs,
                                       uint32_t start, uint32_t count);

/* Return the SDK-owned geometric checkmark path (normalized to [0, 16] x [0, 16]). */
im_path_data im_path_sdk_checkmark(void);

/* Return the SDK-owned geometric window maximize icon path (normalized to [0, 10] x [0, 10]). */
im_path_data im_path_sdk_window_maximize(void);

/* Return the SDK-owned geometric window restore icon path (normalized to [0, 10] x [0, 10]). */
im_path_data im_path_sdk_window_restore(void);

/* Fill path with a straight 0xAARRGGBB color using 16-subscanline analytic horizontal coverage,
   honouring surface->transform and surface->layers. Returns false on allocation failure without
   modifying surface pixels. */
bool im_path_fill_argb(im_surface *surface, im_allocator alloc, const im_path_data *path, uint32_t argb);

/* Rasterise the full unclipped path into a tight integer device-pixel bounding box and exact
   17-bit [0, IM_ONE] uint32_t coverage buffer allocated from alloc. Checks the unclipped byte size
   against max_cov_bytes before allocating the coverage buffer: if larger than max_cov_bytes, sets
   *out_oversized = true, *out_cov = NULL, and returns true without allocating the coverage buffer.
   For an empty path, zeroes bounds, sets *out_cov = NULL and *out_oversized = false, and returns true. */
bool im_path_rasterize_coverage(im_allocator alloc, const im_path_data *path, size_t max_cov_bytes,
                                int *out_left, int *out_top, int *out_width, int *out_height,
                                uint32_t **out_cov, bool *out_oversized);

/* Blend a tight [0, IM_ONE] coverage buffer (width * height entries) at integer device position
   (dst_x, dst_y) with straight 0xAARRGGBB argb into surface, honouring surface bounds, clips,
   and opacity layers byte-for-byte identically to im_path_fill_argb. */
void im_path_blend_coverage(im_surface *surface, int dst_x, int dst_y, int width, int height,
                            const uint32_t *cov, uint32_t argb);

/* Fill path with a per-pixel local-space shader callback, honouring surface->transform and
   surface->layers. Returns false on allocation failure without modifying surface pixels. */
bool im_path_fill_shaded(im_surface *surface, im_allocator alloc, const im_path_data *path,
                         im_path_shader_fn shader, IM_CONTEXT void *shader_ctx);

/* Stroke path in local space (before surface->transform) with style and straight 0xAARRGGBB color,
   honouring caps, joins, miter limit, dashes, surface->transform and surface->layers.
   Returns false on allocation failure without modifying surface pixels. */
bool im_path_stroke_argb(im_surface *surface, im_allocator alloc, const im_path_data *path,
                         const im_stroke_style *style, uint32_t argb);

/* Stroke path in local space (before surface->transform) with style and a per-pixel local-space
   shader callback, honouring surface->transform and surface->layers.
   Returns false on allocation failure without modifying surface pixels. */
bool im_path_stroke_shaded(im_surface *surface, im_allocator alloc, const im_path_data *path,
                           const im_stroke_style *style, im_path_shader_fn shader, IM_CONTEXT void *shader_ctx);

/* Draw a compiled path stretched into dst_rect (stretch_mode matches im_stretch: 0=None, 1=Fill,
   2=Uniform, 3=UniformToFill) with optional straight ARGB fill and optional stroke. */
bool im_path_draw_stretched(im_surface *surface, im_allocator alloc, const im_path_data *path,
                            im_rect dst_rect, int stretch_mode, uint32_t fill_argb,
                            const im_stroke_style *stroke_style, uint32_t stroke_argb);

/* Draw a compiled path stretched into dst_rect with optional solid ARGB or local-space shader
   callback for fill and stroke (used for multi-stop theme brushes on compiled Path nodes). */
bool im_path_draw_stretched_shaded(im_surface *surface, im_allocator alloc, const im_path_data *path,
                                   im_rect dst_rect, int stretch_mode,
                                   uint32_t fill_argb, im_path_shader_fn fill_shader, IM_CONTEXT void *fill_ctx,
                                   const im_stroke_style *stroke_style, uint32_t stroke_argb,
                                   im_path_shader_fn stroke_shader, IM_CONTEXT void *stroke_ctx);

#ifdef __cplusplus
}
#endif
