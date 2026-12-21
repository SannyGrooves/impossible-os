/* Portable identity-preserving selection model over an im_data_list or im_list_view_model. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "list.h"
#include "list_view_model.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Selection mode matching WinUI ListViewSelectionMode. */
typedef enum im_selection_mode {
    IM_SELECT_NONE = 0,
    IM_SELECT_SINGLE,
    IM_SELECT_MULTIPLE,
    IM_SELECT_EXTENDED
} im_selection_mode;

/* Bitmask of selection model fields changed in a listener notification. */
typedef enum im_selection_change_flags {
    IM_SEL_CHANGED_SELECTION = 1u << 0,
    IM_SEL_CHANGED_CURRENT   = 1u << 1,
    IM_SEL_CHANGED_MODE      = 1u << 2,
    IM_SEL_CHANGED_DESTROYED = 1u << 3
} im_selection_change_flags;

/* Identity-preserving selection model bound to an im_data_list or im_list_view_model. */
typedef struct im_selection_model {
    im_allocator alloc;
    im_data_list *source_list;
    im_list_view_model *source_view;
    uint32_t source_listener_id;

    im_selection_mode mode;
    im_list_item_id *selected_ids;
    uint32_t selected_count;
    uint32_t selected_cap;
    im_list_item_id current_id;
    im_list_item_id anchor_id;

    struct im_selection_listener_slot *listeners;
    uint32_t listener_count;
    uint32_t listener_cap;
    uint32_t next_listener_id;
    uint32_t dispatch_depth;
    bool destroy_pending;
    bool destroyed_notified;
    bool needs_rebuild;
} im_selection_model;

/* Listener notified when selected items, current item, or selection mode changes. */
typedef void (*im_selection_listener_fn)(im_selection_model *sm,
                                         uint32_t changed_flags,
                                         IM_CONTEXT void *ctx);

/* Internal tombstone-safe listener slot stored on im_selection_model. */
typedef struct im_selection_listener_slot {
    im_selection_listener_fn fn;
    IM_CONTEXT void *ctx;
    uint32_t id;
    bool active;
    bool added_during_dispatch;
} im_selection_listener_slot;

/* Initialize a selection model bound to an im_data_list. Returns false on OOM. */
bool im_selection_model_init_list(im_selection_model *sm, im_allocator alloc, im_data_list *list, im_selection_mode mode);

/* Initialize a selection model bound to an im_list_view_model. Returns false on OOM. */
bool im_selection_model_init_view(im_selection_model *sm, im_allocator alloc, im_list_view_model *vm, im_selection_mode mode);

/* Destroy selection model and detach from its source (defers freeing while dispatch_depth > 0). */
void im_selection_model_destroy(im_selection_model *sm);

/* Change selection mode (enforcing mode constraints: None clears all, Single keeps current or first selected). */
void im_selection_set_mode(im_selection_model *sm, im_selection_mode mode);

/* Return the active selection mode of sm. */
im_selection_mode im_selection_get_mode(const im_selection_model *sm);

/* Replace selection with the single item at index (and set current and anchor). */
bool im_selection_select(im_selection_model *sm, uint32_t index);

/* Add the item at index to the current selection without clearing others. */
bool im_selection_add(im_selection_model *sm, uint32_t index);

/* Remove the item at index from the current selection. */
bool im_selection_deselect(im_selection_model *sm, uint32_t index);

/* Toggle selection state of the item at index. */
bool im_selection_toggle(im_selection_model *sm, uint32_t index);

/* Select all items between from_index and to_index inclusive (transactional on OOM). */
bool im_selection_select_range(im_selection_model *sm, uint32_t from_index, uint32_t to_index, bool keep_existing);

/* Select all items in the bound source when mode allows multiple selection. */
bool im_selection_select_all(im_selection_model *sm);

/* Clear all selected items. */
void im_selection_clear(im_selection_model *sm);

/* Set current/focus item by index (UINT32_MAX clears current). */
bool im_selection_set_current(im_selection_model *sm, uint32_t index);

/* Reconcile selected IDs, current_id, and anchor_id against the bound source; clears needs_rebuild. */
bool im_selection_model_rebuild(im_selection_model *sm);

/* Return true when the selection model needs reconciliation after an observer allocation failure. */
bool im_selection_model_needs_rebuild(const im_selection_model *sm);

/* Return the number of currently selected items. */
uint32_t im_selection_count(const im_selection_model *sm);

/* Return true if stable item ID id is currently selected. */
bool im_selection_is_selected_id(const im_selection_model *sm, im_list_item_id id);

/* Return true if the item at current source/view index is selected. */
bool im_selection_is_selected_index(const im_selection_model *sm, uint32_t index);

/* Return the stable item ID at position sel_pos in the selected set (or 0 if out of range). */
im_list_item_id im_selection_selected_id_at(const im_selection_model *sm, uint32_t sel_pos);

/* Return the stable item ID of the current item (or 0 if none). */
im_list_item_id im_selection_current_id(const im_selection_model *sm);

/* Return the current source/view index of the current item (or UINT32_MAX if none). */
uint32_t im_selection_current_index(const im_selection_model *sm);

/* Return the stable item ID of the range-selection anchor (or 0 if none). */
im_list_item_id im_selection_anchor_id(const im_selection_model *sm);

/* Return the current source/view index of the range-selection anchor (or UINT32_MAX if none). */
uint32_t im_selection_anchor_index(const im_selection_model *sm);

/* Subscribe a selection change listener (returns non-zero listener ID, or 0 on OOM/invalid). */
uint32_t im_selection_add_listener(im_selection_model *sm, im_selection_listener_fn fn, IM_CONTEXT void *ctx);

/* Unsubscribe a previously added selection listener by ID. */
bool im_selection_remove_listener(im_selection_model *sm, uint32_t listener_id);

#ifdef __cplusplus
}
#endif
