/* Impossible SDK: portable worker thread pool, cooperative cancel token, and FIFO result mailbox. Tier 0. */
#include "worker_internal.h"
#include <stddef.h>
#include <stdint.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <stdlib.h>
#include <string.h>
#endif

#ifdef IM_WORKER_TEST_HOOKS
static int64_t g_live_allocs = 0;
static int64_t g_live_tokens = 0;
static int64_t g_live_targets = 0;
static uint64_t g_wake_calls = 0;
static int g_fail_alloc_countdown = 0;
static int g_fail_thread_start_countdown = 0;
#endif

static void *wk_alloc_zero(size_t size) {
    if (size == 0u) return NULL;
#ifdef IM_WORKER_TEST_HOOKS
    int prev = __atomic_load_n(&g_fail_alloc_countdown, __ATOMIC_ACQUIRE);
    while (prev > 0) {
        if (__atomic_compare_exchange_n(&g_fail_alloc_countdown, &prev, prev - 1, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            if (prev == 1) return NULL;
            break;
        }
    }
#endif
#ifdef _WIN32
    void *p = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, size);
#else
    void *p = calloc(1u, size);
#endif
#ifdef IM_WORKER_TEST_HOOKS
    if (p) __atomic_add_fetch(&g_live_allocs, 1, __ATOMIC_RELAXED);
#endif
    return p;
}

static void wk_free(void *p) {
    if (!p) return;
#ifdef IM_WORKER_TEST_HOOKS
    __atomic_sub_fetch(&g_live_allocs, 1, __ATOMIC_RELAXED);
#endif
#ifdef _WIN32
    HeapFree(GetProcessHeap(), 0, p);
#else
    free(p);
#endif
}

#ifdef IM_WORKER_TEST_HOOKS
void im_worker_test_get_stats(im_worker_test_stats *out) {
    if (!out) return;
    out->live_allocs = __atomic_load_n(&g_live_allocs, __ATOMIC_ACQUIRE);
    out->live_tokens = __atomic_load_n(&g_live_tokens, __ATOMIC_ACQUIRE);
    out->live_targets = __atomic_load_n(&g_live_targets, __ATOMIC_ACQUIRE);
    out->wake_calls = __atomic_load_n(&g_wake_calls, __ATOMIC_ACQUIRE);
}

void im_worker_test_reset_wake_count(void) {
    __atomic_store_n(&g_wake_calls, 0u, __ATOMIC_RELEASE);
}

void im_worker_test_fail_next_alloc(int fail_after) {
    __atomic_store_n(&g_fail_alloc_countdown, fail_after > 0 ? fail_after : 0, __ATOMIC_RELEASE);
}

void im_worker_test_fail_next_thread_start(int fail_after) {
    __atomic_store_n(&g_fail_thread_start_countdown, fail_after > 0 ? fail_after : 0, __ATOMIC_RELEASE);
}
#endif

/* --- Cooperative reference-counted cancellation token --- */

struct im_cancel_token {
    uint32_t refs;
    uint32_t cancelled;
};

im_status im_cancel_token_create(im_cancel_token **out_token) {
    if (!out_token) return IM_ERR_INVALID;
    im_cancel_token *tok = (im_cancel_token *)wk_alloc_zero(sizeof(im_cancel_token));
    if (!tok) return IM_ERR_NO_MEMORY;
    __atomic_store_n(&tok->refs, 1u, __ATOMIC_RELAXED);
    __atomic_store_n(&tok->cancelled, 0u, __ATOMIC_RELAXED);
#ifdef IM_WORKER_TEST_HOOKS
    __atomic_add_fetch(&g_live_tokens, 1, __ATOMIC_RELAXED);
#endif
    *out_token = tok;
    return IM_STATUS_OK;
}

void im_cancel_token_retain(im_cancel_token *token) {
    if (!token) return;
    __atomic_add_fetch(&token->refs, 1u, __ATOMIC_RELAXED);
}

void im_cancel_token_cancel(im_cancel_token *token) {
    if (!token) return;
    __atomic_store_n(&token->cancelled, 1u, __ATOMIC_RELEASE);
}

