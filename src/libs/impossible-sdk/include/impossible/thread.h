/* Impossible SDK: threads, locks, condition variables, one-time initialisation, thread-local keys and clocks. Tier 0.
   The SDK's base implements these over the system; a program includes no system header to use them.
   Every function returns an im_status (IM_STATUS_OK is 0) or a plain value, and none aborts. */
#pragma once

#include <impossible/base.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The result of a thread or lock call. */
typedef enum im_status {
    IM_STATUS_OK = 0,         /* The call did what it was asked. */
    IM_ERR_NO_MEMORY = 1,     /* The SDK could not allocate what the call needs. */
    IM_ERR_NO_RESOURCES = 2,  /* The system refused a thread, a key, or a wait on a thread. */
    IM_ERR_TIMEOUT = 3,       /* A timed wait ended before it was woken. */
    IM_ERR_NOT_OWNER = 4,     /* The calling thread does not hold the mutex it unlocks or waits with. */
    IM_ERR_DEADLOCK = 5,      /* A thread tried to join itself. */
    IM_ERR_INVALID = 6,       /* A null argument, or an empty or already consumed thread handle. */
    IM_ERR_BUSY = 7,          /* A mutex is destroyed while it is held. */
    IM_ERR_CLOCK = 8          /* Host time or its local calendar conversion is unavailable. */
} im_status;

/* A non-recursive mutex. Start it as IM_MUTEX_INIT; do not copy or move it after first use. */
typedef struct im_mutex {
    uintptr_t state_; /* The system lock word, or the test host's lazily made lock. */
    uint64_t owner_;  /* The holder's thread token, 0 when free. */
} im_mutex;

/* A condition variable. Start it as IM_COND_INIT; do not copy or move it after first use. */
typedef struct im_cond {
    uintptr_t state_; /* The system condition word, or the test host's lazily made condition. */
} im_cond;

/* A one-time initialisation flag. Start it as IM_ONCE_INIT. */
typedef struct im_once {
    uintptr_t state_; /* The system once word. */
} im_once;

/* A started thread. It is joinable until im_thread_join or im_thread_detach consumes it. */
typedef struct im_thread im_thread;

/* A thread-local key made by im_tls_create. */
typedef uint32_t im_tls_key;

/* The initial value of an im_mutex. */
#define IM_MUTEX_INIT {0u, 0u}

/* The initial value of an im_cond. */
#define IM_COND_INIT {0u}

/* The initial value of an im_once. */
#define IM_ONCE_INIT {0u}

/* A timeout that never ends. */
#define IM_WAIT_FOREVER UINT32_MAX

/* Takes the mutex, waiting for it. IM_ERR_NO_MEMORY only on the test host. */
im_status im_mutex_lock(im_mutex *mutex);

/* Takes the mutex if it is free and returns true, or returns false at once. */
bool im_mutex_trylock(im_mutex *mutex);

/* Gives the mutex back. IM_ERR_NOT_OWNER, and nothing changes, when the caller does not hold it. */
im_status im_mutex_unlock(im_mutex *mutex);

/* Frees what the mutex holds and makes it IM_MUTEX_INIT again. IM_ERR_BUSY while it is held. */
im_status im_mutex_destroy(im_mutex *mutex);

/* Releases the mutex, sleeps until woken, and takes the mutex again before returning.
   The caller must hold the mutex (IM_ERR_NOT_OWNER otherwise). A wake may come without a signal:
   check the condition in a loop. */
im_status im_cond_wait(im_cond *cond, im_mutex *mutex);

/* As im_cond_wait, with a monotonic timeout of `milliseconds`: 0 polls without sleeping, IM_WAIT_FOREVER never
   times out, and any finite non-zero value waits at least `milliseconds` before returning IM_ERR_TIMEOUT. Returns
   IM_STATUS_OK if woken sooner; the mutex is held again on every return. */
im_status im_cond_wait_ms(im_cond *cond, im_mutex *mutex, uint32_t milliseconds);

/* Wakes one thread waiting on the condition, if any. */
im_status im_cond_signal(im_cond *cond);

