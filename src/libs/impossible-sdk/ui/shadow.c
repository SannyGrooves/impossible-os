/* Impossible UI: integer elevation shadows and LRU shadow mask cache (pinned DropShadowRecipe.h). Portable. */
#include "shadow.h"
#include "layer.h"
#include "transform.h"

#define FX(n) ((im_fixed)((int64_t)(n) * IM_ONE))

static im_fixed ceil_fx(im_fixed v) {
    if (v <= 0) return 0;
    return (v + (IM_ONE - 1)) & ~(IM_ONE - 1);
}

static im_fixed max_fx(im_fixed a, im_fixed b) { return a > b ? a : b; }

void im_shadow_recipe_for(im_fixed translation_z, im_theme theme, im_shadow_recipe *out) {
    if (!out) return;
    im_fixed elev = translation_z / 2;
    if (elev < 0) elev = 0;
    if (elev > FX(64)) elev = FX(64);
    out->elevation = elev;
    out->ambient_y_offset = 0;
    out->directional_blur_radius = elev;
    out->directional_y_offset = elev / 2;

    if (elev < FX(2) || theme == IM_CONTRAST) {
        out->ambient_blur_radius = FX(2);
        out->ambient_alpha = 0u;
        out->directional_alpha = 0u;
    } else if (elev <= FX(16)) {
        out->ambient_blur_radius = FX(2);
        out->ambient_alpha = 0u;
        if (theme == IM_LIGHT) {
            /* Exact integer equivalent of static_cast<uint8_t>(min(elev / 100 + 0.06, 0.14) * 255). */
            int64_t scaled = ((int64_t)elev * 255LL + 6LL * 255LL * (int64_t)IM_ONE) / (100LL * (int64_t)IM_ONE);
            int64_t cap = (14LL * 255LL) / 100LL; /* 35 */
            if (scaled > cap) scaled = cap;
            if (scaled < 0) scaled = 0;
            out->directional_alpha = (uint8_t)scaled;
        } else {
            out->directional_alpha = (uint8_t)((17039LL * 255LL) >> 16); /* 0.26 * 255 = 66 */
        }
    } else {
        out->ambient_blur_radius = elev / 3;
        out->ambient_y_offset = FX(2);
        if (theme == IM_LIGHT) {
            out->ambient_alpha = (uint8_t)((9830LL * 255LL) >> 16);     /* 0.15 * 255 = 38 */
            out->directional_alpha = (uint8_t)((12452LL * 255LL) >> 16); /* 0.19 * 255 = 48 */
        } else {
            out->ambient_alpha = (uint8_t)((24248LL * 255LL) >> 16);     /* 0.37 * 255 = 94 */
            out->directional_alpha = (uint8_t)((24248LL * 255LL) >> 16); /* 0.37 * 255 = 94 */
        }
    }

    /* Pinned insets: the shadow sprite reaches ceil(blur radius) past the element, shifted by the offsets. */
    im_fixed amb_r = out->ambient_blur_radius, dir_r = out->directional_blur_radius;
    out->insets.left = ceil_fx(max_fx(amb_r, dir_r));
    out->insets.right = out->insets.left;
    out->insets.top = ceil_fx(max_fx(amb_r - out->ambient_y_offset, dir_r - out->directional_y_offset));
    out->insets.bottom = ceil_fx(max_fx(amb_r + out->ambient_y_offset, dir_r + out->directional_y_offset));
}

im_thickness im_shadow_outset(im_fixed translation_z, im_theme theme) {
    im_shadow_recipe r;
    im_shadow_recipe_for(translation_z, theme, &r);
    if (r.ambient_alpha == 0u && r.directional_alpha == 0u) {
        return (im_thickness){ 0, 0, 0, 0 };
    }
    return r.insets;
}

void im_shadow_cache_init(im_shadow_cache *cache, im_allocator alloc, size_t memory_limit) {
    if (!cache) return;
    for (size_t i = 0; i < sizeof(*cache); i++) ((uint8_t *)cache)[i] = 0u;
    cache->alloc = alloc;
    cache->memory_limit = memory_limit;
}

