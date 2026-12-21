/* External threading primitives for libc++ (D09 T01 §4), as an adapter over base's <impossible/thread.h>
   (D07 T01 §17). It calls no system function: every thread, lock, wait, once, key and clock is base's.
   What stays here is libc++'s own contract: errno-style results, the recursive mutex, the absolute
   wall-clock deadline of a timed wait, and nanosecond sleeps. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>
#include <impossible/base.h>
#include <impossible/thread.h>
#include "threading_abi.h"

#ifdef _WIN32
#define IM_EPERM     1
#define IM_EAGAIN    11
#define IM_ENOMEM    12
#define IM_EBUSY     16
#define IM_EINVAL    22
#define IM_EDEADLK   36
#define IM_ETIMEDOUT 138
#else
#include <errno.h>
#define IM_EPERM     EPERM
#define IM_EAGAIN    EAGAIN
#define IM_ENOMEM    ENOMEM
#define IM_EBUSY     EBUSY
#define IM_EINVAL    EINVAL
#define IM_EDEADLK   EDEADLK
#define IM_ETIMEDOUT ETIMEDOUT
#endif

/* The longest finite wait base takes in one call, in milliseconds. */
#define IM_MS_CHUNK_MAX 0xFFFFFFFEULL

_Static_assert(sizeof(__libcpp_mutex_t) == sizeof(im_mutex), "mutex storage size");
_Static_assert(_Alignof(__libcpp_mutex_t) == _Alignof(im_mutex), "mutex storage align");
_Static_assert(sizeof(__libcpp_condvar_t) == sizeof(im_cond), "condvar storage size");
_Static_assert(_Alignof(__libcpp_condvar_t) == _Alignof(im_cond), "condvar storage align");
_Static_assert(sizeof(__libcpp_exec_once_flag) == sizeof(im_once), "once storage size");
_Static_assert(_Alignof(__libcpp_exec_once_flag) == _Alignof(im_once), "once storage align");

static inline im_mutex *im_as_mutex(__libcpp_mutex_t *m) { return (im_mutex *)(void *)m; }
static inline im_cond *im_as_cond(__libcpp_condvar_t *cv) { return (im_cond *)(void *)cv; }
static inline im_once *im_as_once(__libcpp_exec_once_flag *flag) { return (im_once *)(void *)flag; }

extern bool __im_mutex_is_owned(const im_mutex *mutex);

/* base's results as the errno values libc++ expects. */
static int im_errno(im_status s) {
    switch (s) {
    case IM_STATUS_OK: return 0;
    case IM_ERR_NO_MEMORY: return IM_ENOMEM;
    case IM_ERR_CLOCK:
    case IM_ERR_NO_RESOURCES: return IM_EAGAIN;
    case IM_ERR_TIMEOUT: return IM_ETIMEDOUT;
    case IM_ERR_NOT_OWNER: return IM_EPERM;
    case IM_ERR_DEADLOCK: return IM_EDEADLK;
    case IM_ERR_BUSY: return IM_EBUSY;
    case IM_ERR_INVALID: return IM_EINVAL;
    }
    return IM_EINVAL;
}

/* A positive nanosecond span as a finite millisecond wait: part of a millisecond rounds up to 1, and a span
   longer than the longest finite wait is cut to it. */
static uint32_t im_ns_to_chunk_ms(uint64_t rem_ns) {
    if (rem_ns == 0ULL) return 0u;
    uint64_t ms = (rem_ns - 1ULL) / 1000000ULL + 1ULL;
    if (ms > IM_MS_CHUNK_MAX) ms = IM_MS_CHUNK_MAX;
    return (uint32_t)ms;
}

/* -------------------------------------------------------------------------- */
/* Mutexes                                                                    */
/* -------------------------------------------------------------------------- */

int __libcpp_mutex_lock(__libcpp_mutex_t *m) {
    if (!m) return IM_EINVAL;
    return im_errno(im_mutex_lock(im_as_mutex(m)));
}

bool __libcpp_mutex_trylock(__libcpp_mutex_t *m) {
    if (!m) return false;
    return im_mutex_trylock(im_as_mutex(m));
}

int __libcpp_mutex_unlock(__libcpp_mutex_t *m) {
    if (!m) return IM_EINVAL;
    return im_errno(im_mutex_unlock(im_as_mutex(m)));
}

int __libcpp_mutex_destroy(__libcpp_mutex_t *m) {
    if (!m) return IM_EINVAL;
    return im_errno(im_mutex_destroy(im_as_mutex(m)));
}

