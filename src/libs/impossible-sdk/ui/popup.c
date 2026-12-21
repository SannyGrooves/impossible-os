#include "popup.h"
#include "host.h"
#include "material.h"
#include "theme.h"

int32_t im_popup_scale_dip(int32_t dip, int32_t dpi) {
    if (dip <= 0) return 0;
    if (dpi <= 0) dpi = 96;
    int64_t px = ((int64_t)dip * (int64_t)dpi + 48) / 96;
    if (px < 1) px = 1;
    if (px > 0x3FFFFFFF) px = 0x3FFFFFFF;
    return (int32_t)px;
}

static bool monitor_valid(im_popup_monitor m) {
    return m.work_area.right > m.work_area.left && m.work_area.bottom > m.work_area.top;
}

static int64_t clamp_i64(int64_t v, int64_t lo, int64_t hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

int32_t im_popup_select_monitor(im_popup_rect anchor, const im_popup_monitor *monitors, int32_t monitor_count) {
    if (!monitors || monitor_count <= 0) return -1;

    int64_t ax1 = anchor.left;
    int64_t ay1 = anchor.top;
    int64_t ax2 = anchor.right >= anchor.left ? anchor.right : anchor.left;
    int64_t ay2 = anchor.bottom >= anchor.top ? anchor.bottom : anchor.top;
    int64_t cx = ax1 + (ax2 - ax1) / 2;
    int64_t cy = ay1 + (ay2 - ay1) / 2;

    /* 1. Monitor with largest positive overlap area (matching Windows MonitorFromRect); tie-break by center containment. */
    int32_t best_overlap_idx = -1;
    unsigned __int128 best_overlap_area = 0;
    bool best_has_center = false;
    for (int32_t i = 0; i < monitor_count; i++) {
        if (!monitor_valid(monitors[i])) continue;
        im_popup_rect w = monitors[i].work_area;
        int64_t ol = ax1 > w.left ? ax1 : w.left;
        int64_t ot = ay1 > w.top ? ay1 : w.top;
        int64_t or_ = ax2 < w.right ? ax2 : w.right;
        int64_t ob = ay2 < w.bottom ? ay2 : w.bottom;
        if (or_ > ol && ob > ot) {
            unsigned __int128 area = (unsigned __int128)(uint64_t)(or_ - ol) * (unsigned __int128)(uint64_t)(ob - ot);
            bool has_center = (cx >= w.left && cx < w.right && cy >= w.top && cy < w.bottom);
            if (area > best_overlap_area || (area == best_overlap_area && has_center && !best_has_center)) {
                best_overlap_area = area;
                best_overlap_idx = i;
                best_has_center = has_center;
            }
        }
    }
    if (best_overlap_idx >= 0) return best_overlap_idx;

    /* 2. Monitor containing anchor center (covers degenerate 0-area point anchors). */
    for (int32_t i = 0; i < monitor_count; i++) {
        if (!monitor_valid(monitors[i])) continue;
        im_popup_rect w = monitors[i].work_area;
        if (cx >= w.left && cx < w.right && cy >= w.top && cy < w.bottom) {
            return i;
        }
    }

    /* 3. Nearest monitor work area by squared distance to anchor center (overflow-safe unsigned 128-bit). */
    int32_t best_dist_idx = -1;
    unsigned __int128 best_dist2 = 0;
    for (int32_t i = 0; i < monitor_count; i++) {
        if (!monitor_valid(monitors[i])) continue;
        im_popup_rect w = monitors[i].work_area;
        int64_t nx = clamp_i64(cx, w.left, (int64_t)w.right - 1);
        int64_t ny = clamp_i64(cy, w.top, (int64_t)w.bottom - 1);
        int64_t dx = cx - nx;
        int64_t dy = cy - ny;
        unsigned __int128 adx = (unsigned __int128)(dx < 0 ? -dx : dx);
        unsigned __int128 ady = (unsigned __int128)(dy < 0 ? -dy : dy);
        unsigned __int128 d2 = adx * adx + ady * ady;
        if (best_dist_idx < 0 || d2 < best_dist2) {
            best_dist2 = d2;
            best_dist_idx = i;
        }
    }
    return best_dist_idx;
}

bool im_popup_place(im_popup_rect anchor, int32_t width_dip, int32_t height_dip,
                    im_popup_placement preferred,
                    const im_popup_monitor *monitors, int32_t monitor_count,
                    im_popup_rect *out_rect, int32_t *out_dpi) {
    if (width_dip <= 0 || height_dip <= 0 || !monitors || monitor_count <= 0 || !out_rect) {
        return false;
    }
    int32_t mi = im_popup_select_monitor(anchor, monitors, monitor_count);
    if (mi < 0) return false;

    im_popup_rect work = monitors[mi].work_area;
    int32_t dpi = monitors[mi].dpi > 0 ? monitors[mi].dpi : 96;
    int64_t work_w = (int64_t)work.right - (int64_t)work.left;
    int64_t work_h = (int64_t)work.bottom - (int64_t)work.top;
    if (work_w <= 0 || work_h <= 0) return false;

    int64_t w = im_popup_scale_dip(width_dip, dpi);
    int64_t h = im_popup_scale_dip(height_dip, dpi);
    if (w > work_w) w = work_w;
    if (h > work_h) h = work_h;

    int64_t x = anchor.left;
    int64_t y = anchor.bottom;

    switch (preferred) {
    case IM_POPUP_BELOW:
        x = anchor.left;
        y = anchor.bottom;
        if (y + h > work.bottom && (int64_t)anchor.top - h >= work.top) {
            y = (int64_t)anchor.top - h;
        }
        break;
    case IM_POPUP_ABOVE:
        x = anchor.left;
        y = (int64_t)anchor.top - h;
        if (y < work.top && (int64_t)anchor.bottom + h <= work.bottom) {
            y = anchor.bottom;
        }
        break;
    case IM_POPUP_RIGHT:
        x = anchor.right;
        y = anchor.top;
        if (x + w > work.right && (int64_t)anchor.left - w >= work.left) {
            x = (int64_t)anchor.left - w;
        }
        break;
    case IM_POPUP_LEFT:
        x = (int64_t)anchor.left - w;
        y = anchor.top;
        if (x < work.left && (int64_t)anchor.right + w <= work.right) {
            x = anchor.right;
        }
        break;
    case IM_POPUP_AT_POINT:
    default:
        x = anchor.left;
        y = anchor.top;
        if (x + w > work.right && (int64_t)anchor.left - w >= work.left) {
            x = (int64_t)anchor.left - w;
        }
        if (y + h > work.bottom && (int64_t)anchor.top - h >= work.top) {
            y = (int64_t)anchor.top - h;
        }
        break;
    }

    /* Guarantee the pop-up is wholly inside the destination monitor work area. */
    if (x + w > work.right) x = (int64_t)work.right - w;
    if (x < work.left) x = work.left;
    if (y + h > work.bottom) y = (int64_t)work.bottom - h;
    if (y < work.top) y = work.top;

    out_rect->left = (int32_t)x;
    out_rect->top = (int32_t)y;
    out_rect->right = (int32_t)(x + w);
    out_rect->bottom = (int32_t)(y + h);
    if (out_dpi) *out_dpi = dpi;
    return true;
}

static void popup_memzero(void *p, size_t n) {
    unsigned char *b = (unsigned char *)p;
    for (size_t i = 0u; i < n; i++) b[i] = 0u;
}

static bool rect_contains_pt(im_rect r, im_fixed x, im_fixed y) {
    return x >= r.left && x < r.right && y >= r.top && y < r.bottom;
}

static int32_t popup_find_index(const im_popup_manager *mgr, im_popup_id id) {
    if (!mgr || id == IM_POPUP_NONE) return -1;
    for (uint32_t i = 0u; i < mgr->count; i++) {
        if (mgr->stack[i].open && mgr->stack[i].id == id) return (int32_t)i;
    }
    return -1;
}

static im_peer_result popup_peer_window_close(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx) {
    (void)tree;
    im_popup_manager *mgr = (im_popup_manager *)ctx;
    if (!mgr) return IM_PEER_ERR_INVALID;
    for (uint32_t i = 0u; i < mgr->count; i++) {
        if (mgr->stack[i].open && mgr->stack[i].peer_id == peer) {
            im_popup_desc *desc=&mgr->stack[i].desc;
            if (desc->request_close)
                return desc->request_close(desc->user_ctx) ? IM_PEER_OK : IM_PEER_ERR_DISABLED;
            (void)im_popup_mgr_close(mgr, mgr->stack[i].id, IM_POPUP_CLOSE_AUTOMATION);
            return IM_PEER_OK;
        }
    }
    return IM_PEER_ERR_REMOVED;
}

static im_peer_result popup_peer_window_get(im_peer_tree *tree, im_peer_id peer, IM_CONTEXT void *ctx,
                                            im_peer_window_info *out_info) {
    (void)tree;
    im_popup_manager *mgr = (im_popup_manager *)ctx;
    if (!mgr || !out_info) return IM_PEER_ERR_INVALID;
    popup_memzero(out_info, sizeof(*out_info));
    for (uint32_t i = 0u; i < mgr->count; i++) {
        if (mgr->stack[i].open && mgr->stack[i].peer_id == peer) {
            out_info->is_modal = mgr->stack[i].desc.modal;
            out_info->is_topmost = (i + 1u == mgr->count);
            out_info->can_maximize = false;
            out_info->can_minimize = false;
            return IM_PEER_OK;
        }
    }
    return IM_PEER_ERR_REMOVED;
}

static const im_peer_pattern_ops g_popup_window_ops = {
    .window_close = popup_peer_window_close,
    .window_get = popup_peer_window_get
};

void im_popup_manager_init(im_popup_manager *mgr, im_allocator alloc, size_t shadow_cache_bytes,
                           im_peer_tree *peer_tree, im_peer_id peer_parent) {
    if (!mgr) return;
    popup_memzero(mgr, sizeof(*mgr));
    mgr->next_id = 1u;
    mgr->peer_tree = peer_tree;
    mgr->peer_parent = peer_parent;
    if (alloc.alloc && alloc.free) {
        im_shadow_cache_init(&mgr->shadow_cache, alloc, shadow_cache_bytes);
        mgr->shadow_cache_ready = true;
    }
}

void im_popup_manager_destroy(im_popup_manager *mgr) {
    if (!mgr) return;
    mgr->destroying = true;
    /* Snapshot open IDs so a reentrant on_closed callback cannot open replacements during teardown. */
    im_popup_id snap[IM_POPUP_MAX_OPEN];
    uint32_t n = mgr->count;
    if (n > IM_POPUP_MAX_OPEN) n = IM_POPUP_MAX_OPEN;
    for (uint32_t i = 0u; i < n; i++) snap[i] = mgr->stack[i].id;
    for (int32_t i = (int32_t)n - 1; i >= 0; i--) {
        (void)im_popup_mgr_close(mgr, snap[i], IM_POPUP_CLOSE_PROGRAMMATIC);
    }
    if (mgr->shadow_cache_ready) {
        im_shadow_cache_destroy(&mgr->shadow_cache);
        mgr->shadow_cache_ready = false;
    }
}

void im_popup_mgr_set_host(im_popup_manager *mgr, const struct im_host *host) {
    if (mgr) mgr->host = host;
}

static void popup_paint_entry(im_popup_manager *mgr, const im_popup_entry *e, im_surface *surface,
                              im_rect owner_bounds, im_rect eff_dip, bool host_trans, uint32_t now_ms) {
    im_fixed dpi = (surface->scale > 0) ? surface->scale : IM_ONE;
    im_fixed prog = im_popup_open_progress(mgr, e->id, now_ms);
    uint32_t alpha_scale = (uint32_t)(((int64_t)prog * 255 + (IM_ONE / 2)) >> 16);
    if (alpha_scale > 255u) alpha_scale = 255u;

    im_rect ob_px = {
        (im_fixed)(((int64_t)owner_bounds.left * (int64_t)dpi) >> 16),
        (im_fixed)(((int64_t)owner_bounds.top * (int64_t)dpi) >> 16),
        (im_fixed)(((int64_t)owner_bounds.right * (int64_t)dpi) >> 16),
        (im_fixed)(((int64_t)owner_bounds.bottom * (int64_t)dpi) >> 16)
    };
    if (e->desc.draw_overlay && e->host_popup_handle == 0u) {
        uint32_t ov_base = im_brush_over(&surface->palette, IM_BRUSH_SmokeFillColorDefault, 0, IM_ONE, IM_ONE);
        uint32_t ov_a = (((ov_base >> 24) & 255u) * alpha_scale + 127u) / 255u;
        uint32_t ov_col = (ov_a << 24) | (ov_base & 0x00FFFFFFu);
        im_radii zr = {0, 0, 0, 0};
        im_fill_argb(surface, ob_px, zr, ov_col);
    }

    if (eff_dip.right <= eff_dip.left || eff_dip.bottom <= eff_dip.top) return;
    int64_t slide_y = ((int64_t)(IM_ONE - prog) * (int64_t)(8 * IM_ONE) + (IM_ONE / 2)) >> 16;
    im_rect r = {
        (im_fixed)(((int64_t)eff_dip.left * (int64_t)dpi) >> 16),
        (im_fixed)((((int64_t)eff_dip.top - slide_y) * (int64_t)dpi) >> 16),
        (im_fixed)(((int64_t)eff_dip.right * (int64_t)dpi) >> 16),
        (im_fixed)((((int64_t)eff_dip.bottom - slide_y) * (int64_t)dpi) >> 16)
    };
    im_fixed rad_dip = e->desc.corner_radius > 0 ? e->desc.corner_radius : (8 * IM_ONE);
    im_fixed rad = (im_fixed)(((int64_t)rad_dip * (int64_t)dpi) >> 16);
    im_radii rr = {rad, rad, rad, rad};
    im_fixed elev = e->desc.elevation_z > 0 ? e->desc.elevation_z : (32 * IM_ONE);

    im_shadow_cache *sc = mgr->shadow_cache_ready ? &mgr->shadow_cache : NULL;
    (void)im_shadow_draw(surface, sc, r, rr, elev);

    if (e->desc.use_acrylic && alpha_scale == 255u) {
        (void)im_material_draw(surface, NULL, r, rr, IM_MATERIAL_ACRYLIC_IN_APP, NULL, &surface->palette, host_trans, host_trans);
    } else {
        uint32_t fill_base = im_brush_over(&surface->palette,
                                           (e->desc.use_acrylic && host_trans) ? IM_BRUSH_AcrylicInAppFillColorDefaultBrush
                                                                               : IM_BRUSH_SolidBackgroundFillColorBase,
                                           0, IM_ONE, IM_ONE);
        uint32_t fa = (((fill_base >> 24) & 255u) * alpha_scale + 127u) / 255u;
        im_fill_argb(surface, r, rr, (fa << 24) | (fill_base & 0x00FFFFFFu));
    }

    uint32_t stroke_base = im_brush_over(&surface->palette, IM_BRUSH_SurfaceStrokeColorFlyout, 0, IM_ONE, IM_ONE);
    uint32_t sa = (((stroke_base >> 24) & 255u) * alpha_scale + 127u) / 255u;
    im_stroke_argb(surface, r, rr, dpi, (sa << 24) | (stroke_base & 0x00FFFFFFu));

    if (e->desc.paint_content) {
        e->desc.paint_content(surface, r, prog, e->desc.user_ctx);
    }
}

static void popup_host_on_paint(im_host_popup_handle handle, IM_CONTEXT void *user, im_surface *surface) {
    im_popup_manager *mgr = (im_popup_manager *)user;
    if (!mgr || !surface || !surface->pixels || handle == 0u) return;
    uint32_t now_ms = mgr->host ? im_host_now_ms(mgr->host) : 0u;
    bool host_trans = true;
    if (mgr->host) {
        bool t = true;
        if (im_host_transparency_enabled(mgr->host, &t) == IM_HOST_OK) host_trans = t;
    }
    for (uint32_t i = 0u; i < mgr->count; i++) {
        im_popup_entry *e = &mgr->stack[i];
        if (!e->open || e->host_popup_handle != (uint64_t)handle) continue;
        e->host_scale = (surface->scale > 0) ? surface->scale : IM_ONE;
        /* Native host pop-ups have no per-popup animation tick timer; paint at settled IM_ONE progress
           so an idle native pop-up can never stall partially transparent. */
        im_fixed w_dip = e->desc.bounds.right - e->desc.bounds.left;
        im_fixed h_dip = e->desc.bounds.bottom - e->desc.bounds.top;
        im_rect local = {0, 0, w_dip, h_dip};
        popup_paint_entry(mgr, e, surface, local, local, host_trans, e->opened_ms + IM_POPUP_OPEN_DURATION_MS);
        (void)now_ms;
        break;
    }
}

static bool popup_host_on_event(im_host_popup_handle handle, IM_CONTEXT void *user, const im_input_event *event) {
    im_popup_manager *mgr = (im_popup_manager *)user;
    if (!mgr || !event || handle == 0u) return false;
    if (event->kind == IM_INPUT_KEY_DOWN) {
        return im_popup_handle_key_down(mgr, event->key);
    }
    if (event->kind == IM_INPUT_POINTER_DOWN) {
        /* Translate window-local device coordinates into owner-relative DIPs for the target pop-up. */
        im_fixed px = event->dev_x;
        im_fixed py = event->dev_y;
        for (uint32_t i = 0u; i < mgr->count; i++) {
            if (mgr->stack[i].open && mgr->stack[i].host_popup_handle == (uint64_t)handle) {
                im_fixed scale = (event->new_scale > 0)
                                     ? event->new_scale
                                     : (mgr->stack[i].host_scale > 0 ? mgr->stack[i].host_scale : IM_ONE);
                im_fixed local_x = (im_fixed)(((int64_t)event->dev_x * (int64_t)IM_ONE) / (int64_t)scale);
                im_fixed local_y = (im_fixed)(((int64_t)event->dev_y * (int64_t)IM_ONE) / (int64_t)scale);
                px = mgr->stack[i].desc.bounds.left + local_x;
                py = mgr->stack[i].desc.bounds.top + local_y;
                break;
            }
        }
        bool swallow = false;
        (void)im_popup_handle_pointer_down(mgr, px, py, &swallow);
        return swallow;
    }
    if (event->kind == IM_INPUT_POINTER_WHEEL) {
        return im_popup_handle_scroll(mgr) > 0u;
    }
    if (event->kind == IM_INPUT_FOCUS_LOST) {
        return im_popup_handle_focus_loss(mgr) > 0u;
    }
    return false;
}

static void popup_host_on_dismiss(IM_CONTEXT void *user, im_host_popup_handle handle) {
    im_popup_manager *mgr = (im_popup_manager *)user;
    (void)im_popup_mgr_on_host_closed(mgr, (uint64_t)handle, IM_POPUP_CLOSE_FOCUS_LOSS);
}

bool im_popup_mgr_on_host_closed(im_popup_manager *mgr, uint64_t host_popup_handle, im_popup_close_reason reason) {
    if (!mgr || host_popup_handle == 0u) return false;
    for (uint32_t i = 0u; i < mgr->count; i++) {
        if (mgr->stack[i].open && mgr->stack[i].host_popup_handle == host_popup_handle) {
            mgr->stack[i].host_popup_handle = 0u; /* already closed by host */
            return im_popup_mgr_close(mgr, mgr->stack[i].id, reason);
        }
    }
    return false;
}

bool im_popup_mgr_open(im_popup_manager *mgr, const im_popup_desc *desc, uint32_t now_ms, im_popup_id *out_id) {
    if (!mgr || !desc || mgr->destroying || mgr->count >= IM_POPUP_MAX_OPEN) return false;
    if (desc->bounds.right <= desc->bounds.left || desc->bounds.bottom <= desc->bounds.top) return false;
    if (desc->parent_popup != IM_POPUP_NONE && popup_find_index(mgr, desc->parent_popup) < 0) return false;

    im_popup_id id = mgr->next_id++;
    if (id == IM_POPUP_NONE) id = mgr->next_id++;

    /* Reserve slot and increment count BEFORE any host or peer callback so synchronous reentrancy cannot overwrite it. */
    uint32_t slot = mgr->count++;
    im_popup_entry *e = &mgr->stack[slot];
    popup_memzero(e, sizeof(*e));
    e->open = true;
    e->id = id;
    e->desc = *desc;
    e->opened_ms = now_ms;
    if (desc->host_mode == IM_POPUP_HOST_OWN_WINDOW && mgr->host) {
        im_host_popup_desc hdesc;
        popup_memzero(&hdesc, sizeof(hdesc));
        /* Pass zero-height anchor at (bounds.left, bounds.top) so IM_POPUP_BELOW places the native window
           at desc->bounds rather than shifting it down a second time below desc->bounds.bottom. */
        hdesc.anchor_dip = (im_rect){desc->bounds.left, desc->bounds.top, desc->bounds.left, desc->bounds.top};
        int64_t hw64 = ((int64_t)desc->bounds.right - (int64_t)desc->bounds.left) >> 16;
        int64_t hh64 = ((int64_t)desc->bounds.bottom - (int64_t)desc->bounds.top) >> 16;
        hdesc.width_dip = (hw64 > 0 && hw64 <= 0x7FFFFFFF) ? (int32_t)hw64 : 1;
        hdesc.height_dip = (hh64 > 0 && hh64 <= 0x7FFFFFFF) ? (int32_t)hh64 : 1;
        hdesc.placement = IM_POPUP_BELOW;
        hdesc.user = mgr;
        hdesc.paint = popup_host_on_paint;
        hdesc.event = popup_host_on_event;
        hdesc.on_dismiss = popup_host_on_dismiss;
        im_host_popup_handle hpid = 0u;
        if (im_host_popup_open(mgr->host, &hdesc, &hpid) != IM_HOST_OK || hpid == 0u) {
            int32_t cur = popup_find_index(mgr, id);
            if (cur >= 0) {
                for (uint32_t k = (uint32_t)cur; k + 1u < mgr->count; k++) mgr->stack[k] = mgr->stack[k + 1u];
                mgr->count--;
                popup_memzero(&mgr->stack[mgr->count], sizeof(im_popup_entry));
            }
            return false;
        }
        int32_t cur = popup_find_index(mgr, id);
        if (cur >= 0) mgr->stack[cur].host_popup_handle = (uint64_t)hpid;
    }
    if (mgr->peer_tree) {
        im_peer_id prev_focus = desc->return_focus_peer && im_peer_is_alive(mgr->peer_tree,desc->return_focus_peer)
                                ? desc->return_focus_peer : mgr->peer_tree->focused_peer;
        int32_t cur = popup_find_index(mgr, id);
        if (cur >= 0) mgr->stack[cur].prev_focus_peer = prev_focus;
        im_peer_desc pd;
        popup_memzero(&pd, sizeof(pd));
        pd.role = IM_ROLE_WINDOW;
        pd.state_flags = IM_PEER_STATE_CONTROL_ELEMENT | IM_PEER_STATE_CONTENT_ELEMENT |
                         IM_PEER_STATE_ENABLED | IM_PEER_STATE_KEYBOARD_FOCUSABLE |
                         (desc->modal ? IM_PEER_STATE_MODAL : 0u);
        pd.bounds = desc->bounds;
        pd.class_name = "Popup";
        pd.explicit_name = desc->title_utf8;
        pd.pattern_mask = IM_PAT_WINDOW;
        pd.pattern_ops = &g_popup_window_ops;
        pd.pattern_ctx = mgr;
        im_peer_id pid = IM_PEER_NONE;
        if (im_peer_create(mgr->peer_tree, mgr->peer_parent, &pd, &pid) != IM_PEER_OK) {
            cur = popup_find_index(mgr, id);
            if (cur >= 0) {
                uint64_t hh = mgr->stack[cur].host_popup_handle;
                for (uint32_t k = (uint32_t)cur; k + 1u < mgr->count; k++) mgr->stack[k] = mgr->stack[k + 1u];
                mgr->count--;
                popup_memzero(&mgr->stack[mgr->count], sizeof(im_popup_entry));
                if (hh != 0u && mgr->host) (void)im_host_popup_close(mgr->host, (im_host_popup_handle)hh);
            }
            return false;
        }
        cur = popup_find_index(mgr, id);
        if (cur >= 0) mgr->stack[cur].peer_id = pid;
        if (desc->move_focus_in) {
            im_peer_id target = (desc->initial_focus_peer != IM_PEER_NONE &&
                                 im_peer_is_alive(mgr->peer_tree, desc->initial_focus_peer))
                                    ? desc->initial_focus_peer
                                    : pid;
            if (im_peer_set_focus(mgr->peer_tree, target) != IM_PEER_OK && target != pid) {
                (void)im_peer_set_focus(mgr->peer_tree, pid);
            }
        }
    }
    if (out_id) *out_id = id;
    return true;
}

static bool popup_is_descendant(const im_popup_manager *mgr, im_popup_id candidate, im_popup_id ancestor) {
    im_popup_id cur = candidate;
    for (uint32_t hops = 0u; hops < IM_POPUP_MAX_OPEN && cur != IM_POPUP_NONE; hops++) {
        int32_t idx = popup_find_index(mgr, cur);
        if (idx < 0) return false;
        im_popup_id p = mgr->stack[idx].desc.parent_popup;
        if (p == ancestor) return true;
        cur = p;
    }
    return false;
}

bool im_popup_mgr_close(im_popup_manager *mgr, im_popup_id id, im_popup_close_reason reason) {
    int32_t idx = popup_find_index(mgr, id);
    if (idx < 0) return false;
    /* Close only descendants of id (LIFO), leaving unrelated sibling pop-ups open. */
    im_popup_id desc_ids[IM_POPUP_MAX_OPEN];
    uint32_t desc_n = 0u;
    for (int32_t i = (int32_t)mgr->count - 1; i >= 0; i--) {
        if (mgr->stack[i].id != id && popup_is_descendant(mgr, mgr->stack[i].id, id)) {
            desc_ids[desc_n++] = mgr->stack[i].id;
        }
    }
    for (uint32_t d = 0u; d < desc_n; d++) {
        (void)im_popup_mgr_close(mgr, desc_ids[d], IM_POPUP_CLOSE_PARENT_CLOSED);
    }
    idx = popup_find_index(mgr, id);
    if (idx < 0) return true;
    im_popup_entry closing = mgr->stack[idx];
    for (uint32_t k = (uint32_t)idx; k + 1u < mgr->count; k++) {
        mgr->stack[k] = mgr->stack[k + 1u];
    }
    mgr->count--;
    popup_memzero(&mgr->stack[mgr->count], sizeof(im_popup_entry));

    if (closing.host_popup_handle != 0u && mgr->host) {
        (void)im_host_popup_close(mgr->host, (im_host_popup_handle)closing.host_popup_handle);
    }

    /* Only restore saved focus if closing was the topmost focus-taking popup; never steal focus from a foreground sibling. */
    bool has_higher_focus_popup = false;
    for (uint32_t k = (uint32_t)idx; k < mgr->count; k++) {
        if (mgr->stack[k].open && mgr->stack[k].desc.move_focus_in) {
            has_higher_focus_popup = true;
            break;
        }
    }
    if (mgr->peer_tree) {
        if (closing.peer_id != IM_PEER_NONE && im_peer_is_alive(mgr->peer_tree, closing.peer_id)) {
            (void)im_peer_remove(mgr->peer_tree, closing.peer_id);
        }
        if (closing.desc.move_focus_in && !has_higher_focus_popup) {
            if (closing.prev_focus_peer != IM_PEER_NONE && im_peer_is_alive(mgr->peer_tree, closing.prev_focus_peer)) {
                (void)im_peer_set_focus(mgr->peer_tree, closing.prev_focus_peer);
            } else {
                im_peer_id fallback=closing.desc.fallback_focus_peer;
                (void)im_peer_set_focus(mgr->peer_tree, im_peer_is_alive(mgr->peer_tree,fallback) ? fallback : IM_PEER_NONE);
            }
        }
    }
    if (closing.desc.on_closed) {
        closing.desc.on_closed(closing.id, reason, closing.desc.user_ctx);
    }
    return true;
}

bool im_popup_mgr_is_open(const im_popup_manager *mgr, im_popup_id id) {
    return popup_find_index(mgr, id) >= 0;
}

bool im_popup_mgr_set_overlay_bounds(im_popup_manager *mgr, im_popup_id id, im_rect bounds) {
    int32_t idx = popup_find_index(mgr, id);
    if (idx < 0 || bounds.right <= bounds.left || bounds.bottom <= bounds.top) return false;
    im_popup_entry *entry = &mgr->stack[idx];
    if (entry->desc.host_mode != IM_POPUP_HOST_OVER_PAGE) return false;
    entry->desc.bounds = bounds;
    if (entry->peer_id != IM_PEER_NONE && im_peer_set_bounds(mgr->peer_tree, entry->peer_id, bounds) != IM_PEER_OK)
        return false;
    return im_popup_mgr_is_open(mgr, id);
}

bool im_popup_effective_bounds(const im_popup_manager *mgr, im_popup_id id, im_rect owner_bounds, im_rect *out_bounds) {
    if (!out_bounds) return false;
    int32_t idx = popup_find_index(mgr, id);
    if (idx < 0) return false;
    im_rect b = mgr->stack[idx].desc.bounds;
    if (mgr->stack[idx].desc.host_mode == IM_POPUP_HOST_OWN_WINDOW) {
        *out_bounds = b;
        return true;
    }
    /* Over-page mode clips to owner_bounds. */
    if (b.left < owner_bounds.left) b.left = owner_bounds.left;
    if (b.top < owner_bounds.top) b.top = owner_bounds.top;
    if (b.right > owner_bounds.right) b.right = owner_bounds.right;
    if (b.bottom > owner_bounds.bottom) b.bottom = owner_bounds.bottom;
    *out_bounds = b;
    return true;
}

im_fixed im_popup_open_progress(const im_popup_manager *mgr, im_popup_id id, uint32_t now_ms) {
    int32_t idx = popup_find_index(mgr, id);
    if (idx < 0) return 0;
    if (mgr->reduced_motion || mgr->stack[idx].desc.reduced_motion) return IM_ONE;
    uint32_t dt = now_ms - mgr->stack[idx].opened_ms;
    if (dt > 0x7FFFFFFFu) dt = 0u;
    if (dt >= IM_POPUP_OPEN_DURATION_MS) return IM_ONE;
    /* Cubic ease-out 1 - (1 - t)^3 in 16.16 fixed point (zero floating point). */
    int64_t t = ((int64_t)dt * (int64_t)IM_ONE) / (int64_t)IM_POPUP_OPEN_DURATION_MS;
    int64_t inv = (int64_t)IM_ONE - t;
    int64_t inv2 = (inv * inv + (IM_ONE / 2)) >> 16;
    int64_t inv3 = (inv2 * inv + (IM_ONE / 2)) >> 16;
    int64_t out = (int64_t)IM_ONE - inv3;
    if (out < 0) out = 0;
    if (out > IM_ONE) out = IM_ONE;
    return (im_fixed)out;
}

bool im_popup_handle_pointer_down(im_popup_manager *mgr, im_fixed x, im_fixed y, bool *out_swallow_press) {
    if (out_swallow_press) *out_swallow_press = false;
    if (!mgr || mgr->count == 0u) return false;
    /* Find top-most open pop-up containing (x, y). */
    int32_t hit = -1;
    for (int32_t i = (int32_t)mgr->count - 1; i >= 0; i--) {
        if (rect_contains_pt(mgr->stack[i].desc.bounds, x, y)) {
            hit = i;
            break;
        }
    }
    if (hit == (int32_t)mgr->count - 1) return false;

    im_popup_id to_close[IM_POPUP_MAX_OPEN];
    uint32_t close_n = 0u;
    bool swallow = false;
    for (int32_t i = (int32_t)mgr->count - 1; i > hit; i--) {
        if (mgr->stack[i].desc.light_dismiss == IM_LIGHT_DISMISS_NONE) break;
        if (mgr->stack[i].desc.light_dismiss == IM_LIGHT_DISMISS_SWALLOW) swallow = true;
        to_close[close_n++] = mgr->stack[i].id;
    }
    for (uint32_t i = 0u; i < close_n; i++) {
        (void)im_popup_mgr_close(mgr, to_close[i], IM_POPUP_CLOSE_OUTSIDE_PRESS);
    }
    if (out_swallow_press) *out_swallow_press = swallow;
    return close_n > 0u;
}

bool im_popup_handle_key_down(im_popup_manager *mgr, int32_t vk) {
    if (!mgr || mgr->count == 0u) return false;
    const im_popup_entry *top = &mgr->stack[mgr->count - 1u];
    if (vk == 0x1B /* VK_ESCAPE */ && top->desc.dismiss_on_escape) {
        (void)im_popup_mgr_close(mgr, top->id, IM_POPUP_CLOSE_ESCAPE);
        return true;
    }
    if (vk == 0x09 /* VK_TAB */ && top->desc.trap_focus) {
        return true;
    }
    return false;
}

uint32_t im_popup_handle_focus_loss(im_popup_manager *mgr) {
    if (!mgr) return 0u;
    im_popup_id to_close[IM_POPUP_MAX_OPEN];
    uint32_t close_n = 0u;
    for (int32_t i = (int32_t)mgr->count - 1; i >= 0; i--) {
        if (!mgr->stack[i].desc.dismiss_on_focus_loss) break;
        to_close[close_n++] = mgr->stack[i].id;
    }
    uint32_t closed = 0u;
    for (uint32_t i = 0u; i < close_n; i++) {
        if (im_popup_mgr_close(mgr, to_close[i], IM_POPUP_CLOSE_FOCUS_LOSS)) closed++;
    }
    return closed;
}

uint32_t im_popup_handle_scroll(im_popup_manager *mgr) {
    if (!mgr) return 0u;
    im_popup_id to_close[IM_POPUP_MAX_OPEN];
    uint32_t close_n = 0u;
    for (int32_t i = (int32_t)mgr->count - 1; i >= 0; i--) {
        if (!mgr->stack[i].desc.dismiss_on_scroll) break;
        to_close[close_n++] = mgr->stack[i].id;
    }
    uint32_t closed = 0u;
    for (uint32_t i = 0u; i < close_n; i++) {
        if (im_popup_mgr_close(mgr, to_close[i], IM_POPUP_CLOSE_SCROLL)) closed++;
    }
    return closed;
}

bool im_popup_manager_paint(im_popup_manager *mgr, im_surface *surface, im_rect owner_bounds, uint32_t now_ms) {
    if (!mgr || !surface || !surface->pixels) return false;
    im_fixed dpi = (surface->scale > 0) ? surface->scale : IM_ONE;
    bool host_trans = true;
    if (mgr->host) {
        bool t = true;
        if (im_host_transparency_enabled(mgr->host, &t) == IM_HOST_OK) host_trans = t;
    }
    for (uint32_t i = 0u; i < mgr->count; i++) {
        const im_popup_entry *e = &mgr->stack[i];
        if (!e->open) continue;
        if (e->host_popup_handle != 0u) {
            /* Hosted pop-up paints its own content in its native window, but still dims the owner page when draw_overlay is true. */
            if (e->desc.draw_overlay) {
                im_fixed prog = im_popup_open_progress(mgr, e->id, now_ms);
                uint32_t alpha_scale = (uint32_t)(((int64_t)prog * 255 + (IM_ONE / 2)) >> 16);
                if (alpha_scale > 255u) alpha_scale = 255u;
                im_rect ob_px = {
                    (im_fixed)(((int64_t)owner_bounds.left * (int64_t)dpi) >> 16),
                    (im_fixed)(((int64_t)owner_bounds.top * (int64_t)dpi) >> 16),
                    (im_fixed)(((int64_t)owner_bounds.right * (int64_t)dpi) >> 16),
                    (im_fixed)(((int64_t)owner_bounds.bottom * (int64_t)dpi) >> 16)
                };
                uint32_t ov_base = im_brush_over(&surface->palette, IM_BRUSH_SmokeFillColorDefault, 0, IM_ONE, IM_ONE);
                uint32_t ov_a = (((ov_base >> 24) & 255u) * alpha_scale + 127u) / 255u;
                im_fill_argb(surface, ob_px, (im_radii){0, 0, 0, 0}, (ov_a << 24) | (ov_base & 0x00FFFFFFu));
            }
            continue;
        }
        im_rect eff_dip = e->desc.bounds;
        (void)im_popup_effective_bounds(mgr, e->id, owner_bounds, &eff_dip);
        popup_paint_entry(mgr, e, surface, owner_bounds, eff_dip, host_trans, now_ms);
    }
    return true;
}
