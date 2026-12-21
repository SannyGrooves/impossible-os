/* Portable observable data list with stable 64-bit item IDs and incremental loading. */
#include "list.h"

static uint64_t g_list_req_gen = 1u;

static uint64_t list_next_req_gen(void) {
    uint64_t g = ++g_list_req_gen;
    if (g == 0u) g = ++g_list_req_gen;
    return g;
}

static void list_zero(void *dst, size_t n) {
    uint8_t *p = (uint8_t *)dst;
    for (size_t i = 0; i < n; i++) p[i] = 0u;
}

static void list_copy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0; i < n; i++) d[i] = s[i];
}

static bool list_ensure_cap(im_data_list *list, uint32_t min_cap) {
    if (min_cap <= list->cap) return true;
    if (!list->alloc.alloc) return false;
    uint32_t new_cap = list->cap ? list->cap : 8u;
    while (new_cap < min_cap) {
        if (new_cap > UINT32_MAX / 2u) {
            new_cap = min_cap;
            break;
        }
        new_cap *= 2u;
    }
    if ((size_t)new_cap > SIZE_MAX / sizeof(im_list_entry)) return false;
    im_list_entry *next =
        (im_list_entry *)list->alloc.alloc(list->alloc.ctx, (size_t)new_cap * sizeof(im_list_entry));
    if (!next) return false;
    if (list->entries) {
        list_copy(next, list->entries, (size_t)list->count * sizeof(im_list_entry));
        if (list->alloc.free) list->alloc.free(list->alloc.ctx, list->entries, (size_t)list->cap * sizeof(im_list_entry));
    }
    list->entries = next;
    list->cap = new_cap;
    return true;
}

static void list_compact_listeners(im_data_list *list) {
    if (!list || list->dispatch_depth > 0u) return;
    uint32_t w = 0u;
    for (uint32_t i = 0u; i < list->listener_count; i++) {
        if (list->listeners[i].active) {
            list->listeners[i].added_during_dispatch = false;
            if (w != i) list->listeners[w] = list->listeners[i];
            w++;
        }
    }
    list->listener_count = w;
}

static void list_free_storage(im_data_list *list) {
    if (list->item_cleanup_fn) {
        for (uint32_t i = 0u; i < list->count; i++) {
            list->item_cleanup_fn(list->entries[i].item, list->item_cleanup_ctx);
        }
    }
    if (list->entries && list->alloc.free) {
        list->alloc.free(list->alloc.ctx, list->entries, (size_t)list->cap * sizeof(im_list_entry));
    }
    if (list->listeners && list->alloc.free) {
        list->alloc.free(list->alloc.ctx, list->listeners, (size_t)list->listener_cap * sizeof(im_list_listener_slot));
    }
    uint64_t kept_gen = list_next_req_gen();
    list_zero(list, sizeof(*list));
    list->request_generation = kept_gen;
}

static void list_notify(im_data_list *list, const im_list_change *change);

static void list_finish_dispatch(im_data_list *list) {
    if (!list || list->dispatch_depth > 0u) return;
    if (list->destroy_pending) {
        if (!list->destroyed_notified) {
            list->destroyed_notified = true;
            im_list_change ch;
            list_zero(&ch, sizeof(ch));
            ch.action = IM_LIST_DESTROYED;
            list_notify(list, &ch);
            return;
        }
        list_free_storage(list);
    } else {
        list_compact_listeners(list);
    }
}

static void list_notify(im_data_list *list, const im_list_change *change) {
    if (!list || !change) return;
    list->dispatch_depth++;
    uint32_t limit = list->listener_count;
    for (uint32_t i = 0u; i < limit; i++) {
        if (i >= list->listener_count) break;
        if (list->destroy_pending && change->action != IM_LIST_DESTROYED) break;
        im_list_listener_slot *s = &list->listeners[i];
        if (s->active && !s->added_during_dispatch && s->fn) {
            im_list_listener_fn fn = s->fn;
            void *ctx = s->ctx;
            fn(list, change, ctx);
        }
    }
    list->dispatch_depth--;
    list_finish_dispatch(list);
}

void im_list_init(im_data_list *list, im_allocator alloc) {
    if (!list) return;
    list_zero(list, sizeof(*list));
    list->alloc = alloc;
    list->next_item_id = 1u;
    list->next_listener_id = 1u;
    list->request_generation = list_next_req_gen();
}

void im_list_destroy(im_data_list *list) {
    if (!list) return;
    if (list->destroy_pending) return;
    list->request_generation = list_next_req_gen();
    list->load_in_flight = false;
    list->has_more = false;
    list->destroy_pending = true;
    if (list->dispatch_depth > 0u) {
        return;
    }
    list_finish_dispatch(list);
}

