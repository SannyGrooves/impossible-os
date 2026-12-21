/* Impossible SDK: worker thread pools, cooperative cancellation, and ordered UI-thread result posting.
   Pool and cancellation primitives require Tier 0 (include/impossible/thread.h).
   UI-thread result posting (im_window_target_create) requires Tier 1 (include/impossible/window.h). */
#pragma once

#include <impossible/base.h>
#include <impossible/thread.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Forward declaration of top-level window handle from <impossible/window.h>. */
struct im_window;

/* Maximum number of worker threads permitted in one im_worker_pool. */
#define IM_WORKER_MAX_THREADS 64u

/* Opaque fixed-size worker thread pool. */
typedef struct im_worker_pool im_worker_pool;

/* Opaque reference-counted cooperative cancellation token. */
typedef struct im_cancel_token im_cancel_token;

/* Opaque reference-counted UI-thread result posting target bound to one open im_window. */
typedef struct im_window_target im_window_target;

/* Starts a fixed-size worker pool with thread_count threads (1..IM_WORKER_MAX_THREADS).
   On failure *out_pool is untouched and any partially started threads are stopped and joined. */
im_status im_worker_pool_start(im_worker_pool **out_pool, uint32_t thread_count);

/* Closes admission, drains queued work via on_cleanup, joins all worker threads, frees the pool,
   and sets *pool to NULL. Returns IM_ERR_DEADLOCK if called from one of the pool's own worker threads. */
im_status im_worker_pool_stop(im_worker_pool **pool);

/* Submits one work item to pool. If token is non-NULL, the pool retains its own reference until completion.
   Returns IM_ERR_INVALID on NULL pool/work or IM_ERR_BUSY if the pool is stopping (caller keeps ctx ownership).
   Once accepted (IM_STATUS_OK), ownership of ctx transfers and on_cleanup (if non-NULL) runs exactly once
   after work returns or when skipped due to cancellation or pool shutdown. */
im_status im_worker_submit(im_worker_pool *pool, im_cancel_token *token,
                           void (*work)(IM_CONTEXT void *ctx, const im_cancel_token *cancel),
                           void (*on_cleanup)(IM_CONTEXT void *ctx),
                           IM_CONTEXT void *ctx);

/* Creates a new cancellation token with reference count 1 (uncancelled). */
im_status im_cancel_token_create(im_cancel_token **out_token);

/* Increments token's reference count atomically. Safe from any thread; no-op on NULL. */
void im_cancel_token_retain(im_cancel_token *token);

/* Marks token cancelled atomically. Safe from any thread at any time; no-op on NULL. */
void im_cancel_token_cancel(im_cancel_token *token);

/* Returns true once im_cancel_token_cancel has been called on token; false for NULL or uncancelled. */
bool im_cancel_token_is_cancelled(const im_cancel_token *token);

/* Decrements token's reference count, freeing it at zero, and sets *token to NULL. Safe from any thread. */
void im_cancel_token_release(im_cancel_token **token);

/* Creates a reference-counted UI-thread posting target bound to an open top-level im_window (Tier 1).
   Must be called on the window's UI thread while window is open. The target remains valid to hold and post to
   from worker threads even after window closes or is freed; late posts after close invoke drop(result) cleanly. */
im_status im_window_target_create(struct im_window *window, im_window_target **out_target);

/* Increments target's reference count atomically before sharing with another thread. No-op on NULL. */
void im_window_target_retain(im_window_target *target);

/* Decrements target's reference count, freeing it at zero, and sets *target to NULL. Safe from any thread. */
void im_window_target_release(im_window_target **target);

/* Posts one result to target's UI thread in strict FIFO enqueue order (Tier 1).
   If target's window has already begun closing or closed, calls drop(result) outside locks and returns IM_STATUS_OK.
   If wake posting fails, rolls back the queued item and returns IM_ERR_NO_RESOURCES (caller keeps result ownership).
   Returns IM_ERR_INVALID on NULL target or NULL deliver without calling drop. */
im_status im_window_target_post(im_window_target *target,
                                void (*deliver)(struct im_window *window, IM_CONTEXT void *result),
                                void (*drop)(IM_CONTEXT void *result),
                                IM_CONTEXT void *result);

#ifdef __cplusplus
}
#endif
