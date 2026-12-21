/* Impossible UI: shared node-to-device transform mapping and pointer hit-testing. Portable. */
#include "input.h"
#include "accelerator.h"
#include "access_key.h"
#include "path.h"
#include "resources.h"

static bool apply_origin_transform(const im_node *node, const im_transform *tr,
                                   im_fixed origin_x, im_fixed origin_y, im_transform *out) {
    int64_t w = (int64_t)node->absolute_rect.right - node->absolute_rect.left;
    int64_t h = (int64_t)node->absolute_rect.bottom - node->absolute_rect.top;
    im_fixed ox = (im_fixed)(((int64_t)w * (int64_t)origin_x + (IM_ONE / 2)) >> 16);
    im_fixed oy = (im_fixed)(((int64_t)h * (int64_t)origin_y + (IM_ONE / 2)) >> 16);
    im_transform to_orig = im_transform_translate(-ox, -oy);
    im_transform from_orig = im_transform_translate(ox, oy);
    im_transform tmp;
    if (!im_transform_multiply(&to_orig, tr, &tmp)) return false;
    return im_transform_multiply(&tmp, &from_orig, out);
}

static bool node_local_render_transform(const im_node *node, im_transform *out) {
    if (!node || !out) return false;
    im_transform acc = im_transform_identity();
    if (node->has_render_transform) {
        if (!apply_origin_transform(node, &node->render_transform,
                                    node->render_transform_origin_x, node->render_transform_origin_y, &acc)) {
            return false;
        }
    }
    if (node->has_transition_transform) {
        im_transform ttr;
        if (!apply_origin_transform(node, &node->transition_transform,
                                    node->transition_origin_x, node->transition_origin_y, &ttr)) {
            return false;
        }
        im_transform comb;
        if (!im_transform_multiply(&acc, &ttr, &comb)) return false;
        acc = comb;
    }
    *out = acc;
    return true;
}

static bool node_logical_transform(const im_node *node, im_transform *out) {
    if (!node || !out) return false;
    for (const im_node *cur = node; cur != NULL; cur = cur->parent) {
        if (cur->visibility == IM_VIS_COLLAPSED) return false;
    }

    /* Start at node-local coordinates (0, 0) -> apply node's render_transform around node origin ->
       translate to root-space absolute_rect -> for each ancestor (child-to-root), apply ancestor's
       render_transform around that ancestor's origin in root coordinates. */
    im_transform acc;
    if (!node_local_render_transform(node, &acc)) return false;
    im_transform to_root = im_transform_translate(node->absolute_rect.left, node->absolute_rect.top);
    im_transform tmp;
    if (!im_transform_multiply(&acc, &to_root, &tmp)) return false;
    acc = tmp;

    for (const im_node *anc = node->parent; anc != NULL; anc = anc->parent) {
        if (anc->has_viewbox_transform) {
            /* Viewbox scales its child subtree around the Viewbox's own top-left corner,
               independently of both the child's and the Viewbox's RenderTransform. */
            im_transform vt1 = im_transform_translate(-anc->absolute_rect.left, -anc->absolute_rect.top);
            im_transform vt2 = im_transform_translate(anc->absolute_rect.left, anc->absolute_rect.top);
            im_transform vm1, vm2;
            if (!im_transform_multiply(&acc, &vt1, &vm1)) return false;
            if (!im_transform_multiply(&vm1, &anc->viewbox_transform, &vm2)) return false;
            if (!im_transform_multiply(&vm2, &vt2, &acc)) return false;
        }
        if (anc->has_render_transform) {
            int64_t aw = (int64_t)anc->absolute_rect.right - anc->absolute_rect.left;
            int64_t ah = (int64_t)anc->absolute_rect.bottom - anc->absolute_rect.top;
            int64_t aox = (int64_t)anc->absolute_rect.left + (((int64_t)aw * (int64_t)anc->render_transform_origin_x + (IM_ONE / 2)) >> 16);
            int64_t aoy = (int64_t)anc->absolute_rect.top + (((int64_t)ah * (int64_t)anc->render_transform_origin_y + (IM_ONE / 2)) >> 16);
            if (aox <= INT32_MIN || aox > INT32_MAX || aoy <= INT32_MIN || aoy > INT32_MAX) return false;
            im_transform t1 = im_transform_translate(-(im_fixed)aox, -(im_fixed)aoy);
            im_transform t2 = im_transform_translate((im_fixed)aox, (im_fixed)aoy);
            im_transform m1, m2;
            if (!im_transform_multiply(&acc, &t1, &m1)) return false;
            if (!im_transform_multiply(&m1, &anc->render_transform, &m2)) return false;
            if (!im_transform_multiply(&m2, &t2, &acc)) return false;
        }
        if (anc->has_transition_transform) {
            int64_t aw = (int64_t)anc->absolute_rect.right - anc->absolute_rect.left;
            int64_t ah = (int64_t)anc->absolute_rect.bottom - anc->absolute_rect.top;
            int64_t aox = (int64_t)anc->absolute_rect.left + (((int64_t)aw * (int64_t)anc->transition_origin_x + (IM_ONE / 2)) >> 16);
            int64_t aoy = (int64_t)anc->absolute_rect.top + (((int64_t)ah * (int64_t)anc->transition_origin_y + (IM_ONE / 2)) >> 16);
            if (aox <= INT32_MIN || aox > INT32_MAX || aoy <= INT32_MIN || aoy > INT32_MAX) return false;
            im_transform t1 = im_transform_translate(-(im_fixed)aox, -(im_fixed)aoy);
            im_transform t2 = im_transform_translate((im_fixed)aox, (im_fixed)aoy);
            im_transform m1, m2;
            if (!im_transform_multiply(&acc, &t1, &m1)) return false;
            if (!im_transform_multiply(&m1, &anc->transition_transform, &m2)) return false;
            if (!im_transform_multiply(&m2, &t2, &acc)) return false;
        }
    }

    *out = acc;
    return true;
}

bool im_node_device_transform(const im_node *node, im_fixed scale, im_transform *out) {
    if (!node || !out || scale <= 0) return false;
    im_transform logical;
    if (!node_logical_transform(node, &logical)) return false;
    if (scale == IM_ONE) {
        *out = logical;
        return true;
    }
    im_transform sc = im_transform_scale(scale, scale);
    return im_transform_multiply(&logical, &sc, out);
}

static im_fixed q30_128_to_fixed_floor_sat(__int128 q) {
    const int shift = IM_TR_SHIFT - 16; /* 14 */
    const __int128 step = ((__int128)1) << shift;
    __int128 f = (q >= 0) ? (q >> shift) : -(((-q) + step - 1) >> shift);
    if (f < (__int128)INT32_MIN) return INT32_MIN;
    if (f > (__int128)INT32_MAX) return INT32_MAX;
    return (im_fixed)f;
}

static im_fixed q30_128_to_fixed_ceil_sat(__int128 q) {
    const int shift = IM_TR_SHIFT - 16; /* 14 */
    const __int128 step = ((__int128)1) << shift;
    __int128 c = (q >= 0) ? ((q + step - 1) >> shift) : -((-q) >> shift);
    if (c < (__int128)INT32_MIN) return INT32_MIN;
    if (c > (__int128)INT32_MAX) return INT32_MAX;
    return (im_fixed)c;
}

bool im_node_transformed_local_rect(const im_node *node, im_rect local_rect, im_rect *out_logical) {
    if (!node || !out_logical) return false;
    if (local_rect.right <= local_rect.left || local_rect.bottom <= local_rect.top) return false;
    im_transform logical;
    if (!node_logical_transform(node, &logical)) return false;

    int64_t l_q30 = im_fixed_to_q30(local_rect.left);
    int64_t t_q30 = im_fixed_to_q30(local_rect.top);
    int64_t r_q30 = im_fixed_to_q30(local_rect.right);
    int64_t b_q30 = im_fixed_to_q30(local_rect.bottom);
    int64_t cx[4] = { l_q30, r_q30, r_q30, l_q30 };
    int64_t cy[4] = { t_q30, t_q30, b_q30, b_q30 };
    __int128 min_x = 0, max_x = 0, min_y = 0, max_y = 0;
    for (int i = 0; i < 4; i++) {
        __int128 sx = (__int128)cx[i] * logical.m11 + (__int128)cy[i] * logical.m21;
        __int128 sy = (__int128)cx[i] * logical.m12 + (__int128)cy[i] * logical.m22;
        __int128 rxf = ((sx >= 0) ? (sx >> IM_TR_SHIFT) : -(((-sx) + IM_TR_ONE - 1) >> IM_TR_SHIFT)) + logical.dx;
        __int128 rxc = ((sx >= 0) ? ((sx + IM_TR_ONE - 1) >> IM_TR_SHIFT) : -((-sx) >> IM_TR_SHIFT)) + logical.dx;
        __int128 ryf = ((sy >= 0) ? (sy >> IM_TR_SHIFT) : -(((-sy) + IM_TR_ONE - 1) >> IM_TR_SHIFT)) + logical.dy;
        __int128 ryc = ((sy >= 0) ? ((sy + IM_TR_ONE - 1) >> IM_TR_SHIFT) : -((-sy) >> IM_TR_SHIFT)) + logical.dy;
        if (i == 0 || rxf < min_x) min_x = rxf;
        if (i == 0 || rxc > max_x) max_x = rxc;
        if (i == 0 || ryf < min_y) min_y = ryf;
        if (i == 0 || ryc > max_y) max_y = ryc;
    }

    im_rect res;
    res.left = q30_128_to_fixed_floor_sat(min_x);
    res.top = q30_128_to_fixed_floor_sat(min_y);
    res.right = q30_128_to_fixed_ceil_sat(max_x);
    res.bottom = q30_128_to_fixed_ceil_sat(max_y);
    if (res.left >= res.right || res.top >= res.bottom) return false;
    *out_logical = res;
    return true;
}

