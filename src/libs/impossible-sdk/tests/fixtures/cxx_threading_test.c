/* Stress, semantic, handle-count, and TSan tests for parts/cxx/threading.c (D09 T01 §4).
   Compiles in two modes:
     1. Windows Tier 0 freestanding (-nostdlib) against production libImpossibleCxxThreading.a
     2. Native Linux host with -fsanitize=thread against parts/cxx/threading.c
   With -DIM_THREADING_TEST_HOOKS, also exercises injected failure and deadline-chunking contracts. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>
#include <impossible/base.h>
#include "threading_abi.h"

#ifdef _WIN32
#define TEST_EPERM     1
#define TEST_EAGAIN    11
#define TEST_ENOMEM    12
#define TEST_EBUSY     16
#define TEST_EINVAL    22
#define TEST_EDEADLK   36
#define TEST_ETIMEDOUT 138
__declspec(dllimport) void ExitProcess(unsigned int code);
__declspec(dllimport) void *GetStdHandle(unsigned long which);
__declspec(dllimport) int ReadFile(void *h, void *buf, unsigned long n, unsigned long *got, void *ov);
static void test_exit(int code) { ExitProcess((unsigned int)code); }
static void test_wait_stdin_byte(void) {
    char ch = 0;
    unsigned long got = 0;
    (void)ReadFile(GetStdHandle((unsigned long)-10), &ch, 1u, &got, NULL);
}
#else
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define TEST_EPERM     EPERM
#define TEST_EAGAIN    EAGAIN
#define TEST_ENOMEM    ENOMEM
#define TEST_EBUSY     EBUSY
#define TEST_EINVAL    EINVAL
#define TEST_EDEADLK   EDEADLK
#define TEST_ETIMEDOUT ETIMEDOUT
void *im_alloc(size_t bytes) { return calloc(1, bytes); }
void im_free(void *p) { free(p); }
bool im_print(const char *s) { return fputs(s, stdout) >= 0 && fflush(stdout) == 0; }
static void test_exit(int code) { exit(code); }
#endif

#ifdef IM_THREADING_TEST_HOOKS
#include "../../src/thread_hooks.h"
im_thread_hooks g_im_thread_hooks;
#endif

static void fail_at(int code, const char *msg) {
    im_print("FAIL: ");
    im_print(msg);
    im_print("\n");
    test_exit(code);
}

/* -------------------------------------------------------------------------- */
/* 1. 8 threads x N lock + notify_one predicate-handoff rounds + broadcast    */
/* -------------------------------------------------------------------------- */
#ifdef _WIN32
#define HANDOFF_ROUNDS_PER_THREAD 100000
#else
#define HANDOFF_ROUNDS_PER_THREAD 4000
#endif

static __libcpp_mutex_t g_ring_mu;
static __libcpp_condvar_t g_ring_cv[8];
static int g_ring_turn = 0;
static int g_ring_total = 0;

static void *ring_worker(void *arg) {
    int id = (int)(intptr_t)arg;
    for (int i = 0; i < HANDOFF_ROUNDS_PER_THREAD; i++) {
        if (__libcpp_mutex_lock(&g_ring_mu) != 0) fail_at(10, "ring lock");
        while (g_ring_turn != id) {
            if (__libcpp_condvar_wait(&g_ring_cv[id], &g_ring_mu) != 0) fail_at(11, "ring wait");
        }
        g_ring_total++;
        int next = (id + 1) & 7;
        g_ring_turn = next;
        if (__libcpp_condvar_signal(&g_ring_cv[next]) != 0) fail_at(12, "ring signal");
        if (__libcpp_mutex_unlock(&g_ring_mu) != 0) fail_at(13, "ring unlock");
    }
    return NULL;
}

static __libcpp_mutex_t g_bcast_mu;
static __libcpp_condvar_t g_bcast_cv;
static __libcpp_condvar_t g_bcast_ready_cv;
static int g_bcast_parked = 0;
static int g_bcast_go = 0;
static int g_bcast_woke = 0;

static void *bcast_worker(void *arg) {
    (void)arg;
    if (__libcpp_mutex_lock(&g_bcast_mu) != 0) fail_at(14, "bcast lock");
    g_bcast_parked++;
    __libcpp_condvar_signal(&g_bcast_ready_cv);
    while (!g_bcast_go) {
        if (__libcpp_condvar_wait(&g_bcast_cv, &g_bcast_mu) != 0) fail_at(15, "bcast wait");
    }
    g_bcast_woke++;
    if (__libcpp_mutex_unlock(&g_bcast_mu) != 0) fail_at(16, "bcast unlock");
    return NULL;
}

