/* Impossible SDK: private interface between portable src/worker.c and Tier 1 src/worker_win.c. */
#pragma once

#include <impossible/worker.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef bool (*im_worker_wake_fn)(IM_CONTEXT void *wake_ctx);

/* Maximum results delivered per UI-thread wake dispatch so floods never starve input/paint. */
#define IM_WORKER_DRAIN_BATCH_MAX 64u

/* Creates a target backed by an explicit wake callback (used by src/worker_win.c and Linux TSan tests).
   Initial refcount is 2 (1 for *out_target caller, 1 for the window/host attachment released by detach). */
im_status im_worker_target_create_core(struct im_window *window,
                                       im_worker_wake_fn wake_fn,
                                       IM_CONTEXT void *wake_ctx,
                                       im_window_target **out_target);

/* Registers an optional UI-thread fallback scheduler (e.g. SetTimer) invoked when continuation wake_fn fails. */
void im_worker_target_set_retry_wake(im_window_target *target, im_worker_wake_fn retry_wake_fn);

/* Drains at most IM_WORKER_DRAIN_BATCH_MAX FIFO results on the UI thread (outside locks),
   suppressing nested re-entrant drains to preserve strict FIFO order and re-arming wake if more remain. */
void im_worker_target_drain(IM_CONTEXT void *target_ptr);

/* Atomically detaches target from its window (idempotent), drops every remaining queued item outside locks,
   and releases the window's reference to target. */
void im_worker_target_detach(IM_CONTEXT void *target_ptr);

#ifdef IM_WORKER_TEST_HOOKS
typedef struct im_worker_test_stats {
    int64_t live_allocs;
    int64_t live_tokens;
    int64_t live_targets;
    uint64_t wake_calls;
} im_worker_test_stats;

void im_worker_test_get_stats(im_worker_test_stats *out);
void im_worker_test_reset_wake_count(void);
void im_worker_test_fail_next_alloc(int fail_after);
void im_worker_test_fail_next_thread_start(int fail_after);
#endif

#ifdef __cplusplus
}
#endif