bool im_node_transformed_logical_bounds(const im_node *node, im_rect *out_logical) {
    if (!node || !out_logical) return false;
    int64_t w = (int64_t)node->absolute_rect.right - (int64_t)node->absolute_rect.left;
    int64_t h = (int64_t)node->absolute_rect.bottom - (int64_t)node->absolute_rect.top;
    if (w <= 0 || h <= 0 || w > INT32_MAX || h > INT32_MAX) return false;
    im_rect local = { 0, 0, (im_fixed)w, (im_fixed)h };
    return im_node_transformed_local_rect(node, local, out_logical);
}

bool im_input_to_local(const im_node *node, im_fixed scale,
                       im_fixed dev_x, im_fixed dev_y,
                       im_fixed *out_local_x, im_fixed *out_local_y) {
    if (!node || !out_local_x || !out_local_y || scale <= 0) return false;
    im_transform dev_tr, inv;
    if (!im_node_device_transform(node, scale, &dev_tr)) return false;
    if (!im_transform_invert(&dev_tr, &inv)) return false;
    return im_transform_point(&inv, dev_x, dev_y, out_local_x, out_local_y);
}

static im_node *hit_test_recursive(im_node *node, im_fixed scale,
                                   im_fixed dev_x, im_fixed dev_y,
                                   im_fixed *out_local_x, im_fixed *out_local_y) {
    if (!node || node->visibility == IM_VIS_COLLAPSED || node->layout_overflowed ||
        !node->is_hit_test_visible || !node->is_enabled) {
        return NULL;
    }

    /* If this node's transform chain is singular, neither it nor its subtree can be hit. */
    im_transform dev_tr, inv;
    if (!im_node_device_transform(node, scale, &dev_tr)) return NULL;
    if (!im_transform_invert(&dev_tr, &inv)) return NULL;

    /* Front-to-back: visit children in reverse paint order first (even if child extends outside parent).
       Uses the cached O(N log N) Canvas Z-order array so mixed-Z pointer misses are O(N); if cache allocation
       fails under OOM, falls back to zero-allocation exact reverse Z-order so hit order is never wrong. */
    uint32_t ord_n = 0u;
    im_node *const *ordered = im_node_sorted_children(node, &ord_n);
    if (ordered) {
        for (uint32_t i = ord_n; i > 0u; i--) {
            im_node *hit = hit_test_recursive(ordered[i - 1u], scale, dev_x, dev_y, out_local_x, out_local_y);
            if (hit) return hit;
        }
    } else if (node->child_count > 0u) {
        int32_t prev_z = INT32_MAX;
        uint32_t prev_idx = UINT32_MAX;
        bool has_prev = false;
        for (uint32_t visited = 0u; visited < node->child_count; visited++) {
            uint32_t best = UINT32_MAX;
            for (uint32_t i = node->child_count; i > 0u; i--) {
                uint32_t idx = i - 1u;
                int32_t zi = node->children[idx]->canvas_z;
                if (has_prev && (zi > prev_z || (zi == prev_z && idx >= prev_idx))) continue;
                if (best == UINT32_MAX || zi > node->children[best]->canvas_z) best = idx;
            }
            if (best == UINT32_MAX) break;
            im_node *hit = hit_test_recursive(node->children[best], scale, dev_x, dev_y, out_local_x, out_local_y);
            if (hit) return hit;
            prev_z = node->children[best]->canvas_z;
            prev_idx = best;
            has_prev = true;
        }
    }

    int64_t lqx = 0, lqy = 0;
    if (!im_transform_point_q30(&inv, im_fixed_to_q30(dev_x), im_fixed_to_q30(dev_y), &lqx, &lqy)) return NULL;
    int64_t w_q30 = im_fixed_to_q30(node->absolute_rect.right) - im_fixed_to_q30(node->absolute_rect.left);
    int64_t h_q30 = im_fixed_to_q30(node->absolute_rect.bottom) - im_fixed_to_q30(node->absolute_rect.top);
    if (w_q30 > 0 && h_q30 > 0 && lqx >= 0 && lqx < w_q30 && lqy >= 0 && lqy < h_q30) {
        if (out_local_x || out_local_y) {
            im_fixed lx = 0, ly = 0;
            if (!im_transform_point(&inv, dev_x, dev_y, &lx, &ly)) return NULL;
            if (out_local_x) *out_local_x = lx;
            if (out_local_y) *out_local_y = ly;
        }
        return node;
    }
    return NULL;
}

im_node *im_input_hit_test(im_node *root, im_fixed scale,
                           im_fixed dev_x, im_fixed dev_y,
                           im_fixed *out_local_x, im_fixed *out_local_y) {
    if (!root || scale <= 0) return NULL;
    return hit_test_recursive(root, scale, dev_x, dev_y, out_local_x, out_local_y);
}

/* ---- Portable input router: capture, bubbling, touch contacts, and focus visual ---- */

/* Active dispatch frame linked on router->active_dispatch so tree destroy/detach
   nulls out any invalidated pointers in-place before memory is freed (zero UAF). */
typedef struct im_input_dispatch_frame {
    im_node *original_target;
    im_node **chain;
    uint32_t depth;
    struct im_input_dispatch_frame *prev;
} im_input_dispatch_frame;

static bool input_node_in_subtree(const im_node *root, const im_node *target) {
    if (!root || !target) return false;
    for (const im_node *cur = target; cur != NULL; cur = cur->parent) {
        if (cur == root) return true;
    }
    return false;
}

static bool input_node_attached(const im_tree *tree, const im_node *node) {
    if (!tree || !tree->root || !node) return false;
    const im_node *cur = node;
    while (cur->parent) cur = cur->parent;
    return cur == tree->root;
}

static void input_tree_observer(im_tree *tree, im_node *node, im_tree_obs_kind kind, IM_CONTEXT void *ctx) {
    (void)tree;
    im_input_router *r = (im_input_router *)ctx;
    if (!r || !node) return;
    bool gone = (kind == IM_TREE_OBS_DETACH || kind == IM_TREE_OBS_DESTROY);
    if (gone) {
        /* Invalidate pointers in any active bubbling frame before memory can be freed. */
        for (im_input_dispatch_frame *f = r->active_dispatch; f != NULL; f = f->prev) {
            if (f->original_target && input_node_in_subtree(node, f->original_target)) {
                f->original_target = NULL;
            }
            for (uint32_t i = 0; i < f->depth; i++) {
                if (f->chain[i] && input_node_in_subtree(node, f->chain[i])) {
                    f->chain[i] = NULL;
                }
            }
        }
        if (r->last_clicked && input_node_in_subtree(node, r->last_clicked)) {
            r->last_clicked = NULL;
        }
    }
    if (r->hovered && input_node_in_subtree(node, r->hovered)) {
        if (gone || !im_node_is_effectively_hit_test_visible(r->hovered)) {
            r->hovered = NULL;
        }
    }
    for (uint32_t i = 0; i < IM_INPUT_MAX_CONTACTS; i++) {
        im_pointer_contact *c = &r->contacts[i];
        if (!c->active) continue;
        bool cap_hit = c->captured && input_node_in_subtree(node, c->captured);
        bool orig_hit = c->original_target && input_node_in_subtree(node, c->original_target);
        if (!cap_hit && !orig_hit) continue;
        if (gone || (c->captured && !im_node_is_effectively_hit_test_visible(c->captured))) {
            uint32_t pid = c->pointer_id;
            im_pointer_device dev = c->device;
            c->active = false;
            c->captured = NULL;
            c->original_target = NULL;
            c->pointer_over = false;
            c->custom_consumed = false;
            if (dev != IM_DEVICE_MOUSE && r->gesture_cancel_hook) {
                r->gesture_cancel_hook(r->gesture_ctx, pid, 0u);
            }
        }
    }
}

bool im_input_router_init(im_input_router *router, im_tree *tree, im_focus_manager *focus, im_fixed scale) {
    if (!router || !tree || scale <= 0) return false;
    *router = (im_input_router){ 0 };
    router->tree = tree;
    router->focus = focus;
    router->scale = scale;
    router->double_click_ms = IM_APPEARANCE_DEFAULT_DOUBLE_CLICK_MS;
    router->scroll_lines = IM_APPEARANCE_DEFAULT_SCROLL_LINES;
    return im_tree_add_observer(tree, input_tree_observer, router);
}