uint32_t im_list_count(const im_data_list *list) {
    return list ? list->count : 0u;
}

bool im_list_get(const im_data_list *list, uint32_t index, im_list_entry *out_entry) {
    if (!list || index >= list->count || !out_entry) return false;
    *out_entry = list->entries[index];
    return true;
}

void *im_list_item_at(const im_data_list *list, uint32_t index) {
    if (!list || index >= list->count) return NULL;
    return list->entries[index].item;
}

im_list_item_id im_list_id_at(const im_data_list *list, uint32_t index) {
    if (!list || index >= list->count) return 0u;
    return list->entries[index].id;
}

uint32_t im_list_find_id(const im_data_list *list, im_list_item_id id) {
    if (!list || id == 0u) return UINT32_MAX;
    for (uint32_t i = 0u; i < list->count; i++) {
        if (list->entries[i].id == id) return i;
    }
    return UINT32_MAX;
}

bool im_list_insert(im_data_list *list, uint32_t index, void *item, im_list_item_id *out_id) {
    if (!list || list->destroy_pending || list->dispatch_depth > 0u) return false;
    if (index > list->count || list->count == UINT32_MAX) return false;
    if (!list_ensure_cap(list, list->count + 1u)) return false;

    for (uint32_t i = list->count; i > index; i--) {
        list->entries[i] = list->entries[i - 1u];
    }
    im_list_item_id id = list->next_item_id++;
    if (id == 0u) id = list->next_item_id++;
    list->entries[index].id = id;
    list->entries[index].item = item;
    list->count++;
    if (out_id) *out_id = id;

    im_list_change ch;
    list_zero(&ch, sizeof(ch));
    ch.action = IM_LIST_INSERT;
    ch.old_index = UINT32_MAX;
    ch.new_index = index;
    ch.new_id = id;
    ch.new_item = item;
    list_notify(list, &ch);
    return true;
}

bool im_list_append(im_data_list *list, void *item, im_list_item_id *out_id) {
    if (!list) return false;
    return im_list_insert(list, list->count, item, out_id);
}

bool im_list_remove(im_data_list *list, uint32_t index, void **out_removed_item) {
    if (!list || list->destroy_pending || list->dispatch_depth > 0u) return false;
    if (index >= list->count) return false;

    im_list_entry removed = list->entries[index];
    for (uint32_t i = index; i + 1u < list->count; i++) {
        list->entries[i] = list->entries[i + 1u];
    }
    list->count--;
    if (out_removed_item) *out_removed_item = removed.item;

    im_list_change ch;
    list_zero(&ch, sizeof(ch));
    ch.action = IM_LIST_REMOVE;
    ch.old_index = index;
    ch.new_index = UINT32_MAX;
    ch.old_id = removed.id;
    ch.old_item = removed.item;
    list_notify(list, &ch);
    return true;
}

bool im_list_move(im_data_list *list, uint32_t from_index, uint32_t to_index) {
    if (!list || list->destroy_pending || list->dispatch_depth > 0u) return false;
    if (from_index >= list->count || to_index >= list->count) return false;
    if (from_index == to_index) return true; /* no-op emits zero events */

    im_list_entry moved = list->entries[from_index];
    if (from_index < to_index) {
        for (uint32_t i = from_index; i < to_index; i++) {
            list->entries[i] = list->entries[i + 1u];
        }
    } else {
        for (uint32_t i = from_index; i > to_index; i--) {
            list->entries[i] = list->entries[i - 1u];
        }
    }
    list->entries[to_index] = moved;

    im_list_change ch;
    list_zero(&ch, sizeof(ch));
    ch.action = IM_LIST_MOVE;
    ch.old_index = from_index;
    ch.new_index = to_index;
    ch.old_id = moved.id;
    ch.new_id = moved.id;
    ch.old_item = moved.item;
    ch.new_item = moved.item;
    list_notify(list, &ch);
    return true;
}

bool im_list_replace(im_data_list *list, uint32_t index, void *new_item, void **out_old_item, im_list_item_id *out_new_id) {
    if (!list || list->destroy_pending || list->dispatch_depth > 0u) return false;
    if (index >= list->count) return false;

    im_list_entry prev = list->entries[index];
    im_list_item_id new_id = list->next_item_id++;
    if (new_id == 0u) new_id = list->next_item_id++;
    list->entries[index].id = new_id;
    list->entries[index].item = new_item;
    if (out_old_item) *out_old_item = prev.item;
    if (out_new_id) *out_new_id = new_id;

    im_list_change ch;
    list_zero(&ch, sizeof(ch));
    ch.action = IM_LIST_REPLACE;
    ch.old_index = index;
    ch.new_index = index;
    ch.old_id = prev.id;
    ch.new_id = new_id;
    ch.old_item = prev.item;
    ch.new_item = new_item;
    list_notify(list, &ch);
    return true;
}

