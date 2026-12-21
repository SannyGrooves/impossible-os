/* Portable WinUI-compatible Alt access-key manager and key-tip state machine. */
#include "access_key.h"
#include "access_key_utf8.h"
#include "unicode.h"

static void ak_zero(void *dst, size_t n) {
    uint8_t *p = (uint8_t *)dst;
    for (size_t i = 0; i < n; i++) p[i] = 0u;
}

static void ak_copy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0; i < n; i++) d[i] = s[i];
}

static uint32_t ak_fold_cp(uint32_t cp) {
    uint32_t out = cp;
    size_t n = 0u;
    if (im_unicode_casefold(IM_CASEFOLD_SIMPLE, &cp, 1u, &out, 1u, &n) != IM_UNICODE_OK || n != 1u) {
        return cp;
    }
    return out;
}

static uint32_t ak_utf8_next(const char *s, uint32_t *out_cp) {
    uint8_t b0 = (uint8_t)s[0];
    if (b0 == 0u) {
        *out_cp = 0u;
        return 0u;
    }
    if (b0 < 0x80u) {
        *out_cp = (uint32_t)b0;
        return 1u;
    }
    if ((b0 & 0xE0u) == 0xC0u && s[1] != '\0') {
        *out_cp = (((uint32_t)(b0 & 0x1Fu)) << 6) | ((uint32_t)((uint8_t)s[1] & 0x3Fu));
        return 2u;
    }
    if ((b0 & 0xF0u) == 0xE0u && s[1] != '\0' && s[2] != '\0') {
        *out_cp = (((uint32_t)(b0 & 0x0Fu)) << 12) |
                  (((uint32_t)((uint8_t)s[1] & 0x3Fu)) << 6) |
                  ((uint32_t)((uint8_t)s[2] & 0x3Fu));
        return 3u;
    }
    if ((b0 & 0xF8u) == 0xF0u && s[1] != '\0' && s[2] != '\0' && s[3] != '\0') {
        *out_cp = (((uint32_t)(b0 & 0x07u)) << 18) |
                  (((uint32_t)((uint8_t)s[1] & 0x3Fu)) << 12) |
                  (((uint32_t)((uint8_t)s[2] & 0x3Fu)) << 6) |
                  ((uint32_t)((uint8_t)s[3] & 0x3Fu));
        return 4u;
    }
    *out_cp = (uint32_t)b0;
    return 1u;
}

static int ak_match_folded(const char *key, const char *prefix) {
    const char *kp = key;
    const char *pp = prefix;
    for (;;) {
        uint32_t kcp = 0u, pcp = 0u;
        uint32_t kn = ak_utf8_next(kp, &kcp);
        uint32_t pn = ak_utf8_next(pp, &pcp);
        if (pn == 0u) {
            return (kn == 0u) ? 2 : 1;
        }
        if (kn == 0u) return 0;
        if (ak_fold_cp(kcp) != ak_fold_cp(pcp)) return 0;
        kp += kn;
        pp += pn;
    }
}

static bool ak_node_is_interactive(const im_node *node) {
    if (!node) return true;
    uint32_t guard = 0u;
    for (const im_node *cur = node; cur != NULL; cur = cur->parent) {
        if (++guard > 4096u) return false;
        if (cur->destroying) return false;
        if (!cur->is_enabled) return false;
        if (cur->visibility == IM_VIS_COLLAPSED) return false;
        if (cur->owner_tree && cur->parent == NULL && cur != cur->owner_tree->root) {
            return false;
        }
    }
    return true;
}

static void ak_detach_entry_cmd(im_access_key_entry *e) {
    if (!e) return;
    if (e->command && e->cmd_observer_id != 0u) {
        (void)im_command_remove_observer(e->command, e->cmd_observer_id);
        e->cmd_observer_id = 0u;
    }
    e->command = NULL;
}

static void ak_compact(im_access_key_manager *mgr) {
    if (!mgr || mgr->dispatch_depth > 0u) return;
    uint32_t w = 0u;
    for (uint32_t i = 0u; i < mgr->count; i++) {
        if (mgr->entries[i].active) {
            if (w != i) mgr->entries[w] = mgr->entries[i];
            w++;
        }
    }
    mgr->count = w;
}

