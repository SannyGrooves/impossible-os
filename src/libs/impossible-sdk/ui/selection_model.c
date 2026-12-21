/* Portable identity-preserving selection model over an im_data_list or im_list_view_model. */
#include "selection_model.h"

static void sm_zero(void *dst, size_t n) {
    uint8_t *p = (uint8_t *)dst;
    for (size_t i = 0; i < n; i++) p[i] = 0u;
}

static void sm_copy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0; i < n; i++) d[i] = s[i];
}

static uint32_t sm_source_count(const im_selection_model *sm) {
    if (!sm) return 0u;
    if (sm->source_view) return im_list_view_model_count(sm->source_view);
    if (sm->source_list) return im_list_count(sm->source_list);
    return 0u;
}

static im_list_item_id sm_source_id_at(const im_selection_model *sm, uint32_t index) {
    if (!sm) return 0u;
    if (sm->source_view) return im_list_view_model_id_at(sm->source_view, index);
    if (sm->source_list) return im_list_id_at(sm->source_list, index);
    return 0u;
}

static uint32_t sm_source_find_id(const im_selection_model *sm, im_list_item_id id) {
    if (!sm || id == 0u) return UINT32_MAX;
    if (sm->source_view) return im_list_view_model_find_id(sm->source_view, id);
    if (sm->source_list) return im_list_find_id(sm->source_list, id);
    return UINT32_MAX;
}

static uint32_t sm_find_selected_pos(const im_selection_model *sm, im_list_item_id id) {
    if (!sm || id == 0u) return UINT32_MAX;
    for (uint32_t i = 0u; i < sm->selected_count; i++) {
        if (sm->selected_ids[i] == id) return i;
    }
    return UINT32_MAX;
}

static bool sm_ensure_cap(im_selection_model *sm, uint32_t min_cap) {
    if (min_cap <= sm->selected_cap) return true;
    if (!sm->alloc.alloc) return false;
    uint32_t new_cap = sm->selected_cap ? sm->selected_cap : 8u;
    while (new_cap < min_cap) {
        if (new_cap > UINT32_MAX / 2u) {
            new_cap = min_cap;
            break;
        }
        new_cap *= 2u;
    }
    if ((size_t)new_cap > SIZE_MAX / sizeof(im_list_item_id)) return false;
    im_list_item_id *next =
        (im_list_item_id *)sm->alloc.alloc(sm->alloc.ctx, (size_t)new_cap * sizeof(im_list_item_id));
    if (!next) return false;
    if (sm->selected_ids) {
        sm_copy(next, sm->selected_ids, (size_t)sm->selected_count * sizeof(im_list_item_id));
        if (sm->alloc.free) sm->alloc.free(sm->alloc.ctx, sm->selected_ids, (size_t)sm->selected_cap * sizeof(im_list_item_id));
    }
    sm->selected_ids = next;
    sm->selected_cap = new_cap;
    return true;
}

static void sm_compact_listeners(im_selection_model *sm) {
    if (!sm || sm->dispatch_depth > 0u) return;
    uint32_t w = 0u;
    for (uint32_t i = 0u; i < sm->listener_count; i++) {
        if (sm->listeners[i].active) {
            sm->listeners[i].added_during_dispatch = false;
            if (w != i) sm->listeners[w] = sm->listeners[i];
            w++;
        }
    }
    sm->listener_count = w;
}

static void sm_free_storage(im_selection_model *sm) {
    if (sm->selected_ids && sm->alloc.free) sm->alloc.free(sm->alloc.ctx, sm->selected_ids, (size_t)sm->selected_cap * sizeof(im_list_item_id));
    if (sm->listeners && sm->alloc.free) sm->alloc.free(sm->alloc.ctx, sm->listeners, (size_t)sm->listener_cap * sizeof(im_selection_listener_slot));
    sm_zero(sm, sizeof(*sm));
}

static void sm_notify(im_selection_model *sm, uint32_t flags);

