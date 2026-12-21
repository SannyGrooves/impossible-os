/* Test-only fault and clock hooks for src/thread.c (D07 T01 §17).
   Compiled in only with -DIM_THREADING_TEST_HOOKS; a test fixture defines g_im_thread_hooks. */
#pragma once

#ifdef IM_THREADING_TEST_HOOKS
#include <stdbool.h>
#include <stdint.h>

struct im_thread;

typedef struct im_thread_hooks {
    bool fail_alloc;          /* im_thread_start: the control block allocation fails (IM_ERR_NO_MEMORY). */
    bool fail_create;         /* im_thread_start: one-shot system thread refusal (IM_ERR_NO_RESOURCES). */
    bool fail_wait;           /* im_thread_join: the system wait fails. */
    bool fail_close;          /* im_thread_join and im_thread_detach: the system close fails. */
    bool fail_tls_create;     /* im_tls_create: simulates TLS key exhaustion (IM_ERR_NO_RESOURCES). */
    bool fail_fls_set;        /* Every worker identity store fails. */
    bool fail_fls_set_once;   /* The next worker identity store fails. */
    bool fail_fls_alloc;      /* Simulates FLS key allocation failure (im_os_ensure_tid_fls returns false). */
    unsigned date_samples;
    bool fail_date_read;
    bool fail_date_conversion;
    bool invalid_date;
    bool sync_dates;
    const uint16_t *zone_key; /* Windows dynamic time zone key for this sample. */
    bool override_unix_ns;    /* Wall and calendar clocks sample fake_unix_ns. */
    int64_t fake_unix_ns;
    bool override_mono_ns;    /* im_clock_monotonic_ns returns fake_mono_ns. */
    int64_t fake_mono_ns;
    bool fake_cond_waits;     /* im_cond_wait_ms: each system wait times out at once and advances fake_mono_ns. */
    int sleep_calls;
    uint32_t last_sleep_ms;
    int cond_wait_calls;
    uint32_t last_cond_wait_ms;
    bool force_cond_chunk_timeout_then_advance; /* im_cond_wait_ms times out at once and advances fake_unix_ns. */
    uint64_t alloc_count;
    uint64_t free_count;
} im_thread_hooks;

extern im_thread_hooks g_im_thread_hooks;

/* True once the OS thread for t has finished running (kernel handle signalled on Windows, kernel tgkill ESRCH on Linux). */
bool __im_test_thread_has_exited(const struct im_thread *t);
#endif