static void test_mutex_and_condvar(void) {
    __libcpp_thread_t th[8];
    g_ring_turn = 0;
    g_ring_total = 0;
    for (int i = 0; i < 8; i++) {
        if (__libcpp_thread_create(&th[i], ring_worker, (void *)(intptr_t)i) != 0) fail_at(17, "ring create");
    }
    for (int i = 0; i < 8; i++) {
        if (__libcpp_thread_join(&th[i]) != 0) fail_at(18, "ring join");
        if (!__libcpp_thread_isnull(&th[i])) fail_at(19, "ring handle not cleared");
    }
    if (g_ring_total != 8 * HANDOFF_ROUNDS_PER_THREAD) fail_at(20, "ring total mismatch");

    /* Broadcast with 4 confirmed parked waiters. */
    __libcpp_thread_t bw[4];
    g_bcast_parked = 0;
    g_bcast_go = 0;
    g_bcast_woke = 0;
    for (int i = 0; i < 4; i++) {
        if (__libcpp_thread_create(&bw[i], bcast_worker, NULL) != 0) fail_at(21, "bcast create");
    }
    __libcpp_mutex_lock(&g_bcast_mu);
    while (g_bcast_parked < 4) {
        __libcpp_condvar_wait(&g_bcast_ready_cv, &g_bcast_mu);
    }
    g_bcast_go = 1;
    __libcpp_condvar_broadcast(&g_bcast_cv);
    __libcpp_mutex_unlock(&g_bcast_mu);
    for (int i = 0; i < 4; i++) {
        if (__libcpp_thread_join(&bw[i]) != 0) fail_at(22, "bcast join");
    }
    if (g_bcast_woke != 4) fail_at(23, "bcast woke mismatch");
}

/* -------------------------------------------------------------------------- */
/* 2. Foreign-unlock exclusion check (§4 Test checkpoint)                     */
/* -------------------------------------------------------------------------- */
static __libcpp_mutex_t g_own_mu;
static __libcpp_mutex_t g_own_gate_mu;
static __libcpp_condvar_t g_own_gate_cv;
static int g_own_locked = 0;
static int g_own_release = 0;

static void *owner_park_worker(void *arg) {
    (void)arg;
    if (__libcpp_mutex_lock(&g_own_mu) != 0) fail_at(30, "owner lock");
    __libcpp_mutex_lock(&g_own_gate_mu);
    g_own_locked = 1;
    __libcpp_condvar_signal(&g_own_gate_cv);
    while (!g_own_release) {
        __libcpp_condvar_wait(&g_own_gate_cv, &g_own_gate_mu);
    }
    __libcpp_mutex_unlock(&g_own_gate_mu);
    if (__libcpp_mutex_unlock(&g_own_mu) != 0) fail_at(31, "owner unlock");
    return NULL;
}

static int g_third_trylock_result = -1;
static void *third_trylock_worker(void *arg) {
    (void)arg;
    g_third_trylock_result = __libcpp_mutex_trylock(&g_own_mu) ? 1 : 0;
    if (g_third_trylock_result == 1) {
        __libcpp_mutex_unlock(&g_own_mu);
    }
    return NULL;
}

static void test_foreign_unlock_refusal(void) {
    __libcpp_thread_t owner_th = 0;
    g_own_locked = 0;
    g_own_release = 0;
    if (__libcpp_thread_create(&owner_th, owner_park_worker, NULL) != 0) fail_at(32, "owner create");

    __libcpp_mutex_lock(&g_own_gate_mu);
    while (!g_own_locked) __libcpp_condvar_wait(&g_own_gate_cv, &g_own_gate_mu);
    __libcpp_mutex_unlock(&g_own_gate_mu);

    /* Foreign thread attempts unlock: must return EPERM and keep lock held! */
    int ur = __libcpp_mutex_unlock(&g_own_mu);
    if (ur != TEST_EPERM) fail_at(33, "foreign unlock did not return EPERM");
    if (__libcpp_mutex_destroy(&g_own_mu) != TEST_EBUSY) fail_at(34, "locked destroy did not return EBUSY");

    /* Third thread must still fail trylock while owner is parked. */
    __libcpp_thread_t third_th = 0;
    g_third_trylock_result = -1;
    if (__libcpp_thread_create(&third_th, third_trylock_worker, NULL) != 0) fail_at(35, "third create");
    if (__libcpp_thread_join(&third_th) != 0) fail_at(36, "third join");
    if (g_third_trylock_result != 0) fail_at(37, "foreign unlock released underlying lock");

    __libcpp_mutex_lock(&g_own_gate_mu);
    g_own_release = 1;
    __libcpp_condvar_signal(&g_own_gate_cv);
    __libcpp_mutex_unlock(&g_own_gate_mu);
    if (__libcpp_thread_join(&owner_th) != 0) fail_at(38, "owner join");

    if (!__libcpp_mutex_trylock(&g_own_mu)) fail_at(39, "post-release trylock failed");
    if (__libcpp_mutex_unlock(&g_own_mu) != 0) fail_at(40, "post-release unlock failed");
}

/* -------------------------------------------------------------------------- */
/* 3. Recursive mutex (depth, overflow, and 2-worker TSan contention)         */
/* -------------------------------------------------------------------------- */
static __libcpp_recursive_mutex_t g_rec_mu;
static int g_rec_total = 0;

static void *rec_worker(void *arg) {
    (void)arg;
    for (int i = 0; i < 2000; i++) {
        if (__libcpp_recursive_mutex_lock(&g_rec_mu) != 0) fail_at(41, "rec lock 1");
        if (!__libcpp_recursive_mutex_trylock(&g_rec_mu)) fail_at(42, "rec trylock 2");
        g_rec_total++;
        if (__libcpp_recursive_mutex_unlock(&g_rec_mu) != 0) fail_at(43, "rec unlock 2");
        if (__libcpp_recursive_mutex_unlock(&g_rec_mu) != 0) fail_at(44, "rec unlock 1");
    }
    return NULL;
}

