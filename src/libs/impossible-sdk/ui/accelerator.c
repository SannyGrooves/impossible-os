/* Portable keyboard accelerator table and WinUI-compatible scope resolver. */
#include "accelerator.h"

static void accel_zero(void *dst, size_t n) {
    uint8_t *p = (uint8_t *)dst;
    for (size_t i = 0; i < n; i++) p[i] = 0u;
}

static void accel_copy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0; i < n; i++) d[i] = s[i];
}

static bool accel_node_is_interactive(const im_node *node) {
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

static uint32_t accel_ancestor_distance(const im_node *focused, const im_node *ancestor) {
    if (!focused || !ancestor) return UINT32_MAX;
    uint32_t dist = 0u;
    for (const im_node *cur = focused; cur != NULL; cur = cur->parent) {
        if (cur == ancestor) return dist;
        if (++dist > 4096u) break;
    }
    return UINT32_MAX;
}

static void accel_detach_entry_cmd(im_accelerator_entry *e) {
    if (!e) return;
    if (e->command && e->cmd_observer_id != 0u) {
        (void)im_command_remove_observer(e->command, e->cmd_observer_id);
        e->cmd_observer_id = 0u;
    }
    e->command = NULL;
}

static void accel_compact(im_accelerator_table *table) {
    if (!table || table->dispatch_depth > 0u) return;
    uint32_t w = 0u;
    for (uint32_t i = 0u; i < table->count; i++) {
        if (table->entries[i].active) {
            if (w != i) table->entries[w] = table->entries[i];
            w++;
        }
    }
    table->count = w;
}

static uint32_t accel_add_internal(im_accelerator_table *table,
                                   im_key_chord chord,
                                   im_node *target,
                                   im_node *scope_owner,
                                   im_command *command,
                                   void *command_param,
                                   im_accelerator_invoked_fn on_invoked,
                                   void *on_invoked_ctx,
                                   bool tracks_command_keys);

static void accel_cmd_observer(im_command *cmd, uint32_t flags, void *ctx) {
    im_accelerator_table *table = (im_accelerator_table *)ctx;
    if (!table || !cmd) return;
    if (flags & IM_CMD_CHANGED_DESTROYED) {
        bool changed = false;
        for (uint32_t i = 0u; i < table->count; i++) {
            im_accelerator_entry *e = &table->entries[i];
            if (e->active && e->command == cmd) {
                e->cmd_observer_id = 0u;
                e->command = NULL;
                if (!e->on_invoked) {
                    e->active = false;
                    changed = true;
                }
            }
        }
        if (changed) accel_compact(table);
        return;
    }
    if (flags & IM_CMD_CHANGED_KEYS) {
        /* Collect unique (target, scope_owner, command_param) groups that track cmd->keys. */
        typedef struct sync_group {
            im_node *target;
            im_node *scope_owner;
            void *param;
            bool enabled;
            bool allow_repeat;
        } sync_group;
        sync_group groups[16];
        uint32_t gcount = 0u;
        for (uint32_t i = 0u; i < table->count; i++) {
            im_accelerator_entry *e = &table->entries[i];
            if (!e->active || !e->tracks_command_keys || e->command != cmd) continue;
            bool seen = false;
            for (uint32_t g = 0u; g < gcount; g++) {
                if (groups[g].target == e->target && groups[g].scope_owner == e->scope_owner &&
                    groups[g].param == e->command_param) {
                    seen = true;
                    break;
                }
            }
            if (!seen && gcount < 16u) {
                groups[gcount].target = e->target;
                groups[gcount].scope_owner = e->scope_owner;
                groups[gcount].param = e->command_param;
                groups[gcount].enabled = e->enabled;
                groups[gcount].allow_repeat = e->allow_repeat;
                gcount++;
            }
            accel_detach_entry_cmd(e);
            e->active = false;
        }
        accel_compact(table);
        for (uint32_t g = 0u; g < gcount; g++) {
            for (uint32_t k = 0u; k < cmd->key_count; k++) {
                uint32_t nid = accel_add_internal(table, cmd->keys[k], groups[g].target, groups[g].scope_owner,
                                                  cmd, groups[g].param, NULL, NULL, true);
                if (nid != 0u) {
                    (void)im_accelerator_set_enabled(table, nid, groups[g].enabled);
                    (void)im_accelerator_set_allow_repeat(table, nid, groups[g].allow_repeat);
                }
            }
        }
    }
}

static void accel_tree_observer(im_tree *tree, im_node *node, im_tree_obs_kind kind, void *ctx) {
    (void)tree;
    im_accelerator_table *table = (im_accelerator_table *)ctx;
    if (!table || !node) return;
    if (kind == IM_TREE_OBS_DETACH || kind == IM_TREE_OBS_DESTROY) {
        im_accelerator_remove_for_node(table, node);
    }
}

void im_accelerator_table_init(im_accelerator_table *table, im_allocator alloc) {
    if (!table) return;
    accel_zero(table, sizeof(*table));
    table->alloc = alloc;
    table->next_id = 1u;
}

bool im_accelerator_table_attach_tree(im_accelerator_table *table, im_tree *tree) {
    if (!table) return false;
    if (table->tree == tree) return true;
    if (table->tree) {
        im_tree_remove_observer(table->tree, accel_tree_observer, table);
        table->tree = NULL;
    }
    if (!tree) return true;
    if (!im_tree_add_observer(tree, accel_tree_observer, table)) {
        return false;
    }
    table->tree = tree;
    return true;
}

void im_accelerator_table_destroy(im_accelerator_table *table) {
    if (!table) return;
    if (table->tree) {
        im_tree_remove_observer(table->tree, accel_tree_observer, table);
        table->tree = NULL;
    }
    for (uint32_t i = 0u; i < table->count; i++) {
        if (table->entries[i].active) {
            accel_detach_entry_cmd(&table->entries[i]);
            table->entries[i].active = false;
        }
    }
    if (table->dispatch_depth > 0u) {
        table->destroy_pending = true;
        return;
    }
    if (table->entries && table->alloc.free) {
        table->alloc.free(table->alloc.ctx, table->entries, (size_t)table->cap * sizeof(im_accelerator_entry));
    }
    accel_zero(table, sizeof(*table));
}

static uint32_t accel_add_internal(im_accelerator_table *table,
                                   im_key_chord chord,
                                   im_node *target,
                                   im_node *scope_owner,
                                   im_command *command,
                                   void *command_param,
                                   im_accelerator_invoked_fn on_invoked,
                                   void *on_invoked_ctx,
                                   bool tracks_command_keys) {
    if (!table || chord.key == 0u) return 0u;
    if (!command && !on_invoked) return 0u;
    if (table->destroy_pending) return 0u;
    if (command && command->destroy_pending) return 0u;
    if (table->count == table->cap) {
        if (!table->alloc.alloc) return 0u;
        if (table->cap > UINT32_MAX / 2u) return 0u;
        uint32_t new_cap = table->cap ? (table->cap * 2u) : 8u;
        if ((size_t)new_cap > SIZE_MAX / sizeof(im_accelerator_entry)) return 0u;
        im_accelerator_entry *next =
            (im_accelerator_entry *)table->alloc.alloc(table->alloc.ctx, (size_t)new_cap * sizeof(im_accelerator_entry));
        if (!next) return 0u;
        if (table->entries) {
            accel_copy(next, table->entries, (size_t)table->count * sizeof(im_accelerator_entry));
            if (table->alloc.free) {
                table->alloc.free(table->alloc.ctx, table->entries, (size_t)table->cap * sizeof(im_accelerator_entry));
            }
        }
        table->entries = next;
        table->cap = new_cap;
    }
    uint32_t cmd_obs_id = 0u;
    if (command) {
        cmd_obs_id = im_command_add_observer(command, accel_cmd_observer, table);
        if (cmd_obs_id == 0u) return 0u;
    }
    uint32_t id = table->next_id++;
    if (id == 0u) id = table->next_id++;
    im_accelerator_entry *e = &table->entries[table->count++];
    accel_zero(e, sizeof(*e));
    e->id = id;
    e->chord.key = chord.key; /* Exact Win32 virtual-key code; never fold 0x61..0x7A (VK_NUMPAD1..VK_F11). */
    e->chord.modifiers = chord.modifiers;
    e->target = target;
    e->scope_owner = scope_owner;
    e->command = command;
    e->command_param = command_param;
    e->on_invoked = on_invoked;
    e->on_invoked_ctx = on_invoked_ctx;
    e->cmd_observer_id = cmd_obs_id;
    e->tracks_command_keys = tracks_command_keys;
    e->enabled = true;
    e->allow_repeat = true;
    e->active = true;
    return id;
}

uint32_t im_accelerator_add(im_accelerator_table *table,
                            im_key_chord chord,
                            im_node *target,
                            im_node *scope_owner,
                            im_command *command,
                            void *command_param,
                            im_accelerator_invoked_fn on_invoked,
                            void *on_invoked_ctx) {
    return accel_add_internal(table, chord, target, scope_owner, command, command_param,
                              on_invoked, on_invoked_ctx, false);
}

uint32_t im_accelerator_add_command(im_accelerator_table *table,
                                    im_command *cmd,
                                    void *command_param,
                                    im_node *target,
                                    im_node *scope_owner) {
    if (!table || !cmd) return 0u;
    uint32_t added = 0u;
    for (uint32_t i = 0u; i < cmd->key_count; i++) {
        if (accel_add_internal(table, cmd->keys[i], target, scope_owner, cmd, command_param, NULL, NULL, true) != 0u) {
            added++;
        }
    }
    return added;
}

bool im_accelerator_set_enabled(im_accelerator_table *table, uint32_t id, bool enabled) {
    if (!table || id == 0u) return false;
    for (uint32_t i = 0u; i < table->count; i++) {
        if (table->entries[i].active && table->entries[i].id == id) {
            table->entries[i].enabled = enabled;
            return true;
        }
    }
    return false;
}

bool im_accelerator_set_allow_repeat(im_accelerator_table *table, uint32_t id, bool allow_repeat) {
    if (!table || id == 0u) return false;
    for (uint32_t i = 0u; i < table->count; i++) {
        if (table->entries[i].active && table->entries[i].id == id) {
            table->entries[i].allow_repeat = allow_repeat;
            return true;
        }
    }
    return false;
}

bool im_accelerator_remove(im_accelerator_table *table, uint32_t id) {
    if (!table || id == 0u) return false;
    for (uint32_t i = 0u; i < table->count; i++) {
        if (table->entries[i].active && table->entries[i].id == id) {
            accel_detach_entry_cmd(&table->entries[i]);
            table->entries[i].active = false;
            accel_compact(table);
            return true;
        }
    }
    return false;
}

void im_accelerator_remove_for_node(im_accelerator_table *table, const im_node *node) {
    if (!table || !node) return;
    bool changed = false;
    for (uint32_t i = 0u; i < table->count; i++) {
        if (table->entries[i].active &&
            (table->entries[i].target == node || table->entries[i].scope_owner == node)) {
            accel_detach_entry_cmd(&table->entries[i]);
            table->entries[i].active = false;
            changed = true;
        }
    }
    if (changed) accel_compact(table);
}

typedef struct accel_candidate {
    uint32_t id;
    uint32_t tier; /* 0 = focused/ancestor target, 1 = scope_owner, 2 = global/window */
    uint32_t dist; /* ancestor distance from focused (0 = focused itself) */
    uint32_t order;
} accel_candidate;

static bool accel_candidate_better(const accel_candidate *a, const accel_candidate *b) {
    /* Precedence: focused/ancestor target (tier 0) -> scope_owner (tier 1) -> global (tier 2),
       shortest ancestor distance first within each tier, ties by registration order. */
    if (a->tier != b->tier) return a->tier < b->tier;
    if (a->dist != b->dist) return a->dist < b->dist;
    return a->order < b->order;
}

im_accelerator_result im_accelerator_resolve(im_accelerator_table *table,
                                             im_node *focused,
                                             im_key_chord chord,
                                             bool is_repeat,
                                             bool ev_already_handled) {
    im_accelerator_result res;
    accel_zero(&res, sizeof(res));
    if (ev_already_handled) {
        res.handled = true;
        return res;
    }
    if (!table || chord.key == 0u || table->destroy_pending) return res;

    accel_candidate stack_cands[64];
    accel_candidate *cands = stack_cands;
    uint32_t cand_cap = 64u;
    uint32_t cand_count = 0u;
    bool heap_cands = false;
    bool oom = false;

    for (uint32_t i = 0u; i < table->count; i++) {
        const im_accelerator_entry *e = &table->entries[i];
        if (!e->active || !e->enabled) continue;
        if (is_repeat && !e->allow_repeat) continue;
        if (e->chord.key != chord.key || e->chord.modifiers != chord.modifiers) continue;
        if (!accel_node_is_interactive(e->target)) continue;
        if (!accel_node_is_interactive(e->scope_owner)) continue;

        uint32_t tier = 2u;
        uint32_t dist = UINT32_MAX;

        if (e->scope_owner != NULL) {
            uint32_t scope_dist = accel_ancestor_distance(focused, e->scope_owner);
            if (scope_dist == UINT32_MAX) continue;
            uint32_t target_dist = e->target ? accel_ancestor_distance(focused, e->target) : UINT32_MAX;
            if (target_dist != UINT32_MAX && target_dist <= scope_dist) {
                tier = 0u;
                dist = target_dist;
            } else {
                tier = 1u;
                dist = scope_dist;
            }
        } else if (e->target != NULL) {
            uint32_t target_dist = accel_ancestor_distance(focused, e->target);
            if (target_dist != UINT32_MAX) {
                tier = 0u;
                dist = target_dist;
            } else {
                tier = 2u;
                dist = UINT32_MAX;
            }
        } else {
            tier = 2u;
            dist = UINT32_MAX;
        }

        if (cand_count == cand_cap) {
            if (!table->alloc.alloc || cand_cap > UINT32_MAX / 2u) {
                oom = true;
                break;
            }
            uint32_t next_cap = cand_cap * 2u;
            if ((size_t)next_cap > SIZE_MAX / sizeof(accel_candidate)) {
                oom = true;
                break;
            }
            accel_candidate *next =
                (accel_candidate *)table->alloc.alloc(table->alloc.ctx, (size_t)next_cap * sizeof(accel_candidate));
            if (!next) {
                oom = true;
                break;
            }
            accel_copy(next, cands, (size_t)cand_count * sizeof(accel_candidate));
            if (heap_cands && table->alloc.free) {
                table->alloc.free(table->alloc.ctx, cands, (size_t)cand_cap * sizeof(accel_candidate));
            }
            cands = next;
            cand_cap = next_cap;
            heap_cands = true;
        }
        cands[cand_count].id = e->id;
        cands[cand_count].tier = tier;
        cands[cand_count].dist = dist;
        cands[cand_count].order = i;
        cand_count++;
    }

    if (oom) {
        if (heap_cands && table->alloc.free) {
            table->alloc.free(table->alloc.ctx, cands, (size_t)cand_cap * sizeof(accel_candidate));
        }
        return res; /* Fail closed rather than resolving an incomplete candidate set. */
    }

    for (uint32_t i = 1u; i < cand_count; i++) {
        accel_candidate key_c = cands[i];
        uint32_t j = i;
        while (j > 0u && accel_candidate_better(&key_c, &cands[j - 1u])) {
            cands[j] = cands[j - 1u];
            j--;
        }
        cands[j] = key_c;
    }

    table->dispatch_depth++;
    for (uint32_t ci = 0u; ci < cand_count; ci++) {
        im_accelerator_entry *e = NULL;
        for (uint32_t i = 0u; i < table->count; i++) {
            if (table->entries[i].active && table->entries[i].id == cands[ci].id) {
                e = &table->entries[i];
                break;
            }
        }
        if (!e || !e->enabled) continue;
        if (!accel_node_is_interactive(e->target) || !accel_node_is_interactive(e->scope_owner)) continue;

        uint32_t eid = e->id;
        im_key_chord echord = e->chord;
        im_node *etarget = e->target;
        im_node *escope = e->scope_owner;
        im_command *ecmd = e->command;
        void *eparam = e->command_param;
        im_accelerator_invoked_fn efn = e->on_invoked;
        void *ectx = e->on_invoked_ctx;

        bool handled = false;
        if (efn) {
            im_accelerator_invoked_args args;
            accel_zero(&args, sizeof(args));
            args.accelerator_id = eid;
            args.chord = echord;
            args.target = etarget;
            args.scope_owner = escope;
            args.focused = focused;
            args.command = ecmd;
            args.is_repeat = is_repeat;
            args.handled = false;
            efn(&args, ectx);
            handled = args.handled;
            if (!handled && ecmd && !ecmd->destroy_pending) {
                handled = im_command_execute(ecmd, eparam);
            }
        } else if (ecmd && !ecmd->destroy_pending) {
            /* Single evaluation of can_execute inside im_command_execute. */
            handled = im_command_execute(ecmd, eparam);
        }

        if (handled) {
            res.matched = true;
            res.handled = true;
            res.accelerator_id = eid;
            res.target = etarget;
            res.command = ecmd;
            break;
        }
        if (table->destroy_pending) break;
    }
    table->dispatch_depth--;

    if (heap_cands && table->alloc.free) {
        table->alloc.free(table->alloc.ctx, cands, (size_t)cand_cap * sizeof(accel_candidate));
    }

    if (table->dispatch_depth == 0u) {
        if (table->destroy_pending) {
            im_accelerator_table_destroy(table);
        } else {
            accel_compact(table);
        }
    }
    return res;
}