void im_input_router_destroy(im_input_router *router) {
    if (!router) return;
    if (router->tree) {
        im_tree_remove_observer(router->tree, input_tree_observer, router);
        router->tree = NULL;
    }
    router->focus = NULL;
    router->hovered = NULL;
    router->handler = NULL;
    router->handler_ctx = NULL;
    router->last_clicked = NULL;
    router->wheel_accum_x = 0;
    router->wheel_accum_y = 0;
    router->scroll_rem_x = 0;
    router->scroll_rem_y = 0;
    router->gesture_hook = NULL;
    router->gesture_cancel_hook = NULL;
    router->gesture_ctx = NULL;
    router->alt_chord_consumed = false;
    router->active_dispatch = NULL;
    for (uint32_t i = 0; i < IM_INPUT_MAX_CONTACTS; i++) {
        router->contacts[i].active = false;
        router->contacts[i].captured = NULL;
        router->contacts[i].original_target = NULL;
        router->contacts[i].pointer_over = false;
    }
}

void im_input_router_set_handler(im_input_router *router, im_input_handler_fn fn, IM_CONTEXT void *ctx) {
    if (!router) return;
    router->handler = fn;
    router->handler_ctx = ctx;
}

void im_input_router_set_accelerators(im_input_router *router, struct im_accelerator_table *table) {
    if (!router) return;
    router->accelerators = table;
}

void im_input_router_set_access_keys(im_input_router *router, struct im_access_key_manager *mgr) {
    if (!router) return;
    router->access_keys = mgr;
}

void im_input_router_apply_appearance(im_input_router *router, const im_appearance *app) {
    if (!router || !app) return;
    router->double_click_ms = app->double_click_ms;
    if (router->scroll_lines != app->scroll_lines) {
        router->scroll_lines = app->scroll_lines;
        router->wheel_accum_y = 0;
        router->wheel_accum_x = 0;
        router->scroll_rem_x = 0;
        router->scroll_rem_y = 0;
    }
}

static im_fixed wheel_axis_precise(int32_t raw_delta, uint32_t scroll_lines, im_fixed line_step_px,
                                   im_fixed page_step_px, int32_t *accum, int64_t *rem, bool *out_page) {
    if (raw_delta == 0 || scroll_lines == 0u) return 0;
    if (scroll_lines == IM_APPEARANCE_SCROLL_PAGE) {
        if ((*accum > 0 && raw_delta < 0) || (*accum < 0 && raw_delta > 0)) *accum = 0;
        int64_t total = (int64_t)*accum + (int64_t)raw_delta;
        int64_t detents = total / 120;
        *accum = (int32_t)(total % 120);
        if (detents == 0) return 0;
        if (out_page) *out_page = true;
        int64_t px = detents * (int64_t)page_step_px;
        if (px > INT32_MAX) return INT32_MAX;
        if (px < INT32_MIN) return INT32_MIN;
        return (im_fixed)px;
    }
    /* Signed exact fractional accumulation in 1/120th units:
       num = raw_delta * scroll_lines * line_step_px + *rem;
       step = num / 120; *rem = num % 120.
       Reversing direction naturally cancels pending sub-unit remainder. */
    int64_t num = (int64_t)raw_delta * (int64_t)scroll_lines * (int64_t)line_step_px + *rem;
    int64_t step = num / 120;
    *rem = num % 120;
    if (step > INT32_MAX) return INT32_MAX;
    if (step < INT32_MIN) return INT32_MIN;
    return (im_fixed)step;
}

void im_input_wheel_scroll(im_input_router *router, int32_t raw_dx, int32_t raw_dy, bool precise,
                           im_fixed line_step_px, im_fixed page_step_px,
                           im_fixed *out_scroll_dx, im_fixed *out_scroll_dy, bool *out_page_scroll) {
    (void)precise;
    if (out_scroll_dx) *out_scroll_dx = 0;
    if (out_scroll_dy) *out_scroll_dy = 0;
    if (out_page_scroll) *out_page_scroll = false;
    if (!router || router->scroll_lines == 0u) {
        if (router) {
            router->wheel_accum_x = 0;
            router->wheel_accum_y = 0;
            router->scroll_rem_x = 0;
            router->scroll_rem_y = 0;
        }
        return;
    }
    im_fixed sx = wheel_axis_precise(raw_dx, router->scroll_lines, line_step_px, page_step_px,
                                     &router->wheel_accum_x, &router->scroll_rem_x, out_page_scroll);
    im_fixed sy = wheel_axis_precise(raw_dy, router->scroll_lines, line_step_px, page_step_px,
                                     &router->wheel_accum_y, &router->scroll_rem_y, out_page_scroll);
    if (out_scroll_dx) *out_scroll_dx = sx;
    if (out_scroll_dy) *out_scroll_dy = sy;
}

void im_input_router_set_gesture_hook(
    im_input_router *router,
    bool (*hook)(IM_CONTEXT void *gesture_ctx, const im_input_event *ev, im_fixed dpi_scale),
    IM_CONTEXT void *gesture_ctx) {
    if (!router) return;
    router->gesture_hook = hook;
    router->gesture_ctx = gesture_ctx;
    if (!hook) {
        router->gesture_cancel_hook = NULL;
    }
}

void im_input_router_set_gesture_cancel_hook(
    im_input_router *router,
    void (*cancel_hook)(IM_CONTEXT void *gesture_ctx, uint32_t pointer_id, uint32_t now_ms)) {
    if (!router) return;
    router->gesture_cancel_hook = cancel_hook;
}

void im_input_router_suppress_contact(im_input_router *router, uint32_t pointer_id) {
    if (!router) return;
    for (uint32_t i = 0u; i < IM_INPUT_MAX_CONTACTS; i++) {
        if (router->contacts[i].active && router->contacts[i].pointer_id == pointer_id) {
            router->contacts[i].custom_consumed = true;
            router->contacts[i].pointer_over = false;
            return;
        }
    }
}

int32_t im_input_wheel_lines(im_input_router *router, int32_t wheel_delta, bool *out_page_scroll) {
    if (out_page_scroll) *out_page_scroll = false;
    if (!router || wheel_delta == 0) return 0;
    if (router->scroll_lines == 0u) {
        router->wheel_accum_y = 0;
        return 0;
    }
    if ((router->wheel_accum_y > 0 && wheel_delta < 0) || (router->wheel_accum_y < 0 && wheel_delta > 0)) {
        router->wheel_accum_y = 0;
    }
    int64_t total = (int64_t)router->wheel_accum_y + (int64_t)wheel_delta;
    int64_t detents = total / 120;
    router->wheel_accum_y = (int32_t)(total % 120);
    if (detents == 0) return 0;
    if (router->scroll_lines == IM_APPEARANCE_SCROLL_PAGE) {
        if (out_page_scroll) *out_page_scroll = true;
        if (detents > INT32_MAX) return INT32_MAX;
        if (detents < INT32_MIN) return INT32_MIN;
        return (int32_t)detents;
    }
    int64_t lines = detents * (int64_t)router->scroll_lines;
    if (lines > INT32_MAX) return INT32_MAX;
    if (lines < INT32_MIN) return INT32_MIN;
    return (int32_t)lines;
}

static im_pointer_contact *find_contact(im_input_router *r, uint32_t pointer_id) {
    for (uint32_t i = 0; i < IM_INPUT_MAX_CONTACTS; i++) {
        if (r->contacts[i].active && r->contacts[i].pointer_id == pointer_id) {
            return &r->contacts[i];
        }
    }
    return NULL;
}

static im_pointer_contact *alloc_contact(im_input_router *r, uint32_t pointer_id) {
    im_pointer_contact *existing = find_contact(r, pointer_id);
    if (existing) return existing;
    for (uint32_t i = 0; i < IM_INPUT_MAX_CONTACTS; i++) {
        if (!r->contacts[i].active) return &r->contacts[i];
    }
    return NULL;
}

static im_node *resolve_actionable_owner(im_node *hit) {
    if (!hit) return NULL;
    /* If a template child was hit, resolve up to its owning control (templated_parent). */
    im_node *cur = hit;
    while (cur->templated_parent) {
        cur = cur->templated_parent;
    }
    return cur;
}

static im_node *find_focusable_ancestor(im_node *node) {
    for (im_node *cur = node; cur != NULL; cur = cur->parent) {
        if (im_focus_is_focusable(cur)) return cur;
    }
    return NULL;
}

static bool point_inside_node(const im_node *node, im_fixed scale, im_fixed dev_x, im_fixed dev_y,
                              im_fixed *out_lx, im_fixed *out_ly) {
    if (!node || !im_node_is_effectively_visible(node) || !im_node_is_effectively_enabled(node)) return false;
    im_fixed lx = 0, ly = 0;
    if (!im_input_to_local(node, scale, dev_x, dev_y, &lx, &ly)) return false;
    if (out_lx) *out_lx = lx;
    if (out_ly) *out_ly = ly;
    im_fixed w = node->absolute_rect.right - node->absolute_rect.left;
    im_fixed h = node->absolute_rect.bottom - node->absolute_rect.top;
    return w > 0 && h > 0 && lx >= 0 && lx < w && ly >= 0 && ly < h;
}

static bool is_pointer_event(im_input_event_kind kind) {
    return kind == IM_INPUT_POINTER_MOVE || kind == IM_INPUT_POINTER_DOWN ||
           kind == IM_INPUT_POINTER_UP || kind == IM_INPUT_POINTER_WHEEL;
}