static void sm_finish_dispatch(im_selection_model *sm) {
    if (!sm || sm->dispatch_depth > 0u) return;
    if (sm->destroy_pending) {
        if (!sm->destroyed_notified) {
            sm->destroyed_notified = true;
            sm_notify(sm, IM_SEL_CHANGED_DESTROYED);
            return;
        }
        sm_free_storage(sm);
    } else {
        sm_compact_listeners(sm);
    }
}

static void sm_notify(im_selection_model *sm, uint32_t flags) {
    if (!sm || flags == 0u) return;
    sm->dispatch_depth++;
    uint32_t limit = sm->listener_count;
    for (uint32_t i = 0u; i < limit; i++) {
        if (i >= sm->listener_count) break;
        if (sm->destroy_pending && !(flags & IM_SEL_CHANGED_DESTROYED)) break;
        im_selection_listener_slot *s = &sm->listeners[i];
        if (s->active && !s->added_during_dispatch && s->fn) {
            im_selection_listener_fn fn = s->fn;
            void *ctx = s->ctx;
            fn(sm, flags, ctx);
        }
    }
    sm->dispatch_depth--;
    sm_finish_dispatch(sm);
}

static bool sm_remove_selected_id(im_selection_model *sm, im_list_item_id id) {
    uint32_t pos = sm_find_selected_pos(sm, id);
    if (pos == UINT32_MAX) return false;
    for (uint32_t i = pos; i + 1u < sm->selected_count; i++) {
        sm->selected_ids[i] = sm->selected_ids[i + 1u];
    }
    sm->selected_count--;
    return true;
}

static void sm_handle_change(im_selection_model *sm, const im_list_change *change) {
    if (!sm || !change || sm->destroy_pending) return;

    if (change->action == IM_LIST_DESTROYED) {
        sm->source_list = NULL;
        sm->source_view = NULL;
        sm->source_listener_id = 0u;
        uint32_t flags = 0u;
        if (sm->selected_count > 0u) {
            sm->selected_count = 0u;
            flags |= IM_SEL_CHANGED_SELECTION;
        }
        if (sm->current_id != 0u) {
            sm->current_id = 0u;
            flags |= IM_SEL_CHANGED_CURRENT;
        }
        sm->anchor_id = 0u;
        sm->needs_rebuild = false;
        sm_notify(sm, flags);
        return;
    }

    if (sm->source_view && im_list_view_model_needs_rebuild(sm->source_view)) {
        sm->needs_rebuild = true;
        return;
    }

    uint32_t flags = 0u;
    switch (change->action) {
        case IM_LIST_INSERT:
        case IM_LIST_MOVE:
        case IM_LIST_ITEM_CHANGED:
            /* Identity-preserving: selected IDs, current_id, and anchor_id stay intact. */
            break;

        case IM_LIST_REMOVE: {
            if (sm_remove_selected_id(sm, change->old_id)) {
                flags |= IM_SEL_CHANGED_SELECTION;
            }
            uint32_t n = sm_source_count(sm);
            if (sm->current_id == change->old_id) {
                im_list_item_id next_cur = 0u;
                if (n > 0u) {
                    uint32_t fallback_idx = (change->old_index < n) ? change->old_index : (n - 1u);
                    next_cur = sm_source_id_at(sm, fallback_idx);
                }
                sm->current_id = next_cur;
                flags |= IM_SEL_CHANGED_CURRENT;
            }
            if (sm->anchor_id == change->old_id) {
                sm->anchor_id = sm->current_id;
            }
            break;
        }

        case IM_LIST_REPLACE: {
            if (sm_remove_selected_id(sm, change->old_id)) {
                flags |= IM_SEL_CHANGED_SELECTION;
            }
            if (sm->current_id == change->old_id) {
                sm->current_id = change->new_id;
                flags |= IM_SEL_CHANGED_CURRENT;
            }
            if (sm->anchor_id == change->old_id) {
                sm->anchor_id = change->new_id;
            }
            break;
        }

        case IM_LIST_INVALIDATED: {
            sm->needs_rebuild = true;
            return;
        }

        case IM_LIST_RESET: {
            (void)im_selection_model_rebuild(sm);
            return;
        }

        default:
            break;
    }
    sm_notify(sm, flags);
}

