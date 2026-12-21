/* Portable live sorted, filtered, and grouped projection over an im_data_list. */
#include "list_view_model.h"

static void vm_zero(void *dst, size_t n) {
    uint8_t *p = (uint8_t *)dst;
    for (size_t i = 0; i < n; i++) p[i] = 0u;
}

static void vm_copy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0; i < n; i++) d[i] = s[i];
}

static int vm_compare_group_keys(const im_list_view_model *vm, uint64_t a, uint64_t b) {
    if (a == b) return 0;
    if (vm->group_compare_fn) {
        return vm->group_compare_fn(a, b, vm->group_compare_ctx);
    }
    return (a < b) ? -1 : 1;
}

static int vm_compare_entries(const im_list_view_model *vm,
                              const im_list_view_entry *a,
                              const im_list_view_entry *b) {
    if (vm->group_key_fn) {
        int gc = vm_compare_group_keys(vm, a->group_key, b->group_key);
        if (gc != 0) return gc;
    }
    if (vm->compare_fn) {
        int ic = vm->compare_fn(a->item, b->item, vm->compare_ctx);
        if (ic != 0) return ic;
    }
    if (a->source_index < b->source_index) return -1;
    if (a->source_index > b->source_index) return 1;
    return 0;
}

static void vm_compact_listeners(im_list_view_model *vm) {
    if (!vm || vm->dispatch_depth > 0u) return;
    uint32_t w = 0u;
    for (uint32_t i = 0u; i < vm->listener_count; i++) {
        if (vm->listeners[i].active) {
            vm->listeners[i].added_during_dispatch = false;
            if (w != i) vm->listeners[w] = vm->listeners[i];
            w++;
        }
    }
    vm->listener_count = w;
}

static void vm_free_storage(im_list_view_model *vm) {
    if (vm->entries && vm->alloc.free) vm->alloc.free(vm->alloc.ctx, vm->entries, (size_t)vm->cap * sizeof(im_list_view_entry));
    if (vm->groups && vm->alloc.free) vm->alloc.free(vm->alloc.ctx, vm->groups, (size_t)vm->group_cap * sizeof(im_list_group));
    if (vm->listeners && vm->alloc.free) vm->alloc.free(vm->alloc.ctx, vm->listeners, (size_t)vm->listener_cap * sizeof(im_list_view_listener_slot));
    vm_zero(vm, sizeof(*vm));
}

static void vm_notify(im_list_view_model *vm, const im_list_change *change);

static void vm_finish_dispatch(im_list_view_model *vm) {
    if (!vm || vm->dispatch_depth > 0u) return;
    if (vm->destroy_pending) {
        if (!vm->destroyed_notified) {
            vm->destroyed_notified = true;
            im_list_change ch;
            vm_zero(&ch, sizeof(ch));
            ch.action = IM_LIST_DESTROYED;
            vm_notify(vm, &ch);
            return;
        }
        vm_free_storage(vm);
    } else {
        vm_compact_listeners(vm);
    }
}

static void vm_mark_dirty(im_list_view_model *vm) {
    if (!vm || vm->destroy_pending) return;
    if (!vm->needs_rebuild) {
        vm->needs_rebuild = true;
        im_list_change ch;
        vm_zero(&ch, sizeof(ch));
        ch.action = IM_LIST_INVALIDATED;
        ch.old_index = UINT32_MAX;
        ch.new_index = UINT32_MAX;
        vm_notify(vm, &ch);
    }
}

static void vm_notify(im_list_view_model *vm, const im_list_change *change) {
    if (!vm || !change) return;
    vm->dispatch_depth++;
    uint32_t limit = vm->listener_count;
    for (uint32_t i = 0u; i < limit; i++) {
        if (i >= vm->listener_count) break;
        if (vm->destroy_pending && change->action != IM_LIST_DESTROYED) break;
        im_list_view_listener_slot *s = &vm->listeners[i];
        if (s->active && !s->added_during_dispatch && s->fn) {
            im_list_view_listener_fn fn = s->fn;
            void *ctx = s->ctx;
            fn(vm, change, ctx);
        }
    }
    vm->dispatch_depth--;
    vm_finish_dispatch(vm);
}