static void free_entry(im_shadow_cache *cache, im_shadow_cache_entry *e) {
    if (!cache || !e) return;
    size_t sz = (size_t)e->mask_w * (size_t)e->mask_h;
    if (e->dir_mask && cache->alloc.free) {
        cache->alloc.free(cache->alloc.ctx, e->dir_mask, sz);
        e->dir_mask = NULL;
    }
    if (e->amb_mask && cache->alloc.free) {
        cache->alloc.free(cache->alloc.ctx, e->amb_mask, sz);
        e->amb_mask = NULL;
    }
    if (cache->used_bytes >= e->bytes) cache->used_bytes -= e->bytes;
    else cache->used_bytes = 0u;
    e->bytes = 0u;
}

void im_shadow_cache_destroy(im_shadow_cache *cache) {
    if (!cache) return;
    for (uint32_t i = 0; i < cache->entry_count; i++) {
        free_entry(cache, &cache->entries[i]);
    }
    cache->entry_count = 0u;
    cache->used_bytes = 0u;
}

/* Pure integer Q20 approximation of exp(-x) for x >= 0 (Q20 input, Q20 output, error < 2e-5). */
static uint32_t exp_neg_q20(int64_t x_q20) {
    if (x_q20 <= 0) return (1u << 20);
    if (x_q20 >= (14LL << 20)) return 0u;
    /* Reduce x = n * ln(2) + r where ln(2) in Q20 = 726817. */
    const int64_t LN2_Q20 = 726817LL;
    int64_t n = x_q20 / LN2_Q20;
    int64_t r = x_q20 - n * LN2_Q20; /* 0 <= r < ln(2) */
    if (n >= 20) return 0u;
    /* exp(-r) ~= 1 - r + r^2/2 - r^3/6 + r^4/24 - r^5/120 + r^6/720 in Q20 */
    int64_t r2 = (r * r) >> 20;
    int64_t r3 = (r2 * r) >> 20;
    int64_t r4 = (r3 * r) >> 20;
    int64_t r5 = (r4 * r) >> 20;
    int64_t r6 = (r5 * r) >> 20;
    int64_t val = (1LL << 20) - r + (r2 / 2) - (r3 / 6) + (r4 / 24) - (r5 / 120) + (r6 / 720);
    if (val < 0) val = 0;
    return (uint32_t)(val >> n);
}

/* Separable integer Gaussian blur of an 8-bit coverage plane with standard deviation sigma_q16 (16.16 pixels),
   over 3 sigma each side; samples outside the plane are 0, as Composition's DropShadow sees its clipped surface. */
