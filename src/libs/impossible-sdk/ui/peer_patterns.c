/* Impossible UI: portable UIA pattern dispatch covering all 19 D07 T01 s8 patterns plus Text. Portable. */
#include "peer_internal.h"

static im_peer_result resolve_pattern(const im_peer_tree *tree, im_peer_id id, uint32_t required_bit,
                                      bool require_enabled, im_peer_slot **out_slot) {
    im_peer_slot *slot = NULL;
    im_peer_result r = im_peer_resolve_slot(tree, id, &slot);
    if (r != IM_PEER_OK) return r;
    if ((slot->pattern_mask & required_bit) == 0u || !slot->pattern_ops) {
        return IM_PEER_ERR_UNSUPPORTED;
    }
    if (require_enabled) {
        uint32_t eff = im_peer_effective_flags(tree, slot);
        if ((eff & IM_PEER_STATE_ENABLED) == 0u) return IM_PEER_ERR_DISABLED;
    }
    if (out_slot) *out_slot = slot;
    return IM_PEER_OK;
}

bool im_peer_supports_pattern(const im_peer_tree *tree, im_peer_id id, uint32_t required_mask) {
    im_peer_slot *slot = NULL;
    if (im_peer_resolve_slot(tree, id, &slot) != IM_PEER_OK || !slot) return false;
    return required_mask != IM_PAT_NONE && (slot->pattern_mask & required_mask) == required_mask && slot->pattern_ops != NULL;
}

/* 1. InvokePattern */
static im_peer_result im_peer_invoke_impl(im_peer_tree *tree, im_peer_id id) {
    im_peer_slot *slot = NULL;
    im_peer_result r = resolve_pattern(tree, id, IM_PAT_INVOKE, true, &slot);
    if (r != IM_PEER_OK) return r;
    if (!slot->pattern_ops->invoke) return IM_PEER_ERR_UNSUPPORTED;
    const im_peer_pattern_ops *ops = slot->pattern_ops;
    IM_CONTEXT void *ctx = slot->pattern_ctx;
    r = ops->invoke(tree, id, ctx);
    if (r == IM_PEER_OK && !im_peer_is_alive(tree, id)) return IM_PEER_ERR_REMOVED;
    if (r == IM_PEER_OK) {
        im_peer_event ev;
        im_peer_memzero(&ev, sizeof(ev));
        ev.kind = IM_PEER_EVENT_INVOKE;
        ev.peer = id;
        (void)im_peer_raise_event(tree, &ev);
        if (!im_peer_is_alive(tree, id)) return IM_PEER_ERR_REMOVED;
    }
    return r;
}

im_peer_result im_peer_invoke(im_peer_tree *tree, im_peer_id id) {
    if (!tree) return IM_PEER_ERR_INVALID;
    im_peer_dispatch_enter(tree);
    im_peer_result r = im_peer_invoke_impl(tree, id);
    im_peer_dispatch_leave(tree);
    return r;
}

/* 2. TogglePattern */
static im_peer_result im_peer_get_toggle_state_impl(im_peer_tree *tree, im_peer_id id, im_peer_toggle_state *out_state) {
    if (!out_state) return IM_PEER_ERR_INVALID;
    im_peer_slot *slot = NULL;
    im_peer_result r = resolve_pattern(tree, id, IM_PAT_TOGGLE, false, &slot);
    if (r != IM_PEER_OK) return r;
    if (!slot->pattern_ops->get_toggle_state) return IM_PEER_ERR_UNSUPPORTED;
    return slot->pattern_ops->get_toggle_state(tree, id, slot->pattern_ctx, out_state);
}

im_peer_result im_peer_get_toggle_state(im_peer_tree *tree, im_peer_id id, im_peer_toggle_state *out_state) {
    if (!tree) return IM_PEER_ERR_INVALID;
    im_peer_dispatch_enter(tree);
    im_peer_result r = im_peer_get_toggle_state_impl(tree, id, out_state);
    im_peer_dispatch_leave(tree);
    return r;
}

static im_peer_result im_peer_toggle_impl(im_peer_tree *tree, im_peer_id id) {
    im_peer_slot *slot = NULL;
    im_peer_result r = resolve_pattern(tree, id, IM_PAT_TOGGLE, true, &slot);
    if (r != IM_PEER_OK) return r;
    if (!slot->pattern_ops->toggle) return IM_PEER_ERR_UNSUPPORTED;
    const im_peer_pattern_ops *ops = slot->pattern_ops;
    IM_CONTEXT void *ctx = slot->pattern_ctx;
    im_peer_toggle_state before = IM_TOGGLE_STATE_OFF;
    bool had_before = ops->get_toggle_state &&
                      ops->get_toggle_state(tree, id, ctx, &before) == IM_PEER_OK;
    if (im_peer_resolve_slot(tree, id, &slot) != IM_PEER_OK) return IM_PEER_ERR_REMOVED;
    ops = slot->pattern_ops;
    ctx = slot->pattern_ctx;
    r = ops->toggle(tree, id, ctx);
    if (r == IM_PEER_OK && !im_peer_is_alive(tree, id)) return IM_PEER_ERR_REMOVED;
    if (r == IM_PEER_OK && ops->get_toggle_state) {
        im_peer_toggle_state after = before;
        if (ops->get_toggle_state(tree, id, ctx, &after) == IM_PEER_OK && (!had_before || after != before)) {
            im_peer_emit_prop_int(tree, id, IM_PEER_PROP_TOGGLE_STATE, (int64_t)before, (int64_t)after);
            if (!im_peer_is_alive(tree, id)) return IM_PEER_ERR_REMOVED;
        }
    }
    return r;
}

im_peer_result im_peer_toggle(im_peer_tree *tree, im_peer_id id) {
    if (!tree) return IM_PEER_ERR_INVALID;
    im_peer_dispatch_enter(tree);
    im_peer_result r = im_peer_toggle_impl(tree, id);
    im_peer_dispatch_leave(tree);
    return r;
}

/* 3. ValuePattern */
static im_peer_result im_peer_value_is_readonly_impl(im_peer_tree *tree, im_peer_id id, bool *out_readonly) {
    if (!out_readonly) return IM_PEER_ERR_INVALID;
    im_peer_slot *slot = NULL;
    im_peer_result r = resolve_pattern(tree, id, IM_PAT_VALUE, false, &slot);
    if (r != IM_PEER_OK) return r;
    if (slot->pattern_ops->value_is_readonly) {
        return slot->pattern_ops->value_is_readonly(tree, id, slot->pattern_ctx, out_readonly);
    }
    *out_readonly = (slot->state_flags & IM_PEER_STATE_READONLY) != 0u;
    return IM_PEER_OK;
}

im_peer_result im_peer_value_is_readonly(im_peer_tree *tree, im_peer_id id, bool *out_readonly) {
    if (!tree) return IM_PEER_ERR_INVALID;
    im_peer_dispatch_enter(tree);
    im_peer_result r = im_peer_value_is_readonly_impl(tree, id, out_readonly);
    im_peer_dispatch_leave(tree);
    return r;
}

static im_peer_result im_peer_get_value_impl(im_peer_tree *tree, im_peer_id id, char *buf, size_t cap, size_t *out_len) {
    if (!buf && cap > 0u) return IM_PEER_ERR_INVALID;
    im_peer_slot *slot = NULL;
    im_peer_result r = resolve_pattern(tree, id, IM_PAT_VALUE, false, &slot);
    if (r != IM_PEER_OK) return r;
    if (!slot->pattern_ops->get_value) return IM_PEER_ERR_UNSUPPORTED;
    return slot->pattern_ops->get_value(tree, id, slot->pattern_ctx, buf, cap, out_len);
}

im_peer_result im_peer_get_value(im_peer_tree *tree, im_peer_id id, char *buf, size_t cap, size_t *out_len) {
    if (!tree) return IM_PEER_ERR_INVALID;
    im_peer_dispatch_enter(tree);
    im_peer_result r = im_peer_get_value_impl(tree, id, buf, cap, out_len);
    im_peer_dispatch_leave(tree);
    return r;
}