bool im_list_reset(im_data_list *list, void *const *items, uint32_t count) {
    if (!list || list->destroy_pending || list->dispatch_depth > 0u) return false;
    if (count > 0u && !items) return false;

    /* Allocate new storage first so OOM leaves existing entries untouched. */
    im_list_entry *next = NULL;
    uint32_t next_cap = 0u;
    if (count > 0u) {
        if (!list->alloc.alloc) return false;
        if ((size_t)count > SIZE_MAX / sizeof(im_list_entry)) return false;
        next_cap = count < 8u ? 8u : count;
        if ((size_t)next_cap > SIZE_MAX / sizeof(im_list_entry)) next_cap = count;
        next = (im_list_entry *)list->alloc.alloc(list->alloc.ctx, (size_t)next_cap * sizeof(im_list_entry));
        if (!next) return false;
        for (uint32_t i = 0u; i < count; i++) {
            im_list_item_id id = list->next_item_id++;
            if (id == 0u) id = list->next_item_id++;
            next[i].id = id;
            next[i].item = items[i];
        }
    }

    if (list->item_cleanup_fn) {
        for (uint32_t i = 0u; i < list->count; i++) {
            list->item_cleanup_fn(list->entries[i].item, list->item_cleanup_ctx);
        }
    }
    if (list->entries && list->alloc.free) {
        list->alloc.free(list->alloc.ctx, list->entries, (size_t)list->cap * sizeof(im_list_entry));
    }
    list->entries = next;
    list->count = count;
    list->cap = next_cap;

    /* Invalidate any in-flight incremental load from before the reset. */
    list->request_generation = list_next_req_gen();
    list->load_in_flight = false;

    im_list_change ch;
    list_zero(&ch, sizeof(ch));
    ch.action = IM_LIST_RESET;
    ch.old_index = UINT32_MAX;
    ch.new_index = UINT32_MAX;
    list_notify(list, &ch);
    return true;
}

bool im_list_notify_item_changed(im_data_list *list, uint32_t index) {
    if (!list || list->destroy_pending || list->dispatch_depth > 0u) return false;
    if (index >= list->count) return false;
    im_list_entry e = list->entries[index];
    im_list_change ch;
    list_zero(&ch, sizeof(ch));
    ch.action = IM_LIST_ITEM_CHANGED;
    ch.old_index = index;
    ch.new_index = index;
    ch.old_id = e.id;
    ch.new_id = e.id;
    ch.old_item = e.item;
    ch.new_item = e.item;
    list_notify(list, &ch);
    return true;
}

uint32_t im_list_add_listener(im_data_list *list, im_list_listener_fn fn, void *ctx) {
    if (!list || !fn || list->destroy_pending) return 0u;
    if (list->listener_count == list->listener_cap) {
        if (!list->alloc.alloc || list->listener_cap > UINT32_MAX / 2u) return 0u;
        uint32_t new_cap = list->listener_cap ? (list->listener_cap * 2u) : 4u;
        if ((size_t)new_cap > SIZE_MAX / sizeof(im_list_listener_slot)) return 0u;
        im_list_listener_slot *next =
            (im_list_listener_slot *)list->alloc.alloc(list->alloc.ctx, (size_t)new_cap * sizeof(im_list_listener_slot));
        if (!next) return 0u;
        if (list->listeners) {
            list_copy(next, list->listeners, (size_t)list->listener_count * sizeof(im_list_listener_slot));
            if (list->alloc.free) list->alloc.free(list->alloc.ctx, list->listeners, (size_t)list->listener_cap * sizeof(im_list_listener_slot));
        }
        list->listeners = next;
        list->listener_cap = new_cap;
    }
    uint32_t id = list->next_listener_id++;
    if (id == 0u) id = list->next_listener_id++;
    im_list_listener_slot *s = &list->listeners[list->listener_count++];
    s->fn = fn;
    s->ctx = ctx;
    s->id = id;
    s->active = true;
    s->added_during_dispatch = (list->dispatch_depth > 0u);
    return id;
}