int __libcpp_recursive_mutex_init(__libcpp_recursive_mutex_t *m) {
    if (!m) return IM_EINVAL;
    *im_as_mutex(&m->__m) = (im_mutex)IM_MUTEX_INIT;
    __atomic_store_n(&m->__owner, 0ULL, __ATOMIC_RELAXED);
    m->__depth = 0u;
    return 0;
}

int __libcpp_recursive_mutex_lock(__libcpp_recursive_mutex_t *m) {
    if (!m) return IM_EINVAL;
    if (__im_mutex_is_owned(im_as_mutex(&m->__m))) {
        if (m->__depth == UINT32_MAX) return IM_EAGAIN;
        m->__depth++;
        return 0;
    }
    int err = im_errno(im_mutex_lock(im_as_mutex(&m->__m)));
    if (err != 0) return err;
    m->__depth = 1u;
    return 0;
}

bool __libcpp_recursive_mutex_trylock(__libcpp_recursive_mutex_t *m) {
    if (!m) return false;
    if (__im_mutex_is_owned(im_as_mutex(&m->__m))) {
        if (m->__depth == UINT32_MAX) return false;
        m->__depth++;
        return true;
    }
    if (!im_mutex_trylock(im_as_mutex(&m->__m))) return false;
    m->__depth = 1u;
    return true;
}

int __libcpp_recursive_mutex_unlock(__libcpp_recursive_mutex_t *m) {
    if (!m) return IM_EINVAL;
    if (!__im_mutex_is_owned(im_as_mutex(&m->__m))) {
        return IM_EPERM;
    }
    if (m->__depth > 1u) {
        m->__depth--;
        return 0;
    }
    m->__depth = 0u;
    return im_errno(im_mutex_unlock(im_as_mutex(&m->__m)));
}

int __libcpp_recursive_mutex_destroy(__libcpp_recursive_mutex_t *m) {
    if (!m) return IM_EINVAL;
    return im_errno(im_mutex_destroy(im_as_mutex(&m->__m)));
}

/* -------------------------------------------------------------------------- */
/* Condition variables                                                        */
/* -------------------------------------------------------------------------- */

int __libcpp_condvar_signal(__libcpp_condvar_t *cv) {
    if (!cv) return IM_EINVAL;
    return im_errno(im_cond_signal(im_as_cond(cv)));
}

int __libcpp_condvar_broadcast(__libcpp_condvar_t *cv) {
    if (!cv) return IM_EINVAL;
    return im_errno(im_cond_broadcast(im_as_cond(cv)));
}

int __libcpp_condvar_wait(__libcpp_condvar_t *cv, __libcpp_mutex_t *m) {
    if (!cv || !m) return IM_EINVAL;
    return im_errno(im_cond_wait(im_as_cond(cv), im_as_mutex(m)));
}

/* libc++ gives an absolute wall-clock deadline: wait in finite steps and read the wall clock again after each,
   so a step that ends early, a long deadline and a clock set back all end at the deadline. */
int __libcpp_condvar_timedwait(__libcpp_condvar_t *cv, __libcpp_mutex_t *m, __libcpp_timespec_t *ts) {
    if (!cv || !m || !ts) return IM_EINVAL;
    if (ts->tv_nsec < 0 || ts->tv_nsec >= 1000000000L) return IM_EINVAL;
    if (!__im_mutex_is_owned(im_as_mutex(m))) {
        return IM_EPERM;
    }
    for (;;) {
        int64_t now_ns = im_clock_wall_ns();
        int64_t now_sec = now_ns / 1000000000LL;
        int64_t now_rem = now_ns % 1000000000LL;
        if (now_rem < 0) { now_sec -= 1; now_rem += 1000000000LL; }

        /* Compare before subtracting so an extreme tv_sec (INT64_MIN) cannot overflow. */
        int64_t tsec = (int64_t)ts->tv_sec;
        int64_t tnsec = (int64_t)ts->tv_nsec;
        if (tsec < now_sec || (tsec == now_sec && tnsec <= now_rem)) {
            return IM_ETIMEDOUT;
        }

        uint64_t sec_diff = (uint64_t)(tsec - now_sec);
        int64_t nsec_diff = tnsec - now_rem;
        if (nsec_diff < 0) { sec_diff -= 1ULL; nsec_diff += 1000000000LL; }

        uint32_t chunk_ms;
        if (sec_diff > (IM_MS_CHUNK_MAX / 1000ULL)) {
            chunk_ms = (uint32_t)IM_MS_CHUNK_MAX;
        } else {
            chunk_ms = im_ns_to_chunk_ms(sec_diff * 1000000000ULL + (uint64_t)nsec_diff);
        }

        im_status r = im_cond_wait_ms(im_as_cond(cv), im_as_mutex(m), chunk_ms);
        if (r == IM_STATUS_OK) return 0;
        if (r != IM_ERR_TIMEOUT) return im_errno(r);
    }
}