bool im_cancel_token_is_cancelled(const im_cancel_token *token) {
    if (!token) return false;
    return __atomic_load_n(&token->cancelled, __ATOMIC_ACQUIRE) != 0u;
}

void im_cancel_token_release(im_cancel_token **token) {
    if (!token || !*token) return;
    im_cancel_token *t = *token;
    *token = NULL;
    if (__atomic_sub_fetch(&t->refs, 1u, __ATOMIC_ACQ_REL) == 0u) {
#ifdef IM_WORKER_TEST_HOOKS
        __atomic_sub_fetch(&g_live_tokens, 1, __ATOMIC_RELAXED);
#endif
        wk_free(t);
    }
}

/* --- Fixed-size worker pool --- */

typedef struct wk_task {
    struct wk_task *next;
    im_cancel_token *token;
    void (*work)(IM_CONTEXT void *ctx, const im_cancel_token *cancel);
    void (*on_cleanup)(IM_CONTEXT void *ctx);
    IM_CONTEXT void *ctx;
} wk_task;

#define IM_WORKER_MAX_POOLS 128u

struct im_worker_pool {
    im_mutex lock;
    im_cond cv;
    im_thread *threads[IM_WORKER_MAX_THREADS];
    uint64_t worker_ids[IM_WORKER_MAX_THREADS];
    uint32_t thread_count;
    uint32_t refs;
    bool stopping;
    wk_task *head;
    wk_task *tail;
};

typedef struct wk_pool_slot {
    im_worker_pool *pool;
    uint64_t gen;
    bool stopping;
} wk_pool_slot;

static im_mutex g_pool_reg_lock = IM_MUTEX_INIT;
static wk_pool_slot g_pool_slots[IM_WORKER_MAX_POOLS];
static uint64_t g_next_pool_gen = 1u;

static im_worker_pool *wk_pool_encode_handle(uint32_t slot, uint64_t gen) {
    uintptr_t val = ((uintptr_t)gen << 8) | (uintptr_t)(slot + 1u);
    return (im_worker_pool *)val;
}

static bool wk_pool_decode_handle(const im_worker_pool *handle, uint32_t *out_slot, uint64_t *out_gen) {
    uintptr_t val = (uintptr_t)handle;
    uint32_t slot_plus_1 = (uint32_t)(val & 0xFFu);
    uint64_t gen = (uint64_t)(val >> 8);
    if (slot_plus_1 == 0u || slot_plus_1 > IM_WORKER_MAX_POOLS || gen == 0u) return false;
    *out_slot = slot_plus_1 - 1u;
    *out_gen = gen;
    return true;
}

static void wk_pool_release_ref(im_worker_pool *p) {
    if (!p) return;
    if (__atomic_sub_fetch(&p->refs, 1u, __ATOMIC_ACQ_REL) == 0u) {
        (void)im_cond_destroy(&p->cv);
        (void)im_mutex_destroy(&p->lock);
        wk_free(p);
    }
}

/* Registers p in a free slot with a fresh monotonic generation and returns its opaque handle. */
static im_worker_pool *wk_pool_reg_add(im_worker_pool *p) {
    if (im_mutex_lock(&g_pool_reg_lock) != IM_STATUS_OK) return NULL;
    im_worker_pool *handle = NULL;
    for (uint32_t i = 0u; i < IM_WORKER_MAX_POOLS; i++) {
        if (g_pool_slots[i].pool == NULL) {
            uint64_t gen = g_next_pool_gen++;
            if (gen == 0u) gen = g_next_pool_gen++;
            g_pool_slots[i].pool = p;
            g_pool_slots[i].gen = gen;
            g_pool_slots[i].stopping = false;
            handle = wk_pool_encode_handle(i, gen);
            break;
        }
    }
    (void)im_mutex_unlock(&g_pool_reg_lock);
    return handle;
}