static im_peer_result im_peer_set_value_impl(im_peer_tree *tree, im_peer_id id, const char *utf8, size_t len) {
    if (!utf8 && len > 0u) return IM_PEER_ERR_INVALID;
    im_peer_slot *slot = NULL;
    im_peer_result r = resolve_pattern(tree, id, IM_PAT_VALUE, true, &slot);
    if (r != IM_PEER_OK) return r;
    if (!slot->pattern_ops->set_value) return IM_PEER_ERR_UNSUPPORTED;
    const im_peer_pattern_ops *ops = slot->pattern_ops;
    IM_CONTEXT void *ctx = slot->pattern_ctx;
    bool ro = (slot->state_flags & IM_PEER_STATE_READONLY) != 0u;
    if (ops->value_is_readonly) {
        im_peer_result rro = ops->value_is_readonly(tree, id, ctx, &ro);
        if (rro != IM_PEER_OK) return rro;
        if (im_peer_resolve_slot(tree, id, &slot) != IM_PEER_OK) return IM_PEER_ERR_REMOVED;
        ops = slot->pattern_ops;
        ctx = slot->pattern_ctx;
    }
    if (ro) return IM_PEER_ERR_READONLY;

    char old_val[256];
    char *old_heap = NULL;
    size_t old_heap_cap = 0u;
    old_val[0] = '\0';
    size_t old_len = 0u;
    bool had_old = false;
    bool old_exact = true;
    const char *old_ptr = old_val;
    size_t old_cmp_len = 0u;
    if (ops->get_value &&
        ops->get_value(tree, id, ctx, old_val, sizeof(old_val), &old_len) == IM_PEER_OK) {
        had_old = true;
        old_cmp_len = im_peer_cstr_len(old_val);
        if (old_len >= sizeof(old_val)) {
            old_exact = false;
            if (tree->alloc.alloc && old_len + 1u > old_len) {
                if (im_peer_resolve_slot(tree, id, &slot) != IM_PEER_OK) return IM_PEER_ERR_REMOVED;
                ops = slot->pattern_ops;
                ctx = slot->pattern_ctx;
                old_heap = (char *)tree->alloc.alloc(tree->alloc.ctx, old_len + 1u);
                if (old_heap) {
                    old_heap_cap = old_len + 1u;
                    old_heap[0] = '\0';
                    if (ops->get_value && ops->get_value(tree, id, ctx, old_heap, old_heap_cap, &old_len) == IM_PEER_OK) {
                        old_ptr = old_heap;
                        old_cmp_len = im_peer_cstr_len(old_heap);
                        old_exact = (old_len < old_heap_cap);
                    }
                }
            }
        }
    }
    if (im_peer_resolve_slot(tree, id, &slot) != IM_PEER_OK) {
        if (old_heap) tree->alloc.free(tree->alloc.ctx, old_heap, old_heap_cap);
        return IM_PEER_ERR_REMOVED;
    }
    ops = slot->pattern_ops;
    ctx = slot->pattern_ctx;
    size_t actual_len = utf8 ? (len ? len : im_peer_cstr_len(utf8)) : 0u;
    r = ops->set_value(tree, id, ctx, utf8 ? utf8 : "", actual_len);
    if (r == IM_PEER_OK && !im_peer_is_alive(tree, id)) {
        if (old_heap) tree->alloc.free(tree->alloc.ctx, old_heap, old_heap_cap);
        return IM_PEER_ERR_REMOVED;
    }
    if (r == IM_PEER_OK && ops->get_value) {
        char new_val[256];
        char *new_heap = NULL;
        size_t new_heap_cap = 0u;
        new_val[0] = '\0';
        size_t new_len = 0u;
        if (ops->get_value(tree, id, ctx, new_val, sizeof(new_val), &new_len) == IM_PEER_OK) {
            const char *new_ptr = new_val;
            size_t new_cmp_len = im_peer_cstr_len(new_val);
            bool new_exact = true;
            if (new_len >= sizeof(new_val)) {
                new_exact = false;
                if (tree->alloc.alloc && new_len + 1u > new_len) {
                    if (im_peer_resolve_slot(tree, id, &slot) != IM_PEER_OK) {
                        if (old_heap) tree->alloc.free(tree->alloc.ctx, old_heap, old_heap_cap);
                        return IM_PEER_ERR_REMOVED;
                    }
                    ops = slot->pattern_ops;
                    ctx = slot->pattern_ctx;
                    new_heap = (char *)tree->alloc.alloc(tree->alloc.ctx, new_len + 1u);
                    if (new_heap) {
                        new_heap_cap = new_len + 1u;
                        new_heap[0] = '\0';
                        if (ops->get_value && ops->get_value(tree, id, ctx, new_heap, new_heap_cap, &new_len) == IM_PEER_OK) {
                            new_ptr = new_heap;
                            new_cmp_len = im_peer_cstr_len(new_heap);
                            new_exact = (new_len < new_heap_cap);
                        }
                    }
                }
            }
            if (!had_old || !old_exact || !new_exact || old_len != new_len || !im_peer_bytes_eq(old_ptr, old_cmp_len, new_ptr, new_cmp_len)) {
                im_peer_emit_prop_text(tree, id, IM_PEER_PROP_VALUE, had_old ? old_ptr : "", had_old ? old_cmp_len : 0u, new_ptr, new_cmp_len);
                if (!im_peer_is_alive(tree, id)) {
                    if (old_heap) tree->alloc.free(tree->alloc.ctx, old_heap, old_heap_cap);
                    if (new_heap) tree->alloc.free(tree->alloc.ctx, new_heap, new_heap_cap);
                    return IM_PEER_ERR_REMOVED;
                }
            }
        }
        if (new_heap) tree->alloc.free(tree->alloc.ctx, new_heap, new_heap_cap);
    }
    if (old_heap) tree->alloc.free(tree->alloc.ctx, old_heap, old_heap_cap);
    return r;
}

im_peer_result im_peer_set_value(im_peer_tree *tree, im_peer_id id, const char *utf8, size_t len) {
    if (!tree) return IM_PEER_ERR_INVALID;
    im_peer_dispatch_enter(tree);
    im_peer_result r = im_peer_set_value_impl(tree, id, utf8, len);
    im_peer_dispatch_leave(tree);
    return r;
}

/* 4. RangeValuePattern */
static im_peer_result im_peer_range_get_impl(im_peer_tree *tree, im_peer_id id, im_peer_range_info *out_info) {
    if (!out_info) return IM_PEER_ERR_INVALID;
    im_peer_slot *slot = NULL;
    im_peer_result r = resolve_pattern(tree, id, IM_PAT_RANGE_VALUE, false, &slot);
    if (r != IM_PEER_OK) return r;
    if (!slot->pattern_ops->range_get) return IM_PEER_ERR_UNSUPPORTED;
    return slot->pattern_ops->range_get(tree, id, slot->pattern_ctx, out_info);
}

im_peer_result im_peer_range_get(im_peer_tree *tree, im_peer_id id, im_peer_range_info *out_info) {
    if (!tree) return IM_PEER_ERR_INVALID;
    im_peer_dispatch_enter(tree);
    im_peer_result r = im_peer_range_get_impl(tree, id, out_info);
    im_peer_dispatch_leave(tree);
    return r;
}