static im_node *ak_active_scope(const im_access_key_manager *mgr) {
    if (!mgr || mgr->scope_depth == 0u) return NULL;
    return mgr->scope_stack[mgr->scope_depth - 1u];
}

typedef struct ak_candidate {
    uint32_t entry_id;
    uint32_t visual_order;
    uint32_t reg_order;
    int match_kind; /* 1 = prefix, 2 = exact */
} ak_candidate;

static bool ak_cand_better(const ak_candidate *a, const ak_candidate *b) {
    if (a->visual_order != b->visual_order) return a->visual_order < b->visual_order;
    return a->reg_order < b->reg_order;
}

static im_access_key_entry *ak_find_entry_by_id(im_access_key_manager *mgr, uint32_t id) {
    for (uint32_t i = 0u; i < mgr->count; i++) {
        if (mgr->entries[i].active && mgr->entries[i].id == id) {
            return &mgr->entries[i];
        }
    }
    return NULL;
}

/* Single pre-order tree walk assigning visual_order to all matched candidates at once (P3 #16). */
static void ak_assign_visual_orders(const im_node *cur,
                                    im_access_key_manager *mgr,
                                    ak_candidate *cands,
                                    uint32_t cand_count,
                                    uint32_t *counter,
                                    uint32_t *remaining) {
    if (!cur || *remaining == 0u) return;
    uint32_t my_ord = (*counter)++;
    for (uint32_t i = 0u; i < cand_count; i++) {
        if (cands[i].visual_order == UINT32_MAX) {
            im_access_key_entry *e = ak_find_entry_by_id(mgr, cands[i].entry_id);
            if (e && e->target == cur) {
                cands[i].visual_order = my_ord;
                (*remaining)--;
            }
        }
    }
    for (uint32_t i = 0u; i < cur->child_count && *remaining > 0u; i++) {
        ak_assign_visual_orders(cur->children[i], mgr, cands, cand_count, counter, remaining);
    }
}

/* Collect matching candidates safely (dispatch_depth-guarded, dynamically grown, fail-closed on OOM).
   Returns true on success (setting *out_cands, *out_count, *out_cap, *out_heap), false on OOM. */