/* Bubble event from start_node up to root with unbounded depth, per-target local coordinates,
   and observer-tracked invalidation so a handler that destroys or detaches any node during
   dispatch never causes a use-after-free. If depth > 128 and heap allocation fails, falls back
   to a zero-allocation observer-guarded parent walk so bubbling is never truncated. */
static bool bubble_event(im_input_router *r, im_node *start_node, const im_input_event *ev,
                         im_fixed lx, im_fixed ly) {
    if (!r || !r->handler || !start_node) return false;
    uint32_t depth = 0;
    for (im_node *cur = start_node; cur != NULL; cur = cur->parent) depth++;

    im_node *stack_chain[128];
    im_node **chain = stack_chain;
    size_t heap_bytes = 0;
    bool use_streaming = false;
    if (depth > 128u) {
        if (r->tree && r->tree->alloc.alloc) {
            heap_bytes = (size_t)depth * sizeof(im_node *);
            im_node **buf = (im_node **)r->tree->alloc.alloc(r->tree->alloc.ctx, heap_bytes);
            if (buf) {
                chain = buf;
            } else {
                heap_bytes = 0;
                use_streaming = true;
            }
        } else {
            use_streaming = true;
        }
    }

    im_routed_event rev;
    rev.input = *ev;
    rev.original_target = start_node;
    rev.current_target = NULL;
    rev.local_x = lx;
    rev.local_y = ly;
    rev.handled = false;

    bool handled = false;
    bool ptr_ev = is_pointer_event(ev->kind);

    if (use_streaming) {
        im_node *pair[2] = { start_node, start_node->parent };
        im_input_dispatch_frame frame;
        frame.original_target = start_node;
        frame.chain = pair;
        frame.depth = 2u;
        frame.prev = r->active_dispatch;
        r->active_dispatch = &frame;
        uint32_t step = 0;
        while (pair[0]) {
            im_node *target = pair[0];
            if (!input_node_attached(r->tree, target)) break;
            pair[1] = target->parent;
            rev.original_target = frame.original_target;
            rev.current_target = target;
            if (ptr_ev && step > 0u) {
                im_fixed clx = 0, cly = 0;
                if (im_input_to_local(target, r->scale, ev->dev_x, ev->dev_y, &clx, &cly)) {
                    rev.local_x = clx;
                    rev.local_y = cly;
                } else {
                    rev.local_x = 0;
                    rev.local_y = 0;
                }
            }
            if (!r->handler) break;
            if (r->handler(&rev, r->handler_ctx) || rev.handled) {
                handled = true;
                break;
            }
            pair[0] = pair[1];
            step++;
        }
        r->active_dispatch = frame.prev;
        return handled;
    }

    uint32_t idx = 0;
    for (im_node *cur = start_node; cur != NULL && idx < depth; cur = cur->parent) {
        chain[idx++] = cur;
    }

    im_input_dispatch_frame frame;
    frame.original_target = start_node;
    frame.chain = chain;
    frame.depth = idx;
    frame.prev = r->active_dispatch;
    r->active_dispatch = &frame;

    for (uint32_t i = 0; i < frame.depth; i++) {
        im_node *target = frame.chain[i];
        if (!target) continue;
        if (!input_node_attached(r->tree, target)) break;
        rev.original_target = frame.original_target;
        rev.current_target = target;
        if (ptr_ev && i > 0u) {
            im_fixed clx = 0, cly = 0;
            if (im_input_to_local(target, r->scale, ev->dev_x, ev->dev_y, &clx, &cly)) {
                rev.local_x = clx;
                rev.local_y = cly;
            } else {
                rev.local_x = 0;
                rev.local_y = 0;
            }
        }
        if (!r->handler) break;
        if (r->handler(&rev, r->handler_ctx) || rev.handled) {
            handled = true;
            break;
        }
    }

    r->active_dispatch = frame.prev;
    if (heap_bytes > 0u && r->tree && r->tree->alloc.free) {
        r->tree->alloc.free(r->tree->alloc.ctx, chain, heap_bytes);
    }
    return handled;
}

/* Run bubble_event while protecting *io_target and *io_orig in router->active_dispatch
   so any node destroyed by a handler is nulled out before returning in im_input_result. */
static bool bubble_event_guarded(im_input_router *r, im_node *start_node, const im_input_event *ev,
                                 im_fixed lx, im_fixed ly,
                                 im_node **io_target, im_node **io_orig) {
    im_node *slots[2] = { io_target ? *io_target : NULL, io_orig ? *io_orig : NULL };
    im_input_dispatch_frame guard;
    guard.original_target = slots[1];
    guard.chain = slots;
    guard.depth = 2u;
    guard.prev = r->active_dispatch;
    r->active_dispatch = &guard;
    bool handled = bubble_event(r, start_node, ev, lx, ly);
    r->active_dispatch = guard.prev;
    if (io_target) *io_target = slots[0];
    if (io_orig) *io_orig = slots[1];
    return handled;
}

im_node *im_input_captured_node(const im_input_router *router, uint32_t pointer_id) {
    if (!router) return NULL;
    for (uint32_t i = 0; i < IM_INPUT_MAX_CONTACTS; i++) {
        if (router->contacts[i].active && router->contacts[i].pointer_id == pointer_id) {
            return router->contacts[i].captured;
        }
    }
    return NULL;
}

bool im_input_is_pressed_inside(const im_input_router *router, uint32_t pointer_id) {
    if (!router) return false;
    for (uint32_t i = 0; i < IM_INPUT_MAX_CONTACTS; i++) {
        if (router->contacts[i].active && router->contacts[i].pointer_id == pointer_id) {
            return router->contacts[i].pointer_over;
        }
    }
    return false;
}

