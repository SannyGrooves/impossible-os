/* Impossible UI: portable automation event listener registry and bounded re-entrant dispatch. Portable. */
#include "peer_internal.h"

static void im_peer_compact_listeners(im_peer_tree *tree) {
    if (!tree || tree->dispatch_depth > 0u || !tree->listener_compact_pending) return;
    uint32_t dst = 0u;
    for (uint32_t i = 0u; i < tree->listener_count; i++) {
        if (tree->listeners[i].active) {
            if (dst != i) tree->listeners[dst] = tree->listeners[i];
            dst++;
        }
    }
    tree->listener_count = dst;
    tree->listener_compact_pending = false;
}

im_peer_result im_peer_add_listener(im_peer_tree *tree, im_peer_listener_fn fn, IM_CONTEXT void *ctx,
                                    uint64_t *out_listener_id) {
    if (!tree || !fn || !out_listener_id) return IM_PEER_ERR_INVALID;
    *out_listener_id = 0u;
    if (tree->dispatch_depth == 0u && tree->listener_compact_pending) {
        im_peer_compact_listeners(tree);
    }
    if (tree->listener_count >= tree->listener_cap) {
        uint32_t next_cap = tree->listener_cap ? (tree->listener_cap * 2u) : 8u;
        if (next_cap < tree->listener_cap) return IM_PEER_ERR_NO_MEMORY;
        size_t bytes = (size_t)next_cap * sizeof(im_peer_listener);
        if (bytes / sizeof(im_peer_listener) != (size_t)next_cap) return IM_PEER_ERR_NO_MEMORY;
        im_peer_listener *nl = (im_peer_listener *)tree->alloc.alloc(tree->alloc.ctx, bytes);
        if (!nl) return IM_PEER_ERR_NO_MEMORY;
        if (tree->listeners && tree->listener_count > 0u) {
            im_peer_memcpy(nl, tree->listeners, (size_t)tree->listener_count * sizeof(im_peer_listener));
        }
        if (tree->listeners) {
            tree->alloc.free(tree->alloc.ctx, tree->listeners, (size_t)tree->listener_cap * sizeof(im_peer_listener));
        }
        tree->listeners = nl;
        tree->listener_cap = next_cap;
    }
    uint64_t lid = ++tree->next_listener_id;
    if (lid == 0u) lid = ++tree->next_listener_id;
    im_peer_listener *slot = &tree->listeners[tree->listener_count++];
    slot->id = lid;
    slot->active = true;
    slot->fn = fn;
    slot->ctx = ctx;
    *out_listener_id = lid;
    return IM_PEER_OK;
}

im_peer_result im_peer_remove_listener(im_peer_tree *tree, uint64_t listener_id) {
    if (!tree || listener_id == 0u) return IM_PEER_ERR_INVALID;
    for (uint32_t i = 0u; i < tree->listener_count; i++) {
        if (tree->listeners[i].active && tree->listeners[i].id == listener_id) {
            tree->listeners[i].active = false;
            tree->listeners[i].fn = NULL;
            tree->listeners[i].ctx = NULL;
            tree->listener_compact_pending = true;
            if (tree->dispatch_depth == 0u) {
                im_peer_compact_listeners(tree);
            }
            return IM_PEER_OK;
        }
    }
    return IM_PEER_ERR_NOT_FOUND;
}

static char *dup_event_str(im_allocator alloc, const char *s, size_t len, size_t *out_cap) {
    if (!s) return NULL;
    size_t cap = len + 1u;
    if (cap == 0u) return NULL;
    char *buf = (char *)alloc.alloc(alloc.ctx, cap);
    if (!buf) return NULL;
    for (size_t i = 0u; i < len; i++) buf[i] = s[i];
    buf[len] = '\0';
    *out_cap = cap;
    return buf;
}

