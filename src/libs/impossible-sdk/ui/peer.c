/* Impossible UI: portable generation-counted automation peer tree and metadata. Portable. */
#include "peer_internal.h"

static uint32_t g_next_tree_token = 1u;

static uint32_t next_nonzero_tree_token(void) {
    for (;;) {
        uint32_t cur = __atomic_load_n(&g_next_tree_token, __ATOMIC_RELAXED);
        if (cur == 0u || cur >= IM_PEER_TOKEN_MASK) return 0u; /* never wrap and alias an earlier tree */
        if (__atomic_compare_exchange_n(&g_next_tree_token, &cur, cur + 1u, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
            return cur;
        }
    }
}

void im_peer_str_free(im_allocator alloc, im_peer_str *s) {
    if (!s) return;
    if (s->data && alloc.free) {
        alloc.free(alloc.ctx, s->data, s->len + 1u);
    }
    s->data = NULL;
    s->len = 0u;
}

im_peer_result im_peer_str_set(im_allocator alloc, im_peer_str *s, const char *utf8, size_t len, bool *out_changed) {
    if (out_changed) *out_changed = false;
    if (!s || !alloc.alloc || !alloc.free) return IM_PEER_ERR_INVALID;
    if (!utf8 && len > 0u) return IM_PEER_ERR_INVALID;
    size_t actual_len = utf8 ? (len ? len : im_peer_cstr_len(utf8)) : 0u;
    if (im_peer_bytes_eq(s->data ? s->data : "", s->len, utf8 ? utf8 : "", actual_len)) {
        return IM_PEER_OK;
    }
    if (actual_len == 0u) {
        im_peer_str_free(alloc, s);
        if (out_changed) *out_changed = true;
        return IM_PEER_OK;
    }
    if (actual_len >= (size_t)-1) return IM_PEER_ERR_NO_MEMORY;
    char *copy = (char *)alloc.alloc(alloc.ctx, actual_len + 1u);
    if (!copy) return IM_PEER_ERR_NO_MEMORY;
    im_peer_memcpy(copy, utf8, actual_len);
    copy[actual_len] = '\0';
    im_peer_str_free(alloc, s);
    s->data = copy;
    s->len = actual_len;
    if (out_changed) *out_changed = true;
    return IM_PEER_OK;
}

static void free_slot_strings(im_allocator alloc, im_peer_slot *slot) {
    im_peer_str_free(alloc, &slot->explicit_name);
    im_peer_str_free(alloc, &slot->header_text);
    im_peer_str_free(alloc, &slot->content_text);
    im_peer_str_free(alloc, &slot->tooltip_text);
    im_peer_str_free(alloc, &slot->help_text);
    im_peer_str_free(alloc, &slot->automation_id);
    im_peer_str_free(alloc, &slot->class_name);
    im_peer_str_free(alloc, &slot->inventory_id);
    im_peer_str_free(alloc, &slot->item_status);
    im_peer_str_free(alloc, &slot->item_type);
    im_peer_str_free(alloc, &slot->accelerator_key);
    im_peer_str_free(alloc, &slot->access_key);
    im_peer_str_free(alloc, &slot->localized_landmark);
}

im_peer_result im_peer_resolve_slot(const im_peer_tree *tree, im_peer_id id, im_peer_slot **out_slot) {
    if (out_slot) *out_slot = NULL;
    if (!tree) return IM_PEER_ERR_INVALID;
    if (id == IM_PEER_NONE) return IM_PEER_ERR_INVALID;
    uint32_t tok = (uint32_t)((id >> IM_PEER_TOKEN_SHIFT) & (uint64_t)IM_PEER_TOKEN_MASK);
    if (tok != tree->tree_token) return IM_PEER_ERR_TREE_MISMATCH;
    uint32_t raw_idx = (uint32_t)(id & IM_PEER_INDEX_MASK);
    if (raw_idx == 0u) return IM_PEER_ERR_INVALID;
    uint32_t idx = raw_idx - 1u;
    if (idx >= tree->slot_count) return IM_PEER_ERR_INVALID;
    uint32_t gen = (uint32_t)((id >> IM_PEER_GEN_SHIFT) & IM_PEER_GEN_MASK);
    im_peer_slot *slot = &tree->slots[idx];
    if (!slot->alive || slot->generation != gen) return IM_PEER_ERR_REMOVED;
    if (out_slot) *out_slot = slot;
    return IM_PEER_OK;
}

uint32_t im_peer_effective_flags(const im_peer_tree *tree, const im_peer_slot *slot) {
    if (!tree || !slot) return IM_PEER_STATE_NONE;
    uint32_t eff = slot->state_flags;
    im_peer_id cur = slot->parent;
    uint32_t depth = 0u;
    while (cur != IM_PEER_NONE && depth < IM_PEER_MAX_TREE_DEPTH) {
        im_peer_slot *anc = NULL;
        if (im_peer_resolve_slot(tree, cur, &anc) != IM_PEER_OK || !anc) break;
        if ((anc->state_flags & IM_PEER_STATE_ENABLED) == 0u) {
            eff &= ~IM_PEER_STATE_ENABLED;
        }
        if ((anc->state_flags & IM_PEER_STATE_OFFSCREEN) != 0u) {
            eff |= IM_PEER_STATE_OFFSCREEN;
        }
        cur = anc->parent;
        depth++;
    }
    if ((eff & IM_PEER_STATE_ENABLED) == 0u || (eff & IM_PEER_STATE_OFFSCREEN) != 0u) {
        eff &= ~IM_PEER_STATE_FOCUSED;
    }
    return eff;
}

im_peer_result im_peer_tree_init(im_peer_tree *tree, im_allocator alloc) {
    if (!tree || !alloc.alloc || !alloc.free) return IM_PEER_ERR_INVALID;
    im_peer_memzero(tree, sizeof(*tree));
    tree->alloc = alloc;
    uint32_t tok = next_nonzero_tree_token();
    if (tok == 0u) return IM_PEER_ERR_NO_MEMORY;
    tree->tree_token = tok;
    return IM_PEER_OK;
}

void im_peer_tree_destroy(im_peer_tree *tree) {
    if (!tree) return;
    if (tree->dispatch_depth > 0u) {
        tree->destroy_pending = true;
        return;
    }
    tree->destroy_pending = false;
    if (tree->ui_detach_fn) {
        tree->ui_detach_fn(tree);
    }
    if (tree->slots) {
        for (uint32_t i = 0u; i < tree->slot_count; i++) {
            im_peer_slot *s = &tree->slots[i];
            void (*on_rem)(im_peer_tree *, im_peer_id, IM_CONTEXT void *) = s->alive ? s->on_removed : NULL;
            IM_CONTEXT void *rctx = s->pattern_ctx;
            im_peer_id pid = im_peer_make_id(tree->tree_token, s->generation, i);
            free_slot_strings(tree->alloc, s);
            s->alive = false;
            s->on_removed = NULL;
            s->pattern_ops = NULL;
            s->pattern_ctx = NULL;
            if (s->generation < IM_PEER_GEN_MAX) {
                s->generation++;
            } else {
                s->retired = true;
            }
            if (on_rem) on_rem(tree, pid, rctx);
        }
        tree->alloc.free(tree->alloc.ctx, tree->slots, (size_t)tree->slot_cap * sizeof(im_peer_slot));
        tree->slots = NULL;
    }
    if (tree->listeners) {
        tree->alloc.free(tree->alloc.ctx, tree->listeners, (size_t)tree->listener_cap * sizeof(im_peer_listener));
        tree->listeners = NULL;
    }
    tree->slot_count = 0u;
    tree->slot_cap = 0u;
    tree->live_count = 0u;
    tree->root = IM_PEER_NONE;
    tree->focused_peer = IM_PEER_NONE;
    tree->listener_count = 0u;
    tree->listener_cap = 0u;
    tree->tree_token = 0u;
}

static void unlink_from_parent(im_peer_tree *tree, im_peer_id id, im_peer_slot *slot) {
    if (slot->parent == IM_PEER_NONE) {
        if (tree->root == id) tree->root = IM_PEER_NONE;
        return;
    }
    im_peer_slot *p = NULL;
    if (im_peer_resolve_slot(tree, slot->parent, &p) == IM_PEER_OK && p) {
        if (slot->prev_sibling != IM_PEER_NONE) {
            im_peer_slot *prev = NULL;
            if (im_peer_resolve_slot(tree, slot->prev_sibling, &prev) == IM_PEER_OK && prev) {
                prev->next_sibling = slot->next_sibling;
            }
        } else {
            p->first_child = slot->next_sibling;
        }
        if (slot->next_sibling != IM_PEER_NONE) {
            im_peer_slot *next = NULL;
            if (im_peer_resolve_slot(tree, slot->next_sibling, &next) == IM_PEER_OK && next) {
                next->prev_sibling = slot->prev_sibling;
            }
        } else {
            p->last_child = slot->prev_sibling;
        }
        if (p->child_count > 0u) p->child_count--;
    }
    slot->parent = IM_PEER_NONE;
    slot->prev_sibling = IM_PEER_NONE;
    slot->next_sibling = IM_PEER_NONE;
}

static void link_under_parent(im_peer_tree *tree, im_peer_id id, im_peer_slot *slot, im_peer_id parent_id) {
    if (parent_id == IM_PEER_NONE) {
        slot->parent = IM_PEER_NONE;
        slot->prev_sibling = IM_PEER_NONE;
        slot->next_sibling = IM_PEER_NONE;
        if (tree->root == IM_PEER_NONE) tree->root = id;
        return;
    }
    im_peer_slot *p = NULL;
    if (im_peer_resolve_slot(tree, parent_id, &p) != IM_PEER_OK || !p) return;
    slot->parent = parent_id;
    slot->prev_sibling = p->last_child;
    slot->next_sibling = IM_PEER_NONE;
    if (p->last_child != IM_PEER_NONE) {
        im_peer_slot *last = NULL;
        if (im_peer_resolve_slot(tree, p->last_child, &last) == IM_PEER_OK && last) {
            last->next_sibling = id;
        }
    } else {
        p->first_child = id;
    }
    p->last_child = id;
    p->child_count++;
}

im_peer_result im_peer_move_after(im_peer_tree *tree, im_peer_id id, im_peer_id previous) {
    im_peer_slot *child, *parent, *prev = NULL, *next = NULL;
    im_peer_result r = im_peer_resolve_slot(tree,id,&child);
    if (r != IM_PEER_OK) return r;
    im_peer_id owner = child->parent;
    if (!owner || id == previous) return IM_PEER_ERR_INVALID;
    if (child->prev_sibling == previous) return IM_PEER_OK;
    if ((r = im_peer_resolve_slot(tree,owner,&parent)) != IM_PEER_OK) return r;
    if (previous) {
        if ((r = im_peer_resolve_slot(tree,previous,&prev)) != IM_PEER_OK) return r;
        if (prev->parent != owner) return IM_PEER_ERR_INVALID;
    }
    im_peer_id following = prev ? prev->next_sibling : parent->first_child;
    if (following && (r = im_peer_resolve_slot(tree,following,&next)) != IM_PEER_OK) return r;
    unlink_from_parent(tree,id,child);
    child->parent = owner;
    child->prev_sibling = previous;
    child->next_sibling = following;
    if (prev) prev->next_sibling = id;
    else parent->first_child = id;
    if (next) next->prev_sibling = id;
    else parent->last_child = id;
    ++parent->child_count;
    im_peer_event event = {.kind=IM_PEER_EVENT_STRUCTURE_INVALIDATED,.peer=owner,.related_peer=id};
    return im_peer_raise_event(tree,&event);
}

im_peer_result im_peer_create(im_peer_tree *tree, im_peer_id parent, const im_peer_desc *desc, im_peer_id *out_id) {
    if (!tree || !desc || !out_id) return IM_PEER_ERR_INVALID;
    *out_id = IM_PEER_NONE;
    if (parent != IM_PEER_NONE) {
        im_peer_slot *ps = NULL;
        im_peer_result pr = im_peer_resolve_slot(tree, parent, &ps);
        if (pr != IM_PEER_OK) return pr;
        /* Enforce maximum tree depth at creation time so every ancestor walk is exact. */
        im_peer_id anc = parent;
        uint32_t depth = 1u;
        while (anc != IM_PEER_NONE) {
            if (depth >= IM_PEER_MAX_TREE_DEPTH) return IM_PEER_ERR_OUT_OF_RANGE;
            im_peer_slot *as = NULL;
            if (im_peer_resolve_slot(tree, anc, &as) != IM_PEER_OK || !as) return IM_PEER_ERR_INVALID;
            anc = as->parent;
            depth++;
        }
    }

    /* Reuse a dead, non-retired slot first so slot reuse exercises generation protection. */
    uint32_t idx = UINT32_MAX;
    for (uint32_t i = 0u; i < tree->slot_count; i++) {
        if (!tree->slots[i].alive && !tree->slots[i].retired) {
            idx = i;
            break;
        }
    }
    if (idx == UINT32_MAX) {
        if (tree->slot_count >= IM_PEER_MAX_SLOTS) return IM_PEER_ERR_NO_MEMORY;
        if (tree->slot_count >= tree->slot_cap) {
            uint32_t next_cap = tree->slot_cap ? (tree->slot_cap * 2u) : 16u;
            if (next_cap < tree->slot_cap) return IM_PEER_ERR_NO_MEMORY;
            if (next_cap > IM_PEER_MAX_SLOTS) next_cap = IM_PEER_MAX_SLOTS;
            size_t bytes = (size_t)next_cap * sizeof(im_peer_slot);
            if (bytes / sizeof(im_peer_slot) != (size_t)next_cap) return IM_PEER_ERR_NO_MEMORY;
            im_peer_slot *ns = (im_peer_slot *)tree->alloc.alloc(tree->alloc.ctx, bytes);
            if (!ns) return IM_PEER_ERR_NO_MEMORY;
            if (tree->slots && tree->slot_count > 0u) {
                im_peer_memcpy(ns, tree->slots, (size_t)tree->slot_count * sizeof(im_peer_slot));
            }
            if (tree->slots) tree->alloc.free(tree->alloc.ctx, tree->slots, (size_t)tree->slot_cap * sizeof(im_peer_slot));
            tree->slots = ns;
            tree->slot_cap = next_cap;
        }
        idx = tree->slot_count++;
        im_peer_memzero(&tree->slots[idx], sizeof(im_peer_slot));
        tree->slots[idx].generation = 1u;
    }

    im_peer_slot *slot = &tree->slots[idx];
    uint32_t keep_gen = slot->generation ? slot->generation : 1u;
    im_peer_memzero(slot, sizeof(*slot));
    slot->generation = keep_gen;
    slot->role = desc->role;
    slot->state_flags = desc->state_flags;
    slot->bounds = desc->bounds;
    slot->ui_node = desc->ui_node;
    slot->ui_node_uid = 0u;
    slot->position_in_set = (desc->position_in_set > 0) ? desc->position_in_set : IM_PEER_UNSET_INT;
    slot->size_of_set = (desc->size_of_set > 0) ? desc->size_of_set : IM_PEER_UNSET_INT;
    slot->level = (desc->level > 0) ? desc->level : IM_PEER_UNSET_INT;
    slot->pattern_mask = desc->pattern_mask;
    slot->pattern_ops = desc->pattern_ops;
    slot->pattern_ctx = desc->pattern_ctx;
    slot->on_removed = desc->on_removed;

    im_peer_result sr = IM_PEER_OK;
    if (desc->inventory_id && sr == IM_PEER_OK) sr = im_peer_str_set(tree->alloc, &slot->inventory_id, desc->inventory_id, 0u, NULL);
    if (desc->automation_id && sr == IM_PEER_OK) sr = im_peer_str_set(tree->alloc, &slot->automation_id, desc->automation_id, 0u, NULL);
    if (desc->class_name && sr == IM_PEER_OK) sr = im_peer_str_set(tree->alloc, &slot->class_name, desc->class_name, 0u, NULL);
    if (desc->explicit_name && sr == IM_PEER_OK) sr = im_peer_str_set(tree->alloc, &slot->explicit_name, desc->explicit_name, 0u, NULL);
    if (desc->header_text && sr == IM_PEER_OK) sr = im_peer_str_set(tree->alloc, &slot->header_text, desc->header_text, desc->header_text_len, NULL);
    if (desc->content_text && sr == IM_PEER_OK) sr = im_peer_str_set(tree->alloc, &slot->content_text, desc->content_text, desc->content_text_len, NULL);
    if (desc->tooltip_text && sr == IM_PEER_OK) sr = im_peer_str_set(tree->alloc, &slot->tooltip_text, desc->tooltip_text, 0u, NULL);
    if (desc->help_text && sr == IM_PEER_OK) sr = im_peer_str_set(tree->alloc, &slot->help_text, desc->help_text, 0u, NULL);
    if (sr != IM_PEER_OK) {
        free_slot_strings(tree->alloc, slot);
        slot->alive = false;
        return sr;
    }

    slot->alive = true;
    tree->live_count++;
    im_peer_id id = im_peer_make_id(tree->tree_token, slot->generation, idx);
    link_under_parent(tree, id, slot, parent);
    *out_id = id;

    if (parent != IM_PEER_NONE) {
        im_peer_event ev;
        im_peer_memzero(&ev, sizeof(ev));
        ev.kind = IM_PEER_EVENT_STRUCTURE_CHILD_ADDED;
        ev.peer = parent;
        ev.related_peer = id;
        (void)im_peer_raise_event(tree, &ev);
        if (!im_peer_is_alive(tree, id)) {
            *out_id = IM_PEER_NONE;
            return IM_PEER_ERR_REMOVED;
        }
    }
    return IM_PEER_OK;
}

im_peer_result im_peer_remove(im_peer_tree *tree, im_peer_id id) {
    im_peer_slot *root_slot = NULL;
    im_peer_result r = im_peer_resolve_slot(tree, id, &root_slot);
    if (r != IM_PEER_OK) return r;

    im_peer_id parent_id = root_slot->parent;
    unlink_from_parent(tree, id, root_slot);

    /* Iteratively tear down root_slot and all descendants without recursion so deep subtrees cannot overflow stack. */
    im_peer_id cur = id;
    while (cur != IM_PEER_NONE) {
        im_peer_slot *cs = NULL;
        if (im_peer_resolve_slot(tree, cur, &cs) != IM_PEER_OK || !cs) break;
        if (cs->first_child != IM_PEER_NONE) {
            cur = cs->first_child;
            continue;
        }
        im_peer_id next_up = cs->next_sibling != IM_PEER_NONE ? cs->next_sibling : cs->parent;
        if (cs->parent != IM_PEER_NONE) {
            im_peer_slot *ps = NULL;
            if (im_peer_resolve_slot(tree, cs->parent, &ps) == IM_PEER_OK && ps) {
                ps->first_child = cs->next_sibling;
                if (ps->first_child == IM_PEER_NONE) ps->last_child = IM_PEER_NONE;
                if (ps->child_count > 0u) ps->child_count--;
            }
        }
        if (tree->focused_peer == cur) tree->focused_peer = IM_PEER_NONE;
        void (*on_rem)(im_peer_tree *, im_peer_id, IM_CONTEXT void *) = cs->on_removed;
        IM_CONTEXT void *rctx = cs->pattern_ctx;
        free_slot_strings(tree->alloc, cs);
        cs->alive = false;
        cs->ui_node = NULL;
        cs->on_removed = NULL;
        cs->pattern_ops = NULL;
        cs->pattern_ctx = NULL;
        cs->parent = IM_PEER_NONE;
        cs->first_child = IM_PEER_NONE;
        cs->last_child = IM_PEER_NONE;
        cs->prev_sibling = IM_PEER_NONE;
        cs->next_sibling = IM_PEER_NONE;
        if (cs->generation < IM_PEER_GEN_MAX) {
            cs->generation++;
        } else {
            cs->retired = true;
        }
        if (tree->live_count > 0u) tree->live_count--;
        if (on_rem) on_rem(tree, cur, rctx);
        if (cur == id) break;
        cur = next_up;
    }

    if (parent_id != IM_PEER_NONE && im_peer_is_alive(tree, parent_id)) {
        im_peer_event ev;
        im_peer_memzero(&ev, sizeof(ev));
        ev.kind = IM_PEER_EVENT_STRUCTURE_CHILD_REMOVED;
        ev.peer = parent_id;
        ev.related_peer = id;
        (void)im_peer_raise_event(tree, &ev);
    }
    return IM_PEER_OK;
}

typedef struct eff_snap_entry {
    im_peer_id id;
    uint32_t eff;
} eff_snap_entry;

static void collect_subtree_eff(const im_peer_tree *tree, im_peer_id root,
                                eff_snap_entry *out, uint32_t cap, uint32_t *count, uint32_t depth) {
    if (!tree || root == IM_PEER_NONE || depth >= IM_PEER_MAX_TREE_DEPTH) return;
    im_peer_slot *s = NULL;
    if (im_peer_resolve_slot(tree, root, &s) != IM_PEER_OK || !s) return;
    if (*count < cap) {
        out[*count].id = root;
        out[*count].eff = im_peer_effective_flags(tree, s);
        (*count)++;
    }
    im_peer_id ch = s->first_child;
    uint32_t guard = 0u;
    while (ch != IM_PEER_NONE && guard < IM_PEER_MAX_SLOTS) {
        im_peer_slot *cs = NULL;
        if (im_peer_resolve_slot(tree, ch, &cs) != IM_PEER_OK || !cs) break;
        im_peer_id nxt = cs->next_sibling;
        collect_subtree_eff(tree, ch, out, cap, count, depth + 1u);
        ch = nxt;
        guard++;
    }
}

static void emit_subtree_eff_diffs(im_peer_tree *tree, const eff_snap_entry *before, uint32_t count) {
    for (uint32_t i = 0u; i < count; i++) {
        im_peer_slot *s = NULL;
        if (im_peer_resolve_slot(tree, before[i].id, &s) != IM_PEER_OK || !s) continue;
        uint32_t old_eff = before[i].eff;
        uint32_t new_eff = im_peer_effective_flags(tree, s);
        if (((old_eff ^ new_eff) & IM_PEER_STATE_ENABLED) != 0u) {
            im_peer_emit_prop_int(tree, before[i].id, IM_PEER_PROP_IS_ENABLED,
                                  (old_eff & IM_PEER_STATE_ENABLED) ? 1 : 0,
                                  (new_eff & IM_PEER_STATE_ENABLED) ? 1 : 0);
            if (!im_peer_is_alive(tree, before[i].id)) continue;
        }
        if (((old_eff ^ new_eff) & IM_PEER_STATE_OFFSCREEN) != 0u) {
            im_peer_emit_prop_int(tree, before[i].id, IM_PEER_PROP_IS_OFFSCREEN,
                                  (old_eff & IM_PEER_STATE_OFFSCREEN) ? 1 : 0,
                                  (new_eff & IM_PEER_STATE_OFFSCREEN) ? 1 : 0);
        }
    }
}

im_peer_result im_peer_reparent(im_peer_tree *tree, im_peer_id id, im_peer_id new_parent) {
    im_peer_slot *slot = NULL;
    im_peer_result r = im_peer_resolve_slot(tree, id, &slot);
    if (r != IM_PEER_OK) return r;
    if (id == new_parent) return IM_PEER_ERR_INVALID;
    if (new_parent != IM_PEER_NONE) {
        im_peer_slot *np = NULL;
        r = im_peer_resolve_slot(tree, new_parent, &np);
        if (r != IM_PEER_OK) return r;
        /* Prevent cycles: walk ancestors of new_parent; fail closed if depth limit is hit without reaching root. */
        im_peer_id anc = new_parent;
        uint32_t depth = 0u;
        while (anc != IM_PEER_NONE) {
            if (depth >= IM_PEER_MAX_TREE_DEPTH) return IM_PEER_ERR_INVALID;
            if (anc == id) return IM_PEER_ERR_INVALID;
            im_peer_slot *as = NULL;
            if (im_peer_resolve_slot(tree, anc, &as) != IM_PEER_OK || !as) return IM_PEER_ERR_INVALID;
            anc = as->parent;
            depth++;
        }
    }
    if (slot->parent == new_parent) return IM_PEER_OK;
    eff_snap_entry stack_snaps[64];
    eff_snap_entry *snaps = stack_snaps;
    uint32_t snap_cap = 64u;
    size_t heap_bytes = 0u;
    if (tree->live_count > 64u) {
        heap_bytes = (size_t)tree->live_count * sizeof(eff_snap_entry);
        eff_snap_entry *hp = (eff_snap_entry *)tree->alloc.alloc(tree->alloc.ctx, heap_bytes);
        if (!hp) return IM_PEER_ERR_NO_MEMORY;
        snaps = hp;
        snap_cap = tree->live_count;
    }
    uint32_t snap_count = 0u;
    collect_subtree_eff(tree, id, snaps, snap_cap, &snap_count, 0u);
    im_peer_id old_parent = slot->parent;
    unlink_from_parent(tree, id, slot);
    link_under_parent(tree, id, slot, new_parent);
    im_peer_dispatch_enter(tree);
    if (old_parent != IM_PEER_NONE && im_peer_is_alive(tree, old_parent)) {
        im_peer_event ev;
        im_peer_memzero(&ev, sizeof(ev));
        ev.kind = IM_PEER_EVENT_STRUCTURE_CHILD_REMOVED;
        ev.peer = old_parent;
        ev.related_peer = id;
        (void)im_peer_raise_event(tree, &ev);
    }
    if (new_parent != IM_PEER_NONE && im_peer_is_alive(tree, new_parent)) {
        im_peer_event ev;
        im_peer_memzero(&ev, sizeof(ev));
        ev.kind = IM_PEER_EVENT_STRUCTURE_CHILD_ADDED;
        ev.peer = new_parent;
        ev.related_peer = id;
        (void)im_peer_raise_event(tree, &ev);
    }
    emit_subtree_eff_diffs(tree, snaps, snap_count);
    if (heap_bytes > 0u) {
        tree->alloc.free(tree->alloc.ctx, snaps, heap_bytes);
    }
    im_peer_dispatch_leave(tree);
    return IM_PEER_OK;
}

bool im_peer_is_alive(const im_peer_tree *tree, im_peer_id id) {
    return im_peer_resolve_slot(tree, id, NULL) == IM_PEER_OK;
}

im_peer_id im_peer_find_by_node(const im_peer_tree *tree, const struct im_node *ui_node) {
    if (!tree || !ui_node) return IM_PEER_NONE;
    for (uint32_t i = 0u; i < tree->slot_count; i++) {
        const im_peer_slot *s = &tree->slots[i];
        if (s->alive && s->ui_node == ui_node) {
            return im_peer_make_id(tree->tree_token, s->generation, i);
        }
    }
    return IM_PEER_NONE;
}

im_peer_result im_peer_get_info(const im_peer_tree *tree, im_peer_id id, im_peer_info *out_info) {
    if (!out_info) return IM_PEER_ERR_INVALID;
    im_peer_memzero(out_info, sizeof(*out_info));
    im_peer_slot *slot = NULL;
    im_peer_result r = im_peer_resolve_slot(tree, id, &slot);
    if (r != IM_PEER_OK) return r;
    out_info->id = id;
    out_info->role = slot->role;
    out_info->state_flags = slot->state_flags;
    out_info->effective_state_flags = im_peer_effective_flags(tree, slot);
    out_info->bounds = slot->bounds;
    out_info->parent = slot->parent;
    out_info->first_child = slot->first_child;
    out_info->next_sibling = slot->next_sibling;
    out_info->child_count = slot->child_count;
    out_info->labeled_by = slot->labeled_by;
    out_info->pattern_mask = slot->pattern_mask;
    out_info->landmark = slot->landmark;
    out_info->heading_level = slot->heading_level;
    out_info->position_in_set = slot->position_in_set;
    out_info->size_of_set = slot->size_of_set;
    out_info->level = slot->level;
    out_info->live_setting = slot->live_setting;
    out_info->inventory_id = slot->inventory_id.data ? slot->inventory_id.data : "";
    out_info->automation_id = slot->automation_id.data ? slot->automation_id.data : "";
    out_info->class_name = slot->class_name.data ? slot->class_name.data : "";
    out_info->help_text = slot->help_text.data ? slot->help_text.data : (slot->tooltip_text.data ? slot->tooltip_text.data : "");
    out_info->item_status = slot->item_status.data ? slot->item_status.data : "";
    out_info->item_type = slot->item_type.data ? slot->item_type.data : "";
    out_info->accelerator_key = slot->accelerator_key.data ? slot->accelerator_key.data : "";
    out_info->access_key = slot->access_key.data ? slot->access_key.data : "";
    out_info->localized_landmark = slot->localized_landmark.data ? slot->localized_landmark.data : "";
    return IM_PEER_OK;
}

im_peer_result im_peer_get_children(const im_peer_tree *tree, im_peer_id id,
                                    im_peer_id *out_children, uint32_t cap, uint32_t *out_count) {
    if (!out_count) return IM_PEER_ERR_INVALID;
    if (!out_children && cap > 0u) return IM_PEER_ERR_INVALID;
    *out_count = 0u;
    im_peer_slot *slot = NULL;
    im_peer_result r = im_peer_resolve_slot(tree, id, &slot);
    if (r != IM_PEER_OK) return r;
    uint32_t total = 0u;
    im_peer_id cur = slot->first_child;
    while (cur != IM_PEER_NONE) {
        im_peer_slot *cs = NULL;
        if (im_peer_resolve_slot(tree, cur, &cs) != IM_PEER_OK || !cs) break;
        if (out_children && total < cap) {
            out_children[total] = cur;
        }
        total++;
        cur = cs->next_sibling;
    }
    *out_count = total;
    return IM_PEER_OK;
}

typedef struct peer_name_snap {
    char stack[256];
    char *heap;
    size_t heap_cap;
    const char *ptr;
    size_t cmp_len;
    size_t full_len;
} peer_name_snap;

static bool peer_snap_name(const im_peer_tree *tree, im_peer_id id, peer_name_snap *s) {
    s->stack[0] = '\0';
    s->heap = NULL;
    s->heap_cap = 0u;
    s->full_len = 0u;
    (void)im_peer_compute_name(tree, id, s->stack, sizeof(s->stack), &s->full_len);
    s->ptr = s->stack;
    s->cmp_len = im_peer_cstr_len(s->stack);
    if (s->full_len >= sizeof(s->stack)) {
        if (!tree->alloc.alloc || s->full_len + 1u <= s->full_len) return false;
        s->heap = (char *)tree->alloc.alloc(tree->alloc.ctx, s->full_len + 1u);
        if (!s->heap) return false;
        s->heap_cap = s->full_len + 1u;
        s->heap[0] = '\0';
        (void)im_peer_compute_name(tree, id, s->heap, s->heap_cap, &s->full_len);
        s->ptr = s->heap;
        s->cmp_len = im_peer_cstr_len(s->heap);
    }
    return true;
}

static void peer_snap_free(im_allocator alloc, peer_name_snap *s) {
    if (s && s->heap && alloc.free) {
        alloc.free(alloc.ctx, s->heap, s->heap_cap);
        s->heap = NULL;
        s->heap_cap = 0u;
    }
}

static im_peer_result update_name_affecting_str(im_peer_tree *tree, im_peer_id id, im_peer_str *field,
                                                const char *utf8, size_t len) {
    peer_name_snap old_s;
    if (!peer_snap_name(tree, id, &old_s)) return IM_PEER_ERR_NO_MEMORY;

    bool changed = false;
    im_peer_result sr = im_peer_str_set(tree->alloc, field, utf8, len, &changed);
    if (sr != IM_PEER_OK || !changed) {
        peer_snap_free(tree->alloc, &old_s);
        return sr;
    }

    peer_name_snap new_s;
    bool new_exact = peer_snap_name(tree, id, &new_s);
    if (!new_exact || old_s.full_len != new_s.full_len || !im_peer_bytes_eq(old_s.ptr, old_s.cmp_len, new_s.ptr, new_s.cmp_len)) {
        im_peer_emit_prop_text(tree, id, IM_PEER_PROP_NAME, old_s.ptr, old_s.cmp_len, new_s.ptr, new_s.cmp_len);
    }
    peer_snap_free(tree->alloc, &old_s);
    peer_snap_free(tree->alloc, &new_s);
    return IM_PEER_OK;
}

im_peer_result im_peer_set_name(im_peer_tree *tree, im_peer_id id, const char *utf8, size_t len) {
    im_peer_slot *slot = NULL;
    im_peer_result r = im_peer_resolve_slot(tree, id, &slot);
    if (r != IM_PEER_OK) return r;
    return update_name_affecting_str(tree, id, &slot->explicit_name, utf8, len);
}

im_peer_result im_peer_set_header(im_peer_tree *tree, im_peer_id id, const char *utf8, size_t len) {
    im_peer_slot *slot = NULL;
    im_peer_result r = im_peer_resolve_slot(tree, id, &slot);
    if (r != IM_PEER_OK) return r;
    return update_name_affecting_str(tree, id, &slot->header_text, utf8, len);
}

im_peer_result im_peer_set_content(im_peer_tree *tree, im_peer_id id, const char *utf8, size_t len) {
    im_peer_slot *slot = NULL;
    im_peer_result r = im_peer_resolve_slot(tree, id, &slot);
    if (r != IM_PEER_OK) return r;
    return update_name_affecting_str(tree, id, &slot->content_text, utf8, len);
}

im_peer_result im_peer_set_tooltip(im_peer_tree *tree, im_peer_id id, const char *utf8, size_t len, bool fallback_for_name) {
    im_peer_slot *slot = NULL;
    im_peer_result r = im_peer_resolve_slot(tree, id, &slot);
    if (r != IM_PEER_OK) return r;
    peer_name_snap old_s;
    if (!peer_snap_name(tree, id, &old_s)) return IM_PEER_ERR_NO_MEMORY;

    bool changed = false;
    im_peer_result sr = im_peer_str_set(tree->alloc, &slot->tooltip_text, utf8, len, &changed);
    if (sr != IM_PEER_OK) {
        peer_snap_free(tree->alloc, &old_s);
        return sr;
    }
    bool fb_changed = (slot->use_tooltip_as_name_fallback != fallback_for_name);
    slot->use_tooltip_as_name_fallback = fallback_for_name;
    if (changed || fb_changed) {
        peer_name_snap new_s;
        bool new_exact = peer_snap_name(tree, id, &new_s);
        if (!new_exact || old_s.full_len != new_s.full_len || !im_peer_bytes_eq(old_s.ptr, old_s.cmp_len, new_s.ptr, new_s.cmp_len)) {
            im_peer_emit_prop_text(tree, id, IM_PEER_PROP_NAME, old_s.ptr, old_s.cmp_len, new_s.ptr, new_s.cmp_len);
        }
        peer_snap_free(tree->alloc, &new_s);
    }
    peer_snap_free(tree->alloc, &old_s);
    return IM_PEER_OK;
}

im_peer_result im_peer_set_labeled_by(im_peer_tree *tree, im_peer_id id, im_peer_id label_peer) {
    im_peer_slot *slot = NULL;
    im_peer_result r = im_peer_resolve_slot(tree, id, &slot);
    if (r != IM_PEER_OK) return r;
    if (label_peer != IM_PEER_NONE) {
        im_peer_slot *ls = NULL;
        r = im_peer_resolve_slot(tree, label_peer, &ls);
        if (r != IM_PEER_OK) return r;
    }
    if (slot->labeled_by == label_peer) return IM_PEER_OK;
    peer_name_snap old_s;
    if (!peer_snap_name(tree, id, &old_s)) return IM_PEER_ERR_NO_MEMORY;

    im_peer_id prev_label = slot->labeled_by;
    slot->labeled_by = label_peer;

    peer_name_snap new_s;
    if (!peer_snap_name(tree, id, &new_s)) {
        slot->labeled_by = prev_label;
        peer_snap_free(tree->alloc, &old_s);
        return IM_PEER_ERR_NO_MEMORY;
    }
    if (old_s.full_len != new_s.full_len || !im_peer_bytes_eq(old_s.ptr, old_s.cmp_len, new_s.ptr, new_s.cmp_len)) {
        im_peer_emit_prop_text(tree, id, IM_PEER_PROP_NAME, old_s.ptr, old_s.cmp_len, new_s.ptr, new_s.cmp_len);
    }
    peer_snap_free(tree->alloc, &old_s);
    peer_snap_free(tree->alloc, &new_s);
    return IM_PEER_OK;
}

im_peer_result im_peer_set_help_text(im_peer_tree *tree, im_peer_id id, const char *utf8, size_t len) {
    im_peer_slot *slot = NULL;
    im_peer_result r = im_peer_resolve_slot(tree, id, &slot);
    if (r != IM_PEER_OK) return r;
    char old_buf[256];
    size_t old_len = 0u;
    size_t old_copy = im_peer_copy_utf8(old_buf, sizeof(old_buf),
                                        slot->help_text.data ? slot->help_text.data : "",
                                        slot->help_text.len, &old_len);
    bool changed = false;
    im_peer_result sr = im_peer_str_set(tree->alloc, &slot->help_text, utf8, len, &changed);
    if (sr != IM_PEER_OK) return sr;
    if (changed) {
        im_peer_emit_prop_text(tree, id, IM_PEER_PROP_HELP_TEXT,
                               old_buf, old_copy,
                               slot->help_text.data ? slot->help_text.data : "",
                               slot->help_text.len);
    }
    return IM_PEER_OK;
}

im_peer_result im_peer_set_automation_id(im_peer_tree *tree, im_peer_id id, const char *utf8, size_t len) {
    im_peer_slot *slot = NULL;
    im_peer_result r = im_peer_resolve_slot(tree, id, &slot);
    if (r != IM_PEER_OK) return r;
    return im_peer_str_set(tree->alloc, &slot->automation_id, utf8, len, NULL);
}

im_peer_result im_peer_set_inventory_id(im_peer_tree *tree, im_peer_id id, const char *utf8, size_t len) {
    im_peer_slot *slot = NULL;
    im_peer_result r = im_peer_resolve_slot(tree, id, &slot);
    if (r != IM_PEER_OK) return r;
    return im_peer_str_set(tree->alloc, &slot->inventory_id, utf8, len, NULL);
}

im_peer_result im_peer_set_item_status(im_peer_tree *tree, im_peer_id id, const char *utf8, size_t len) {
    im_peer_slot *slot = NULL;
    im_peer_result r = im_peer_resolve_slot(tree, id, &slot);
    if (r != IM_PEER_OK) return r;
    char old_buf[256];
    size_t old_len = 0u;
    size_t old_copy = im_peer_copy_utf8(old_buf, sizeof(old_buf),
                                        slot->item_status.data ? slot->item_status.data : "",
                                        slot->item_status.len, &old_len);
    bool changed = false;
    im_peer_result sr = im_peer_str_set(tree->alloc, &slot->item_status, utf8, len, &changed);
    if (sr != IM_PEER_OK) return sr;
    if (changed) {
        im_peer_emit_prop_text(tree, id, IM_PEER_PROP_ITEM_STATUS,
                               old_buf, old_copy,
                               slot->item_status.data ? slot->item_status.data : "",
                               slot->item_status.len);
    }
    return IM_PEER_OK;
}

im_peer_result im_peer_set_item_type(im_peer_tree *tree, im_peer_id id, const char *utf8, size_t len) {
    im_peer_slot *slot = NULL;
    im_peer_result r = im_peer_resolve_slot(tree, id, &slot);
    if (r != IM_PEER_OK) return r;
    return im_peer_str_set(tree->alloc, &slot->item_type, utf8, len, NULL);
}

im_peer_result im_peer_set_accelerator_key(im_peer_tree *tree, im_peer_id id, const char *utf8, size_t len) {
    im_peer_slot *slot = NULL;
    im_peer_result r = im_peer_resolve_slot(tree, id, &slot);
    if (r != IM_PEER_OK) return r;
    return im_peer_str_set(tree->alloc, &slot->accelerator_key, utf8, len, NULL);
}

im_peer_result im_peer_set_access_key(im_peer_tree *tree, im_peer_id id, const char *utf8, size_t len) {
    im_peer_slot *slot = NULL;
    im_peer_result r = im_peer_resolve_slot(tree, id, &slot);
    if (r != IM_PEER_OK) return r;
    return im_peer_str_set(tree->alloc, &slot->access_key, utf8, len, NULL);
}

im_peer_result im_peer_set_landmark(im_peer_tree *tree, im_peer_id id, im_peer_landmark landmark,
                                    const char *localized_utf8, size_t localized_len) {
    if (landmark < IM_LANDMARK_NONE || landmark > IM_LANDMARK_SEARCH) return IM_PEER_ERR_INVALID;
    im_peer_slot *slot = NULL;
    im_peer_result r = im_peer_resolve_slot(tree, id, &slot);
    if (r != IM_PEER_OK) return r;
    im_peer_landmark old_lm = slot->landmark;
    bool loc_changed = false;
    im_peer_result sr = im_peer_str_set(tree->alloc, &slot->localized_landmark, localized_utf8, localized_len, &loc_changed);
    if (sr != IM_PEER_OK) return sr;
    slot->landmark = landmark;
    if (old_lm != landmark) {
        im_peer_emit_prop_int(tree, id, IM_PEER_PROP_LANDMARK_TYPE, (int64_t)old_lm, (int64_t)landmark);
    }
    return IM_PEER_OK;
}

im_peer_result im_peer_set_heading_level(im_peer_tree *tree, im_peer_id id, im_peer_heading_level level) {
    if (level < IM_HEADING_NONE || level > IM_HEADING_LEVEL9) return IM_PEER_ERR_OUT_OF_RANGE;
    im_peer_slot *slot = NULL;
    im_peer_result r = im_peer_resolve_slot(tree, id, &slot);
    if (r != IM_PEER_OK) return r;
    im_peer_heading_level old_lv = slot->heading_level;
    slot->heading_level = level;
    if (old_lv != level) {
        im_peer_emit_prop_int(tree, id, IM_PEER_PROP_HEADING_LEVEL, (int64_t)old_lv, (int64_t)level);
    }
    return IM_PEER_OK;
}

im_peer_result im_peer_set_position_and_level(im_peer_tree *tree, im_peer_id id,
                                              int32_t position_in_set, int32_t size_of_set, int32_t level) {
    if (position_in_set < IM_PEER_UNSET_INT || size_of_set < IM_PEER_UNSET_INT || level < IM_PEER_UNSET_INT) {
        return IM_PEER_ERR_OUT_OF_RANGE;
    }
    im_peer_slot *slot = NULL;
    im_peer_result r = im_peer_resolve_slot(tree, id, &slot);
    if (r != IM_PEER_OK) return r;
    int32_t old_pos = slot->position_in_set;
    int32_t old_sz = slot->size_of_set;
    int32_t old_lv = slot->level;
    slot->position_in_set = position_in_set;
    slot->size_of_set = size_of_set;
    slot->level = level;
    if (old_pos != position_in_set) {
        im_peer_emit_prop_int(tree, id, IM_PEER_PROP_POSITION_IN_SET, old_pos, position_in_set);
        if (!im_peer_is_alive(tree, id)) return IM_PEER_OK;
    }
    if (old_sz != size_of_set) {
        im_peer_emit_prop_int(tree, id, IM_PEER_PROP_SIZE_OF_SET, old_sz, size_of_set);
        if (!im_peer_is_alive(tree, id)) return IM_PEER_OK;
    }
    if (old_lv != level) {
        im_peer_emit_prop_int(tree, id, IM_PEER_PROP_LEVEL, old_lv, level);
    }
    return IM_PEER_OK;
}

im_peer_result im_peer_set_live_setting(im_peer_tree *tree, im_peer_id id, im_peer_live_setting live) {
    if (live < IM_LIVE_OFF || live > IM_LIVE_ASSERTIVE) return IM_PEER_ERR_INVALID;
    im_peer_slot *slot = NULL;
    im_peer_result r = im_peer_resolve_slot(tree, id, &slot);
    if (r != IM_PEER_OK) return r;
    im_peer_live_setting old_live = slot->live_setting;
    slot->live_setting = live;
    if (old_live != live) {
        im_peer_emit_prop_int(tree, id, IM_PEER_PROP_LIVE_SETTING, (int64_t)old_live, (int64_t)live);
    }
    return IM_PEER_OK;
}

im_peer_result im_peer_set_bounds(im_peer_tree *tree, im_peer_id id, im_rect bounds) {
    im_peer_slot *slot = NULL;
    im_peer_result r = im_peer_resolve_slot(tree, id, &slot);
    if (r != IM_PEER_OK) return r;
    if (slot->bounds.left == bounds.left && slot->bounds.top == bounds.top &&
        slot->bounds.right == bounds.right && slot->bounds.bottom == bounds.bottom) {
        return IM_PEER_OK;
    }
    im_rect old_b = slot->bounds;
    slot->bounds = bounds;
    im_peer_emit_prop_bounds(tree, id, old_b, bounds);
    return IM_PEER_OK;
}

im_peer_result im_peer_set_state_flags(im_peer_tree *tree, im_peer_id id, uint32_t state_flags) {
    im_peer_slot *slot = NULL;
    im_peer_result r = im_peer_resolve_slot(tree, id, &slot);
    if (r != IM_PEER_OK) return r;
    uint32_t old_flags = slot->state_flags;
    if (old_flags == state_flags) return IM_PEER_OK;
    eff_snap_entry stack_snaps[64];
    eff_snap_entry *snaps = stack_snaps;
    uint32_t snap_cap = 64u;
    size_t heap_bytes = 0u;
    bool check_eff = (((old_flags ^ state_flags) & (IM_PEER_STATE_ENABLED | IM_PEER_STATE_OFFSCREEN)) != 0u);
    uint32_t snap_count = 0u;
    if (check_eff) {
        if (tree->live_count > 64u) {
            heap_bytes = (size_t)tree->live_count * sizeof(eff_snap_entry);
            eff_snap_entry *hp = (eff_snap_entry *)tree->alloc.alloc(tree->alloc.ctx, heap_bytes);
            if (!hp) return IM_PEER_ERR_NO_MEMORY;
            snaps = hp;
            snap_cap = tree->live_count;
        }
        collect_subtree_eff(tree, id, snaps, snap_cap, &snap_count, 0u);
    }
    slot->state_flags = state_flags;
    im_peer_dispatch_enter(tree);
    if (check_eff) {
        emit_subtree_eff_diffs(tree, snaps, snap_count);
    }
    if (im_peer_is_alive(tree, id) && ((old_flags ^ state_flags) & IM_PEER_STATE_SELECTED) != 0u) {
        im_peer_emit_prop_int(tree, id, IM_PEER_PROP_IS_SELECTED,
                              (old_flags & IM_PEER_STATE_SELECTED) ? 1 : 0,
                              (state_flags & IM_PEER_STATE_SELECTED) ? 1 : 0);
    }
    if (heap_bytes > 0u) {
        tree->alloc.free(tree->alloc.ctx, snaps, heap_bytes);
    }
    im_peer_dispatch_leave(tree);
    return IM_PEER_OK;
}

im_peer_result im_peer_set_focus(im_peer_tree *tree, im_peer_id id) {
    if (!tree) return IM_PEER_ERR_INVALID;
    if (id != IM_PEER_NONE) {
        im_peer_slot *slot = NULL;
        im_peer_result r = im_peer_resolve_slot(tree, id, &slot);
        if (r != IM_PEER_OK) return r;
        uint32_t eff = im_peer_effective_flags(tree, slot);
        if ((eff & IM_PEER_STATE_ENABLED) == 0u) return IM_PEER_ERR_DISABLED;
        if ((eff & IM_PEER_STATE_OFFSCREEN) != 0u) return IM_PEER_ERR_INVALID;
    }
    if (tree->focused_peer == id) return IM_PEER_OK;
    im_peer_id old_focus = tree->focused_peer;
    if (old_focus != IM_PEER_NONE) {
        im_peer_slot *os = NULL;
        if (im_peer_resolve_slot(tree, old_focus, &os) == IM_PEER_OK && os) {
            os->state_flags &= ~IM_PEER_STATE_FOCUSED;
        }
    }
    tree->focused_peer = id;
    if (id != IM_PEER_NONE) {
        im_peer_slot *ns = NULL;
        if (im_peer_resolve_slot(tree, id, &ns) == IM_PEER_OK && ns) {
            ns->state_flags |= IM_PEER_STATE_FOCUSED;
        }
        im_peer_event ev;
        im_peer_memzero(&ev, sizeof(ev));
        ev.kind = IM_PEER_EVENT_FOCUS_CHANGED;
        ev.peer = id;
        ev.related_peer = old_focus;
        (void)im_peer_raise_event(tree, &ev);
    }
    return IM_PEER_OK;
}

im_peer_result im_peer_set_patterns(im_peer_tree *tree, im_peer_id id, uint32_t pattern_mask,
                                    const im_peer_pattern_ops *ops, IM_CONTEXT void *ctx) {
    im_peer_slot *slot = NULL;
    im_peer_result r = im_peer_resolve_slot(tree, id, &slot);
    if (r != IM_PEER_OK) return r;
    if (pattern_mask != IM_PAT_NONE && !ops) return IM_PEER_ERR_INVALID;
    slot->pattern_mask = pattern_mask;
    slot->pattern_ops = ops;
    slot->pattern_ctx = ctx;
    return IM_PEER_OK;
}
