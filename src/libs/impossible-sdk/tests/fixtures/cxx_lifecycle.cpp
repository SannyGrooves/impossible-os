/* Main lifecycle fixture for D09 T01 §7: explicit constructor priorities, 100 static constructors,
   .CRT$XCU, atexit/__cxa_atexit/__cxa_finalize (including competing drainers), OOM registration
   resilience, TLS-before-static teardown, std::exit, std::_Exit (FLS suppression), std::terminate. */
#include <impossible/base.h>
#include <impossible/file.h>
#include "cxx_lifecycle.h"

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <thread>

extern "C" void *__real_im_alloc(size_t bytes);
extern "C" void __real_im_free(void *ptr);

static std::atomic<int> g_fail_next_alloc{0};

extern "C" void *__wrap_im_alloc(size_t bytes) {
    if (g_fail_next_alloc.exchange(0, std::memory_order_acq_rel) != 0) {
        return nullptr;
    }
    return __real_im_alloc(bytes);
}

extern "C" void __wrap_im_free(void *ptr) {
    __real_im_free(ptr);
}

static int g_prios[8];
static int g_prio_ctor_counts[8];
static int g_prio_count = 0;
static int g_ctors[128];
static int g_ctor_count = 0;
static int g_xcu_count = 0;

static int g_atexit_ids[128];
static int g_atexit_count = 0;

static char g_log_buf[8192];
static size_t g_log_len = 0;
static const char *g_log_path = "lifecycle.log";

static void append_str(const char *s) {
    size_t n = std::strlen(s);
    if (g_log_len + n < sizeof(g_log_buf) - 1u) {
        std::memcpy(g_log_buf + g_log_len, s, n);
        g_log_len += n;
        g_log_buf[g_log_len] = '\0';
    }
}

static void append_int(int v) {
    char tmp[16];
    size_t n = 0;
    if (v < 0) {
        append_str("-");
        v = -v;
    }
    do {
        tmp[n++] = static_cast<char>('0' + (v % 10));
        v /= 10;
    } while (v > 0);
    while (n > 0) {
        char ch[2] = {tmp[--n], '\0'};
        append_str(ch);
    }
}

void lc_record_prio(int prio) {
    if (g_prio_count < 8) {
        g_prios[g_prio_count] = prio;
        g_prio_ctor_counts[g_prio_count] = g_ctor_count;
        g_prio_count++;
    }
}

void lc_record_ctor(int id) {
    if (g_ctor_count < 128) g_ctors[g_ctor_count++] = id;
}

void lc_record_xcu(void) {
    g_xcu_count++;
}

void lc_record_event(const char *tag) {
    append_str(tag);
    append_str("\n");
}

void lc_record_atexit_id(int id) {
    if (g_atexit_count < 128) g_atexit_ids[g_atexit_count++] = id;
    append_str("ATEXIT:");
    append_int(id);
    append_str("\n");
}

void lc_set_log_path(const char *path) {
    g_log_path = path;
}

void lc_flush_log(const char *path) {
    (void)im_write(path, g_log_buf, g_log_len, true, "lc");
}

/* Namespace-scope static object whose destructor writes the final ordered trace to disk. */
struct StaticLogFlusher {
    bool alive;
    StaticLogFlusher() : alive(true) {
        lc_record_event("STATIC_CTOR");
    }
    ~StaticLogFlusher() {
        lc_record_event("STATIC_DTOR");
        alive = false;
        lc_flush_log(g_log_path);
    }
};
static StaticLogFlusher g_flusher;

/* Main-thread thread_local object: must be destroyed BEFORE StaticLogFlusher::~StaticLogFlusher(),
   and must NEVER run on std::_Exit (persists quick_tls_bug.log independently if it ever does). */
struct MainTlsGuard {
    bool armed;
    bool armed_quick_exit;
    MainTlsGuard() : armed(false), armed_quick_exit(false) {}
    ~MainTlsGuard() {
        if (armed_quick_exit) {
            const char msg[] = "QUICK_EXIT_TLS_BUG\n";
            (void)im_write("quick_tls_bug.log", msg, sizeof(msg) - 1u, true, "qt");
        }
        if (armed) {
            if (g_flusher.alive) {
                lc_record_event("TLS_DTOR_BEFORE_STATIC");
            } else {
                lc_record_event("TLS_DTOR_AFTER_STATIC_BUG");
            }
        }
    }
};
static thread_local MainTlsGuard g_main_tls;

/* Selective __cxa_finalize(dso) test state. */
static int g_dso_order[8];
static int g_dso_count = 0;
static void dso_cb(void *arg) {
    int id = static_cast<int>(reinterpret_cast<intptr_t>(arg));
    if (g_dso_count < 8) g_dso_order[g_dso_count++] = id;
}