static void test_recursive_mutex(void) {
    if (__libcpp_recursive_mutex_init(&g_rec_mu) != 0) fail_at(45, "rec init");
    /* Depth overflow check: lock -> EAGAIN, trylock -> false, depth preserved. */
    if (__libcpp_recursive_mutex_lock(&g_rec_mu) != 0) fail_at(46, "rec lock overflow setup");
    g_rec_mu.__depth = UINT32_MAX;
    if (__libcpp_recursive_mutex_lock(&g_rec_mu) != TEST_EAGAIN) fail_at(47, "rec lock overflow EAGAIN");
    if (__libcpp_recursive_mutex_trylock(&g_rec_mu)) fail_at(48, "rec trylock overflow must be false");
    if (g_rec_mu.__depth != UINT32_MAX) fail_at(49, "rec depth corrupted on overflow");
    g_rec_mu.__depth = 1u;
    if (__libcpp_recursive_mutex_unlock(&g_rec_mu) != 0) fail_at(50, "rec unlock after overflow");

    /* Two-worker contention (exercises atomic owner check under TSan). */
    __libcpp_thread_t r1 = 0, r2 = 0;
    g_rec_total = 0;
    if (__libcpp_thread_create(&r1, rec_worker, NULL) != 0) fail_at(51, "rec create 1");
    if (__libcpp_thread_create(&r2, rec_worker, NULL) != 0) fail_at(52, "rec create 2");
    if (__libcpp_thread_join(&r1) != 0) fail_at(53, "rec join 1");
    if (__libcpp_thread_join(&r2) != 0) fail_at(54, "rec join 2");
    if (g_rec_total != 4000) fail_at(55, "rec total mismatch");
    if (__libcpp_recursive_mutex_destroy(&g_rec_mu) != 0) fail_at(56, "rec destroy");
}

/* -------------------------------------------------------------------------- */
/* 4. Direct __libcpp_execute_once across 8 threads                           */
/* -------------------------------------------------------------------------- */
static __libcpp_exec_once_flag g_once_flag = {0u};
static __libcpp_exec_once_flag g_once_inner_flag = {0u};
static int g_once_calls = 0;
static int g_once_inner_calls = 0;
static int g_once_value = 0;

static void once_inner_fn(void) {
    g_once_inner_calls++;
}

static void once_init_fn(void) {
    g_once_calls++;
    if (__libcpp_execute_once(&g_once_inner_flag, once_inner_fn) != 0) fail_at(59, "nested once failed");
    g_once_value = 4242;
}

static void *once_worker(void *arg) {
    (void)arg;
    if (__libcpp_execute_once(&g_once_flag, once_init_fn) != 0) fail_at(60, "once call");
    if (g_once_value != 4242 || g_once_inner_calls != 1) fail_at(61, "once value not visible");
    return NULL;
}

static void test_execute_once(void) {
    __libcpp_thread_t th[8];
    for (int i = 0; i < 8; i++) {
        if (__libcpp_thread_create(&th[i], once_worker, NULL) != 0) fail_at(62, "once create");
    }
    for (int i = 0; i < 8; i++) {
        if (__libcpp_thread_join(&th[i]) != 0) fail_at(63, "once join");
    }
    if (g_once_calls != 1 || g_once_inner_calls != 1) fail_at(64, "once called more than once");
}

/* -------------------------------------------------------------------------- */
/* 5. Self-join EDEADLK + subsequent external join                            */
/* -------------------------------------------------------------------------- */
static __libcpp_mutex_t g_sj_mu;
static __libcpp_condvar_t g_sj_cv;
static __libcpp_thread_t g_sj_handle = 0;
static int g_sj_handle_ready = 0;
static int g_sj_err = 0;
static int g_sj_preserved = 0;

static void *self_join_worker(void *arg) {
    (void)arg;
    __libcpp_mutex_lock(&g_sj_mu);
    while (!g_sj_handle_ready) __libcpp_condvar_wait(&g_sj_cv, &g_sj_mu);
    __libcpp_mutex_unlock(&g_sj_mu);

    g_sj_err = __libcpp_thread_join(&g_sj_handle);
    g_sj_preserved = !__libcpp_thread_isnull(&g_sj_handle) ? 1 : 0;
    return NULL;
}

static void test_self_join(void) {
    g_sj_handle = 0;
    g_sj_handle_ready = 0;
    g_sj_err = 0;
    g_sj_preserved = 0;
    if (__libcpp_thread_create(&g_sj_handle, self_join_worker, NULL) != 0) fail_at(70, "sj create");
    __libcpp_mutex_lock(&g_sj_mu);
    g_sj_handle_ready = 1;
    __libcpp_condvar_signal(&g_sj_cv);
    __libcpp_mutex_unlock(&g_sj_mu);

    if (__libcpp_thread_join(&g_sj_handle) != 0) fail_at(71, "sj external join");
    if (g_sj_err != TEST_EDEADLK) fail_at(72, "sj did not return EDEADLK");
    if (g_sj_preserved != 1) fail_at(73, "sj cleared handle on EDEADLK");
}