static void sm_on_list_change(im_data_list *list, const im_list_change *change, void *ctx) {
    (void)list;
    sm_handle_change((im_selection_model *)ctx, change);
}

static void sm_on_view_change(im_list_view_model *vm, const im_list_change *change, void *ctx) {
    (void)vm;
    sm_handle_change((im_selection_model *)ctx, change);
}

bool im_selection_model_init_list(im_selection_model *sm, im_allocator alloc, im_data_list *list, im_selection_mode mode) {
    if (!sm) return false;
    sm_zero(sm, sizeof(*sm));
    sm->alloc = alloc;
    sm->source_list = list;
    sm->mode = mode;
    sm->next_listener_id = 1u;
    if (list) {
        sm->source_listener_id = im_list_add_listener(list, sm_on_list_change, sm);
        if (sm->source_listener_id == 0u) {
            sm_zero(sm, sizeof(*sm));
            return false;
        }
    }
    return true;
}

bool im_selection_model_init_view(im_selection_model *sm, im_allocator alloc, im_list_view_model *vm, im_selection_mode mode) {
    if (!sm) return false;
    sm_zero(sm, sizeof(*sm));
    sm->alloc = alloc;
    sm->source_view = vm;
    sm->mode = mode;
    sm->next_listener_id = 1u;
    if (vm) {
        sm->source_listener_id = im_list_view_model_add_listener(vm, sm_on_view_change, sm);
        if (sm->source_listener_id == 0u) {
            sm_zero(sm, sizeof(*sm));
            return false;
        }
    }
    return true;
}

void im_selection_model_destroy(im_selection_model *sm) {
    if (!sm || sm->destroy_pending) return;
    if (sm->source_list && sm->source_listener_id != 0u) {
        im_list_remove_listener(sm->source_list, sm->source_listener_id);
        sm->source_list = NULL;
        sm->source_listener_id = 0u;
    }
    if (sm->source_view && sm->source_listener_id != 0u) {
        im_list_view_model_remove_listener(sm->source_view, sm->source_listener_id);
        sm->source_view = NULL;
        sm->source_listener_id = 0u;
    }
    sm->destroy_pending = true;
    if (sm->dispatch_depth > 0u) {
        return;
    }
    sm_finish_dispatch(sm);
}

void im_selection_set_mode(im_selection_model *sm, im_selection_mode mode) {
    if (!sm || sm->destroy_pending || sm->mode == mode) return;
    sm->mode = mode;
    uint32_t flags = IM_SEL_CHANGED_MODE;
    if (mode == IM_SELECT_NONE) {
        if (sm->selected_count > 0u) {
            sm->selected_count = 0u;
            flags |= IM_SEL_CHANGED_SELECTION;
        }
    } else if (mode == IM_SELECT_SINGLE && sm->selected_count > 1u) {
        im_list_item_id keep = 0u;
        if (sm->current_id != 0u && sm_find_selected_pos(sm, sm->current_id) != UINT32_MAX) {
            keep = sm->current_id;
        } else {
            /* Keep the selected item with the lowest current source index. */
            uint32_t best_idx = UINT32_MAX;
            for (uint32_t i = 0u; i < sm->selected_count; i++) {
                uint32_t idx = sm_source_find_id(sm, sm->selected_ids[i]);
                if (idx < best_idx) {
                    best_idx = idx;
                    keep = sm->selected_ids[i];
                }
            }
            if (keep == 0u) keep = sm->selected_ids[0];
        }
        sm->selected_ids[0] = keep;
        sm->selected_count = 1u;
        flags |= IM_SEL_CHANGED_SELECTION;
    }
    sm_notify(sm, flags);
}

im_selection_mode im_selection_get_mode(const im_selection_model *sm) {
    return sm ? sm->mode : IM_SELECT_NONE;
}