/* Nested cross-DSO selective finalization test state. */
static int g_cross_dso_a = 10;
static int g_cross_dso_b = 20;
static int g_cross_seq[8];
static int g_cross_n = 0;
static void cross_record(void *arg) {
    int id = static_cast<int>(reinterpret_cast<intptr_t>(arg));
    if (g_cross_n < 8) g_cross_seq[g_cross_n++] = id;
}
static void cross_finalize_b_cb(void *arg) {
    cross_record(arg);
    /* Synchronously finalize DSO B whose node the outer DSO A scan passed over. */
    __cxa_finalize(&g_cross_dso_b);
}

/* Competing drainers test state. */
static std::atomic<int> g_race_in_cb{0};
static std::atomic<int> g_race_t2_done{0};
static std::atomic<int> g_race_t2_finished_early{0};
static size_t g_race_wait_baseline = 0u;
static int g_race_seq[8];
static std::atomic<int> g_race_seq_n{0};
static int g_dso_race = 4;

static void race_nested_cb(void *arg) {
    int id = static_cast<int>(reinterpret_cast<intptr_t>(arg));
    int pos = g_race_seq_n.fetch_add(1, std::memory_order_acq_rel);
    if (pos < 8) g_race_seq[pos] = id;
}

static void race_first_cb(void *arg) {
    int id = static_cast<int>(reinterpret_cast<intptr_t>(arg));
    int pos = g_race_seq_n.fetch_add(1, std::memory_order_acq_rel);
    if (pos < 8) g_race_seq[pos] = id;
    g_race_in_cb.store(1, std::memory_order_release);
    /* Wait deterministically until Thread 2 actually enters the occupied-owner condvar wait
       inside __cxa_finalize(&g_dso_race), then verify Thread 2 has not completed early. */
    while (__im_atexit_drain_wait_count() <= g_race_wait_baseline) {
        std::this_thread::yield();
    }
    if (g_race_t2_done.load(std::memory_order_acquire) != 0) {
        g_race_t2_finished_early.store(1, std::memory_order_release);
    }
    /* Register a nested handler while Thread 2 is blocked waiting for drain ownership. */
    (void)__cxa_atexit(race_nested_cb, reinterpret_cast<void *>(302), &g_dso_race);
}

/* OOM registration resilience test state. */
static int g_oom_order[4];
static int g_oom_count = 0;
static void oom_cb_1(void) { if (g_oom_count < 4) g_oom_order[g_oom_count++] = 1; }
static void oom_cb_2(void) { if (g_oom_count < 4) g_oom_order[g_oom_count++] = 2; }
static void oom_cb_fail(void) { if (g_oom_count < 4) g_oom_order[g_oom_count++] = 99; }

/* Terminate test guard. */
struct ForbiddenFrameGuard {
    ~ForbiddenFrameGuard() {
        lc_record_event("FORBIDDEN_FRAME_DTOR");
        lc_flush_log(g_log_path);
    }
};
static void forbidden_atexit_cb(void) {
    lc_record_event("FORBIDDEN_ATEXIT");
    lc_flush_log(g_log_path);
}