static im_peer_result im_peer_range_set_value_impl(im_peer_tree *tree, im_peer_id id, im_fixed value) {
    im_peer_slot *slot = NULL;
    im_peer_result r = resolve_pattern(tree, id, IM_PAT_RANGE_VALUE, true, &slot);
    if (r != IM_PEER_OK) return r;
    if (!slot->pattern_ops->range_set_value || !slot->pattern_ops->range_get) return IM_PEER_ERR_UNSUPPORTED;
    const im_peer_pattern_ops *ops = slot->pattern_ops;
    IM_CONTEXT void *ctx = slot->pattern_ctx;
    im_peer_range_info info;
    im_peer_memzero(&info, sizeof(info));
    r = ops->range_get(tree, id, ctx, &info);
    if (r != IM_PEER_OK) return r;
    if (im_peer_resolve_slot(tree, id, &slot) != IM_PEER_OK) return IM_PEER_ERR_REMOVED;
    ops = slot->pattern_ops;
    ctx = slot->pattern_ctx;
    if (info.is_read_only || (slot->state_flags & IM_PEER_STATE_READONLY) != 0u) return IM_PEER_ERR_READONLY;
    if (value < info.minimum || value > info.maximum) return IM_PEER_ERR_OUT_OF_RANGE;
    r = ops->range_set_value(tree, id, ctx, value);
    if (r == IM_PEER_OK && !im_peer_is_alive(tree, id)) return IM_PEER_ERR_REMOVED;
    if (r == IM_PEER_OK) {
        im_peer_range_info after;
        im_peer_memzero(&after, sizeof(after));
        if (ops->range_get(tree, id, ctx, &after) == IM_PEER_OK && after.value != info.value) {
            im_peer_emit_prop_int(tree, id, IM_PEER_PROP_RANGE_VALUE, (int64_t)info.value, (int64_t)after.value);
            if (!im_peer_is_alive(tree, id)) return IM_PEER_ERR_REMOVED;
        }
    }
    return r;
}

im_peer_result im_peer_range_set_value(im_peer_tree *tree, im_peer_id id, im_fixed value) {
    if (!tree) return IM_PEER_ERR_INVALID;
    im_peer_dispatch_enter(tree);
    im_peer_result r = im_peer_range_set_value_impl(tree, id, value);
    im_peer_dispatch_leave(tree);
    return r;
}

/* 5. ExpandCollapsePattern */
static im_peer_result im_peer_get_expand_state_impl(im_peer_tree *tree, im_peer_id id, im_peer_expand_state *out_state) {
    if (!out_state) return IM_PEER_ERR_INVALID;
    im_peer_slot *slot = NULL;
    im_peer_result r = resolve_pattern(tree, id, IM_PAT_EXPAND_COLLAPSE, false, &slot);
    if (r != IM_PEER_OK) return r;
    if (!slot->pattern_ops->get_expand_state) return IM_PEER_ERR_UNSUPPORTED;
    return slot->pattern_ops->get_expand_state(tree, id, slot->pattern_ctx, out_state);
}

im_peer_result im_peer_get_expand_state(im_peer_tree *tree, im_peer_id id, im_peer_expand_state *out_state) {
    if (!tree) return IM_PEER_ERR_INVALID;
    im_peer_dispatch_enter(tree);
    im_peer_result r = im_peer_get_expand_state_impl(tree, id, out_state);
    im_peer_dispatch_leave(tree);
    return r;
}

static im_peer_result im_peer_expand_impl(im_peer_tree *tree, im_peer_id id) {
    im_peer_slot *slot = NULL;
    im_peer_result r = resolve_pattern(tree, id, IM_PAT_EXPAND_COLLAPSE, true, &slot);
    if (r != IM_PEER_OK) return r;
    if (!slot->pattern_ops->expand) return IM_PEER_ERR_UNSUPPORTED;
    im_peer_expand_state before = IM_EXPAND_COLLAPSED;
    bool had_before = slot->pattern_ops->get_expand_state &&
                      slot->pattern_ops->get_expand_state(tree, id, slot->pattern_ctx, &before) == IM_PEER_OK;
    if (!im_peer_is_alive(tree, id)) return IM_PEER_ERR_REMOVED;
    if (had_before && before == IM_EXPAND_LEAF_NODE) return IM_PEER_ERR_INVALID;
    const im_peer_pattern_ops *ops = slot->pattern_ops;
    IM_CONTEXT void *ctx = slot->pattern_ctx;
    r = ops->expand(tree, id, ctx);
    if (r == IM_PEER_OK && im_peer_is_alive(tree, id) && ops->get_expand_state) {
        im_peer_expand_state after = before;
        if (ops->get_expand_state(tree, id, ctx, &after) == IM_PEER_OK && (!had_before || after != before)) {
            im_peer_emit_prop_int(tree, id, IM_PEER_PROP_EXPAND_STATE, (int64_t)before, (int64_t)after);
        }
    }
    return r;
}

im_peer_result im_peer_expand(im_peer_tree *tree, im_peer_id id) {
    if (!tree) return IM_PEER_ERR_INVALID;
    im_peer_dispatch_enter(tree);
    im_peer_result r = im_peer_expand_impl(tree, id);
    im_peer_dispatch_leave(tree);
    return r;
}

static im_peer_result im_peer_collapse_impl(im_peer_tree *tree, im_peer_id id) {
    im_peer_slot *slot = NULL;
    im_peer_result r = resolve_pattern(tree, id, IM_PAT_EXPAND_COLLAPSE, true, &slot);
    if (r != IM_PEER_OK) return r;
    if (!slot->pattern_ops->collapse) return IM_PEER_ERR_UNSUPPORTED;
    im_peer_expand_state before = IM_EXPAND_EXPANDED;
    bool had_before = slot->pattern_ops->get_expand_state &&
                      slot->pattern_ops->get_expand_state(tree, id, slot->pattern_ctx, &before) == IM_PEER_OK;
    if (!im_peer_is_alive(tree, id)) return IM_PEER_ERR_REMOVED;
    if (had_before && before == IM_EXPAND_LEAF_NODE) return IM_PEER_ERR_INVALID;
    const im_peer_pattern_ops *ops = slot->pattern_ops;
    IM_CONTEXT void *ctx = slot->pattern_ctx;
    r = ops->collapse(tree, id, ctx);
    if (r == IM_PEER_OK && im_peer_is_alive(tree, id) && ops->get_expand_state) {
        im_peer_expand_state after = before;
        if (ops->get_expand_state(tree, id, ctx, &after) == IM_PEER_OK && (!had_before || after != before)) {
            im_peer_emit_prop_int(tree, id, IM_PEER_PROP_EXPAND_STATE, (int64_t)before, (int64_t)after);
        }
    }
    return r;
}

im_peer_result im_peer_collapse(im_peer_tree *tree, im_peer_id id) {
    if (!tree) return IM_PEER_ERR_INVALID;
    im_peer_dispatch_enter(tree);
    im_peer_result r = im_peer_collapse_impl(tree, id);
    im_peer_dispatch_leave(tree);
    return r;
}

/* 6 & 7. SelectionPattern & SelectionItemPattern */
static im_peer_result im_peer_selection_get_impl(im_peer_tree *tree, im_peer_id id, im_peer_selection_info *out_info) {
    if (!out_info) return IM_PEER_ERR_INVALID;
    im_peer_slot *slot = NULL;
    im_peer_result r = resolve_pattern(tree, id, IM_PAT_SELECTION, false, &slot);
    if (r != IM_PEER_OK) return r;
    if (!slot->pattern_ops->selection_get) return IM_PEER_ERR_UNSUPPORTED;
    return slot->pattern_ops->selection_get(tree, id, slot->pattern_ctx, out_info);
}

im_peer_result im_peer_selection_get(im_peer_tree *tree, im_peer_id id, im_peer_selection_info *out_info) {
    if (!tree) return IM_PEER_ERR_INVALID;
    im_peer_dispatch_enter(tree);
    im_peer_result r = im_peer_selection_get_impl(tree, id, out_info);
    im_peer_dispatch_leave(tree);
    return r;
}

static im_peer_result im_peer_selection_get_items_impl(im_peer_tree *tree, im_peer_id id,
                                           im_peer_id *out_ids, uint32_t cap, uint32_t *out_count) {
    if (!out_count || (!out_ids && cap > 0u)) return IM_PEER_ERR_INVALID;
    im_peer_slot *slot = NULL;
    im_peer_result r = resolve_pattern(tree, id, IM_PAT_SELECTION, false, &slot);
    if (r != IM_PEER_OK) return r;
    if (!slot->pattern_ops->selection_get_items) return IM_PEER_ERR_UNSUPPORTED;
    return slot->pattern_ops->selection_get_items(tree, id, slot->pattern_ctx, out_ids, cap, out_count);
}