static void blur_gaussian(uint8_t *buf, uint8_t *tmp, int w, int h, int64_t sigma_q16) {
    if (sigma_q16 <= 0) return;
    int kmax = (int)((3 * sigma_q16 + IM_ONE - 1) >> 16);
    if (kmax < 1) kmax = 1;
    if (kmax > IM_SHADOW_MAX_TAPS) kmax = IM_SHADOW_MAX_TAPS;
    uint32_t weights[IM_SHADOW_MAX_TAPS + 1];
    /* k^2 / (2 sigma^2) in Q20, sigma in 16.16. */
    int64_t two_sig2 = 2 * ((sigma_q16 * sigma_q16) >> 16); /* 16.16 */
    if (two_sig2 <= 0) two_sig2 = 1;
    uint64_t sum = 0;
    for (int k = 0; k <= kmax; k++) {
        int64_t x_q20 = (((int64_t)k * (int64_t)k) << 36) / two_sig2; /* (k^2 << 16 << 20) / (2 sigma^2 << 16) */
        uint32_t wk = exp_neg_q20(x_q20);
        weights[k] = wk;
        sum += (k == 0) ? (uint64_t)wk : (2ULL * (uint64_t)wk);
    }
    if (sum == 0) return;
    uint32_t q16[IM_SHADOW_MAX_TAPS + 1];
    uint32_t qsum = 0;
    for (int k = 0; k <= kmax; k++) {
        q16[k] = (uint32_t)(((uint64_t)weights[k] * 65536ULL + sum / 2ULL) / sum);
        qsum += (k == 0) ? q16[k] : (2u * q16[k]);
    }
    if (qsum < 65536u) q16[0] += (65536u - qsum);
    else if (qsum > 65536u && q16[0] > (qsum - 65536u)) q16[0] -= (qsum - 65536u);

    for (int y = 0; y < h; y++) {
        const uint8_t *row = buf + (size_t)y * (size_t)w;
        uint8_t *out = tmp + (size_t)y * (size_t)w;
        for (int x = 0; x < w; x++) {
            uint64_t acc = (uint64_t)row[x] * (uint64_t)q16[0];
            for (int k = 1; k <= kmax; k++) {
                uint32_t wk = q16[k];
                if (wk == 0u) continue;
                uint32_t vl = (x - k >= 0) ? row[x - k] : 0u;
                uint32_t vr = (x + k < w) ? row[x + k] : 0u;
                acc += (uint64_t)(vl + vr) * (uint64_t)wk;
            }
            uint32_t v = (uint32_t)((acc + 32768ULL) >> 16);
            out[x] = (uint8_t)(v > 255u ? 255u : v);
        }
    }
    for (int y = 0; y < h; y++) {
        uint8_t *out = buf + (size_t)y * (size_t)w;
        for (int x = 0; x < w; x++) {
            uint64_t acc = (uint64_t)tmp[(size_t)y * (size_t)w + (size_t)x] * (uint64_t)q16[0];
            for (int k = 1; k <= kmax; k++) {
                uint32_t wk = q16[k];
                if (wk == 0u) continue;
                uint32_t vl = (y - k >= 0) ? tmp[(size_t)(y - k) * (size_t)w + (size_t)x] : 0u;
                uint32_t vr = (y + k < h) ? tmp[(size_t)(y + k) * (size_t)w + (size_t)x] : 0u;
                acc += (uint64_t)(vl + vr) * (uint64_t)wk;
            }
            uint32_t v = (uint32_t)((acc + 32768ULL) >> 16);
            out[x] = (uint8_t)(v > 255u ? 255u : v);
        }
    }
}

/* Anti-aliased coverage of a rounded rectangle given in 16.16 plane pixels. */
static void rasterize_shape(uint8_t *mask, int mw, int mh, im_rect r, im_radii rad) {
    for (int y = 0; y < mh; y++) {
        for (int x = 0; x < mw; x++) {
            uint32_t cov = im_shape_coverage(r, rad, x, y);
            mask[(size_t)y * (size_t)mw + (size_t)x] = (uint8_t)((cov * 255u + (IM_ONE / 2)) / IM_ONE);
        }
    }
}

/* Bilinear sample of an 8-bit plane at 16.16 coordinates (pixel centres at +0.5), 0 outside; result 0..255*65536. */
static uint32_t sample_bilinear(const uint8_t *plane, int w, int h, int64_t sx_q16, int64_t sy_q16) {
    int64_t fx = sx_q16 - IM_ONE / 2, fy = sy_q16 - IM_ONE / 2;
    int64_t ix = fx >> 16, iy = fy >> 16;
    uint32_t ax = (uint32_t)(fx - (ix << 16)), ay = (uint32_t)(fy - (iy << 16));
    uint32_t v[4];
    for (int j = 0; j < 4; j++) {
        int64_t x = ix + (j & 1), y = iy + (j >> 1);
        v[j] = (x >= 0 && y >= 0 && x < w && y < h) ? plane[(size_t)y * (size_t)w + (size_t)x] : 0u;
    }
    uint64_t top = (uint64_t)v[0] * (IM_ONE - ax) + (uint64_t)v[1] * ax;
    uint64_t bot = (uint64_t)v[2] * (IM_ONE - ax) + (uint64_t)v[3] * ax;
    return (uint32_t)((top * (IM_ONE - ay) + bot * ay + (1ULL << 15)) >> 16);
}

