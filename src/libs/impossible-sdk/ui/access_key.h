/* Portable WinUI-compatible Alt access-key manager and key-tip state machine. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "command.h"
#include "tree.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Capacity limits for access-key sequences and nested scope depth. */
enum {
    IM_ACCESS_KEY_MAX_LEN = 16,
    IM_ACCESS_KEY_MAX_SCOPE_DEPTH = 16
};

/* Key-tip lifecycle event sent to the tip callback. */
typedef enum im_keytip_event_kind {
    IM_KEYTIP_SHOW = 0,
    IM_KEYTIP_UPDATE,
    IM_KEYTIP_HIDE
} im_keytip_event_kind;

/* Outcome returned by access-key state-machine transitions. */
typedef enum im_access_key_outcome {
    IM_AK_OUTCOME_NONE = 0,
    IM_AK_OUTCOME_ENTERED,
    IM_AK_OUTCOME_FILTERED,
    IM_AK_OUTCOME_INVOKED,
    IM_AK_OUTCOME_SCOPE_ENTERED,
    IM_AK_OUTCOME_SCOPE_EXITED,
    IM_AK_OUTCOME_EXITED,
    IM_AK_OUTCOME_NO_MATCH
} im_access_key_outcome;

/* One visible key-tip entry passed to the tip callback. */
typedef struct im_keytip_item {
    uint32_t entry_id;
    im_node *target;
    const char *access_key;
    uint32_t matched_prefix_len;
} im_keytip_item;

/* Callback invoked when access-key tips show, filter, or hide. */
typedef void (*im_access_key_tip_fn)(im_keytip_event_kind kind,
                                     const im_keytip_item *items,
                                     uint32_t item_count,
                                     const char *typed_prefix,
                                     IM_CONTEXT void *ctx);

/* Callback invoked when an access-key target is activated. */
typedef void (*im_access_key_invoked_fn)(im_node *target,
                                         im_command *command,
                                         bool is_scope_owner,
                                         IM_CONTEXT void *ctx);

/* One registered access-key binding inside a scope. */
typedef struct im_access_key_entry {
    uint32_t id;
    im_node *target;
    im_node *scope_owner; /* NULL = root/window scope */
    char key[IM_ACCESS_KEY_MAX_LEN];
    im_command *command;
    IM_CONTEXT void *command_param;
    im_access_key_invoked_fn on_invoked;
    IM_CONTEXT void *on_invoked_ctx;
    uint32_t cmd_observer_id;
    bool tracks_command_key;
    bool is_scope_owner;
    bool enabled;
    bool active;
} im_access_key_entry;

/* Result returned by im_access_key_* event handlers. */
typedef struct im_access_key_result {
    im_access_key_outcome outcome;
    bool handled;
    uint32_t entry_id;
    im_node *target;
    im_command *command;
    uint32_t visible_tip_count;
} im_access_key_result;

/* WinUI-compatible Alt access-key manager and key-tip state machine. */
typedef struct im_access_key_manager {
    im_allocator alloc;
    im_tree *tree;
    im_access_key_entry *entries;
    uint32_t count;
    uint32_t cap;
    uint32_t next_id;
    bool active;
    char typed[IM_ACCESS_KEY_MAX_LEN];
    uint32_t typed_len;
    im_node *scope_stack[IM_ACCESS_KEY_MAX_SCOPE_DEPTH];
    uint32_t scope_depth;
    im_access_key_tip_fn tip_fn;
    IM_CONTEXT void *tip_ctx;
    uint32_t dispatch_depth;
    bool destroy_pending;
} im_access_key_manager;

/* Initialize an access-key manager with allocator alloc. */
void im_access_key_init(im_access_key_manager *mgr, im_allocator alloc);

/* Attach manager to tree for automatic detached/destroyed target cleanup. */
bool im_access_key_attach_tree(im_access_key_manager *mgr, im_tree *tree);

/* Set key-tip show/update/hide callback. */
void im_access_key_set_tip_callback(im_access_key_manager *mgr,
                                    im_access_key_tip_fn fn,
                                    IM_CONTEXT void *ctx);

/* Destroy manager and free memory (defers freeing while dispatch_depth > 0). */
void im_access_key_destroy(im_access_key_manager *mgr);

/* Register an access key for target inside scope_owner (NULL = root scope).
   If key is NULL/empty and command has a non-empty access_key, uses command->access_key.
   Returns non-zero entry ID on success, 0 on invalid arguments or OOM. */
uint32_t im_access_key_register(im_access_key_manager *mgr,
                                im_node *target,
                                im_node *scope_owner,
                                const char *key,
                                bool is_scope_owner,
                                im_command *command,
                                IM_CONTEXT void *command_param,
                                im_access_key_invoked_fn on_invoked,
                                IM_CONTEXT void *on_invoked_ctx);

/* Unregister one access-key entry by ID. */
bool im_access_key_unregister(im_access_key_manager *mgr, uint32_t id);

/* Unregister all access-key entries referencing node as target or scope owner. */
void im_access_key_unregister_node(im_access_key_manager *mgr, const im_node *node);

/* Enable or disable a registered access-key entry by ID. */
bool im_access_key_set_enabled(im_access_key_manager *mgr, uint32_t id, bool enabled);

/* Enter access-key mode explicitly in initial_scope (NULL for root scope). */
im_access_key_result im_access_key_enter(im_access_key_manager *mgr, im_node *initial_scope);

/* Exit access-key mode and hide key tips. */
im_access_key_result im_access_key_exit(im_access_key_manager *mgr);

/* Toggle access-key mode on standalone Alt press/release. */
im_access_key_result im_access_key_on_alt(im_access_key_manager *mgr);

/* Clear typed prefix, pop a nested scope, or exit access-key mode on Escape. */
im_access_key_result im_access_key_on_escape(im_access_key_manager *mgr);

/* Cancel access-key mode on pointer press. */
im_access_key_result im_access_key_on_pointer_down(im_access_key_manager *mgr);

/* Process one typed Unicode code point while in access-key mode. */
im_access_key_result im_access_key_on_char(im_access_key_manager *mgr, uint32_t codepoint);

/* Return true while access-key mode is active. */
bool im_access_key_is_active(const im_access_key_manager *mgr);

/* Return the active scope owner node (NULL for root scope). */
im_node *im_access_key_current_scope(const im_access_key_manager *mgr);

/* Return the currently typed UTF-8 access-key prefix. */
const char *im_access_key_typed_prefix(const im_access_key_manager *mgr);

#ifdef __cplusplus
}
#endif
