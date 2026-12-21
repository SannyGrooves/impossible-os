"""D07 T01 s10: worker thread pools, cooperative cancellation, ordered UI-thread posting, and TSan verification."""
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import bootstrap
import private_desktop


def _pinned_cc():
    part = next(p for p in bootstrap.components() if p["name"] == "llvm-mingw")
    tc = bootstrap.home(part)
    exe = ".exe" if os.name == "nt" else ""
    return tc / "bin" / f"x86_64-w64-mingw32-clang{exe}"


def _windows_host_available():
    return os.name == "nt" or bool(os.environ.get("WSL_DISTRO_NAME"))


def _linux_clang():
    if os.name == "nt":
        return None
    for name in ("clang", "clang-19", "clang-18"):
        p = shutil.which(name)
        if p:
            return p
    return None


TSAN_DRIVER_C = r'''
#include <impossible/worker.h>
#include "worker_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdatomic.h>
#include <pthread.h>

#define CHECK(cond, msg) do { if (!(cond)) { fprintf(stderr, "FAIL: %s (line %d)\n", msg, __LINE__); return 1; } } while (0)

struct im_window { int magic; };

void *im_alloc(size_t n) { return malloc(n); }
void im_free(void *p) { free(p); }

/* --- 1. Self-stop refusal, boundary counts, OOM rollback --- */
typedef struct self_stop_ctx {
    im_worker_pool *pool;
    _Atomic int done;
    _Atomic int status;
} self_stop_ctx;

static void self_stop_work(void *ctx, const im_cancel_token *cancel) {
    (void)cancel;
    self_stop_ctx *sc = (self_stop_ctx *)ctx;
    im_worker_pool *p = sc->pool;
    im_status s = im_worker_pool_stop(&p);
    atomic_store(&sc->status, (int)s);
    atomic_store(&sc->done, 1);
}

static void noop_work(void *ctx, const im_cancel_token *cancel) {
    (void)ctx; (void)cancel;
}
static void inc_work(void *ctx, const im_cancel_token *cancel) {
    (void)cancel;
    atomic_fetch_add((_Atomic int *)ctx, 1);
}

static _Atomic int g_cleanup_count = 0;
static void count_cleanup(void *ctx) {
    (void)ctx;
    atomic_fetch_add(&g_cleanup_count, 1);
}

static _Atomic int g_reentrant_stop_status = 0;
static _Atomic int g_gate_entered = 0;
static _Atomic int g_gate_release = 0;
static im_worker_pool *g_reentrant_pool = NULL;
static void gate_work(void *ctx, const im_cancel_token *cancel) {
    (void)ctx; (void)cancel;
    atomic_store(&g_gate_entered, 1);
    while (!atomic_load(&g_gate_release)) {}
}
static void reentrant_stop_cleanup(void *ctx) {
    (void)ctx;
    im_worker_pool *p = g_reentrant_pool;
    atomic_store(&g_reentrant_stop_status, (int)im_worker_pool_stop(&p));
    atomic_store(&g_gate_release, 1);
}

static int g_nested_order[4];
static int g_nested_count = 0;
static im_window_target *g_nested_target = NULL;
static void nested_deliver(struct im_window *w, void *res) {
    (void)w;
    int id = *(int *)res;
    g_nested_order[g_nested_count++] = id;
    if (id == 1) {
        static int id3 = 3;
        (void)im_window_target_post(g_nested_target, nested_deliver, NULL, &id3);
        /* Nested drain while outer drain is mid-batch must NOT overtake item 2! */
        im_worker_target_drain(g_nested_target);
    }
}

/* --- 2. 100,000 ordered posts from 8 threads + coalesced wake + failed-wake rollback --- */
typedef struct fake_ui_loop {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    int wake_pending;
    int fail_wakes;
    int retry_armed;
    int stop;
} fake_ui_loop;

static bool fake_retry_wake(void *ctx) {
    fake_ui_loop *lp = (fake_ui_loop *)ctx;
    pthread_mutex_lock(&lp->mu);
    lp->retry_armed = 1;
    pthread_cond_signal(&lp->cv);
    pthread_mutex_unlock(&lp->mu);
    return true;
}

static bool fake_wake(void *ctx) {
    fake_ui_loop *lp = (fake_ui_loop *)ctx;
    pthread_mutex_lock(&lp->mu);
    if (lp->fail_wakes > 0) {
        lp->fail_wakes--;
        pthread_mutex_unlock(&lp->mu);
        return false;
    }
    lp->wake_pending++;
    pthread_cond_signal(&lp->cv);
    pthread_mutex_unlock(&lp->mu);
    return true;
}

typedef struct prod_item {
    int producer;
    int seq;
    int delivered;
    int dropped;
} prod_item;

static _Atomic int g_delivered_total = 0;
static _Atomic int g_dropped_total = 0;
static int g_last_seq_per_prod[8];
static _Atomic int g_order_err = 0;

static void deliver_item(struct im_window *w, void *res) {
    prod_item *it = (prod_item *)res;
    if (!w || w->magic != 0x5151) { atomic_store(&g_order_err, 1); return; }
    if (it->seq <= g_last_seq_per_prod[it->producer]) {
        atomic_store(&g_order_err, 2);
    }
    g_last_seq_per_prod[it->producer] = it->seq;
    it->delivered++;
    atomic_fetch_add(&g_delivered_total, 1);
}

static void drop_item(void *res) {
    prod_item *it = (prod_item *)res;
    it->dropped++;
    atomic_fetch_add(&g_dropped_total, 1);
}

typedef struct prod_args {
    im_window_target *target;
    prod_item *items;
    int producer;
    int count;
} prod_args;

static void *prod_thread(void *arg) {
    prod_args *pa = (prod_args *)arg;
    for (int i = 0; i < pa->count; i++) {
        pa->items[i].producer = pa->producer;
        pa->items[i].seq = i + 1;
        pa->items[i].delivered = 0;
        pa->items[i].dropped = 0;
        im_status s = im_window_target_post(pa->target, deliver_item, drop_item, &pa->items[i]);
        while (s == IM_ERR_NO_RESOURCES) {
            s = im_window_target_post(pa->target, deliver_item, drop_item, &pa->items[i]);
        }
    }
    return NULL;
}

/* --- 3. Random cancellations --- */
typedef struct cancel_task_ctx {
    _Atomic int *cleanups;
} cancel_task_ctx;

static _Atomic int g_cancel_observed = 0;
static _Atomic int g_cancel_running = 0;
static void cancel_wait_work(void *ctx, const im_cancel_token *cancel) {
    (void)ctx;
    atomic_store(&g_cancel_running, 1);
    while (!im_cancel_token_is_cancelled(cancel)) {
        struct timespec ts = {0, 200000};
        nanosleep(&ts, NULL);
    }
    atomic_fetch_add(&g_cancel_observed, 1);
}
static void cancel_work(void *ctx, const im_cancel_token *cancel) {
    (void)ctx;
    for (int i = 0; i < 64; i++) {
        if (im_cancel_token_is_cancelled(cancel)) {
            atomic_fetch_add(&g_cancel_observed, 1);
            return;
        }
    }
}

static void cancel_cleanup(void *ctx) {
    cancel_task_ctx *c = (cancel_task_ctx *)ctx;
    atomic_fetch_add(c->cleanups, 1);
    free(c);
}

/* --- 4. Concurrent single-load atomic spin-once verification --- */
static _Atomic int g_once_state_ok = 0;
static _Atomic uintptr_t g_once_val_ok = 0u;
static _Atomic int g_load_calls_ok = 0;
static _Atomic int g_once_state_fail = 0;
static _Atomic uintptr_t g_once_val_fail = 0u;
static _Atomic int g_load_calls_fail = 0;

static void *spin_once_get(_Atomic int *st, _Atomic uintptr_t *val, _Atomic int *calls, int fail_mode) {
    if (atomic_load_explicit(st, memory_order_acquire) != 2) {
        int exp = 0;
        if (atomic_compare_exchange_strong_explicit(st, &exp, 1, memory_order_acq_rel, memory_order_acquire)) {
            atomic_fetch_add(calls, 1);
            uintptr_t p = fail_mode ? (uintptr_t)1u : (uintptr_t)0x1234u;
            atomic_store_explicit(val, p, memory_order_release);
            atomic_store_explicit(st, 2, memory_order_release);
        } else {
            while (atomic_load_explicit(st, memory_order_acquire) != 2) {}
        }
    }
    uintptr_t r = atomic_load_explicit(val, memory_order_acquire);
    return (r == (uintptr_t)1u) ? NULL : (void *)r;
}

static void *dll_race_thread(void *arg) {
    int mode = *(int *)arg;
    if (mode == 0) {
        void *p = spin_once_get(&g_once_state_ok, &g_once_val_ok, &g_load_calls_ok, 0);
        if (p != (void *)(uintptr_t)0x1234) return (void *)1;
    } else {
        void *p = spin_once_get(&g_once_state_fail, &g_once_val_fail, &g_load_calls_fail, 1);
        if (p != NULL) return (void *)1;
    }
    return NULL;
}

typedef struct race_submit_args {
    im_worker_pool *pool;
    _Atomic int *accepted;
    _Atomic int *cleanups;
    _Atomic int *busy;
} race_submit_args;

static void race_sub_cleanup(void *ctx) {
    race_submit_args *a = (race_submit_args *)ctx;
    atomic_fetch_add(a->cleanups, 1);
}

static void *race_submit_thread(void *arg) {
    race_submit_args *a = (race_submit_args *)arg;
    for (int i = 0; i < 400; i++) {
        im_status s = im_worker_submit(a->pool, NULL, noop_work, race_sub_cleanup, a);
        if (s == IM_STATUS_OK) atomic_fetch_add(a->accepted, 1);
        else if (s == IM_ERR_BUSY) atomic_fetch_add(a->busy, 1);
    }
    return NULL;
}

static void *race_stop_thread(void *arg) {
    im_worker_pool *p = (im_worker_pool *)arg;
    (void)im_worker_pool_stop(&p);
    return NULL;
}

int main(void) {
    /* Boundary counts: 0 and 65 rejected; 1 and 64 accepted. */
    im_worker_pool *pool = NULL;
    CHECK(im_worker_pool_start(&pool, 0u) == IM_ERR_INVALID && pool == NULL, "0 workers rejected");
    CHECK(im_worker_pool_start(&pool, IM_WORKER_MAX_THREADS + 1u) == IM_ERR_INVALID && pool == NULL, "65 workers rejected");
    CHECK(im_worker_pool_start(NULL, 1u) == IM_ERR_INVALID, "NULL out_pool rejected");
    CHECK(im_worker_pool_stop(&pool) == IM_ERR_INVALID, "stop NULL rejected");
    CHECK(im_worker_pool_start(&pool, IM_WORKER_MAX_THREADS) == IM_STATUS_OK && pool != NULL, "64 workers ok");
    CHECK(im_worker_pool_stop(&pool) == IM_STATUS_OK && pool == NULL, "stop 64 ok");

    /* OOM on pool start + partial-start rollback after 2 workers already started -> zero leaks. */
    im_worker_test_fail_next_alloc(1);
    CHECK(im_worker_pool_start(&pool, 2u) == IM_ERR_NO_MEMORY && pool == NULL, "OOM start rollback");
    im_worker_test_fail_next_alloc(0);
    im_worker_test_fail_next_thread_start(3);
    CHECK(im_worker_pool_start(&pool, 4u) == IM_ERR_NO_RESOURCES && pool == NULL, "partial-start rollback after 2 threads started");
    im_worker_test_fail_next_thread_start(0);

    /* Self-stop refusal returns IM_ERR_DEADLOCK. */
    CHECK(im_worker_pool_start(&pool, 1u) == IM_STATUS_OK, "start 1 for self-stop");
    self_stop_ctx sc = {.pool = pool, .done = 0, .status = 0};
    CHECK(im_worker_submit(pool, NULL, self_stop_work, NULL, &sc) == IM_STATUS_OK, "submit self-stop");
    while (!atomic_load(&sc.done)) {}
    CHECK(atomic_load(&sc.status) == (int)IM_ERR_DEADLOCK, "self-stop returned IM_ERR_DEADLOCK");
    CHECK(im_worker_pool_stop(&pool) == IM_STATUS_OK && pool == NULL, "stop after self-stop");

    /* Re-entrant stop from queued on_cleanup is deterministically guaranteed to run and returns IM_ERR_BUSY. */
    CHECK(im_worker_pool_start(&pool, 1u) == IM_STATUS_OK, "start for reentrant stop");
    g_reentrant_pool = pool;
    atomic_store(&g_reentrant_stop_status, 0);
    atomic_store(&g_gate_entered, 0);
    atomic_store(&g_gate_release, 0);
    CHECK(im_worker_submit(pool, NULL, gate_work, NULL, NULL) == IM_STATUS_OK, "submit gate");
    while (!atomic_load(&g_gate_entered)) {}
    CHECK(im_worker_submit(pool, NULL, noop_work, reentrant_stop_cleanup, NULL) == IM_STATUS_OK, "submit queued reentrant");
    CHECK(im_worker_pool_stop(&pool) == IM_STATUS_OK && pool == NULL, "outer stop ok");
    CHECK(atomic_load(&g_reentrant_stop_status) == (int)IM_ERR_BUSY, "reentrant stop returned IM_ERR_BUSY");

    /* Concurrent submit-vs-stop and concurrent dual-stop on separate pointer copies: zero UAF under TSan! */
    for (int round = 0; round < 10; round++) {
        CHECK(im_worker_pool_start(&pool, 2u) == IM_STATUS_OK, "start race pool");
        _Atomic int acc = 0, cln = 0, bsy = 0;
        race_submit_args rsa = {.pool = pool, .accepted = &acc, .cleanups = &cln, .busy = &bsy};
        pthread_t st1, st2, sp1;
        im_worker_pool *alias = pool;
        CHECK(pthread_create(&st1, NULL, race_submit_thread, &rsa) == 0, "spawn submitter 1");
        CHECK(pthread_create(&st2, NULL, race_submit_thread, &rsa) == 0, "spawn submitter 2");
        CHECK(pthread_create(&sp1, NULL, race_stop_thread, alias) == 0, "spawn concurrent stopper");
        im_status main_stop = im_worker_pool_stop(&pool);
        CHECK(main_stop == IM_STATUS_OK || main_stop == IM_ERR_BUSY, "concurrent dual stop returned OK or BUSY");
        pthread_join(sp1, NULL);
        pthread_join(st1, NULL);
        pthread_join(st2, NULL);
        CHECK(atomic_load(&acc) == atomic_load(&cln), "every accepted task cleaned up once across concurrent stop");
        pool = NULL;
    }

    /* Continuation wake failure with > 64 items never strands accepted items; persistent failure stays bounded. */
    fake_ui_loop clp = {.mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER, .wake_pending = 0, .fail_wakes = 0, .stop = 0};
    struct im_window cwin = {.magic = 0x5151};
    im_window_target *ctgt = NULL;
    CHECK(im_worker_target_create_core(&cwin, fake_wake, &clp, &ctgt) == IM_STATUS_OK, "cont target");
    prod_item citems[80];
    memset(citems, 0, sizeof(citems));
    atomic_store(&g_delivered_total, 0);
    memset(g_last_seq_per_prod, 0, sizeof(g_last_seq_per_prod));
    for (int i = 0; i < 80; i++) {
        citems[i].producer = 0; citems[i].seq = i + 1;
        CHECK(im_window_target_post(ctgt, deliver_item, drop_item, &citems[i]) == IM_STATUS_OK, "post cont item");
    }
    clp.fail_wakes = 1; /* force continuation wake after batch 64 to fail */
    im_worker_target_drain(ctgt);
    CHECK(atomic_load(&g_delivered_total) == 80, "failed continuation wake drained all 80 items without stranding");

    /* Persistent continuation wake failure uses UI-thread retry scheduler (SetTimer -> WM_TIMER):
       yields bounded after 64 items AND delivers all 700 automatically with zero stranding. */
    im_worker_target_set_retry_wake(ctgt, fake_retry_wake);
    prod_item pitems[700];
    memset(pitems, 0, sizeof(pitems));
    atomic_store(&g_delivered_total, 0);
    memset(g_last_seq_per_prod, 0, sizeof(g_last_seq_per_prod));
    for (int i = 0; i < 700; i++) {
        pitems[i].producer = 0; pitems[i].seq = i + 1;
        CHECK(im_window_target_post(ctgt, deliver_item, drop_item, &pitems[i]) == IM_STATUS_OK, "post persist item");
    }
    clp.fail_wakes = 99;
    clp.retry_armed = 0;
    im_worker_target_drain(ctgt);
    CHECK(atomic_load(&g_delivered_total) == 64 && clp.retry_armed == 1,
          "persistent wake failure bounded UI drain to 64 and armed retry scheduler");
    int timer_ticks = 0;
    while (clp.retry_armed) {
        clp.retry_armed = 0;
        timer_ticks++;
        im_worker_target_drain(ctgt);
    }
    CHECK(atomic_load(&g_delivered_total) == 700 && timer_ticks >= 10,
          "retry scheduler automatically drained all 700 items with zero stranding");
    im_worker_target_detach(ctgt);
    im_window_target_release(&ctgt);

    /* Nested UI dispatch preserves strict FIFO (A, B, C — never A, C, B) and bounded batch <= 64. */
    fake_ui_loop nlp = {.mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER, .wake_pending = 0, .fail_wakes = 0, .stop = 0};
    struct im_window nwin = {.magic = 0x5151};
    im_window_target *ntgt = NULL;
    CHECK(im_worker_target_create_core(&nwin, fake_wake, &nlp, &ntgt) == IM_STATUS_OK, "nested target create");
    g_nested_target = ntgt;
    g_nested_count = 0;
    int nid1 = 1, nid2 = 2;
    CHECK(im_window_target_post(ntgt, nested_deliver, NULL, &nid1) == IM_STATUS_OK, "post A");
    CHECK(im_window_target_post(ntgt, nested_deliver, NULL, &nid2) == IM_STATUS_OK, "post B");
    im_worker_target_drain(ntgt); /* delivers A and B in order; re-arms wake for C */
    im_worker_target_drain(ntgt); /* delivers C */
    CHECK(g_nested_count == 3 && g_nested_order[0] == 1 && g_nested_order[1] == 2 && g_nested_order[2] == 3,
          "nested UI dispatch preserved strict FIFO A, B, C");
    /* Detached target post under OOM still invokes drop and returns IM_STATUS_OK without allocating. */
    im_worker_target_detach(ntgt);
    prod_item oom_drop = {0};
    im_worker_test_fail_next_alloc(1);
    CHECK(im_window_target_post(ntgt, deliver_item, drop_item, &oom_drop) == IM_STATUS_OK && oom_drop.dropped == 1,
          "detached target post under OOM invoked drop without allocating");
    im_worker_test_fail_next_alloc(0);
    im_window_target_release(&ntgt);

    /* 1,000 start/stop cycles leave 0 leaked threads/allocations. */
    for (int i = 0; i < 1000; i++) {
        CHECK(im_worker_pool_start(&pool, 2u) == IM_STATUS_OK, "cycle start");
        CHECK(im_worker_submit(pool, NULL, noop_work, count_cleanup, NULL) == IM_STATUS_OK, "cycle submit");
        CHECK(im_worker_pool_stop(&pool) == IM_STATUS_OK && pool == NULL, "cycle stop");
    }
    CHECK(atomic_load(&g_cleanup_count) == 1000, "all 1000 cycle tasks cleaned up");

    /* 100,000 ordered posts from 8 threads + coalesced wake + failed-wake rollback. */
    fake_ui_loop lp = {.mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER, .wake_pending = 0, .fail_wakes = 1, .stop = 0};
    struct im_window *win = (struct im_window *)malloc(sizeof(struct im_window));
    win->magic = 0x5151;
    im_window_target *tgt = NULL;
    CHECK(im_worker_target_create_core(win, fake_wake, &lp, &tgt) == IM_STATUS_OK, "target create");
    im_worker_test_reset_wake_count();
    /* First wake fails -> IM_ERR_NO_RESOURCES, caller keeps ownership, queue rolled back cleanly! */
    prod_item fail_it = {.producer = 0, .seq = 0, .delivered = 0, .dropped = 0};
    CHECK(im_window_target_post(tgt, deliver_item, drop_item, &fail_it) == IM_ERR_NO_RESOURCES, "failed wake rolled back");
    CHECK(fail_it.delivered == 0 && fail_it.dropped == 0, "failed wake caller keeps ownership");

    const int per_prod = 12500; /* 8 * 12500 = 100,000 posts */
    prod_item *all_items = (prod_item *)calloc(8u * (size_t)per_prod, sizeof(prod_item));
    CHECK(all_items != NULL, "alloc 100k items");
    memset(g_last_seq_per_prod, 0, sizeof(g_last_seq_per_prod));
    atomic_store(&g_delivered_total, 0);
    atomic_store(&g_dropped_total, 0);
    atomic_store(&g_order_err, 0);

    pthread_t prods[8];
    prod_args pargs[8];
    for (int p = 0; p < 8; p++) {
        pargs[p] = (prod_args){.target = tgt, .items = all_items + p * per_prod, .producer = p, .count = per_prod};
        CHECK(pthread_create(&prods[p], NULL, prod_thread, &pargs[p]) == 0, "spawn prod");
    }
    while (atomic_load(&g_delivered_total) < 100000) {
        pthread_mutex_lock(&lp.mu);
        while (lp.wake_pending == 0 && atomic_load(&g_delivered_total) < 100000) {
            pthread_cond_wait(&lp.cv, &lp.mu);
        }
        lp.wake_pending = 0;
        pthread_mutex_unlock(&lp.mu);
        im_worker_target_drain(tgt);
    }
    for (int p = 0; p < 8; p++) pthread_join(prods[p], NULL);
    CHECK(atomic_load(&g_delivered_total) == 100000 && atomic_load(&g_dropped_total) == 0 && atomic_load(&g_order_err) == 0,
          "100,000 posts arrived once each in strict FIFO order");
    im_worker_test_stats st = {0};
    im_worker_test_get_stats(&st);
    CHECK(st.wake_calls > 0u && st.wake_calls < 100000u, "wakes coalesced");

    /* Close window, IMMEDIATELY free(win), and reuse address while 8 producers post -> zero UAF, 100% delivered+dropped! */
    atomic_store(&g_delivered_total, 0);
    atomic_store(&g_dropped_total, 0);
    memset(g_last_seq_per_prod, 0, sizeof(g_last_seq_per_prod));
    const int race_n = 2000;
    for (int p = 0; p < 8; p++) {
        pargs[p].count = race_n;
        CHECK(pthread_create(&prods[p], NULL, prod_thread, &pargs[p]) == 0, "spawn race prod");
    }
    im_worker_target_drain(tgt);
    im_worker_target_detach(tgt);
    win->magic = 0;
    free(win);
    struct im_window *reused = (struct im_window *)malloc(sizeof(struct im_window));
    reused->magic = 0x9999;
    for (int p = 0; p < 8; p++) pthread_join(prods[p], NULL);
    int tot = atomic_load(&g_delivered_total) + atomic_load(&g_dropped_total);
    CHECK(tot == 8 * race_n && atomic_load(&g_order_err) == 0, "every raced post delivered or dropped once with zero UAF");
    im_window_target_release(&tgt);
    free(reused);
    free(all_items);

    /* Deterministic running cancellation + 500 random cancellations -> observed cancellation + zero leaks. */
    CHECK(im_worker_pool_start(&pool, 4u) == IM_STATUS_OK, "start cancel pool");
    atomic_store(&g_cancel_observed, 0);
    atomic_store(&g_cancel_running, 0);
    {
        im_cancel_token *wtok = NULL;
        CHECK(im_cancel_token_create(&wtok) == IM_STATUS_OK, "wtok create");
        CHECK(im_worker_submit(pool, wtok, cancel_wait_work, NULL, NULL) == IM_STATUS_OK, "submit cancel_wait");
        while (!atomic_load(&g_cancel_running)) { struct timespec ts = {0, 200000}; nanosleep(&ts, NULL); }
        im_cancel_token_cancel(wtok);
        im_cancel_token_release(&wtok);
    }
    _Atomic int c_cleanups = 0;
    uint32_t rng = 0x12345678u;
    for (int i = 0; i < 500; i++) {
        im_cancel_token *tok = NULL;
        CHECK(im_cancel_token_create(&tok) == IM_STATUS_OK, "tok create");
        cancel_task_ctx *c = (cancel_task_ctx *)malloc(sizeof(cancel_task_ctx));
        c->cleanups = &c_cleanups;
        CHECK(im_worker_submit(pool, tok, cancel_work, cancel_cleanup, c) == IM_STATUS_OK, "cancel submit");
        rng = rng * 1664525u + 1013904223u;
        if ((rng & 1u) != 0u) im_cancel_token_cancel(tok);
        im_cancel_token_release(&tok);
    }
    CHECK(im_worker_pool_stop(&pool) == IM_STATUS_OK && pool == NULL, "stop cancel pool");
    CHECK(atomic_load(&c_cleanups) == 500 && atomic_load(&g_cancel_observed) >= 1,
          "all 500 tasks cleaned up and worker observed cancellation");

    /* Concurrent single-load DLL spin-once verification (success + cached failure). */
    pthread_t dt[8];
    int mode_ok = 0, mode_fail = 1;
    for (int i = 0; i < 8; i++) pthread_create(&dt[i], NULL, dll_race_thread, &mode_ok);
    for (int i = 0; i < 8; i++) { void *r = NULL; pthread_join(dt[i], &r); CHECK(r == NULL, "dll race ok"); }
    CHECK(atomic_load(&g_load_calls_ok) == 1, "concurrent first-use loaded DLL strictly once");
    for (int i = 0; i < 8; i++) pthread_create(&dt[i], NULL, dll_race_thread, &mode_fail);
    for (int i = 0; i < 8; i++) { void *r = NULL; pthread_join(dt[i], &r); CHECK(r == NULL, "dll race fail"); }
    CHECK(atomic_load(&g_load_calls_fail) == 1, "concurrent first-use cached failure loaded strictly once");

    /* Generational handle reuse regression: stale handle from stopped pool must never touch replacement pool. */
    {
        im_worker_pool *p1 = NULL;
        CHECK(im_worker_pool_start(&p1, 2u) == IM_STATUS_OK && p1 != NULL, "start p1 for reuse");
        im_worker_pool *stale_handle = p1;
        CHECK(im_worker_pool_stop(&p1) == IM_STATUS_OK && p1 == NULL, "stop p1 for reuse");
        im_worker_pool *p2 = NULL;
        CHECK(im_worker_pool_start(&p2, 2u) == IM_STATUS_OK && p2 != NULL, "start replacement p2");
        CHECK(stale_handle != p2, "replacement pool must receive distinct generational handle");
        _Atomic int stale_runs = 0;
        CHECK(im_worker_submit(stale_handle, NULL, inc_work, NULL, &stale_runs) == IM_ERR_BUSY,
              "stale handle submit must fail IM_ERR_BUSY and not enter p2");
        im_worker_pool *stale_stop = stale_handle;
        CHECK(im_worker_pool_stop(&stale_stop) == IM_ERR_BUSY && stale_stop == stale_handle,
              "stale handle stop must fail IM_ERR_BUSY and not stop p2");
        _Atomic int p2_runs = 0;
        CHECK(im_worker_submit(p2, NULL, inc_work, NULL, &p2_runs) == IM_STATUS_OK, "p2 remains usable");
        while (atomic_load(&p2_runs) == 0) { struct timespec ts = {0, 1000000}; nanosleep(&ts, NULL); }
        CHECK(im_worker_pool_stop(&p2) == IM_STATUS_OK && p2 == NULL, "stop replacement p2");
        CHECK(atomic_load(&stale_runs) == 0 && atomic_load(&p2_runs) == 1, "only p2 task ran");
    }

    im_worker_test_get_stats(&st);
    CHECK(st.live_allocs == 0 && st.live_tokens == 0 && st.live_targets == 0, "zero leaked allocs/tokens/targets");
    printf("WORKER_TSAN_ALL_OK\n");
    return 0;
}
'''