/* WinUI's CompositionNineGridBrush mapping from a sprite coordinate to its source surface (16.16, one axis):
   the two insets keep their size and the middle stretches; a sprite smaller than both insets scales whole. */
static int64_t nine_grid_map(int64_t d_q16, int dest, int src, int lo, int hi) {
    if (dest <= 0) return 0;
    if (dest <= lo + hi || src <= lo + hi) return d_q16 * src / dest;
    int64_t lo16 = (int64_t)lo << 16, dest_hi = (int64_t)(dest - hi) << 16;
    if (d_q16 < lo16) return d_q16;
    if (d_q16 >= dest_hi) return d_q16 - dest_hi + ((int64_t)(src - hi) << 16);
    return lo16 + (d_q16 - lo16) * (int64_t)(src - lo - hi) / (int64_t)(dest - lo - hi);
}

static bool radii_eq(im_radii a, im_radii b) {
    return a.top_left == b.top_left && a.top_right == b.top_right &&
           a.bottom_right == b.bottom_right && a.bottom_left == b.bottom_left;
}

static void evict_lru(im_shadow_cache *cache) {
    if (!cache || cache->entry_count == 0u) return;
    uint32_t victim = 0u;
    for (uint32_t i = 1u; i < cache->entry_count; i++) {
        if (cache->entries[i].last_use < cache->entries[victim].last_use) victim = i;
    }
    free_entry(cache, &cache->entries[victim]);
    for (uint32_t i = victim + 1u; i < cache->entry_count; i++) {
        cache->entries[i - 1u] = cache->entries[i];
    }
    cache->entry_count--;
}

