/* Threads, locks, condition variables, once, thread-local keys and clocks (D07 T01 §17).
   The only place threading reaches the system. On _WIN32 it uses tier 0 kernel32.dll functions from
   abi/tiers.json, declared here without a Windows header; elsewhere a POSIX backend runs the same interface,
   which is the test host (ThreadSanitizer) and this service's fake. Moved from parts/cxx/threading.c, which is
   now an adapter over this interface. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <impossible/base.h>
#include <impossible/thread.h>
#include "thread_hooks.h"

#ifndef _WIN32
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdlib.h>
#include <time.h>
#if defined(__linux__) && defined(IM_THREADING_TEST_HOOKS)
#include <sys/syscall.h>
#include <unistd.h>
#endif
#endif

#define IM_WAIT_OK      0
#define IM_WAIT_TIMEOUT 1
#define IM_WAIT_ERROR   2
#define IM_WAIT_NOMEM   3

/* The longest finite system wait step, in milliseconds (strictly below UINT32_MAX - 1 so the largest
   finite timeout splits into multiple finite steps and never approaches the system's infinite value). */
#define IM_MS_CHUNK_MAX 0x7FFFFFFFu
#define IM_OS_INFINITE  0xFFFFFFFFu

#ifdef IM_THREADING_TEST_HOOKS
static int64_t im_date_floor(int64_t unit) {
    int64_t ns = g_im_thread_hooks.fake_unix_ns;
    return ns / unit - (ns % unit < 0);
}

static void im_date_sample(void) {
    __atomic_fetch_add(&g_im_thread_hooks.date_samples, 1u, __ATOMIC_RELAXED);
    /* The first reader cannot return until the second reaches the same clock. */
    while (g_im_thread_hooks.sync_dates && __atomic_load_n(&g_im_thread_hooks.date_samples, __ATOMIC_RELAXED) < 2u)
        im_thread_yield();
}

static void *im_thr_alloc(size_t n) {
    if (g_im_thread_hooks.fail_alloc) return NULL;
    void *p = im_alloc(n);
    if (p) __atomic_fetch_add(&g_im_thread_hooks.alloc_count, 1ULL, __ATOMIC_RELAXED);
    return p;
}

static void im_thr_free(void *p) {
    if (p) {
        __atomic_fetch_add(&g_im_thread_hooks.free_count, 1ULL, __ATOMIC_RELAXED);
        im_free(p);
    }
}
#else
static void *im_thr_alloc(size_t n) { return im_alloc(n); }
static void im_thr_free(void *p) { im_free(p); }
#endif

/* A thread's control block, shared by its handle and the running thread, so the thread's number stays
   unambiguous after the system thread has ended. */
struct im_thread {
    uintptr_t os_handle;
    uint64_t unique_id;
    uint32_t os_tid;
    uint32_t refs;
    void (*routine)(void *);
    void *context;
    struct im_thread *fallback_next;
};

static uint64_t g_im_next_unique_tid = 1ULL;
static void (*g_im_emutls_exit_hook)(void) = NULL;

/* Run at each SDK thread's end before its keys' destructors (parts/cxx/tls.c drains emulated TLS here). */
void __im_set_emutls_exit_hook(void (*fn)(void)) {
    __atomic_store_n(&g_im_emutls_exit_hook, fn, __ATOMIC_RELEASE);
}

static void im_thread_release(struct im_thread *t) {
    if (__atomic_sub_fetch(&t->refs, 1u, __ATOMIC_ACQ_REL) == 0u) {
        im_thr_free(t);
    }
}

static void im_thread_run_body(struct im_thread *t) {
    void (*routine)(void *) = t->routine;
    void *context = t->context;
    routine(context);
    void (*emutls_exit)(void) = __atomic_load_n(&g_im_emutls_exit_hook, __ATOMIC_ACQUIRE);
    if (emutls_exit) emutls_exit();
}

/* -------------------------------------------------------------------------- */
/* System backend: Windows tier 0 kernel32.dll                                */
/* -------------------------------------------------------------------------- */
#ifdef _WIN32

typedef void *im_win_handle;
typedef unsigned long im_win_dword;
typedef int im_win_bool;
typedef unsigned char im_win_boolean;
typedef struct { im_win_dword lo; im_win_dword hi; } im_win_filetime;
typedef struct {
    uint16_t year, month, weekday, day, hour, minute, second, milliseconds;
} im_win_systemtime;
typedef struct {
    long bias;
    uint16_t standard_name[32];
    im_win_systemtime standard_date;
    long standard_bias;
    uint16_t daylight_name[32];
    im_win_systemtime daylight_date;
    long daylight_bias;
    uint16_t key[128];
    im_win_boolean daylight_disabled;
} im_win_zone;
typedef struct { long long quad; } im_win_large_int;

typedef im_win_bool (*im_win_init_once_fn)(uintptr_t *, void *, void **);
typedef im_win_dword (*im_win_thread_fn)(void *);
typedef void (*im_win_fls_fn)(void *);

/* SRWLOCK, CONDITION_VARIABLE and INIT_ONCE are one pointer-sized word; they are declared as uintptr_t here,
   which has the same size and calling convention. */
__declspec(dllimport) void AcquireSRWLockExclusive(uintptr_t *lock);
__declspec(dllimport) im_win_boolean TryAcquireSRWLockExclusive(uintptr_t *lock);
__declspec(dllimport) void ReleaseSRWLockExclusive(uintptr_t *lock);
__declspec(dllimport) im_win_bool SleepConditionVariableSRW(uintptr_t *cv, uintptr_t *lock, im_win_dword ms, im_win_dword flags);
__declspec(dllimport) void WakeConditionVariable(uintptr_t *cv);
__declspec(dllimport) void WakeAllConditionVariable(uintptr_t *cv);
__declspec(dllimport) im_win_bool InitOnceExecuteOnce(uintptr_t *once, im_win_init_once_fn fn, void *param, void **ctx);
__declspec(dllimport) im_win_handle CreateThread(void *sec, size_t stack, im_win_thread_fn fn, void *param, im_win_dword flags, im_win_dword *tid);
__declspec(dllimport) im_win_dword WaitForSingleObject(im_win_handle h, im_win_dword ms);
__declspec(dllimport) im_win_bool CloseHandle(im_win_handle h);
__declspec(dllimport) im_win_dword GetCurrentThreadId(void);
__declspec(dllimport) im_win_bool SwitchToThread(void);
__declspec(dllimport) void Sleep(im_win_dword ms);
__declspec(dllimport) im_win_dword GetLastError(void);
__declspec(dllimport) im_win_bool FileTimeToSystemTime(const im_win_filetime *ft, im_win_systemtime *utc);
__declspec(dllimport) im_win_bool SystemTimeToTzSpecificLocalTimeEx(const im_win_zone *zone, const im_win_systemtime *utc, im_win_systemtime *local);
__declspec(dllimport) void GetSystemTimeAsFileTime(im_win_filetime *ft);
__declspec(dllimport) im_win_bool QueryPerformanceCounter(im_win_large_int *cnt);
__declspec(dllimport) im_win_bool QueryPerformanceFrequency(im_win_large_int *freq);
__declspec(dllimport) im_win_dword FlsAlloc(im_win_fls_fn cb);
__declspec(dllimport) void *FlsGetValue(im_win_dword idx);
__declspec(dllimport) im_win_bool FlsSetValue(im_win_dword idx, void *val);