im_peer_result im_peer_selection_get_items(im_peer_tree *tree, im_peer_id id,
                                           im_peer_id *out_ids, uint32_t cap, uint32_t *out_count) {
    if (!tree) return IM_PEER_ERR_INVALID;
    im_peer_dispatch_enter(tree);
    im_peer_result r = im_peer_selection_get_items_impl(tree, id, out_ids, cap, out_count);
    im_peer_dispatch_leave(tree);
    return r;
}

static im_peer_result im_peer_selection_item_is_selected_impl(im_peer_tree *tree, im_peer_id id,
                                                  bool *out_selected, im_peer_id *out_container) {
    if (!out_selected) return IM_PEER_ERR_INVALID;
    im_peer_slot *slot = NULL;
    im_peer_result r = resolve_pattern(tree, id, IM_PAT_SELECTION_ITEM, false, &slot);
    if (r != IM_PEER_OK) return r;
    if (!slot->pattern_ops->selection_item_is_selected) return IM_PEER_ERR_UNSUPPORTED;
    return slot->pattern_ops->selection_item_is_selected(tree, id, slot->pattern_ctx, out_selected, out_container);
}

im_peer_result im_peer_selection_item_is_selected(im_peer_tree *tree, im_peer_id id,
                                                  bool *out_selected, im_peer_id *out_container) {
    if (!tree) return IM_PEER_ERR_INVALID;
    im_peer_dispatch_enter(tree);
    im_peer_result r = im_peer_selection_item_is_selected_impl(tree, id, out_selected, out_container);
    im_peer_dispatch_leave(tree);
    return r;
}

static im_peer_result run_selection_item_op(im_peer_tree *tree, im_peer_id id, int op_kind) {
    im_peer_slot *slot = NULL;
    im_peer_result r = resolve_pattern(tree, id, IM_PAT_SELECTION_ITEM, true, &slot);
    if (r != IM_PEER_OK) return r;
    const im_peer_pattern_ops *ops = slot->pattern_ops;
    IM_CONTEXT void *ctx = slot->pattern_ctx;
    im_peer_result (*fn)(im_peer_tree *, im_peer_id, IM_CONTEXT void *) = NULL;
    im_peer_event_kind ev_kind = IM_PEER_EVENT_SELECTION_ITEM_SELECTED;
    if (op_kind == 0) {
        fn = ops->selection_item_select;
        ev_kind = IM_PEER_EVENT_SELECTION_ITEM_SELECTED;
    } else if (op_kind == 1) {
        fn = ops->selection_item_add;
        ev_kind = IM_PEER_EVENT_SELECTION_ITEM_ADDED;
    } else {
        fn = ops->selection_item_remove;
        ev_kind = IM_PEER_EVENT_SELECTION_ITEM_REMOVED;
    }
    if (!fn) return IM_PEER_ERR_UNSUPPORTED;
    bool before = false;
    im_peer_id container = IM_PEER_NONE;
    bool had_before = ops->selection_item_is_selected &&
                      ops->selection_item_is_selected(tree, id, ctx, &before, &container) == IM_PEER_OK;
    if (!im_peer_is_alive(tree, id)) return IM_PEER_ERR_REMOVED;
    r = fn(tree, id, ctx);
    if (r == IM_PEER_OK && !im_peer_is_alive(tree, id)) return IM_PEER_ERR_REMOVED;
    if (r == IM_PEER_OK) {
        bool after = before;
        if (ops->selection_item_is_selected &&
            ops->selection_item_is_selected(tree, id, ctx, &after, &container) == IM_PEER_OK) {
            if (!had_before || after != before) {
                im_peer_event ev;
                im_peer_memzero(&ev, sizeof(ev));
                ev.kind = ev_kind;
                ev.peer = id;
                ev.related_peer = container;
                (void)im_peer_raise_event(tree, &ev);
                if (!im_peer_is_alive(tree, id)) return IM_PEER_ERR_REMOVED;
                im_peer_emit_prop_int(tree, id, IM_PEER_PROP_IS_SELECTED, before ? 1 : 0, after ? 1 : 0);
                if (!im_peer_is_alive(tree, id)) return IM_PEER_ERR_REMOVED;
            }
        }
    }
    return r;
}

static im_peer_result im_peer_selection_item_select_impl(im_peer_tree *tree, im_peer_id id) {
    return run_selection_item_op(tree, id, 0);
}

im_peer_result im_peer_selection_item_select(im_peer_tree *tree, im_peer_id id) {
    if (!tree) return IM_PEER_ERR_INVALID;
    im_peer_dispatch_enter(tree);
    im_peer_result r = im_peer_selection_item_select_impl(tree, id);
    im_peer_dispatch_leave(tree);
    return r;
}

static im_peer_result im_peer_selection_item_add_impl(im_peer_tree *tree, im_peer_id id) {
    return run_selection_item_op(tree, id, 1);
}

im_peer_result im_peer_selection_item_add(im_peer_tree *tree, im_peer_id id) {
    if (!tree) return IM_PEER_ERR_INVALID;
    im_peer_dispatch_enter(tree);
    im_peer_result r = im_peer_selection_item_add_impl(tree, id);
    im_peer_dispatch_leave(tree);
    return r;
}

static im_peer_result im_peer_selection_item_remove_impl(im_peer_tree *tree, im_peer_id id) {
    return run_selection_item_op(tree, id, 2);
}

im_peer_result im_peer_selection_item_remove(im_peer_tree *tree, im_peer_id id) {
    if (!tree) return IM_PEER_ERR_INVALID;
    im_peer_dispatch_enter(tree);
    im_peer_result r = im_peer_selection_item_remove_impl(tree, id);
    im_peer_dispatch_leave(tree);
    return r;
}

/* 8 & 9. ScrollPattern & ScrollItemPattern */
static im_peer_result im_peer_scroll_impl(im_peer_tree *tree, im_peer_id id,
                              im_peer_scroll_amount h_amt, im_peer_scroll_amount v_amt) {
    if (h_amt < IM_SCROLL_LARGE_DECREMENT || h_amt > IM_SCROLL_SMALL_INCREMENT ||
        v_amt < IM_SCROLL_LARGE_DECREMENT || v_amt > IM_SCROLL_SMALL_INCREMENT) {
        return IM_PEER_ERR_INVALID;
    }
    im_peer_slot *slot = NULL;
    im_peer_result r = resolve_pattern(tree, id, IM_PAT_SCROLL, true, &slot);
    if (r != IM_PEER_OK) return r;
    if (!slot->pattern_ops->scroll) return IM_PEER_ERR_UNSUPPORTED;
    return slot->pattern_ops->scroll(tree, id, slot->pattern_ctx, h_amt, v_amt);
}

im_peer_result im_peer_scroll(im_peer_tree *tree, im_peer_id id,
                              im_peer_scroll_amount h_amt, im_peer_scroll_amount v_amt) {
    if (!tree) return IM_PEER_ERR_INVALID;
    im_peer_dispatch_enter(tree);
    im_peer_result r = im_peer_scroll_impl(tree, id, h_amt, v_amt);
    im_peer_dispatch_leave(tree);
    return r;
}

static im_peer_result im_peer_scroll_set_percent_impl(im_peer_tree *tree, im_peer_id id, im_fixed h_pct, im_fixed v_pct) {
    const im_fixed hundred = (im_fixed)(100 * IM_ONE);
    if ((h_pct != IM_FIXED_AUTO && (h_pct < 0 || h_pct > hundred)) ||
        (v_pct != IM_FIXED_AUTO && (v_pct < 0 || v_pct > hundred))) {
        return IM_PEER_ERR_OUT_OF_RANGE;
    }
    im_peer_slot *slot = NULL;
    im_peer_result r = resolve_pattern(tree, id, IM_PAT_SCROLL, true, &slot);
    if (r != IM_PEER_OK) return r;
    if (!slot->pattern_ops->scroll_set_percent) return IM_PEER_ERR_UNSUPPORTED;
    return slot->pattern_ops->scroll_set_percent(tree, id, slot->pattern_ctx, h_pct, v_pct);
}