static bool vm_ensure_entry_cap(im_list_view_model *vm, uint32_t min_cap) {
    if (min_cap <= vm->cap) return true;
    if (!vm->alloc.alloc) return false;
    uint32_t new_cap = vm->cap ? vm->cap : 8u;
    while (new_cap < min_cap) {
        if (new_cap > UINT32_MAX / 2u) {
            new_cap = min_cap;
            break;
        }
        new_cap *= 2u;
    }
    if ((size_t)new_cap > SIZE_MAX / sizeof(im_list_view_entry)) return false;
    im_list_view_entry *next =
        (im_list_view_entry *)vm->alloc.alloc(vm->alloc.ctx, (size_t)new_cap * sizeof(im_list_view_entry));
    if (!next) return false;
    if (vm->entries) {
        vm_copy(next, vm->entries, (size_t)vm->count * sizeof(im_list_view_entry));
        if (vm->alloc.free) vm->alloc.free(vm->alloc.ctx, vm->entries, (size_t)vm->cap * sizeof(im_list_view_entry));
    }
    vm->entries = next;
    vm->cap = new_cap;
    return true;
}

static bool vm_rebuild_groups_from_entries(im_list_view_model *vm,
                                           const im_list_view_entry *entries,
                                           uint32_t count,
                                           im_list_group **out_groups,
                                           uint32_t *out_count,
                                           uint32_t *out_cap) {
    if (!vm->group_key_fn || count == 0u) {
        *out_groups = NULL;
        *out_count = 0u;
        *out_cap = 0u;
        return true;
    }
    uint32_t gcount = 1u;
    for (uint32_t i = 1u; i < count; i++) {
        if (entries[i].group_key != entries[i - 1u].group_key) gcount++;
    }
    if (!vm->alloc.alloc || (size_t)gcount > SIZE_MAX / sizeof(im_list_group)) return false;
    im_list_group *groups =
        (im_list_group *)vm->alloc.alloc(vm->alloc.ctx, (size_t)gcount * sizeof(im_list_group));
    if (!groups) return false;

    uint32_t gi = 0u;
    groups[0].key = entries[0].group_key;
    groups[0].start_index = 0u;
    groups[0].count = 1u;
    for (uint32_t i = 1u; i < count; i++) {
        if (entries[i].group_key == groups[gi].key) {
            groups[gi].count++;
        } else {
            gi++;
            groups[gi].key = entries[i].group_key;
            groups[gi].start_index = i;
            groups[gi].count = 1u;
        }
    }
    *out_groups = groups;
    *out_count = gcount;
    *out_cap = gcount;
    return true;
}

static bool vm_sync_groups(im_list_view_model *vm) {
    im_list_group *next_groups = NULL;
    uint32_t next_gcount = 0u;
    uint32_t next_gcap = 0u;
    if (!vm_rebuild_groups_from_entries(vm, vm->entries, vm->count, &next_groups, &next_gcount, &next_gcap)) {
        vm_mark_dirty(vm);
        return false;
    }
    if (vm->groups && vm->alloc.free) {
        vm->alloc.free(vm->alloc.ctx, vm->groups, (size_t)vm->group_cap * sizeof(im_list_group));
    }
    vm->groups = next_groups;
    vm->group_count = next_gcount;
    vm->group_cap = next_gcap;
    return true;
}

/* Bottom-up iterative merge sort (portable, O(N log N), stable, uses tmp buffer). */
static void vm_merge_sort(const im_list_view_model *vm,
                          im_list_view_entry *arr,
                          im_list_view_entry *tmp,
                          uint32_t n) {
    for (uint32_t width = 1u; width < n; width *= 2u) {
        for (uint32_t left = 0u; left < n; left += 2u * width) {
            uint32_t mid = (left + width < n) ? (left + width) : n;
            uint32_t right = (left + 2u * width < n) ? (left + 2u * width) : n;
            uint32_t i = left, j = mid, k = left;
            while (i < mid && j < right) {
                if (vm_compare_entries(vm, &arr[i], &arr[j]) <= 0) {
                    tmp[k++] = arr[i++];
                } else {
                    tmp[k++] = arr[j++];
                }
            }
            while (i < mid) tmp[k++] = arr[i++];
            while (j < right) tmp[k++] = arr[j++];
            for (uint32_t m = left; m < right; m++) arr[m] = tmp[m];
        }
    }
}