im_input_result im_input_route(im_input_router *r, const im_input_event *ev) {
    im_input_result res = { IM_INPUT_OUTCOME_NONE, NULL, NULL, false, false };
    if (!r || !r->tree || !r->tree->root || !ev) return res;

    switch (ev->kind) {
    case IM_INPUT_SECONDARY_DOWN:
    case IM_INPUT_SECONDARY_UP:
    case IM_INPUT_POINTER_LEAVE:
        /* These are delivered to menu owners before primary routing. */
        return res;
    case IM_INPUT_DPI_CHANGED:
        if (ev->new_scale > 0) {
            r->scale = ev->new_scale;
            res.outcome = IM_INPUT_OUTCOME_DPI;
            res.handled = true;
            res.needs_repaint = true;
        }
        return res;

    case IM_INPUT_APPEARANCE_CHANGED:
        res.original_target = r->tree->root;
        res.target = r->tree->root;
        (void)bubble_event_guarded(r, r->tree->root, ev, 0, 0, &res.target, &res.original_target);
        res.outcome = IM_INPUT_OUTCOME_APPEARANCE;
        res.handled = true;
        res.needs_repaint = true;
        return res;

    case IM_INPUT_NUMBER_FORMAT_CHANGED:
        res.original_target = r->tree->root;
        res.target = r->tree->root;
        (void)bubble_event_guarded(r, r->tree->root, ev, 0, 0, &res.target, &res.original_target);
        res.outcome = IM_INPUT_OUTCOME_NUMBER_FORMAT;
        res.handled = true;
        res.needs_repaint = true;
        return res;

    case IM_INPUT_FOCUS_LOST: {
        bool changed = false;
        for (uint32_t i = 0; i < IM_INPUT_MAX_CONTACTS; i++) {
            if (r->contacts[i].active) {
                if (r->gesture_cancel_hook && r->contacts[i].device != IM_DEVICE_MOUSE) {
                    r->gesture_cancel_hook(r->gesture_ctx, r->contacts[i].pointer_id, ev->timestamp_ms);
                }
                r->contacts[i].active = false;
                r->contacts[i].captured = NULL;
                r->contacts[i].original_target = NULL;
                r->contacts[i].pointer_over = false;
                r->contacts[i].custom_consumed = false;
                changed = true;
            }
        }
        if (r->access_keys && im_access_key_is_active(r->access_keys)) {
            im_access_key_result ar = im_access_key_on_char(r->access_keys, ev->codepoint);
            res.target = ar.target;
            res.outcome = IM_INPUT_OUTCOME_ACCESS_KEY;
            res.handled = ar.handled;
            res.needs_repaint = ar.handled;
            return res;
        }
        if (r->focus && r->focus->access_key_mode) {
            im_focus_set_access_key_mode(r->focus, false);
            changed = true;
        }
        r->alt_chord_consumed = false;
        im_node *target = (r->focus && r->focus->focused) ? r->focus->focused : r->tree->root;
        res.original_target = target;
        res.target = target;
        bool bubble_handled = target ? bubble_event_guarded(r, target, ev, 0, 0, &res.target, &res.original_target) : false;
        res.outcome = IM_INPUT_OUTCOME_CANCEL;
        res.handled = bubble_handled || changed;
        res.needs_repaint = bubble_handled || changed;
        return res;
    }

    case IM_INPUT_POINTER_MOVE: {
        bool gesture_consumed = (r->gesture_hook && ev->device != IM_DEVICE_MOUSE)
                                ? r->gesture_hook(r->gesture_ctx, ev, r->scale) : false;
        im_pointer_contact *c = find_contact(r, ev->pointer_id);
        if (c && c->captured) {
            bool was_custom = c->custom_consumed;
            if (gesture_consumed) {
                c->custom_consumed = true;
                c->pointer_over = false;
            }
            im_fixed lx = 0, ly = 0;
            bool hit_inside = point_inside_node(c->captured, r->scale, ev->dev_x, ev->dev_y, &lx, &ly);
            bool inside = !c->custom_consumed && hit_inside;
            bool changed = (c->pointer_over != inside) || (gesture_consumed && !was_custom);
            c->pointer_over = inside;
            res.original_target = c->original_target;
            res.target = c->captured;
            bool bubble_handled = bubble_event_guarded(r, c->captured, ev, lx, ly, &res.target, &res.original_target);
            res.handled = bubble_handled || gesture_consumed;
            res.outcome = IM_INPUT_OUTCOME_HOVER;
            res.needs_repaint = changed || bubble_handled;
            return res;
        }
        im_fixed lx = 0, ly = 0;
        im_node *hit = im_input_hit_test(r->tree->root, r->scale, ev->dev_x, ev->dev_y, &lx, &ly);
        if (hit && !im_node_is_effectively_enabled(hit)) hit = NULL;
        im_node *owner = resolve_actionable_owner(hit);
        if (owner && !im_node_is_effectively_enabled(owner)) owner = NULL;
        bool hover_changed = (r->hovered != owner);
        if (ev->device == IM_DEVICE_MOUSE) {
            r->hovered = owner;
        }
        res.original_target = hit;
        res.target = owner;
        if (hit) {
            res.handled = bubble_event_guarded(r, hit, ev, lx, ly, &res.target, &res.original_target);
        }
        res.outcome = IM_INPUT_OUTCOME_HOVER;
        res.needs_repaint = hover_changed || res.handled;
        return res;
    }

    case IM_INPUT_POINTER_DOWN: {
        if (r->access_keys && im_access_key_is_active(r->access_keys)) {
            (void)im_access_key_on_pointer_down(r->access_keys);
        }
        bool gesture_consumed = r->gesture_hook
                                ? r->gesture_hook(r->gesture_ctx, ev, r->scale) : false;
        if (gesture_consumed) {
            /* Two-finger pinch consumes active non-mouse contacts without disturbing an independent mouse press. */
            for (uint32_t i = 0u; i < IM_INPUT_MAX_CONTACTS; i++) {
                if (r->contacts[i].active && r->contacts[i].device != IM_DEVICE_MOUSE) {
                    r->contacts[i].custom_consumed = true;
                    r->contacts[i].pointer_over = false;
                }
            }
        }
        im_fixed lx = 0, ly = 0;
        im_node *hit = im_input_hit_test(r->tree->root, r->scale, ev->dev_x, ev->dev_y, &lx, &ly);
        if (hit && !im_node_is_effectively_enabled(hit)) hit = NULL;
        im_node *owner = resolve_actionable_owner(hit);
        if (owner && !im_node_is_effectively_enabled(owner)) owner = NULL;
        if (!hit || !owner) return res;

        /* Exit access-key mode on pointer interaction. */
        if (r->access_keys && im_access_key_is_active(r->access_keys)) {
            im_access_key_result ar = im_access_key_on_char(r->access_keys, ev->codepoint);
            res.target = ar.target;
            res.outcome = IM_INPUT_OUTCOME_ACCESS_KEY;
            res.handled = ar.handled;
            res.needs_repaint = ar.handled;
            return res;
        }
        if (r->focus && r->focus->access_key_mode) {
            im_focus_set_access_key_mode(r->focus, false);
        }

        /* Track both owner and hit across bubbling AND im_focus_set so destroying either in
           either callback never leaves a dangling pointer in res or contacts. */
        im_node *slots[2] = { owner, hit };
        im_input_dispatch_frame guard;
        guard.original_target = hit;
        guard.chain = slots;
        guard.depth = 2u;
        guard.prev = r->active_dispatch;
        r->active_dispatch = &guard;
        bool consumed = bubble_event(r, hit, ev, lx, ly);

        im_node *live_owner = slots[0];
        im_node *live_hit = slots[1];
        if (!live_owner || !input_node_attached(r->tree, live_owner) ||
            !im_node_is_effectively_hit_test_visible(live_owner)) {
            r->active_dispatch = guard.prev;
            res.target = slots[0];
            res.original_target = slots[1];
            if (consumed) {
                res.handled = true;
                res.outcome = IM_INPUT_OUTCOME_PRESS;
                res.needs_repaint = true;
            }
            return res;
        }

        im_pointer_contact *c = alloc_contact(r, ev->pointer_id);
        if (c) {
            c->active = true;
            c->device = ev->device;
            c->pointer_id = ev->pointer_id;
            /* When a handler consumed PointerDown (e.g. a template child), capture the deepest live
               hit node so subsequent PointerCancel/PointerUp still start bubbling at that child. */
            c->captured = (consumed && live_hit) ? live_hit : live_owner;
            c->original_target = live_hit ? live_hit : live_owner;
            c->pointer_over = !gesture_consumed;
            c->custom_consumed = consumed || gesture_consumed;
        }
        if (!consumed && r->focus) {
            im_node *foc = find_focusable_ancestor(live_owner);
            if (foc) im_focus_set(r->focus, foc, IM_FOCUS_POINTER);
        }
        r->active_dispatch = guard.prev;
        res.target = slots[0];
        res.original_target = slots[1];
        res.outcome = IM_INPUT_OUTCOME_PRESS;
        res.handled = true;
        res.needs_repaint = true;
        return res;
    }

    case IM_INPUT_POINTER_UP: {
        im_pointer_contact *c = find_contact(r, ev->pointer_id);
        if (!c || !c->captured) {
            /* No active default capture (e.g. down over empty space/disabled control, or custom control):
               still feed non-mouse up to gesture recognizer so contact tracking stays balanced, and
               hit-test/bubble PointerUp so any custom control can finish its interaction. */
            bool gesture_consumed = (r->gesture_hook && ev->device != IM_DEVICE_MOUSE)
                                    ? r->gesture_hook(r->gesture_ctx, ev, r->scale) : false;
            im_fixed lx = 0, ly = 0;
            im_node *hit = im_input_hit_test(r->tree->root, r->scale, ev->dev_x, ev->dev_y, &lx, &ly);
            if (!hit) {
                if (gesture_consumed) {
                    res.handled = true;
                    res.outcome = IM_INPUT_OUTCOME_CANCEL;
                }
                return res;
            }
            im_node *owner = resolve_actionable_owner(hit);
            res.original_target = hit;
            res.target = owner;
            res.handled = bubble_event_guarded(r, hit, ev, lx, ly, &res.target, &res.original_target) || gesture_consumed;
            if (res.handled) {
                res.outcome = IM_INPUT_OUTCOME_CANCEL;
                res.needs_repaint = true;
            }
            return res;
        }
        im_node *cap = c->captured;
        im_node *orig = c->original_target;
        bool was_over = c->pointer_over;
        bool was_custom = c->custom_consumed;
        im_fixed lx = 0, ly = 0;
        bool inside = point_inside_node(cap, r->scale, ev->dev_x, ev->dev_y, &lx, &ly);
        /* Release capture BEFORE firing bubbling handler so re-entrant events see clean capture state. */
        c->active = false;
        c->captured = NULL;
        c->original_target = NULL;
        c->pointer_over = false;
        c->custom_consumed = false;

        /* Guard cap and orig across BOTH bubbling and the gesture hook so a tap callback that
           destroys the control safely clears slots[0]/slots[1] before any dereference. */
        im_node *slots[2] = { cap, orig };
        im_input_dispatch_frame guard;
        guard.original_target = orig;
        guard.chain = slots;
        guard.depth = 2u;
        guard.prev = r->active_dispatch;
        r->active_dispatch = &guard;

        bool consumed = bubble_event(r, cap, ev, lx, ly);
        bool gesture_consumed = (r->gesture_hook && ev->device != IM_DEVICE_MOUSE)
                                ? r->gesture_hook(r->gesture_ctx, ev, r->scale) : false;

        r->active_dispatch = guard.prev;
        im_node *live_cap = slots[0];
        res.target = slots[0];
        res.original_target = slots[1];

        if (consumed || was_custom || gesture_consumed) {
            res.handled = consumed || gesture_consumed;
            res.outcome = IM_INPUT_OUTCOME_CANCEL;
            res.needs_repaint = true;
            return res;
        }
        if (inside && was_over && live_cap && input_node_attached(r->tree, live_cap) &&
            im_node_is_effectively_hit_test_visible(live_cap)) {
            if (ev->timestamp_ms != 0u && r->last_clicked == live_cap && r->last_click_ms != 0u &&
                r->double_click_ms > 0u && (uint32_t)(ev->timestamp_ms - r->last_click_ms) <= r->double_click_ms) {
                r->multi_click_streak++;
            } else {
                r->multi_click_streak = 1u;
            }
            r->last_click_ms = ev->timestamp_ms;
            r->click_count++;
            r->last_clicked = live_cap;
            res.outcome = IM_INPUT_OUTCOME_CLICK;
            res.handled = true;
        } else {
            res.outcome = IM_INPUT_OUTCOME_CANCEL;
            res.handled = true;
        }
        res.needs_repaint = true;
        return res;
    }

    case IM_INPUT_POINTER_CANCEL: {
        if (r->gesture_hook && ev->device != IM_DEVICE_MOUSE) {
            (void)r->gesture_hook(r->gesture_ctx, ev, r->scale);
        }
        im_pointer_contact *c = find_contact(r, ev->pointer_id);
        if (!c || !c->captured) return res;
        im_node *cap = c->captured;
        im_node *orig = c->original_target;
        c->active = false;
        c->captured = NULL;
        c->original_target = NULL;
        c->pointer_over = false;
        c->custom_consumed = false;
        res.original_target = orig;
        res.target = cap;
        (void)bubble_event_guarded(r, cap, ev, 0, 0, &res.target, &res.original_target);
        res.outcome = IM_INPUT_OUTCOME_CANCEL;
        res.handled = true;
        res.needs_repaint = true;
        return res;
    }

    case IM_INPUT_POINTER_WHEEL: {
        if (r->gesture_hook) {
            (void)r->gesture_hook(r->gesture_ctx, ev, r->scale);
        }
        im_fixed lx = 0, ly = 0;
        im_node *hit = im_input_hit_test(r->tree->root, r->scale, ev->dev_x, ev->dev_y, &lx, &ly);
        if (hit && !im_node_is_effectively_enabled(hit)) hit = NULL;
        res.original_target = hit;
        res.target = resolve_actionable_owner(hit);
        if (hit) {
            res.handled = bubble_event_guarded(r, hit, ev, lx, ly, &res.target, &res.original_target);
        }
        res.outcome = IM_INPUT_OUTCOME_WHEEL;
        res.needs_repaint = res.handled;
        return res;
    }

    case IM_INPUT_KEY_DOWN: {
        /* Physical Alt chord bookkeeping runs before bubbling so even a handler-consumed Alt+<key>
           chord prevents the subsequent Alt release from toggling access-key mode. */
        if (ev->key == IM_VK_MENU) {
            r->alt_chord_consumed = false;
        } else if (ev->mods & IM_INPUT_MOD_ALT) {
            r->alt_chord_consumed = true;
        }

        im_node *target = (r->focus && r->focus->focused) ? r->focus->focused : r->tree->root;
        res.original_target = target;
        res.target = target;
        if (bubble_event_guarded(r, target, ev, 0, 0, &res.target, &res.original_target)) {
            res.handled = true;
            res.outcome = IM_INPUT_OUTCOME_KEY;
            res.needs_repaint = true;
            return res;
        }

        /* Escape cancels or pops the attached access-key manager before focus fallback. */
        if (ev->key == IM_VK_ESCAPE && r->access_keys && im_access_key_is_active(r->access_keys)) {
            im_access_key_result ar = im_access_key_on_escape(r->access_keys);
            if (ar.handled) {
                res.outcome = IM_INPUT_OUTCOME_CANCEL;
                res.handled = true;
                res.needs_repaint = true;
                return res;
            }
        }

        /* Route unhandled key-down chords through the attached keyboard accelerator table. */
        if (r->accelerators && ev->key != IM_VK_MENU && ev->key != 0) {
            im_key_chord chord;
            chord.key = (uint32_t)ev->key;
            chord.modifiers = ev->mods & (IM_INPUT_MOD_SHIFT | IM_INPUT_MOD_CTRL | IM_INPUT_MOD_ALT);
            im_accelerator_result ares = im_accelerator_resolve(r->accelerators, target, chord, ev->key_repeat, false);
            if (ares.handled) {
                res.target = ares.target ? ares.target : target;
                res.outcome = IM_INPUT_OUTCOME_KEY;
                res.handled = true;
                res.needs_repaint = true;
                return res;
            }
        }

        if (!r->focus) return res;

        /* Escape exits Alt access-key mode if active. */
        if (ev->key == IM_VK_ESCAPE && r->focus->access_key_mode) {
            im_focus_set_access_key_mode(r->focus, false);
            res.outcome = IM_INPUT_OUTCOME_CANCEL;
            res.handled = true;
            res.needs_repaint = true;
            return res;
        }

        if (ev->key == IM_VK_MENU) {
            return res;
        }

        /* Alt+<key> direct access-key activation: only when a translated codepoint is supplied on the event
           (Windows delivers translated layout characters via WM_SYSCHAR -> IM_INPUT_TEXT with IM_INPUT_MOD_ALT,
           so virtual-key codes like VK_A are never misread as ASCII on non-Latin keyboard layouts). */
        if ((ev->mods & IM_INPUT_MOD_ALT) && !(ev->mods & IM_INPUT_MOD_CTRL)) {
            if (ev->codepoint >= 0x20u && ev->codepoint != 0x7Fu) {
                im_node *orig_slot[1] = { res.original_target };
                im_input_dispatch_frame fguard = { res.original_target, orig_slot, 1u, r->active_dispatch };
                r->active_dispatch = &fguard;
                im_node *act = im_focus_activate_access_key_cp(r->focus, ev->codepoint);
                r->active_dispatch = fguard.prev;
                res.original_target = orig_slot[0];
                if (act) {
                    res.target = act;
                    res.outcome = IM_INPUT_OUTCOME_ACCESS_KEY;
                    res.handled = true;
                    res.needs_repaint = true;
                    return res;
                }
            }
            /* Unhandled Alt shortcuts (e.g. Alt+F4) stay unhandled so Windows DefWindowProcW handles them. */
            return res;
        }

        /* Tab / Shift+Tab focus traversal. */
        if (ev->key == IM_VK_TAB && !(ev->mods & (IM_INPUT_MOD_CTRL | IM_INPUT_MOD_ALT))) {
            bool forward = !(ev->mods & IM_INPUT_MOD_SHIFT);
            im_node *orig_slot[1] = { res.original_target };
            im_input_dispatch_frame fguard = { res.original_target, orig_slot, 1u, r->active_dispatch };
            r->active_dispatch = &fguard;
            im_node *moved = im_focus_move_tab(r->focus, forward);
            r->active_dispatch = fguard.prev;
            res.original_target = orig_slot[0];
            if (moved) {
                res.target = moved;
                res.outcome = IM_INPUT_OUTCOME_FOCUS_MOVED;
                res.handled = true;
                res.needs_repaint = true;
            }
            return res;
        }

        /* Directional XYFocus arrow keys (only when XYFocusKeyboardNavigation is Enabled on container). */
        im_focus_dir dir = IM_FOCUS_DIR_NONE;
        if (ev->key == IM_VK_LEFT) dir = IM_FOCUS_DIR_LEFT;
        else if (ev->key == IM_VK_RIGHT) dir = IM_FOCUS_DIR_RIGHT;
        else if (ev->key == IM_VK_UP) dir = IM_FOCUS_DIR_UP;
        else if (ev->key == IM_VK_DOWN) dir = IM_FOCUS_DIR_DOWN;
        if (dir != IM_FOCUS_DIR_NONE && !(ev->mods & (IM_INPUT_MOD_CTRL | IM_INPUT_MOD_ALT))) {
            im_node *orig_slot[1] = { res.original_target };
            im_input_dispatch_frame fguard = { res.original_target, orig_slot, 1u, r->active_dispatch };
            r->active_dispatch = &fguard;
            im_node *moved = im_focus_move_direction(r->focus, dir);
            r->active_dispatch = fguard.prev;
            res.original_target = orig_slot[0];
            if (moved) {
                res.target = moved;
                res.outcome = IM_INPUT_OUTCOME_FOCUS_MOVED;
                res.handled = true;
                res.needs_repaint = true;
            }
            return res;
        }
        return res;
    }

    case IM_INPUT_KEY_UP: {
        im_node *target = (r->focus && r->focus->focused) ? r->focus->focused : r->tree->root;
        res.original_target = target;
        res.target = target;
        if (bubble_event_guarded(r, target, ev, 0, 0, &res.target, &res.original_target)) {
            res.handled = true;
            res.outcome = IM_INPUT_OUTCOME_KEY;
            res.needs_repaint = true;
            return res;
        }
        /* Standalone Alt key release toggles access-key mode only when no Alt+<key> chord occurred. */
        if (ev->key == IM_VK_MENU && (r->access_keys || r->focus)) {
            bool was_chord = r->alt_chord_consumed;
            r->alt_chord_consumed = false;
            if (!was_chord) {
                if (r->access_keys) {
                    im_access_key_result ar = im_access_key_on_alt(r->access_keys);
                    res.outcome = IM_INPUT_OUTCOME_ACCESS_KEY;
                    res.handled = ar.handled;
                    res.needs_repaint = ar.handled;
                } else if (r->focus) {
                    im_focus_set_access_key_mode(r->focus, !r->focus->access_key_mode);
                    res.outcome = IM_INPUT_OUTCOME_ACCESS_KEY;
                    res.handled = true;
                    res.needs_repaint = true;
                }
            }
        }
        return res;
    }

    case IM_INPUT_TEXT: {
        bool ev_turkic = (ev->mods & IM_INPUT_MOD_TURKIC) != 0u;
        if (r->focus && (ev->mods & IM_INPUT_MOD_ALT) && !(ev->mods & IM_INPUT_MOD_CTRL)) {
            r->alt_chord_consumed = true;
            im_node *orig_slot[1] = { r->focus->focused };
            im_input_dispatch_frame fguard = { r->focus->focused, orig_slot, 1u, r->active_dispatch };
            r->active_dispatch = &fguard;
            bool eff_turkic = r->focus->turkic_casefold || ev_turkic;
            im_node *act = im_focus_activate_access_key_cp_with_casing(r->focus, ev->codepoint, eff_turkic);
            r->active_dispatch = fguard.prev;
            res.original_target = orig_slot[0];
            if (act) {
                res.target = act;
                res.outcome = IM_INPUT_OUTCOME_ACCESS_KEY;
                res.handled = true;
                res.needs_repaint = true;
            }
            return res;
        }
        if (r->access_keys && im_access_key_is_active(r->access_keys)) {
            im_access_key_result ar = im_access_key_on_char(r->access_keys, ev->codepoint);
            res.target = ar.target;
            res.outcome = IM_INPUT_OUTCOME_ACCESS_KEY;
            res.handled = ar.handled;
            res.needs_repaint = ar.handled;
            return res;
        }
        if (r->focus && r->focus->access_key_mode) {
            bool eff_turkic = r->focus->turkic_casefold || ev_turkic;
            im_node *act = im_focus_feed_access_key_with_casing(r->focus, ev->codepoint, eff_turkic);
            res.target = act;
            res.outcome = IM_INPUT_OUTCOME_ACCESS_KEY;
            res.handled = true;
            res.needs_repaint = (act != NULL);
            return res;
        }
        im_node *target = (r->focus && r->focus->focused) ? r->focus->focused : NULL;
        if (!target || !input_node_attached(r->tree, target) || !im_node_is_effectively_enabled(target)) {
            return res;
        }
        res.original_target = target;
        res.target = target;
        res.handled = bubble_event_guarded(r, target, ev, 0, 0, &res.target, &res.original_target);
        res.outcome = IM_INPUT_OUTCOME_TEXT;
        res.needs_repaint = res.handled;
        return res;
    }
    }
    return res;
}

