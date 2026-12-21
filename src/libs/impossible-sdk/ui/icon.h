/* Impossible UI: portable Impossible Symbols icon lookup and vector renderer. Zero floats, zero libc, zero OS calls. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "draw.h"
#include "icon_data.h"
#include "path.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Generated fixed-point vector segments backing im_icon_cmds (defined in ui/icon_data.c). */
extern const im_path_seg im_icon_path_segs[];

/* Look up an im_icon_id by Segoe Fluent Icons or legacy alias codepoint (returns IM_ICON_NONE if unmapped). */
im_icon_id im_icon_from_codepoint(uint32_t codepoint);

/* Alias for im_icon_from_codepoint: look up an im_icon_id by Segoe Fluent Icons or legacy alias codepoint. */
im_icon_id im_icon_lookup_codepoint(uint32_t codepoint);

/* Return true if the given icon has authored artwork for style (IM_ICON_REGULAR is always true for valid icons). */
bool im_icon_has_style(im_icon_id id, im_icon_style style);

/* Return true if the given icon mirrors horizontally in right-to-left (RTL) layouts. */
bool im_icon_should_mirror(im_icon_id id);

/* Return the logical intrinsic square size in 16.16 DIPs (10 DIPs for caption maximize/restore, 16 DIPs otherwise). */
im_fixed im_icon_intrinsic_size(im_icon_id id);

/* Optical grid selection for icon rendering (zero default selects automatically by device size). */
#if defined(__cplusplus) || (defined(__STDC_VERSION__) && __STDC_VERSION__ >= 202311L)
typedef enum im_icon_grid : int32_t {
    IM_ICON_GRID_AUTO = 0,
    IM_ICON_GRID_16   = 16,
    IM_ICON_GRID_20   = 20
} im_icon_grid;
#else
typedef enum im_icon_grid {
    IM_ICON_GRID_AUTO = 0,
    IM_ICON_GRID_16   = 16,
    IM_ICON_GRID_20   = 20
} im_icon_grid;
#endif

/* Return the optical grid size (16 or 20) selected for bounds under transform (or pure scale when transform == NULL),
   using exact Euclidean transformed axis lengths so pure rotation never bumps 16 to 20. */
int im_icon_select_grid(im_rect bounds, const im_transform *transform, im_fixed scale);

/* Resolve an im_icon_grid selector to 16 or 20: returns 16 for IM_ICON_GRID_16, 20 for IM_ICON_GRID_20,
   and delegates to im_icon_select_grid(bounds, transform, scale) for IM_ICON_GRID_AUTO or any out-of-range value. */
int im_icon_resolve_grid(im_icon_grid grid, im_rect bounds, const im_transform *transform, im_fixed scale);

/* Draw an icon into bounds on surface using fg_argb (and accent_argb for IM_ICON_ACCENT).
   Selects the 16 px grid when round(min(dev_w, dev_h)) <= 18 px (measured by Euclidean transformed axis length)
   and the 20 px grid otherwise, preserving the full authored viewBox centered uniformly inside bounds.
   Falls back to IM_ICON_REGULAR if style is unauthored. Mirrors horizontally when rtl && im_icon_should_mirror(id).
   For missing/invalid icon IDs, draws a visible box in debug builds (!defined(NDEBUG)) and nothing in release builds.
   Returns false on allocation failure with surface untouched. */
bool im_icon_draw(im_surface *surface, im_allocator alloc, im_icon_id id, im_icon_style style,
                  im_rect bounds, uint32_t fg_argb, uint32_t accent_argb, bool rtl);

/* Draw an icon with an explicit authored optical grid selector (IM_ICON_GRID_AUTO = 0 matches im_icon_draw;
   IM_ICON_GRID_16 or IM_ICON_GRID_20 selects that authored optical grid; out-of-range values fall back to auto).
   Returns false on allocation failure with surface untouched. */
bool im_icon_draw_grid(im_surface *surface, im_allocator alloc, im_icon_id id, im_icon_style style,
                       im_icon_grid grid, im_rect bounds, uint32_t fg_argb, uint32_t accent_argb, bool rtl);

/* Extended icon draw allowing an optional local-space foreground shader callback (when fg_shader != NULL, used for
   multi-stop gradient brushes), group opacity (0..IM_ONE) applied once to the composed glyph, stroke_scale
   (IM_ONE for authored stroke width, >0 to scale authored strokes), and explicit control over debug_missing box
   rendering on invalid/missing icon IDs. Returns false on allocation failure with destination pixels untouched
   and all scratch allocations freed. */
bool im_icon_draw_ex(im_surface *surface, im_allocator alloc, im_icon_id id, im_icon_style style,
                     im_rect bounds, uint32_t fg_argb, uint32_t accent_argb,
                     im_path_shader_fn fg_shader, IM_CONTEXT void *fg_shader_ctx,
                     im_fixed opacity, im_fixed stroke_scale, bool rtl, bool debug_missing);

/* Extended icon draw with an explicit authored optical grid selector (IM_ICON_GRID_AUTO = 0 matches im_icon_draw_ex;
   IM_ICON_GRID_16 or IM_ICON_GRID_20 selects that authored optical grid; out-of-range values fall back to auto).
   Returns false on allocation failure with destination pixels untouched and all scratch allocations freed. */
bool im_icon_draw_ex_grid(im_surface *surface, im_allocator alloc, im_icon_id id, im_icon_style style,
                          im_icon_grid grid, im_rect bounds, uint32_t fg_argb, uint32_t accent_argb,
                          im_path_shader_fn fg_shader, IM_CONTEXT void *fg_shader_ctx,
                          im_fixed opacity, im_fixed stroke_scale, bool rtl, bool debug_missing);

/* Atomically draw an icon with both Fill (fg_argb/fg_shader) and a contrasting outline Stroke (stroke_argb/stroke_shader
   at stroke_thickness) into one off-surface buffer, applying opacity once on composite. Returns false on any allocation
   failure with destination pixels byte-for-byte untouched and all scratch allocations freed. */
bool im_icon_draw_filled_and_stroked(im_surface *surface, im_allocator alloc, im_icon_id id, im_icon_style style,
                                     im_rect bounds, uint32_t fg_argb, uint32_t accent_argb,
                                     im_path_shader_fn fg_shader, IM_CONTEXT void *fg_shader_ctx,
                                     uint32_t stroke_argb, im_path_shader_fn stroke_shader,
                                     IM_CONTEXT void *stroke_shader_ctx,
                                     im_fixed opacity, im_fixed stroke_thickness, bool rtl, bool debug_missing);

#ifdef __cplusplus
}
#endif
