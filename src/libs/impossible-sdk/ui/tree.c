/* Impossible UI: element tree, properties, template instantiation and invalidation. Portable. */
#include "tree.h"
#include "icon.h"

static void zero_bytes(void *dst, size_t n) {
    uint8_t *p = (uint8_t *)dst;
    for (size_t i = 0; i < n; i++) p[i] = 0;
}

static void copy_bytes(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0; i < n; i++) d[i] = s[i];
}

static bool str_eq(const char *a, const char *b) {
    if (!a || !b) return a == b;
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static bool thickness_eq(im_thickness a, im_thickness b) {
    return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}

static bool is_non_visual_kind(im_element_kind kind) {
    switch (kind) {
    case IM_ELEM_ROW_DEFINITION:
    case IM_ELEM_COLUMN_DEFINITION:
    case IM_ELEM_TRANSLATE_TRANSFORM:
    case IM_ELEM_SCALE_TRANSFORM:
    case IM_ELEM_COMPOSITE_TRANSFORM:
    case IM_ELEM_RECTANGLE_GEOMETRY:
    case IM_ELEM_BRUSH_TRANSITION:
    case IM_ELEM_ADD_DELETE_THEME_TRANSITION:
    case IM_ELEM_CONTENT_THEME_TRANSITION:
    case IM_ELEM_REORDER_THEME_TRANSITION:
    case IM_ELEM_ENTRANCE_THEME_TRANSITION:
    case IM_ELEM_POPUP_THEME_TRANSITION:
    case IM_ELEM_REPOSITION_THEME_TRANSITION:
    case IM_ELEM_NAVIGATION_THEME_TRANSITION:
    case IM_ELEM_DRILL_IN_NAV_INFO:
    case IM_ELEM_SLIDE_NAV_INFO:
    case IM_ELEM_SUPPRESS_NAV_INFO:
        return true;
    default:
        return false;
    }
}

bool im_tree_init(im_tree *tree, im_allocator alloc) {
    if (!tree || !alloc.alloc || !alloc.realloc || !alloc.free) return false;
    zero_bytes(tree, sizeof(*tree));
    tree->alloc = alloc;
    return true;
}

static void destroy_node_recursive(im_tree *tree, im_node *node) {
    if (!node) return;
    for (uint32_t i = 0; i < node->child_count; i++) {
        destroy_node_recursive(tree, node->children[i]);
    }
    if (node->children) {
        tree->alloc.free(tree->alloc.ctx, node->children, (size_t)node->child_cap * sizeof(im_node *));
    }
    if (node->rows) {
        tree->alloc.free(tree->alloc.ctx, node->rows, (size_t)node->row_count * sizeof(im_grid_def));
    }
    if (node->cols) {
        tree->alloc.free(tree->alloc.ctx, node->cols, (size_t)node->col_count * sizeof(im_grid_def));
    }
    if (node->res_overrides) {
        tree->alloc.free(tree->alloc.ctx, node->res_overrides, (size_t)node->res_override_cap * sizeof(im_resource_override));
    }
    if (node->paint_order_cache) {
        tree->alloc.free(tree->alloc.ctx, node->paint_order_cache, (size_t)node->paint_order_cap * sizeof(im_node *));
    }
    for (int s = 0; s < IM_REL_COUNT; s++) {
        if (node->rel_target[s]) {
            tree->alloc.free(tree->alloc.ctx, node->rel_target[s], node->rel_target_cap[s]);
            node->rel_target[s] = NULL;
            node->rel_target_cap[s] = 0u;
        }
    }
    tree->alloc.free(tree->alloc.ctx, node, sizeof(im_node));
    if (tree->node_count > 0) tree->node_count--;
}

static bool notify_tree_observers(im_tree *tree, im_node *node, im_tree_obs_kind kind);
static void mark_subtree_destroying(im_tree *tree, im_node *node);

void im_tree_destroy(im_tree *tree) {
    if (!tree || tree->destroying) return;
    tree->destroying = true;
    for (uint32_t ns = 0; ns < IM_TREE_MAX_NOTIFY_DEPTH; ns++) {
        tree->notifying_stack[ns] = NULL;
    }
    tree->replacing_node = NULL;
    tree->replacing_new = NULL;
    tree->has_pending_repositions = false;
    if (tree->root) {
        im_node *root = tree->root;
        /* Detach tree->root and mark the whole tree destroying BEFORE IM_TREE_OBS_DESTROY dispatch
           so neither re-entrant im_tree_destroy(tree) nor im_tree_destroy_subtree(tree, root)
           can double-free root out from under later observers (even at max nesting depth). */
        tree->root = NULL;
        mark_subtree_destroying(tree, root);
        notify_tree_observers(tree, root, IM_TREE_OBS_DESTROY);
        destroy_node_recursive(tree, root);
    }
    /* Notify observers that the tree itself is tearing down (node == NULL) so retained tree pointers detach. */
    notify_tree_observers(tree, NULL, IM_TREE_OBS_DESTROY);
    tree->observer_count = 0u;
    tree->notifying_depth = 0u;
    tree->next_node_uid = 0u;
    for (uint32_t i = 0; i < IM_TREE_MAX_OBSERVERS; i++) {
        tree->observers[i].fn = NULL;
        tree->observers[i].ctx = NULL;
    }
    tree->destroying = false;
}

im_node *im_tree_create_node(im_tree *tree, im_element_kind kind, const char *name) {
    if (!tree || !tree->alloc.alloc) return NULL;
    im_node *node = (im_node *)tree->alloc.alloc(tree->alloc.ctx, sizeof(im_node));
    if (!node) return NULL;
    zero_bytes(node, sizeof(im_node));
    node->kind = kind;
    node->name = name;
    node->width = IM_FIXED_AUTO;
    node->height = IM_FIXED_AUTO;
    node->min_width = 0;
    node->min_height = 0;
    node->max_width = IM_FIXED_INF;
    node->max_height = IM_FIXED_INF;
    node->h_align = IM_ALIGN_STRETCH;
    node->v_align = IM_ALIGN_STRETCH;
    node->h_content_align = IM_ALIGN_STRETCH;
    node->default_h_content_align = IM_ALIGN_STRETCH;
    node->v_content_align = IM_ALIGN_STRETCH;
    node->default_v_content_align = IM_ALIGN_STRETCH;
    if (kind == IM_ELEM_BUTTON) {
        node->h_content_align = IM_ALIGN_CENTER;
        node->default_h_content_align = IM_ALIGN_CENTER;
        node->v_content_align = IM_ALIGN_CENTER;
        node->default_v_content_align = IM_ALIGN_CENTER;
    }
    node->visibility = IM_VIS_VISIBLE;
    node->owner_tree = tree;
    node->node_uid = ++tree->next_node_uid;
    node->is_enabled = true;
    node->is_tab_stop = (kind == IM_ELEM_BUTTON);
    node->is_hit_test_visible = true;
    node->tab_index = INT32_MAX;
    node->tab_navigation = IM_TAB_NAV_LOCAL;
    node->xy_focus_navigation = IM_XY_FOCUS_AUTO;
    node->focus_state = IM_FOCUS_UNFOCUSED;
    im_node_init_focus_visual(node);
    if (kind == IM_ELEM_BUTTON) {
        node->corner_radius = (im_radii){ 4 * IM_ONE, 4 * IM_ONE, 4 * IM_ONE, 4 * IM_ONE };
    }
    node->opacity = IM_ONE;
    node->base_opacity = IM_ONE;
    node->transition_opacity = IM_ONE;
    node->flow_direction = IM_FLOW_LTR;
    node->use_layout_rounding = true;
    node->orientation = (kind == IM_ELEM_WRAP_PANEL) ? IM_ORIENT_HORIZONTAL : IM_ORIENT_VERTICAL;
    node->grid_row_span = 1;
    node->grid_col_span = 1;
    node->viewbox_stretch = IM_STRETCH_UNIFORM;
    node->viewbox_stretch_dir = IM_STRETCH_DIR_BOTH;
    node->item_width = IM_FIXED_AUTO;
    node->item_height = IM_FIXED_AUTO;
    node->max_rows_or_cols = -1;
    node->h_children_align = IM_ALIGN_START;
    node->v_children_align = IM_ALIGN_START;
    node->vswg_row_span = 1;
    node->vswg_col_span = 1;
    /* Pinned WinUI DependencyProperty.cpp:151 sets Shape.StrokeThickness default to 1.0. */
    node->path_stroke_thickness = IM_ONE;
    node->path_eff_stroke_thickness = IM_ONE;
    node->foreground_brush = IM_BRUSH_COUNT;
    node->measure_dirty = true;
    node->arrange_dirty = true;
    tree->node_count++;
    return node;
}

static void record_detached_damage(im_tree *tree, im_node *node) {
    if (!tree || !node) return;
    if (node->had_prev_rect) {
        if (tree->pending_damage_count < IM_TREE_PENDING_DAMAGE_CAP) {
            tree->pending_damage[tree->pending_damage_count++] = node->prev_absolute_rect;
        } else {
            tree->pending_damage_overflow = true;
        }
        node->had_prev_rect = false;
        node->prev_absolute_rect = (im_rect){0, 0, 0, 0};
    }
    if (node->had_prev_device_rect) {
        if (tree->pending_dev_damage_count < IM_TREE_PENDING_DAMAGE_CAP) {
            int32_t *dst = tree->pending_dev_damage[tree->pending_dev_damage_count++];
            dst[0] = node->prev_dev_left;
            dst[1] = node->prev_dev_top;
            dst[2] = node->prev_dev_right;
            dst[3] = node->prev_dev_bottom;
        } else {
            tree->pending_damage_overflow = true;
        }
        node->had_prev_device_rect = false;
        node->prev_dev_left = node->prev_dev_top = node->prev_dev_right = node->prev_dev_bottom = 0;
    }
    for (uint32_t i = 0; i < node->child_count; i++) {
        record_detached_damage(tree, node->children[i]);
    }
}

static bool notify_tree_observers(im_tree *tree, im_node *node, im_tree_obs_kind kind) {
    if (!tree || !node || (kind != IM_TREE_OBS_DESTROY && node->destroying)) return false;
    im_tree_observer snap[IM_TREE_MAX_OBSERVERS];
    uint32_t count = tree->observer_count;
    if (count > IM_TREE_MAX_OBSERVERS) count = IM_TREE_MAX_OBSERVERS;
    for (uint32_t i = 0; i < count; i++) snap[i] = tree->observers[i];
    if (tree->notifying_depth >= IM_TREE_MAX_NOTIFY_DEPTH) {
        /* Never suppress IM_TREE_OBS_DESTROY cleanup even at max nesting depth! */
        if (kind == IM_TREE_OBS_DESTROY) {
            for (uint32_t i = 0; i < count; i++) {
                if (snap[i].fn) snap[i].fn(tree, node, kind, snap[i].ctx);
            }
        }
        return false;
    }
    uint32_t slot = tree->notifying_depth++;
    tree->notifying_stack[slot] = node;
    for (uint32_t i = 0; i < count; i++) {
        if (tree->notifying_stack[slot] != node) {
            if (tree->notifying_depth > slot) tree->notifying_depth = slot;
            return false; /* An observer (direct, nested, or whole-tree destroy) destroyed node. */
        }
        if (snap[i].fn) snap[i].fn(tree, node, kind, snap[i].ctx);
    }
    bool survived = (tree->notifying_stack[slot] == node && !node->destroying);
    tree->notifying_stack[slot] = NULL;
    if (tree->notifying_depth > slot) tree->notifying_depth = slot;
    return survived;
}

static void detach_external_templated_parents(im_node *subtree_root, im_node *cur);

static void unlink_child_silent(im_tree *tree, im_node *parent, im_node *child) {
    if (!parent || !child || child->parent != parent) return;
    for (uint32_t i = 0; i < parent->child_count; i++) {
        if (parent->children[i] == child) {
            if (tree) record_detached_damage(tree, child);
            for (uint32_t j = i; j + 1u < parent->child_count; j++) {
                parent->children[j] = parent->children[j + 1u];
            }
            parent->child_count--;
            parent->paint_order_dirty = true;
            parent->paint_order_cached = false;
            child->parent = NULL;
            detach_external_templated_parents(child, child);
            if (parent->kind == IM_ELEM_VIEWBOX) {
                parent->has_viewbox_transform = false;
                im_tree_invalidate_paint(parent);
            }
            im_tree_invalidate_measure(parent);
            return;
        }
    }
}

static void mark_subtree_destroying(im_tree *tree, im_node *node) {
    if (!node) return;
    if (tree) {
        if (tree->replacing_node == node) tree->replacing_node = NULL;
        if (tree->replacing_new == node) tree->replacing_new = NULL;
        for (uint32_t ns = 0; ns < tree->notifying_depth; ns++) {
            if (tree->notifying_stack[ns] == node) tree->notifying_stack[ns] = NULL;
        }
    }
    node->reposition_pending = false;
    node->destroying = true;
    for (uint32_t i = 0; i < node->child_count; i++) {
        mark_subtree_destroying(tree, node->children[i]);
    }
}

void im_tree_destroy_subtree(im_tree *tree, im_node *node) {
    if (!tree || !node || node->destroying) return;
    mark_subtree_destroying(tree, node);
    if (node->parent) {
        unlink_child_silent(tree, node->parent, node);
    } else if (tree->root == node) {
        record_detached_damage(tree, node);
        tree->root = NULL;
    } else {
        record_detached_damage(tree, node);
    }
    notify_tree_observers(tree, node, IM_TREE_OBS_DESTROY);
    destroy_node_recursive(tree, node);
}

static bool ensure_child_capacity(im_tree *tree, im_node *parent, uint32_t needed) {
    if (needed <= parent->child_cap) return true;
    uint32_t new_cap = parent->child_cap == 0 ? 4u : parent->child_cap;
    while (new_cap < needed) {
        if (new_cap > (UINT32_MAX / 2u)) return false;
        new_cap *= 2u;
    }
    if ((size_t)new_cap > (SIZE_MAX / sizeof(im_node *))) return false;
    size_t old_bytes = (size_t)parent->child_cap * sizeof(im_node *);
    size_t new_bytes = (size_t)new_cap * sizeof(im_node *);
    im_node **buf = (im_node **)tree->alloc.realloc(tree->alloc.ctx, parent->children, old_bytes, new_bytes);
    if (!buf) return false;
    parent->children = buf;
    parent->child_cap = new_cap;
    return true;
}

static bool is_ancestor(const im_node *ancestor, const im_node *node) {
    for (const im_node *cur = node; cur != NULL; cur = cur->parent) {
        if (cur == ancestor) return true;
    }
    return false;
}

static bool is_in_subtree(const im_node *root, const im_node *target) {
    if (!root || !target) return false;
    if (root == target) return true;
    for (uint32_t i = 0; i < root->child_count; i++) {
        if (is_in_subtree(root->children[i], target)) return true;
    }
    return false;
}

static void detach_external_templated_parents(im_node *subtree_root, im_node *node) {
    if (!node) return;
    if (node->templated_parent && !is_in_subtree(subtree_root, node->templated_parent)) {
        node->templated_parent = NULL;
        im_tree_invalidate_measure(node);
    }
    for (uint32_t i = 0; i < node->child_count; i++) {
        detach_external_templated_parents(subtree_root, node->children[i]);
    }
}

bool im_tree_insert_child(im_tree *tree, im_node *parent, uint32_t index, im_node *child) {
    if (!tree || !parent || !child || child->parent != NULL || child == parent) return false;
    if (parent->kind == IM_ELEM_VIEWBOX && parent->child_count >= 1u) return false;
    if (is_ancestor(child, parent)) return false;
    if (index > parent->child_count) return false;
    if (parent->child_count == UINT32_MAX) return false;
    if (!ensure_child_capacity(tree, parent, parent->child_count + 1u)) return false;
    for (uint32_t i = parent->child_count; i > index; i--) {
        parent->children[i] = parent->children[i - 1u];
    }
    parent->children[index] = child;
    parent->child_count++;
    parent->paint_order_dirty = true;
    parent->paint_order_cached = false;
    child->parent = parent;
    im_tree_invalidate_measure(parent);
    notify_tree_observers(tree, child, IM_TREE_OBS_INSERT);
    return true;
}

bool im_tree_append_child(im_tree *tree, im_node *parent, im_node *child) {
    if (!parent) return false;
    return im_tree_insert_child(tree, parent, parent->child_count, child);
}

bool im_tree_remove_child(im_tree *tree, im_node *parent, im_node *child) {
    if (!parent || !child || child->parent != parent) return false;
    for (uint32_t i = 0; i < parent->child_count; i++) {
        if (parent->children[i] == child) {
            if (tree) {
                record_detached_damage(tree, child);
            }
            for (uint32_t j = i; j + 1u < parent->child_count; j++) {
                parent->children[j] = parent->children[j + 1u];
            }
            parent->child_count--;
            parent->paint_order_dirty = true;
            parent->paint_order_cached = false;
            child->parent = NULL;
            detach_external_templated_parents(child, child);
            if (parent->kind == IM_ELEM_VIEWBOX) {
                parent->has_viewbox_transform = false;
                im_tree_invalidate_paint(parent);
            }
            im_tree_invalidate_measure(parent);
            /* Notify observers LAST so an observer callback that destroys child cannot invalidate our state. */
            if (tree) {
                im_node *prev_replacing = tree->replacing_node;
                tree->replacing_node = child;
                child->detached_from_parent = parent;
                notify_tree_observers(tree, child, IM_TREE_OBS_DETACH);
                if (tree->replacing_node == child) child->detached_from_parent = NULL;
                tree->replacing_node = prev_replacing;
            }
            return true;
        }
    }
    return false;
}

im_node *im_tree_replace_child(im_tree *tree, im_node *parent, uint32_t index, im_node *replacement) {
    if (!parent || !replacement || replacement->parent != NULL || replacement == parent) return NULL;
    if (is_ancestor(replacement, parent)) return NULL;
    if (index >= parent->child_count) return NULL;
    im_node *old = parent->children[index];
    if (tree) {
        record_detached_damage(tree, old);
    }
    old->parent = NULL;
    detach_external_templated_parents(old, old);
    parent->children[index] = replacement;
    parent->paint_order_dirty = true;
    parent->paint_order_cached = false;
    replacement->parent = parent;
    im_tree_invalidate_measure(parent);
    /* Notify observers LAST; track both old and replacement so destructive detach callbacks never cause UAF. */
    if (tree) {
        im_node *prev_replacing = tree->replacing_node;
        im_node *prev_new = tree->replacing_new;
        tree->replacing_node = old;
        tree->replacing_new = replacement;
        old->detached_from_parent = parent;
        notify_tree_observers(tree, old, IM_TREE_OBS_DETACH);
        im_node *survived = (tree->replacing_node == old) ? old : NULL;
        if (survived) survived->detached_from_parent = NULL;
        bool new_survived = (tree->replacing_new == replacement && !replacement->destroying && replacement->parent == parent);
        tree->replacing_node = prev_replacing;
        tree->replacing_new = prev_new;
        if (new_survived) {
            notify_tree_observers(tree, replacement, IM_TREE_OBS_REPLACE);
        }
        return survived;
    }
    return old;
}

im_node *im_tree_find_by_name(im_node *root, const char *name) {
    if (!root || !name) return NULL;
    if (root->name && str_eq(root->name, name)) return root;
    for (uint32_t i = 0; i < root->child_count; i++) {
        im_node *found = im_tree_find_by_name(root->children[i], name);
        if (found) return found;
    }
    return NULL;
}

void im_tree_invalidate_measure(im_node *node) {
    im_node *cur = node;
    while (cur) {
        bool already = cur->measure_dirty && cur->arrange_dirty;
        cur->measure_dirty = true;
        cur->arrange_dirty = true;
        if (already) break;
        cur = cur->parent;
    }
}

void im_tree_invalidate_arrange(im_node *node) {
    im_node *cur = node;
    while (cur) {
        if (cur->arrange_dirty) break;
        cur->arrange_dirty = true;
        cur = cur->parent;
    }
}

void im_tree_invalidate_paint(im_node *node) {
    if (!node) return;
    node->paint_dirty = true;
}

static void mark_subtree_paint_dirty(im_node *node) {
    if (!node) return;
    node->paint_dirty = true;
    for (uint32_t i = 0; i < node->child_count; i++) {
        mark_subtree_paint_dirty(node->children[i]);
    }
}

static void queue_subtree_focus_visual_damage(im_node *node) {
    if (!node) return;
    if (node->owner_tree && node->focus_state == IM_FOCUS_KEYBOARD) {
        im_rect fv;
        if (im_node_focus_visual_bounds(node, &fv)) {
            im_tree_queue_damage(node->owner_tree, fv);
        }
    }
    for (uint32_t i = 0; i < node->child_count; i++) {
        queue_subtree_focus_visual_damage(node->children[i]);
    }
}

void im_node_set_render_transform(im_node *node, const im_transform *transform, im_fixed origin_x, im_fixed origin_y) {
    if (!node || !transform) return;
    queue_subtree_focus_visual_damage(node);
    node->has_render_transform = true;
    node->render_transform = *transform;
    node->render_transform_origin_x = origin_x;
    node->render_transform_origin_y = origin_y;
    queue_subtree_focus_visual_damage(node);
    mark_subtree_paint_dirty(node);
}

void im_node_set_paint_outset(im_node *node, im_thickness outset) {
    if (!node) return;
    if (outset.left < 0) outset.left = 0;
    if (outset.top < 0) outset.top = 0;
    if (outset.right < 0) outset.right = 0;
    if (outset.bottom < 0) outset.bottom = 0;
    if (thickness_eq(node->paint_outset, outset)) return;
    node->paint_outset = outset;
    node->paint_dirty = true;
}

void im_node_clear_render_transform(im_node *node) {
    if (!node) return;
    if (!node->has_render_transform) return;
    queue_subtree_focus_visual_damage(node);
    node->has_render_transform = false;
    node->render_transform = (im_transform){IM_TR_ONE, 0, 0, IM_TR_ONE, 0, 0};
    queue_subtree_focus_visual_damage(node);
    mark_subtree_paint_dirty(node);
}

static void invalidate_template_bindings(im_node *root, im_node *templated_parent, uint32_t bit) {
    if (!root) return;
    if (root->templated_parent == templated_parent && (root->bind_mask & bit)) {
        im_tree_invalidate_measure(root);
    }
    for (uint32_t i = 0; i < root->child_count; i++) {
        invalidate_template_bindings(root->children[i], templated_parent, bit);
    }
}

static bool set_grid_defs(im_tree *tree, im_grid_def **dst, uint32_t *dst_count, const im_grid_def *defs, uint32_t count) {
    if (!tree || !dst || !dst_count) return false;
    if (count > 0 && !defs) return false;
    if ((size_t)count > (SIZE_MAX / sizeof(im_grid_def))) return false;
    im_grid_def *buf = NULL;
    if (count > 0) {
        buf = (im_grid_def *)tree->alloc.alloc(tree->alloc.ctx, (size_t)count * sizeof(im_grid_def));
        if (!buf) return false;
        copy_bytes(buf, defs, (size_t)count * sizeof(im_grid_def));
        for (uint32_t i = 0; i < count; i++) {
            if (buf[i].max_size == 0 && defs[i].max_size == 0) {
                /* Keep explicit 0 max_size; callers set IM_FIXED_INF for unbounded. */
            }
        }
    }
    if (*dst) {
        tree->alloc.free(tree->alloc.ctx, *dst, (size_t)(*dst_count) * sizeof(im_grid_def));
    }
    *dst = buf;
    *dst_count = count;
    return true;
}

bool im_tree_set_grid_rows(im_tree *tree, im_node *grid, const im_grid_def *defs, uint32_t count) {
    if (!tree || !grid) return false;
    if (!set_grid_defs(tree, &grid->rows, &grid->row_count, defs, count)) return false;
    im_tree_invalidate_measure(grid);
    return true;
}

bool im_tree_set_grid_cols(im_tree *tree, im_node *grid, const im_grid_def *defs, uint32_t count) {
    if (!tree || !grid) return false;
    if (!set_grid_defs(tree, &grid->cols, &grid->col_count, defs, count)) return false;
    im_tree_invalidate_measure(grid);
    return true;
}

void im_node_set_size(im_node *node, im_fixed width, im_fixed height) {
    if (!node) return;
    bool changed = false;
    node->local_mask |= (IM_PBIT_WIDTH | IM_PBIT_HEIGHT);
    if (node->state_mask & IM_SBIT_WIDTH) {
        node->base_width = width;
    } else if (node->width != width) {
        node->width = width;
        changed = true;
    }
    if (node->state_mask & IM_SBIT_HEIGHT) {
        node->base_height = height;
    } else if (node->height != height) {
        node->height = height;
        changed = true;
    }
    if (changed) im_tree_invalidate_measure(node);
}

void im_node_set_min_max(im_node *node, im_fixed min_w, im_fixed min_h, im_fixed max_w, im_fixed max_h) {
    if (!node) return;
    node->local_mask |= (IM_PBIT_MIN_WIDTH | IM_PBIT_MIN_HEIGHT | IM_PBIT_MAX_WIDTH | IM_PBIT_MAX_HEIGHT);
    if (node->min_width == min_w && node->min_height == min_h &&
        node->max_width == max_w && node->max_height == max_h) return;
    node->min_width = min_w;
    node->min_height = min_h;
    node->max_width = max_w;
    node->max_height = max_h;
    im_tree_invalidate_measure(node);
}

void im_node_set_intrinsic_size(im_node *node, im_fixed width, im_fixed height) {
    if (!node) return;
    if (node->intrinsic_width == width && node->intrinsic_height == height) return;
    node->intrinsic_width = width;
    node->intrinsic_height = height;
    im_tree_invalidate_measure(node);
}

void im_node_set_margin(im_node *node, im_thickness margin) {
    if (!node) return;
    node->local_mask |= IM_PBIT_MARGIN;
    if (node->state_mask & IM_SBIT_MARGIN) {
        node->base_margin = margin;
        return;
    }
    if (thickness_eq(node->margin, margin)) return;
    node->margin = margin;
    im_tree_invalidate_measure(node);
}

void im_node_set_padding(im_node *node, im_thickness padding) {
    if (!node) return;
    bool was_local = (node->local_mask & IM_PBIT_PADDING) != 0;
    if (was_local && thickness_eq(node->padding, padding)) return;
    node->padding = padding;
    node->local_mask |= IM_PBIT_PADDING;
    im_tree_invalidate_measure(node);
    invalidate_template_bindings(node, node, IM_PBIT_PADDING);
}

void im_node_clear_padding(im_node *node) {
    if (!node || !(node->local_mask & IM_PBIT_PADDING)) return;
    node->local_mask &= ~IM_PBIT_PADDING;
    node->padding = node->default_padding;
    im_tree_invalidate_measure(node);
    invalidate_template_bindings(node, node, IM_PBIT_PADDING);
}

void im_node_set_border_thickness(im_node *node, im_thickness thickness) {
    if (!node) return;
    bool was_local = (node->local_mask & IM_PBIT_BORDER_THICKNESS) != 0;
    if (node->state_mask & IM_SBIT_BORDER_THICKNESS) {
        node->base_border_thickness = thickness;
        node->local_mask |= IM_PBIT_BORDER_THICKNESS;
        return;
    }
    if (was_local && thickness_eq(node->border_thickness, thickness)) return;
    node->border_thickness = thickness;
    node->local_mask |= IM_PBIT_BORDER_THICKNESS;
    im_tree_invalidate_measure(node);
    invalidate_template_bindings(node, node, IM_PBIT_BORDER_THICKNESS);
}

void im_node_clear_border_thickness(im_node *node) {
    if (!node || !(node->local_mask & IM_PBIT_BORDER_THICKNESS)) return;
    node->local_mask &= ~IM_PBIT_BORDER_THICKNESS;
    if (node->state_mask & IM_SBIT_BORDER_THICKNESS) {
        node->base_border_thickness = node->default_border_thickness;
        return;
    }
    node->border_thickness = node->default_border_thickness;
    im_tree_invalidate_measure(node);
    invalidate_template_bindings(node, node, IM_PBIT_BORDER_THICKNESS);
}

void im_node_set_alignment(im_node *node, im_align h_align, im_align v_align) {
    if (!node) return;
    bool changed = false;
    if (node->state_mask & IM_SBIT_H_ALIGN) {
        node->base_h_align = h_align;
    } else if (node->h_align != h_align) {
        node->h_align = h_align;
        changed = true;
    }
    if (node->state_mask & IM_SBIT_V_ALIGN) {
        node->base_v_align = v_align;
    } else if (node->v_align != v_align) {
        node->v_align = v_align;
        changed = true;
    }
    if (changed) im_tree_invalidate_arrange(node);
}

void im_node_set_content_alignment(im_node *node, im_align h_align, im_align v_align) {
    if (!node) return;
    bool h_local = (node->local_mask & IM_PBIT_H_CONTENT_ALIGN) != 0;
    bool v_local = (node->local_mask & IM_PBIT_V_CONTENT_ALIGN) != 0;
    if (h_local && v_local && node->h_content_align == h_align && node->v_content_align == v_align) return;
    node->h_content_align = h_align;
    node->v_content_align = v_align;
    node->local_mask |= (IM_PBIT_H_CONTENT_ALIGN | IM_PBIT_V_CONTENT_ALIGN);
    im_tree_invalidate_measure(node);
    invalidate_template_bindings(node, node, IM_PBIT_H_CONTENT_ALIGN | IM_PBIT_V_CONTENT_ALIGN);
}

void im_node_clear_content_alignment(im_node *node) {
    if (!node) return;
    if (!(node->local_mask & (IM_PBIT_H_CONTENT_ALIGN | IM_PBIT_V_CONTENT_ALIGN))) return;
    node->local_mask &= ~(IM_PBIT_H_CONTENT_ALIGN | IM_PBIT_V_CONTENT_ALIGN);
    node->h_content_align = node->default_h_content_align;
    node->v_content_align = node->default_v_content_align;
    im_tree_invalidate_measure(node);
    invalidate_template_bindings(node, node, IM_PBIT_H_CONTENT_ALIGN | IM_PBIT_V_CONTENT_ALIGN);
}

void im_node_set_visibility(im_node *node, im_visibility visibility) {
    if (!node) return;
    if (node->state_mask & IM_SBIT_VISIBILITY) {
        node->base_visibility = visibility;
        return;
    }
    if (node->visibility == visibility) return;
    if (visibility == IM_VIS_COLLAPSED) {
        queue_subtree_focus_visual_damage(node);
    }
    node->visibility = visibility;
    im_tree_invalidate_measure(node);
    if (visibility == IM_VIS_COLLAPSED && node->owner_tree) {
        notify_tree_observers(node->owner_tree, node, IM_TREE_OBS_STATE_CHANGE);
    }
}

void im_tree_add_pending_dev_damage(im_tree *tree, int32_t left, int32_t top, int32_t right, int32_t bottom) {
    if (!tree || left >= right || top >= bottom) return;
    if (tree->pending_dev_damage_count < IM_TREE_PENDING_DAMAGE_CAP) {
        uint32_t idx = tree->pending_dev_damage_count++;
        tree->pending_dev_damage[idx][0] = left;
        tree->pending_dev_damage[idx][1] = top;
        tree->pending_dev_damage[idx][2] = right;
        tree->pending_dev_damage[idx][3] = bottom;
    } else {
        tree->pending_damage_overflow = true;
    }
}

bool im_tree_add_observer(im_tree *tree, im_tree_observer_fn fn, IM_CONTEXT void *ctx) {
    if (!tree || !fn) return false;
    for (uint32_t i = 0; i < tree->observer_count; i++) {
        if (tree->observers[i].fn == fn && tree->observers[i].ctx == ctx) return true;
    }
    if (tree->observer_count >= IM_TREE_MAX_OBSERVERS) return false;
    tree->observers[tree->observer_count].fn = fn;
    tree->observers[tree->observer_count].ctx = ctx;
    tree->observer_count++;
    return true;
}

void im_tree_remove_observer(im_tree *tree, im_tree_observer_fn fn, IM_CONTEXT void *ctx) {
    if (!tree || !fn) return;
    for (uint32_t i = 0; i < tree->observer_count; i++) {
        if (tree->observers[i].fn == fn && tree->observers[i].ctx == ctx) {
            for (uint32_t j = i; j + 1u < tree->observer_count; j++) {
                tree->observers[j] = tree->observers[j + 1u];
            }
            tree->observer_count--;
            tree->observers[tree->observer_count].fn = NULL;
            tree->observers[tree->observer_count].ctx = NULL;
            return;
        }
    }
}

void im_tree_queue_reposition(im_tree *tree, im_node *node) {
    if (!tree || !node || node->destroying) return;
    node->reposition_pending = true;
    tree->has_pending_repositions = true;
}

static im_node *find_next_reposition_pending(im_node *cur) {
    if (!cur || cur->destroying) return NULL;
    if (cur->reposition_pending) return cur;
    for (uint32_t i = 0; i < cur->child_count; i++) {
        im_node *found = find_next_reposition_pending(cur->children[i]);
        if (found) return found;
    }
    return NULL;
}

void im_tree_flush_repositions(im_tree *tree) {
    if (!tree || !tree->has_pending_repositions) return;
    tree->has_pending_repositions = false;
    for (;;) {
        im_node *n = find_next_reposition_pending(tree->root);
        if (!n) break;
        n->reposition_pending = false;
        (void)notify_tree_observers(tree, n, IM_TREE_OBS_REPOSITION);
    }
}

void im_node_set_enabled(im_node *node, bool enabled) {
    if (!node || node->is_enabled == enabled) return;
    node->is_enabled = enabled;
    im_tree_invalidate_paint(node);
    if (!enabled && node->owner_tree) {
        notify_tree_observers(node->owner_tree, node, IM_TREE_OBS_STATE_CHANGE);
    }
}

void im_node_set_tab_stop(im_node *node, bool is_tab_stop) {
    if (!node || node->is_tab_stop == is_tab_stop) return;
    node->is_tab_stop = is_tab_stop;
    if (!is_tab_stop && node->owner_tree) {
        notify_tree_observers(node->owner_tree, node, IM_TREE_OBS_STATE_CHANGE);
    }
}

void im_node_set_hit_test_visible(im_node *node, bool visible) {
    if (!node || node->is_hit_test_visible == visible) return;
    node->is_hit_test_visible = visible;
    if (!visible && node->owner_tree) {
        notify_tree_observers(node->owner_tree, node, IM_TREE_OBS_STATE_CHANGE);
    }
}

void im_node_set_tab_index(im_node *node, int32_t tab_index) {
    if (!node) return;
    node->tab_index = tab_index;
}

void im_node_set_tab_navigation(im_node *node, im_tab_navigation mode) {
    if (!node) return;
    node->tab_navigation = (uint8_t)mode;
}

void im_node_set_xy_focus_navigation(im_node *node, im_xy_focus_nav mode) {
    if (!node) return;
    node->xy_focus_navigation = (uint8_t)mode;
}

void im_node_set_xy_focus_strategy(im_node *node, im_xy_focus_strategy strategy) {
    if (!node) return;
    node->xy_focus_strategy = (uint8_t)strategy;
}

void im_node_set_access_key(im_node *node, const char *key) {
    if (!node) return;
    for (size_t i = 0; i < sizeof(node->access_key); i++) node->access_key[i] = '\0';
    if (!key) return;
    /* Copy whole UTF-8 scalars up to WinUI AccessKey.h MAX_ACCESS_KEY_LENGTH = 6 UTF-16 code units. */
    size_t i = 0;
    uint32_t utf16_units = 0;
    while (key[i]) {
        uint8_t b0 = (uint8_t)key[i];
        size_t slen = 1u;
        if ((b0 & 0xE0u) == 0xC0u) slen = 2u;
        else if ((b0 & 0xF0u) == 0xE0u) slen = 3u;
        else if ((b0 & 0xF8u) == 0xF0u) slen = 4u;
        bool valid = true;
        for (size_t k = 1u; k < slen; k++) {
            if (((uint8_t)key[i + k] & 0xC0u) != 0x80u) { valid = false; break; }
        }
        if (!valid) slen = 1u;
        uint32_t units = (slen == 4u) ? 2u : 1u;
        if (utf16_units + units > 6u || i + slen >= sizeof(node->access_key)) break;
        for (size_t k = 0u; k < slen; k++) {
            node->access_key[i + k] = key[i + k];
        }
        i += slen;
        utf16_units += units;
    }
    node->access_key[i] = '\0';
}

void im_tree_queue_damage(im_tree *tree, im_rect rect) {
    if (!tree || rect.right <= rect.left || rect.bottom <= rect.top) return;
    if (tree->pending_damage_count < IM_TREE_PENDING_DAMAGE_CAP) {
        tree->pending_damage[tree->pending_damage_count++] = rect;
    } else {
        tree->pending_damage_overflow = true;
    }
}

static void queue_focus_visual_damage(im_node *node) {
    if (!node || !node->owner_tree) return;
    if (node->focus_state != IM_FOCUS_KEYBOARD) return;
    im_rect fv;
    if (im_node_focus_visual_bounds(node, &fv)) {
        im_tree_queue_damage(node->owner_tree, fv);
    }
}

void im_node_set_use_system_focus_visuals(im_node *node, bool use_visuals) {
    if (!node || node->use_system_focus_visuals == use_visuals) return;
    queue_focus_visual_damage(node);
    node->use_system_focus_visuals = use_visuals;
    queue_focus_visual_damage(node);
    im_tree_invalidate_paint(node);
}

void im_node_set_corner_radius(im_node *node, im_radii radii) {
    if (!node) return;
    queue_focus_visual_damage(node);
    node->has_corner_radius = true;
    node->corner_radius = radii;
    queue_focus_visual_damage(node);
    im_tree_invalidate_paint(node);
}

void im_node_set_focus_visual_margin(im_node *node, im_thickness margin) {
    if (!node) return;
    queue_focus_visual_damage(node);
    node->focus_visual_margin = margin;
    queue_focus_visual_damage(node);
    im_tree_invalidate_paint(node);
}

void im_node_set_focus_visual_thickness(im_node *node, im_thickness primary, im_thickness secondary) {
    if (!node) return;
    queue_focus_visual_damage(node);
    node->focus_visual_primary_thickness = primary;
    node->focus_visual_secondary_thickness = secondary;
    queue_focus_visual_damage(node);
    im_tree_invalidate_paint(node);
}

void im_node_set_focus_visual_brushes(im_node *node, bool has_primary, enum im_brush_id primary,
                                      bool has_secondary, enum im_brush_id secondary) {
    if (!node) return;
    queue_focus_visual_damage(node);
    node->has_focus_primary_brush = has_primary;
    node->focus_primary_brush = primary;
    node->has_focus_secondary_brush = has_secondary;
    node->focus_secondary_brush = secondary;
    queue_focus_visual_damage(node);
    im_tree_invalidate_paint(node);
}

bool im_node_is_effectively_enabled(const im_node *node) {
    if (!node) return false;
    for (const im_node *cur = node; cur != NULL; cur = cur->parent) {
        if (!cur->is_enabled) return false;
    }
    return true;
}

bool im_node_is_effectively_visible(const im_node *node) {
    if (!node) return false;
    for (const im_node *cur = node; cur != NULL; cur = cur->parent) {
        if (cur->visibility == IM_VIS_COLLAPSED) return false;
    }
    return true;
}

bool im_node_is_effectively_hit_test_visible(const im_node *node) {
    if (!node) return false;
    for (const im_node *cur = node; cur != NULL; cur = cur->parent) {
        if (!cur->is_hit_test_visible || !cur->is_enabled || cur->visibility == IM_VIS_COLLAPSED) return false;
    }
    return true;
}

static bool tree_apply_origin_tr(const im_node *node, const im_transform *tr,
                                 im_fixed ox_frac, im_fixed oy_frac, im_transform *out) {
    int64_t w = (int64_t)node->absolute_rect.right - node->absolute_rect.left;
    int64_t h = (int64_t)node->absolute_rect.bottom - node->absolute_rect.top;
    im_fixed ox = (im_fixed)(((int64_t)w * (int64_t)ox_frac + (IM_ONE / 2)) >> 16);
    im_fixed oy = (im_fixed)(((int64_t)h * (int64_t)oy_frac + (IM_ONE / 2)) >> 16);
    im_transform t1 = im_transform_translate(-ox, -oy);
    im_transform t2 = im_transform_translate(ox, oy);
    im_transform tmp;
    if (!im_transform_multiply(&t1, tr, &tmp)) return false;
    return im_transform_multiply(&tmp, &t2, out);
}

static bool tree_transform_local_rect(const im_node *node, im_rect local_rect, im_rect *out_rect) {
    im_transform acc = im_transform_identity();
    if (node->has_render_transform) {
        if (!tree_apply_origin_tr(node, &node->render_transform,
                                  node->render_transform_origin_x, node->render_transform_origin_y, &acc)) {
            return false;
        }
    }
    if (node->has_transition_transform) {
        im_transform ttr, comb;
        if (!tree_apply_origin_tr(node, &node->transition_transform,
                                  node->transition_origin_x, node->transition_origin_y, &ttr)) {
            return false;
        }
        if (!im_transform_multiply(&acc, &ttr, &comb)) return false;
        acc = comb;
    }
    im_transform to_root = im_transform_translate(node->absolute_rect.left, node->absolute_rect.top);
    im_transform tmp;
    if (!im_transform_multiply(&acc, &to_root, &tmp)) return false;
    acc = tmp;
    for (const im_node *anc = node->parent; anc != NULL; anc = anc->parent) {
        if (anc->has_viewbox_transform) {
            im_transform vt1 = im_transform_translate(-anc->absolute_rect.left, -anc->absolute_rect.top);
            im_transform vt2 = im_transform_translate(anc->absolute_rect.left, anc->absolute_rect.top);
            im_transform m1, m2;
            if (!im_transform_multiply(&acc, &vt1, &m1)) return false;
            if (!im_transform_multiply(&m1, &anc->viewbox_transform, &m2)) return false;
            if (!im_transform_multiply(&m2, &vt2, &acc)) return false;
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
    im_fixed xs[4] = { local_rect.left, local_rect.right, local_rect.right, local_rect.left };
    im_fixed ys[4] = { local_rect.top, local_rect.top, local_rect.bottom, local_rect.bottom };
    im_fixed min_x = 0, max_x = 0, min_y = 0, max_y = 0;
    for (int i = 0; i < 4; i++) {
        im_fixed px = 0, py = 0;
        if (!im_transform_point(&acc, xs[i], ys[i], &px, &py)) return false;
        if (i == 0 || px < min_x) min_x = px;
        if (i == 0 || px > max_x) max_x = px;
        if (i == 0 || py < min_y) min_y = py;
        if (i == 0 || py > max_y) max_y = py;
    }
    if (max_x <= min_x || max_y <= min_y) return false;
    out_rect->left = min_x;
    out_rect->top = min_y;
    out_rect->right = max_x;
    out_rect->bottom = max_y;
    return true;
}

bool im_node_focus_visual_bounds(const im_node *node, im_rect *out_rect) {
    if (!node || !out_rect) return false;
    int64_t w = (int64_t)node->absolute_rect.right - (int64_t)node->absolute_rect.left;
    int64_t h = (int64_t)node->absolute_rect.bottom - (int64_t)node->absolute_rect.top;
    if (w <= 0 || h <= 0) return false;
    int64_t ll = (int64_t)node->focus_visual_margin.left;
    int64_t lt = (int64_t)node->focus_visual_margin.top;
    int64_t lr = w - (int64_t)node->focus_visual_margin.right;
    int64_t lb = h - (int64_t)node->focus_visual_margin.bottom;
    if (lr <= ll || lb <= lt) return false;
    if (ll < INT32_MIN) ll = INT32_MIN;
    if (lt < INT32_MIN) lt = INT32_MIN;
    if (lr > INT32_MAX) lr = INT32_MAX;
    if (lb > INT32_MAX) lb = INT32_MAX;
    im_rect local_fv = { (im_fixed)ll, (im_fixed)lt, (im_fixed)lr, (im_fixed)lb };
    if (tree_transform_local_rect(node, local_fv, out_rect)) {
        return true;
    }
    int64_t l = (int64_t)node->absolute_rect.left + ll;
    int64_t t = (int64_t)node->absolute_rect.top + lt;
    int64_t r = (int64_t)node->absolute_rect.left + lr;
    int64_t b = (int64_t)node->absolute_rect.top + lb;
    if (l < INT32_MIN) l = INT32_MIN;
    if (t < INT32_MIN) t = INT32_MIN;
    if (r > INT32_MAX) r = INT32_MAX;
    if (b > INT32_MAX) b = INT32_MAX;
    out_rect->left = (im_fixed)l;
    out_rect->top = (im_fixed)t;
    out_rect->right = (im_fixed)r;
    out_rect->bottom = (im_fixed)b;
    return true;
}

void im_node_set_state_width(im_node *node, bool active, im_fixed width) {
    if (!node) return;
    if (active) {
        if (!(node->state_mask & IM_SBIT_WIDTH)) {
            node->base_width = node->width;
            node->state_mask |= IM_SBIT_WIDTH;
        }
        if (node->width != width) {
            node->width = width;
            im_tree_invalidate_measure(node);
        }
    } else if (node->state_mask & IM_SBIT_WIDTH) {
        node->state_mask &= ~IM_SBIT_WIDTH;
        if (node->width != node->base_width) {
            node->width = node->base_width;
            im_tree_invalidate_measure(node);
        }
    }
}

void im_node_set_state_height(im_node *node, bool active, im_fixed height) {
    if (!node) return;
    if (active) {
        if (!(node->state_mask & IM_SBIT_HEIGHT)) {
            node->base_height = node->height;
            node->state_mask |= IM_SBIT_HEIGHT;
        }
        if (node->height != height) {
            node->height = height;
            im_tree_invalidate_measure(node);
        }
    } else if (node->state_mask & IM_SBIT_HEIGHT) {
        node->state_mask &= ~IM_SBIT_HEIGHT;
        if (node->height != node->base_height) {
            node->height = node->base_height;
            im_tree_invalidate_measure(node);
        }
    }
}

void im_node_set_state_margin(im_node *node, bool active, im_thickness margin) {
    if (!node) return;
    if (active) {
        if (!(node->state_mask & IM_SBIT_MARGIN)) {
            node->base_margin = node->margin;
            node->state_mask |= IM_SBIT_MARGIN;
        }
        if (!thickness_eq(node->margin, margin)) {
            node->margin = margin;
            im_tree_invalidate_measure(node);
        }
    } else if (node->state_mask & IM_SBIT_MARGIN) {
        node->state_mask &= ~IM_SBIT_MARGIN;
        if (!thickness_eq(node->margin, node->base_margin)) {
            node->margin = node->base_margin;
            im_tree_invalidate_measure(node);
        }
    }
}

void im_node_set_state_visibility(im_node *node, bool active, im_visibility visibility) {
    if (!node) return;
    if (active) {
        if (!(node->state_mask & IM_SBIT_VISIBILITY)) {
            node->base_visibility = node->visibility;
            node->state_mask |= IM_SBIT_VISIBILITY;
        }
        if (node->visibility != visibility) {
            if (visibility == IM_VIS_COLLAPSED) {
                queue_subtree_focus_visual_damage(node);
            }
            node->visibility = visibility;
            im_tree_invalidate_measure(node);
            if (visibility == IM_VIS_COLLAPSED && node->owner_tree) {
                notify_tree_observers(node->owner_tree, node, IM_TREE_OBS_STATE_CHANGE);
            }
        }
    } else if (node->state_mask & IM_SBIT_VISIBILITY) {
        node->state_mask &= ~IM_SBIT_VISIBILITY;
        if (node->visibility != node->base_visibility) {
            if (node->base_visibility == IM_VIS_COLLAPSED) {
                queue_subtree_focus_visual_damage(node);
            }
            node->visibility = node->base_visibility;
            im_tree_invalidate_measure(node);
            if (node->visibility == IM_VIS_COLLAPSED && node->owner_tree) {
                notify_tree_observers(node->owner_tree, node, IM_TREE_OBS_STATE_CHANGE);
            }
        }
    }
}

void im_node_set_state_h_align(im_node *node, bool active, im_align align) {
    if (!node) return;
    if (active) {
        if (!(node->state_mask & IM_SBIT_H_ALIGN)) {
            node->base_h_align = node->h_align;
            node->state_mask |= IM_SBIT_H_ALIGN;
        }
        if (node->h_align != align) {
            node->h_align = align;
            im_tree_invalidate_arrange(node);
        }
    } else if (node->state_mask & IM_SBIT_H_ALIGN) {
        node->state_mask &= ~IM_SBIT_H_ALIGN;
        if (node->h_align != node->base_h_align) {
            node->h_align = node->base_h_align;
            im_tree_invalidate_arrange(node);
        }
    }
}

void im_node_set_state_v_align(im_node *node, bool active, im_align align) {
    if (!node) return;
    if (active) {
        if (!(node->state_mask & IM_SBIT_V_ALIGN)) {
            node->base_v_align = node->v_align;
            node->state_mask |= IM_SBIT_V_ALIGN;
        }
        if (node->v_align != align) {
            node->v_align = align;
            im_tree_invalidate_arrange(node);
        }
    } else if (node->state_mask & IM_SBIT_V_ALIGN) {
        node->state_mask &= ~IM_SBIT_V_ALIGN;
        if (node->v_align != node->base_v_align) {
            node->v_align = node->base_v_align;
            im_tree_invalidate_arrange(node);
        }
    }
}

void im_node_set_state_border_thickness(im_node *node, bool active, im_thickness thickness) {
    if (!node) return;
    if (active) {
        if (!(node->state_mask & IM_SBIT_BORDER_THICKNESS)) {
            node->base_border_thickness = node->border_thickness;
            node->state_mask |= IM_SBIT_BORDER_THICKNESS;
        }
        if (!thickness_eq(node->border_thickness, thickness)) {
            node->border_thickness = thickness;
            im_tree_invalidate_measure(node);
        }
    } else if (node->state_mask & IM_SBIT_BORDER_THICKNESS) {
        node->state_mask &= ~IM_SBIT_BORDER_THICKNESS;
        if (!thickness_eq(node->border_thickness, node->base_border_thickness)) {
            node->border_thickness = node->base_border_thickness;
            im_tree_invalidate_measure(node);
        }
    }
}

void im_node_set_flow_direction(im_node *node, im_flow_dir dir) {
    if (!node) return;
    if ((node->local_mask & IM_PBIT_FLOW_DIR) && node->flow_direction == dir) return;
    node->flow_direction = dir;
    node->local_mask |= IM_PBIT_FLOW_DIR;
    im_tree_invalidate_arrange(node);
}

void im_node_set_layout_rounding(im_node *node, bool enabled) {
    if (!node || node->use_layout_rounding == enabled) return;
    node->use_layout_rounding = enabled;
    im_tree_invalidate_measure(node);
}

void im_node_set_stack(im_node *node, im_orientation orientation, im_fixed spacing) {
    if (!node) return;
    node->local_mask |= IM_PBIT_SPACING;
    if (node->orientation == orientation && node->spacing == spacing) return;
    node->orientation = orientation;
    node->spacing = spacing;
    im_tree_invalidate_measure(node);
}

void im_node_set_grid_spacing(im_node *node, im_fixed row_spacing, im_fixed col_spacing) {
    if (!node) return;
    if (node->row_spacing == row_spacing && node->col_spacing == col_spacing) return;
    node->row_spacing = row_spacing;
    node->col_spacing = col_spacing;
    im_tree_invalidate_measure(node);
}

void im_node_set_grid_cell(im_node *node, uint32_t row, uint32_t col, uint32_t row_span, uint32_t col_span) {
    if (!node) return;
    if (row_span == 0) row_span = 1;
    if (col_span == 0) col_span = 1;
    if (node->grid_row == row && node->grid_col == col &&
        node->grid_row_span == row_span && node->grid_col_span == col_span) return;
    node->grid_row = row;
    node->grid_col = col;
    node->grid_row_span = row_span;
    node->grid_col_span = col_span;
    im_tree_invalidate_measure(node);
}

void im_node_set_canvas_pos(im_node *node, im_fixed left, im_fixed top) {
    if (!node) return;
    if (node->canvas_left == left && node->canvas_top == top) return;
    node->canvas_left = left;
    node->canvas_top = top;
    im_tree_invalidate_arrange(node->parent ? node->parent : node);
    im_tree_invalidate_paint(node);
}

void im_node_set_canvas_z(im_node *node, int32_t z_index) {
    if (!node) return;
    if (node->canvas_z == z_index) return;
    node->canvas_z = z_index;
    if (node->parent) {
        node->parent->paint_order_dirty = true;
        node->parent->paint_order_cached = false;
    }
    im_tree_invalidate_paint(node->parent ? node->parent : node);
    im_tree_invalidate_paint(node);
}

static void merge_sort_canvas_z(im_node **arr, im_node **tmp, uint32_t n) {
    for (uint32_t width = 1u; width < n; width <<= 1) {
        for (uint32_t i = 0u; i < n; i += (width << 1)) {
            uint32_t mid = (i + width < n) ? (i + width) : n;
            uint32_t right = (i + (width << 1) < n) ? (i + (width << 1)) : n;
            uint32_t a = i, b = mid, k = i;
            while (a < mid && b < right) {
                if (arr[a]->canvas_z <= arr[b]->canvas_z) tmp[k++] = arr[a++];
                else tmp[k++] = arr[b++];
            }
            while (a < mid) tmp[k++] = arr[a++];
            while (b < right) tmp[k++] = arr[b++];
            for (uint32_t p = i; p < right; p++) arr[p] = tmp[p];
        }
    }
}

im_node *const *im_node_sorted_children(im_node *parent, uint32_t *out_count) {
    if (out_count) *out_count = 0u;
    if (!parent || parent->child_count == 0u) return NULL;
    uint32_t n = parent->child_count;
    if (parent->kind != IM_ELEM_CANVAS || n <= 1u) {
        if (out_count) *out_count = n;
        return parent->children;
    }
    if (!parent->paint_order_dirty) {
        if (out_count) *out_count = n;
        return parent->paint_order_cached ? parent->paint_order_cache : parent->children;
    }
    bool mixed = false;
    int32_t z0 = parent->children[0]->canvas_z;
    for (uint32_t i = 1u; i < n; i++) {
        if (parent->children[i]->canvas_z != z0) { mixed = true; break; }
    }
    if (!mixed) {
        parent->paint_order_dirty = false;
        parent->paint_order_cached = false;
        if (out_count) *out_count = n;
        return parent->children;
    }
    if (!parent->owner_tree || !parent->owner_tree->alloc.alloc || !parent->owner_tree->alloc.free) {
        return NULL;
    }
    im_allocator al = parent->owner_tree->alloc;
    if (parent->paint_order_cap < n) {
        if ((size_t)n > SIZE_MAX / sizeof(im_node *)) return NULL;
        im_node **nc = (im_node **)al.alloc(al.ctx, (size_t)n * sizeof(im_node *));
        if (!nc) return NULL;
        if (parent->paint_order_cache) {
            al.free(al.ctx, parent->paint_order_cache, (size_t)parent->paint_order_cap * sizeof(im_node *));
        }
        parent->paint_order_cache = nc;
        parent->paint_order_cap = n;
    }
    im_node **tmp = (im_node **)al.alloc(al.ctx, (size_t)n * sizeof(im_node *));
    if (!tmp) return NULL;
    for (uint32_t i = 0u; i < n; i++) parent->paint_order_cache[i] = parent->children[i];
    merge_sort_canvas_z(parent->paint_order_cache, tmp, n);
    al.free(al.ctx, tmp, (size_t)n * sizeof(im_node *));
    parent->paint_order_dirty = false;
    parent->paint_order_cached = true;
    if (out_count) *out_count = n;
    return parent->paint_order_cache;
}

uint32_t im_node_paint_order(const im_node *parent, im_node **out_children, uint32_t cap) {
    if (!parent) return 0u;
    uint32_t n = parent->child_count;
    if (!out_children || cap == 0u) return n;
    uint32_t out_n = (n < cap) ? n : cap;
    if (parent->kind != IM_ELEM_CANVAS || n <= 1u) {
        for (uint32_t i = 0; i < out_n; i++) out_children[i] = parent->children[i];
        return n;
    }
    /* Stable ascending sort by canvas_z (ties preserve insertion index). */
    if (out_n == n) {
        for (uint32_t i = 0; i < n; i++) {
            im_node *cur = parent->children[i];
            uint32_t j = i;
            while (j > 0u && out_children[j - 1u]->canvas_z > cur->canvas_z) {
                out_children[j] = out_children[j - 1u];
                j--;
            }
            out_children[j] = cur;
        }
    } else {
        /* Selection of lowest out_n elements in stable Z-order without heap allocation. */
        int32_t prev_z = INT32_MIN;
        uint32_t prev_idx = 0u;
        bool has_prev = false;
        for (uint32_t k = 0; k < out_n; k++) {
            uint32_t best = UINT32_MAX;
            for (uint32_t i = 0; i < n; i++) {
                int32_t zi = parent->children[i]->canvas_z;
                if (has_prev && (zi < prev_z || (zi == prev_z && i <= prev_idx))) continue;
                if (best == UINT32_MAX || zi < parent->children[best]->canvas_z) best = i;
            }
            if (best == UINT32_MAX) break;
            out_children[k] = parent->children[best];
            prev_z = parent->children[best]->canvas_z;
            prev_idx = best;
            has_prev = true;
        }
    }
    return n;
}

void im_node_set_viewbox_stretch(im_node *node, im_stretch stretch, im_stretch_dir dir) {
    if (!node) return;
    if (node->viewbox_stretch == stretch && node->viewbox_stretch_dir == dir) return;
    node->viewbox_stretch = stretch;
    node->viewbox_stretch_dir = dir;
    im_tree_invalidate_measure(node);
    im_tree_invalidate_paint(node);
}

void im_node_set_uniform_grid(im_node *node, uint32_t rows, uint32_t cols, uint32_t first_col) {
    if (!node) return;
    if (node->uniform_rows == rows && node->uniform_cols == cols && node->uniform_first_col == first_col) return;
    node->uniform_rows = rows;
    node->uniform_cols = cols;
    node->uniform_first_col = first_col;
    im_tree_invalidate_measure(node);
}

void im_node_set_wrap_panel(im_node *node, im_orientation orientation, im_fixed item_spacing,
                            im_fixed line_spacing, im_wrap_stretch stretch) {
    if (!node) return;
    if (node->orientation == orientation && node->item_spacing == item_spacing &&
        node->line_spacing == line_spacing && node->wrap_stretch == stretch) return;
    node->orientation = orientation;
    node->item_spacing = item_spacing;
    node->line_spacing = line_spacing;
    node->wrap_stretch = stretch;
    im_tree_invalidate_measure(node);
}

static bool set_rel_name(im_node *node, im_rel_slot slot, const char *src) {
    if (!node || (uint32_t)slot >= (uint32_t)IM_REL_COUNT) return false;
    const char *cur = node->rel_target[slot] ? node->rel_target[slot] : "";
    const char *want = src ? src : "";
    if (str_eq(cur, want)) return true;
    if (want[0] == '\0') {
        if (node->rel_target[slot] && node->owner_tree && node->owner_tree->alloc.free) {
            node->owner_tree->alloc.free(node->owner_tree->alloc.ctx, node->rel_target[slot], node->rel_target_cap[slot]);
        }
        node->rel_target[slot] = NULL;
        node->rel_target_cap[slot] = 0u;
        return true;
    }
    if (!node->owner_tree || !node->owner_tree->alloc.alloc || !node->owner_tree->alloc.free) return false;
    size_t len = 0u;
    while (want[len] != '\0') len++;
    size_t need = len + 1u;
    char *buf = (char *)node->owner_tree->alloc.alloc(node->owner_tree->alloc.ctx, need);
    if (!buf) return false;
    for (size_t i = 0u; i < len; i++) buf[i] = want[i];
    buf[len] = '\0';
    if (node->rel_target[slot]) {
        node->owner_tree->alloc.free(node->owner_tree->alloc.ctx, node->rel_target[slot], node->rel_target_cap[slot]);
    }
    node->rel_target[slot] = buf;
    node->rel_target_cap[slot] = need;
    return true;
}

void im_node_set_relative_target(im_node *node, im_rel_slot slot, const char *target_name) {
    if (!node || (uint32_t)slot >= (uint32_t)IM_REL_COUNT) return;
    const char *cur = node->rel_target[slot] ? node->rel_target[slot] : "";
    const char *want = target_name ? target_name : "";
    if (str_eq(cur, want)) return;
    if (!set_rel_name(node, slot, want)) return;
    im_tree_invalidate_measure(node->parent ? node->parent : node);
}

void im_node_set_relative_panel_flags(im_node *node, uint32_t flags) {
    if (!node) return;
    if (node->rel_panel_flags == flags) return;
    node->rel_panel_flags = flags;
    im_tree_invalidate_measure(node->parent ? node->parent : node);
}

void im_node_set_wrap_grid(im_node *node, im_orientation orientation, im_fixed item_width,
                           im_fixed item_height, int32_t max_rows_or_cols) {
    if (!node) return;
    if (node->orientation == orientation && node->item_width == item_width &&
        node->item_height == item_height && node->max_rows_or_cols == max_rows_or_cols) return;
    node->orientation = orientation;
    node->item_width = item_width;
    node->item_height = item_height;
    node->max_rows_or_cols = max_rows_or_cols;
    im_tree_invalidate_measure(node);
}

void im_node_set_vswg_span(im_node *node, int32_t row_span, int32_t col_span) {
    if (!node) return;
    if (node->vswg_row_span == row_span && node->vswg_col_span == col_span) return;
    node->vswg_row_span = row_span;
    node->vswg_col_span = col_span;
    im_tree_invalidate_measure(node->parent ? node->parent : node);
}

void im_node_set_vswg_children_alignment(im_node *node, im_align h_align, im_align v_align) {
    if (!node) return;
    if (node->h_children_align == h_align && node->v_children_align == v_align) return;
    node->h_children_align = h_align;
    node->v_children_align = v_align;
    im_tree_invalidate_arrange(node);
}

void im_node_set_group_padding(im_node *node, im_thickness group_padding) {
    if (!node) return;
    if (node->group_padding.left == group_padding.left &&
        node->group_padding.top == group_padding.top &&
        node->group_padding.right == group_padding.right &&
        node->group_padding.bottom == group_padding.bottom) return;
    node->group_padding = group_padding;
    im_tree_invalidate_measure(node);
}

void im_node_set_group_header(im_node *node, bool is_group_header) {
    if (!node) return;
    if (node->is_group_header == is_group_header) return;
    node->is_group_header = is_group_header;
    im_tree_invalidate_measure(node->parent ? node->parent : node);
}

bool im_node_set_requested_theme(im_node *node, im_requested_theme theme) {
    if (!node) return false;
    if (theme != IM_REQ_THEME_DEFAULT && theme != IM_REQ_THEME_DARK && theme != IM_REQ_THEME_LIGHT) {
        return false; /* High Contrast is system-wide, never a node RequestedTheme */
    }
    if (node->requested_theme == theme) return true;
    node->requested_theme = theme;
    if (!(node->has_resolved_theme && node->resolved_theme == IM_CONTRAST)) {
        im_tree_invalidate_paint(node);
    }
    return true;
}

void im_node_set_subtree_accent(im_node *node, bool active, uint32_t accent_argb) {
    if (!node) return;
    uint32_t c = active ? (0xFF000000u | (accent_argb & 0x00FFFFFFu)) : 0u;
    if (node->has_subtree_accent == active && node->subtree_accent_argb == c) return;
    node->has_subtree_accent = active;
    node->subtree_accent_argb = c;
    if (!(node->has_resolved_theme && node->resolved_theme == IM_CONTRAST)) {
        im_tree_invalidate_paint(node);
    }
}

void im_node_clear_local_padding(im_node *node) {
    im_node_clear_padding(node);
}

void im_node_clear_local_border_thickness(im_node *node) {
    im_node_clear_border_thickness(node);
}

bool im_node_refresh_theme_padding(im_node *node, im_thickness padding) {
    if (!node) return false;
    node->theme_padding_cache = padding;
    node->default_padding = padding;
    if (!(node->local_mask & IM_PBIT_PADDING) && !thickness_eq(node->padding, padding)) {
        node->padding = padding;
        im_tree_invalidate_measure(node);
        invalidate_template_bindings(node, node, IM_PBIT_PADDING);
        return true;
    }
    return false;
}

bool im_node_refresh_theme_border_thickness(im_node *node, im_thickness thickness) {
    if (!node) return false;
    node->theme_border_cache = thickness;
    node->default_border_thickness = thickness;
    if (!(node->local_mask & IM_PBIT_BORDER_THICKNESS)) {
        if (node->state_mask & IM_SBIT_BORDER_THICKNESS) {
            node->base_border_thickness = thickness;
            return false;
        }
        if (!thickness_eq(node->border_thickness, thickness)) {
            node->border_thickness = thickness;
            im_tree_invalidate_measure(node);
            invalidate_template_bindings(node, node, IM_PBIT_BORDER_THICKNESS);
            return true;
        }
    }
    return false;
}

void im_node_bind_theme_brushes(im_node *node, bool has_bg, enum im_brush_id bg_brush,
                                bool has_border, enum im_brush_id border_brush) {
    if (!node) return;
    node->has_theme_bg_brush = has_bg;
    node->theme_bg_brush = bg_brush;
    node->has_theme_border_brush = has_border;
    node->theme_border_brush = border_brush;
}

void im_node_bind_theme_values(im_node *node, bool has_padding, enum im_value_id padding_val,
                               bool has_border, enum im_value_id border_val) {
    if (!node) return;
    node->has_theme_padding_val = has_padding;
    node->theme_padding_val = padding_val;
    node->has_theme_border_val = has_border;
    node->theme_border_val = border_val;
}

void im_node_bind_state_machine(im_node *node, struct im_state_machine *sm) {
    if (!node) return;
    node->bound_sm = sm;
}

void im_node_set_transition_presentation(im_node *node, bool has_transform, const im_transform *transform,
                                         im_fixed origin_x, im_fixed origin_y, im_fixed transition_opacity) {
    if (!node) return;
    if (transition_opacity < 0) transition_opacity = 0;
    if (transition_opacity > IM_ONE) transition_opacity = IM_ONE;
    bool want_tr = has_transform && transform != NULL;
    im_transform tr_val = want_tr ? *transform : im_transform_identity();
    im_fixed ox = want_tr ? origin_x : 0;
    im_fixed oy = want_tr ? origin_y : 0;
    if (node->has_transition_transform == want_tr &&
        node->transition_opacity == transition_opacity &&
        node->transition_origin_x == ox &&
        node->transition_origin_y == oy &&
        node->transition_transform.m11 == tr_val.m11 &&
        node->transition_transform.m12 == tr_val.m12 &&
        node->transition_transform.m21 == tr_val.m21 &&
        node->transition_transform.m22 == tr_val.m22 &&
        node->transition_transform.dx == tr_val.dx &&
        node->transition_transform.dy == tr_val.dy) {
        return;
    }
    node->has_transition_transform = want_tr;
    node->transition_transform = tr_val;
    node->transition_origin_x = ox;
    node->transition_origin_y = oy;
    node->transition_opacity = transition_opacity;
    im_tree_invalidate_paint(node);
}

void im_node_clear_transition_presentation(im_node *node) {
    if (!node) return;
    if (!node->has_transition_transform && node->transition_opacity == IM_ONE) return;
    node->has_transition_transform = false;
    node->transition_transform = im_transform_identity();
    node->transition_origin_x = 0;
    node->transition_origin_y = 0;
    node->transition_opacity = IM_ONE;
    im_tree_invalidate_paint(node);
}

im_fixed im_node_effective_opacity(const im_node *node) {
    if (!node) return 0;
    im_fixed a = node->opacity;
    im_fixed b = node->transition_opacity;
    if (a < 0) a = 0;
    if (a > IM_ONE) a = IM_ONE;
    if (b < 0) b = 0;
    if (b > IM_ONE) b = IM_ONE;
    return (im_fixed)(((int64_t)a * (int64_t)b + (IM_ONE / 2)) >> 16);
}

bool im_node_add_transition_decl(im_node *node, const im_transition_decl *decl) {
    if (!node || !decl) return false;
    if (node->transition_decl_count >= IM_NODE_MAX_TRANSITIONS) return false;
    node->transition_decls[node->transition_decl_count++] = *decl;
    return true;
}

bool im_node_set_transition_decls(im_node *node, const im_transition_decl *decls, uint32_t count) {
    if (!node) return false;
    if (count > IM_NODE_MAX_TRANSITIONS) return false;
    if (count > 0 && !decls) return false;
    for (uint32_t i = 0; i < count; i++) {
        node->transition_decls[i] = decls[i];
    }
    node->transition_decl_count = count;
    return true;
}

im_thickness im_node_effective_padding(const im_node *node) {
    if (!node) return (im_thickness){0, 0, 0, 0};
    if ((node->local_mask & IM_PBIT_PADDING) == 0 && (node->bind_mask & IM_PBIT_PADDING) && node->templated_parent) {
        return im_node_effective_padding(node->templated_parent);
    }
    return (node->local_mask & IM_PBIT_PADDING) ? node->padding : node->default_padding;
}

im_thickness im_node_effective_border_thickness(const im_node *node) {
    if (!node) return (im_thickness){0, 0, 0, 0};
    if (node->state_mask & IM_SBIT_BORDER_THICKNESS) {
        return node->border_thickness;
    }
    if ((node->local_mask & IM_PBIT_BORDER_THICKNESS) == 0 &&
        (node->bind_mask & IM_PBIT_BORDER_THICKNESS) && node->templated_parent) {
        return im_node_effective_border_thickness(node->templated_parent);
    }
    return (node->local_mask & IM_PBIT_BORDER_THICKNESS) ? node->border_thickness : node->default_border_thickness;
}

im_align im_node_effective_h_content_align(const im_node *node) {
    if (!node) return IM_ALIGN_STRETCH;
    if ((node->local_mask & IM_PBIT_H_CONTENT_ALIGN) == 0 &&
        (node->bind_mask & IM_PBIT_H_CONTENT_ALIGN) && node->templated_parent) {
        return im_node_effective_h_content_align(node->templated_parent);
    }
    return (node->local_mask & IM_PBIT_H_CONTENT_ALIGN) ? node->h_content_align : node->default_h_content_align;
}

im_align im_node_effective_v_content_align(const im_node *node) {
    if (!node) return IM_ALIGN_STRETCH;
    if ((node->local_mask & IM_PBIT_V_CONTENT_ALIGN) == 0 &&
        (node->bind_mask & IM_PBIT_V_CONTENT_ALIGN) && node->templated_parent) {
        return im_node_effective_v_content_align(node->templated_parent);
    }
    return (node->local_mask & IM_PBIT_V_CONTENT_ALIGN) ? node->v_content_align : node->default_v_content_align;
}

im_flow_dir im_node_effective_flow_direction(const im_node *node) {
    const im_node *cur = node;
    while (cur) {
        if (cur->local_mask & IM_PBIT_FLOW_DIR) return cur->flow_direction;
        cur = cur->parent;
    }
    return IM_FLOW_LTR;
}

static bool resolve_fixed_val(const im_palette *palette, const im_template_value *v, im_fixed *out) {
    if (v->kind == IM_TVAL_FIXED) {
        *out = v->a;
        return true;
    }
    if (v->kind == IM_TVAL_INT) {
        *out = v->a * IM_ONE;
        return true;
    }
    if (v->kind == IM_TVAL_THEME_VALUE && palette && v->a >= 0 && v->a < IM_VALUE_COUNT) {
        const im_fixed *tv = im_value(palette, (enum im_value_id)v->a);
        *out = tv[0];
        return true;
    }
    return false;
}

static bool resolve_thickness_val(const im_palette *palette, const im_template_value *v, im_thickness *out) {
    if (v->kind == IM_TVAL_QUAD) {
        *out = (im_thickness){v->a, v->b, v->c, v->d};
        return true;
    }
    if (v->kind == IM_TVAL_FIXED) {
        *out = (im_thickness){v->a, v->a, v->a, v->a};
        return true;
    }
    if (v->kind == IM_TVAL_THEME_VALUE && palette && v->a >= 0 && v->a < IM_VALUE_COUNT) {
        const im_fixed *tv = im_value(palette, (enum im_value_id)v->a);
        *out = (im_thickness){tv[0], tv[1], tv[2], tv[3]};
        return true;
    }
    return false;
}

static bool parse_align(const char *s, im_align *out) {
    if (!s) return false;
    if (str_eq(s, "Left") || str_eq(s, "Top")) { *out = IM_ALIGN_START; return true; }
    if (str_eq(s, "Center")) { *out = IM_ALIGN_CENTER; return true; }
    if (str_eq(s, "Right") || str_eq(s, "Bottom")) { *out = IM_ALIGN_END; return true; }
    if (str_eq(s, "Stretch")) { *out = IM_ALIGN_STRETCH; return true; }
    return false;
}

static uint8_t parse_line_cap_str(const char *s) {
    if (!s) return 0u;
    if (str_eq(s, "Square")) return 1u;
    if (str_eq(s, "Round")) return 2u;
    if (str_eq(s, "Triangle")) return 3u;
    return 0u;
}

static uint8_t parse_line_join_str(const char *s) {
    if (!s) return 0u;
    if (str_eq(s, "Bevel")) return 1u;
    if (str_eq(s, "Round")) return 2u;
    return 0u;
}

static bool apply_template_prop(im_node *node, const im_palette *palette, const char *prop, const im_template_value *v, bool is_style_default) {
    if (!node || !prop || !v) return true;
    if (v->kind == IM_TVAL_TEMPLATE_BINDING) {
        if (str_eq(prop, "Padding") && str_eq(v->text, "Padding")) {
            node->bind_mask |= IM_PBIT_PADDING;
        } else if (str_eq(prop, "BorderThickness") && str_eq(v->text, "BorderThickness")) {
            node->bind_mask |= IM_PBIT_BORDER_THICKNESS;
        } else if (str_eq(prop, "HorizontalContentAlignment") && str_eq(v->text, "HorizontalContentAlignment")) {
            node->bind_mask |= IM_PBIT_H_CONTENT_ALIGN;
        } else if (str_eq(prop, "VerticalContentAlignment") && str_eq(v->text, "VerticalContentAlignment")) {
            node->bind_mask |= IM_PBIT_V_CONTENT_ALIGN;
        } else if (str_eq(prop, "Data")) {
            node->path_data_binding = v->text;
        }
        return true;
    }
    if (v->kind == IM_TVAL_BINDING && str_eq(prop, "Data")) {
        node->path_data_binding = v->text;
        return true;
    }

    im_fixed fx = 0;
    im_thickness th = {0, 0, 0, 0};
    im_align al = IM_ALIGN_STRETCH;

    if (str_eq(prop, "Width") && resolve_fixed_val(palette, v, &fx)) {
        if (v->kind == IM_TVAL_THEME_VALUE && v->a >= 0 && v->a < IM_VALUE_COUNT) {
            node->has_theme_width_val = true;
            node->theme_width_val = (enum im_value_id)v->a;
        }
        node->width = fx;
    } else if (str_eq(prop, "Height") && resolve_fixed_val(palette, v, &fx)) {
        if (v->kind == IM_TVAL_THEME_VALUE && v->a >= 0 && v->a < IM_VALUE_COUNT) {
            node->has_theme_height_val = true;
            node->theme_height_val = (enum im_value_id)v->a;
        }
        node->height = fx;
    } else if (str_eq(prop, "MinWidth") && resolve_fixed_val(palette, v, &fx)) {
        if (v->kind == IM_TVAL_THEME_VALUE && v->a >= 0 && v->a < IM_VALUE_COUNT) {
            node->has_theme_min_width_val = true;
            node->theme_min_width_val = (enum im_value_id)v->a;
        }
        node->min_width = fx;
    } else if (str_eq(prop, "MinHeight") && resolve_fixed_val(palette, v, &fx)) {
        if (v->kind == IM_TVAL_THEME_VALUE && v->a >= 0 && v->a < IM_VALUE_COUNT) {
            node->has_theme_min_height_val = true;
            node->theme_min_height_val = (enum im_value_id)v->a;
        }
        node->min_height = fx;
    } else if (str_eq(prop, "MaxWidth") && resolve_fixed_val(palette, v, &fx)) {
        if (v->kind == IM_TVAL_THEME_VALUE && v->a >= 0 && v->a < IM_VALUE_COUNT) {
            node->has_theme_max_width_val = true;
            node->theme_max_width_val = (enum im_value_id)v->a;
        }
        node->max_width = fx;
    } else if (str_eq(prop, "MaxHeight") && resolve_fixed_val(palette, v, &fx)) {
        if (v->kind == IM_TVAL_THEME_VALUE && v->a >= 0 && v->a < IM_VALUE_COUNT) {
            node->has_theme_max_height_val = true;
            node->theme_max_height_val = (enum im_value_id)v->a;
        }
        node->max_height = fx;
    } else if (str_eq(prop, "Margin") && resolve_thickness_val(palette, v, &th)) {
        if (v->kind == IM_TVAL_THEME_VALUE && v->a >= 0 && v->a < IM_VALUE_COUNT) {
            node->has_theme_margin_val = true;
            node->theme_margin_val = (enum im_value_id)v->a;
        }
        node->margin = th;
    } else if (str_eq(prop, "Padding") && resolve_thickness_val(palette, v, &th)) {
        if (v->kind == IM_TVAL_THEME_VALUE && v->a >= 0 && v->a < IM_VALUE_COUNT) {
            node->has_theme_padding_val = true;
            node->theme_padding_val = (enum im_value_id)v->a;
            node->theme_padding_cache = th;
        }
        if (is_style_default) {
            node->default_padding = th;
            if (!(node->local_mask & IM_PBIT_PADDING)) node->padding = th;
        } else {
            node->padding = th;
            node->default_padding = th;
        }
    } else if (str_eq(prop, "BorderThickness") && resolve_thickness_val(palette, v, &th)) {
        if (v->kind == IM_TVAL_THEME_VALUE && v->a >= 0 && v->a < IM_VALUE_COUNT) {
            node->has_theme_border_val = true;
            node->theme_border_val = (enum im_value_id)v->a;
            node->theme_border_cache = th;
        }
        if (is_style_default) {
            node->default_border_thickness = th;
            if (!(node->local_mask & IM_PBIT_BORDER_THICKNESS)) node->border_thickness = th;
        } else {
            node->border_thickness = th;
            node->default_border_thickness = th;
        }
    } else if (str_eq(prop, "HorizontalAlignment") && v->kind == IM_TVAL_ENUM_STR && parse_align(v->text, &al)) {
        node->h_align = al;
    } else if (str_eq(prop, "VerticalAlignment") && v->kind == IM_TVAL_ENUM_STR && parse_align(v->text, &al)) {
        node->v_align = al;
    } else if (str_eq(prop, "HorizontalContentAlignment") && v->kind == IM_TVAL_ENUM_STR && parse_align(v->text, &al)) {
        node->default_h_content_align = al;
        if (!(node->local_mask & IM_PBIT_H_CONTENT_ALIGN)) node->h_content_align = al;
    } else if (str_eq(prop, "VerticalContentAlignment") && v->kind == IM_TVAL_ENUM_STR && parse_align(v->text, &al)) {
        node->default_v_content_align = al;
        if (!(node->local_mask & IM_PBIT_V_CONTENT_ALIGN)) node->v_content_align = al;
    } else if (str_eq(prop, "Visibility") && v->kind == IM_TVAL_ENUM_STR) {
        node->visibility = str_eq(v->text, "Collapsed") ? IM_VIS_COLLAPSED : IM_VIS_VISIBLE;
    } else if (str_eq(prop, "UseLayoutRounding") && v->kind == IM_TVAL_BOOL) {
        node->use_layout_rounding = v->a != 0;
    } else if (str_eq(prop, "FlowDirection") && v->kind == IM_TVAL_ENUM_STR) {
        node->flow_direction = str_eq(v->text, "RightToLeft") ? IM_FLOW_RTL : IM_FLOW_LTR;
        node->local_mask |= IM_PBIT_FLOW_DIR;
    } else if (str_eq(prop, "Orientation") && v->kind == IM_TVAL_ENUM_STR) {
        node->orientation = str_eq(v->text, "Horizontal") ? IM_ORIENT_HORIZONTAL : IM_ORIENT_VERTICAL;
    } else if (str_eq(prop, "Spacing") && resolve_fixed_val(palette, v, &fx)) {
        if (v->kind == IM_TVAL_THEME_VALUE && v->a >= 0 && v->a < IM_VALUE_COUNT) {
            node->has_theme_spacing_val = true;
            node->theme_spacing_val = (enum im_value_id)v->a;
        }
        node->spacing = fx;
    } else if (str_eq(prop, "RowSpacing") && resolve_fixed_val(palette, v, &fx)) {
        node->row_spacing = fx;
    } else if (str_eq(prop, "ColumnSpacing") && resolve_fixed_val(palette, v, &fx)) {
        node->col_spacing = fx;
    } else if (str_eq(prop, "Grid.Row") && v->kind == IM_TVAL_INT && v->a >= 0) {
        node->grid_row = (uint32_t)v->a;
    } else if (str_eq(prop, "Grid.Column") && v->kind == IM_TVAL_INT && v->a >= 0) {
        node->grid_col = (uint32_t)v->a;
    } else if (str_eq(prop, "Grid.RowSpan") && v->kind == IM_TVAL_INT && v->a >= 1) {
        node->grid_row_span = (uint32_t)v->a;
    } else if (str_eq(prop, "Grid.ColumnSpan") && v->kind == IM_TVAL_INT && v->a >= 1) {
        node->grid_col_span = (uint32_t)v->a;
    } else if (str_eq(prop, "RenderTransformOrigin") && v->kind == IM_TVAL_POINT) {
        node->render_transform_origin_x = (im_fixed)v->a;
        node->render_transform_origin_y = (im_fixed)v->b;
    } else if (str_eq(prop, "Opacity") && resolve_fixed_val(palette, v, &fx)) {
        if (fx < 0) fx = 0;
        if (fx > IM_ONE) fx = IM_ONE;
        node->opacity = fx;
        node->base_opacity = fx;
    } else if (str_eq(prop, "Stretch") && v->kind == IM_TVAL_ENUM_STR) {
        int st_val = 0;
        if (str_eq(v->text, "Fill")) st_val = 1;
        else if (str_eq(v->text, "Uniform")) st_val = 2;
        else if (str_eq(v->text, "UniformToFill")) st_val = 3;
        node->path_stretch = st_val;
        if (node->kind == IM_ELEM_VIEWBOX) node->viewbox_stretch = (im_stretch)st_val;
    } else if (str_eq(prop, "StrokeThickness") && resolve_fixed_val(palette, v, &fx)) {
        node->path_stroke_thickness = fx;
        node->path_eff_stroke_thickness = fx;
    } else if (str_eq(prop, "StrokeStartLineCap") && v->kind == IM_TVAL_ENUM_STR) {
        node->path_start_cap = parse_line_cap_str(v->text);
    } else if (str_eq(prop, "StrokeEndLineCap") && v->kind == IM_TVAL_ENUM_STR) {
        node->path_end_cap = parse_line_cap_str(v->text);
    } else if (str_eq(prop, "StrokeDashCap") && v->kind == IM_TVAL_ENUM_STR) {
        node->path_dash_cap = parse_line_cap_str(v->text);
    } else if (str_eq(prop, "StrokeLineJoin") && v->kind == IM_TVAL_ENUM_STR) {
        node->path_line_join = parse_line_join_str(v->text);
    } else if (str_eq(prop, "StrokeMiterLimit") && resolve_fixed_val(palette, v, &fx)) {
        node->path_miter_limit = fx;
    } else if (str_eq(prop, "StrokeDashOffset") && resolve_fixed_val(palette, v, &fx)) {
        node->path_dash_offset = fx;
    } else if (str_eq(prop, "StrokeDashArray") && v->kind == IM_TVAL_DASH_ARRAY) {
        if (v->a >= 0 && v->b > 0) {
            node->path_dash_start = (uint32_t)v->a;
            node->path_dash_count = (uint32_t)v->b;
        } else {
            node->path_dash_start = 0u;
            node->path_dash_count = 0u;
        }
    } else if (str_eq(prop, "Fill") && v->kind == IM_TVAL_BRUSH && v->a >= 0 && v->a < IM_BRUSH_COUNT) {
        node->path_has_fill = true;
        node->path_fill_brush = (enum im_brush_id)v->a;
        node->path_fill_argb = 0u;
    } else if (str_eq(prop, "Fill") && v->kind == IM_TVAL_COLOR) {
        node->path_has_fill = true;
        node->path_fill_brush = IM_BRUSH_COUNT;
        node->path_fill_argb = (uint32_t)((palette && palette->theme == IM_LIGHT) ? v->b : v->a);
    } else if (str_eq(prop, "Stroke") && v->kind == IM_TVAL_BRUSH && v->a >= 0 && v->a < IM_BRUSH_COUNT) {
        node->path_has_stroke = true;
        node->path_eff_has_stroke = true;
        node->path_stroke_brush = (enum im_brush_id)v->a;
        node->path_stroke_argb = 0u;
    } else if (str_eq(prop, "Stroke") && v->kind == IM_TVAL_COLOR) {
        node->path_has_stroke = true;
        node->path_eff_has_stroke = true;
        node->path_stroke_brush = IM_BRUSH_COUNT;
        node->path_stroke_argb = (uint32_t)((palette && palette->theme == IM_LIGHT) ? v->b : v->a);
    } else if (str_eq(prop, "Foreground") && v->kind == IM_TVAL_BRUSH && v->a >= 0 && v->a < IM_BRUSH_COUNT) {
        node->has_foreground = true;
        node->foreground_brush = (enum im_brush_id)v->a;
        node->foreground_argb = 0u;
    } else if (str_eq(prop, "Foreground") && v->kind == IM_TVAL_COLOR) {
        node->has_foreground = true;
        node->foreground_brush = IM_BRUSH_COUNT;
        node->foreground_argb = (uint32_t)((palette && palette->theme == IM_LIGHT) ? v->b : v->a);
    } else if (str_eq(prop, "FontSize") && resolve_fixed_val(palette, v, &fx) && fx > 0) {
        node->font_size = fx;
        node->effective_font_size = fx;
        if (node->path_icon_id > IM_ICON_NONE && node->kind != IM_ELEM_PATH) {
            node->intrinsic_width = fx;
            node->intrinsic_height = fx;
        }
    } else if (str_eq(prop, "IsTextScaleFactorEnabled") && v->kind == IM_TVAL_BOOL) {
        node->text_scale_disabled = (v->a == 0);
    } else if ((str_eq(prop, "Text") || str_eq(prop, "Glyph")) &&
               v->kind == IM_TVAL_ICON && v->a > IM_ICON_NONE && v->a < IM_ICON_COUNT) {
        node->path_icon_id = (im_icon_id)v->a;
        im_fixed sz = (node->font_size > 0) ? node->font_size : im_icon_intrinsic_size(node->path_icon_id);
        node->intrinsic_width = sz;
        node->intrinsic_height = sz;
    } else if (str_eq(prop, "Data") && v->kind == IM_TVAL_PATH && v->b > 0) {
        node->path_seg_start = (uint32_t)v->a;
        node->path_seg_count = (uint32_t)v->b;
        node->path_fill_rule = (uint8_t)v->c;
        node->path_icon_id = IM_ICON_NONE;
    } else if (str_eq(prop, "Data") && v->kind == IM_TVAL_ICON && v->a > IM_ICON_NONE && v->a < IM_ICON_COUNT) {
        node->path_icon_id = (im_icon_id)v->a;
        im_fixed sz = im_icon_intrinsic_size(node->path_icon_id);
        node->intrinsic_width = sz;
        node->intrinsic_height = sz;
    } else if (str_eq(prop, "Canvas.Left") && resolve_fixed_val(palette, v, &fx)) {
        node->canvas_left = fx;
    } else if (str_eq(prop, "Canvas.Top") && resolve_fixed_val(palette, v, &fx)) {
        node->canvas_top = fx;
    } else if (str_eq(prop, "Canvas.ZIndex") && v->kind == IM_TVAL_INT) {
        node->canvas_z = v->a;
    } else if (str_eq(prop, "StretchDirection") && v->kind == IM_TVAL_ENUM_STR) {
        if (str_eq(v->text, "UpOnly")) node->viewbox_stretch_dir = IM_STRETCH_DIR_UP_ONLY;
        else if (str_eq(v->text, "DownOnly")) node->viewbox_stretch_dir = IM_STRETCH_DIR_DOWN_ONLY;
        else node->viewbox_stretch_dir = IM_STRETCH_DIR_BOTH;
    } else if (str_eq(prop, "Rows") && v->kind == IM_TVAL_INT && v->a >= 0) {
        node->uniform_rows = (uint32_t)v->a;
    } else if (str_eq(prop, "Columns") && v->kind == IM_TVAL_INT && v->a >= 0) {
        node->uniform_cols = (uint32_t)v->a;
    } else if (str_eq(prop, "FirstColumn") && v->kind == IM_TVAL_INT && v->a >= 0) {
        node->uniform_first_col = (uint32_t)v->a;
    } else if (str_eq(prop, "ItemSpacing") && resolve_fixed_val(palette, v, &fx)) {
        node->item_spacing = fx;
    } else if (str_eq(prop, "LineSpacing") && resolve_fixed_val(palette, v, &fx)) {
        node->line_spacing = fx;
    } else if (str_eq(prop, "ItemsStretch") && v->kind == IM_TVAL_ENUM_STR) {
        node->wrap_stretch = str_eq(v->text, "Last") ? IM_WRAP_STRETCH_LAST : IM_WRAP_STRETCH_NONE;
    } else if (str_eq(prop, "ItemWidth") && resolve_fixed_val(palette, v, &fx)) {
        node->item_width = fx;
    } else if (str_eq(prop, "ItemHeight") && resolve_fixed_val(palette, v, &fx)) {
        node->item_height = fx;
    } else if (str_eq(prop, "MaximumRowsOrColumns") && v->kind == IM_TVAL_INT) {
        node->max_rows_or_cols = v->a;
    } else if (str_eq(prop, "VariableSizedWrapGrid.RowSpan") && v->kind == IM_TVAL_INT) {
        node->vswg_row_span = v->a;
    } else if (str_eq(prop, "VariableSizedWrapGrid.ColumnSpan") && v->kind == IM_TVAL_INT) {
        node->vswg_col_span = v->a;
    } else if (str_eq(prop, "GroupPadding") && resolve_thickness_val(palette, v, &th)) {
        node->group_padding = th;
    } else if (str_eq(prop, "HorizontalChildrenAlignment") && v->kind == IM_TVAL_ENUM_STR) {
        if (str_eq(v->text, "Center")) node->h_children_align = IM_ALIGN_CENTER;
        else if (str_eq(v->text, "Right")) node->h_children_align = IM_ALIGN_END;
        else if (str_eq(v->text, "Stretch")) node->h_children_align = IM_ALIGN_STRETCH;
        else node->h_children_align = IM_ALIGN_START;
    } else if (str_eq(prop, "VerticalChildrenAlignment") && v->kind == IM_TVAL_ENUM_STR) {
        if (str_eq(v->text, "Center")) node->v_children_align = IM_ALIGN_CENTER;
        else if (str_eq(v->text, "Bottom")) node->v_children_align = IM_ALIGN_END;
        else if (str_eq(v->text, "Stretch")) node->v_children_align = IM_ALIGN_STRETCH;
        else node->v_children_align = IM_ALIGN_START;
    } else if (str_eq(prop, "RelativePanel.LeftOf") && v->kind == IM_TVAL_ENUM_STR) {
        if (!set_rel_name(node, IM_REL_LEFT_OF, v->text)) return false;
    } else if (str_eq(prop, "RelativePanel.Above") && v->kind == IM_TVAL_ENUM_STR) {
        if (!set_rel_name(node, IM_REL_ABOVE, v->text)) return false;
    } else if (str_eq(prop, "RelativePanel.RightOf") && v->kind == IM_TVAL_ENUM_STR) {
        if (!set_rel_name(node, IM_REL_RIGHT_OF, v->text)) return false;
    } else if (str_eq(prop, "RelativePanel.Below") && v->kind == IM_TVAL_ENUM_STR) {
        if (!set_rel_name(node, IM_REL_BELOW, v->text)) return false;
    } else if (str_eq(prop, "RelativePanel.AlignLeftWith") && v->kind == IM_TVAL_ENUM_STR) {
        if (!set_rel_name(node, IM_REL_ALIGN_LEFT, v->text)) return false;
    } else if (str_eq(prop, "RelativePanel.AlignTopWith") && v->kind == IM_TVAL_ENUM_STR) {
        if (!set_rel_name(node, IM_REL_ALIGN_TOP, v->text)) return false;
    } else if (str_eq(prop, "RelativePanel.AlignRightWith") && v->kind == IM_TVAL_ENUM_STR) {
        if (!set_rel_name(node, IM_REL_ALIGN_RIGHT, v->text)) return false;
    } else if (str_eq(prop, "RelativePanel.AlignBottomWith") && v->kind == IM_TVAL_ENUM_STR) {
        if (!set_rel_name(node, IM_REL_ALIGN_BOTTOM, v->text)) return false;
    } else if (str_eq(prop, "RelativePanel.AlignHorizontalCenterWith") && v->kind == IM_TVAL_ENUM_STR) {
        if (!set_rel_name(node, IM_REL_ALIGN_HCENTER, v->text)) return false;
    } else if (str_eq(prop, "RelativePanel.AlignVerticalCenterWith") && v->kind == IM_TVAL_ENUM_STR) {
        if (!set_rel_name(node, IM_REL_ALIGN_VCENTER, v->text)) return false;
    } else if (str_eq(prop, "RelativePanel.AlignLeftWithPanel") && v->kind == IM_TVAL_BOOL && v->a) {
        node->rel_panel_flags |= IM_REL_PANEL_LEFT;
    } else if (str_eq(prop, "RelativePanel.AlignTopWithPanel") && v->kind == IM_TVAL_BOOL && v->a) {
        node->rel_panel_flags |= IM_REL_PANEL_TOP;
    } else if (str_eq(prop, "RelativePanel.AlignRightWithPanel") && v->kind == IM_TVAL_BOOL && v->a) {
        node->rel_panel_flags |= IM_REL_PANEL_RIGHT;
    } else if (str_eq(prop, "RelativePanel.AlignBottomWithPanel") && v->kind == IM_TVAL_BOOL && v->a) {
        node->rel_panel_flags |= IM_REL_PANEL_BOTTOM;
    } else if (str_eq(prop, "RelativePanel.AlignHorizontalCenterWithPanel") && v->kind == IM_TVAL_BOOL && v->a) {
        node->rel_panel_flags |= IM_REL_PANEL_HCENTER;
    } else if (str_eq(prop, "RelativePanel.AlignVerticalCenterWithPanel") && v->kind == IM_TVAL_BOOL && v->a) {
        node->rel_panel_flags |= IM_REL_PANEL_VCENTER;
    } else if (str_eq(prop, "FocusVisualMargin") && resolve_thickness_val(palette, v, &th)) {
        node->focus_visual_margin = th;
    } else if (str_eq(prop, "CornerRadius") && resolve_thickness_val(palette, v, &th)) {
        node->has_corner_radius = true;
        node->corner_radius = (im_radii){ th.left, th.top, th.right, th.bottom };
    } else if (str_eq(prop, "FocusVisualPrimaryThickness") && resolve_thickness_val(palette, v, &th)) {
        node->focus_visual_primary_thickness = th;
    } else if (str_eq(prop, "FocusVisualSecondaryThickness") && resolve_thickness_val(palette, v, &th)) {
        node->focus_visual_secondary_thickness = th;
    } else if (str_eq(prop, "FocusVisualPrimaryBrush") && v->kind == IM_TVAL_BRUSH) {
        node->has_focus_primary_brush = true;
        node->focus_primary_brush = (enum im_brush_id)v->a;
    } else if (str_eq(prop, "FocusVisualSecondaryBrush") && v->kind == IM_TVAL_BRUSH) {
        node->has_focus_secondary_brush = true;
        node->focus_secondary_brush = (enum im_brush_id)v->a;
    } else if (str_eq(prop, "UseSystemFocusVisuals") && v->kind == IM_TVAL_BOOL) {
        node->use_system_focus_visuals = (v->a != 0);
    } else if (str_eq(prop, "IsTabStop") && v->kind == IM_TVAL_BOOL) {
        node->is_tab_stop = (v->a != 0);
    } else if (str_eq(prop, "TabNavigation") && v->kind == IM_TVAL_ENUM_STR) {
        if (str_eq(v->text, "Cycle")) node->tab_navigation = IM_TAB_NAV_CYCLE;
        else if (str_eq(v->text, "Once")) node->tab_navigation = IM_TAB_NAV_ONCE;
        else node->tab_navigation = IM_TAB_NAV_LOCAL;
    }
    return true;
}

static bool parse_star_weight(const char *s, im_fixed *out) {
    if (!s || !*s) return false;
    const char *p = s;
    if (p[0] == '*' && p[1] == '\0') {
        *out = IM_ONE;
        return true;
    }
    int64_t int_part = 0;
    int64_t frac_num = 0;
    int64_t frac_den = 1;
    bool has_digit = false;
    while (*p >= '0' && *p <= '9') {
        has_digit = true;
        if (int_part < 32767) int_part = int_part * 10 + (*p - '0');
        p++;
    }
    if (*p == '.') {
        p++;
        while (*p >= '0' && *p <= '9') {
            has_digit = true;
            if (frac_den < 1000000) {
                frac_num = frac_num * 10 + (*p - '0');
                frac_den *= 10;
            }
            p++;
        }
    }
    if (!has_digit || p[0] != '*' || p[1] != '\0') return false;
    int64_t val = int_part * (int64_t)IM_ONE + (frac_num * (int64_t)IM_ONE + frac_den / 2) / frac_den;
    if (val >= (int64_t)IM_FIXED_INF) val = IM_FIXED_INF - 1;
    *out = (im_fixed)val;
    return true;
}

static bool parse_grid_def_from_elem(const im_palette *palette, const im_template_element *el, const im_template_prop *props, im_grid_def *out) {
    out->unit = IM_GRID_STAR;
    out->value = IM_ONE;
    out->min_size = 0;
    out->max_size = IM_FIXED_INF;
    for (uint16_t p = 0; p < el->prop_count; p++) {
        const im_template_prop *pr = &props[el->prop_start + p];
        im_fixed fx = 0;
        if (str_eq(pr->name, "Height") || str_eq(pr->name, "Width")) {
            if (pr->value.kind == IM_TVAL_ENUM_STR && str_eq(pr->value.text, "Auto")) {
                out->unit = IM_GRID_AUTO;
                out->value = 0;
            } else if (pr->value.kind == IM_TVAL_ENUM_STR && parse_star_weight(pr->value.text, &fx)) {
                out->unit = IM_GRID_STAR;
                out->value = fx;
            } else if (resolve_fixed_val(palette, &pr->value, &fx)) {
                out->unit = IM_GRID_PIXEL;
                out->value = fx;
            }
        } else if ((str_eq(pr->name, "MinHeight") || str_eq(pr->name, "MinWidth")) &&
                   resolve_fixed_val(palette, &pr->value, &fx)) {
            out->min_size = fx;
        } else if ((str_eq(pr->name, "MaxHeight") || str_eq(pr->name, "MaxWidth")) &&
                   resolve_fixed_val(palette, &pr->value, &fx)) {
            out->max_size = fx;
        }
    }
    return true;
}

static bool append_grid_def(im_tree *tree, im_grid_def **arr, uint32_t *count, im_grid_def def) {
    if (*count == UINT32_MAX) return false;
    uint32_t n = *count + 1u;
    if ((size_t)n > (SIZE_MAX / sizeof(im_grid_def))) return false;
    size_t old_b = (size_t)(*count) * sizeof(im_grid_def);
    size_t new_b = (size_t)n * sizeof(im_grid_def);
    im_grid_def *buf = (im_grid_def *)tree->alloc.realloc(tree->alloc.ctx, *arr, old_b, new_b);
    if (!buf) return false;
    buf[*count] = def;
    *arr = buf;
    *count = n;
    return true;
}

static im_element_kind root_kind_for_target(const char *target_type) {
    if (str_eq(target_type, "Button")) return IM_ELEM_BUTTON;
    if (str_eq(target_type, "Grid")) return IM_ELEM_GRID;
    if (str_eq(target_type, "StackPanel")) return IM_ELEM_STACK_PANEL;
    if (str_eq(target_type, "Border")) return IM_ELEM_BORDER;
    if (str_eq(target_type, "ContentControl")) return IM_ELEM_CONTENT_CONTROL;
    if (str_eq(target_type, "ContentPresenter")) return IM_ELEM_CONTENT_PRESENTER;
    return IM_ELEM_CONTENT_PRESENTER;
}

static bool is_transition_elem_kind(im_element_kind kind) {
    switch (kind) {
        case IM_ELEM_ADD_DELETE_THEME_TRANSITION:
        case IM_ELEM_CONTENT_THEME_TRANSITION:
        case IM_ELEM_REORDER_THEME_TRANSITION:
        case IM_ELEM_ENTRANCE_THEME_TRANSITION:
        case IM_ELEM_POPUP_THEME_TRANSITION:
        case IM_ELEM_REPOSITION_THEME_TRANSITION:
        case IM_ELEM_NAVIGATION_THEME_TRANSITION:
            return true;
        default:
            return false;
    }
}

static bool parse_transition_decl_from_elem(
    const im_template_element *el,
    const im_template_prop *props,
    im_transition_scope default_scope,
    im_transition_decl *out) {
    if (!el || !out || !is_transition_elem_kind(el->kind)) return false;
    zero_bytes(out, sizeof(*out));
    out->kind = el->kind;
    out->scope = default_scope;
    /* Pinned DependencyProperty.cpp:331,340: Reposition defaults IsStaggeringEnabled=true; Entrance defaults false. */
    out->is_staggering = (el->kind == IM_ELEM_REPOSITION_THEME_TRANSITION ||
                          el->kind == IM_ELEM_ADD_DELETE_THEME_TRANSITION);
    for (uint16_t p = 0; p < el->prop_count; p++) {
        const im_template_prop *pr = &props[el->prop_start + p];
        if ((str_eq(pr->name, "FromHorizontalOffset") || str_eq(pr->name, "HorizontalOffset")) &&
            pr->value.kind == IM_TVAL_FIXED) {
            out->from_h = pr->value.a;
            out->has_from_h = true;
        } else if ((str_eq(pr->name, "FromVerticalOffset") || str_eq(pr->name, "VerticalOffset")) &&
                   pr->value.kind == IM_TVAL_FIXED) {
            out->from_v = pr->value.a;
            out->has_from_v = true;
        } else if (str_eq(pr->name, "IsStaggeringEnabled") && pr->value.kind == IM_TVAL_BOOL) {
            out->is_staggering = (pr->value.a != 0);
        } else if (str_eq(pr->name, "DefaultNavigationTransitionInfo") && pr->value.kind == IM_TVAL_ENUM_STR) {
            if (str_eq(pr->value.text, "DrillInNavigationTransitionInfo")) {
                out->nav_info = IM_ELEM_DRILL_IN_NAV_INFO;
            } else if (str_eq(pr->value.text, "SuppressNavigationTransitionInfo")) {
                out->nav_info = IM_ELEM_SUPPRESS_NAV_INFO;
            }
        } else if (str_eq(pr->name, "TransitionScope") && pr->value.kind == IM_TVAL_ENUM_STR) {
            if (str_eq(pr->value.text, "Children")) out->scope = IM_TRANS_SCOPE_CHILDREN;
            else if (str_eq(pr->value.text, "ItemContainer")) out->scope = IM_TRANS_SCOPE_ITEM_CONTAINER;
            else out->scope = IM_TRANS_SCOPE_SELF;
        }
    }
    return true;
}

static bool apply_nested_transition_collection(
    im_node *target,
    const im_template *nt,
    const im_template_element *elems,
    const im_template_prop *props,
    im_transition_scope default_scope) {
    if (!target || !nt) return false;
    im_transition_decl staged[IM_NODE_MAX_TRANSITIONS];
    uint32_t count = target->transition_decl_count;
    for (uint32_t i = 0; i < count; i++) staged[i] = target->transition_decls[i];
    for (uint16_t i = 0; i < nt->elem_count; i++) {
        const im_template_element *el = &elems[nt->elem_start + i];
        if (is_transition_elem_kind(el->kind)) {
            if (count >= IM_NODE_MAX_TRANSITIONS) return false;
            if (!parse_transition_decl_from_elem(el, props, default_scope, &staged[count])) return false;
            count++;
        } else if ((el->kind == IM_ELEM_DRILL_IN_NAV_INFO || el->kind == IM_ELEM_SUPPRESS_NAV_INFO) &&
                   count > 0 && staged[count - 1u].kind == IM_ELEM_NAVIGATION_THEME_TRANSITION) {
            staged[count - 1u].nav_info = el->kind;
        }
    }
    return im_node_set_transition_decls(target, staged, count);
}

im_node *im_tree_instantiate_custom_template_ex(
    im_tree *tree,
    const im_palette *palette,
    const im_template *all_templates,
    uint32_t template_count,
    uint32_t tpl_index,
    const im_template_setter *setters,
    const im_template_element *elems,
    const im_template_prop *props,
    const char *name) {
    if (!tree || !all_templates || tpl_index >= template_count) return NULL;
    const im_template *tpl = &all_templates[tpl_index];
    im_node *ctrl = im_tree_create_node(tree, root_kind_for_target(tpl->target_type), name ? name : tpl->key);
    if (!ctrl) return NULL;

    for (uint16_t i = 0; i < tpl->style_setter_count; i++) {
        const im_template_setter *st = &setters[tpl->style_setter_start + i];
        if (!st->target) {
            if (str_eq(st->property, "ItemContainerTransitions") && st->value.kind == IM_TVAL_NESTED_TEMPLATE) {
                uint32_t nidx = (uint32_t)st->value.a;
                if (st->value.a < 0 || nidx >= template_count ||
                    !apply_nested_transition_collection(ctrl, &all_templates[nidx], elems, props, IM_TRANS_SCOPE_ITEM_CONTAINER)) {
                    im_tree_destroy_subtree(tree, ctrl);
                    return NULL;
                }
                continue;
            }
            if (!apply_template_prop(ctrl, palette, st->property, &st->value, true)) {
                im_tree_destroy_subtree(tree, ctrl);
                return NULL;
            }
        }
    }

    if (tpl->elem_count == 0) return ctrl;

    size_t map_bytes = (size_t)tpl->elem_count * sizeof(im_node *);
    im_node **created = (im_node **)tree->alloc.alloc(tree->alloc.ctx, map_bytes);
    if (!created) {
        im_tree_destroy_subtree(tree, ctrl);
        return NULL;
    }
    zero_bytes(created, map_bytes);

    bool ok = true;
    for (uint16_t i = 0; i < tpl->elem_count && ok; i++) {
        const im_template_element *el = &elems[tpl->elem_start + i];
        im_node *parent_node = (el->parent < 0) ? ctrl : ((uint16_t)el->parent < i ? created[el->parent] : NULL);

        if (el->kind == IM_ELEM_ROW_DEFINITION || el->kind == IM_ELEM_COLUMN_DEFINITION) {
            if (parent_node && parent_node->kind == IM_ELEM_GRID) {
                im_grid_def def;
                parse_grid_def_from_elem(palette, el, props, &def);
                if (el->kind == IM_ELEM_ROW_DEFINITION) {
                    ok = append_grid_def(tree, &parent_node->rows, &parent_node->row_count, def);
                } else {
                    ok = append_grid_def(tree, &parent_node->cols, &parent_node->col_count, def);
                }
            }
            continue;
        }
        if (el->kind == IM_ELEM_TRANSLATE_TRANSFORM ||
            el->kind == IM_ELEM_SCALE_TRANSFORM ||
            el->kind == IM_ELEM_COMPOSITE_TRANSFORM) {
            if (parent_node) {
                parent_node->render_transform_name = el->name;
                parent_node->render_transform_kind = el->kind;
            }
            continue;
        }
        if (is_transition_elem_kind(el->kind)) {
            im_transition_decl decl;
            if (!parent_node || !parse_transition_decl_from_elem(el, props, IM_TRANS_SCOPE_SELF, &decl) ||
                !im_node_add_transition_decl(parent_node, &decl)) {
                ok = false;
                break;
            }
            continue;
        }
        if (el->kind == IM_ELEM_DRILL_IN_NAV_INFO || el->kind == IM_ELEM_SUPPRESS_NAV_INFO) {
            if (el->parent >= 0 && (uint16_t)el->parent < i) {
                const im_template_element *pel = &elems[tpl->elem_start + el->parent];
                im_node *owner = (pel->parent < 0) ? ctrl : ((uint16_t)pel->parent < i ? created[pel->parent] : NULL);
                if (owner && owner->transition_decl_count > 0 &&
                    owner->transition_decls[owner->transition_decl_count - 1u].kind == IM_ELEM_NAVIGATION_THEME_TRANSITION) {
                    owner->transition_decls[owner->transition_decl_count - 1u].nav_info = el->kind;
                }
            }
            continue;
        }
        if (is_non_visual_kind(el->kind) || !parent_node) continue;

        im_node *child = im_tree_create_node(tree, el->kind, el->name);
        if (!child) {
            ok = false;
            break;
        }
        child->templated_parent = ctrl;
        for (uint16_t p = 0; p < el->prop_count; p++) {
            const im_template_prop *pr = &props[el->prop_start + p];
            if (!apply_template_prop(child, palette, pr->name, &pr->value, false)) {
                im_tree_destroy_subtree(tree, child);
                child = NULL;
                ok = false;
                break;
            }
        }
        if (!ok) break;
        if (!im_tree_append_child(tree, parent_node, child)) {
            im_tree_destroy_subtree(tree, child);
            ok = false;
            break;
        }
        created[i] = child;
    }

    tree->alloc.free(tree->alloc.ctx, created, map_bytes);
    if (!ok) {
        im_tree_destroy_subtree(tree, ctrl);
        return NULL;
    }
    return ctrl;
}

im_node *im_tree_instantiate_custom_template(
    im_tree *tree,
    const im_palette *palette,
    const im_template *tpl,
    const im_template_setter *setters,
    const im_template_element *elems,
    const im_template_prop *props,
    const char *name) {
    return im_tree_instantiate_custom_template_ex(tree, palette, tpl, 1u, 0u, setters, elems, props, name);
}

im_node *im_tree_instantiate_template(im_tree *tree, const im_palette *palette, enum im_template_id id, const char *name) {
    if (!tree || id < 0 || id >= IM_TEMPLATE_COUNT) return NULL;
    return im_tree_instantiate_custom_template_ex(
        tree,
        palette,
        im_templates,
        IM_TEMPLATE_COUNT,
        (uint32_t)id,
        im_template_setters,
        im_template_elements,
        im_template_props,
        name);
}

/* Apply the shared focus ring dimensions to real and virtual controls. */
void im_node_init_focus_visual(im_node *node) {
    node->use_system_focus_visuals = true;
    node->focus_visual_margin = (im_thickness){ -3 * IM_ONE, -3 * IM_ONE, -3 * IM_ONE, -3 * IM_ONE };
    node->focus_visual_primary_thickness = (im_thickness){ 2 * IM_ONE, 2 * IM_ONE, 2 * IM_ONE, 2 * IM_ONE };
    node->focus_visual_secondary_thickness = (im_thickness){ 1 * IM_ONE, 1 * IM_ONE, 1 * IM_ONE, 1 * IM_ONE };
}