/* ---- Two-ring keyboard focus visual (ported from WinUI FocusRectManager.cpp:68-89, 161-183) ---- */

static im_fixed adjust_focus_corner(im_fixed corner, im_fixed adj_a, im_fixed adj_b) {
    /* WinUI FocusRectManager.cpp:70 preserves zero-radius square corners and adjusts
       nonzero corners by the mean of the two adjacent margin edges. */
    if (corner <= 0) return 0;
    int64_t adj = ((int64_t)adj_a + (int64_t)adj_b) / 2;
    int64_t out = (int64_t)corner - adj;
    if (out < 0) out = 0;
    if (out > INT32_MAX) out = INT32_MAX;
    return (im_fixed)out;
}

static im_fixed scale_fx(im_fixed v, im_fixed scale) {
    int64_t p = ((int64_t)v * (int64_t)scale + (IM_ONE / 2)) >> 16;
    if (p < INT32_MIN) return INT32_MIN;
    if (p > INT32_MAX) return INT32_MAX;
    return (im_fixed)p;
}

static bool node_chain_has_transform(const im_node *node) {
    for (const im_node *cur = node; cur != NULL; cur = cur->parent) {
        if (cur->has_render_transform || cur->has_transition_transform || cur->has_viewbox_transform) {
            return true;
        }
    }
    return false;
}

