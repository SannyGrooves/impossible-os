/* Portable observable data list with stable 64-bit item IDs and incremental loading. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "engine.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Stable monotonic 64-bit item identity assigned by im_data_list. */
typedef uint64_t im_list_item_id;

/* Delta action emitted by im_data_list and im_list_view_model change notifications. */
typedef enum im_list_change_action {
    IM_LIST_INSERT = 0,
    IM_LIST_REMOVE,
    IM_LIST_MOVE,
    IM_LIST_REPLACE,
    IM_LIST_RESET,
    IM_LIST_ITEM_CHANGED,
    IM_LIST_INVALIDATED,
    IM_LIST_DESTROYED
} im_list_change_action;

/* Exact delta payload describing one list mutation. */
typedef struct im_list_change {
    im_list_change_action action;
    uint32_t old_index;
    uint32_t new_index;
    im_list_item_id old_id;
    im_list_item_id new_id;
    IM_CONTEXT void *old_item;
    IM_CONTEXT void *new_item;
} im_list_change;

/* One stored list slot pairing a stable ID with a caller item pointer. */
typedef struct im_list_entry {
    im_list_item_id id;
    IM_CONTEXT void *item;
} im_list_entry;

/* Optional cleanup callback for caller-owned items on reset, destroy, or stale-load rejection. */
typedef void (*im_list_item_cleanup_fn)(IM_CONTEXT void *item, IM_CONTEXT void *ctx);

/* Portable observable data list with incremental loading support. */
typedef struct im_data_list {
    im_allocator alloc;
    im_list_entry *entries;
    uint32_t count;
    uint32_t cap;
    im_list_item_id next_item_id;

    struct im_list_listener_slot *listeners;
    uint32_t listener_count;
    uint32_t listener_cap;
    uint32_t next_listener_id;
    uint32_t dispatch_depth;
    bool destroy_pending;
    bool destroyed_notified;

    /* Incremental loading state. */
    void (*fetch_fn)(struct im_data_list *list, uint64_t request_generation, uint32_t page_size, IM_CONTEXT void *ctx);
    IM_CONTEXT void *fetch_ctx;
    im_list_item_cleanup_fn item_cleanup_fn;
    IM_CONTEXT void *item_cleanup_ctx;
    uint32_t page_size;
    uint32_t prefetch_threshold;
    uint64_t request_generation;
    bool has_more;
    bool load_in_flight;
} im_data_list;

/* Listener notified on every list mutation. */
typedef void (*im_list_listener_fn)(im_data_list *list, const im_list_change *change, IM_CONTEXT void *ctx);

/* Incremental page-fetch callback invoked when scrolling near the end. */
typedef void (*im_list_fetch_fn)(im_data_list *list, uint64_t request_generation, uint32_t page_size, IM_CONTEXT void *ctx);

/* Internal tombstone-safe listener slot stored on im_data_list. */
typedef struct im_list_listener_slot {
    im_list_listener_fn fn;
    IM_CONTEXT void *ctx;
    uint32_t id;
    bool active;
    bool added_during_dispatch;
} im_list_listener_slot;

/* Initialize an empty observable list with allocator alloc. */
void im_list_init(im_data_list *list, im_allocator alloc);

/* Destroy list, notifying listeners with IM_LIST_DESTROYED and cleaning up items if cleanup_fn is set.
   Defers freeing while dispatch_depth > 0. */
void im_list_destroy(im_data_list *list);

/* Return the number of items currently stored in list. */
uint32_t im_list_count(const im_data_list *list);

/* Copy the entry (id and item pointer) at index into out_entry. */
bool im_list_get(const im_data_list *list, uint32_t index, im_list_entry *out_entry);

/* Return the caller item pointer at index (or NULL if out of range). */
IM_CONTEXT void *im_list_item_at(const im_data_list *list, uint32_t index);

/* Return the stable 64-bit item ID at index (or 0 if out of range). */
im_list_item_id im_list_id_at(const im_data_list *list, uint32_t index);

/* Find the current index of stable item ID id (or UINT32_MAX if absent). */
uint32_t im_list_find_id(const im_data_list *list, im_list_item_id id);

/* Insert item at index (0..count) transactionally, returning its assigned stable ID. */
bool im_list_insert(im_data_list *list, uint32_t index, IM_CONTEXT void *item, im_list_item_id *out_id);

/* Append item at the end of list transactionally, returning its assigned stable ID. */
bool im_list_append(im_data_list *list, IM_CONTEXT void *item, im_list_item_id *out_id);

/* Remove the item at index and optionally store its pointer in out_removed_item. */
bool im_list_remove(im_data_list *list, uint32_t index, IM_CONTEXT void **out_removed_item);

/* Move the item at from_index to to_index while keeping its stable item ID. */
bool im_list_move(im_data_list *list, uint32_t from_index, uint32_t to_index);

/* Replace the item at index with new_item, assigning a fresh stable item ID. */
bool im_list_replace(im_data_list *list, uint32_t index, IM_CONTEXT void *new_item, IM_CONTEXT void **out_old_item, im_list_item_id *out_new_id);

/* Replace all list contents transactionally and emit IM_LIST_RESET. */
bool im_list_reset(im_data_list *list, IM_CONTEXT void *const *items, uint32_t count);

/* Notify listeners that the item at index changed in-place (keeps stable item ID). */
bool im_list_notify_item_changed(im_data_list *list, uint32_t index);

/* Subscribe a change listener (returns non-zero listener ID, or 0 on OOM/invalid). */
uint32_t im_list_add_listener(im_data_list *list, im_list_listener_fn fn, IM_CONTEXT void *ctx);

/* Unsubscribe a previously added change listener by ID. */
bool im_list_remove_listener(im_data_list *list, uint32_t listener_id);

/* Configure incremental loading source and optional item cleanup callback.
   Replacing the source bumps request_generation so any earlier in-flight page is ignored. */
void im_list_set_incremental_source(im_data_list *list,
                                    im_list_fetch_fn fetch_fn,
                                    IM_CONTEXT void *fetch_ctx,
                                    uint32_t page_size,
                                    uint32_t prefetch_threshold,
                                    bool has_more,
                                    im_list_item_cleanup_fn item_cleanup_fn,
                                    IM_CONTEXT void *item_cleanup_ctx);

/* Request another page if visible_end_index is within prefetch_threshold of the end, has_more is true,
   and no request is currently in flight. Returns true if fetch_fn was invoked. */
bool im_list_request_more_near_end(im_data_list *list, uint32_t visible_end_index);

/* Complete an in-flight incremental load for request_generation.
   Returns false (leaving item ownership with the caller so a replaced provider's cleanup
   callback is never invoked on stale rows) if request_generation is stale, no load is in
   flight, list is destroying, or allocation fails. */
bool im_list_complete_load(im_data_list *list,
                           uint64_t request_generation,
                           IM_CONTEXT void *const *items,
                           uint32_t item_count,
                           bool has_more);

/* Mark an in-flight incremental load failed so a later near-end scroll can retry. */
bool im_list_fail_load(im_data_list *list, uint64_t request_generation);

/* Return true when the incremental source reports more pages available. */
bool im_list_has_more(const im_data_list *list);

/* Return true while an incremental page fetch is currently in flight. */
bool im_list_is_loading(const im_data_list *list);

/* Return the current monotonic incremental-load request generation. */
uint64_t im_list_request_generation(const im_data_list *list);

#ifdef __cplusplus
}
#endif