#define IM_WIN_WAIT_OBJECT_0  0x00000000u
#define IM_WIN_WAIT_TIMEOUT   0x00000102u
#define IM_WIN_ERROR_TIMEOUT  1460u
#define IM_WIN_FLS_INVALID    0xFFFFFFFFu

static uintptr_t g_im_tid_fls_once = 0;
static im_win_dword g_im_tid_fls_key = IM_WIN_FLS_INVALID;
static uintptr_t g_im_fallback_srw = 0;
static struct im_thread *g_im_fallback_head = NULL;

/* Static fallback table for host-created Windows threads when FLS is unavailable.
   Tier 0 has no non-FLS exit hook for host-created threads, so entries avoid heap allocation
   (surviving simultaneous FLS exhaustion and OOM with zero lifetime heap leak) and match both
   native_tid and TEB StackBase (gs:8) so a reused native_tid on a new stack never inherits an
   exited host thread's public ID. */
#define IM_NONWORKER_FB_CAP 256u
struct im_nonworker_slot {
    uint32_t native_tid;
    uintptr_t stack_base;
    uint64_t unique_id;
};
static struct im_nonworker_slot g_im_nonworker_fb[IM_NONWORKER_FB_CAP];

static uintptr_t im_win_current_stack_base(void) {
    uintptr_t base = 0u;
    __asm__("movq %%gs:8, %0" : "=r"(base));
    return base;
}

static uint64_t im_win_nonworker_fb_find(uint32_t native_tid, uintptr_t stack_base, bool remove) {
    uint64_t found = 0ULL;
    AcquireSRWLockExclusive(&g_im_fallback_srw);
    for (size_t i = 0u; i < IM_NONWORKER_FB_CAP; i++) {
        struct im_nonworker_slot *slot = &g_im_nonworker_fb[i];
        if (slot->native_tid == native_tid && slot->stack_base == stack_base) {
            found = slot->unique_id;
            if (remove) {
                slot->native_tid = 0u;
                slot->stack_base = 0u;
                slot->unique_id = 0ULL;
            }
            break;
        }
    }
    ReleaseSRWLockExclusive(&g_im_fallback_srw);
    return found;
}

static uint64_t im_win_nonworker_fb_get_or_mint(uint32_t native_tid, uintptr_t stack_base) {
    AcquireSRWLockExclusive(&g_im_fallback_srw);
    size_t free_idx = IM_NONWORKER_FB_CAP;
    for (size_t i = 0u; i < IM_NONWORKER_FB_CAP; i++) {
        struct im_nonworker_slot *slot = &g_im_nonworker_fb[i];
        if (slot->native_tid == native_tid && slot->stack_base == stack_base) {
            uint64_t id = slot->unique_id;
            ReleaseSRWLockExclusive(&g_im_fallback_srw);
            return id;
        }
        if (slot->native_tid == 0u && free_idx == IM_NONWORKER_FB_CAP) {
            free_idx = i;
        }
    }
    if (free_idx < IM_NONWORKER_FB_CAP) {
        uint64_t fresh = __atomic_fetch_add(&g_im_next_unique_tid, 1ULL, __ATOMIC_RELAXED);
        g_im_nonworker_fb[free_idx].native_tid = native_tid;
        g_im_nonworker_fb[free_idx].stack_base = stack_base;
        g_im_nonworker_fb[free_idx].unique_id = fresh;
        ReleaseSRWLockExclusive(&g_im_fallback_srw);
        return fresh;
    }
    ReleaseSRWLockExclusive(&g_im_fallback_srw);
    return (uint64_t)native_tid | (1ULL << 63);
}

static im_win_bool im_win_init_tid_fls(uintptr_t *once, void *param, void **ctx) {
    (void)once; (void)param; (void)ctx;
    g_im_tid_fls_key = FlsAlloc(NULL);
    return g_im_tid_fls_key != IM_WIN_FLS_INVALID ? 1 : 0;
}

static bool im_os_ensure_tid_fls(void) {
#ifdef IM_THREADING_TEST_HOOKS
    if (__atomic_load_n(&g_im_thread_hooks.fail_fls_alloc, __ATOMIC_ACQUIRE)) return false;
#endif
    return InitOnceExecuteOnce(&g_im_tid_fls_once, im_win_init_tid_fls, NULL, NULL) != 0;
}

static bool im_os_set_self_unique_id(uint64_t id) {
#ifdef IM_THREADING_TEST_HOOKS
    if (g_im_thread_hooks.fail_fls_set) return false;
    if (g_im_thread_hooks.fail_fls_set_once) {
        g_im_thread_hooks.fail_fls_set_once = false;
        return false;
    }
#endif
    if (!im_os_ensure_tid_fls()) return false;
    return FlsSetValue(g_im_tid_fls_key, (void *)(uintptr_t)id) != 0;
}

static uint32_t im_os_current_native_tid(void) {
    return (uint32_t)GetCurrentThreadId();
}

static void im_win_fallback_register(struct im_thread *t) {
    AcquireSRWLockExclusive(&g_im_fallback_srw);
    t->fallback_next = g_im_fallback_head;
    g_im_fallback_head = t;
    ReleaseSRWLockExclusive(&g_im_fallback_srw);
}

static void im_win_fallback_unregister(struct im_thread *t) {
    AcquireSRWLockExclusive(&g_im_fallback_srw);
    struct im_thread **pp = &g_im_fallback_head;
    while (*pp) {
        if (*pp == t) {
            *pp = t->fallback_next;
            t->fallback_next = NULL;
            break;
        }
        pp = &(*pp)->fallback_next;
    }
    ReleaseSRWLockExclusive(&g_im_fallback_srw);
}

static uint64_t im_win_fallback_lookup(uint32_t native_tid) {
    uint64_t found = 0ULL;
    AcquireSRWLockExclusive(&g_im_fallback_srw);
    for (struct im_thread *p = g_im_fallback_head; p; p = p->fallback_next) {
        if (p->os_tid == native_tid) {
            found = p->unique_id;
            break;
        }
    }
    ReleaseSRWLockExclusive(&g_im_fallback_srw);
    return found;
}

static uint64_t im_os_mutex_owner_id(void) {
    /* Live-thread native TID never allocates, never fails, and never changes across FLS failure/recovery. */
    return (uint64_t)GetCurrentThreadId();
}