/* -------------------------------------------------------------------------- */
/* 6. TLS read-back, isolation, and detached destructor completion            */
/* -------------------------------------------------------------------------- */
static __libcpp_tls_key g_tls_key = 0;
static __libcpp_mutex_t g_tls_mu;
static __libcpp_condvar_t g_tls_cv;
static int g_tls_written = 0;
static int g_tls_dtor_count = 0;
static void *g_detached_token_seen = NULL;
static int g_detached_done = 0;

static int g_tls_slots[3] = {101, 202, 303};

static void tls_dtor(void *val) {
    __libcpp_mutex_lock(&g_tls_mu);
    g_tls_dtor_count++;
    if (val == &g_tls_slots[2]) {
        g_detached_token_seen = val;
        g_detached_done = 1;
        __libcpp_condvar_broadcast(&g_tls_cv);
    }
    __libcpp_mutex_unlock(&g_tls_mu);
}

static void *tls_iso_worker(void *arg) {
    void *mine = arg;
    if (__libcpp_tls_set(g_tls_key, mine) != 0) fail_at(80, "tls set");
    __libcpp_mutex_lock(&g_tls_mu);
    g_tls_written++;
    __libcpp_condvar_broadcast(&g_tls_cv);
    while (g_tls_written < 2) __libcpp_condvar_wait(&g_tls_cv, &g_tls_mu);
    __libcpp_mutex_unlock(&g_tls_mu);
    if (__libcpp_tls_get(g_tls_key) != mine) fail_at(81, "tls read-back isolation mismatch");
    return NULL;
}

static void *tls_detach_worker(void *arg) {
    if (__libcpp_tls_set(g_tls_key, arg) != 0) fail_at(82, "detach tls set");
    if (__libcpp_tls_get(g_tls_key) != arg) fail_at(83, "detach tls get");
    __libcpp_thread_yield();
    /* Return a non-null sentinel that the trampoline must ignore. */
    return (void *)(uintptr_t)0xDEADBEEFu;
}

static void *tls_create_worker(void *arg) {
    (void)arg;
    for (int i = 0; i < 4; i++) {
        __libcpp_tls_key k = 0;
        if (__libcpp_tls_create(&k, NULL) != 0) fail_at(94, "concurrent tls create");
        if (__libcpp_tls_set(k, &g_tls_slots[0]) != 0) fail_at(95, "concurrent tls set");
        if (__libcpp_tls_get(k) != &g_tls_slots[0]) fail_at(96, "concurrent tls get");
    }
    return NULL;
}

static void test_tls_and_detach(void) {
    if (__libcpp_tls_create(&g_tls_key, tls_dtor) != 0) fail_at(84, "tls create");
    g_tls_written = 0;
    g_tls_dtor_count = 0;
    g_detached_token_seen = NULL;
    g_detached_done = 0;

    __libcpp_thread_t t1 = 0, t2 = 0, tc = 0;
    if (__libcpp_thread_create(&t1, tls_iso_worker, &g_tls_slots[0]) != 0) fail_at(85, "tls iso create 1");
    if (__libcpp_thread_create(&t2, tls_iso_worker, &g_tls_slots[1]) != 0) fail_at(86, "tls iso create 2");
    if (__libcpp_thread_create(&tc, tls_create_worker, NULL) != 0) fail_at(97, "tls concurrent creator");
    if (__libcpp_thread_join(&t1) != 0) fail_at(87, "tls iso join 1");
    if (__libcpp_thread_join(&t2) != 0) fail_at(88, "tls iso join 2");
    if (__libcpp_thread_join(&tc) != 0) fail_at(98, "tls concurrent creator join");

    __libcpp_thread_t dh = 0;
    if (__libcpp_thread_create(&dh, tls_detach_worker, &g_tls_slots[2]) != 0) fail_at(89, "detach create");
    if (__libcpp_thread_detach(&dh) != 0) fail_at(90, "detach");
    if (!__libcpp_thread_isnull(&dh)) fail_at(91, "detach did not clear handle");

    __libcpp_mutex_lock(&g_tls_mu);
    while (!g_detached_done) __libcpp_condvar_wait(&g_tls_cv, &g_tls_mu);
    __libcpp_mutex_unlock(&g_tls_mu);
    if (g_detached_token_seen != &g_tls_slots[2]) fail_at(92, "detach dtor wrong value");
    if (g_tls_dtor_count < 3) fail_at(93, "tls dtors did not run for all 3 workers");
}

/* -------------------------------------------------------------------------- */
/* 7. 1,000 create and join cycles + timedwait + sleep                        */
/* -------------------------------------------------------------------------- */
static void *noop_worker(void *arg) {
    int *p = (int *)arg;
    *p = 1;
    return NULL;
}

static __libcpp_mutex_t g_tw_mu;
static __libcpp_condvar_t g_tw_cv;
static int g_tw_signaled = 0;

static void *timedwait_signaler(void *arg) {
    (void)arg;
    __im_thread_sleep_ns(10000000LL); /* 10 ms */
    __libcpp_mutex_lock(&g_tw_mu);
    g_tw_signaled = 1;
    __libcpp_condvar_signal(&g_tw_cv);
    __libcpp_mutex_unlock(&g_tw_mu);
    return NULL;
}