int __libcpp_condvar_destroy(__libcpp_condvar_t *cv) {
    if (!cv) return IM_EINVAL;
    return im_errno(im_cond_destroy(im_as_cond(cv)));
}

/* -------------------------------------------------------------------------- */
/* Once                                                                       */
/* -------------------------------------------------------------------------- */

static void im_cxx_once_call(void *context) {
    void (*routine)(void) = (void (*)(void))context;
    routine();
}

int __libcpp_execute_once(__libcpp_exec_once_flag *flag, void (*init_routine)(void)) {
    if (!flag || !init_routine) return IM_EINVAL;
    return im_errno(im_once_run(im_as_once(flag), im_cxx_once_call, (void *)init_routine));
}

/* -------------------------------------------------------------------------- */
/* Threads                                                                    */
/* -------------------------------------------------------------------------- */

bool __libcpp_thread_id_equal(__libcpp_thread_id t1, __libcpp_thread_id t2) {
    return t1 == t2;
}

bool __libcpp_thread_id_less(__libcpp_thread_id t1, __libcpp_thread_id t2) {
    return t1 < t2;
}

bool __libcpp_thread_isnull(const __libcpp_thread_t *t) {
    return !t || *t == 0u;
}

/* libc++'s routine returns a value base's does not take; this box carries it to the thread and is freed there. */
typedef struct im_cxx_thread_start {
    void *(*func)(void *);
    void *arg;
} im_cxx_thread_start;

static void im_cxx_thread_entry(void *context) {
    im_cxx_thread_start start = *(const im_cxx_thread_start *)context;
    im_free(context);
    (void)start.func(start.arg);
}

int __libcpp_thread_create(__libcpp_thread_t *t, void *(*func)(void *), void *arg) {
    if (!t || !func) return IM_EINVAL;
    im_cxx_thread_start *start = (im_cxx_thread_start *)im_alloc(sizeof(*start));
    if (!start) return IM_ENOMEM;
    start->func = func;
    start->arg = arg;
    im_thread *thread = NULL;
    im_status s = im_thread_start(&thread, im_cxx_thread_entry, start);
    if (s != IM_STATUS_OK) {
        im_free(start);
        return im_errno(s);
    }
    *t = (uintptr_t)thread;
    return 0;
}

__libcpp_thread_id __libcpp_thread_get_current_id(void) {
    return im_thread_id();
}

__libcpp_thread_id __libcpp_thread_get_id(const __libcpp_thread_t *t) {
    if (!t || *t == 0u) return 0ULL;
    return im_thread_handle_id((const im_thread *)*t);
}

int __libcpp_thread_join(__libcpp_thread_t *t) {
    if (!t || *t == 0u) return IM_EINVAL;
    im_thread *thread = (im_thread *)*t;
    im_status s = im_thread_join(&thread);
    if (s == IM_STATUS_OK) *t = 0u;
    return s == IM_ERR_NO_RESOURCES ? IM_EINVAL : im_errno(s);
}

int __libcpp_thread_detach(__libcpp_thread_t *t) {
    if (!t || *t == 0u) return IM_EINVAL;
    im_thread *thread = (im_thread *)*t;
    im_status s = im_thread_detach(&thread);
    if (s == IM_STATUS_OK) *t = 0u;
    return s == IM_ERR_NO_RESOURCES ? IM_EINVAL : im_errno(s);
}

void __libcpp_thread_yield(void) {
    im_thread_yield();
}

/* Sleeps at least `ns` nanoseconds of monotonic time, in whole-millisecond steps rounded up. */
void __im_thread_sleep_ns(long long ns) {
    if (ns <= 0) return;
    int64_t start = im_clock_monotonic_ns();
    uint64_t target_delta = (uint64_t)ns;
    for (;;) {
        int64_t now = im_clock_monotonic_ns();
        uint64_t elapsed = (now > start) ? (uint64_t)(now - start) : 0ULL;
        if (elapsed >= target_delta) break;
        im_thread_sleep_ms(im_ns_to_chunk_ms(target_delta - elapsed));
    }
}

/* -------------------------------------------------------------------------- */
/* Thread-local keys                                                          */
/* -------------------------------------------------------------------------- */

int __libcpp_tls_create(__libcpp_tls_key *key, void (*at_exit)(void *)) {
    if (!key) return IM_EINVAL;
    return im_errno(im_tls_create(key, at_exit));
}

void *__libcpp_tls_get(__libcpp_tls_key key) {
    return im_tls_get(key);
}

int __libcpp_tls_set(__libcpp_tls_key key, void *val) {
    return im_errno(im_tls_set(key, val));
}