static uint64_t im_os_current_unique_id(void) {
    uint32_t native_tid = (uint32_t)GetCurrentThreadId();
    uintptr_t stack_base = im_win_current_stack_base();
    if (!im_os_ensure_tid_fls()) {
        uint64_t fb = im_win_fallback_lookup(native_tid);
        if (fb != 0ULL) return fb;
        return im_win_nonworker_fb_get_or_mint(native_tid, stack_base);
    }
    uint64_t id = (uint64_t)(uintptr_t)FlsGetValue(g_im_tid_fls_key);
    if (id == 0ULL) {
        /* If a worker's identity store failed for lack of memory, recover the number its control block holds
           instead of making a second one. */
        id = im_win_fallback_lookup(native_tid);
        if (id != 0ULL) {
            (void)im_os_set_self_unique_id(id);
            return id;
        }
        /* If this non-SDK thread already recorded a fallback id while FLS was unavailable, cache it in FLS
           and retire the fallback slot so post-recovery threads mint fresh ids. */
        uint64_t fb_id = im_win_nonworker_fb_find(native_tid, stack_base, false);
        if (fb_id != 0ULL) {
            if (im_os_set_self_unique_id(fb_id)) {
                (void)im_win_nonworker_fb_find(native_tid, stack_base, true);
            }
            return fb_id;
        }
        /* A thread the SDK did not start (the main thread, or a native Windows worker) gets a fresh
           process-unique number stored in its FLS slot so native thread-id reuse never aliases a public id. */
        uint64_t fresh = __atomic_fetch_add(&g_im_next_unique_tid, 1ULL, __ATOMIC_RELAXED);
        if (im_os_set_self_unique_id(fresh)) {
            return fresh;
        }
        return im_win_nonworker_fb_get_or_mint(native_tid, stack_base);
    }
    return id;
}

static int im_os_lock(uintptr_t *slot) { AcquireSRWLockExclusive(slot); return IM_STATUS_OK; }
static bool im_os_trylock(uintptr_t *slot) { return TryAcquireSRWLockExclusive(slot) != 0; }
static void im_os_unlock(uintptr_t *slot) { ReleaseSRWLockExclusive(slot); }
static void im_os_mutex_destroy(uintptr_t *slot) { *slot = 0u; }

static int im_os_cond_signal(uintptr_t *cv) { WakeConditionVariable(cv); return IM_STATUS_OK; }
static int im_os_cond_broadcast(uintptr_t *cv) { WakeAllConditionVariable(cv); return IM_STATUS_OK; }
static void im_os_cond_destroy(uintptr_t *cv) { *cv = 0u; }

static int im_os_cond_wait_ms(uintptr_t *cv, uintptr_t *lock, uint32_t ms) {
    if (SleepConditionVariableSRW(cv, lock, (im_win_dword)ms, 0u) != 0) {
        return IM_WAIT_OK;
    }
    return GetLastError() == IM_WIN_ERROR_TIMEOUT ? IM_WAIT_TIMEOUT : IM_WAIT_ERROR;
}

typedef struct im_once_call {
    void (*routine)(void *);
    void *context;
} im_once_call;

static im_win_bool im_win_once_trampoline(uintptr_t *once, void *param, void **ctx) {
    (void)once; (void)ctx;
    const im_once_call *call = (const im_once_call *)param;
    call->routine(call->context);
    return 1;
}

static int im_os_once(uintptr_t *flag, void (*routine)(void *), void *context) {
    im_once_call call = {routine, context};
    return InitOnceExecuteOnce(flag, im_win_once_trampoline, &call, NULL) != 0 ? IM_STATUS_OK : IM_ERR_NO_RESOURCES;
}

static int im_os_thread_wait(uintptr_t h, uint32_t ms) {
#ifdef IM_THREADING_TEST_HOOKS
    if (g_im_thread_hooks.fail_wait) return IM_WAIT_ERROR;
#endif
    im_win_dword r = WaitForSingleObject((im_win_handle)h, (im_win_dword)ms);
    if (r == IM_WIN_WAIT_OBJECT_0) return IM_WAIT_OK;
    if (r == IM_WIN_WAIT_TIMEOUT) return IM_WAIT_TIMEOUT;
    return IM_WAIT_ERROR;
}

static bool im_os_thread_close(uintptr_t h) {
#ifdef IM_THREADING_TEST_HOOKS
    if (g_im_thread_hooks.fail_close) return false;
#endif
    return CloseHandle((im_win_handle)h) != 0;
}

static void im_os_yield(void) { (void)SwitchToThread(); }
static void im_os_sleep_ms(uint32_t ms) { Sleep((im_win_dword)ms); }

#ifdef IM_THREADING_TEST_HOOKS
static void im_test_filetime(im_win_filetime *ft) {
    im_date_sample();
    if (g_im_thread_hooks.fail_date_read) {
        *ft = (im_win_filetime){0xffffffffu, 0xffffffffu};
    } else if (g_im_thread_hooks.override_unix_ns) {
        uint64_t ticks = (uint64_t)(im_date_floor(100) + 116444736000000000LL);
        ft->lo = (im_win_dword)ticks;
        ft->hi = (im_win_dword)(ticks >> 32);
    } else {
        GetSystemTimeAsFileTime(ft);
    }
}

static im_win_bool im_test_local_time(const im_win_zone *zone, const im_win_systemtime *utc, im_win_systemtime *local) {
    im_win_zone selected = {0};
    const uint16_t *key = g_im_thread_hooks.zone_key;
    if (key) {
        for (size_t i = 0; i < 127 && key[i]; ++i) selected.key[i] = key[i];
        zone = &selected;
    }
    im_win_bool ok = SystemTimeToTzSpecificLocalTimeEx(zone, utc, local);
    return ok && !g_im_thread_hooks.fail_date_conversion;
}

/* Intercept each call at the host boundary, preserving the private import names elsewhere. */
#pragma push_macro("GetSystemTimeAsFileTime")
#pragma push_macro("SystemTimeToTzSpecificLocalTimeEx")
#undef GetSystemTimeAsFileTime
#undef SystemTimeToTzSpecificLocalTimeEx
#define GetSystemTimeAsFileTime im_test_filetime
#define SystemTimeToTzSpecificLocalTimeEx im_test_local_time
#endif
static bool im_os_local_time(im_calendar_time *date) {
    im_win_filetime ft;
    im_win_systemtime utc, local;
    GetSystemTimeAsFileTime(&ft);
    if (!FileTimeToSystemTime(&ft, &utc) || !SystemTimeToTzSpecificLocalTimeEx(NULL, &utc, &local)) return false;
    *date = (im_calendar_time){local.year, local.month, local.day, local.hour, local.minute, local.second,
                               local.milliseconds};
    return true;
}
#ifdef IM_THREADING_TEST_HOOKS
#pragma pop_macro("SystemTimeToTzSpecificLocalTimeEx")
#pragma pop_macro("GetSystemTimeAsFileTime")
#endif

