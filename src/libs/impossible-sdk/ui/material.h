/* Impossible UI: Mica, Mica Alt, and Acrylic material region recording and theme fallback painting. Portable. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "draw.h"
#include "tree.h"

#ifdef __cplusplus
extern "C" {
#endif

/* WinUI backdrop and surface material kinds. */
typedef enum im_material_kind {
    IM_MATERIAL_NONE = 0,
    IM_MATERIAL_MICA,
    IM_MATERIAL_MICA_ALT,
    IM_MATERIAL_ACRYLIC_IN_APP,
    IM_MATERIAL_ACRYLIC_BACKDROP
} im_material_kind;

/* One material region recorded during a frame for handoff to the host compositor. */
typedef struct im_material_region {
    im_rect bounds;
    im_radii radii;
    im_material_kind kind;
    uint32_t tint_argb;
    uint32_t fallback_argb;
    bool uses_fallback;
    bool forced_fallback; /* the user's settings (transparency off, a contrast theme) require the fallback */
    im_rect device_bounds; /* bounds mapped through surface->transform to device pixels (axis-aligned box) */
    int clip_left, clip_top, clip_right, clip_bottom; /* device-pixel clip in force when recorded */
    uint8_t opacity; /* cumulative group opacity in force when recorded (255 = opaque) */
    bool has_nonrect_clip; /* true when a rounded/layer clip, nonzero radii, rotated/skewed transform, or fractional inside-client clip disqualifies whole-client backdrop punch-through */
} im_material_region;

/* True for the kinds the system draws behind the whole window (Mica, Mica Alt, Acrylic backdrop). */
static inline bool im_material_is_window_backdrop(im_material_kind kind) {
    return kind == IM_MATERIAL_MICA || kind == IM_MATERIAL_MICA_ALT || kind == IM_MATERIAL_ACRYLIC_BACKDROP;
}

/* True when a recorded window-backdrop region covers the entire client surface cleanly (no clip, rotation, radii, or fractional inset). */
static inline bool im_material_region_covers_client(const im_material_region *reg, int32_t client_width, int32_t client_height) {
    if (!reg || client_width <= 0 || client_height <= 0) return false;
    if (!im_material_is_window_backdrop(reg->kind)) return false;
    if (reg->opacity != 255u || reg->has_nonrect_clip) return false;
    if (reg->radii.top_left > 0 || reg->radii.top_right > 0 ||
        reg->radii.bottom_right > 0 || reg->radii.bottom_left > 0) return false;
    if (reg->clip_left > 0 || reg->clip_top > 0 ||
        reg->clip_right < client_width || reg->clip_bottom < client_height) return false;
    if ((int64_t)reg->device_bounds.left > 0 || (int64_t)reg->device_bounds.top > 0 ||
        (int64_t)reg->device_bounds.right < (int64_t)client_width * (int64_t)IM_ONE ||
        (int64_t)reg->device_bounds.bottom < (int64_t)client_height * (int64_t)IM_ONE) return false;
    return true;
}

/* Frame list of material regions handed to the host compositor (or recording test host). */
typedef struct im_material_list {
    im_allocator alloc;
    im_material_region *items;
    uint32_t count;
    uint32_t cap;
} im_material_list;

/* Initialize an empty material region list with caller-supplied allocator. */
void im_material_list_init(im_material_list *list, im_allocator alloc);

/* Clear all recorded regions for the next frame without releasing capacity. */
void im_material_list_reset(im_material_list *list);

/* Free all memory owned by list. */
void im_material_list_destroy(im_material_list *list);

/* Resolve the authoritative WinUI tint and fallback colours for kind under node's effective theme and settings. */
void im_material_resolve(im_material_kind kind, const im_node *node, const im_palette *window_palette,
                         bool transparency_enabled, bool host_supports_backdrop, im_material_region *out);

/* Record a material region for the host compositor and draw it onto surface: the fallback colour when the material
   falls back, transparent pixels (0x00000000) where a window backdrop kind is drawn by the system behind the window,
   and the translucent tint for in-app Acrylic. The record carries local and device bounds, the clip and the group
   opacity in force. Honours surface->layers clips/opacity and surface->transform. Returns false on region-list
   allocation failure. */
bool im_material_draw(im_surface *surface, im_material_list *list, im_rect bounds, im_radii radii,
                      im_material_kind kind, const im_node *node, const im_palette *window_palette,
                      bool transparency_enabled, bool host_supports_backdrop);

#ifdef __cplusplus
}
#endif