im_peer_result im_peer_scroll_set_percent(im_peer_tree *tree, im_peer_id id, im_fixed h_pct, im_fixed v_pct) {
    if (!tree) return IM_PEER_ERR_INVALID;
    im_peer_dispatch_enter(tree);
    im_peer_result r = im_peer_scroll_set_percent_impl(tree, id, h_pct, v_pct);
    im_peer_dispatch_leave(tree);
    return r;
}

static im_peer_result im_peer_scroll_get_impl(im_peer_tree *tree, im_peer_id id, im_peer_scroll_info *out_info) {
    if (!out_info) return IM_PEER_ERR_INVALID;
    im_peer_slot *slot = NULL;
    im_peer_result r = resolve_pattern(tree, id, IM_PAT_SCROLL, false, &slot);
    if (r != IM_PEER_OK) return r;
    if (!slot->pattern_ops->scroll_get) return IM_PEER_ERR_UNSUPPORTED;
    return slot->pattern_ops->scroll_get(tree, id, slot->pattern_ctx, out_info);
}

im_peer_result im_peer_scroll_get(im_peer_tree *tree, im_peer_id id, im_peer_scroll_info *out_info) {
    if (!tree) return IM_PEER_ERR_INVALID;
    im_peer_dispatch_enter(tree);
    im_peer_result r = im_peer_scroll_get_impl(tree, id, out_info);
    im_peer_dispatch_leave(tree);
    return r;
}

static im_peer_result im_peer_scroll_into_view_impl(im_peer_tree *tree, im_peer_id id) {
    im_peer_slot *slot = NULL;
    im_peer_result r = resolve_pattern(tree, id, IM_PAT_SCROLL_ITEM, true, &slot);
    if (r != IM_PEER_OK) return r;
    if (!slot->pattern_ops->scroll_into_view) return IM_PEER_ERR_UNSUPPORTED;
    return slot->pattern_ops->scroll_into_view(tree, id, slot->pattern_ctx);
}

im_peer_result im_peer_scroll_into_view(im_peer_tree *tree, im_peer_id id) {
    if (!tree) return IM_PEER_ERR_INVALID;
    im_peer_dispatch_enter(tree);
    im_peer_result r = im_peer_scroll_into_view_impl(tree, id);
    im_peer_dispatch_leave(tree);
    return r;
}

/* 10 & 11. GridPattern & GridItemPattern */
static im_peer_result im_peer_grid_get_impl(im_peer_tree *tree, im_peer_id id, int32_t *out_rows, int32_t *out_cols) {
    if (!out_rows || !out_cols) return IM_PEER_ERR_INVALID;
    im_peer_slot *slot = NULL;
    im_peer_result r = resolve_pattern(tree, id, IM_PAT_GRID, false, &slot);
    if (r != IM_PEER_OK) return r;
    if (!slot->pattern_ops->grid_get) return IM_PEER_ERR_UNSUPPORTED;
    return slot->pattern_ops->grid_get(tree, id, slot->pattern_ctx, out_rows, out_cols);
}

im_peer_result im_peer_grid_get(im_peer_tree *tree, im_peer_id id, int32_t *out_rows, int32_t *out_cols) {
    if (!tree) return IM_PEER_ERR_INVALID;
    im_peer_dispatch_enter(tree);
    im_peer_result r = im_peer_grid_get_impl(tree, id, out_rows, out_cols);
    im_peer_dispatch_leave(tree);
    return r;
}

static im_peer_result im_peer_grid_get_item_impl(im_peer_tree *tree, im_peer_id id, int32_t row, int32_t col, im_peer_id *out_item) {
    if (!out_item) return IM_PEER_ERR_INVALID;
    if (row < 0 || col < 0) return IM_PEER_ERR_OUT_OF_RANGE;
    im_peer_slot *slot = NULL;
    im_peer_result r = resolve_pattern(tree, id, IM_PAT_GRID, false, &slot);
    if (r != IM_PEER_OK) return r;
    if (!slot->pattern_ops->grid_get_item) return IM_PEER_ERR_UNSUPPORTED;
    return slot->pattern_ops->grid_get_item(tree, id, slot->pattern_ctx, row, col, out_item);
}

im_peer_result im_peer_grid_get_item(im_peer_tree *tree, im_peer_id id, int32_t row, int32_t col, im_peer_id *out_item) {
    if (!tree) return IM_PEER_ERR_INVALID;
    im_peer_dispatch_enter(tree);
    im_peer_result r = im_peer_grid_get_item_impl(tree, id, row, col, out_item);
    im_peer_dispatch_leave(tree);
    return r;
}

static im_peer_result im_peer_grid_item_get_impl(im_peer_tree *tree, im_peer_id id, im_peer_grid_item_info *out_info) {
    if (!out_info) return IM_PEER_ERR_INVALID;
    im_peer_slot *slot = NULL;
    im_peer_result r = resolve_pattern(tree, id, IM_PAT_GRID_ITEM, false, &slot);
    if (r != IM_PEER_OK) return r;
    if (!slot->pattern_ops->grid_item_get) return IM_PEER_ERR_UNSUPPORTED;
    return slot->pattern_ops->grid_item_get(tree, id, slot->pattern_ctx, out_info);
}

im_peer_result im_peer_grid_item_get(im_peer_tree *tree, im_peer_id id, im_peer_grid_item_info *out_info) {
    if (!tree) return IM_PEER_ERR_INVALID;
    im_peer_dispatch_enter(tree);
    im_peer_result r = im_peer_grid_item_get_impl(tree, id, out_info);
    im_peer_dispatch_leave(tree);
    return r;
}

/* 12 & 13. TablePattern & TableItemPattern */
static im_peer_result im_peer_table_get_major_impl(im_peer_tree *tree, im_peer_id id, im_peer_row_or_column_major *out_major) {
    if (!out_major) return IM_PEER_ERR_INVALID;
    im_peer_slot *slot = NULL;
    im_peer_result r = resolve_pattern(tree, id, IM_PAT_TABLE, false, &slot);
    if (r != IM_PEER_OK) return r;
    if (!slot->pattern_ops->table_get_major) return IM_PEER_ERR_UNSUPPORTED;
    return slot->pattern_ops->table_get_major(tree, id, slot->pattern_ctx, out_major);
}

im_peer_result im_peer_table_get_major(im_peer_tree *tree, im_peer_id id, im_peer_row_or_column_major *out_major) {
    if (!tree) return IM_PEER_ERR_INVALID;
    im_peer_dispatch_enter(tree);
    im_peer_result r = im_peer_table_get_major_impl(tree, id, out_major);
    im_peer_dispatch_leave(tree);
    return r;
}

static im_peer_result im_peer_table_get_headers_impl(im_peer_tree *tree, im_peer_id id, bool column_headers,
                                         im_peer_id *out_ids, uint32_t cap, uint32_t *out_count) {
    if (!out_count || (!out_ids && cap > 0u)) return IM_PEER_ERR_INVALID;
    im_peer_slot *slot = NULL;
    im_peer_result r = resolve_pattern(tree, id, IM_PAT_TABLE, false, &slot);
    if (r != IM_PEER_OK) return r;
    if (!slot->pattern_ops->table_get_headers) return IM_PEER_ERR_UNSUPPORTED;
    return slot->pattern_ops->table_get_headers(tree, id, slot->pattern_ctx, column_headers, out_ids, cap, out_count);
}