static int64_t im_os_now_unix_ns(void) {
    im_win_filetime ft;
    GetSystemTimeAsFileTime(&ft);
    uint64_t t100 = ((uint64_t)ft.hi << 32) | (uint64_t)ft.lo;
    const uint64_t epoch_diff = 116444736000000000ULL;
    if (t100 <= epoch_diff) return 0;
    return (int64_t)((t100 - epoch_diff) * 100ULL);
}

static int64_t im_os_now_mono_ns(void) {
    im_win_large_int cnt, freq;
    if (!QueryPerformanceCounter(&cnt) || !QueryPerformanceFrequency(&freq) || freq.quad <= 0) {
        return im_os_now_unix_ns();
    }
    int64_t sec = cnt.quad / freq.quad;
    int64_t rem = cnt.quad % freq.quad;
    return sec * 1000000000LL + (rem * 1000000000LL) / freq.quad;
}

static int im_os_tls_create(uint32_t *key, void (*destructor)(void *)) {
    im_win_dword idx = IM_WIN_FLS_INVALID;
#ifdef IM_THREADING_TEST_HOOKS
    if (!g_im_thread_hooks.fail_tls_create)
#endif
        idx = FlsAlloc(destructor);
    if (idx == IM_WIN_FLS_INVALID) return IM_ERR_NO_RESOURCES;
    *key = (uint32_t)idx;
    return IM_STATUS_OK;
}

static void *im_os_tls_get(uint32_t key) { return FlsGetValue((im_win_dword)key); }

static int im_os_tls_set(uint32_t key, void *val) {
    /* Install a worker's number in fiber-local storage before arming any key value and destructor, so no
       destructor can run after the fallback entry is gone without the worker's number. */
    if (val != NULL && im_os_ensure_tid_fls() && FlsGetValue(g_im_tid_fls_key) == NULL) {
        uint64_t fb = im_win_fallback_lookup((uint32_t)GetCurrentThreadId());
        if (fb != 0ULL && !im_os_set_self_unique_id(fb)) {
            return IM_ERR_NO_MEMORY;
        }
    }
    return FlsSetValue((im_win_dword)key, val) != 0 ? IM_STATUS_OK : IM_ERR_INVALID;
}

static im_win_dword im_win_thread_trampoline(void *raw) {
    struct im_thread *t = (struct im_thread *)raw;
    __atomic_store_n(&t->os_tid, (uint32_t)GetCurrentThreadId(), __ATOMIC_RELEASE);
    bool registered_fallback = false;
    if (!im_os_set_self_unique_id(t->unique_id)) {
        im_win_fallback_register(t);
        registered_fallback = true;
    }
    im_thread_run_body(t);
    if (registered_fallback) {
        im_win_fallback_unregister(t);
    }
    im_thread_release(t);
    return 0u;
}

static int im_os_thread_spawn(uintptr_t *out_h, struct im_thread *t) {
#ifdef IM_THREADING_TEST_HOOKS
    if (__atomic_exchange_n(&g_im_thread_hooks.fail_create, false, __ATOMIC_ACQ_REL)) return IM_ERR_NO_RESOURCES;
#endif
    im_win_handle h = CreateThread(NULL, 0, im_win_thread_trampoline, t, 0u, NULL);
    if (!h) return IM_ERR_NO_RESOURCES;
    *out_h = (uintptr_t)h;
    return IM_STATUS_OK;
}

#else
/* -------------------------------------------------------------------------- */
/* POSIX backend: the test host under ThreadSanitizer, and this service's fake */
/* -------------------------------------------------------------------------- */

static pthread_mutex_t im_posix_init_mu = PTHREAD_MUTEX_INITIALIZER;
static _Thread_local uint64_t im_posix_self_uid = 0ULL;

static bool im_os_ensure_tid_fls(void) { return true; }
static bool im_os_set_self_unique_id(uint64_t id) { im_posix_self_uid = id; return true; }
static uint32_t im_os_current_native_tid(void) { return 0u; }

static uint64_t im_os_current_unique_id(void) {
    if (im_posix_self_uid == 0ULL) {
        im_posix_self_uid = __atomic_fetch_add(&g_im_next_unique_tid, 1ULL, __ATOMIC_RELAXED);
    }
    return im_posix_self_uid;
}

static pthread_mutex_t *im_posix_mutex(uintptr_t *slot) {
    pthread_mutex_t *pm = (pthread_mutex_t *)__atomic_load_n(slot, __ATOMIC_ACQUIRE);
    if (pm) return pm;
    pthread_mutex_lock(&im_posix_init_mu);
    pm = (pthread_mutex_t *)__atomic_load_n(slot, __ATOMIC_RELAXED);
    if (!pm) {
        pm = (pthread_mutex_t *)im_thr_alloc(sizeof(*pm));
        if (pm) {
            if (pthread_mutex_init(pm, NULL) != 0) {
                im_thr_free(pm);
                pm = NULL;
            } else {
                __atomic_store_n(slot, (uintptr_t)pm, __ATOMIC_RELEASE);
            }
        }
    }
    pthread_mutex_unlock(&im_posix_init_mu);
    return pm;
}

static pthread_cond_t *im_posix_cond(uintptr_t *slot) {
    pthread_cond_t *pc = (pthread_cond_t *)__atomic_load_n(slot, __ATOMIC_ACQUIRE);
    if (pc) return pc;
    pthread_mutex_lock(&im_posix_init_mu);
    pc = (pthread_cond_t *)__atomic_load_n(slot, __ATOMIC_RELAXED);
    if (!pc) {
        pc = (pthread_cond_t *)im_thr_alloc(sizeof(*pc));
        if (pc) {
            pthread_condattr_t attr;
            bool ok = pthread_condattr_init(&attr) == 0;
            ok = ok && pthread_condattr_setclock(&attr, CLOCK_MONOTONIC) == 0;
            ok = ok && pthread_cond_init(pc, &attr) == 0;
            pthread_condattr_destroy(&attr);
            if (!ok) {
                im_thr_free(pc);
                pc = NULL;
            } else {
                __atomic_store_n(slot, (uintptr_t)pc, __ATOMIC_RELEASE);
            }
        }
    }
    pthread_mutex_unlock(&im_posix_init_mu);
    return pc;
}

static int im_os_lock(uintptr_t *slot) {
    pthread_mutex_t *pm = im_posix_mutex(slot);
    if (!pm) return IM_ERR_NO_MEMORY;
    return pthread_mutex_lock(pm) == 0 ? IM_STATUS_OK : IM_ERR_INVALID;
}

static bool im_os_trylock(uintptr_t *slot) {
    pthread_mutex_t *pm = im_posix_mutex(slot);
    if (!pm) return false;
    return pthread_mutex_trylock(pm) == 0;
}

static void im_os_unlock(uintptr_t *slot) {
    pthread_mutex_t *pm = (pthread_mutex_t *)__atomic_load_n(slot, __ATOMIC_ACQUIRE);
    if (pm) pthread_mutex_unlock(pm);
}