typedef struct focus_brush_shader_ctx {
    const im_palette *palette;
    enum im_brush_id brush;
    int64_t top_q30;
    int64_t height_q30;
    im_fixed scale;
} focus_brush_shader_ctx;

static uint32_t focus_brush_shader(IM_CONTEXT void *ctx, int64_t lx_q30, int64_t ly_q30) {
    (void)lx_q30;
    const focus_brush_shader_ctx *s = (const focus_brush_shader_ctx *)ctx;
    int64_t y_fx = (ly_q30 - s->top_q30) >> 14;
    int64_t h_fx = s->height_q30 >> 14;
    if (h_fx <= 0) h_fx = IM_ONE;
    return im_brush_over(s->palette, s->brush, y_fx, h_fx, s->scale);
}

static void append_rounded_rect_segs(im_path_seg *segs, uint32_t *n, im_rect r, im_radii rad) {
    im_fixed w = r.right - r.left;
    im_fixed h = r.bottom - r.top;
    if (w <= 0 || h <= 0) return;
    /* Fit adjacent corner radii proportionally along each edge (matching ui/draw.c:fit_radii). */
    int64_t rtl = rad.top_left < 0 ? 0 : rad.top_left;
    int64_t rtr = rad.top_right < 0 ? 0 : rad.top_right;
    int64_t rbr = rad.bottom_right < 0 ? 0 : rad.bottom_right;
    int64_t rbl = rad.bottom_left < 0 ? 0 : rad.bottom_left;
    int64_t num = IM_ONE, den = IM_ONE;
    int64_t edges[4][2] = {
        { rtl + rtr, w }, { rbl + rbr, w }, { rtl + rbl, h }, { rtr + rbr, h }
    };
    for (int i = 0; i < 4; i++) {
        if (edges[i][0] > edges[i][1] && edges[i][0] > 0) {
            if (edges[i][1] * den < num * edges[i][0]) {
                num = edges[i][1];
                den = edges[i][0];
            }
        }
    }
    if (num < den && den > 0) {
        rtl = (rtl * num) / den;
        rtr = (rtr * num) / den;
        rbr = (rbr * num) / den;
        rbl = (rbl * num) / den;
    }
    im_fixed ftl = (im_fixed)rtl, ftr = (im_fixed)rtr, fbr = (im_fixed)rbr, fbl = (im_fixed)rbl;
    /* Kappa = 0.55228475 in 16.16 = 36195 for circular-arc cubic Bezier approximation. */
    const int64_t kappa = 36195;

    segs[(*n)++] = (im_path_seg){ .cmd = IM_PATH_MOVE, .x1 = r.left + ftl, .y1 = r.top };
    segs[(*n)++] = (im_path_seg){ .cmd = IM_PATH_LINE, .x1 = r.right - ftr, .y1 = r.top };
    if (ftr > 0) {
        im_fixed k = (im_fixed)(((int64_t)ftr * kappa) >> 16);
        segs[(*n)++] = (im_path_seg){ .cmd = IM_PATH_CUBIC, .x1 = r.right - ftr + k, .y1 = r.top,
                                      .x2 = r.right, .y2 = r.top + ftr - k, .x3 = r.right, .y3 = r.top + ftr };
    }
    segs[(*n)++] = (im_path_seg){ .cmd = IM_PATH_LINE, .x1 = r.right, .y1 = r.bottom - fbr };
    if (fbr > 0) {
        im_fixed k = (im_fixed)(((int64_t)fbr * kappa) >> 16);
        segs[(*n)++] = (im_path_seg){ .cmd = IM_PATH_CUBIC, .x1 = r.right, .y1 = r.bottom - fbr + k,
                                      .x2 = r.right - fbr + k, .y2 = r.bottom, .x3 = r.right - fbr, .y3 = r.bottom };
    }
    segs[(*n)++] = (im_path_seg){ .cmd = IM_PATH_LINE, .x1 = r.left + fbl, .y1 = r.bottom };
    if (fbl > 0) {
        im_fixed k = (im_fixed)(((int64_t)fbl * kappa) >> 16);
        segs[(*n)++] = (im_path_seg){ .cmd = IM_PATH_CUBIC, .x1 = r.left + fbl - k, .y1 = r.bottom,
                                      .x2 = r.left, .y2 = r.bottom - fbl + k, .x3 = r.left, .y3 = r.bottom - fbl };
    }
    segs[(*n)++] = (im_path_seg){ .cmd = IM_PATH_LINE, .x1 = r.left, .y1 = r.top + ftl };
    if (ftl > 0) {
        im_fixed k = (im_fixed)(((int64_t)ftl * kappa) >> 16);
        segs[(*n)++] = (im_path_seg){ .cmd = IM_PATH_CUBIC, .x1 = r.left, .y1 = r.top + ftl - k,
                                      .x2 = r.left + ftl - k, .y2 = r.top, .x3 = r.left + ftl, .y3 = r.top };
    }
    segs[(*n)++] = (im_path_seg){ .cmd = IM_PATH_CLOSE };
}