static bool ak_collect_candidates(im_access_key_manager *mgr,
                                  const char *prefix,
                                  ak_candidate *stack_buf,
                                  uint32_t stack_cap,
                                  ak_candidate **out_cands,
                                  uint32_t *out_count,
                                  uint32_t *out_cap,
                                  bool *out_heap) {
    ak_candidate *cands = stack_buf;
    uint32_t cap = stack_cap;
    uint32_t n = 0u;
    bool heap = false;
    bool oom = false;

    im_node *scope = ak_active_scope(mgr);

    /* Guard against re-entrant entry array growth/compaction during im_command_can_execute (P2 #7). */
    mgr->dispatch_depth++;
    uint32_t snap_count = mgr->count;
    for (uint32_t i = 0u; i < snap_count && i < mgr->count; i++) {
        if (mgr->destroy_pending) break;
        if (!mgr->entries[i].active || !mgr->entries[i].enabled) continue;
        if (mgr->entries[i].scope_owner != scope) continue;
        if (!ak_node_is_interactive(mgr->entries[i].target)) continue;
        if (!ak_node_is_interactive(mgr->entries[i].scope_owner)) continue;

        int mk = (prefix && prefix[0] != '\0') ? ak_match_folded(mgr->entries[i].key, prefix) : 1;
        if (mk == 0) continue;

        uint32_t eid = mgr->entries[i].id;
        im_command *cmd = mgr->entries[i].command;
        void *cparam = mgr->entries[i].command_param;
        bool is_scope = mgr->entries[i].is_scope_owner;

        if (cmd && !is_scope) {
            if (cmd->destroy_pending || !im_command_can_execute(cmd, cparam)) {
                continue;
            }
            /* Re-verify entry survived can_execute callback without holding stale pointer. */
            if (!ak_find_entry_by_id(mgr, eid)) continue;
        }

        if (n == cap) {
            if (!mgr->alloc.alloc || cap > UINT32_MAX / 2u) {
                oom = true;
                break;
            }
            uint32_t next_cap = cap * 2u;
            if ((size_t)next_cap > SIZE_MAX / sizeof(ak_candidate)) {
                oom = true;
                break;
            }
            ak_candidate *next =
                (ak_candidate *)mgr->alloc.alloc(mgr->alloc.ctx, (size_t)next_cap * sizeof(ak_candidate));
            if (!next) {
                oom = true;
                break;
            }
            ak_copy(next, cands, (size_t)n * sizeof(ak_candidate));
            if (heap && mgr->alloc.free) {
                mgr->alloc.free(mgr->alloc.ctx, cands, (size_t)cap * sizeof(ak_candidate));
            }
            cands = next;
            cap = next_cap;
            heap = true;
        }
        cands[n].entry_id = eid;
        cands[n].visual_order = UINT32_MAX;
        cands[n].reg_order = i;
        cands[n].match_kind = mk;
        n++;
    }
    mgr->dispatch_depth--;

    if (oom) {
        if (heap && mgr->alloc.free) {
            mgr->alloc.free(mgr->alloc.ctx, cands, (size_t)cap * sizeof(ak_candidate));
        }
        *out_cands = NULL;
        *out_count = 0u;
        *out_cap = 0u;
        *out_heap = false;
        return false;
    }

    /* Single pre-order walk from tree root to assign visual_order to all candidates. */
    if (n > 1u) {
        const im_node *root = (mgr->tree && mgr->tree->root) ? mgr->tree->root : NULL;
        if (!root) {
            for (uint32_t i = 0u; i < n; i++) {
                im_access_key_entry *e = ak_find_entry_by_id(mgr, cands[i].entry_id);
                if (e && e->target) {
                    root = e->target;
                    uint32_t guard = 0u;
                    while (root->parent && ++guard < 4096u) root = root->parent;
                    break;
                }
            }
        }
        if (root) {
            uint32_t counter = 0u;
            uint32_t remaining = n;
            ak_assign_visual_orders(root, mgr, cands, n, &counter, &remaining);
        }
        for (uint32_t i = 1u; i < n; i++) {
            ak_candidate k = cands[i];
            uint32_t j = i;
            while (j > 0u && ak_cand_better(&k, &cands[j - 1u])) {
                cands[j] = cands[j - 1u];
                j--;
            }
            cands[j] = k;
        }
    }

    *out_cands = cands;
    *out_count = n;
    *out_cap = cap;
    *out_heap = heap;
    return true;
}

static uint32_t ak_emit_tips(im_access_key_manager *mgr, im_keytip_event_kind kind) {
    if (kind == IM_KEYTIP_HIDE) {
        if (mgr->tip_fn) {
            mgr->dispatch_depth++;
            mgr->tip_fn(IM_KEYTIP_HIDE, NULL, 0u, "", mgr->tip_ctx);
            mgr->dispatch_depth--;
        }
        return 0u;
    }

    ak_candidate stack_cands[128];
    ak_candidate *cands = NULL;
    uint32_t n = 0u, cap = 0u;
    bool heap_cands = false;
    if (!ak_collect_candidates(mgr, mgr->typed, stack_cands, 128u, &cands, &n, &cap, &heap_cands)) {
        return 0u;
    }

    im_keytip_item stack_items[128];
    im_keytip_item *items = stack_items;
    bool heap_items = false;
    if (n > 128u) {
        if (!mgr->alloc.alloc || (size_t)n > SIZE_MAX / sizeof(im_keytip_item)) {
            if (heap_cands && mgr->alloc.free) mgr->alloc.free(mgr->alloc.ctx, cands, (size_t)cap * sizeof(ak_candidate));
            return 0u;
        }
        items = (im_keytip_item *)mgr->alloc.alloc(mgr->alloc.ctx, (size_t)n * sizeof(im_keytip_item));
        if (!items) {
            if (heap_cands && mgr->alloc.free) mgr->alloc.free(mgr->alloc.ctx, cands, (size_t)cap * sizeof(ak_candidate));
            return 0u;
        }
        heap_items = true;
    }

    uint32_t out_n = 0u;
    for (uint32_t i = 0u; i < n; i++) {
        im_access_key_entry *e = ak_find_entry_by_id(mgr, cands[i].entry_id);
        if (!e) continue;
        items[out_n].entry_id = e->id;
        items[out_n].target = e->target;
        items[out_n].access_key = e->key;
        items[out_n].matched_prefix_len = mgr->typed_len;
        out_n++;
    }
    if (mgr->tip_fn) {
        mgr->dispatch_depth++;
        mgr->tip_fn(kind, items, out_n, mgr->typed, mgr->tip_ctx);
        mgr->dispatch_depth--;
    }

    if (heap_items && mgr->alloc.free) mgr->alloc.free(mgr->alloc.ctx, items, (size_t)n * sizeof(im_keytip_item));
    if (heap_cands && mgr->alloc.free) mgr->alloc.free(mgr->alloc.ctx, cands, (size_t)cap * sizeof(ak_candidate));
    return out_n;
}