static uint32_t vm_lower_bound(const im_list_view_model *vm, const im_list_view_entry *cand) {
    uint32_t lo = 0u, hi = vm->count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if (vm_compare_entries(vm, &vm->entries[mid], cand) < 0) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }
    return lo;
}

static uint32_t vm_find_id_index(const im_list_view_model *vm, im_list_item_id id) {
    for (uint32_t i = 0u; i < vm->count; i++) {
        if (vm->entries[i].id == id) return i;
    }
    return UINT32_MAX;
}

static void vm_insert_entry_at(im_list_view_model *vm, uint32_t pos, const im_list_view_entry *e) {
    for (uint32_t i = vm->count; i > pos; i--) {
        vm->entries[i] = vm->entries[i - 1u];
    }
    vm->entries[pos] = *e;
    vm->count++;
}

static void vm_remove_entry_at(im_list_view_model *vm, uint32_t pos) {
    for (uint32_t i = pos; i + 1u < vm->count; i++) {
        vm->entries[i] = vm->entries[i + 1u];
    }
    vm->count--;
}

static void vm_reposition_entry(im_list_view_model *vm, uint32_t cur_pos) {
    im_list_view_entry e = vm->entries[cur_pos];
    /* Temporarily remove to compute exact sorted target index without self-comparison. */
    vm_remove_entry_at(vm, cur_pos);
    uint32_t target = vm_lower_bound(vm, &e);
    vm_insert_entry_at(vm, target, &e);
    if (!vm_sync_groups(vm)) return;
    if (target != cur_pos) {
        im_list_change ch;
        vm_zero(&ch, sizeof(ch));
        ch.action = IM_LIST_MOVE;
        ch.old_index = cur_pos;
        ch.new_index = target;
        ch.old_id = e.id;
        ch.new_id = e.id;
        ch.old_item = e.item;
        ch.new_item = e.item;
        vm_notify(vm, &ch);
    }
}