static void im_os_mutex_destroy(uintptr_t *slot) {
    pthread_mutex_t *pm = (pthread_mutex_t *)__atomic_exchange_n(slot, (uintptr_t)0, __ATOMIC_ACQ_REL);
    if (pm) {
        pthread_mutex_destroy(pm);
        im_thr_free(pm);
    }
}

static int im_os_cond_signal(uintptr_t *cv) {
    pthread_cond_t *pc = im_posix_cond(cv);
    if (!pc) return IM_ERR_NO_MEMORY;
    return pthread_cond_signal(pc) == 0 ? IM_STATUS_OK : IM_ERR_INVALID;
}

static int im_os_cond_broadcast(uintptr_t *cv) {
    pthread_cond_t *pc = im_posix_cond(cv);
    if (!pc) return IM_ERR_NO_MEMORY;
    return pthread_cond_broadcast(pc) == 0 ? IM_STATUS_OK : IM_ERR_INVALID;
}

static void im_os_cond_destroy(uintptr_t *cv) {
    pthread_cond_t *pc = (pthread_cond_t *)__atomic_exchange_n(cv, (uintptr_t)0, __ATOMIC_ACQ_REL);
    if (pc) {
        pthread_cond_destroy(pc);
        im_thr_free(pc);
    }
}

#ifdef IM_THREADING_TEST_HOOKS
static int im_test_realtime(clockid_t clock, struct timespec *now) {
    im_date_sample();
    if (g_im_thread_hooks.fail_date_read) return -1;
    if (!g_im_thread_hooks.override_unix_ns) return clock_gettime(clock, now);
    now->tv_sec = (time_t)im_date_floor(1000000000LL);
    int64_t fraction = g_im_thread_hooks.fake_unix_ns % 1000000000LL;
    now->tv_nsec = (long)(fraction < 0 ? fraction + 1000000000LL : fraction);
    return 0;
}

static struct tm *im_test_localtime(const time_t *sample, struct tm *local) {
    struct tm *result = localtime_r(sample, local);
    return g_im_thread_hooks.fail_date_conversion ? NULL : result;
}

#define clock_gettime im_test_realtime
#define localtime_r im_test_localtime
#endif
static bool im_os_local_time(im_calendar_time *date) {
    struct timespec now;
    struct tm local;
    if (clock_gettime(CLOCK_REALTIME, &now) != 0) return false;
    if (!localtime_r(&now.tv_sec, &local)) return false;
    if (local.tm_year < -1899 || local.tm_year > 8099) return false;
    *date = (im_calendar_time){local.tm_year + 1900, local.tm_mon + 1, local.tm_mday, local.tm_hour,
                               local.tm_min, local.tm_sec, (int)(now.tv_nsec / 1000000L)};
    return true;
}
#ifdef IM_THREADING_TEST_HOOKS
#undef localtime_r
#undef clock_gettime
#endif

static int64_t im_os_now_unix_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
}

static int64_t im_os_now_mono_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
}

static int im_os_cond_wait_ms(uintptr_t *cv, uintptr_t *lock, uint32_t ms) {
    pthread_cond_t *pc = im_posix_cond(cv);
    pthread_mutex_t *pm = im_posix_mutex(lock);
    if (!pc || !pm) return IM_WAIT_NOMEM;
    if (ms == IM_OS_INFINITE) {
        return pthread_cond_wait(pc, pm) == 0 ? IM_WAIT_OK : IM_WAIT_ERROR;
    }
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    uint64_t ns = (uint64_t)ts.tv_nsec + (uint64_t)ms * 1000000ULL;
    ts.tv_sec += (time_t)(ns / 1000000000ULL);
    ts.tv_nsec = (long)(ns % 1000000000ULL);
    int r = pthread_cond_timedwait(pc, pm, &ts);
    if (r == 0) return IM_WAIT_OK;
    if (r == ETIMEDOUT) return IM_WAIT_TIMEOUT;
    return IM_WAIT_ERROR;
}

/* Per-flag once state (0 not run, 1 running, 2 done); the lock is released while the routine runs, so a once
   on another flag inside it never deadlocks. */
static pthread_mutex_t im_posix_once_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t im_posix_once_cv = PTHREAD_COND_INITIALIZER;

static void im_posix_once_unlock_mu(void *arg) {
    (void)arg;
    pthread_mutex_unlock(&im_posix_once_mu);
}

static void im_posix_once_cancel_init(void *arg) {
    uintptr_t *flag = (uintptr_t *)arg;
    pthread_mutex_lock(&im_posix_once_mu);
    __atomic_store_n(flag, 0u, __ATOMIC_RELEASE);
    pthread_cond_broadcast(&im_posix_once_cv);
    pthread_mutex_unlock(&im_posix_once_mu);
}

static int im_os_once(uintptr_t *flag, void (*routine)(void *), void *context) {
    if (__atomic_load_n(flag, __ATOMIC_ACQUIRE) == 2u) return IM_STATUS_OK;
    pthread_mutex_lock(&im_posix_once_mu);
    for (;;) {
        uintptr_t st = __atomic_load_n(flag, __ATOMIC_RELAXED);
        if (st == 2u) {
            pthread_mutex_unlock(&im_posix_once_mu);
            return IM_STATUS_OK;
        }
        if (st == 0u) {
            __atomic_store_n(flag, 1u, __ATOMIC_RELAXED);
            pthread_mutex_unlock(&im_posix_once_mu);
            pthread_cleanup_push(im_posix_once_cancel_init, flag);
            routine(context);
            pthread_cleanup_pop(0);
            pthread_mutex_lock(&im_posix_once_mu);
            __atomic_store_n(flag, 2u, __ATOMIC_RELEASE);
            pthread_cond_broadcast(&im_posix_once_cv);
            pthread_mutex_unlock(&im_posix_once_mu);
            return IM_STATUS_OK;
        }
        pthread_cleanup_push(im_posix_once_unlock_mu, NULL);
        pthread_cond_wait(&im_posix_once_cv, &im_posix_once_mu);
        pthread_cleanup_pop(0);
    }
}

typedef struct im_posix_thread {
    pthread_t pt;
    pthread_mutex_t mu;
    int os_tid;
    bool done;
    bool joined;
    bool detached;
    struct im_thread *t;
} im_posix_thread;

static void im_posix_thread_cleanup(void *raw) {
    im_posix_thread *pt_obj = (im_posix_thread *)raw;
    im_thread_release(pt_obj->t);
    pthread_mutex_lock(&pt_obj->mu);
    pt_obj->done = true;
    bool should_free = pt_obj->detached;
    pthread_mutex_unlock(&pt_obj->mu);
    if (should_free) {
        pthread_mutex_destroy(&pt_obj->mu);
        im_thr_free(pt_obj);
    }
}