static void ak_finish_dispatch(im_access_key_manager *mgr) {
    if (!mgr || mgr->dispatch_depth > 0u) return;
    if (mgr->destroy_pending) {
        im_access_key_destroy(mgr);
    } else {
        ak_compact(mgr);
    }
}

static void ak_cmd_observer(im_command *cmd, uint32_t flags, void *ctx) {
    im_access_key_manager *mgr = (im_access_key_manager *)ctx;
    if (!mgr || !cmd) return;
    if (flags & IM_CMD_CHANGED_DESTROYED) {
        bool changed = false;
        for (uint32_t i = 0u; i < mgr->count; i++) {
            im_access_key_entry *e = &mgr->entries[i];
            if (e->active && e->command == cmd) {
                e->cmd_observer_id = 0u;
                e->command = NULL;
                if (!e->on_invoked && !e->is_scope_owner) {
                    e->active = false;
                    changed = true;
                }
            }
        }
        if (changed) ak_compact(mgr);
        return;
    }
    if (flags & IM_CMD_CHANGED_ACCESS_KEY) {
        for (uint32_t i = 0u; i < mgr->count; i++) {
            im_access_key_entry *e = &mgr->entries[i];
            if (e->active && e->command == cmd && e->tracks_command_key) {
                size_t len = 0u;
                while (cmd->access_key[len] != '\0' && len + 1u < IM_ACCESS_KEY_MAX_LEN) len++;
                if (len > 0u) {
                    ak_copy(e->key, cmd->access_key, len);
                    e->key[len] = '\0';
                }
            }
        }
    }
}

static void ak_tree_observer(im_tree *tree, im_node *node, im_tree_obs_kind kind, void *ctx) {
    (void)tree;
    im_access_key_manager *mgr = (im_access_key_manager *)ctx;
    if (!mgr || !node) return;
    if (kind == IM_TREE_OBS_DETACH || kind == IM_TREE_OBS_DESTROY) {
        im_access_key_unregister_node(mgr, node);
    }
}

void im_access_key_init(im_access_key_manager *mgr, im_allocator alloc) {
    if (!mgr) return;
    ak_zero(mgr, sizeof(*mgr));
    mgr->alloc = alloc;
    mgr->next_id = 1u;
}

bool im_access_key_attach_tree(im_access_key_manager *mgr, im_tree *tree) {
    if (!mgr) return false;
    if (mgr->tree == tree) return true;
    if (mgr->tree) {
        im_tree_remove_observer(mgr->tree, ak_tree_observer, mgr);
        mgr->tree = NULL;
    }
    if (!tree) return true;
    if (!im_tree_add_observer(tree, ak_tree_observer, mgr)) return false;
    mgr->tree = tree;
    return true;
}

void im_access_key_set_tip_callback(im_access_key_manager *mgr,
                                    im_access_key_tip_fn fn,
                                    void *ctx) {
    if (!mgr) return;
    mgr->tip_fn = fn;
    mgr->tip_ctx = ctx;
}

void im_access_key_destroy(im_access_key_manager *mgr) {
    if (!mgr) return;
    if (mgr->tree) {
        im_tree_remove_observer(mgr->tree, ak_tree_observer, mgr);
        mgr->tree = NULL;
    }
    for (uint32_t i = 0u; i < mgr->count; i++) {
        if (mgr->entries[i].active) {
            ak_detach_entry_cmd(&mgr->entries[i]);
            mgr->entries[i].active = false;
        }
    }
    if (mgr->dispatch_depth > 0u) {
        mgr->destroy_pending = true;
        mgr->active = false;
        return;
    }
    if (mgr->entries && mgr->alloc.free) {
        mgr->alloc.free(mgr->alloc.ctx, mgr->entries, (size_t)mgr->cap * sizeof(im_access_key_entry));
    }
    ak_zero(mgr, sizeof(*mgr));
}