static void wk_pool_reg_restore(uint32_t slot, uint64_t gen, im_worker_pool *p) {
    if (slot >= IM_WORKER_MAX_POOLS || !p) return;
    if (im_mutex_lock(&g_pool_reg_lock) != IM_STATUS_OK) return;
    if (g_pool_slots[slot].pool == p && g_pool_slots[slot].gen == gen) {
        g_pool_slots[slot].stopping = false;
    }
    (void)im_mutex_unlock(&g_pool_reg_lock);
}

static void wk_pool_reg_free_slot(uint32_t slot, uint64_t gen, im_worker_pool *p) {
    if (slot >= IM_WORKER_MAX_POOLS || !p) return;
    if (im_mutex_lock(&g_pool_reg_lock) != IM_STATUS_OK) return;
    if (g_pool_slots[slot].pool == p && g_pool_slots[slot].gen == gen) {
        g_pool_slots[slot].pool = NULL;
        g_pool_slots[slot].stopping = false;
    }
    (void)im_mutex_unlock(&g_pool_reg_lock);
}

static im_worker_pool *wk_pool_reg_acquire(im_worker_pool *handle) {
    uint32_t slot = 0u;
    uint64_t gen = 0u;
    if (!wk_pool_decode_handle(handle, &slot, &gen)) return NULL;
    if (im_mutex_lock(&g_pool_reg_lock) != IM_STATUS_OK) return NULL;
    im_worker_pool *found = NULL;
    if (g_pool_slots[slot].pool != NULL && !g_pool_slots[slot].stopping && g_pool_slots[slot].gen == gen) {
        found = g_pool_slots[slot].pool;
        __atomic_add_fetch(&found->refs, 1u, __ATOMIC_RELAXED);
    }
    (void)im_mutex_unlock(&g_pool_reg_lock);
    return found;
}

/* Atomically claims stop ownership under g_pool_reg_lock while keeping the slot reserved
   until joins succeed (so a join failure can always restore ownership without slot theft). */
static im_status wk_pool_reg_claim_stop(im_worker_pool *handle, im_worker_pool **out_pool,
                                        uint32_t *out_slot, uint64_t *out_gen) {
    uint32_t slot = 0u;
    uint64_t gen = 0u;
    if (!wk_pool_decode_handle(handle, &slot, &gen)) return IM_ERR_BUSY;
    if (im_mutex_lock(&g_pool_reg_lock) != IM_STATUS_OK) return IM_ERR_NO_MEMORY;
    im_worker_pool *p = g_pool_slots[slot].pool;
    if (p == NULL || g_pool_slots[slot].stopping || g_pool_slots[slot].gen != gen) {
        (void)im_mutex_unlock(&g_pool_reg_lock);
        return IM_ERR_BUSY;
    }
    uint64_t self_id = im_thread_id();
    for (uint32_t i = 0u; i < p->thread_count; i++) {
        if (p->worker_ids[i] == self_id) {
            (void)im_mutex_unlock(&g_pool_reg_lock);
            return IM_ERR_DEADLOCK;
        }
    }
    g_pool_slots[slot].stopping = true;
    (void)im_mutex_unlock(&g_pool_reg_lock);
    *out_pool = p;
    *out_slot = slot;
    *out_gen = gen;
    return IM_STATUS_OK;
}

static void wk_run_or_clean_task(wk_task *task, bool skip_work) {
    if (!task) return;
    bool cancelled = skip_work || (task->token && im_cancel_token_is_cancelled(task->token));
    if (!cancelled && task->work) {
        task->work(task->ctx, task->token);
    }
    if (task->on_cleanup) {
        task->on_cleanup(task->ctx);
    }
    if (task->token) {
        im_cancel_token *tok = task->token;
        task->token = NULL;
        im_cancel_token_release(&tok);
    }
    wk_free(task);
}