static void *im_posix_thread_trampoline(void *raw) {
    im_posix_thread *pt_obj = (im_posix_thread *)raw;
#if defined(__linux__) && defined(IM_THREADING_TEST_HOOKS)
    __atomic_store_n(&pt_obj->os_tid, (int)syscall(SYS_gettid), __ATOMIC_RELEASE);
#endif
    struct im_thread *t = pt_obj->t;
    im_os_set_self_unique_id(t->unique_id);
    pthread_cleanup_push(im_posix_thread_cleanup, pt_obj);
    im_thread_run_body(t);
    pthread_cleanup_pop(1);
    return NULL;
}

static int im_os_thread_spawn(uintptr_t *out_h, struct im_thread *t) {
#ifdef IM_THREADING_TEST_HOOKS
    if (__atomic_exchange_n(&g_im_thread_hooks.fail_create, false, __ATOMIC_ACQ_REL)) return IM_ERR_NO_RESOURCES;
#endif
    im_posix_thread *pt_obj = (im_posix_thread *)im_thr_alloc(sizeof(*pt_obj));
    if (!pt_obj) return IM_ERR_NO_MEMORY;
    if (pthread_mutex_init(&pt_obj->mu, NULL) != 0) {
        im_thr_free(pt_obj);
        return IM_ERR_NO_RESOURCES;
    }
    pt_obj->os_tid = 0;
    pt_obj->done = false;
    pt_obj->joined = false;
    pt_obj->detached = false;
    pt_obj->t = t;
    if (pthread_create(&pt_obj->pt, NULL, im_posix_thread_trampoline, pt_obj) != 0) {
        pthread_mutex_destroy(&pt_obj->mu);
        im_thr_free(pt_obj);
        return IM_ERR_NO_RESOURCES;
    }
    *out_h = (uintptr_t)pt_obj;
    return IM_STATUS_OK;
}

static int im_os_thread_wait(uintptr_t h, uint32_t ms) {
#ifdef IM_THREADING_TEST_HOOKS
    if (g_im_thread_hooks.fail_wait) return IM_WAIT_ERROR;
#endif
    im_posix_thread *pt_obj = (im_posix_thread *)h;
    if (pt_obj->joined) return IM_WAIT_OK;
    if (ms == 0u) {
        pthread_mutex_lock(&pt_obj->mu);
        bool done = pt_obj->done;
        pthread_mutex_unlock(&pt_obj->mu);
        if (!done) return IM_WAIT_TIMEOUT;
    }
    if (pthread_join(pt_obj->pt, NULL) != 0) return IM_WAIT_ERROR;
    pt_obj->joined = true;
    return IM_WAIT_OK;
}

static bool im_os_thread_close(uintptr_t h) {
#ifdef IM_THREADING_TEST_HOOKS
    if (g_im_thread_hooks.fail_close) return false;
#endif
    im_posix_thread *pt_obj = (im_posix_thread *)h;
    if (pt_obj->joined) {
        pthread_mutex_destroy(&pt_obj->mu);
        im_thr_free(pt_obj);
        return true;
    }
    pthread_detach(pt_obj->pt);
    pthread_mutex_lock(&pt_obj->mu);
    pt_obj->detached = true;
    bool should_free = pt_obj->done;
    pthread_mutex_unlock(&pt_obj->mu);
    if (should_free) {
        pthread_mutex_destroy(&pt_obj->mu);
        im_thr_free(pt_obj);
    }
    return true;
}

static void im_os_yield(void) { sched_yield(); }

static void im_os_sleep_ms(uint32_t ms) {
    struct timespec req;
    req.tv_sec = (time_t)(ms / 1000u);
    req.tv_nsec = (long)((ms % 1000u) * 1000000u);
    (void)nanosleep(&req, NULL);
}

static pthread_key_t im_posix_tls_keys[1024];
static uint32_t im_posix_tls_count = 0u;
static pthread_mutex_t im_posix_tls_mu = PTHREAD_MUTEX_INITIALIZER;

static int im_os_tls_create(uint32_t *key, void (*destructor)(void *)) {
    pthread_mutex_lock(&im_posix_tls_mu);
    uint32_t idx = __atomic_load_n(&im_posix_tls_count, __ATOMIC_RELAXED);
    if (idx >= 1024u) {
        pthread_mutex_unlock(&im_posix_tls_mu);
        return IM_ERR_NO_RESOURCES;
    }
    pthread_key_t pk;
    int rc = EAGAIN;
#ifdef IM_THREADING_TEST_HOOKS
    if (!g_im_thread_hooks.fail_tls_create)
#endif
        rc = pthread_key_create(&pk, destructor);
    if (rc != 0) {
        pthread_mutex_unlock(&im_posix_tls_mu);
        return IM_ERR_NO_RESOURCES;
    }
    /* Publish the key before the count, so a reader that sees the count sees the key. */
    im_posix_tls_keys[idx] = pk;
    __atomic_store_n(&im_posix_tls_count, idx + 1u, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&im_posix_tls_mu);
    *key = idx;
    return IM_STATUS_OK;
}

static void *im_os_tls_get(uint32_t key) {
    if (key >= __atomic_load_n(&im_posix_tls_count, __ATOMIC_ACQUIRE)) return NULL;
    return pthread_getspecific(im_posix_tls_keys[key]);
}

static int im_os_tls_set(uint32_t key, void *val) {
    if (key >= __atomic_load_n(&im_posix_tls_count, __ATOMIC_ACQUIRE)) return IM_ERR_INVALID;
    return pthread_setspecific(im_posix_tls_keys[key], val) == 0 ? IM_STATUS_OK : IM_ERR_INVALID;
}

static uint64_t im_os_mutex_owner_id(void) {
    return im_os_current_unique_id();
}

#endif /* _WIN32 */

#ifdef IM_THREADING_TEST_HOOKS
bool __im_test_thread_has_exited(const struct im_thread *t) {
    if (!t || !t->os_handle) return false;
#ifdef _WIN32
    return WaitForSingleObject((im_win_handle)t->os_handle, 0u) == IM_WIN_WAIT_OBJECT_0;
#elif defined(__linux__)
    im_posix_thread *pt_obj = (im_posix_thread *)t->os_handle;
    pthread_mutex_lock(&pt_obj->mu);
    bool done = pt_obj->done;
    pthread_mutex_unlock(&pt_obj->mu);
    if (!done) return false;
    int tid = __atomic_load_n(&pt_obj->os_tid, __ATOMIC_ACQUIRE);
    if (tid <= 0) return false;
    return syscall(SYS_tgkill, getpid(), tid, 0) == -1 && errno == ESRCH;
#else
    im_posix_thread *pt_obj = (im_posix_thread *)t->os_handle;
    pthread_mutex_lock(&pt_obj->mu);
    bool done = pt_obj->done;
    pthread_mutex_unlock(&pt_obj->mu);
    return done;
#endif
}
#endif

/* -------------------------------------------------------------------------- */
/* Clocks                                                                     */
/* -------------------------------------------------------------------------- */

