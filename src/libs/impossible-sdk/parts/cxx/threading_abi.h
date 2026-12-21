/* Shared C/C++ ABI declarations for libc++ external threading (D09 T01 §4, moved onto base by D07 T01 §17).
   Included by parts/cxx/threading.c (C23) and inside _LIBCPP_BEGIN_NAMESPACE_STD by parts/cxx/__external_threading
   (C++23). Includes no SDK C header so consumer macros (such as #define context 1) cannot break libc++ headers.
   All member and parameter names use implementation-reserved identifiers. */
#pragma once

#if !defined(__cplusplus) || !defined(_LIBCPP_BEGIN_NAMESPACE_STD)
#ifndef __cplusplus
#include <stdbool.h>
#endif
#include <stddef.h>
#include <stdint.h>
#endif

/* Marks an untyped context pointer passed back to its caller; expands to nothing in C and C++. */
#ifndef IM_CONTEXT
#define IM_CONTEXT
#endif

/* Absolute wall-clock timestamp used by timed condition-variable waits. */
typedef struct timespec __libcpp_timespec_t;

/* Non-recursive mutex: layout matches base's im_mutex (checked by _Static_assert in threading.c). */
typedef struct __im_libcpp_mutex {
    uintptr_t __state;
    uint64_t __owner;
} __libcpp_mutex_t;

/* Recursive mutex: base's im_mutex storage plus nesting depth (__owner reserved for ABI layout compatibility;
   ownership checks read the embedded mutex via __im_mutex_is_owned). */
typedef struct __im_libcpp_recursive_mutex {
    __libcpp_mutex_t __m;
    uint64_t __owner;
    uint32_t __depth;
} __libcpp_recursive_mutex_t;

/* Condition variable: layout matches base's im_cond (checked by _Static_assert in threading.c). */
typedef struct __im_libcpp_condvar {
    uintptr_t __state;
} __libcpp_condvar_t;

/* One-time initialisation flag: layout matches base's im_once (checked by _Static_assert in threading.c). */
typedef struct __im_libcpp_exec_once {
    uintptr_t __state;
} __libcpp_exec_once_flag;

/* Scalar thread identifier (base's im_thread_id: unique for SDK-started threads and when FLS is available). */
typedef uint64_t __libcpp_thread_id;

/* Opaque thread handle (base's struct im_thread pointer cast to uintptr_t, 0 when empty). */
typedef uintptr_t __libcpp_thread_t;

/* Thread-local storage key (base's im_tls_key). */
typedef uint32_t __libcpp_tls_key;

