/* Impossible UI: Mica, Mica Alt, and Acrylic material region recording and theme fallback painting. Portable. */
#include "material.h"
#include "layer.h"
#include "resources.h"
#include "transform.h"

void im_material_list_init(im_material_list *list, im_allocator alloc) {
    if (!list) return;
    list->alloc = alloc;
    list->items = NULL;
    list->count = 0u;
    list->cap = 0u;
}

void im_material_list_reset(im_material_list *list) {
    if (!list) return;
    list->count = 0u;
}

void im_material_list_destroy(im_material_list *list) {
    if (!list) return;
    if (list->items && list->alloc.free) {
        list->alloc.free(list->alloc.ctx, list->items, (size_t)list->cap * sizeof(im_material_region));
    }
    list->items = NULL;
    list->count = 0u;
    list->cap = 0u;
}

static bool list_append(im_material_list *list, const im_material_region *reg) {
    if (!list || !reg) return false;
    if (list->count == list->cap) {
        if (!list->alloc.realloc) return false;
        uint32_t new_cap = list->cap ? list->cap * 2u : 4u;
        if (new_cap < list->cap) return false;
        size_t old_bytes = (size_t)list->cap * sizeof(im_material_region);
        size_t new_bytes = (size_t)new_cap * sizeof(im_material_region);
        if (new_bytes / sizeof(im_material_region) != (size_t)new_cap) return false;
        im_material_region *grown = (im_material_region *)list->alloc.realloc(
            list->alloc.ctx, list->items, old_bytes, new_bytes);
        if (!grown) return false; /* atomic: preserve existing list entries */
        list->items = grown;
        list->cap = new_cap;
    }
    list->items[list->count++] = *reg;
    return true;
}

void im_material_resolve(im_material_kind kind, const im_node *node, const im_palette *window_palette,
                         bool transparency_enabled, bool host_supports_backdrop, im_material_region *out) {
    if (!out) return;
    out->bounds = (im_rect){0, 0, 0, 0};
    out->radii = (im_radii){0, 0, 0, 0};
    out->kind = kind;
    out->forced_fallback = false;
    out->has_nonrect_clip = false;
    out->opacity = 255u;
    if (kind == IM_MATERIAL_NONE) {
        out->fallback_argb = 0u;
        out->tint_argb = 0u;
        out->uses_fallback = true;
        return;
    }

    im_palette eff = im_resources_effective_palette(node, window_palette);
    im_theme th = eff.theme;
    out->forced_fallback = (!transparency_enabled) || (th == IM_CONTRAST);
    bool use_fb = out->forced_fallback || (!host_supports_backdrop);
    out->uses_fallback = use_fb;

    if (th == IM_CONTRAST) {
        uint32_t win_col = eff.slot[IM_SLOT_COLOR_WINDOW];
        out->tint_argb = win_col;
        out->fallback_argb = win_col;
        return;
    }

    switch (kind) {
    case IM_MATERIAL_MICA:
        out->fallback_argb = im_resources_resolve_brush(node, window_palette, IM_BRUSH_SolidBackgroundFillColorBaseBrush, 0, IM_ONE, IM_ONE);
        out->tint_argb = (th == IM_LIGHT) ? 0xCCF3F3F3u : 0xCC202020u;
        break;
    case IM_MATERIAL_MICA_ALT:
        out->fallback_argb = im_resources_resolve_brush(node, window_palette, IM_BRUSH_SolidBackgroundFillColorBaseAltBrush, 0, IM_ONE, IM_ONE);
        out->tint_argb = (th == IM_LIGHT) ? 0xCCDADADAu : 0xCC0A0A0Au;
        break;
    case IM_MATERIAL_ACRYLIC_BACKDROP:
        /* Pinned AcrylicBrush_themeresources.xaml: SystemChromeAltHighColor at opacity 0.8 (#CC1C1C1C Dark, #CCFFFFFF Light). */
        out->fallback_argb = im_resources_resolve_brush(node, window_palette, IM_BRUSH_SystemControlAcrylicWindowBrush, 0, IM_ONE, IM_ONE);
        out->tint_argb = (th == IM_LIGHT) ? 0xCCFFFFFFu : 0xCC1C1C1Cu;
        break;
    case IM_MATERIAL_ACRYLIC_IN_APP:
        out->fallback_argb = im_resources_resolve_brush(node, window_palette, IM_BRUSH_SystemControlAcrylicElementBrush, 0, IM_ONE, IM_ONE);
        out->tint_argb = (th == IM_LIGHT) ? 0xCCFFFFFFu : 0xCC1C1C1Cu;
        break;
    default:
        out->fallback_argb = 0u;
        out->tint_argb = 0u;
        out->uses_fallback = true;
        break;
    }
}