im_peer_result im_peer_table_get_headers(im_peer_tree *tree, im_peer_id id, bool column_headers,
                                         im_peer_id *out_ids, uint32_t cap, uint32_t *out_count) {
    if (!tree) return IM_PEER_ERR_INVALID;
    im_peer_dispatch_enter(tree);
    im_peer_result r = im_peer_table_get_headers_impl(tree, id, column_headers, out_ids, cap, out_count);
    im_peer_dispatch_leave(tree);
    return r;
}

static im_peer_result im_peer_table_item_get_headers_impl(im_peer_tree *tree, im_peer_id id, bool column_headers,
                                              im_peer_id *out_ids, uint32_t cap, uint32_t *out_count) {
    if (!out_count || (!out_ids && cap > 0u)) return IM_PEER_ERR_INVALID;
    im_peer_slot *slot = NULL;
    im_peer_result r = resolve_pattern(tree, id, IM_PAT_TABLE_ITEM, false, &slot);
    if (r != IM_PEER_OK) return r;
    if (!slot->pattern_ops->table_item_get_headers) return IM_PEER_ERR_UNSUPPORTED;
    return slot->pattern_ops->table_item_get_headers(tree, id, slot->pattern_ctx, column_headers, out_ids, cap, out_count);
}

im_peer_result im_peer_table_item_get_headers(im_peer_tree *tree, im_peer_id id, bool column_headers,
                                              im_peer_id *out_ids, uint32_t cap, uint32_t *out_count) {
    if (!tree) return IM_PEER_ERR_INVALID;
    im_peer_dispatch_enter(tree);
    im_peer_result r = im_peer_table_item_get_headers_impl(tree, id, column_headers, out_ids, cap, out_count);
    im_peer_dispatch_leave(tree);
    return r;
}

/* 14 & 15. ItemContainerPattern & VirtualizedItemPattern */
static im_peer_result im_peer_find_item_by_property_impl(im_peer_tree *tree, im_peer_id id, im_peer_id start_after,
                                             im_peer_property prop, const char *value_utf8, size_t value_len,
                                             im_peer_id *out_item) {
    if (!out_item || (!value_utf8 && value_len > 0u)) return IM_PEER_ERR_INVALID;
    *out_item = IM_PEER_NONE;
    if (start_after != IM_PEER_NONE) {
        im_peer_result sr = im_peer_resolve_slot(tree, start_after, NULL);
        if (sr != IM_PEER_OK) return sr;
    }
    im_peer_slot *slot = NULL;
    im_peer_result r = resolve_pattern(tree, id, IM_PAT_ITEM_CONTAINER, false, &slot);
    if (r != IM_PEER_OK) return r;
    if (!slot->pattern_ops->find_item_by_property) return IM_PEER_ERR_UNSUPPORTED;
    size_t len = value_utf8 ? (value_len ? value_len : im_peer_cstr_len(value_utf8)) : 0u;
    return slot->pattern_ops->find_item_by_property(tree, id, slot->pattern_ctx, start_after, prop,
                                                    value_utf8 ? value_utf8 : "", len, out_item);
}

im_peer_result im_peer_find_item_by_property(im_peer_tree *tree, im_peer_id id, im_peer_id start_after,
                                             im_peer_property prop, const char *value_utf8, size_t value_len,
                                             im_peer_id *out_item) {
    if (!tree) return IM_PEER_ERR_INVALID;
    im_peer_dispatch_enter(tree);
    im_peer_result r = im_peer_find_item_by_property_impl(tree, id, start_after, prop, value_utf8, value_len, out_item);
    im_peer_dispatch_leave(tree);
    return r;
}

static im_peer_result im_peer_realize_impl(im_peer_tree *tree, im_peer_id id) {
    im_peer_slot *slot = NULL;
    im_peer_result r = resolve_pattern(tree, id, IM_PAT_VIRTUALIZED_ITEM, true, &slot);
    if (r != IM_PEER_OK) return r;
    if (!slot->pattern_ops->realize) return IM_PEER_ERR_UNSUPPORTED;
    return slot->pattern_ops->realize(tree, id, slot->pattern_ctx);
}

im_peer_result im_peer_realize(im_peer_tree *tree, im_peer_id id) {
    if (!tree) return IM_PEER_ERR_INVALID;
    im_peer_dispatch_enter(tree);
    im_peer_result r = im_peer_realize_impl(tree, id);
    im_peer_dispatch_leave(tree);
    return r;
}

/* 16 & 17. DragPattern & DropTargetPattern */
static im_peer_result im_peer_drag_get_impl(im_peer_tree *tree, im_peer_id id, im_peer_drag_info *out_info) {
    if (!out_info) return IM_PEER_ERR_INVALID;
    im_peer_memzero(out_info, sizeof(*out_info));
    im_peer_slot *slot = NULL;
    im_peer_result r = resolve_pattern(tree, id, IM_PAT_DRAG, false, &slot);
    if (r != IM_PEER_OK) return r;
    if (!slot->pattern_ops->drag_get) return IM_PEER_ERR_UNSUPPORTED;
    return slot->pattern_ops->drag_get(tree, id, slot->pattern_ctx, out_info);
}

im_peer_result im_peer_drag_get(im_peer_tree *tree, im_peer_id id, im_peer_drag_info *out_info) {
    if (!tree) return IM_PEER_ERR_INVALID;
    im_peer_dispatch_enter(tree);
    im_peer_result r = im_peer_drag_get_impl(tree, id, out_info);
    im_peer_dispatch_leave(tree);
    return r;
}

static im_peer_result im_peer_drag_get_grabbed_items_impl(im_peer_tree *tree, im_peer_id id,
                                              im_peer_id *out_ids, uint32_t cap, uint32_t *out_count) {
    if (!out_count || (cap > 0u && !out_ids)) return IM_PEER_ERR_INVALID;
    *out_count = 0u;
    im_peer_slot *slot = NULL;
    im_peer_result r = resolve_pattern(tree, id, IM_PAT_DRAG, false, &slot);
    if (r != IM_PEER_OK) return r;
    if (!slot->pattern_ops->drag_get_grabbed_items) return IM_PEER_OK;
    return slot->pattern_ops->drag_get_grabbed_items(tree, id, slot->pattern_ctx, out_ids, cap, out_count);
}

im_peer_result im_peer_drag_get_grabbed_items(im_peer_tree *tree, im_peer_id id,
                                              im_peer_id *out_ids, uint32_t cap, uint32_t *out_count) {
    if (!tree) return IM_PEER_ERR_INVALID;
    im_peer_dispatch_enter(tree);
    im_peer_result r = im_peer_drag_get_grabbed_items_impl(tree, id, out_ids, cap, out_count);
    im_peer_dispatch_leave(tree);
    return r;
}

static im_peer_result im_peer_drop_target_get_impl(im_peer_tree *tree, im_peer_id id, im_peer_drop_target_info *out_info) {
    if (!out_info) return IM_PEER_ERR_INVALID;
    im_peer_memzero(out_info, sizeof(*out_info));
    im_peer_slot *slot = NULL;
    im_peer_result r = resolve_pattern(tree, id, IM_PAT_DROP_TARGET, false, &slot);
    if (r != IM_PEER_OK) return r;
    if (!slot->pattern_ops->drop_target_get) return IM_PEER_ERR_UNSUPPORTED;
    return slot->pattern_ops->drop_target_get(tree, id, slot->pattern_ctx, out_info);
}

im_peer_result im_peer_drop_target_get(im_peer_tree *tree, im_peer_id id, im_peer_drop_target_info *out_info) {
    if (!tree) return IM_PEER_ERR_INVALID;
    im_peer_dispatch_enter(tree);
    im_peer_result r = im_peer_drop_target_get_impl(tree, id, out_info);
    im_peer_dispatch_leave(tree);
    return r;
}

/* 18. WindowPattern */
static im_peer_result im_peer_window_get_impl(im_peer_tree *tree, im_peer_id id, im_peer_window_info *out_info) {
    if (!out_info) return IM_PEER_ERR_INVALID;
    im_peer_memzero(out_info, sizeof(*out_info));
    im_peer_slot *slot = NULL;
    im_peer_result r = resolve_pattern(tree, id, IM_PAT_WINDOW, false, &slot);
    if (r != IM_PEER_OK) return r;
    if (!slot->pattern_ops->window_get) return IM_PEER_ERR_UNSUPPORTED;
    return slot->pattern_ops->window_get(tree, id, slot->pattern_ctx, out_info);
}