static void vm_on_source_change(im_data_list *list, const im_list_change *change, void *ctx) {
    im_list_view_model *vm = (im_list_view_model *)ctx;
    if (!vm || !change || vm->destroy_pending) return;

    if (change->action == IM_LIST_DESTROYED) {
        vm->source = NULL;
        vm->source_listener_id = 0u;
        vm->count = 0u;
        vm->group_count = 0u;
        vm->needs_rebuild = false;
        im_list_change reset;
        vm_zero(&reset, sizeof(reset));
        reset.action = IM_LIST_RESET;
        reset.old_index = UINT32_MAX;
        reset.new_index = UINT32_MAX;
        vm_notify(vm, &reset);
        return;
    }

    if (vm->needs_rebuild) {
        /* Stay marked dirty until caller explicitly calls im_list_view_model_rebuild. */
        return;
    }

    switch (change->action) {
        case IM_LIST_INSERT: {
            /* Shift cached source_index for existing entries >= new_index. */
            for (uint32_t i = 0u; i < vm->count; i++) {
                if (vm->entries[i].source_index >= change->new_index) {
                    vm->entries[i].source_index++;
                }
            }
            if (vm->filter_fn && !vm->filter_fn(change->new_item, vm->filter_ctx)) {
                return;
            }
            if (!vm_ensure_entry_cap(vm, vm->count + 1u)) {
                vm_mark_dirty(vm);
                return;
            }
            im_list_view_entry e;
            e.id = change->new_id;
            e.item = change->new_item;
            e.source_index = change->new_index;
            e.group_key = vm->group_key_fn ? vm->group_key_fn(change->new_item, vm->group_key_ctx) : 0u;
            uint32_t pos = vm_lower_bound(vm, &e);
            vm_insert_entry_at(vm, pos, &e);
            if (!vm_sync_groups(vm)) return;

            im_list_change out = *change;
            out.old_index = UINT32_MAX;
            out.new_index = pos;
            vm_notify(vm, &out);
            break;
        }
        case IM_LIST_REMOVE: {
            uint32_t pos = vm_find_id_index(vm, change->old_id);
            for (uint32_t i = 0u; i < vm->count; i++) {
                if (vm->entries[i].source_index > change->old_index) {
                    vm->entries[i].source_index--;
                }
            }
            if (pos == UINT32_MAX) return;
            vm_remove_entry_at(vm, pos);
            if (!vm_sync_groups(vm)) return;

            im_list_change out = *change;
            out.old_index = pos;
            out.new_index = UINT32_MAX;
            vm_notify(vm, &out);
            break;
        }
        case IM_LIST_MOVE: {
            /* Update source_index on all shifted items so stable tie-breaking stays exact. */
            uint32_t from = change->old_index;
            uint32_t to = change->new_index;
            uint32_t moved_vpos = UINT32_MAX;
            for (uint32_t i = 0u; i < vm->count; i++) {
                uint32_t si = vm->entries[i].source_index;
                if (vm->entries[i].id == change->old_id) {
                    vm->entries[i].source_index = to;
                    moved_vpos = i;
                } else if (from < to && si > from && si <= to) {
                    vm->entries[i].source_index = si - 1u;
                } else if (to < from && si >= to && si < from) {
                    vm->entries[i].source_index = si + 1u;
                }
            }
            if (moved_vpos != UINT32_MAX) {
                vm_reposition_entry(vm, moved_vpos);
            }
            break;
        }
        case IM_LIST_REPLACE: {
            uint32_t old_vpos = vm_find_id_index(vm, change->old_id);
            bool passes = !vm->filter_fn || vm->filter_fn(change->new_item, vm->filter_ctx);
            if (old_vpos == UINT32_MAX && !passes) {
                return;
            }
            if (old_vpos != UINT32_MAX && !passes) {
                vm_remove_entry_at(vm, old_vpos);
                if (!vm_sync_groups(vm)) return;
                im_list_change out;
                vm_zero(&out, sizeof(out));
                out.action = IM_LIST_REMOVE;
                out.old_index = old_vpos;
                out.new_index = UINT32_MAX;
                out.old_id = change->old_id;
                out.old_item = change->old_item;
                vm_notify(vm, &out);
                return;
            }
            if (old_vpos == UINT32_MAX && passes) {
                if (!vm_ensure_entry_cap(vm, vm->count + 1u)) {
                    vm->needs_rebuild = true;
                    return;
                }
                im_list_view_entry e;
                e.id = change->new_id;
                e.item = change->new_item;
                e.source_index = change->new_index;
                e.group_key = vm->group_key_fn ? vm->group_key_fn(change->new_item, vm->group_key_ctx) : 0u;
                uint32_t pos = vm_lower_bound(vm, &e);
                vm_insert_entry_at(vm, pos, &e);
                if (!vm_sync_groups(vm)) return;
                im_list_change out;
                vm_zero(&out, sizeof(out));
                out.action = IM_LIST_INSERT;
                out.old_index = UINT32_MAX;
                out.new_index = pos;
                out.new_id = e.id;
                out.new_item = e.item;
                vm_notify(vm, &out);
                return;
            }
            /* Both old and new pass filter: update entry and reposition if sort/group order changed. */
            im_list_view_entry updated;
            updated.id = change->new_id;
            updated.item = change->new_item;
            updated.source_index = change->new_index;
            updated.group_key = vm->group_key_fn ? vm->group_key_fn(change->new_item, vm->group_key_ctx) : 0u;

            vm_remove_entry_at(vm, old_vpos);
            uint32_t new_vpos = vm_lower_bound(vm, &updated);
            vm_insert_entry_at(vm, new_vpos, &updated);
            if (!vm_sync_groups(vm)) return;

            if (new_vpos == old_vpos) {
                im_list_change out = *change;
                out.old_index = old_vpos;
                out.new_index = new_vpos;
                vm_notify(vm, &out);
            } else {
                /* Emit REMOVE + INSERT so replay consumers see exact identity and position. */
                im_list_change rem;
                vm_zero(&rem, sizeof(rem));
                rem.action = IM_LIST_REMOVE;
                rem.old_index = old_vpos;
                rem.new_index = UINT32_MAX;
                rem.old_id = change->old_id;
                rem.old_item = change->old_item;
                vm_notify(vm, &rem);
                if (vm->destroy_pending) return;

                im_list_change ins;
                vm_zero(&ins, sizeof(ins));
                ins.action = IM_LIST_INSERT;
                ins.old_index = UINT32_MAX;
                ins.new_index = new_vpos;
                ins.new_id = updated.id;
                ins.new_item = updated.item;
                vm_notify(vm, &ins);
            }
            break;
        }
        case IM_LIST_ITEM_CHANGED: {
            uint32_t old_vpos = vm_find_id_index(vm, change->old_id);
            bool passes = !vm->filter_fn || vm->filter_fn(change->new_item, vm->filter_ctx);
            if (old_vpos == UINT32_MAX && !passes) return;
            if (old_vpos != UINT32_MAX && !passes) {
                vm_remove_entry_at(vm, old_vpos);
                if (!vm_sync_groups(vm)) return;
                im_list_change rem;
                vm_zero(&rem, sizeof(rem));
                rem.action = IM_LIST_REMOVE;
                rem.old_index = old_vpos;
                rem.new_index = UINT32_MAX;
                rem.old_id = change->old_id;
                rem.old_item = change->old_item;
                vm_notify(vm, &rem);
                return;
            }
            if (old_vpos == UINT32_MAX && passes) {
                if (!vm_ensure_entry_cap(vm, vm->count + 1u)) {
                    vm->needs_rebuild = true;
                    return;
                }
                im_list_view_entry e;
                e.id = change->new_id;
                e.item = change->new_item;
                e.source_index = change->new_index;
                e.group_key = vm->group_key_fn ? vm->group_key_fn(change->new_item, vm->group_key_ctx) : 0u;
                uint32_t pos = vm_lower_bound(vm, &e);
                vm_insert_entry_at(vm, pos, &e);
                if (!vm_sync_groups(vm)) return;
                im_list_change ins;
                vm_zero(&ins, sizeof(ins));
                ins.action = IM_LIST_INSERT;
                ins.old_index = UINT32_MAX;
                ins.new_index = pos;
                ins.new_id = e.id;
                ins.new_item = e.item;
                vm_notify(vm, &ins);
                return;
            }
            /* Still passes: update group key and reposition if needed. */
            vm->entries[old_vpos].group_key =
                vm->group_key_fn ? vm->group_key_fn(change->new_item, vm->group_key_ctx) : 0u;
            uint32_t before_pos = old_vpos;
            im_list_view_entry e = vm->entries[before_pos];
            vm_remove_entry_at(vm, before_pos);
            uint32_t after_pos = vm_lower_bound(vm, &e);
            vm_insert_entry_at(vm, after_pos, &e);
            if (!vm_sync_groups(vm)) return;
            if (after_pos != before_pos) {
                im_list_change mv;
                vm_zero(&mv, sizeof(mv));
                mv.action = IM_LIST_MOVE;
                mv.old_index = before_pos;
                mv.new_index = after_pos;
                mv.old_id = e.id;
                mv.new_id = e.id;
                mv.old_item = e.item;
                mv.new_item = e.item;
                vm_notify(vm, &mv);
            } else {
                im_list_change upd = *change;
                upd.old_index = after_pos;
                upd.new_index = after_pos;
                vm_notify(vm, &upd);
            }
            break;
        }
        case IM_LIST_RESET: {
            (void)im_list_view_model_rebuild(vm);
            break;
        }
        default:
            (void)list;
            break;
    }
}