/* Wakes every thread waiting on the condition. */
im_status im_cond_broadcast(im_cond *cond);

/* Frees what the condition holds and makes it IM_COND_INIT again. Call it with no thread waiting. */
im_status im_cond_destroy(im_cond *cond);

/* Runs `routine(context)` once for the flag. Every caller returns after it has finished, and sees what it wrote. */
im_status im_once_run(im_once *once, void (*routine)(IM_CONTEXT void *context), IM_CONTEXT void *context);

/* Starts a thread running `routine(context)` and gives its handle in *thread. `context` belongs to the caller
   and must stay valid until `routine` returns. On failure *thread is untouched and nothing is left behind. */
im_status im_thread_start(im_thread **thread, void (*routine)(IM_CONTEXT void *context), IM_CONTEXT void *context);

/* Waits for the thread to end, frees its handle and sets *thread to NULL. Requires exclusive access to *thread:
   consumption invalidates any alias, and a cleared or NULL handle returns IM_ERR_INVALID. Returns IM_ERR_DEADLOCK
   from the thread itself. When the system fails the wait or close, the handle stays owned and *thread is
   untouched so the call may be repeated. */
im_status im_thread_join(im_thread **thread);

/* Lets the thread run on without a join, frees its handle when it ends and sets *thread to NULL. Requires
   exclusive access to *thread: consumption invalidates any alias, and a cleared or NULL handle returns
   IM_ERR_INVALID. When the system fails the close, the handle stays owned and *thread is untouched so the call
   may be repeated. */
im_status im_thread_detach(im_thread **thread);

/* The calling thread's non-zero 64-bit number: unique in the process and never reused for SDK-started threads
   and all threads while FLS is available (on Windows Tier 0, identity and TLS slots are backed by FLS, so a
   host that switches Windows fibers on one OS thread observes per-fiber FLS state). Under Tier 0 FLS exhaustion
   on Windows, up to 256 host-created threads use a static fallback table keyed by native TID and stack base (an
   exited host thread's slot can match a later host thread reusing both); beyond 256 slots, an overflow caller
   gets a high-bit native TID that can change on FLS recovery or match another overflow caller reusing that TID. */
uint64_t im_thread_id(void);

/* The number of the thread a handle names, as im_thread_id gives it inside that thread, or 0 for NULL. */
uint64_t im_thread_handle_id(const im_thread *thread);

/* Lets another ready thread run. */
void im_thread_yield(void);

/* Sleeps for at least `milliseconds` of monotonic time. */
void im_thread_sleep_ms(uint32_t milliseconds);

/* Makes a process-lifetime thread-local key (create once and reuse; returns IM_ERR_NO_RESOURCES when exhausted;
   on Windows Tier 0, slots are backed by FLS so fiber switching on one OS thread uses per-fiber FLS state).
   `destructor`, when not NULL, runs with a thread's non-NULL value when that thread ends. */
im_status im_tls_create(im_tls_key *key, void (*destructor)(IM_CONTEXT void *value));

/* The calling thread's value for the key, NULL when it has none. */
IM_CONTEXT void *im_tls_get(im_tls_key key);

/* Sets the calling thread's value for the key. */
im_status im_tls_set(im_tls_key key, IM_CONTEXT void *value);

/* Nanoseconds on a clock that only moves forward, from an unspecified start. */
int64_t im_clock_monotonic_ns(void);

/* Nanoseconds since 1970-01-01 00:00 UTC on the system clock, which the user may set. */
int64_t im_clock_wall_ns(void);

/* Gregorian year (1 to 9999), month (1 to 12) and day of month (1 to 31). */
typedef struct im_local_date {
    int year;
    int month;
    int day;
} im_local_date;

/* Samples the system clock once and returns the date in the current host time zone.
   Returns IM_STATUS_OK, IM_ERR_INVALID for NULL, or IM_ERR_CLOCK if the date is unavailable.
   On failure the caller's output stays unchanged. Concurrent callers may use separate outputs. */
im_status im_clock_local_date(im_local_date *out);

#ifdef __cplusplus
}
#endif