im_peer_result im_peer_window_get(im_peer_tree *tree, im_peer_id id, im_peer_window_info *out_info) {
    if (!tree) return IM_PEER_ERR_INVALID;
    im_peer_dispatch_enter(tree);
    im_peer_result r = im_peer_window_get_impl(tree, id, out_info);
    im_peer_dispatch_leave(tree);
    return r;
}

static im_peer_result im_peer_window_wait_for_input_idle_impl(im_peer_tree *tree, im_peer_id id,
                                                  int32_t milliseconds, bool *out_idle) {
    if (!out_idle || milliseconds < 0) return IM_PEER_ERR_INVALID;
    *out_idle = false;
    im_peer_slot *slot = NULL;
    im_peer_result r = resolve_pattern(tree, id, IM_PAT_WINDOW, false, &slot);
    if (r != IM_PEER_OK) return r;
    if (!slot->pattern_ops->window_wait_for_input_idle) {
        im_peer_window_info info;
        im_peer_memzero(&info, sizeof(info));
        if (slot->pattern_ops->window_get &&
            slot->pattern_ops->window_get(tree, id, slot->pattern_ctx, &info) == IM_PEER_OK) {
            *out_idle = (info.interaction_state == IM_WINDOW_INTERACTION_READY_FOR_USER_INTERACTION ||
                         info.interaction_state == IM_WINDOW_INTERACTION_RUNNING);
        } else {
            *out_idle = true;
        }
        return IM_PEER_OK;
    }
    return slot->pattern_ops->window_wait_for_input_idle(tree, id, slot->pattern_ctx, milliseconds, out_idle);
}

im_peer_result im_peer_window_wait_for_input_idle(im_peer_tree *tree, im_peer_id id,
                                                  int32_t milliseconds, bool *out_idle) {
    if (!tree) return IM_PEER_ERR_INVALID;
    im_peer_dispatch_enter(tree);
    im_peer_result r = im_peer_window_wait_for_input_idle_impl(tree, id, milliseconds, out_idle);
    im_peer_dispatch_leave(tree);
    return r;
}

static im_peer_result im_peer_window_close_impl(im_peer_tree *tree, im_peer_id id) {
    im_peer_slot *slot = NULL;
    im_peer_result r = resolve_pattern(tree, id, IM_PAT_WINDOW, true, &slot);
    if (r != IM_PEER_OK) return r;
    if (!slot->pattern_ops->window_close) return IM_PEER_ERR_UNSUPPORTED;
    const im_peer_pattern_ops *ops = slot->pattern_ops;
    IM_CONTEXT void *ctx = slot->pattern_ctx;
    im_peer_dispatch_enter(tree);
    r = ops->window_close(tree, id, ctx);
    if (r == IM_PEER_OK && !tree->destroy_pending) {
        im_peer_event ev;
        im_peer_memzero(&ev, sizeof(ev));
        ev.kind = IM_PEER_EVENT_WINDOW_CLOSED;
        ev.peer = id;
        (void)im_peer_raise_event(tree, &ev);
    }
    im_peer_dispatch_leave(tree);
    return r;
}

im_peer_result im_peer_window_close(im_peer_tree *tree, im_peer_id id) {
    if (!tree) return IM_PEER_ERR_INVALID;
    im_peer_dispatch_enter(tree);
    im_peer_result r = im_peer_window_close_impl(tree, id);
    im_peer_dispatch_leave(tree);
    return r;
}

static im_peer_result im_peer_window_set_visual_state_impl(im_peer_tree *tree, im_peer_id id, im_peer_window_visual_state state) {
    if (state < IM_WINDOW_VISUAL_NORMAL || state > IM_WINDOW_VISUAL_MINIMIZED) return IM_PEER_ERR_INVALID;
    im_peer_slot *slot = NULL;
    im_peer_result r = resolve_pattern(tree, id, IM_PAT_WINDOW, true, &slot);
    if (r != IM_PEER_OK) return r;
    if (!slot->pattern_ops->window_set_visual_state) return IM_PEER_ERR_UNSUPPORTED;
    im_peer_window_info before;
    im_peer_memzero(&before, sizeof(before));
    bool had_before = slot->pattern_ops->window_get &&
                      slot->pattern_ops->window_get(tree, id, slot->pattern_ctx, &before) == IM_PEER_OK;
    if (!im_peer_is_alive(tree, id)) return IM_PEER_ERR_REMOVED;
    if (had_before) {
        if (state == IM_WINDOW_VISUAL_MAXIMIZED && !before.can_maximize) return IM_PEER_ERR_UNSUPPORTED;
        if (state == IM_WINDOW_VISUAL_MINIMIZED && !before.can_minimize) return IM_PEER_ERR_UNSUPPORTED;
    }
    const im_peer_pattern_ops *ops = slot->pattern_ops;
    IM_CONTEXT void *ctx = slot->pattern_ctx;
    r = ops->window_set_visual_state(tree, id, ctx, state);
    if (r == IM_PEER_OK && im_peer_is_alive(tree, id) && ops->window_get) {
        im_peer_window_info after;
        im_peer_memzero(&after, sizeof(after));
        if (ops->window_get(tree, id, ctx, &after) == IM_PEER_OK && (!had_before || after.visual_state != before.visual_state)) {
            im_peer_emit_prop_int(tree, id, IM_PEER_PROP_WINDOW_VISUAL_STATE,
                                  (int64_t)before.visual_state, (int64_t)after.visual_state);
        }
    }
    return r;
}

im_peer_result im_peer_window_set_visual_state(im_peer_tree *tree, im_peer_id id, im_peer_window_visual_state state) {
    if (!tree) return IM_PEER_ERR_INVALID;
    im_peer_dispatch_enter(tree);
    im_peer_result r = im_peer_window_set_visual_state_impl(tree, id, state);
    im_peer_dispatch_leave(tree);
    return r;
}

/* 19. TransformPattern */
static im_peer_result im_peer_transform_get_impl(im_peer_tree *tree, im_peer_id id, im_peer_transform_info *out_info) {
    if (!out_info) return IM_PEER_ERR_INVALID;
    im_peer_slot *slot = NULL;
    im_peer_result r = resolve_pattern(tree, id, IM_PAT_TRANSFORM, false, &slot);
    if (r != IM_PEER_OK) return r;
    if (!slot->pattern_ops->transform_get) return IM_PEER_ERR_UNSUPPORTED;
    return slot->pattern_ops->transform_get(tree, id, slot->pattern_ctx, out_info);
}

im_peer_result im_peer_transform_get(im_peer_tree *tree, im_peer_id id, im_peer_transform_info *out_info) {
    if (!tree) return IM_PEER_ERR_INVALID;
    im_peer_dispatch_enter(tree);
    im_peer_result r = im_peer_transform_get_impl(tree, id, out_info);
    im_peer_dispatch_leave(tree);
    return r;
}

static im_peer_result im_peer_transform_move_impl(im_peer_tree *tree, im_peer_id id, im_fixed x, im_fixed y) {
    im_peer_slot *slot = NULL;
    im_peer_result r = resolve_pattern(tree, id, IM_PAT_TRANSFORM, true, &slot);
    if (r != IM_PEER_OK) return r;
    if (!slot->pattern_ops->transform_move) return IM_PEER_ERR_UNSUPPORTED;
    if (slot->pattern_ops->transform_get) {
        im_peer_transform_info ti;
        im_peer_memzero(&ti, sizeof(ti));
        if (slot->pattern_ops->transform_get(tree, id, slot->pattern_ctx, &ti) == IM_PEER_OK && !ti.can_move) {
            return IM_PEER_ERR_UNSUPPORTED;
        }
        if (!im_peer_is_alive(tree, id)) return IM_PEER_ERR_REMOVED;
    }
    return slot->pattern_ops->transform_move(tree, id, slot->pattern_ctx, x, y);
}