bool im_list_view_model_rebuild(im_list_view_model *vm) {
    if (!vm || vm->destroy_pending) return false;

    uint32_t src_count = vm->source ? im_list_count(vm->source) : 0u;
    im_list_view_entry *next_entries = NULL;
    uint32_t next_count = 0u;
    uint32_t next_cap = 0u;

    if (src_count > 0u) {
        if (!vm->alloc.alloc || (size_t)src_count > SIZE_MAX / sizeof(im_list_view_entry)) {
            vm->needs_rebuild = true;
            return false;
        }
        next_cap = src_count < 8u ? 8u : src_count;
        if ((size_t)next_cap > SIZE_MAX / sizeof(im_list_view_entry)) next_cap = src_count;
        next_entries = (im_list_view_entry *)vm->alloc.alloc(vm->alloc.ctx, (size_t)next_cap * sizeof(im_list_view_entry));
        if (!next_entries) {
            vm->needs_rebuild = true;
            return false;
        }
        for (uint32_t i = 0u; i < src_count; i++) {
            im_list_entry se;
            if (!im_list_get(vm->source, i, &se)) continue;
            if (vm->filter_fn && !vm->filter_fn(se.item, vm->filter_ctx)) continue;
            next_entries[next_count].id = se.id;
            next_entries[next_count].item = se.item;
            next_entries[next_count].source_index = i;
            next_entries[next_count].group_key =
                vm->group_key_fn ? vm->group_key_fn(se.item, vm->group_key_ctx) : 0u;
            next_count++;
        }
        if (next_count > 1u && (vm->compare_fn || vm->group_key_fn)) {
            im_list_view_entry *tmp =
                (im_list_view_entry *)vm->alloc.alloc(vm->alloc.ctx, (size_t)next_count * sizeof(im_list_view_entry));
            if (!tmp) {
                if (vm->alloc.free) vm->alloc.free(vm->alloc.ctx, next_entries, (size_t)next_cap * sizeof(im_list_view_entry));
                vm->needs_rebuild = true;
                return false;
            }
            vm_merge_sort(vm, next_entries, tmp, next_count);
            if (vm->alloc.free) vm->alloc.free(vm->alloc.ctx, tmp, (size_t)next_count * sizeof(im_list_view_entry));
        }
    }

    im_list_group *next_groups = NULL;
    uint32_t next_gcount = 0u;
    uint32_t next_gcap = 0u;
    if (!vm_rebuild_groups_from_entries(vm, next_entries, next_count, &next_groups, &next_gcount, &next_gcap)) {
        if (next_entries && vm->alloc.free) vm->alloc.free(vm->alloc.ctx, next_entries, (size_t)next_cap * sizeof(im_list_view_entry));
        vm->needs_rebuild = true;
        return false;
    }

    if (vm->entries && vm->alloc.free) vm->alloc.free(vm->alloc.ctx, vm->entries, (size_t)vm->cap * sizeof(im_list_view_entry));
    if (vm->groups && vm->alloc.free) vm->alloc.free(vm->alloc.ctx, vm->groups, (size_t)vm->group_cap * sizeof(im_list_group));
    vm->entries = next_entries;
    vm->count = next_count;
    vm->cap = next_cap;
    vm->groups = next_groups;
    vm->group_count = next_gcount;
    vm->group_cap = next_gcap;
    vm->needs_rebuild = false;

    im_list_change reset;
    vm_zero(&reset, sizeof(reset));
    reset.action = IM_LIST_RESET;
    reset.old_index = UINT32_MAX;
    reset.new_index = UINT32_MAX;
    vm_notify(vm, &reset);
    return true;
}