bool im_shadow_draw(im_surface *surface, im_shadow_cache *cache, im_rect caster_bounds,
                    im_radii caster_radii, im_fixed translation_z) {
    if (!surface || !surface->pixels) return false;
    im_fixed scale = surface->scale > 0 ? surface->scale : IM_ONE;
    im_transform inv = im_transform_identity();
    bool has_xform = false;
    if (surface->transform) {
        if (!im_transform_invert(surface->transform, &inv)) return true; /* singular transform = no-op */
        has_xform = true;
    }

    im_shadow_recipe rec;
    im_shadow_recipe_for(translation_z, surface->palette.theme, &rec);
    if (rec.ambient_alpha == 0u && rec.directional_alpha == 0u) return true;

    /* Pinned HWCompNodeWinRT.cpp CreateDropShadowVisual: a black rounded square of side max(2 * radius, 64) DIPs,
       inset by one pixel, casts a DropShadow of BlurRadius = recipe radius + 1 (standard deviation BlurRadius / 3)
       on a surface padded by the recipe insets; a nine-grid brush stretches that surface around the element. */
    int64_t cx0 = ((int64_t)caster_bounds.left + (IM_ONE / 2)) >> 16;
    int64_t cy0 = ((int64_t)caster_bounds.top + (IM_ONE / 2)) >> 16;
    int64_t cx1 = ((int64_t)caster_bounds.right + (IM_ONE / 2)) >> 16;
    int64_t cy1 = ((int64_t)caster_bounds.bottom + (IM_ONE / 2)) >> 16;
    int64_t cw64 = cx1 - cx0, ch64 = cy1 - cy0;
    if (cw64 <= 0 || ch64 <= 0 || cw64 > INT32_MAX / 4 || ch64 > INT32_MAX / 4) return true;
    im_fixed cr = caster_radii.top_left;
    if (caster_radii.top_right > cr) cr = caster_radii.top_right;
    if (caster_radii.bottom_right > cr) cr = caster_radii.bottom_right;
    if (caster_radii.bottom_left > cr) cr = caster_radii.bottom_left;
    if (cr < 0) cr = 0;
    int32_t cr_px = (int32_t)(((int64_t)cr + IM_ONE - 1) >> 16);

#define PX(v) ((int64_t)(v) * (int64_t)scale) /* DIP 16.16 times scale 16.16 = 32.32 */
    int32_t ins_l = (int32_t)((PX(rec.insets.left) + (1LL << 32) - 1) >> 32);
    int32_t ins_t = (int32_t)((PX(rec.insets.top) + (1LL << 32) - 1) >> 32);
    int32_t ins_r = (int32_t)((PX(rec.insets.right) + (1LL << 32) - 1) >> 32);
    int32_t ins_b = (int32_t)((PX(rec.insets.bottom) + (1LL << 32) - 1) >> 32);
    int32_t side = (int32_t)((PX(FX(64)) + (1LL << 31)) >> 32);
    int32_t two_cr = (int32_t)((2 * (int64_t)cr + (IM_ONE / 2)) >> 16);
    if (two_cr > side) side = two_cr;
    if (side < 4) side = 4;
    int32_t sw = side + ins_l + ins_r, sh = side + ins_t + ins_b;
    size_t plane_bytes = (size_t)sw * (size_t)sh;
    bool need_amb = rec.ambient_alpha > 0u;
    size_t entry_bytes = plane_bytes * (need_amb ? 2u : 1u);

    /* The sprite: the element grown by the insets; nothing is drawn past it (the pinned outset). */
    int64_t ox = cx0 - ins_l, oy = cy0 - ins_t;
    int32_t dw = (int32_t)(cw64 + ins_l + ins_r), dh = (int32_t)(ch64 + ins_t + ins_b);
    int32_t vx0 = 0, vy0 = 0, vx1 = surface->width, vy1 = surface->height;
    if (has_xform) {
        if (!im_transform_viewport_bounds_q30(surface->transform,
                                              ox * (1LL << 30), oy * (1LL << 30),
                                              (ox + dw) * (1LL << 30), (oy + dh) * (1LL << 30),
                                              0, 0, surface->width, surface->height, &vx0, &vy0, &vx1, &vy1)) {
            return true;
        }
    } else {
        if (ox + dw <= 0 || oy + dh <= 0 || ox >= surface->width || oy >= surface->height) return true;
        vx0 = ox > 0 ? (int32_t)ox : 0;
        vy0 = oy > 0 ? (int32_t)oy : 0;
        vx1 = ox + dw < surface->width ? (int32_t)(ox + dw) : surface->width;
        vy1 = oy + dh < surface->height ? (int32_t)(oy + dh) : surface->height;
    }
    if (surface->layers) {
        int bl, bt, br, bb;
        im_layer_draw_bounds(surface->layers, &bl, &bt, &br, &bb);
        if (vx0 < bl) vx0 = bl;
        if (vy0 < bt) vy0 = bt;
        if (vx1 > br) vx1 = br;
        if (vy1 > bb) vy1 = bb;
    }
    if (vx0 >= vx1 || vy0 >= vy1) return true;

    im_radii cr4 = {cr, cr, cr, cr};
    im_shadow_cache_entry *hit = NULL;
    if (cache) {
        for (uint32_t i = 0; i < cache->entry_count; i++) {
            im_shadow_cache_entry *e = &cache->entries[i];
            if (radii_eq(e->caster_radii, cr4) && e->elevation == rec.elevation && e->scale == scale) {
                hit = e;
                hit->last_use = ++cache->use_clock;
                cache->cache_hits++;
                break;
            }
        }
    }

    uint8_t *dir_mask = hit ? hit->dir_mask : NULL;
    uint8_t *amb_mask = hit ? hit->amb_mask : NULL;
    im_allocator alloc = cache ? cache->alloc : (surface->layers ? surface->layers->alloc : (im_allocator){0});
    uint8_t stack_dir[8192];
    uint8_t stack_amb[8192];
    uint8_t stack_tmp[8192];
    bool temp_owned = false;

    if (!hit) {
        uint8_t *scratch = NULL;
        if (alloc.alloc && alloc.free) {
            if (cache && cache->memory_limit > 0u) {
                if (entry_bytes > cache->memory_limit) return false;
                while (cache->entry_count > 0u &&
                       (cache->used_bytes + entry_bytes > cache->memory_limit ||
                        cache->entry_count >= IM_SHADOW_CACHE_MAX_ENTRIES)) {
                    evict_lru(cache);
                }
            } else if (cache && cache->entry_count >= IM_SHADOW_CACHE_MAX_ENTRIES) {
                evict_lru(cache);
            }
            scratch = (uint8_t *)alloc.alloc(alloc.ctx, plane_bytes);
            dir_mask = (uint8_t *)alloc.alloc(alloc.ctx, plane_bytes);
            if (need_amb) amb_mask = (uint8_t *)alloc.alloc(alloc.ctx, plane_bytes);
            if (!scratch || !dir_mask || (need_amb && !amb_mask)) {
                if (scratch) alloc.free(alloc.ctx, scratch, plane_bytes);
                if (dir_mask) alloc.free(alloc.ctx, dir_mask, plane_bytes);
                if (amb_mask) alloc.free(alloc.ctx, amb_mask, plane_bytes);
                return false;
            }
            temp_owned = (cache == NULL);
        } else if (!cache && plane_bytes <= sizeof(stack_dir)) {
            dir_mask = stack_dir;
            amb_mask = need_amb ? stack_amb : NULL;
            scratch = stack_tmp;
        } else {
            return false;
        }

        /* Each layer: the inset square shifted down by its offset, blurred with sigma = (radius + 1) * scale / 3. */
        for (int layer = 0; layer < (need_amb ? 2 : 1); layer++) {
            uint8_t *plane = layer == 0 ? dir_mask : amb_mask;
            im_fixed radius = layer == 0 ? rec.directional_blur_radius : rec.ambient_blur_radius;
            im_fixed dy = layer == 0 ? rec.directional_y_offset : rec.ambient_y_offset;
            int64_t dy_q16 = (PX(dy) + (1LL << 15)) >> 16;
            im_rect shape = {FX(ins_l + 1), (im_fixed)(FX(ins_t + 1) + dy_q16),
                             FX(ins_l + side - 1), (im_fixed)(FX(ins_t + side - 1) + dy_q16)};
            rasterize_shape(plane, sw, sh, shape, cr4);
            int64_t sigma_q16 = ((PX(radius + IM_ONE) + (1LL << 15)) >> 16) / 3;
            blur_gaussian(plane, scratch, sw, sh, sigma_q16);
        }
        if (alloc.free && scratch != stack_tmp) alloc.free(alloc.ctx, scratch, plane_bytes);

        if (cache) {
            cache->blur_computations++;
            im_shadow_cache_entry *slot = &cache->entries[cache->entry_count++];
            slot->caster_w = side;
            slot->caster_h = side;
            slot->caster_radii = cr4;
            slot->elevation = rec.elevation;
            slot->scale = scale;
            slot->mask_w = sw;
            slot->mask_h = sh;
            slot->pad_left = ins_l;
            slot->pad_top = ins_t;
            slot->dir_mask = dir_mask;
            slot->amb_mask = amb_mask;
            slot->bytes = entry_bytes;
            slot->last_use = ++cache->use_clock;
            cache->used_bytes += entry_bytes;
        }
    }
#undef PX

    /* Nine-grid insets: the recipe insets plus the corner radius plus the one overlapping pixel. */
    int lo_x = ins_l + cr_px + 1, hi_x = ins_r + cr_px + 1, lo_y = ins_t + cr_px + 1, hi_y = ins_b + cr_px + 1;
    /* The shadow reaches one pixel under the element, which covers it, so the hole is the element inset by one. */
    im_rect hole = {caster_bounds.left + IM_ONE, caster_bounds.top + IM_ONE,
                    caster_bounds.right - IM_ONE, caster_bounds.bottom - IM_ONE};
    /* WinUI HWCompNodeWinRT.cpp:1417,1750 uses the maximum corner radius uniformly for both source and cutout. */
    im_radii hole_r = cr4;
    for (int32_t py = vy0; py < vy1; py++) {
        for (int32_t px = vx0; px < vx1; px++) {
            int64_t lx_q16, ly_q16;
            uint32_t outside = IM_ONE;
            if (has_xform) {
                im_fixed lx, ly;
                im_transform_point(&inv, FX(px) + (IM_ONE / 2), FX(py) + (IM_ONE / 2), &lx, &ly);
                lx_q16 = (int64_t)lx - ox * (int64_t)IM_ONE;
                ly_q16 = (int64_t)ly - oy * (int64_t)IM_ONE;
                if (lx_q16 < 0 || ly_q16 < 0 || lx_q16 >= (int64_t)dw * (int64_t)IM_ONE || ly_q16 >= (int64_t)dh * (int64_t)IM_ONE) continue;
                if (hole.right > hole.left && hole.bottom > hole.top && im_shape_contains(hole, hole_r, lx, ly)) continue;
            } else {
                lx_q16 = (int64_t)(px - ox) * (int64_t)IM_ONE + (IM_ONE / 2);
                ly_q16 = (int64_t)(py - oy) * (int64_t)IM_ONE + (IM_ONE / 2);
                if (hole.right > hole.left && hole.bottom > hole.top) {
                    uint32_t cov = im_shape_coverage(hole, hole_r, px, py);
                    if (cov >= IM_ONE) continue;
                    outside = IM_ONE - cov;
                }
            }
            int64_t sx = nine_grid_map(lx_q16, dw, sw, lo_x, hi_x);
            int64_t sy = nine_grid_map(ly_q16, dh, sh, lo_y, hi_y);
            uint32_t dcov = sample_bilinear(dir_mask, sw, sh, sx, sy);            /* 0..255 << 16 */
            uint32_t acov = amb_mask ? sample_bilinear(amb_mask, sw, sh, sx, sy) : 0u;
            /* alpha of each layer in 0..255 << 16, then source-over (ambient under directional). */
            uint64_t da = ((uint64_t)dcov * rec.directional_alpha + 127u) / 255u;
            uint64_t aa = ((uint64_t)acov * rec.ambient_alpha + 127u) / 255u;
            uint64_t one = 255ULL << 16;
            uint64_t a16 = aa + da - (aa * da + (one / 2)) / one;
            if (outside < IM_ONE) a16 = (a16 * outside + (IM_ONE / 2)) / IM_ONE;
            uint32_t alpha = (uint32_t)((a16 + (1u << 15)) >> 16);
            if (alpha > 255u) alpha = 255u;
            if (alpha == 0u) continue;

            if (surface->layers) {
                im_layer_blend_pixel(surface->layers, px, py, alpha << 24, IM_ONE);
            } else {
                uint32_t dst = surface->pixels[(size_t)py * (size_t)surface->stride + (size_t)px];
                uint32_t inv_a = 255u - alpha;
                uint32_t r = (((dst >> 16) & 255u) * inv_a + 127u) / 255u;
                uint32_t g = (((dst >> 8) & 255u) * inv_a + 127u) / 255u;
                uint32_t b = ((dst & 255u) * inv_a + 127u) / 255u;
                if (surface->premul_alpha) {
                    uint32_t da_dst = (dst >> 24) & 255u;
                    uint32_t out_a = alpha + (da_dst * inv_a + 127u) / 255u;
                    if (out_a > 255u) out_a = 255u;
                    surface->pixels[(size_t)py * (size_t)surface->stride + (size_t)px] =
                        (out_a << 24) | (r << 16) | (g << 8) | b;
                } else {
                    surface->pixels[(size_t)py * (size_t)surface->stride + (size_t)px] = (r << 16) | (g << 8) | b;
                }
            }
        }
    }

    if (temp_owned) {
        alloc.free(alloc.ctx, dir_mask, plane_bytes);
        if (amb_mask) alloc.free(alloc.ctx, amb_mask, plane_bytes);
    }
    return true;
}