WIN_NATIVE_DRIVER_C = r'''
#include <impossible/window.h>
#include <impossible/worker.h>
#include "worker_internal.h"
#include <windows.h>

extern void im_win_worker_test_fail_next_wake(int fail_count);

static void write_str(const char *s) {
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD n = 0; while (s[n]) n++;
    DWORD w = 0; WriteFile(h, s, n, &w, NULL);
}

static void wk_paint(im_window *w, im_canvas *c) { (void)w; (void)c; }

typedef struct win_post_ctx {
    int producer;
    int seq;
    DWORD ui_tid;
    int *last_seq;
    int *delivered;
    int *dropped;
    int *err;
    bool close_on_first;
} win_post_ctx;

static void on_win_deliver(im_window *w, void *res) {
    win_post_ctx *c = (win_post_ctx *)res;
    if (GetCurrentThreadId() != c->ui_tid) *c->err = 1;
    if (c->seq <= c->last_seq[c->producer]) *c->err = 2;
    c->last_seq[c->producer] = c->seq;
    (*c->delivered)++;
    if (c->close_on_first) {
        im_window_close(w);
    }
}

static void on_win_drop(void *res) {
    win_post_ctx *c = (win_post_ctx *)res;
    __atomic_add_fetch(c->dropped, 1, __ATOMIC_RELAXED);
}

typedef struct prod_job {
    im_window_target *tgt;
    win_post_ctx *items;
    int count;
    int *done_counter;
} prod_job;

static void prod_job_work(void *ctx, const im_cancel_token *cancel) {
    (void)cancel;
    prod_job *pj = (prod_job *)ctx;
    for (int i = 0; i < pj->count; i++) {
        im_status s = im_window_target_post(pj->tgt, on_win_deliver, on_win_drop, &pj->items[i]);
        while (s == IM_ERR_NO_RESOURCES) {
            Sleep(1);
            s = im_window_target_post(pj->tgt, on_win_deliver, on_win_drop, &pj->items[i]);
        }
    }
    if (pj->done_counter) __atomic_add_fetch(pj->done_counter, 1, __ATOMIC_RELEASE);
}

extern uint32_t im_appearance_test_probe_resolver(void);
extern uint32_t im_host_test_probe_resolver(void);

static int g_win_dll_err = 0;
static int g_win_dll_ready = 0;
static int g_win_dll_done = 0;
static void win_dll_probe_work(void *ctx, const im_cancel_token *cancel) {
    (void)ctx; (void)cancel;
    __atomic_add_fetch(&g_win_dll_ready, 1, __ATOMIC_ACQ_REL);
    while (__atomic_load_n(&g_win_dll_ready, __ATOMIC_ACQUIRE) < 8) { Sleep(0); }
    if (im_appearance_test_probe_resolver() != 1u) __atomic_store_n(&g_win_dll_err, 1, __ATOMIC_RELAXED);
    if (im_host_test_probe_resolver() != 1u) __atomic_store_n(&g_win_dll_err, 2, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_win_dll_done, 1, __ATOMIC_RELEASE);
}

static int g_win_cancel_obs = 0;
static int g_win_cancel_running = 0;
static int g_win_cancel_cleanups = 0;
static void win_cancel_wait_work(void *ctx, const im_cancel_token *cancel) {
    (void)ctx;
    __atomic_store_n(&g_win_cancel_running, 1, __ATOMIC_RELEASE);
    while (!im_cancel_token_is_cancelled(cancel)) { Sleep(1); }
    __atomic_add_fetch(&g_win_cancel_obs, 1, __ATOMIC_RELAXED);
}
static void win_cancel_rand_work(void *ctx, const im_cancel_token *cancel) {
    (void)ctx;
    for (int i = 0; i < 64; i++) {
        if (im_cancel_token_is_cancelled(cancel)) {
            __atomic_add_fetch(&g_win_cancel_obs, 1, __ATOMIC_RELAXED);
            return;
        }
    }
}
static void win_cancel_cleanup(void *ctx) {
    (void)ctx;
    __atomic_add_fetch(&g_win_cancel_cleanups, 1, __ATOMIC_RELAXED);
}

int im_main(void) {
    DWORD ui_tid = GetCurrentThreadId();
    im_worker_pool *pool = NULL;

    /* 0. Concurrent production DLL resolvers (src/appearance.c + src/host.c) across 8 threads -> 1 LoadLibraryW each. */
    if (im_worker_pool_start(&pool, 8u) != IM_STATUS_OK) return 14;
    for (int i = 0; i < 8; i++) {
        if (im_worker_submit(pool, NULL, win_dll_probe_work, NULL, NULL) != IM_STATUS_OK) return 15;
    }
    while (__atomic_load_n(&g_win_dll_done, __ATOMIC_ACQUIRE) < 8) { Sleep(1); }
    if (im_worker_pool_stop(&pool) != IM_STATUS_OK || pool != NULL) return 16;
    if (__atomic_load_n(&g_win_dll_err, __ATOMIC_ACQUIRE) != 0) return 17;

    /* 0b. 1,000 start/stop cycles on Windows threads with zero leaks. */
    for (int cyc = 0; cyc < 1000; cyc++) {
        if (im_worker_pool_start(&pool, 1u) != IM_STATUS_OK) return 18;
        if (im_worker_pool_stop(&pool) != IM_STATUS_OK || pool != NULL) return 19;
    }

    /* 0c. Deterministic running cancellation + 200 random cancellations on native Windows pool. */
    if (im_worker_pool_start(&pool, 4u) != IM_STATUS_OK) return 20;
    {
        im_cancel_token *wtok = NULL;
        if (im_cancel_token_create(&wtok) != IM_STATUS_OK) return 21;
        if (im_worker_submit(pool, wtok, win_cancel_wait_work, NULL, NULL) != IM_STATUS_OK) return 22;
        while (!__atomic_load_n(&g_win_cancel_running, __ATOMIC_ACQUIRE)) { Sleep(1); }
        im_cancel_token_cancel(wtok);
        im_cancel_token_release(&wtok);
    }
    uint32_t rng = 0x12345678u;
    for (int i = 0; i < 200; i++) {
        im_cancel_token *tok = NULL;
        if (im_cancel_token_create(&tok) != IM_STATUS_OK) return 23;
        if (im_worker_submit(pool, tok, win_cancel_rand_work, win_cancel_cleanup, NULL) != IM_STATUS_OK) return 24;
        rng = rng * 1664525u + 1013904223u;
        if ((rng & 1u) != 0u) im_cancel_token_cancel(tok);
        im_cancel_token_release(&tok);
    }
    if (im_worker_pool_stop(&pool) != IM_STATUS_OK || pool != NULL) return 25;
    if (__atomic_load_n(&g_win_cancel_cleanups, __ATOMIC_ACQUIRE) != 200 ||
        __atomic_load_n(&g_win_cancel_obs, __ATOMIC_ACQUIRE) < 1) return 26;

    im_window *w = (im_window *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(im_window));
    if (!w) return 1;
    w->title = L"WorkerWin"; w->width = 200; w->height = 120; w->paint = wk_paint;
    if (!im_window_open(w, false)) return 2;

    im_window_target *tgt = NULL;
    if (im_window_target_create(w, &tgt) != IM_STATUS_OK || !tgt) return 3;

    /* 1. Failed PostMessageW wake rolls back cleanly without stranding subsequent posts. */
    int last_seq[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    int delivered = 0, dropped = 0, err = 0;
    win_post_ctx fail_item = {0, 1, ui_tid, last_seq, &delivered, &dropped, &err, false};
    im_win_worker_test_fail_next_wake(1);
    if (im_window_target_post(tgt, on_win_deliver, on_win_drop, &fail_item) != IM_ERR_NO_RESOURCES) return 4;
    if (delivered != 0 || dropped != 0) return 5;

    /* 2. 8 worker threads post 100,000 results -> all delivered on UI thread in strict per-producer FIFO order. */
    if (im_worker_pool_start(&pool, 8u) != IM_STATUS_OK) return 6;
    const int per_p = 12500;
    win_post_ctx *items = (win_post_ctx *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 8u * (size_t)per_p * sizeof(win_post_ctx));
    prod_job jobs[8];
    for (int p = 0; p < 8; p++) {
        for (int i = 0; i < per_p; i++) {
            items[p * per_p + i] = (win_post_ctx){p, i + 1, ui_tid, last_seq, &delivered, &dropped, &err, false};
        }
        jobs[p] = (prod_job){tgt, items + p * per_p, per_p, NULL};
        if (im_worker_submit(pool, NULL, prod_job_work, NULL, &jobs[p]) != IM_STATUS_OK) return 7;
    }
    MSG msg;
    while (delivered < 8 * per_p) {
        if (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        } else {
            Sleep(1);
        }
    }
    if (err != 0 || delivered != 8 * per_p || dropped != 0) return 8;

    /* 3. Close window while 8 producers actively post, immediately HeapFree(w) and reuse address -> 100% delivered+dropped, zero UAF. */
    delivered = 0; dropped = 0; err = 0;
    int race_done = 0;
    for (int p = 0; p < 8; p++) last_seq[p] = 0;
    const int race_p = 500;
    for (int p = 0; p < 8; p++) {
        for (int i = 0; i < race_p; i++) {
            items[p * race_p + i] = (win_post_ctx){p, i + 1, ui_tid, last_seq, &delivered, &dropped, &err, false};
        }
        jobs[p] = (prod_job){tgt, items + p * race_p, race_p, &race_done};
        if (im_worker_submit(pool, NULL, prod_job_work, NULL, &jobs[p]) != IM_STATUS_OK) return 10;
    }
    while (delivered == 0 && __atomic_load_n(&race_done, __ATOMIC_ACQUIRE) == 0) {
        if (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        } else {
            Sleep(1);
        }
    }
    im_window_close(w);
    while (w->state != NULL) {
        if (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        } else {
            Sleep(1);
        }
    }
    HeapFree(GetProcessHeap(), 0, w);
    void *reused_mem = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(im_window));
    if (!reused_mem) return 27;
    while (__atomic_load_n(&race_done, __ATOMIC_ACQUIRE) < 8) { Sleep(1); }
    if (im_worker_pool_stop(&pool) != IM_STATUS_OK || pool != NULL) return 9;
    /* Late post after window freed and address reused must invoke drop without touching freed window. */
    win_post_ctx late_item = {0, race_p + 1, ui_tid, last_seq, &delivered, &dropped, &err, false};
    if (im_window_target_post(tgt, on_win_deliver, on_win_drop, &late_item) != IM_STATUS_OK) return 11;
    int total_accounted = delivered + __atomic_load_n(&dropped, __ATOMIC_ACQUIRE);
    if (total_accounted != 8 * race_p + 1 || err != 0) return 12;
    HeapFree(GetProcessHeap(), 0, reused_mem);

    im_window_target_release(&tgt);
    HeapFree(GetProcessHeap(), 0, items);
    im_worker_test_stats st = {0};
    im_worker_test_get_stats(&st);
    if (st.live_allocs != 0 || st.live_tokens != 0 || st.live_targets != 0) return 13;

    write_str("WORKER_WIN_NATIVE_OK\n");
    return 0;
}
'''