bool im_selection_select(im_selection_model *sm, uint32_t index) {
    if (!sm || sm->destroy_pending) return false;
    uint32_t n = sm_source_count(sm);
    if (index >= n) return false;
    im_list_item_id id = sm_source_id_at(sm, index);
    if (id == 0u) return false;

    if (sm->mode == IM_SELECT_NONE) {
        uint32_t flags = 0u;
        if (sm->current_id != id) {
            sm->current_id = id;
            flags |= IM_SEL_CHANGED_CURRENT;
        }
        sm->anchor_id = id;
        sm_notify(sm, flags);
        return false;
    }

    if (!sm_ensure_cap(sm, 1u)) return false;

    bool sel_changed = !(sm->selected_count == 1u && sm->selected_ids[0] == id);
    bool cur_changed = (sm->current_id != id);
    sm->selected_ids[0] = id;
    sm->selected_count = 1u;
    sm->current_id = id;
    sm->anchor_id = id;

    uint32_t flags = (sel_changed ? IM_SEL_CHANGED_SELECTION : 0u) |
                     (cur_changed ? IM_SEL_CHANGED_CURRENT : 0u);
    sm_notify(sm, flags);
    return true;
}

bool im_selection_add(im_selection_model *sm, uint32_t index) {
    if (!sm || sm->destroy_pending) return false;
    uint32_t n = sm_source_count(sm);
    if (index >= n) return false;
    if (sm->mode == IM_SELECT_NONE) return false;
    if (sm->mode == IM_SELECT_SINGLE) return im_selection_select(sm, index);

    im_list_item_id id = sm_source_id_at(sm, index);
    if (id == 0u) return false;

    bool sel_changed = false;
    if (sm_find_selected_pos(sm, id) == UINT32_MAX) {
        if (!sm_ensure_cap(sm, sm->selected_count + 1u)) return false;
        sm->selected_ids[sm->selected_count++] = id;
        sel_changed = true;
    }
    bool cur_changed = (sm->current_id != id);
    sm->current_id = id;
    sm->anchor_id = id;
    uint32_t flags = (sel_changed ? IM_SEL_CHANGED_SELECTION : 0u) |
                     (cur_changed ? IM_SEL_CHANGED_CURRENT : 0u);
    sm_notify(sm, flags);
    return true;
}

bool im_selection_deselect(im_selection_model *sm, uint32_t index) {
    if (!sm || sm->destroy_pending) return false;
    uint32_t n = sm_source_count(sm);
    if (index >= n) return false;
    im_list_item_id id = sm_source_id_at(sm, index);
    if (id == 0u) return false;
    if (sm_remove_selected_id(sm, id)) {
        sm_notify(sm, IM_SEL_CHANGED_SELECTION);
        return true;
    }
    return false;
}

bool im_selection_toggle(im_selection_model *sm, uint32_t index) {
    if (!sm || sm->destroy_pending) return false;
    uint32_t n = sm_source_count(sm);
    if (index >= n) return false;
    if (sm->mode == IM_SELECT_NONE) return false;

    im_list_item_id id = sm_source_id_at(sm, index);
    if (id == 0u) return false;

    if (sm_find_selected_pos(sm, id) != UINT32_MAX) {
        sm_remove_selected_id(sm, id);
        bool cur_changed = (sm->current_id != id);
        sm->current_id = id;
        sm->anchor_id = id;
        sm_notify(sm, IM_SEL_CHANGED_SELECTION | (cur_changed ? IM_SEL_CHANGED_CURRENT : 0u));
        return true;
    }
    if (sm->mode == IM_SELECT_SINGLE) {
        return im_selection_select(sm, index);
    }
    return im_selection_add(sm, index);
}