uint32_t im_access_key_register(im_access_key_manager *mgr,
                                im_node *target,
                                im_node *scope_owner,
                                const char *key,
                                bool is_scope_owner,
                                im_command *command,
                                void *command_param,
                                im_access_key_invoked_fn on_invoked,
                                void *on_invoked_ctx) {
    if (!mgr || mgr->destroy_pending) return 0u;
    if (command && command->destroy_pending) return 0u;
    bool from_cmd = (!key || key[0] == '\0');
    const char *src_key = !from_cmd ? key : ((command && command->access_key[0] != '\0') ? command->access_key : NULL);
    if (!src_key || src_key[0] == '\0') return 0u;

    size_t len = 0u;
    while (src_key[len] != '\0') {
        len++;
        if (len >= IM_ACCESS_KEY_MAX_LEN) return 0u;
    }

    if (mgr->count == mgr->cap) {
        if (!mgr->alloc.alloc || mgr->cap > UINT32_MAX / 2u) return 0u;
        uint32_t new_cap = mgr->cap ? (mgr->cap * 2u) : 8u;
        if ((size_t)new_cap > SIZE_MAX / sizeof(im_access_key_entry)) return 0u;
        im_access_key_entry *next =
            (im_access_key_entry *)mgr->alloc.alloc(mgr->alloc.ctx, (size_t)new_cap * sizeof(im_access_key_entry));
        if (!next) return 0u;
        if (mgr->entries) {
            ak_copy(next, mgr->entries, (size_t)mgr->count * sizeof(im_access_key_entry));
            if (mgr->alloc.free) {
                mgr->alloc.free(mgr->alloc.ctx, mgr->entries, (size_t)mgr->cap * sizeof(im_access_key_entry));
            }
        }
        mgr->entries = next;
        mgr->cap = new_cap;
    }

    uint32_t cmd_obs_id = 0u;
    if (command) {
        cmd_obs_id = im_command_add_observer(command, ak_cmd_observer, mgr);
        if (cmd_obs_id == 0u) return 0u;
    }

    uint32_t id = mgr->next_id++;
    if (id == 0u) id = mgr->next_id++;
    im_access_key_entry *e = &mgr->entries[mgr->count++];
    ak_zero(e, sizeof(*e));
    e->id = id;
    e->target = target;
    e->scope_owner = scope_owner;
    ak_copy(e->key, src_key, len + 1u);
    e->command = command;
    e->command_param = command_param;
    e->on_invoked = on_invoked;
    e->on_invoked_ctx = on_invoked_ctx;
    e->cmd_observer_id = cmd_obs_id;
    e->tracks_command_key = from_cmd && (command != NULL);
    e->is_scope_owner = is_scope_owner;
    e->enabled = true;
    e->active = true;
    return id;
}

bool im_access_key_unregister(im_access_key_manager *mgr, uint32_t id) {
    if (!mgr || id == 0u) return false;
    for (uint32_t i = 0u; i < mgr->count; i++) {
        if (mgr->entries[i].active && mgr->entries[i].id == id) {
            ak_detach_entry_cmd(&mgr->entries[i]);
            mgr->entries[i].active = false;
            ak_compact(mgr);
            return true;
        }
    }
    return false;
}

void im_access_key_unregister_node(im_access_key_manager *mgr, const im_node *node) {
    if (!mgr || !node) return;
    bool changed = false;
    for (uint32_t i = 0u; i < mgr->count; i++) {
        if (mgr->entries[i].active &&
            (mgr->entries[i].target == node || mgr->entries[i].scope_owner == node)) {
            ak_detach_entry_cmd(&mgr->entries[i]);
            mgr->entries[i].active = false;
            changed = true;
        }
    }
    if (changed) ak_compact(mgr);

    if (mgr->active) {
        for (uint32_t s = 0u; s < mgr->scope_depth; s++) {
            if (mgr->scope_stack[s] == node) {
                mgr->scope_depth = s;
                mgr->typed[0] = '\0';
                mgr->typed_len = 0u;
                if (mgr->scope_depth == 0u) {
                    mgr->active = false;
                    ak_emit_tips(mgr, IM_KEYTIP_HIDE);
                    ak_finish_dispatch(mgr);
                } else {
                    ak_emit_tips(mgr, IM_KEYTIP_UPDATE);
                    ak_finish_dispatch(mgr);
                }
                break;
            }
        }
    }
}