bool im_local_time(im_calendar_time *out) {
    im_calendar_time date;
    if (!out || !im_os_local_time(&date)) return false;
#ifdef IM_THREADING_TEST_HOOKS
    if (g_im_thread_hooks.invalid_date) date = (im_calendar_time){2100, 2, 29, 0, 0, 0, 0};
#endif
    static const int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    int y = date.year;
    if (y < 1 || y > 9999 || date.month < 1 || date.month > 12) return false;
    bool leap = y % 4 == 0 && (y % 100 != 0 || y % 400 == 0);
    if (date.day < 1 || date.day > days[date.month - 1] + (date.month == 2 && leap)) return false;
    if (date.hour < 0 || date.hour > 23 || date.minute < 0 || date.minute > 59 ||
        date.second < 0 || date.second > 60 || date.millisecond < 0 || date.millisecond > 999) return false;
    *out = date;
    return true;
}

im_status im_clock_local_date(im_local_date *out) {
    if (!out) return IM_ERR_INVALID;
    im_calendar_time local;
    if (!im_local_time(&local)) return IM_ERR_CLOCK;
    *out = (im_local_date){local.year, local.month, local.day};
    return IM_STATUS_OK;
}

int64_t im_clock_wall_ns(void) {
#ifdef IM_THREADING_TEST_HOOKS
    if (g_im_thread_hooks.override_unix_ns) return g_im_thread_hooks.fake_unix_ns;
#endif
    return im_os_now_unix_ns();
}