bool im_list_remove_listener(im_data_list *list, uint32_t listener_id) {
    if (!list || listener_id == 0u) return false;
    for (uint32_t i = 0u; i < list->listener_count; i++) {
        if (list->listeners[i].active && list->listeners[i].id == listener_id) {
            list->listeners[i].active = false;
            list_compact_listeners(list);
            return true;
        }
    }
    return false;
}

void im_list_set_incremental_source(im_data_list *list,
                                    im_list_fetch_fn fetch_fn,
                                    void *fetch_ctx,
                                    uint32_t page_size,
                                    uint32_t prefetch_threshold,
                                    bool has_more,
                                    im_list_item_cleanup_fn item_cleanup_fn,
                                    void *item_cleanup_ctx) {
    if (!list) return;
    list->fetch_fn = fetch_fn;
    list->fetch_ctx = fetch_ctx;
    list->page_size = page_size ? page_size : 20u;
    list->prefetch_threshold = prefetch_threshold;
    list->has_more = (fetch_fn != NULL) && has_more;
    list->load_in_flight = false;
    list->request_generation = list_next_req_gen();
    list->item_cleanup_fn = item_cleanup_fn;
    list->item_cleanup_ctx = item_cleanup_ctx;
}

bool im_list_request_more_near_end(im_data_list *list, uint32_t visible_end_index) {
    if (!list || list->destroy_pending || list->dispatch_depth > 0u) return false;
    if (!list->fetch_fn || !list->has_more || list->load_in_flight) return false;

    bool near_end = false;
    if (list->count == 0u) {
        near_end = true;
    } else if (visible_end_index >= list->count) {
        near_end = true;
    } else if (list->count - visible_end_index <= list->prefetch_threshold) {
        near_end = true;
    }
    if (!near_end) return false;

    list->load_in_flight = true;
    uint64_t gen = list_next_req_gen();
    list->request_generation = gen;
    im_list_fetch_fn fn = list->fetch_fn;
    void *ctx = list->fetch_ctx;
    uint32_t psize = list->page_size;
    fn(list, gen, psize, ctx);
    return true;
}

static void list_cleanup_rejected(im_data_list *list, void *const *items, uint32_t item_count) {
    if (!list || !list->item_cleanup_fn || !items) return;
    for (uint32_t i = 0u; i < item_count; i++) {
        list->item_cleanup_fn(items[i], list->item_cleanup_ctx);
    }
}

bool im_list_complete_load(im_data_list *list,
                           uint64_t request_generation,
                           void *const *items,
                           uint32_t item_count,
                           bool has_more) {
    if (!list) return false;
    if (list->destroy_pending || list->dispatch_depth > 0u ||
        !list->load_in_flight || request_generation != list->request_generation ||
        (item_count > 0u && !items)) {
        /* Stale or invalid completion: caller retains ownership of items. */
        return false;
    }
    if (item_count > UINT32_MAX - list->count) {
        list->load_in_flight = false;
        return false;
    }
    if (item_count > 0u && !list_ensure_cap(list, list->count + item_count)) {
        list->load_in_flight = false;
        return false;
    }

    list->load_in_flight = false;
    list->has_more = (item_count == 0u) ? false : has_more;

    /* Hold dispatch_depth across the whole page append loop so re-entrant destroy defers freeing
       until after the loop and remaining unappended items are cleaned up without NULL dereference. */
    list->dispatch_depth++;
    for (uint32_t i = 0u; i < item_count; i++) {
        if (list->destroy_pending) {
            list_cleanup_rejected(list, &items[i], item_count - i);
            break;
        }
        uint32_t idx = list->count;
        im_list_item_id id = list->next_item_id++;
        if (id == 0u) id = list->next_item_id++;
        list->entries[idx].id = id;
        list->entries[idx].item = items[i];
        list->count++;

        im_list_change ch;
        list_zero(&ch, sizeof(ch));
        ch.action = IM_LIST_INSERT;
        ch.old_index = UINT32_MAX;
        ch.new_index = idx;
        ch.new_id = id;
        ch.new_item = items[i];
        list_notify(list, &ch);
    }
    list->dispatch_depth--;
    list_finish_dispatch(list);
    return true;
}

bool im_list_fail_load(im_data_list *list, uint64_t request_generation) {
    if (!list || list->destroy_pending || !list->load_in_flight) return false;
    if (request_generation != list->request_generation) return false;
    list->load_in_flight = false;
    return true;
}

bool im_list_has_more(const im_data_list *list) {
    return list ? list->has_more : false;
}

bool im_list_is_loading(const im_data_list *list) {
    return list ? list->load_in_flight : false;
}

uint64_t im_list_request_generation(const im_data_list *list) {
    return list ? list->request_generation : 0u;
}