static void test_now_plus_ms(__libcpp_timespec_t *out, int64_t add_ms) {
#ifdef _WIN32
    typedef struct { unsigned long lo; unsigned long hi; } ft_t;
    __declspec(dllimport) void GetSystemTimeAsFileTime(ft_t *);
    ft_t ft;
    GetSystemTimeAsFileTime(&ft);
    uint64_t t100 = ((uint64_t)ft.hi << 32) | (uint64_t)ft.lo;
    uint64_t ns = (t100 - 116444736000000000ULL) * 100ULL + (uint64_t)add_ms * 1000000ULL;
    out->tv_sec = (time_t)(ns / 1000000000ULL);
    out->tv_nsec = (long)(ns % 1000000000ULL);
#else
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    uint64_t ns = (uint64_t)ts.tv_nsec + (uint64_t)add_ms * 1000000ULL;
    out->tv_sec = ts.tv_sec + (time_t)(ns / 1000000000ULL);
    out->tv_nsec = (long)(ns % 1000000000ULL);
#endif
}

static void test_1000_create_join_cycles(void) {
    for (int i = 0; i < 1000; i++) {
        int done = 0;
        __libcpp_thread_t th = 0;
        if (__libcpp_thread_create(&th, noop_worker, &done) != 0) fail_at(100, "1000 create");
        __libcpp_thread_id tid = __libcpp_thread_get_id(&th);
        __libcpp_thread_id self = __libcpp_thread_get_current_id();
        if (__libcpp_thread_id_equal(tid, self)) fail_at(101, "worker tid equals main tid");
        if (!(__libcpp_thread_id_less(tid, self) || __libcpp_thread_id_less(self, tid))) {
            fail_at(102, "tid less not strict weak order");
        }
        if (__libcpp_thread_join(&th) != 0) fail_at(103, "1000 join");
        if (done != 1) fail_at(104, "1000 worker did not run");
    }
    /* Two finished-but-unjoined workers keep distinct public IDs from each other and a new worker. */
    {
        int d1 = 0, d2 = 0;
        __libcpp_thread_t a = 0, b = 0;
        if (__libcpp_thread_create(&a, noop_worker, &d1) != 0) fail_at(106, "uid create a");
        __im_thread_sleep_ns(5000000LL);
        if (__libcpp_thread_create(&b, noop_worker, &d2) != 0) fail_at(107, "uid create b");
        if (__libcpp_thread_id_equal(__libcpp_thread_get_id(&a), __libcpp_thread_get_id(&b))) {
            fail_at(108, "distinct workers shared public thread id");
        }
        if (__libcpp_thread_join(&a) != 0 || __libcpp_thread_join(&b) != 0) fail_at(109, "uid join");
    }
    /* Real short sleep, expired/INT64_MIN timedwait, real finite timeout, and real signal before deadline. */
    __im_thread_sleep_ns(1000000LL);
    __libcpp_mutex_t tm = {0};
    __libcpp_condvar_t tcv = {0};
    __libcpp_timespec_t past = {1, 0};
    __libcpp_mutex_lock(&tm);
    if (__libcpp_condvar_timedwait(&tcv, &tm, &past) != TEST_ETIMEDOUT) fail_at(105, "past timedwait ETIMEDOUT");
    __libcpp_timespec_t min_ts = {(time_t)INT64_MIN, 0};
    if (__libcpp_condvar_timedwait(&tcv, &tm, &min_ts) != TEST_ETIMEDOUT) fail_at(130, "INT64_MIN timedwait ETIMEDOUT");
    __libcpp_timespec_t soon;
    test_now_plus_ms(&soon, 15);
    if (__libcpp_condvar_timedwait(&tcv, &tm, &soon) != TEST_ETIMEDOUT) fail_at(131, "real finite timedwait ETIMEDOUT");
    if (__libcpp_mutex_unlock(&tm) != 0) fail_at(132, "mutex not owned after timedwait timeout");
    __libcpp_condvar_destroy(&tcv);
    __libcpp_mutex_destroy(&tm);

    /* Real notification before finite deadline (2000 ms) with mutex locked before spawning signaler
       so the timedwait loop is guaranteed to enter at least once. */
    g_tw_signaled = 0;
    __libcpp_mutex_lock(&g_tw_mu);
    __libcpp_thread_t sig_th = 0;
    if (__libcpp_thread_create(&sig_th, timedwait_signaler, NULL) != 0) fail_at(133, "tw signaler create");
    __libcpp_timespec_t dl;
    test_now_plus_ms(&dl, 2000);
    int wait_calls = 0;
    while (!g_tw_signaled) {
        int r = __libcpp_condvar_timedwait(&g_tw_cv, &g_tw_mu, &dl);
        if (r != 0) fail_at(134, "real finite timedwait missed signal");
        wait_calls++;
    }
    if (wait_calls < 1) fail_at(137, "real finite timedwait never waited");
    if (__libcpp_mutex_unlock(&g_tw_mu) != 0) fail_at(135, "mutex not owned after timedwait signal");
    if (__libcpp_thread_join(&sig_th) != 0) fail_at(136, "tw signaler join");
}

#ifdef IM_THREADING_TEST_HOOKS
static __libcpp_thread_id g_fls_fb_worker_seen_id = 0;
static __libcpp_thread_id g_fls_fb_dtor_seen_id = 0;
static int g_fls_fb_dtor_calls = 0;
static int g_fls_fb_tls_set_err = 0;
static __libcpp_tls_key g_fls_fb_key = 0;