extern "C" int im_main(void) {
    lc_record_event("IM_MAIN_START");
    {
        const char m[] = "IM_MAIN_RAN\n";
        (void)im_write("im_main_ran.log", m, sizeof(m) - 1u, true, "im");
    }

    /* 1. Verify MinGW PE64 .ctors ABI order:
       - Explicit priorities 101, 200_a, 200_b run before all default static constructors.
       - Priority 65535 in TU1 runs after TU2's defaults (50..99) and before TU1's defaults (0..49).
       - All 100 static constructors run in exact MinGW .ctors ABI order (TU2 50..99, then TU1 0..49).
       - .CRT$XCU initializer ran before im_main. */
    if (g_prio_count != 4 ||
        g_prios[0] != 101 || g_prio_ctor_counts[0] != 0 ||
        g_prios[1] != 2001 || g_prio_ctor_counts[1] != 0 ||
        g_prios[2] != 2002 || g_prio_ctor_counts[2] != 0 ||
        g_prios[3] != 65535 || g_prio_ctor_counts[3] != 50) {
        return 12;
    }
    if (g_ctor_count != 100 || g_xcu_count != 1) return 10;
    for (int i = 0; i < 50; ++i) {
        if (g_ctors[i] != 50 + i) return 11;
        if (g_ctors[50 + i] != i) return 11;
    }

    if (im_has_argument(L"--terminate")) {
        ForbiddenFrameGuard live_guard;
        (void)live_guard;
        if (std::atexit(forbidden_atexit_cb) != 0) return 40;
        lc_record_event("PRE_TERMINATE");
        lc_flush_log(g_log_path);
        std::terminate();
    }

    if (im_has_argument(L"--quick-exit")) {
        g_main_tls.armed_quick_exit = true;
        if (std::atexit(forbidden_atexit_cb) != 0) return 41;
        lc_record_event("PRE_QUICK_EXIT");
        lc_flush_log(g_log_path);
        std::_Exit(11);
    }

    /* 2. Selective __cxa_finalize(dso) across two DSO tokens + repeated call idempotence. */
    static int dso1 = 1, dso2 = 2;
    if (__cxa_atexit(dso_cb, reinterpret_cast<void *>(101), &dso1) != 0) return 20;
    if (__cxa_atexit(dso_cb, reinterpret_cast<void *>(201), &dso2) != 0) return 21;
    if (__cxa_atexit(dso_cb, reinterpret_cast<void *>(102), &dso1) != 0) return 22;
    if (__cxa_atexit(dso_cb, reinterpret_cast<void *>(202), &dso2) != 0) return 23;
    __cxa_finalize(&dso1);
    __cxa_finalize(&dso1); /* Repeated call must be a no-op. */
    if (g_dso_count != 2 || g_dso_order[0] != 102 || g_dso_order[1] != 101) return 24;
    __cxa_finalize(&dso2);
    if (g_dso_count != 4 || g_dso_order[2] != 202 || g_dso_order[3] != 201) return 25;

    /* 2a. Nested cross-DSO selective finalization: outer scan skips newer DSO B node,
       DSO A's callback synchronously finalizes and frees DSO B, outer scan must not UAF. */
    if (__cxa_atexit(cross_record, reinterpret_cast<void *>(401), &g_cross_dso_a) != 0) return 50;
    if (__cxa_atexit(cross_finalize_b_cb, reinterpret_cast<void *>(402), &g_cross_dso_a) != 0) return 51;
    if (__cxa_atexit(cross_record, reinterpret_cast<void *>(403), &g_cross_dso_b) != 0) return 52;
    __cxa_finalize(&g_cross_dso_a);
    if (g_cross_n != 3 || g_cross_seq[0] != 402 || g_cross_seq[1] != 403 || g_cross_seq[2] != 401) {
        return 53;
    }

    /* 2b. Competing __cxa_finalize drainers: Thread 2 must wait until Thread 1's drain finishes. */
    if (__cxa_atexit(race_nested_cb, reinterpret_cast<void *>(300), &g_dso_race) != 0) return 26;
    if (__cxa_atexit(race_first_cb, reinterpret_cast<void *>(301), &g_dso_race) != 0) return 27;
    g_race_wait_baseline = __im_atexit_drain_wait_count();
    {
        std::thread t2([]() {
            while (g_race_in_cb.load(std::memory_order_acquire) == 0) {
                std::this_thread::yield();
            }
            __cxa_finalize(&g_dso_race);
            g_race_t2_done.store(1, std::memory_order_release);
            /* Must not finish before all 3 handlers (301, nested 302, 300) ran. */
            if (g_race_seq_n.load(std::memory_order_acquire) != 3) {
                g_race_t2_finished_early.store(1, std::memory_order_release);
            }
        });
        __cxa_finalize(&g_dso_race);
        t2.join();
    }
    if (__im_atexit_drain_wait_count() <= g_race_wait_baseline ||
        g_race_t2_finished_early.load() != 0 || g_race_seq_n.load() != 3 ||
        g_race_seq[0] != 301 || g_race_seq[1] != 302 || g_race_seq[2] != 300) {
        return 28;
    }

    /* 3. OOM failure on registration returns non-zero and leaves prior/subsequent registrations intact. */
    static int dso_oom = 3;
    if (__cxa_atexit([](void *) { oom_cb_1(); }, nullptr, &dso_oom) != 0) return 30;
    g_fail_next_alloc.store(1, std::memory_order_release);
    if (std::atexit(oom_cb_fail) == 0) return 31;
    if (__cxa_atexit([](void *) { oom_cb_2(); }, nullptr, &dso_oom) != 0) return 32;
    __cxa_finalize(&dso_oom);
    if (g_oom_count != 2 || g_oom_order[0] != 2 || g_oom_order[1] != 1) return 33;

    /* 4. Arm main-thread TLS destructor + register 64 atexit/__cxa_atexit handlers across TU1 and TU2. */
    g_main_tls.armed = true;
    lc_tu1_register_atexit_batch();
    lc_tu2_register_atexit_batch();
    lc_record_event("IM_MAIN_END");

    if (im_has_argument(L"--std-exit")) {
        std::exit(9);
    }
    return 7;
}