#ifdef __cplusplus
static_assert(sizeof(__libcpp_mutex_t) == 16, "mutex ABI size");
static_assert(sizeof(__libcpp_recursive_mutex_t) == 32, "recursive mutex ABI size");
static_assert(sizeof(__libcpp_condvar_t) == 8, "condvar ABI size");
static_assert(sizeof(__libcpp_thread_id) == 8, "thread id ABI size");
static_assert(sizeof(__libcpp_thread_t) == sizeof(uintptr_t), "thread handle ABI size");
static_assert(sizeof(__libcpp_tls_key) == 4, "tls key ABI size");
extern "C" {
#else
_Static_assert(sizeof(__libcpp_mutex_t) == 16, "mutex ABI size");
_Static_assert(sizeof(__libcpp_recursive_mutex_t) == 32, "recursive mutex ABI size");
_Static_assert(sizeof(__libcpp_condvar_t) == 8, "condvar ABI size");
_Static_assert(sizeof(__libcpp_thread_id) == 8, "thread id ABI size");
_Static_assert(sizeof(__libcpp_thread_t) == sizeof(uintptr_t), "thread handle ABI size");
_Static_assert(sizeof(__libcpp_tls_key) == 4, "tls key ABI size");
#endif

/* Sleeps the calling thread for at least __ns nanoseconds using monotonic elapsed time. */
void __im_thread_sleep_ns(long long __ns);

/* Initialises a recursive mutex storage block. */
int __libcpp_recursive_mutex_init(__libcpp_recursive_mutex_t *__m);

/* Acquires a recursive mutex, incrementing nesting depth if already held by the caller. */
int __libcpp_recursive_mutex_lock(__libcpp_recursive_mutex_t *__m);

/* Attempts to acquire a recursive mutex without blocking. */
bool __libcpp_recursive_mutex_trylock(__libcpp_recursive_mutex_t *__m);

/* Releases one recursion level of a recursive mutex held by the caller. */
int __libcpp_recursive_mutex_unlock(__libcpp_recursive_mutex_t *__m);

/* Destroys a recursive mutex; returns EBUSY if still owned. */
int __libcpp_recursive_mutex_destroy(__libcpp_recursive_mutex_t *__m);

/* Acquires a non-recursive mutex exclusively. */
int __libcpp_mutex_lock(__libcpp_mutex_t *__m);

/* Attempts to acquire a non-recursive mutex without blocking. */
bool __libcpp_mutex_trylock(__libcpp_mutex_t *__m);

/* Releases a non-recursive mutex held by the caller; returns EPERM if not owned. */
int __libcpp_mutex_unlock(__libcpp_mutex_t *__m);

/* Destroys a non-recursive mutex; returns EBUSY if still owned. */
int __libcpp_mutex_destroy(__libcpp_mutex_t *__m);

/* Wakes one thread waiting on condition variable __cv. */
int __libcpp_condvar_signal(__libcpp_condvar_t *__cv);

/* Wakes all threads waiting on condition variable __cv. */
int __libcpp_condvar_broadcast(__libcpp_condvar_t *__cv);

/* Atomically unlocks __m, waits on __cv, and re-acquires __m before returning. */
int __libcpp_condvar_wait(__libcpp_condvar_t *__cv, __libcpp_mutex_t *__m);

/* Waits on __cv until signalled or the absolute wall-clock deadline __ts passes. */
int __libcpp_condvar_timedwait(__libcpp_condvar_t *__cv, __libcpp_mutex_t *__m, __libcpp_timespec_t *__ts);

/* Destroys condition variable __cv. */
int __libcpp_condvar_destroy(__libcpp_condvar_t *__cv);

/* Invokes __init_routine exactly once across all threads sharing __flag. */
int __libcpp_execute_once(__libcpp_exec_once_flag *__flag, void (*__init_routine)(void));

/* Returns true when two thread identifiers refer to the same thread. */
bool __libcpp_thread_id_equal(__libcpp_thread_id __t1, __libcpp_thread_id __t2);

/* Strict weak ordering on thread identifiers for associative containers. */
bool __libcpp_thread_id_less(__libcpp_thread_id __t1, __libcpp_thread_id __t2);

/* Returns true when thread handle slot __t is null or empty. */
bool __libcpp_thread_isnull(const __libcpp_thread_t *__t);

/* Starts a new OS thread running __func(__arg) and stores its handle in *__t on success. */
int __libcpp_thread_create(__libcpp_thread_t *__t, IM_CONTEXT void *(*__func)(IM_CONTEXT void *), IM_CONTEXT void *__arg);

/* Returns the process-unique identifier of the calling thread. */
__libcpp_thread_id __libcpp_thread_get_current_id(void);

/* Returns the process-unique identifier of the thread referenced by handle *__t. */
__libcpp_thread_id __libcpp_thread_get_id(const __libcpp_thread_t *__t);

/* Waits for thread *__t to exit, closes its handle, and clears *__t; returns EDEADLK on live self-join. */
int __libcpp_thread_join(__libcpp_thread_t *__t);

/* Detaches thread *__t, closing the caller's handle and clearing *__t. */
int __libcpp_thread_detach(__libcpp_thread_t *__t);

/* Yields the remainder of the calling thread's time slice. */
void __libcpp_thread_yield(void);

/* Allocates a thread-local storage key with optional thread-exit destructor __at_exit. */
int __libcpp_tls_create(__libcpp_tls_key *__key, void (*__at_exit)(IM_CONTEXT void *));

/* Reads the calling thread's value stored under TLS __key. */
IM_CONTEXT void *__libcpp_tls_get(__libcpp_tls_key __key);

/* Stores __val for the calling thread under TLS __key. */
int __libcpp_tls_set(__libcpp_tls_key __key, IM_CONTEXT void *__val);

/* Registers the emulated-TLS thread-exit drain hook so C++ thread_local destructors always
   complete before libc++'s FLS thread-exit notifications (std::notify_all_at_thread_exit). */
void __im_set_emutls_exit_hook(void (*__fn)(void));

#ifdef __cplusplus
}
#endif