static void draw_focus_ring_rect(im_surface *local, const im_node *node, const im_palette *wp,
                                 im_rect rect_draw, im_radii radii_l, im_thickness thick_l,
                                 im_fixed coord_scale, enum im_brush_id brush) {
    im_fixed tl = scale_fx(thick_l.left, coord_scale);
    im_fixed tt = scale_fx(thick_l.top, coord_scale);
    im_fixed tr = scale_fx(thick_l.right, coord_scale);
    im_fixed tb = scale_fx(thick_l.bottom, coord_scale);
    if (tl <= 0 && tt <= 0 && tr <= 0 && tb <= 0) return;

    uint32_t ov = 0u;
    bool has_ov = im_resources_lookup_brush_override(node, wp, brush, &ov);

    if (tl == tt && tl == tr && tl == tb) {
        /* im_stroke takes the outer corner radii (matching ui/button.c) and insets the inner edge by tl. */
        im_radii r_out = {
            scale_fx(radii_l.top_left, coord_scale),
            scale_fx(radii_l.top_right, coord_scale),
            scale_fx(radii_l.bottom_right, coord_scale),
            scale_fx(radii_l.bottom_left, coord_scale)
        };
        if (has_ov) im_stroke_argb(local, rect_draw, r_out, tl, ov);
        else im_stroke(local, rect_draw, r_out, tl, brush);
        return;
    }

    /* Non-uniform per-edge thickness: build an even-odd outer-minus-inner rounded-rect path
       so rounded corners are preserved on asymmetric thicknesses and under transforms. */
    im_radii r_out = {
        scale_fx(radii_l.top_left, coord_scale),
        scale_fx(radii_l.top_right, coord_scale),
        scale_fx(radii_l.bottom_right, coord_scale),
        scale_fx(radii_l.bottom_left, coord_scale)
    };
    im_rect inner = {
        rect_draw.left + (tl > 0 ? tl : 0),
        rect_draw.top + (tt > 0 ? tt : 0),
        rect_draw.right - (tr > 0 ? tr : 0),
        rect_draw.bottom - (tb > 0 ? tb : 0)
    };
    im_radii r_in = {
        adjust_focus_corner(r_out.top_left, tt > 0 ? tt : 0, tl > 0 ? tl : 0),
        adjust_focus_corner(r_out.top_right, tt > 0 ? tt : 0, tr > 0 ? tr : 0),
        adjust_focus_corner(r_out.bottom_right, tb > 0 ? tb : 0, tr > 0 ? tr : 0),
        adjust_focus_corner(r_out.bottom_left, tb > 0 ? tb : 0, tl > 0 ? tl : 0)
    };

    im_path_seg segs[24];
    uint32_t seg_count = 0;
    append_rounded_rect_segs(segs, &seg_count, rect_draw, r_out);
    if (inner.right > inner.left && inner.bottom > inner.top) {
        append_rounded_rect_segs(segs, &seg_count, inner, r_in);
    }
    im_path_data pdata = { segs, seg_count, IM_FILL_EVEN_ODD };
    if (node->owner_tree && node->owner_tree->alloc.alloc) {
        if (has_ov) {
            if (im_path_fill_argb(local, node->owner_tree->alloc, &pdata, ov)) return;
        } else {
            focus_brush_shader_ctx sctx = {
                &local->palette,
                brush,
                im_fixed_to_q30(rect_draw.top),
                im_fixed_to_q30(rect_draw.bottom) - im_fixed_to_q30(rect_draw.top),
                local->scale
            };
            if (im_path_fill_shaded(local, node->owner_tree->alloc, &pdata, focus_brush_shader, &sctx)) return;
        }
    }
    uint32_t color = has_ov ? ov : im_brush_over(&local->palette, brush, 0, IM_ONE, local->scale);

    /* Fallback if no allocator is attached to node: axis-aligned strips. */
    im_radii zero_r = { 0, 0, 0, 0 };
    if (tt > 0) {
        im_rect strip = { rect_draw.left, rect_draw.top, rect_draw.right, rect_draw.top + tt };
        if (strip.bottom > rect_draw.bottom) strip.bottom = rect_draw.bottom;
        im_fill_argb(local, strip, zero_r, color);
    }
    if (tb > 0) {
        im_rect strip = { rect_draw.left, rect_draw.bottom - tb, rect_draw.right, rect_draw.bottom };
        if (strip.top < rect_draw.top) strip.top = rect_draw.top;
        im_fill_argb(local, strip, zero_r, color);
    }
    im_fixed mid_top = rect_draw.top + (tt > 0 ? tt : 0);
    im_fixed mid_bot = rect_draw.bottom - (tb > 0 ? tb : 0);
    if (mid_bot > mid_top) {
        if (tl > 0) {
            im_rect strip = { rect_draw.left, mid_top, rect_draw.left + tl, mid_bot };
            if (strip.right > rect_draw.right) strip.right = rect_draw.right;
            im_fill_argb(local, strip, zero_r, color);
        }
        if (tr > 0) {
            im_rect strip = { rect_draw.right - tr, mid_top, rect_draw.right, mid_bot };
            if (strip.left < rect_draw.left) strip.left = rect_draw.left;
            im_fill_argb(local, strip, zero_r, color);
        }
    }
}

bool im_input_draw_focus_visual(im_surface *surface, const im_node *node) {
    if (!surface || !surface->pixels || !node) return false;
    if (node->focus_state != IM_FOCUS_KEYBOARD) return false;
    if (!node->use_system_focus_visuals) return false;
    if (!im_node_is_effectively_visible(node)) return false;

    const im_palette *wp = &surface->palette;
    im_surface local = *surface;
    local.palette = im_resources_effective_palette(node, wp);

    im_fixed scale = local.scale > 0 ? local.scale : IM_ONE;
    im_thickness m = node->focus_visual_margin;
    im_transform dev_tr;
    im_rect outer_draw;
    im_fixed coord_scale = scale;

    if (node_chain_has_transform(node) && im_node_device_transform(node, scale, &dev_tr)) {
        /* Draw in node-local logical space through dev_tr so rotation, scaling, and translation
           transform both the focus ring geometry and its stroke width identically to the control. */
        int64_t w = (int64_t)node->absolute_rect.right - (int64_t)node->absolute_rect.left;
        int64_t h = (int64_t)node->absolute_rect.bottom - (int64_t)node->absolute_rect.top;
        if (w <= 0 || h <= 0) return false;
        int64_t ll = (int64_t)m.left;
        int64_t lt = (int64_t)m.top;
        int64_t lr = w - (int64_t)m.right;
        int64_t lb = h - (int64_t)m.bottom;
        if (lr <= ll || lb <= lt) return false;
        outer_draw = (im_rect){ (im_fixed)ll, (im_fixed)lt, (im_fixed)lr, (im_fixed)lb };
        local.transform = &dev_tr;
        coord_scale = IM_ONE;
    } else {
        im_rect outer_logical;
        if (!im_node_focus_visual_bounds(node, &outer_logical)) return false;
        outer_draw = (im_rect){
            scale_fx(outer_logical.left, scale),
            scale_fx(outer_logical.top, scale),
            scale_fx(outer_logical.right, scale),
            scale_fx(outer_logical.bottom, scale)
        };
    }

    im_radii r_ctrl = node->corner_radius;
    if (!node->has_corner_radius && node->kind == IM_ELEM_BUTTON) {
        im_fixed cval[4];
        im_resources_resolve_value(node, wp, IM_VALUE_ControlCornerRadius, cval);
        r_ctrl = (im_radii){ cval[0], cval[1], cval[2], cval[3] };
    }
    im_radii r_outer_l = {
        adjust_focus_corner(r_ctrl.top_left, m.top, m.left),
        adjust_focus_corner(r_ctrl.top_right, m.top, m.right),
        adjust_focus_corner(r_ctrl.bottom_right, m.bottom, m.right),
        adjust_focus_corner(r_ctrl.bottom_left, m.bottom, m.left)
    };

    im_thickness pri = node->focus_visual_primary_thickness;
    im_thickness sec = node->focus_visual_secondary_thickness;
    bool has_pri = (pri.left > 0 || pri.top > 0 || pri.right > 0 || pri.bottom > 0);
    bool has_sec = (sec.left > 0 || sec.top > 0 || sec.right > 0 || sec.bottom > 0);

    enum im_brush_id pri_brush = node->has_focus_primary_brush
        ? node->focus_primary_brush
        : IM_BRUSH_FocusStrokeColorOuterBrush;
    enum im_brush_id sec_brush = node->has_focus_secondary_brush
        ? node->focus_secondary_brush
        : IM_BRUSH_FocusStrokeColorInnerBrush;

    bool drew = false;
    if (has_pri) {
        draw_focus_ring_rect(&local, node, wp, outer_draw, r_outer_l, pri, coord_scale, pri_brush);
        drew = true;
    }

    if (has_sec) {
        im_fixed pri_l = scale_fx(pri.left, coord_scale);
        im_fixed pri_t = scale_fx(pri.top, coord_scale);
        im_fixed pri_r = scale_fx(pri.right, coord_scale);
        im_fixed pri_b = scale_fx(pri.bottom, coord_scale);
        im_rect inner_draw = {
            outer_draw.left + pri_l,
            outer_draw.top + pri_t,
            outer_draw.right - pri_r,
            outer_draw.bottom - pri_b
        };
        if (inner_draw.right > inner_draw.left && inner_draw.bottom > inner_draw.top) {
            im_radii r_inner_l = {
                adjust_focus_corner(r_outer_l.top_left, pri.top, pri.left),
                adjust_focus_corner(r_outer_l.top_right, pri.top, pri.right),
                adjust_focus_corner(r_outer_l.bottom_right, pri.bottom, pri.right),
                adjust_focus_corner(r_outer_l.bottom_left, pri.bottom, pri.left)
            };
            draw_focus_ring_rect(&local, node, wp, inner_draw, r_inner_l, sec, coord_scale, sec_brush);
            drew = true;
        }
    }
    return drew;
}