class WorkerThreadTests(unittest.TestCase):
    def test_worker_header_c11_c23_cpp23_and_tier_boundary(self):
        cc = str(_pinned_cc())
        cxx = str(Path(cc).with_name(Path(cc).name.replace("clang", "clang++")))
        with tempfile.TemporaryDirectory(prefix="im_wk_abi_") as td:
            tmp = Path(td)
            hdr_probe = tmp / "probe.c"
            hdr_probe.write_text(
                '#include <impossible/worker.h>\n'
                'int ok(void) { return (int)IM_WORKER_MAX_THREADS == 64 ? 0 : 1; }\n',
                encoding="utf-8",
            )
            for cmd in (
                [cc, "-std=c11", "-Wall", "-Wextra", "-Werror", f"-I{ROOT / 'include'}", "-fsyntax-only", str(hdr_probe)],
                [cc, "-std=c23", "-Wall", "-Wextra", "-Werror", f"-I{ROOT / 'include'}", "-fsyntax-only", str(hdr_probe)],
                [cxx, "-std=c++23", "-Wall", "-Wextra", "-Werror", f"-I{ROOT / 'include'}", "-fsyntax-only", "-x", "c++", str(hdr_probe)],
            ):
                r = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
                self.assertEqual(r.returncode, 0, r.stderr + r.stdout)

            # Pool-only program passes Tier 0; target-posting program fails Tier 0 (PostMessageW) and passes Tier 1.
            cflags = ["-std=c23", "-O2", "-fno-builtin", "-DWIN32_LEAN_AND_MEAN", "-D_WIN32_WINNT=0x0A00",
                      "-DNTDDI_VERSION=0x0A000002", f"-I{ROOT / 'include'}", f"-I{ROOT / 'src'}", f"-I{ROOT / 'ui'}"]
            t0_c = tmp / "pool_only.c"
            t0_c.write_text(
                '#include <impossible/worker.h>\n'
                'int im_main(void) {\n'
                '    im_worker_pool *p = 0;\n'
                '    if (im_worker_pool_start(&p, 1u) != IM_STATUS_OK) return 1;\n'
                '    return im_worker_pool_stop(&p) == IM_STATUS_OK ? 0 : 2;\n'
                '}\n',
                encoding="utf-8",
            )
            t0_exe = tmp / "pool_only.exe"
            r_t0 = subprocess.run([
                cc, *cflags, "-nostdlib", "-Wl,--entry=impossible_start", "-Wl,--subsystem,console",
                str(t0_c), str(ROOT / "src/worker.c"), str(ROOT / "src/thread.c"),
                str(ROOT / "src/start.c"), str(ROOT / "src/mem.c"), str(ROOT / "src/chkstk.S"),
                "-lkernel32", "-o", str(t0_exe),
            ], capture_output=True, text=True, timeout=60)
            self.assertEqual(r_t0.returncode, 0, r_t0.stderr + r_t0.stdout)
            chk0 = subprocess.run([sys.executable, str(ROOT / "tools/check_imports.py"), str(t0_exe), "--tier", "0"],
                                  capture_output=True, text=True, timeout=30)
            self.assertEqual(chk0.returncode, 0, chk0.stdout + chk0.stderr)

            # Target-posting program must fail Tier 0 (user32.dll PostMessageW) and pass Tier 1.
            t1_c = tmp / "target_post.c"
            t1_c.write_text(WIN_NATIVE_DRIVER_C, encoding="utf-8")
            t1_exe = tmp / "target_post.exe"
            build_dir = Path(os.environ.get("IMPOSSIBLE_BUILD", ROOT / "build" / bootstrap.host()))
            ui_libs = [str(build_dir / "libImpossibleUI.a"), str(build_dir / "libImpossibleParts.a")]
            r_t1 = subprocess.run([
                cc, *cflags, "-DIM_WORKER_TEST_HOOKS", "-nostdlib", "-Wl,--entry=impossible_start", "-Wl,--subsystem,console",
                str(t1_c), str(ROOT / "src/worker.c"), str(ROOT / "src/worker_win.c"),
                str(ROOT / "src/thread.c"), str(ROOT / "src/window.c"), str(ROOT / "src/appearance.c"), str(ROOT / "src/settings.c"),
                str(ROOT / "src/pointer.c"), str(ROOT / "src/popup.c"), str(ROOT / "src/host.c"),
                str(ROOT / "src/start.c"), str(ROOT / "src/mem.c"), str(ROOT / "src/chkstk.S"),
                str(ROOT / "src/file.c"), str(ROOT / "src/text.c"), *ui_libs,
                "-lkernel32", "-luser32", "-lgdi32", "-o", str(t1_exe),
            ], capture_output=True, text=True, timeout=120)
            self.assertEqual(r_t1.returncode, 0, r_t1.stderr + r_t1.stdout)
            chk1_fail = subprocess.run([sys.executable, str(ROOT / "tools/check_imports.py"), str(t1_exe), "--tier", "0"],
                                       capture_output=True, text=True, timeout=30)
            self.assertNotEqual(chk1_fail.returncode, 0, "Tier 1 target posting must fail Tier 0 import check")
            chk1_ok = subprocess.run([sys.executable, str(ROOT / "tools/check_imports.py"), str(t1_exe), "--tier", "1"],
                                     capture_output=True, text=True, timeout=30)
            self.assertEqual(chk1_ok.returncode, 0, chk1_ok.stdout + chk1_ok.stderr)

            if _windows_host_available():
                r_win = private_desktop.run([str(t1_exe)], capture_output=True, text=True, timeout=60, check=False)
                self.assertEqual(r_win.returncode, 0, f"Windows native worker test failed rc={r_win.returncode}: {r_win.stdout}{r_win.stderr}")
                self.assertIn("WORKER_WIN_NATIVE_OK", r_win.stdout)

    def test_dll_spin_once_guards_present_in_appearance_and_host(self):
        app_src = (ROOT / "src/appearance.c").read_text(encoding="utf-8")
        host_src = (ROOT / "src/host.c").read_text(encoding="utf-8")
        self.assertIn("__atomic_compare_exchange_n(&once_state", app_src)
        self.assertIn("__atomic_compare_exchange_n(&once_state", host_src)