#ifdef _WIN32
__declspec(dllimport) void *__stdcall CreateThread(void *, size_t, unsigned long (__stdcall *)(void *), void *, unsigned long, unsigned long *);
__declspec(dllimport) unsigned long __stdcall WaitForSingleObject(void *, unsigned long);
__declspec(dllimport) int __stdcall CloseHandle(void *);

typedef struct {
    __libcpp_mutex_t mu;
    int lock_rc;
    int unlock_rc;
    int id_same;
} raw_fls_ctx;

static unsigned long __stdcall raw_fls_main_like_worker(void *p) {
    raw_fls_ctx *c = (raw_fls_ctx *)p;
    __libcpp_thread_id id1 = __libcpp_thread_get_current_id();
    c->lock_rc = __libcpp_mutex_lock(&c->mu);
    /* Clear fail_fls_set mid-lock to prove transient FLS failure cannot change owner ID on unlock. */
    g_im_thread_hooks.fail_fls_set = false;
    c->unlock_rc = __libcpp_mutex_unlock(&c->mu);
    __libcpp_thread_id id2 = __libcpp_thread_get_current_id();
    c->id_same = __libcpp_thread_id_equal(id1, id2) ? 1 : 0;
    return 0u;
}

typedef struct {
    __libcpp_recursive_mutex_t rmu;
    __libcpp_mutex_t gate;
    __libcpp_condvar_t cv;
    int stage;
    int foreign_trylock_ok;
    int foreign_unlock_rc;
    int owner_ok;
} rec_fls_ctx;

static unsigned long __stdcall rec_fls_foreign_worker(void *p) {
    rec_fls_ctx *c = (rec_fls_ctx *)p;
    c->foreign_trylock_ok = __libcpp_recursive_mutex_trylock(&c->rmu) ? 1 : 0;
    c->foreign_unlock_rc = __libcpp_recursive_mutex_unlock(&c->rmu);
    return 0u;
}

static unsigned long __stdcall rec_fls_slot_filler(void *p) {
    (void)p;
    (void)__libcpp_thread_get_current_id();
    return 0u;
}

static unsigned long __stdcall rec_fls_owner_worker(void *p) {
    rec_fls_ctx *c = (rec_fls_ctx *)p;
    __libcpp_thread_id id1 = __libcpp_thread_get_current_id();
    int rc1 = __libcpp_recursive_mutex_lock(&c->rmu);
    __atomic_store_n(&g_im_thread_hooks.fail_fls_alloc, false, __ATOMIC_RELEASE);
    __libcpp_thread_id id2 = __libcpp_thread_get_current_id();
    int rc2 = __libcpp_recursive_mutex_lock(&c->rmu);
    void *fh = CreateThread(NULL, 0, rec_fls_foreign_worker, c, 0, NULL);
    if (fh) {
        WaitForSingleObject(fh, 0xFFFFFFFFu);
        CloseHandle(fh);
    }
    int u1 = __libcpp_recursive_mutex_unlock(&c->rmu);
    int u2 = __libcpp_recursive_mutex_unlock(&c->rmu);
    c->owner_ok = (rc1 == 0 && rc2 == 0 && u1 == 0 && u2 == 0 && !__libcpp_thread_id_equal(id1, id2)) ? 1 : 0;
    return 0u;
}
#endif

static void fls_fb_dtor(void *val) {
    (void)val;
    g_fls_fb_dtor_calls++;
    g_fls_fb_dtor_seen_id = __libcpp_thread_get_current_id();
}

static void *fls_fallback_worker(void *arg) {
    int mode = (int)(intptr_t)arg;
    if (mode == 0) {
        /* Persistent FLS failure: identity lookup works, and arming a user TLS destructor refuses with ENOMEM. */
        g_fls_fb_worker_seen_id = __libcpp_thread_get_current_id();
        g_fls_fb_tls_set_err = __libcpp_tls_set(g_fls_fb_key, &g_tls_slots[0]);
    } else {
        /* Transient startup FLS failure: worker never queries current_id before returning;
           __libcpp_tls_set promotes box ID into FLS so the destructor sees the exact creator handle ID. */
        g_fls_fb_tls_set_err = __libcpp_tls_set(g_fls_fb_key, &g_tls_slots[1]);
    }
    return NULL;
}