im_peer_result im_peer_raise_event(im_peer_tree *tree, const im_peer_event *ev) {
    if (!tree || !ev) return IM_PEER_ERR_INVALID;
    if (tree->dispatch_depth >= IM_PEER_MAX_EVENT_DEPTH) {
        tree->dropped_events++;
        return IM_PEER_ERR_OUT_OF_RANGE;
    }
    uint32_t snapshot_count = tree->listener_count;
    if (snapshot_count == 0u) return IM_PEER_OK;

    /* Snapshot borrowed string payloads so re-entrant mutation or removal by an earlier listener
       cannot free or invalidate strings still being read by subsequent listeners. Fail closed
       on OOM rather than dispatching borrowed pointers with unguaranteed lifetime. */
    im_peer_event stable = *ev;
    if (!stable.is_password) {
        im_peer_slot *ps = NULL;
        if (im_peer_resolve_slot(tree, ev->peer, &ps) == IM_PEER_OK && ps) {
            if (((ps->state_flags | im_peer_effective_flags(tree, ps)) & IM_PEER_STATE_PASSWORD) != 0u) {
                stable.is_password = true;
            }
        } else if (ev->kind == IM_PEER_EVENT_PROPERTY_CHANGED && ev->property == IM_PEER_PROP_VALUE) {
            stable.is_password = true; /* Fail closed if peer is already removed before dispatch. */
        }
    }
    size_t old_cap = 0u, new_cap = 0u, act_cap = 0u;
    char *old_copy = NULL, *new_copy = NULL, *act_copy = NULL;
    bool snap_ok = true;
    if (ev->old_text) {
        size_t len = ev->old_text_len ? ev->old_text_len : im_peer_cstr_len(ev->old_text);
        old_copy = dup_event_str(tree->alloc, ev->old_text, len, &old_cap);
        if (!old_copy) snap_ok = false;
        else stable.old_text = old_copy;
    }
    if (snap_ok && ev->new_text) {
        size_t len = ev->new_text_len ? ev->new_text_len : im_peer_cstr_len(ev->new_text);
        new_copy = dup_event_str(tree->alloc, ev->new_text, len, &new_cap);
        if (!new_copy) snap_ok = false;
        else stable.new_text = new_copy;
    }
    if (snap_ok && ev->activity_id) {
        size_t len = im_peer_cstr_len(ev->activity_id);
        act_copy = dup_event_str(tree->alloc, ev->activity_id, len, &act_cap);
        if (!act_copy) snap_ok = false;
        else stable.activity_id = act_copy;
    }
    if (!snap_ok) {
        if (old_copy) tree->alloc.free(tree->alloc.ctx, old_copy, old_cap);
        if (new_copy) tree->alloc.free(tree->alloc.ctx, new_copy, new_cap);
        if (act_copy) tree->alloc.free(tree->alloc.ctx, act_copy, act_cap);
        tree->dropped_events++;
        return IM_PEER_ERR_NO_MEMORY;
    }

    im_peer_dispatch_enter(tree);
    /* Iterate only up to snapshot_count (listeners registered during dispatch see future events,
       never the in-flight one). Re-read tree->listeners[i] each step so reallocation or removal
       inside a listener callback never uses a stale pointer or invokes a removed listener. */
    for (uint32_t i = 0u; i < snapshot_count; i++) {
        if (tree->destroy_pending) break;
        if (i >= tree->listener_count) break;
        if (!tree->listeners[i].active || !tree->listeners[i].fn) continue;
        im_peer_listener_fn fn = tree->listeners[i].fn;
        IM_CONTEXT void *ctx = tree->listeners[i].ctx;
        fn(tree, &stable, ctx);
    }
    if (old_copy) tree->alloc.free(tree->alloc.ctx, old_copy, old_cap);
    if (new_copy) tree->alloc.free(tree->alloc.ctx, new_copy, new_cap);
    if (act_copy) tree->alloc.free(tree->alloc.ctx, act_copy, act_cap);
    im_peer_dispatch_leave(tree);
    return IM_PEER_OK;
}

im_peer_result im_peer_raise_notification(im_peer_tree *tree, im_peer_id id,
                                          im_peer_notification_kind kind,
                                          im_peer_notification_processing processing,
                                          const char *display_utf8, size_t display_len,
                                          const char *activity_id) {
    if (!tree) return IM_PEER_ERR_INVALID;
    im_peer_slot *slot = NULL;
    im_peer_result r = im_peer_resolve_slot(tree, id, &slot);
    if (r != IM_PEER_OK) return r;
    if (!display_utf8 && display_len > 0u) return IM_PEER_ERR_INVALID;
    size_t len = display_utf8 ? (display_len ? display_len : im_peer_cstr_len(display_utf8)) : 0u;
    im_peer_event ev;
    im_peer_memzero(&ev, sizeof(ev));
    ev.kind = IM_PEER_EVENT_NOTIFICATION;
    ev.peer = id;
    ev.new_text = display_utf8 ? display_utf8 : "";
    ev.new_text_len = len;
    ev.notification_kind = kind;
    ev.notification_processing = processing;
    ev.activity_id = activity_id ? activity_id : "";
    return im_peer_raise_event(tree, &ev);
}

void im_peer_emit_prop_int(im_peer_tree *tree, im_peer_id peer, im_peer_property prop, int64_t old_v, int64_t new_v) {
    if (!tree || old_v == new_v) return;
    im_peer_event ev;
    im_peer_memzero(&ev, sizeof(ev));
    ev.kind = IM_PEER_EVENT_PROPERTY_CHANGED;
    ev.peer = peer;
    ev.property = prop;
    ev.old_int = old_v;
    ev.new_int = new_v;
    (void)im_peer_raise_event(tree, &ev);
}

void im_peer_emit_prop_text(im_peer_tree *tree, im_peer_id peer, im_peer_property prop,
                            const char *old_s, size_t old_len, const char *new_s, size_t new_len) {
    if (!tree) return;
    const char *oa = old_s ? old_s : "";
    const char *nb = new_s ? new_s : "";
    if (im_peer_bytes_eq(oa, old_len, nb, new_len)) return;
    im_peer_event ev;
    im_peer_memzero(&ev, sizeof(ev));
    ev.kind = IM_PEER_EVENT_PROPERTY_CHANGED;
    ev.peer = peer;
    ev.property = prop;
    ev.old_text = oa;
    ev.old_text_len = old_len;
    ev.new_text = nb;
    ev.new_text_len = new_len;
    (void)im_peer_raise_event(tree, &ev);
}

void im_peer_emit_prop_bounds(im_peer_tree *tree, im_peer_id peer, im_rect old_b, im_rect new_b) {
    if (!tree) return;
    im_peer_event ev;
    im_peer_memzero(&ev, sizeof(ev));
    ev.kind = IM_PEER_EVENT_PROPERTY_CHANGED;
    ev.peer = peer;
    ev.property = IM_PEER_PROP_BOUNDING_RECT;
    ev.old_int = 0;
    ev.new_int = 1;
    ev.old_bounds = old_b;
    ev.new_bounds = new_b;
    (void)im_peer_raise_event(tree, &ev);
}

void im_peer_dispatch_enter(im_peer_tree *tree) {
    if (tree) tree->dispatch_depth++;
}

void im_peer_dispatch_leave(im_peer_tree *tree) {
    if (!tree || tree->dispatch_depth == 0u) return;
    tree->dispatch_depth--;
    if (tree->dispatch_depth == 0u) {
        if (tree->listener_compact_pending) {
            im_peer_compact_listeners(tree);
        }
        if (tree->destroy_pending) {
            tree->destroy_pending = false;
            im_peer_tree_destroy(tree);
        }
    }
}