class WorkerThreadSanitizerHost(unittest.TestCase):
    def test_production_worker_core_under_tsan_and_planted_race_caught(self):
        clang = _linux_clang()
        if not clang:
            self.skipTest("requires Linux clang with ThreadSanitizer")
        with tempfile.TemporaryDirectory(prefix="im_wk_tsan_") as td:
            tmp = Path(td)
            drv = tmp / "tsan_driver.c"
            drv.write_text(TSAN_DRIVER_C, encoding="utf-8")
            exe = tmp / "worker_tsan"
            cmd = [
                clang, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
                "-D_POSIX_C_SOURCE=200809L", "-DIM_WORKER_TEST_HOOKS", "-fsanitize=thread", "-pthread",
                f"-I{ROOT / 'include'}", f"-I{ROOT / 'src'}",
                str(drv), str(ROOT / "src/worker.c"), str(ROOT / "src/thread.c"),
                "-o", str(exe),
            ]
            rb = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
            self.assertEqual(rb.returncode, 0, rb.stderr + rb.stdout)
            env = dict(os.environ, TSAN_OPTIONS="halt_on_error=1:second_deadlock_stack=1")
            rr = private_desktop.run([str(exe)], capture_output=True, text=True, timeout=120, env=env)
            self.assertEqual(rr.returncode, 0, f"TSan run failed rc={rr.returncode}:\n{rr.stdout}\n{rr.stderr}")
            self.assertIn("WORKER_TSAN_ALL_OK", rr.stdout)
            self.assertNotIn("WARNING: ThreadSanitizer", rr.stderr)

            # Planted race check: removing mailbox lock in im_window_target_post must be caught by TSan with exact diagnostic!
            wk_orig = (ROOT / "src/worker.c").read_text(encoding="utf-8")
            wk_racy = wk_orig.replace(
                "    (void)im_mutex_lock(&target->lock);\n    if (target->detached) {",
                "    /* planted race: lock omitted */\n    if (target->detached) {",
                1,
            ).replace(
                "        (void)im_mutex_unlock(&target->lock);\n        if (drop) drop(result);",
                "        if (drop) drop(result);",
                1,
            ).replace(
                "    target->tail = node;\n    (void)im_mutex_unlock(&target->lock);",
                "    target->tail = node;",
                1,
            )
            self.assertNotEqual(wk_orig, wk_racy)
            racy_c = tmp / "worker_racy.c"
            racy_c.write_text(wk_racy, encoding="utf-8")
            racy_exe = tmp / "worker_tsan_racy"
            rb2 = subprocess.run([
                clang, "-std=c11", "-O1", "-g", "-D_POSIX_C_SOURCE=200809L", "-DIM_WORKER_TEST_HOOKS",
                "-fsanitize=thread", "-pthread",
                f"-I{ROOT / 'include'}", f"-I{ROOT / 'src'}",
                str(drv), str(racy_c), str(ROOT / "src/thread.c"),
                "-o", str(racy_exe),
            ], capture_output=True, text=True, timeout=60)
            self.assertEqual(rb2.returncode, 0, rb2.stderr + rb2.stdout)
            rr2 = private_desktop.run([str(racy_exe)], capture_output=True, text=True, timeout=60, env=env)
            self.assertNotEqual(rr2.returncode, 0, "planted race in worker mailbox must fail under ThreadSanitizer")
            self.assertIn("WARNING: ThreadSanitizer: data race", rr2.stderr,
                          f"expected ThreadSanitizer data race diagnostic, got:\n{rr2.stderr}")


if __name__ == "__main__":
    unittest.main()