bool im_selection_select_range(im_selection_model *sm, uint32_t from_index, uint32_t to_index, bool keep_existing) {
    if (!sm || sm->destroy_pending) return false;
    uint32_t n = sm_source_count(sm);
    if (from_index >= n || to_index >= n) return false;
    if (sm->mode == IM_SELECT_NONE) return false;
    if (sm->mode == IM_SELECT_SINGLE) return im_selection_select(sm, to_index);

    uint32_t lo = (from_index <= to_index) ? from_index : to_index;
    uint32_t hi = (from_index <= to_index) ? to_index : from_index;
    uint32_t span = (hi - lo) + 1u;

    /* Compute required capacity transactionally before mutating selection. */
    uint32_t needed = span;
    if (keep_existing) {
        if (sm->selected_count > UINT32_MAX - span) return false;
        needed = sm->selected_count + span;
    }
    if (!sm_ensure_cap(sm, needed)) return false;

    if (!keep_existing) {
        sm->selected_count = 0u;
        for (uint32_t i = lo; i <= hi; i++) {
            im_list_item_id id = sm_source_id_at(sm, i);
            if (id != 0u) sm->selected_ids[sm->selected_count++] = id;
        }
    } else {
        for (uint32_t i = lo; i <= hi; i++) {
            im_list_item_id id = sm_source_id_at(sm, i);
            if (id != 0u && sm_find_selected_pos(sm, id) == UINT32_MAX) {
                sm->selected_ids[sm->selected_count++] = id;
            }
        }
    }
    im_list_item_id from_id = sm_source_id_at(sm, from_index);
    im_list_item_id to_id = sm_source_id_at(sm, to_index);
    bool cur_changed = (sm->current_id != to_id);
    sm->anchor_id = from_id;
    sm->current_id = to_id;
    sm_notify(sm, IM_SEL_CHANGED_SELECTION | (cur_changed ? IM_SEL_CHANGED_CURRENT : 0u));
    return true;
}

bool im_selection_select_all(im_selection_model *sm) {
    if (!sm || sm->destroy_pending) return false;
    if (sm->mode != IM_SELECT_MULTIPLE && sm->mode != IM_SELECT_EXTENDED) return false;
    uint32_t n = sm_source_count(sm);
    if (n == 0u) {
        im_selection_clear(sm);
        return true;
    }
    if (!sm_ensure_cap(sm, n)) return false;
    sm->selected_count = 0u;
    for (uint32_t i = 0u; i < n; i++) {
        sm->selected_ids[sm->selected_count++] = sm_source_id_at(sm, i);
    }
    sm_notify(sm, IM_SEL_CHANGED_SELECTION);
    return true;
}

void im_selection_clear(im_selection_model *sm) {
    if (!sm || sm->destroy_pending) return;
    if (sm->selected_count == 0u) return;
    sm->selected_count = 0u;
    sm_notify(sm, IM_SEL_CHANGED_SELECTION);
}

bool im_selection_set_current(im_selection_model *sm, uint32_t index) {
    if (!sm || sm->destroy_pending) return false;
    if (index == UINT32_MAX) {
        if (sm->current_id != 0u) {
            sm->current_id = 0u;
            sm_notify(sm, IM_SEL_CHANGED_CURRENT);
        }
        return true;
    }
    uint32_t n = sm_source_count(sm);
    if (index >= n) return false;
    im_list_item_id id = sm_source_id_at(sm, index);
    if (sm->current_id != id) {
        sm->current_id = id;
        sm_notify(sm, IM_SEL_CHANGED_CURRENT);
    }
    return true;
}

bool im_selection_model_rebuild(im_selection_model *sm) {
    if (!sm || sm->destroy_pending) return false;
    if (sm->source_view && im_list_view_model_needs_rebuild(sm->source_view)) {
        if (!im_list_view_model_rebuild(sm->source_view)) {
            sm->needs_rebuild = true;
            return false;
        }
    }

    uint32_t flags = 0u;
    uint32_t w = 0u;
    for (uint32_t i = 0u; i < sm->selected_count; i++) {
        if (sm_source_find_id(sm, sm->selected_ids[i]) != UINT32_MAX) {
            if (w != i) sm->selected_ids[w] = sm->selected_ids[i];
            w++;
        } else {
            flags |= IM_SEL_CHANGED_SELECTION;
        }
    }
    sm->selected_count = w;

    uint32_t n = sm_source_count(sm);
    if (sm->current_id != 0u && sm_source_find_id(sm, sm->current_id) == UINT32_MAX) {
        sm->current_id = (n > 0u) ? sm_source_id_at(sm, 0u) : 0u;
        flags |= IM_SEL_CHANGED_CURRENT;
    }
    if (sm->anchor_id != 0u && sm_source_find_id(sm, sm->anchor_id) == UINT32_MAX) {
        sm->anchor_id = sm->current_id;
    }
    sm->needs_rebuild = false;
    sm_notify(sm, flags);
    return true;
}