bool im_access_key_set_enabled(im_access_key_manager *mgr, uint32_t id, bool enabled) {
    if (!mgr || id == 0u) return false;
    for (uint32_t i = 0u; i < mgr->count; i++) {
        if (mgr->entries[i].active && mgr->entries[i].id == id) {
            mgr->entries[i].enabled = enabled;
            return true;
        }
    }
    return false;
}

im_access_key_result im_access_key_enter(im_access_key_manager *mgr, im_node *initial_scope) {
    im_access_key_result res;
    ak_zero(&res, sizeof(res));
    if (!mgr || mgr->destroy_pending) return res;
    mgr->active = true;
    mgr->typed[0] = '\0';
    mgr->typed_len = 0u;
    mgr->scope_stack[0] = initial_scope;
    mgr->scope_depth = 1u;
    res.visible_tip_count = ak_emit_tips(mgr, IM_KEYTIP_SHOW);
    if (res.visible_tip_count == 0u) {
        mgr->active = false;
        mgr->scope_depth = 0u;
        ak_emit_tips(mgr, IM_KEYTIP_HIDE);
        res.outcome = IM_AK_OUTCOME_NONE;
        res.handled = false;
    } else {
        res.outcome = IM_AK_OUTCOME_ENTERED;
        res.handled = true;
    }
    ak_finish_dispatch(mgr);
    return res;
}

im_access_key_result im_access_key_exit(im_access_key_manager *mgr) {
    im_access_key_result res;
    ak_zero(&res, sizeof(res));
    if (!mgr || !mgr->active) return res;
    mgr->active = false;
    mgr->typed[0] = '\0';
    mgr->typed_len = 0u;
    mgr->scope_depth = 0u;
    ak_emit_tips(mgr, IM_KEYTIP_HIDE);
    res.outcome = IM_AK_OUTCOME_EXITED;
    res.handled = true;
    ak_finish_dispatch(mgr);
    return res;
}

im_access_key_result im_access_key_on_alt(im_access_key_manager *mgr) {
    if (!mgr) {
        im_access_key_result empty;
        ak_zero(&empty, sizeof(empty));
        return empty;
    }
    if (mgr->active) return im_access_key_exit(mgr);
    return im_access_key_enter(mgr, NULL);
}

im_access_key_result im_access_key_on_escape(im_access_key_manager *mgr) {
    im_access_key_result res;
    ak_zero(&res, sizeof(res));
    if (!mgr || !mgr->active) return res;
    if (mgr->typed_len > 0u) {
        mgr->typed[0] = '\0';
        mgr->typed_len = 0u;
        res.visible_tip_count = ak_emit_tips(mgr, IM_KEYTIP_UPDATE);
        res.outcome = IM_AK_OUTCOME_FILTERED;
        res.handled = true;
        ak_finish_dispatch(mgr);
        return res;
    }
    if (mgr->scope_depth > 1u) {
        mgr->scope_depth--;
        res.visible_tip_count = ak_emit_tips(mgr, IM_KEYTIP_UPDATE);
        res.outcome = IM_AK_OUTCOME_SCOPE_EXITED;
        res.handled = true;
        ak_finish_dispatch(mgr);
        return res;
    }
    return im_access_key_exit(mgr);
}

im_access_key_result im_access_key_on_pointer_down(im_access_key_manager *mgr) {
    return im_access_key_exit(mgr);
}