int64_t im_clock_monotonic_ns(void) {
#ifdef IM_THREADING_TEST_HOOKS
    if (g_im_thread_hooks.override_mono_ns) return __atomic_load_n(&g_im_thread_hooks.fake_mono_ns, __ATOMIC_RELAXED);
#endif
    return im_os_now_mono_ns();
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
/* Mutex                                                                      */
/* -------------------------------------------------------------------------- */

im_status im_mutex_lock(im_mutex *mutex) {
    if (!mutex) return IM_ERR_INVALID;
    int err = im_os_lock(&mutex->state_);
    if (err != IM_STATUS_OK) return (im_status)err;
    __atomic_store_n(&mutex->owner_, im_os_mutex_owner_id(), __ATOMIC_RELAXED);
    return IM_STATUS_OK;
}

bool im_mutex_trylock(im_mutex *mutex) {
    if (!mutex) return false;
    if (!im_os_trylock(&mutex->state_)) return false;
    __atomic_store_n(&mutex->owner_, im_os_mutex_owner_id(), __ATOMIC_RELAXED);
    return true;
}

im_status im_mutex_unlock(im_mutex *mutex) {
    if (!mutex) return IM_ERR_INVALID;
    if (__atomic_load_n(&mutex->owner_, __ATOMIC_RELAXED) != im_os_mutex_owner_id()) {
        return IM_ERR_NOT_OWNER;
    }
    __atomic_store_n(&mutex->owner_, 0ULL, __ATOMIC_RELAXED);
    im_os_unlock(&mutex->state_);
    return IM_STATUS_OK;
}

im_status im_mutex_destroy(im_mutex *mutex) {
    if (!mutex) return IM_ERR_INVALID;
    if (__atomic_load_n(&mutex->owner_, __ATOMIC_RELAXED) != 0ULL) {
        return IM_ERR_BUSY;
    }
    im_os_mutex_destroy(&mutex->state_);
    return IM_STATUS_OK;
}

/* True when the calling thread currently holds mutex (used by parts/cxx/threading.c for expired timedwaits
   without touching im_mutex's private fields). */
bool __im_mutex_is_owned(const im_mutex *mutex) {
    if (!mutex) return false;
    return __atomic_load_n(&mutex->owner_, __ATOMIC_RELAXED) == im_os_mutex_owner_id();
}

/* -------------------------------------------------------------------------- */
/* Condition variable                                                         */
/* -------------------------------------------------------------------------- */

#ifndef _WIN32
typedef struct im_posix_owner_restore {
    im_mutex *mutex;
    uint64_t self;
} im_posix_owner_restore;

static void im_posix_restore_mutex_owner(void *raw) {
    im_posix_owner_restore *ctx = (im_posix_owner_restore *)raw;
    __atomic_store_n(&ctx->mutex->owner_, ctx->self, __ATOMIC_RELAXED);
}
#endif

/* One system wait with the mutex's owner cleared for its length. */
static int im_cond_wait_once(im_cond *cond, im_mutex *mutex, uint64_t self, uint32_t ms) {
    __atomic_store_n(&mutex->owner_, 0ULL, __ATOMIC_RELAXED);
    int r;
#ifndef _WIN32
    im_posix_owner_restore restore = {mutex, self};
    pthread_cleanup_push(im_posix_restore_mutex_owner, &restore);
#endif
#ifdef IM_THREADING_TEST_HOOKS
    __atomic_fetch_add(&g_im_thread_hooks.cond_wait_calls, 1, __ATOMIC_RELAXED);
    __atomic_store_n(&g_im_thread_hooks.last_cond_wait_ms, ms, __ATOMIC_RELAXED);
    if (g_im_thread_hooks.fake_cond_waits && ms != IM_OS_INFINITE) {
        /* The wait times out at once and the fake monotonic clock moves by its length; the mutex is kept. */
        __atomic_fetch_add(&g_im_thread_hooks.fake_mono_ns, (int64_t)ms * 1000000LL, __ATOMIC_RELAXED);
        r = IM_WAIT_TIMEOUT;
    } else {
        r = im_os_cond_wait_ms(&cond->state_, &mutex->state_, ms);
    }
#else
    r = im_os_cond_wait_ms(&cond->state_, &mutex->state_, ms);
#endif
#ifndef _WIN32
    pthread_cleanup_pop(1);
#else
    __atomic_store_n(&mutex->owner_, self, __ATOMIC_RELAXED);
#endif
    return r;
}

im_status im_cond_wait(im_cond *cond, im_mutex *mutex) {
    return im_cond_wait_ms(cond, mutex, IM_WAIT_FOREVER);
}

im_status im_cond_wait_ms(im_cond *cond, im_mutex *mutex, uint32_t milliseconds) {
    if (!cond || !mutex) return IM_ERR_INVALID;
    uint64_t self = im_os_mutex_owner_id();
    if (__atomic_load_n(&mutex->owner_, __ATOMIC_RELAXED) != self) {
        return IM_ERR_NOT_OWNER;
    }
#ifdef IM_THREADING_TEST_HOOKS
    if (g_im_thread_hooks.force_cond_chunk_timeout_then_advance) {
        /* The whole wait times out at once and the fake wall clock moves by its length (the cxx adapter's
           deadline-chunking tests). */
        g_im_thread_hooks.cond_wait_calls++;
        g_im_thread_hooks.last_cond_wait_ms = milliseconds;
        g_im_thread_hooks.fake_unix_ns += (int64_t)milliseconds * 1000000LL;
        return IM_ERR_TIMEOUT;
    }
#endif
    if (milliseconds == IM_WAIT_FOREVER) {
        int r = im_cond_wait_once(cond, mutex, self, IM_OS_INFINITE);
        if (r == IM_WAIT_OK) return IM_STATUS_OK;
        return r == IM_WAIT_NOMEM ? IM_ERR_NO_MEMORY : IM_ERR_INVALID;
    }
    if (milliseconds == 0u) {
        int r = im_cond_wait_once(cond, mutex, self, 0u);
        if (r == IM_WAIT_OK) return IM_STATUS_OK;
        if (r == IM_WAIT_TIMEOUT) return IM_ERR_TIMEOUT;
        return r == IM_WAIT_NOMEM ? IM_ERR_NO_MEMORY : IM_ERR_INVALID;
    }
    /* The system may end a timed wait a little early; wait again for what remains so a timeout result always
       means at least `milliseconds` of monotonic time has passed. */
    int64_t start = im_clock_monotonic_ns();
    uint64_t want = (uint64_t)milliseconds * 1000000ULL;
    uint32_t chunk = im_ns_to_chunk_ms(want);
    for (;;) {
        int r = im_cond_wait_once(cond, mutex, self, chunk);
        if (r == IM_WAIT_OK) return IM_STATUS_OK;
        if (r == IM_WAIT_NOMEM) return IM_ERR_NO_MEMORY;
        if (r != IM_WAIT_TIMEOUT) return IM_ERR_INVALID;
        int64_t now = im_clock_monotonic_ns();
        uint64_t elapsed = now > start ? (uint64_t)(now - start) : 0ULL;
        if (elapsed >= want) return IM_ERR_TIMEOUT;
        chunk = im_ns_to_chunk_ms(want - elapsed);
    }
}

im_status im_cond_signal(im_cond *cond) {
    if (!cond) return IM_ERR_INVALID;
    return (im_status)im_os_cond_signal(&cond->state_);
}

im_status im_cond_broadcast(im_cond *cond) {
    if (!cond) return IM_ERR_INVALID;
    return (im_status)im_os_cond_broadcast(&cond->state_);
}

im_status im_cond_destroy(im_cond *cond) {
    if (!cond) return IM_ERR_INVALID;
    im_os_cond_destroy(&cond->state_);
    return IM_STATUS_OK;
}

/* -------------------------------------------------------------------------- */
/* Once                                                                       */
/* -------------------------------------------------------------------------- */

im_status im_once_run(im_once *once, void (*routine)(void *context), void *context) {
    if (!once || !routine) return IM_ERR_INVALID;
    return (im_status)im_os_once(&once->state_, routine, context);
}

/* -------------------------------------------------------------------------- */
/* Threads                                                                    */
/* -------------------------------------------------------------------------- */

im_status im_thread_start(im_thread **thread, void (*routine)(void *context), void *context) {
    if (!thread || !routine) return IM_ERR_INVALID;
    if (!im_os_ensure_tid_fls()) return IM_ERR_NO_RESOURCES;
    struct im_thread *t = (struct im_thread *)im_thr_alloc(sizeof(*t));
    if (!t) return IM_ERR_NO_MEMORY;
    t->os_handle = 0u;
    t->unique_id = __atomic_fetch_add(&g_im_next_unique_tid, 1ULL, __ATOMIC_RELAXED);
    t->os_tid = 0u;
    t->refs = 2u; /* the caller's handle and the running thread */
    t->routine = routine;
    t->context = context;
    t->fallback_next = NULL;

    uintptr_t h = 0u;
    int err = im_os_thread_spawn(&h, t);
    if (err != IM_STATUS_OK) {
        im_thr_free(t);
        return (im_status)err;
    }
    t->os_handle = h;
    *thread = t;
    return IM_STATUS_OK;
}

im_status im_thread_join(im_thread **thread) {
    if (!thread || !*thread) return IM_ERR_INVALID;
    struct im_thread *t = *thread;
    if (t->unique_id == im_os_current_unique_id()) {
        return IM_ERR_DEADLOCK;
    }
    /* If the thread's identity store failed for lack of memory, a live system thread id match still catches a
       self-join. */
    uint32_t self_os_tid = im_os_current_native_tid();
    uint32_t t_os_tid = __atomic_load_n(&t->os_tid, __ATOMIC_ACQUIRE);
    if (self_os_tid != 0u && t_os_tid == self_os_tid) {
        int probe = im_os_thread_wait(t->os_handle, 0u);
        if (probe == IM_WAIT_TIMEOUT) return IM_ERR_DEADLOCK;
        if (probe != IM_WAIT_OK) return IM_ERR_NO_RESOURCES;
    }
    if (im_os_thread_wait(t->os_handle, IM_OS_INFINITE) != IM_WAIT_OK) {
        return IM_ERR_NO_RESOURCES;
    }
    if (!im_os_thread_close(t->os_handle)) {
        return IM_ERR_NO_RESOURCES;
    }
    *thread = NULL;
    im_thread_release(t);
    return IM_STATUS_OK;
}

im_status im_thread_detach(im_thread **thread) {
    if (!thread || !*thread) return IM_ERR_INVALID;
    struct im_thread *t = *thread;
    if (!im_os_thread_close(t->os_handle)) {
        return IM_ERR_NO_RESOURCES;
    }
    *thread = NULL;
    im_thread_release(t);
    return IM_STATUS_OK;
}

uint64_t im_thread_id(void) {
    return im_os_current_unique_id();
}

uint64_t im_thread_handle_id(const im_thread *thread) {
    return thread ? thread->unique_id : 0ULL;
}

void im_thread_yield(void) {
    im_os_yield();
}

void im_thread_sleep_ms(uint32_t milliseconds) {
    if (milliseconds == 0u) {
        im_os_yield();
        return;
    }
    int64_t start = im_clock_monotonic_ns();
    uint64_t want = (uint64_t)milliseconds * 1000000ULL;
    for (;;) {
        int64_t now = im_clock_monotonic_ns();
        uint64_t elapsed = now > start ? (uint64_t)(now - start) : 0ULL;
        if (elapsed >= want) return;
        uint32_t chunk = im_ns_to_chunk_ms(want - elapsed);
#ifdef IM_THREADING_TEST_HOOKS
        g_im_thread_hooks.sleep_calls++;
        g_im_thread_hooks.last_sleep_ms = chunk;
        if (g_im_thread_hooks.override_mono_ns) {
            g_im_thread_hooks.fake_mono_ns += (int64_t)chunk * 1000000LL;
            continue;
        }
#endif
        im_os_sleep_ms(chunk);
    }
}

/* -------------------------------------------------------------------------- */
/* Thread-local keys                                                          */
/* -------------------------------------------------------------------------- */

im_status im_tls_create(im_tls_key *key, void (*destructor)(void *value)) {
    if (!key) return IM_ERR_INVALID;
    return (im_status)im_os_tls_create(key, destructor);
}

void *im_tls_get(im_tls_key key) {
    return im_os_tls_get(key);
}

im_status im_tls_set(im_tls_key key, void *value) {
    return (im_status)im_os_tls_set(key, value);
}
