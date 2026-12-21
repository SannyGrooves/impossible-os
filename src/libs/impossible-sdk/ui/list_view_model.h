/* Portable live sorted, filtered, and grouped projection over an im_data_list. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "list.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Filter predicate returning true for items included in the view. */
typedef bool (*im_list_filter_fn)(IM_CONTEXT void *item, IM_CONTEXT void *ctx);
/* Ordering comparator returning <0, 0, or >0 for two items. */
typedef int (*im_list_compare_fn)(IM_CONTEXT void *a, IM_CONTEXT void *b, IM_CONTEXT void *ctx);
/* Group key extractor assigning each item to a group key. */
typedef uint64_t (*im_list_group_key_fn)(IM_CONTEXT void *item, IM_CONTEXT void *ctx);
/* Ordering comparator for group keys. */
typedef int (*im_list_group_compare_fn)(uint64_t key_a, uint64_t key_b, IM_CONTEXT void *ctx);

/* One projected entry in im_list_view_model. */
typedef struct im_list_view_entry {
    im_list_item_id id;
    IM_CONTEXT void *item;
    uint32_t source_index;
    uint64_t group_key;
} im_list_view_entry;

/* Contiguous group slice inside a grouped im_list_view_model. */
typedef struct im_list_group {
    uint64_t key;
    uint32_t start_index;
    uint32_t count;
} im_list_group;

/* Live sorted, filtered, and grouped projection over an im_data_list. */
typedef struct im_list_view_model {
    im_allocator alloc;
    im_data_list *source;
    uint32_t source_listener_id;

    im_list_filter_fn filter_fn;
    IM_CONTEXT void *filter_ctx;
    im_list_compare_fn compare_fn;
    IM_CONTEXT void *compare_ctx;
    im_list_group_key_fn group_key_fn;
    IM_CONTEXT void *group_key_ctx;
    im_list_group_compare_fn group_compare_fn;
    IM_CONTEXT void *group_compare_ctx;

    im_list_view_entry *entries;
    uint32_t count;
    uint32_t cap;

    im_list_group *groups;
    uint32_t group_count;
    uint32_t group_cap;

    struct im_list_view_listener_slot *listeners;
    uint32_t listener_count;
    uint32_t listener_cap;
    uint32_t next_listener_id;
    uint32_t dispatch_depth;
    bool destroy_pending;
    bool destroyed_notified;
    bool needs_rebuild;
} im_list_view_model;

/* Listener notified when the projected view changes. */
typedef void (*im_list_view_listener_fn)(im_list_view_model *vm,
                                         const im_list_change *change,
                                         IM_CONTEXT void *ctx);

/* Internal tombstone-safe listener slot stored on im_list_view_model. */
typedef struct im_list_view_listener_slot {
    im_list_view_listener_fn fn;
    IM_CONTEXT void *ctx;
    uint32_t id;
    bool active;
    bool added_during_dispatch;
} im_list_view_listener_slot;

/* Initialize a view model over source (may be NULL and bound later). Returns false on OOM. */
bool im_list_view_model_init(im_list_view_model *vm, im_allocator alloc, im_data_list *source);

/* Destroy view model and detach from source (defers freeing while dispatch_depth > 0). */
void im_list_view_model_destroy(im_list_view_model *vm);

/* Set or clear the live filter predicate and rebuild the projection. */
bool im_list_view_model_set_filter(im_list_view_model *vm, im_list_filter_fn fn, IM_CONTEXT void *ctx);

/* Set or clear the live sort comparator and rebuild the projection. */
bool im_list_view_model_set_compare(im_list_view_model *vm, im_list_compare_fn fn, IM_CONTEXT void *ctx);

/* Set or clear live grouping key and group comparator and rebuild the projection. */
bool im_list_view_model_set_grouping(im_list_view_model *vm,
                                     im_list_group_key_fn key_fn, IM_CONTEXT void *key_ctx,
                                     im_list_group_compare_fn cmp_fn, IM_CONTEXT void *cmp_ctx);

/* Rebuild projection from source cleanly (clears needs_rebuild on success). */
bool im_list_view_model_rebuild(im_list_view_model *vm);

/* Return true when an earlier observer allocation failed and rebuild is required. */
bool im_list_view_model_needs_rebuild(const im_list_view_model *vm);

/* Return the number of projected items in vm. */
uint32_t im_list_view_model_count(const im_list_view_model *vm);

/* Copy the projected entry at view_index into out_entry. */
bool im_list_view_model_get(const im_list_view_model *vm, uint32_t view_index, im_list_view_entry *out_entry);

/* Return the item pointer at view_index (or NULL if out of range). */
IM_CONTEXT void *im_list_view_model_item_at(const im_list_view_model *vm, uint32_t view_index);

/* Return the stable item ID at view_index (or 0 if out of range). */
im_list_item_id im_list_view_model_id_at(const im_list_view_model *vm, uint32_t view_index);

/* Find the current view index of stable item ID id (or UINT32_MAX if absent). */
uint32_t im_list_view_model_find_id(const im_list_view_model *vm, im_list_item_id id);

/* Return the number of non-empty groups currently in vm. */
uint32_t im_list_view_model_group_count(const im_list_view_model *vm);

/* Copy group metadata at group_index into out_group. */
bool im_list_view_model_group_get(const im_list_view_model *vm, uint32_t group_index, im_list_group *out_group);

/* Subscribe a view-model change listener (returns non-zero listener ID, or 0 on OOM/invalid). */
uint32_t im_list_view_model_add_listener(im_list_view_model *vm, im_list_view_listener_fn fn, IM_CONTEXT void *ctx);

/* Unsubscribe a previously added view-model listener by ID. */
bool im_list_view_model_remove_listener(im_list_view_model *vm, uint32_t listener_id);

#ifdef __cplusplus
}
#endif
