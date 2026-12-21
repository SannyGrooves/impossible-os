/* Impossible SDK: Windows Tier 1 PostMessageW wake bridge for im_window_target_create. */
#include "worker_internal.h"
#include "window_state.h"
#include <windows.h>

#ifdef IM_WORKER_TEST_HOOKS
static int g_fail_next_win_wake = 0;

void im_win_worker_test_fail_next_wake(int fail_count) {
    __atomic_store_n(&g_fail_next_win_wake, fail_count > 0 ? fail_count : 0, __ATOMIC_RELEASE);
}
#endif

static bool win_post_worker_wake(IM_CONTEXT void *wake_ctx) {
    HWND hwnd = (HWND)wake_ctx;
    if (!hwnd) return false;
#ifdef IM_WORKER_TEST_HOOKS
    int prev = __atomic_load_n(&g_fail_next_win_wake, __ATOMIC_ACQUIRE);
    while (prev > 0) {
        if (__atomic_compare_exchange_n(&g_fail_next_win_wake, &prev, prev - 1, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            return false;
        }
    }
#endif
    return PostMessageW(hwnd, IM_MSG_WORKER_RESULT, 0, 0) != 0;
}

static bool win_schedule_worker_retry(IM_CONTEXT void *wake_ctx) {
    HWND hwnd = (HWND)wake_ctx;
    if (!hwnd) return false;
    return SetTimer(hwnd, IM_WORKER_RETRY_TIMER_ID, 1u, NULL) != 0;
}

im_status im_window_target_create(im_window *window, im_window_target **out_target) {
    if (!window || !out_target) return IM_ERR_INVALID;
    if (!window->state || !window->state->native || window->state->closing || window->state->close_pending) {
        return IM_ERR_INVALID;
    }
    if (!im_win_is_ui_thread()) return IM_ERR_INVALID;
    im_window_state *st = window->state;
    /* If a target is already attached to this open window, retain and return it so multiple callers share one FIFO. */
    if (st->worker_ctx) {
        im_window_target *existing = (im_window_target *)st->worker_ctx;
        im_window_target_retain(existing);
        *out_target = existing;
        return IM_STATUS_OK;
    }
    im_window_target *target = NULL;
    im_status s = im_worker_target_create_core(window, win_post_worker_wake, (void *)st->native, &target);
    if (s != IM_STATUS_OK) return s;
    im_worker_target_set_retry_wake(target, win_schedule_worker_retry);
    st->worker_drain_fn = im_worker_target_drain;
    st->worker_detach_fn = im_worker_target_detach;
    st->worker_ctx = target;
    *out_target = target;
    return IM_STATUS_OK;
}