bool im_selection_model_needs_rebuild(const im_selection_model *sm) {
    return sm ? sm->needs_rebuild : false;
}

uint32_t im_selection_count(const im_selection_model *sm) {
    return sm ? sm->selected_count : 0u;
}

bool im_selection_is_selected_id(const im_selection_model *sm, im_list_item_id id) {
    return sm_find_selected_pos(sm, id) != UINT32_MAX;
}

bool im_selection_is_selected_index(const im_selection_model *sm, uint32_t index) {
    if (!sm || index >= sm_source_count(sm)) return false;
    im_list_item_id id = sm_source_id_at(sm, index);
    return id != 0u && sm_find_selected_pos(sm, id) != UINT32_MAX;
}

im_list_item_id im_selection_selected_id_at(const im_selection_model *sm, uint32_t sel_pos) {
    if (!sm || sel_pos >= sm->selected_count) return 0u;
    return sm->selected_ids[sel_pos];
}

im_list_item_id im_selection_current_id(const im_selection_model *sm) {
    return sm ? sm->current_id : 0u;
}

uint32_t im_selection_current_index(const im_selection_model *sm) {
    if (!sm || sm->current_id == 0u) return UINT32_MAX;
    return sm_source_find_id(sm, sm->current_id);
}

im_list_item_id im_selection_anchor_id(const im_selection_model *sm) {
    return sm ? sm->anchor_id : 0u;
}

uint32_t im_selection_anchor_index(const im_selection_model *sm) {
    if (!sm || sm->anchor_id == 0u) return UINT32_MAX;
    return sm_source_find_id(sm, sm->anchor_id);
}

uint32_t im_selection_add_listener(im_selection_model *sm, im_selection_listener_fn fn, void *ctx) {
    if (!sm || !fn || sm->destroy_pending) return 0u;
    if (sm->listener_count == sm->listener_cap) {
        if (!sm->alloc.alloc || sm->listener_cap > UINT32_MAX / 2u) return 0u;
        uint32_t new_cap = sm->listener_cap ? (sm->listener_cap * 2u) : 4u;
        if ((size_t)new_cap > SIZE_MAX / sizeof(im_selection_listener_slot)) return 0u;
        im_selection_listener_slot *next =
            (im_selection_listener_slot *)sm->alloc.alloc(sm->alloc.ctx, (size_t)new_cap * sizeof(im_selection_listener_slot));
        if (!next) return 0u;
        if (sm->listeners) {
            sm_copy(next, sm->listeners, (size_t)sm->listener_count * sizeof(im_selection_listener_slot));
            if (sm->alloc.free) sm->alloc.free(sm->alloc.ctx, sm->listeners, (size_t)sm->listener_cap * sizeof(im_selection_listener_slot));
        }
        sm->listeners = next;
        sm->listener_cap = new_cap;
    }
    uint32_t id = sm->next_listener_id++;
    if (id == 0u) id = sm->next_listener_id++;
    im_selection_listener_slot *s = &sm->listeners[sm->listener_count++];
    s->fn = fn;
    s->ctx = ctx;
    s->id = id;
    s->active = true;
    s->added_during_dispatch = (sm->dispatch_depth > 0u);
    return id;
}

bool im_selection_remove_listener(im_selection_model *sm, uint32_t listener_id) {
    if (!sm || listener_id == 0u) return false;
    for (uint32_t i = 0u; i < sm->listener_count; i++) {
        if (sm->listeners[i].active && sm->listeners[i].id == listener_id) {
            sm->listeners[i].active = false;
            sm_compact_listeners(sm);
            return true;
        }
    }
    return false;
}