bool im_list_view_model_init(im_list_view_model *vm, im_allocator alloc, im_data_list *source) {
    if (!vm) return false;
    vm_zero(vm, sizeof(*vm));
    vm->alloc = alloc;
    vm->source = source;
    vm->next_listener_id = 1u;
    if (source) {
        vm->source_listener_id = im_list_add_listener(source, vm_on_source_change, vm);
        if (vm->source_listener_id == 0u) {
            vm_zero(vm, sizeof(*vm));
            return false;
        }
        if (!im_list_view_model_rebuild(vm)) {
            im_list_remove_listener(source, vm->source_listener_id);
            vm_free_storage(vm);
            return false;
        }
    }
    return true;
}

void im_list_view_model_destroy(im_list_view_model *vm) {
    if (!vm || vm->destroy_pending) return;
    if (vm->source && vm->source_listener_id != 0u) {
        im_list_remove_listener(vm->source, vm->source_listener_id);
        vm->source = NULL;
        vm->source_listener_id = 0u;
    }
    vm->destroy_pending = true;
    if (vm->dispatch_depth > 0u) {
        return;
    }
    vm_finish_dispatch(vm);
}

bool im_list_view_model_set_filter(im_list_view_model *vm, im_list_filter_fn fn, void *ctx) {
    if (!vm || vm->destroy_pending) return false;
    vm->filter_fn = fn;
    vm->filter_ctx = ctx;
    return im_list_view_model_rebuild(vm);
}