im_access_key_result im_access_key_on_char(im_access_key_manager *mgr, uint32_t codepoint) {
    im_access_key_result res;
    ak_zero(&res, sizeof(res));
    if (!mgr || !mgr->active || mgr->destroy_pending || codepoint == 0u) return res;

    char encoded[4];
    uint32_t enc_len = access_key_utf8(codepoint, encoded);
    if (enc_len == 0u || mgr->typed_len + enc_len >= IM_ACCESS_KEY_MAX_LEN) {
        res.outcome = IM_AK_OUTCOME_NO_MATCH;
        res.handled = true;
        return res;
    }

    char next_prefix[IM_ACCESS_KEY_MAX_LEN];
    ak_copy(next_prefix, mgr->typed, mgr->typed_len);
    ak_copy(next_prefix + mgr->typed_len, encoded, enc_len);
    next_prefix[mgr->typed_len + enc_len] = '\0';

    ak_candidate stack_cands[128];
    ak_candidate *cands = NULL;
    uint32_t n = 0u, cap = 0u;
    bool heap_cands = false;
    if (!ak_collect_candidates(mgr, next_prefix, stack_cands, 128u, &cands, &n, &cap, &heap_cands) || n == 0u) {
        if (heap_cands && mgr->alloc.free) mgr->alloc.free(mgr->alloc.ctx, cands, (size_t)cap * sizeof(ak_candidate));
        res.outcome = IM_AK_OUTCOME_NO_MATCH;
        res.handled = true;
        ak_finish_dispatch(mgr);
        return res;
    }

    uint32_t exact_id = 0u;
    for (uint32_t i = 0u; i < n; i++) {
        if (cands[i].match_kind == 2) {
            exact_id = cands[i].entry_id;
            break;
        }
    }
    if (heap_cands && mgr->alloc.free) {
        mgr->alloc.free(mgr->alloc.ctx, cands, (size_t)cap * sizeof(ak_candidate));
    }

    if (exact_id != 0u) {
        im_access_key_entry *ep = ak_find_entry_by_id(mgr, exact_id);
        if (!ep) {
            res.outcome = IM_AK_OUTCOME_NO_MATCH;
            res.handled = true;
            ak_finish_dispatch(mgr);
            return res;
        }
        im_access_key_entry snap = *ep;
        res.entry_id = snap.id;
        res.target = snap.target;
        res.command = snap.command;
        res.handled = true;

        if (snap.is_scope_owner && snap.target != NULL &&
            mgr->scope_depth < IM_ACCESS_KEY_MAX_SCOPE_DEPTH) {
            mgr->scope_stack[mgr->scope_depth++] = snap.target;
            mgr->typed[0] = '\0';
            mgr->typed_len = 0u;
            res.outcome = IM_AK_OUTCOME_SCOPE_ENTERED;
            mgr->dispatch_depth++;
            if (snap.on_invoked) {
                snap.on_invoked(snap.target, snap.command, true, snap.on_invoked_ctx);
            }
            mgr->dispatch_depth--;
            if (!mgr->destroy_pending && mgr->active) {
                res.visible_tip_count = ak_emit_tips(mgr, IM_KEYTIP_SHOW);
            }
            ak_finish_dispatch(mgr);
            return res;
        }

        mgr->active = false;
        mgr->typed[0] = '\0';
        mgr->typed_len = 0u;
        mgr->scope_depth = 0u;
        ak_emit_tips(mgr, IM_KEYTIP_HIDE);
        res.outcome = IM_AK_OUTCOME_INVOKED;

        mgr->dispatch_depth++;
        if (snap.on_invoked) {
            snap.on_invoked(snap.target, snap.command, false, snap.on_invoked_ctx);
        }
        if (snap.command && !snap.command->destroy_pending) {
            (void)im_command_execute(snap.command, snap.command_param);
        }
        mgr->dispatch_depth--;
        ak_finish_dispatch(mgr);
        return res;
    }

    ak_copy(mgr->typed, next_prefix, mgr->typed_len + enc_len + 1u);
    mgr->typed_len += enc_len;
    res.outcome = IM_AK_OUTCOME_FILTERED;
    res.handled = true;
    res.visible_tip_count = ak_emit_tips(mgr, IM_KEYTIP_UPDATE);
    ak_finish_dispatch(mgr);
    return res;
}

bool im_access_key_is_active(const im_access_key_manager *mgr) {
    return mgr ? mgr->active : false;
}

im_node *im_access_key_current_scope(const im_access_key_manager *mgr) {
    return ak_active_scope(mgr);
}

const char *im_access_key_typed_prefix(const im_access_key_manager *mgr) {
    return mgr ? mgr->typed : "";
}