static void wk_thread_main(IM_CONTEXT void *ctx) {
    im_worker_pool *pool = (im_worker_pool *)ctx;
    for (;;) {
        if (im_mutex_lock(&pool->lock) != IM_STATUS_OK) return;
        while (!pool->stopping && !pool->head) {
            if (im_cond_wait(&pool->cv, &pool->lock) != IM_STATUS_OK) {
                (void)im_mutex_unlock(&pool->lock);
                return;
            }
        }
        if (pool->stopping) {
            (void)im_mutex_unlock(&pool->lock);
            return;
        }
        wk_task *task = pool->head;
        pool->head = task->next;
        if (!pool->head) pool->tail = NULL;
        (void)im_mutex_unlock(&pool->lock);
        wk_run_or_clean_task(task, false);
    }
}

im_status im_worker_pool_start(im_worker_pool **out_pool, uint32_t thread_count) {
    if (!out_pool || thread_count == 0u || thread_count > IM_WORKER_MAX_THREADS) {
        return IM_ERR_INVALID;
    }
    im_worker_pool *pool = (im_worker_pool *)wk_alloc_zero(sizeof(im_worker_pool));
    if (!pool) return IM_ERR_NO_MEMORY;
    pool->lock = (im_mutex)IM_MUTEX_INIT;
    pool->cv = (im_cond)IM_COND_INIT;
    __atomic_store_n(&pool->refs, 1u, __ATOMIC_RELAXED);

    /* Eagerly initialize lock and condition variable before starting workers so POSIX lazy alloc cannot fail later. */
    im_status init_s = im_mutex_lock(&pool->lock);
    if (init_s != IM_STATUS_OK) {
        wk_free(pool);
        return init_s;
    }
    im_status cv_s = im_cond_signal(&pool->cv);
    (void)im_mutex_unlock(&pool->lock);
    if (cv_s != IM_STATUS_OK) {
        (void)im_mutex_destroy(&pool->lock);
        wk_free(pool);
        return cv_s;
    }

    im_status st = IM_STATUS_OK;
    for (uint32_t i = 0u; i < thread_count; i++) {
#ifdef IM_WORKER_TEST_HOOKS
        bool injected_fail = false;
        int prev_ts = __atomic_load_n(&g_fail_thread_start_countdown, __ATOMIC_ACQUIRE);
        while (prev_ts > 0) {
            if (__atomic_compare_exchange_n(&g_fail_thread_start_countdown, &prev_ts, prev_ts - 1, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                if (prev_ts == 1) injected_fail = true;
                break;
            }
        }
        st = injected_fail ? IM_ERR_NO_RESOURCES : im_thread_start(&pool->threads[i], wk_thread_main, pool);
#else
        st = im_thread_start(&pool->threads[i], wk_thread_main, pool);
#endif
        if (st != IM_STATUS_OK) {
            /* Roll back partially started threads; only free pool if every started worker joined cleanly. */
            (void)im_mutex_lock(&pool->lock);
            pool->stopping = true;
            (void)im_cond_broadcast(&pool->cv);
            (void)im_mutex_unlock(&pool->lock);
            bool all_joined = true;
            for (uint32_t j = 0u; j < i; j++) {
                if (im_thread_join(&pool->threads[j]) != IM_STATUS_OK) {
                    all_joined = false;
                }
            }
            if (all_joined) {
                wk_pool_release_ref(pool);
            }
            return st;
        }
        pool->worker_ids[i] = im_thread_handle_id(pool->threads[i]);
        pool->thread_count = i + 1u;
    }
    im_worker_pool *handle = wk_pool_reg_add(pool);
    if (!handle) {
        (void)im_mutex_lock(&pool->lock);
        pool->stopping = true;
        (void)im_cond_broadcast(&pool->cv);
        (void)im_mutex_unlock(&pool->lock);
        bool all_joined = true;
        for (uint32_t j = 0u; j < pool->thread_count; j++) {
            if (im_thread_join(&pool->threads[j]) != IM_STATUS_OK) all_joined = false;
        }
        if (all_joined) wk_pool_release_ref(pool);
        return IM_ERR_NO_RESOURCES;
    }
    *out_pool = handle;
    return IM_STATUS_OK;
}

im_status im_worker_pool_stop(im_worker_pool **pool) {
    if (!pool || !*pool) return IM_ERR_INVALID;
    im_worker_pool *handle = *pool;
    im_worker_pool *p = NULL;
    uint32_t slot = 0u;
    uint64_t gen = 0u;

    /* Atomically verify (slot, gen) is live, reject self-stop (IM_ERR_DEADLOCK), and remove the slot
       so concurrent stops or submitters on stale handles return IM_ERR_BUSY even after slot/address reuse. */
    im_status claim = wk_pool_reg_claim_stop(handle, &p, &slot, &gen);
    if (claim != IM_STATUS_OK) return claim;

    (void)im_mutex_lock(&p->lock);
    p->stopping = true;
    wk_task *queued = p->head;
    p->head = NULL;
    p->tail = NULL;
    (void)im_cond_broadcast(&p->cv);
    (void)im_mutex_unlock(&p->lock);

    /* Clean up unstarted queued tasks outside the lock. */
    while (queued) {
        wk_task *next = queued->next;
        wk_run_or_clean_task(queued, true);
        queued = next;
    }

    /* Join every worker thread; if any join fails, re-register p and retain *pool so caller can retry. */
    im_status join_err = IM_STATUS_OK;
    for (uint32_t i = 0u; i < p->thread_count; i++) {
        if (p->threads[i]) {
            im_status js = im_thread_join(&p->threads[i]);
            if (js != IM_STATUS_OK && join_err == IM_STATUS_OK) {
                join_err = js;
            }
        }
    }
    if (join_err != IM_STATUS_OK) {
        wk_pool_reg_restore(slot, gen, p);
        return join_err;
    }

    wk_pool_reg_free_slot(slot, gen, p);
    /* Release owner reference; if any in-flight submitter still holds a ref, it destroys p when exiting. */
    wk_pool_release_ref(p);
    *pool = NULL;
    return IM_STATUS_OK;
}

im_status im_worker_submit(im_worker_pool *pool, im_cancel_token *token,
                           void (*work)(IM_CONTEXT void *ctx, const im_cancel_token *cancel),
                           void (*on_cleanup)(IM_CONTEXT void *ctx),
                           IM_CONTEXT void *ctx) {
    if (!pool || !work) return IM_ERR_INVALID;
    /* Acquire a live reference through g_pool_reg_lock without dereferencing a potentially freed pool pointer. */
    im_worker_pool *p = wk_pool_reg_acquire(pool);
    if (!p) return IM_ERR_BUSY;

    im_status res = IM_STATUS_OK;
    im_status ls = im_mutex_lock(&p->lock);
    if (ls != IM_STATUS_OK) {
        res = ls;
    } else if (p->stopping) {
        (void)im_mutex_unlock(&p->lock);
        res = IM_ERR_BUSY;
    } else {
        wk_task *task = (wk_task *)wk_alloc_zero(sizeof(wk_task));
        if (!task) {
            (void)im_mutex_unlock(&p->lock);
            res = IM_ERR_NO_MEMORY;
        } else {
            task->work = work;
            task->on_cleanup = on_cleanup;
            task->ctx = ctx;
            if (token) {
                im_cancel_token_retain(token);
                task->token = token;
            }
            if (p->tail) {
                p->tail->next = task;
            } else {
                p->head = task;
            }
            p->tail = task;
            (void)im_cond_signal(&p->cv);
            (void)im_mutex_unlock(&p->lock);
        }
    }
    wk_pool_release_ref(p);
    return res;
}

/* --- Reference-counted FIFO UI-thread result target --- */

typedef struct wk_result_node {
    struct wk_result_node *next;
    void (*deliver)(struct im_window *window, IM_CONTEXT void *result);
    void (*drop)(IM_CONTEXT void *result);
    IM_CONTEXT void *result;
} wk_result_node;

struct im_window_target {
    im_mutex lock;
    uint32_t refs;
    uint32_t detached_fast;
    struct im_window *window;
    im_worker_wake_fn wake_fn;
    im_worker_wake_fn retry_wake_fn;
    IM_CONTEXT void *wake_ctx;
    bool detached;
    bool draining;
    bool wake_posted;
    wk_result_node *head;
    wk_result_node *tail;
};

static void wk_target_release_raw(im_window_target *t) {
    if (!t) return;
    if (__atomic_sub_fetch(&t->refs, 1u, __ATOMIC_ACQ_REL) == 0u) {
        (void)im_mutex_destroy(&t->lock);
#ifdef IM_WORKER_TEST_HOOKS
        __atomic_sub_fetch(&g_live_targets, 1, __ATOMIC_RELAXED);
#endif
        wk_free(t);
    }
}

im_status im_worker_target_create_core(struct im_window *window,
                                       im_worker_wake_fn wake_fn,
                                       IM_CONTEXT void *wake_ctx,
                                       im_window_target **out_target) {
    if (!window || !wake_fn || !out_target) return IM_ERR_INVALID;
    im_window_target *t = (im_window_target *)wk_alloc_zero(sizeof(im_window_target));
    if (!t) return IM_ERR_NO_MEMORY;
    t->lock = (im_mutex)IM_MUTEX_INIT;
    im_status ls = im_mutex_lock(&t->lock);
    if (ls != IM_STATUS_OK) {
        wk_free(t);
        return ls;
    }
    (void)im_mutex_unlock(&t->lock);
    __atomic_store_n(&t->refs, 2u, __ATOMIC_RELAXED); /* 1 for caller + 1 for window attachment */
    __atomic_store_n(&t->detached_fast, 0u, __ATOMIC_RELAXED);
    t->window = window;
    t->wake_fn = wake_fn;
    t->wake_ctx = wake_ctx;
#ifdef IM_WORKER_TEST_HOOKS
    __atomic_add_fetch(&g_live_targets, 1, __ATOMIC_RELAXED);
#endif
    *out_target = t;
    return IM_STATUS_OK;
}

void im_worker_target_set_retry_wake(im_window_target *target, im_worker_wake_fn retry_wake_fn) {
    if (!target) return;
    (void)im_mutex_lock(&target->lock);
    target->retry_wake_fn = retry_wake_fn;
    (void)im_mutex_unlock(&target->lock);
}

void im_window_target_retain(im_window_target *target) {
    if (!target) return;
    __atomic_add_fetch(&target->refs, 1u, __ATOMIC_RELAXED);
}

void im_window_target_release(im_window_target **target) {
    if (!target || !*target) return;
    im_window_target *t = *target;
    *target = NULL;
    wk_target_release_raw(t);
}

im_status im_window_target_post(im_window_target *target,
                                void (*deliver)(struct im_window *window, IM_CONTEXT void *result),
                                void (*drop)(IM_CONTEXT void *result),
                                IM_CONTEXT void *result) {
    if (!target || !deliver) return IM_ERR_INVALID;
    /* Fast path for already-detached target: zero allocations even under OOM, invokes drop outside lock. */
    if (__atomic_load_n(&target->detached_fast, __ATOMIC_ACQUIRE) != 0u) {
        if (drop) drop(result);
        return IM_STATUS_OK;
    }

    (void)im_mutex_lock(&target->lock);
    if (target->detached) {
        (void)im_mutex_unlock(&target->lock);
        if (drop) drop(result);
        return IM_STATUS_OK;
    }
    wk_result_node *node = (wk_result_node *)wk_alloc_zero(sizeof(wk_result_node));
    if (!node) {
        (void)im_mutex_unlock(&target->lock);
        return IM_ERR_NO_MEMORY;
    }
    node->deliver = deliver;
    node->drop = drop;
    node->result = result;

    /* Issue non-blocking wake_fn under lock so enqueue + wake publication + failed-wake rollback are atomic:
       a second producer can never append behind an un-woken failed wake. User callbacks never run under lock. */
    if (!target->wake_posted && !target->draining) {
#ifdef IM_WORKER_TEST_HOOKS
        __atomic_add_fetch(&g_wake_calls, 1u, __ATOMIC_RELAXED);
#endif
        if (!target->wake_fn(target->wake_ctx)) {
            (void)im_mutex_unlock(&target->lock);
            wk_free(node);
            return IM_ERR_NO_RESOURCES;
        }
        target->wake_posted = true;
    }
    if (target->tail) {
        target->tail->next = node;
    } else {
        target->head = node;
    }
    target->tail = node;
    (void)im_mutex_unlock(&target->lock);
    return IM_STATUS_OK;
}

void im_worker_target_drain(IM_CONTEXT void *target_ptr) {
    im_window_target *t = (im_window_target *)target_ptr;
    if (!t) return;
    /* Retain across drain so a deliver callback that closes the window cannot free t mid-drain. */
    im_window_target_retain(t);

    (void)im_mutex_lock(&t->lock);
    if (t->detached || t->draining) {
        /* Nested UI dispatch while an outer drain is active: never overtake the active FIFO batch. */
        (void)im_mutex_unlock(&t->lock);
        wk_target_release_raw(t);
        return;
    }
    t->draining = true;
    t->wake_posted = false;

    for (;;) {
        /* Pop at most IM_WORKER_DRAIN_BATCH_MAX items so floods never starve UI input or paint. */
        wk_result_node *batch_head = t->head;
        wk_result_node *batch_tail = NULL;
        uint32_t count = 0u;
        wk_result_node *cur = batch_head;
        while (cur && count < IM_WORKER_DRAIN_BATCH_MAX) {
            batch_tail = cur;
            cur = cur->next;
            count++;
        }
        if (batch_tail) {
            t->head = batch_tail->next;
            batch_tail->next = NULL;
            if (!t->head) t->tail = NULL;
        }
        struct im_window *win = t->window;
        (void)im_mutex_unlock(&t->lock);

        wk_result_node *node = batch_head;
        while (node) {
            wk_result_node *next = node->next;
            bool is_detached = (__atomic_load_n(&t->detached_fast, __ATOMIC_ACQUIRE) != 0u);
            if (is_detached) {
                if (node->drop) node->drop(node->result);
            } else {
                node->deliver(win, node->result);
            }
            wk_free(node);
            node = next;
        }

        (void)im_mutex_lock(&t->lock);
        if (!t->detached && t->head && !t->wake_posted) {
#ifdef IM_WORKER_TEST_HOOKS
            __atomic_add_fetch(&g_wake_calls, 1u, __ATOMIC_RELAXED);
#endif
            if (t->wake_fn(t->wake_ctx)) {
                t->wake_posted = true;
                break;
            }
            /* Primary wake (PostMessageW) failed: arm UI-thread fallback scheduler (SetTimer -> WM_TIMER)
               which does not consume a posted-message slot, so drain yields bounded without stranding. */
            if (t->retry_wake_fn && t->retry_wake_fn(t->wake_ctx)) {
                t->wake_posted = true;
                break;
            }
            /* Both primary and fallback scheduler unavailable: drain in-place so accepted items are never stranded. */
            continue;
        }
        break;
    }
    t->draining = false;
    (void)im_mutex_unlock(&t->lock);

    wk_target_release_raw(t);
}

void im_worker_target_detach(IM_CONTEXT void *target_ptr) {
    im_window_target *t = (im_window_target *)target_ptr;
    if (!t) return;

    (void)im_mutex_lock(&t->lock);
    if (t->detached) {
        (void)im_mutex_unlock(&t->lock);
        return;
    }
    t->detached = true;
    __atomic_store_n(&t->detached_fast, 1u, __ATOMIC_RELEASE);
    t->window = NULL;
    t->wake_posted = false;
    wk_result_node *leftover = t->head;
    t->head = NULL;
    t->tail = NULL;
    (void)im_mutex_unlock(&t->lock);

    while (leftover) {
        wk_result_node *next = leftover->next;
        if (leftover->drop) leftover->drop(leftover->result);
        wk_free(leftover);
        leftover = next;
    }

    /* Release the window attachment's reference; workers holding their own refs keep t alive until released. */
    wk_target_release_raw(t);
}
