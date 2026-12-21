/* Portable keyboard accelerator table and WinUI-compatible scope resolver. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "command.h"
#include "tree.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Arguments passed to an accelerator invocation callback. */
typedef struct im_accelerator_invoked_args {
    uint32_t accelerator_id;
    im_key_chord chord;
    im_node *target;
    im_node *scope_owner;
    im_node *focused;
    im_command *command;
    bool is_repeat;
    bool handled;
} im_accelerator_invoked_args;

/* Callback invoked when a matching keyboard accelerator fires. */
typedef void (*im_accelerator_invoked_fn)(im_accelerator_invoked_args *args, IM_CONTEXT void *ctx);

/* One registered keyboard accelerator binding. */
typedef struct im_accelerator_entry {
    uint32_t id;
    im_key_chord chord;
    im_node *target;
    im_node *scope_owner;
    im_command *command;
    IM_CONTEXT void *command_param;
    im_accelerator_invoked_fn on_invoked;
    IM_CONTEXT void *on_invoked_ctx;
    uint32_t cmd_observer_id;
    bool tracks_command_keys;
    bool enabled;
    bool allow_repeat;
    bool active;
} im_accelerator_entry;

/* Scoped keyboard accelerator table. */
typedef struct im_accelerator_table {
    im_allocator alloc;
    im_tree *tree;
    im_accelerator_entry *entries;
    uint32_t count;
    uint32_t cap;
    uint32_t next_id;
    uint32_t dispatch_depth;
    bool destroy_pending;
} im_accelerator_table;

/* Outcome returned by im_accelerator_resolve. */
typedef struct im_accelerator_result {
    bool matched;
    bool handled;
    uint32_t accelerator_id;
    im_node *target;
    im_command *command;
} im_accelerator_result;

/* Initialize an empty accelerator table with allocator alloc. */
void im_accelerator_table_init(im_accelerator_table *table, im_allocator alloc);

/* Attach table to a UI tree so detached/destroyed nodes are automatically unregistered. */
bool im_accelerator_table_attach_tree(im_accelerator_table *table, im_tree *tree);

/* Destroy table and release memory (defers freeing while dispatch_depth > 0). */
void im_accelerator_table_destroy(im_accelerator_table *table);

/* Register a keyboard accelerator entry.
   - target: optional element owning the accelerator (checked for effective visibility/enabled).
   - scope_owner: optional ScopeOwner node; when non-NULL, active only when focus is at or inside scope_owner.
     When NULL and target is NULL, the accelerator is window/global.
     When NULL and target is non-NULL, it is active window-wide (WinUI KeyboardAccelerator default)
     but ranks at target's scope proximity when focus is inside target.
   Returns non-zero accelerator ID on success, 0 on OOM or invalid arguments. */
uint32_t im_accelerator_add(im_accelerator_table *table,
                            im_key_chord chord,
                            im_node *target,
                            im_node *scope_owner,
                            im_command *command,
                            IM_CONTEXT void *command_param,
                            im_accelerator_invoked_fn on_invoked,
                            IM_CONTEXT void *on_invoked_ctx);

/* Register all key chords currently on cmd; returns number of chords registered. */
uint32_t im_accelerator_add_command(im_accelerator_table *table,
                                    im_command *cmd,
                                    IM_CONTEXT void *command_param,
                                    im_node *target,
                                    im_node *scope_owner);

/* Enable or disable a registered accelerator entry by ID. */
bool im_accelerator_set_enabled(im_accelerator_table *table, uint32_t id, bool enabled);

/* Configure whether a registered accelerator entry fires on key-repeat events. */
bool im_accelerator_set_allow_repeat(im_accelerator_table *table, uint32_t id, bool allow_repeat);

/* Unregister one accelerator entry by ID. */
bool im_accelerator_remove(im_accelerator_table *table, uint32_t id);

/* Unregister all accelerator entries referencing node as target or scope owner. */
void im_accelerator_remove_for_node(im_accelerator_table *table, const im_node *node);

/* Resolve and invoke the highest-precedence matching accelerator for a key-down chord.
   Precedence (matching WinUI):
   1. Focused element or nearest ancestor target (tier 0, shortest distance from focused first).
   2. Explicit ScopeOwner containing focused (tier 1, shortest distance from focused first).
   3. Window/global accelerators (tier 2, registration order).
   4. Disabled, collapsed, or detached targets/scope_owners are skipped.
   5. If a candidate does not mark handled=true (and its command cannot execute), resolution falls
      through to the next matching candidate.
   If ev_already_handled is true, returns immediately with matched=false, handled=true. */
im_accelerator_result im_accelerator_resolve(im_accelerator_table *table,
                                             im_node *focused,
                                             im_key_chord chord,
                                             bool is_repeat,
                                             bool ev_already_handled);

#ifdef __cplusplus
}
#endif