static void test_injected_contracts(void) {
    /* 1. fail_alloc -> ENOMEM, handle preserved. */
    __libcpp_thread_t h = (uintptr_t)0x1234u;
    int sentinel = 77;
    g_im_thread_hooks = (im_thread_hooks){0};
    g_im_thread_hooks.fail_alloc = true;
    if (__libcpp_thread_create(&h, noop_worker, &sentinel) != TEST_ENOMEM) fail_at(110, "fail_alloc ENOMEM");
    if (h != (uintptr_t)0x1234u || sentinel != 77) fail_at(111, "fail_alloc mutated state");

    /* 2. fail_create inside backend -> EAGAIN, production cleanup frees box (alloc_count == free_count), arg preserved. */
    g_im_thread_hooks = (im_thread_hooks){0};
    g_im_thread_hooks.fail_create = true;
    if (__libcpp_thread_create(&h, noop_worker, &sentinel) != TEST_EAGAIN) fail_at(112, "fail_create EAGAIN");
    if (h != (uintptr_t)0x1234u || sentinel != 77) fail_at(113, "fail_create mutated state");
    if (g_im_thread_hooks.alloc_count != 1ULL || g_im_thread_hooks.free_count != 1ULL) {
        fail_at(113, "fail_create leaked thread box");
    }

    /* 3. fail_wait and fail_close inside backend preserve handle on join/detach. */
    g_im_thread_hooks = (im_thread_hooks){0};
    int done = 0;
    h = 0;
    if (__libcpp_thread_create(&h, noop_worker, &done) != 0) fail_at(114, "inj create");
    g_im_thread_hooks.fail_wait = true;
    if (__libcpp_thread_join(&h) != TEST_EINVAL) fail_at(115, "fail_wait EINVAL");
    if (h == 0) fail_at(116, "fail_wait cleared handle");
    g_im_thread_hooks.fail_wait = false;
    g_im_thread_hooks.fail_close = true;
    if (__libcpp_thread_join(&h) != TEST_EINVAL) fail_at(117, "fail_close join EINVAL");
    if (h == 0) fail_at(118, "fail_close cleared handle");
    if (__libcpp_thread_detach(&h) != TEST_EINVAL) fail_at(119, "fail_close detach EINVAL");
    if (h == 0) fail_at(120, "fail_close detach cleared handle");
    g_im_thread_hooks.fail_close = false;
    if (__libcpp_thread_join(&h) != 0 || h != 0) fail_at(121, "final join after injected failures");
    if (g_im_thread_hooks.alloc_count != g_im_thread_hooks.free_count) {
        fail_at(122, "thread box alloc/free imbalance");
    }

    /* 4. Controlled clock: expired, sub-ms ceiling, and >0xFFFFFFFE ms chunked timedwait + sub-ms sleep. */
    g_im_thread_hooks = (im_thread_hooks){0};
    g_im_thread_hooks.override_unix_ns = true;
    g_im_thread_hooks.fake_unix_ns = 1000LL * 1000000000LL;
    __libcpp_mutex_t m = {0};
    __libcpp_condvar_t cv = {0};
    __libcpp_mutex_lock(&m);
    __libcpp_timespec_t expired = {999, 0};
    if (__libcpp_condvar_timedwait(&cv, &m, &expired) != TEST_ETIMEDOUT || g_im_thread_hooks.cond_wait_calls != 0) {
        fail_at(123, "expired timedwait");
    }
    /* Sub-ms positive delta (500 ns) -> chunk_ms == 1 (never 0). */
    g_im_thread_hooks.force_cond_chunk_timeout_then_advance = true;
    __libcpp_timespec_t subms = {1000, 500};
    if (__libcpp_condvar_timedwait(&cv, &m, &subms) != TEST_ETIMEDOUT || g_im_thread_hooks.last_cond_wait_ms != 1u) {
        fail_at(124, "subms timedwait ceiling");
    }
    /* Multi-chunk deadline: 5,000,000 seconds (> 0xFFFFFFFE ms = ~4,294,967 s) -> 2 chunks, never INFINITE. */
    g_im_thread_hooks.cond_wait_calls = 0;
    g_im_thread_hooks.fake_unix_ns = 1000LL * 1000000000LL;
    __libcpp_timespec_t far_ts = {1000 + 5000000, 0};
    if (__libcpp_condvar_timedwait(&cv, &m, &far_ts) != TEST_ETIMEDOUT || g_im_thread_hooks.cond_wait_calls != 2) {
        fail_at(125, "chunked timedwait");
    }
    __libcpp_mutex_unlock(&m);
    __libcpp_condvar_destroy(&cv);
    __libcpp_mutex_destroy(&m);

    /* Sub-ms positive sleep_for (500 ns) -> last_sleep_ms == 1 (never 0). */
    g_im_thread_hooks = (im_thread_hooks){0};
    g_im_thread_hooks.override_mono_ns = true;
    g_im_thread_hooks.fake_mono_ns = 1000000LL;
    __im_thread_sleep_ns(500LL);
    if (g_im_thread_hooks.sleep_calls != 1 || g_im_thread_hooks.last_sleep_ms != 1u) {
        fail_at(126, "subms sleep ceiling");
    }

    /* 5. Worker FlsSetValue failure class:
          (a) Persistent failure: worker still reports exact box ID, and __libcpp_tls_set refuses with ENOMEM
              rather than arming a destructor without FLS identity installed.
          (b) Transient startup failure: __libcpp_tls_set promotes box ID into FLS so the TLS destructor
              (making the worker's first current-ID query after trampoline return) sees the exact handle ID. */
    if (__libcpp_tls_create(&g_fls_fb_key, fls_fb_dtor) != 0) fail_at(127, "fls fb tls create");
    g_im_thread_hooks = (im_thread_hooks){0};
    g_im_thread_hooks.fail_fls_set = true;
    g_fls_fb_worker_seen_id = 0;
    g_fls_fb_dtor_seen_id = 0;
    g_fls_fb_dtor_calls = 0;
    g_fls_fb_tls_set_err = 0;
    __libcpp_thread_t fh = 0;
    if (__libcpp_thread_create(&fh, fls_fallback_worker, (void *)(intptr_t)0) != 0) fail_at(127, "fls fallback create 0");
    __libcpp_thread_id expected_id = __libcpp_thread_get_id(&fh);
    if (__libcpp_thread_join(&fh) != 0) fail_at(128, "fls fallback join 0");
    g_im_thread_hooks.fail_fls_set = false;
    if (!__libcpp_thread_id_equal(g_fls_fb_worker_seen_id, expected_id)) {
        fail_at(129, "worker ID diverged when FlsSetValue failed");
    }
#ifdef _WIN32
    if (g_fls_fb_tls_set_err != TEST_ENOMEM || g_fls_fb_dtor_calls != 0) {
        fail_at(138, "tls_set armed destructor despite persistent FlsSetValue failure");
    }
#endif
    g_im_thread_hooks = (im_thread_hooks){0};
    g_im_thread_hooks.fail_fls_set_once = true;
    g_fls_fb_dtor_seen_id = 0;
    g_fls_fb_dtor_calls = 0;
    g_fls_fb_tls_set_err = -1;
    fh = 0;
    if (__libcpp_thread_create(&fh, fls_fallback_worker, (void *)(intptr_t)1) != 0) fail_at(139, "fls fallback create 1");
    expected_id = __libcpp_thread_get_id(&fh);
    if (__libcpp_thread_join(&fh) != 0) fail_at(140, "fls fallback join 1");
    if (g_fls_fb_tls_set_err != 0 || g_fls_fb_dtor_calls != 1 || !__libcpp_thread_id_equal(g_fls_fb_dtor_seen_id, expected_id)) {
        fail_at(141, "TLS destructor saw wrong worker ID or call count after transient startup FlsSetValue failure");
    }
#ifdef _WIN32
    /* 6. Non-worker (main-like) thread FlsSetValue failure: thread ID must stay stable across
          mutex lock/unlock instead of minting a new ID and returning EPERM on unlock. */
    {
        raw_fls_ctx rctx = {0};
        g_im_thread_hooks = (im_thread_hooks){0};
        g_im_thread_hooks.fail_fls_set = true;
        void *rh = CreateThread(NULL, 0, raw_fls_main_like_worker, &rctx, 0, NULL);
        if (!rh) fail_at(142, "raw fls CreateThread failed");
        if (WaitForSingleObject(rh, 0xFFFFFFFFu) != 0u) fail_at(143, "raw fls wait failed");
        CloseHandle(rh);
        g_im_thread_hooks.fail_fls_set = false;
        if (rctx.lock_rc != 0 || rctx.unlock_rc != 0 || rctx.id_same != 1) {
            fail_at(144, "non-worker thread ID unstable or mutex unlock failed under FlsSetValue failure");
        }
    }
    /* 7. Recursive mutex ownership across FLS allocation exhaustion overflow (> 256 slots) and recovery. */
    {
        rec_fls_ctx rfc = {0};
        if (__libcpp_recursive_mutex_init(&rfc.rmu) != 0) fail_at(145, "rec fls init");
        g_im_thread_hooks = (im_thread_hooks){0};
        __atomic_store_n(&g_im_thread_hooks.fail_fls_alloc, true, __ATOMIC_RELEASE);
        for (int batch = 0; batch < 8; batch++) {
            void *bh[32];
            for (int i = 0; i < 32; i++) {
                bh[i] = CreateThread(NULL, 0, rec_fls_slot_filler, NULL, 0, NULL);
                if (!bh[i]) fail_at(150, "rec fls slot filler CreateThread");
            }
            for (int i = 0; i < 32; i++) {
                if (WaitForSingleObject(bh[i], 0xFFFFFFFFu) != 0u) fail_at(151, "rec fls slot filler wait");
                CloseHandle(bh[i]);
            }
        }
        void *oh = CreateThread(NULL, 0, rec_fls_owner_worker, &rfc, 0, NULL);
        if (!oh) fail_at(146, "rec fls CreateThread failed");
        if (WaitForSingleObject(oh, 0xFFFFFFFFu) != 0u) fail_at(147, "rec fls wait failed");
        CloseHandle(oh);
        g_im_thread_hooks = (im_thread_hooks){0};
        if (rfc.owner_ok != 1 || rfc.foreign_trylock_ok != 0 || rfc.foreign_unlock_rc != TEST_EPERM) {
            fail_at(148, "recursive mutex ownership broke across FLS alloc recovery");
        }
        if (__libcpp_recursive_mutex_destroy(&rfc.rmu) != 0) fail_at(149, "rec fls destroy");
    }
#endif
    g_im_thread_hooks = (im_thread_hooks){0};
}
#endif

static int run_all_tests(bool pause_handles) {
    test_mutex_and_condvar();
    test_foreign_unlock_refusal();
    test_recursive_mutex();
    test_execute_once();
    test_self_join();
    test_tls_and_detach();
#ifdef IM_THREADING_TEST_HOOKS
    test_injected_contracts();
#endif
    if (pause_handles) {
#ifdef _WIN32
        im_print("BEFORE\n");
        test_wait_stdin_byte();
        test_1000_create_join_cycles();
        im_print("AFTER\n");
        test_wait_stdin_byte();
#else
        test_1000_create_join_cycles();
#endif
    } else {
        test_1000_create_join_cycles();
    }
    im_print("threading_test: OK\n");
    return 0;
}

#ifdef _WIN32
int im_main(void) {
    return run_all_tests(im_has_argument(L"--pause-handles"));
}
#else
int main(void) {
    return run_all_tests(false);
}
#endif