bool im_list_view_model_set_compare(im_list_view_model *vm, im_list_compare_fn fn, void *ctx) {
    if (!vm || vm->destroy_pending) return false;
    vm->compare_fn = fn;
    vm->compare_ctx = ctx;
    return im_list_view_model_rebuild(vm);
}

bool im_list_view_model_set_grouping(im_list_view_model *vm,
                                     im_list_group_key_fn key_fn, void *key_ctx,
                                     im_list_group_compare_fn cmp_fn, void *cmp_ctx) {
    if (!vm || vm->destroy_pending) return false;
    vm->group_key_fn = key_fn;
    vm->group_key_ctx = key_ctx;
    vm->group_compare_fn = cmp_fn;
    vm->group_compare_ctx = cmp_ctx;
    return im_list_view_model_rebuild(vm);
}

bool im_list_view_model_needs_rebuild(const im_list_view_model *vm) {
    return vm ? vm->needs_rebuild : false;
}

uint32_t im_list_view_model_count(const im_list_view_model *vm) {
    return vm ? vm->count : 0u;
}

bool im_list_view_model_get(const im_list_view_model *vm, uint32_t view_index, im_list_view_entry *out_entry) {
    if (!vm || view_index >= vm->count || !out_entry) return false;
    *out_entry = vm->entries[view_index];
    return true;
}

void *im_list_view_model_item_at(const im_list_view_model *vm, uint32_t view_index) {
    if (!vm || view_index >= vm->count) return NULL;
    return vm->entries[view_index].item;
}

im_list_item_id im_list_view_model_id_at(const im_list_view_model *vm, uint32_t view_index) {
    if (!vm || view_index >= vm->count) return 0u;
    return vm->entries[view_index].id;
}

uint32_t im_list_view_model_find_id(const im_list_view_model *vm, im_list_item_id id) {
    if (!vm || id == 0u) return UINT32_MAX;
    return vm_find_id_index(vm, id);
}

uint32_t im_list_view_model_group_count(const im_list_view_model *vm) {
    return vm ? vm->group_count : 0u;
}

bool im_list_view_model_group_get(const im_list_view_model *vm, uint32_t group_index, im_list_group *out_group) {
    if (!vm || group_index >= vm->group_count || !out_group) return false;
    *out_group = vm->groups[group_index];
    return true;
}

uint32_t im_list_view_model_add_listener(im_list_view_model *vm, im_list_view_listener_fn fn, void *ctx) {
    if (!vm || !fn || vm->destroy_pending) return 0u;
    if (vm->listener_count == vm->listener_cap) {
        if (!vm->alloc.alloc || vm->listener_cap > UINT32_MAX / 2u) return 0u;
        uint32_t new_cap = vm->listener_cap ? (vm->listener_cap * 2u) : 4u;
        if ((size_t)new_cap > SIZE_MAX / sizeof(im_list_view_listener_slot)) return 0u;
        im_list_view_listener_slot *next =
            (im_list_view_listener_slot *)vm->alloc.alloc(vm->alloc.ctx, (size_t)new_cap * sizeof(im_list_view_listener_slot));
        if (!next) return 0u;
        if (vm->listeners) {
            vm_copy(next, vm->listeners, (size_t)vm->listener_count * sizeof(im_list_view_listener_slot));
            if (vm->alloc.free) vm->alloc.free(vm->alloc.ctx, vm->listeners, (size_t)vm->listener_cap * sizeof(im_list_view_listener_slot));
        }
        vm->listeners = next;
        vm->listener_cap = new_cap;
    }
    uint32_t id = vm->next_listener_id++;
    if (id == 0u) id = vm->next_listener_id++;
    im_list_view_listener_slot *s = &vm->listeners[vm->listener_count++];
    s->fn = fn;
    s->ctx = ctx;
    s->id = id;
    s->active = true;
    s->added_during_dispatch = (vm->dispatch_depth > 0u);
    return id;
}

bool im_list_view_model_remove_listener(im_list_view_model *vm, uint32_t listener_id) {
    if (!vm || listener_id == 0u) return false;
    for (uint32_t i = 0u; i < vm->listener_count; i++) {
        if (vm->listeners[i].active && vm->listeners[i].id == listener_id) {
            vm->listeners[i].active = false;
            vm_compact_listeners(vm);
            return true;
        }
    }
    return false;
}