im_peer_result im_peer_transform_move(im_peer_tree *tree, im_peer_id id, im_fixed x, im_fixed y) {
    if (!tree) return IM_PEER_ERR_INVALID;
    im_peer_dispatch_enter(tree);
    im_peer_result r = im_peer_transform_move_impl(tree, id, x, y);
    im_peer_dispatch_leave(tree);
    return r;
}

static im_peer_result im_peer_transform_resize_impl(im_peer_tree *tree, im_peer_id id, im_fixed width, im_fixed height) {
    if (width < 0 || height < 0) return IM_PEER_ERR_OUT_OF_RANGE;
    im_peer_slot *slot = NULL;
    im_peer_result r = resolve_pattern(tree, id, IM_PAT_TRANSFORM, true, &slot);
    if (r != IM_PEER_OK) return r;
    if (!slot->pattern_ops->transform_resize) return IM_PEER_ERR_UNSUPPORTED;
    if (slot->pattern_ops->transform_get) {
        im_peer_transform_info ti;
        im_peer_memzero(&ti, sizeof(ti));
        if (slot->pattern_ops->transform_get(tree, id, slot->pattern_ctx, &ti) == IM_PEER_OK && !ti.can_resize) {
            return IM_PEER_ERR_UNSUPPORTED;
        }
        if (!im_peer_is_alive(tree, id)) return IM_PEER_ERR_REMOVED;
    }
    return slot->pattern_ops->transform_resize(tree, id, slot->pattern_ctx, width, height);
}

im_peer_result im_peer_transform_resize(im_peer_tree *tree, im_peer_id id, im_fixed width, im_fixed height) {
    if (!tree) return IM_PEER_ERR_INVALID;
    im_peer_dispatch_enter(tree);
    im_peer_result r = im_peer_transform_resize_impl(tree, id, width, height);
    im_peer_dispatch_leave(tree);
    return r;
}

static im_peer_result im_peer_transform_rotate_impl(im_peer_tree *tree, im_peer_id id, im_fixed degrees) {
    im_peer_slot *slot = NULL;
    im_peer_result r = resolve_pattern(tree, id, IM_PAT_TRANSFORM, true, &slot);
    if (r != IM_PEER_OK) return r;
    if (!slot->pattern_ops->transform_rotate) return IM_PEER_ERR_UNSUPPORTED;
    if (slot->pattern_ops->transform_get) {
        im_peer_transform_info ti;
        im_peer_memzero(&ti, sizeof(ti));
        if (slot->pattern_ops->transform_get(tree, id, slot->pattern_ctx, &ti) == IM_PEER_OK && !ti.can_rotate) {
            return IM_PEER_ERR_UNSUPPORTED;
        }
        if (!im_peer_is_alive(tree, id)) return IM_PEER_ERR_REMOVED;
    }
    return slot->pattern_ops->transform_rotate(tree, id, slot->pattern_ctx, degrees);
}

im_peer_result im_peer_transform_rotate(im_peer_tree *tree, im_peer_id id, im_fixed degrees) {
    if (!tree) return IM_PEER_ERR_INVALID;
    im_peer_dispatch_enter(tree);
    im_peer_result r = im_peer_transform_rotate_impl(tree, id, degrees);
    im_peer_dispatch_leave(tree);
    return r;
}

/* 20. TextPattern */
static im_peer_result im_peer_text_get_document_impl(im_peer_tree *tree, im_peer_id id, char *buf, size_t cap, size_t *out_len) {
    if (!buf && cap > 0u) return IM_PEER_ERR_INVALID;
    im_peer_slot *slot = NULL;
    im_peer_result r = resolve_pattern(tree, id, IM_PAT_TEXT, false, &slot);
    if (r != IM_PEER_OK) return r;
    if (!slot->pattern_ops->text_get_document) return IM_PEER_ERR_UNSUPPORTED;
    return slot->pattern_ops->text_get_document(tree, id, slot->pattern_ctx, buf, cap, out_len);
}

im_peer_result im_peer_text_get_document(im_peer_tree *tree, im_peer_id id, char *buf, size_t cap, size_t *out_len) {
    if (!tree) return IM_PEER_ERR_INVALID;
    im_peer_dispatch_enter(tree);
    im_peer_result r = im_peer_text_get_document_impl(tree, id, buf, cap, out_len);
    im_peer_dispatch_leave(tree);
    return r;
}

static im_peer_result im_peer_text_get_selection_impl(im_peer_tree *tree, im_peer_id id, uint32_t *out_start, uint32_t *out_end) {
    if (!out_start || !out_end) return IM_PEER_ERR_INVALID;
    im_peer_slot *slot = NULL;
    im_peer_result r = resolve_pattern(tree, id, IM_PAT_TEXT, false, &slot);
    if (r != IM_PEER_OK) return r;
    if (!slot->pattern_ops->text_get_selection) return IM_PEER_ERR_UNSUPPORTED;
    return slot->pattern_ops->text_get_selection(tree, id, slot->pattern_ctx, out_start, out_end);
}

im_peer_result im_peer_text_get_selection(im_peer_tree *tree, im_peer_id id, uint32_t *out_start, uint32_t *out_end) {
    if (!tree) return IM_PEER_ERR_INVALID;
    im_peer_dispatch_enter(tree);
    im_peer_result r = im_peer_text_get_selection_impl(tree, id, out_start, out_end);
    im_peer_dispatch_leave(tree);
    return r;
}

static im_peer_result im_peer_text_set_selection_impl(im_peer_tree *tree, im_peer_id id, uint32_t start, uint32_t end) {
    im_peer_slot *slot = NULL;
    im_peer_result r = resolve_pattern(tree, id, IM_PAT_TEXT, true, &slot);
    if (r != IM_PEER_OK) return r;
    if (!slot->pattern_ops->text_set_selection) return IM_PEER_ERR_UNSUPPORTED;
    const im_peer_pattern_ops *ops = slot->pattern_ops;
    IM_CONTEXT void *ctx = slot->pattern_ctx;
    uint32_t old_s = 0u, old_e = 0u;
    bool had_old = ops->text_get_selection &&
                   ops->text_get_selection(tree, id, ctx, &old_s, &old_e) == IM_PEER_OK;
    if (im_peer_resolve_slot(tree, id, &slot) != IM_PEER_OK) return IM_PEER_ERR_REMOVED;
    ops = slot->pattern_ops;
    ctx = slot->pattern_ctx;
    r = ops->text_set_selection(tree, id, ctx, start, end);
    if (r == IM_PEER_OK && !im_peer_is_alive(tree, id)) return IM_PEER_ERR_REMOVED;
    if (r == IM_PEER_OK && ops->text_get_selection) {
        uint32_t new_s = old_s, new_e = old_e;
        if (ops->text_get_selection(tree, id, ctx, &new_s, &new_e) == IM_PEER_OK &&
            (!had_old || new_s != old_s || new_e != old_e)) {
            im_peer_event ev;
            im_peer_memzero(&ev, sizeof(ev));
            ev.kind = IM_PEER_EVENT_TEXT_SELECTION_CHANGED;
            ev.peer = id;
            ev.old_int = (int64_t)old_s;
            ev.new_int = (int64_t)new_s;
            (void)im_peer_raise_event(tree, &ev);
            if (!im_peer_is_alive(tree, id)) return IM_PEER_ERR_REMOVED;
        }
    }
    return r;
}

im_peer_result im_peer_text_set_selection(im_peer_tree *tree, im_peer_id id, uint32_t start, uint32_t end) {
    if (!tree) return IM_PEER_ERR_INVALID;
    im_peer_dispatch_enter(tree);
    im_peer_result r = im_peer_text_set_selection_impl(tree, id, start, end);
    im_peer_dispatch_leave(tree);
    return r;
}