/* Clear the pixels of a rounded region to transparent so the backdrop the system draws behind the window shows. */
static void clear_region(im_surface *surface, im_rect device_bounds, im_rect bounds, im_radii radii) {
    int l = (int)(((int64_t)device_bounds.left) >> 16), t = (int)(((int64_t)device_bounds.top) >> 16);
    int r = (int)((((int64_t)device_bounds.right) + IM_ONE - 1) >> 16);
    int b = (int)((((int64_t)device_bounds.bottom) + IM_ONE - 1) >> 16);
    int cl = 0, ct = 0, cr = surface->width, cb = surface->height;
    if (surface->layers) im_layer_draw_bounds(surface->layers, &cl, &ct, &cr, &cb);
    if (l < cl) l = cl;
    if (t < ct) t = ct;
    if (r > cr) r = cr;
    if (b > cb) b = cb;
    im_transform inv;
    bool xf = surface->transform && im_transform_invert(surface->transform, &inv);
    for (int y = t; y < b; y++) {
        for (int x = l; x < r; x++) {
            bool inside;
            if (xf) {
                im_fixed lx, ly;
                im_transform_point(&inv, (im_fixed)((int64_t)x * IM_ONE + IM_ONE / 2),
                                   (im_fixed)((int64_t)y * IM_ONE + IM_ONE / 2), &lx, &ly);
                inside = im_shape_contains(bounds, radii, lx, ly);
            } else {
                inside = im_shape_coverage(bounds, radii, x, y) >= IM_ONE / 2;
            }
            if (inside) surface->pixels[(size_t)y * (size_t)surface->stride + (size_t)x] = 0u;
        }
    }
}

bool im_material_draw(im_surface *surface, im_material_list *list, im_rect bounds, im_radii radii,
                      im_material_kind kind, const im_node *node, const im_palette *window_palette,
                      bool transparency_enabled, bool host_supports_backdrop) {
    if (!surface || kind == IM_MATERIAL_NONE) return true;
    im_rect device = bounds;
    if (surface->transform) {
        im_transform inv;
        if (!im_transform_invert(surface->transform, &inv)) return true; /* singular transform = no-op */
        if (!im_transform_rect_bounds(surface->transform, bounds, &device)) return true;
    }

    const im_palette *wp = window_palette ? window_palette : &surface->palette;
    im_material_region reg;
    im_material_resolve(kind, node, wp, transparency_enabled, host_supports_backdrop, &reg);
    reg.bounds = bounds;
    reg.radii = radii;
    reg.device_bounds = device;
    reg.clip_left = 0;
    reg.clip_top = 0;
    reg.clip_right = surface->width;
    reg.clip_bottom = surface->height;
    reg.opacity = 255u;
    reg.has_nonrect_clip = (radii.top_left > 0 || radii.top_right > 0 || radii.bottom_right > 0 || radii.bottom_left > 0);
    if (surface->transform && (surface->transform->m12 != 0 || surface->transform->m21 != 0)) {
        reg.has_nonrect_clip = true;
    }
    if (surface->layers) {
        im_layer_draw_bounds(surface->layers, &reg.clip_left, &reg.clip_top, &reg.clip_right, &reg.clip_bottom);
        const im_layer_ctx *lc = surface->layers;
        uint32_t op = 255u;
        for (uint32_t i = 0; i < lc->frame_count; i++) {
            op = (op * lc->frames[i].opacity + 127u) / 255u;
            if (lc->frames[i].has_clip) reg.has_nonrect_clip = true;
        }
        int64_t sw_fx = (int64_t)surface->width * (int64_t)IM_ONE;
        int64_t sh_fx = (int64_t)surface->height * (int64_t)IM_ONE;
        for (uint32_t i = 0; i < lc->clips.count; i++) {
            const im_clip_entry *ce = &lc->clips.entries[i];
            if (ce->is_rounded) {
                reg.has_nonrect_clip = true;
                continue;
            }
            int64_t cl = (int64_t)ce->rect.left < 0 ? 0 : (int64_t)ce->rect.left;
            int64_t ct = (int64_t)ce->rect.top < 0 ? 0 : (int64_t)ce->rect.top;
            int64_t cr = (int64_t)ce->rect.right > sw_fx ? sw_fx : (int64_t)ce->rect.right;
            int64_t cb = (int64_t)ce->rect.bottom > sh_fx ? sh_fx : (int64_t)ce->rect.bottom;
            if (((cl & 0xFFFF) != 0) || ((ct & 0xFFFF) != 0) ||
                ((cr & 0xFFFF) != 0) || ((cb & 0xFFFF) != 0)) {
                reg.has_nonrect_clip = true;
            }
        }
        reg.opacity = (uint8_t)op;
    }

    if (list) {
        if (!list_append(list, &reg)) return false;
    }

    if (reg.opacity == 0u || reg.clip_left >= reg.clip_right || reg.clip_top >= reg.clip_bottom) {
        return true;
    }
    if (!reg.uses_fallback && im_material_is_window_backdrop(kind)) {
        /* Only punch through the root framebuffer when the region qualifies as a whole-client window backdrop
           under the exact same rule the host uses; otherwise paint the fallback through the normal clipped/transformed path. */
        if ((!surface->layers || surface->layers->frame_count == 0u) &&
            im_material_region_covers_client(&reg, surface->width, surface->height)) {
            clear_region(surface, device, bounds, radii);
            return true;
        }
        im_fill_argb(surface, bounds, radii, reg.fallback_argb);
        return true;
    }
    uint32_t paint_col = reg.uses_fallback ? reg.fallback_argb : reg.tint_argb;
    im_fill_argb(surface, bounds, radii, paint_col);
    return true;
}
