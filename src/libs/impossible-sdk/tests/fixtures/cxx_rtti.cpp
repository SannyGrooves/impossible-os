/* Executable entry point linking two static parts (cxx_rtti_part_a, cxx_rtti_part_b) + ImpossibleCxx (D09 T01 §6). */
#include <impossible/base.h>
#include "unwind_abi.h"
#include "cxx_rtti.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>

extern "C" const uint8_t __ImageBase[];
extern "C" void *__real_im_alloc(size_t bytes);
extern "C" void __real_im_free(void *ptr);

static std::atomic<int64_t> g_live_allocs{0};
static std::atomic<int64_t> g_alloc_calls{0};

extern "C" void *__wrap_im_alloc(size_t bytes) {
    void *p = __real_im_alloc(bytes);
    if (p) {
        g_alloc_calls.fetch_add(1, std::memory_order_relaxed);
        g_live_allocs.fetch_add(1, std::memory_order_relaxed);
    }
    return p;
}

extern "C" void __wrap_im_free(void *ptr) {
    if (ptr) {
        g_live_allocs.fetch_sub(1, std::memory_order_relaxed);
    }
    __real_im_free(ptr);
}

/* Emulated TLS isolation, LIFO destruction, notify_all_at_thread_exit ordering, and 1,000-thread leak test. */
static thread_local int g_tls_scalar = 7;

struct alignas(64) OverAlignedTls {
    uint64_t words[8];
};
static thread_local OverAlignedTls g_tls_aligned = {{1, 2, 3, 4, 5, 6, 7, 8}};

constexpr int kTotalThreads = 1000;
static std::atomic<int> g_worker_dtor_seen[kTotalThreads];
static std::atomic<int> g_dtor_mismatch{0};

struct NonTrivialTls {
    int expected_id;
    int current_id;
    NonTrivialTls() : expected_id(0), current_id(0) {}
    void set(int id) {
        expected_id = id;
        current_id = id;
    }
    ~NonTrivialTls() {
        if (current_id != expected_id || expected_id < 1 || expected_id > kTotalThreads) {
            g_dtor_mismatch.fetch_add(1, std::memory_order_relaxed);
        } else {
            g_worker_dtor_seen[expected_id - 1].fetch_add(1, std::memory_order_relaxed);
        }
    }
};
static thread_local NonTrivialTls g_tls_obj;

/* Dedicated LIFO two-object destructor + live-TLS-read check. */
static int g_lifo_order[4] = {0, 0, 0, 0};
static int g_lifo_count = 0;
static int g_lifo_live_read = 0;

struct LifoFirst {
    int tag;
    explicit LifoFirst(int t) : tag(t) {}
    ~LifoFirst() {
        if (g_lifo_count < 4) g_lifo_order[g_lifo_count++] = 1;
        tag = -1;
    }
};
struct LifoSecond {
    LifoFirst *first;
    explicit LifoSecond(LifoFirst *f) : first(f) {}
    ~LifoSecond() {
        /* Must run BEFORE LifoFirst::~LifoFirst() and observe live TLS state (tag == 55). */
        g_lifo_live_read = first->tag;
        if (g_lifo_count < 4) g_lifo_order[g_lifo_count++] = 2;
    }
};

/* Dedicated std::notify_all_at_thread_exit ordering check (C++ [thread.condition.nonmember]). */
static std::atomic<int> g_exit_published{0};

struct ExitPublisher {
    int value;
    explicit ExitPublisher(int v) : value(v) {}
    ~ExitPublisher() {
        g_exit_published.store(value, std::memory_order_release);
    }
};

extern "C" int im_main(void) {
    if (im_has_argument(L"--throw-only")) {
        int rc = cxx_part_a_run_throw_probe();
        if (rc == 0) im_print("cxx_rtti_throw: OK\n");
        return rc;
    }

    /* 1. Validate PE64 .pdata/.xdata unwind tables and verify distinct intervals + exact .pdata RVAs for all 3 frames. */
    size_t pdata_count = 0;
    uint32_t pdata_rva = 0, pdata_size = 0;
    if (!im_cxx_unwind_table_info(&pdata_count, &pdata_rva, &pdata_size) || pdata_count < 10u) {
        return 20;
    }
    uintptr_t base_addr = reinterpret_cast<uintptr_t>(__ImageBase);
    auto rd32 = [](const uint8_t *p) -> uint32_t {
        return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8)
             | (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
    };
    uintptr_t addrs[3] = {cxx_part_a_frame1_addr(), cxx_part_a_frame2_addr(), cxx_part_b_frame3_addr()};
    uint32_t b[3] = {0, 0, 0}, e[3] = {0, 0, 0}, u[3] = {0, 0, 0};
    const uint8_t *pdata_tbl = __ImageBase + pdata_rva;
    for (int i = 0; i < 3; ++i) {
        if (!im_cxx_unwind_lookup(addrs[i], &b[i], &e[i], &u[i])) return 21 + i;
        uint32_t pc_rva = static_cast<uint32_t>(addrs[i] - base_addr);
        if (pc_rva < b[i] || pc_rva >= e[i] || u[i] == 0u) return 24 + i;
        /* Cross-check returned (b[i], e[i], u[i]) directly against the raw .pdata entry. */
        bool matched_pdata = false;
        for (size_t k = 0; k < pdata_count; ++k) {
            const uint8_t *row = pdata_tbl + k * 12u;
            uint32_t rb = rd32(row), re = rd32(row + 4u), ru = rd32(row + 8u);
            if (pc_rva >= rb && pc_rva < re) {
                matched_pdata = (rb == b[i] && re == e[i] && ru == u[i]);
                break;
            }
        }
        if (!matched_pdata) return 28 + i;
    }
    if (b[0] == b[1] || b[0] == b[2] || b[1] == b[2]) return 27;

    /* 2. Three-frame out-of-line exception unwinding across two static parts. */
    int throw_rc = cxx_part_a_run_throw_probe();
    if (throw_rc != 0) return throw_rc;

    /* 3. Cross-part dynamic_cast and typeid. */
    int rtti_rc = cxx_part_a_run_rtti_checks();
    if (rtti_rc != 0) return rtti_rc;

    /* 4. Multi-thread emulated TLS isolation + opaque runtime 64-byte alignment check. */
    g_tls_scalar = 100;
    if (!cxx_part_b_is_aligned(&g_tls_aligned, 64u)) return 40;
    std::atomic<int> iso_fail{0};
    auto iso_worker = [&](int id) {
        if (g_tls_scalar != 7) iso_fail.fetch_add(1, std::memory_order_relaxed);
        g_tls_scalar = 200 + id;
        std::this_thread::yield();
        if (g_tls_scalar != 200 + id) iso_fail.fetch_add(1, std::memory_order_relaxed);
    };
    {
        std::thread t1(iso_worker, 1);
        std::thread t2(iso_worker, 2);
        t1.join();
        t2.join();
    }
    if (iso_fail.load() != 0 || g_tls_scalar != 100) return 41;

    /* 5. LIFO two-object TLS destructor order and live-TLS read during teardown. */
    {
        std::thread lifo_t([]() {
            thread_local LifoFirst first(55);
            thread_local LifoSecond second(&first);
            (void)second;
        });
        lifo_t.join();
    }
    if (g_lifo_count != 2 || g_lifo_order[0] != 2 || g_lifo_order[1] != 1 || g_lifo_live_read != 55) {
        return 42;
    }

    /* 6. C++ [thread.condition.nonmember]: thread_local destructors must finish BEFORE
       std::notify_all_at_thread_exit unlocks the waiter's mutex (checked BEFORE join()). */
    {
        std::mutex exit_mu;
        std::condition_variable exit_cv;
        bool exit_notified = false;
        std::unique_lock<std::mutex> main_lk(exit_mu);
        std::thread exit_t([&]() {
            std::unique_lock<std::mutex> lk(exit_mu);
            thread_local ExitPublisher pub(777);
            (void)pub;
            exit_notified = true;
            std::notify_all_at_thread_exit(exit_cv, std::move(lk));
        });
        exit_cv.wait(main_lk, [&]() { return exit_notified; });
        /* Observe published value immediately upon waking, strictly before exit_t.join()! */
        int observed_before_join = g_exit_published.load(std::memory_order_acquire);
        main_lk.unlock();
        exit_t.join();
        if (observed_before_join != 777) return 43;
    }

    /* 7. 1,000-thread emulated TLS cleanup + per-worker destructor verification + zero im_alloc growth. */
    constexpr int kBatch = 4;
    const int64_t base_live = g_live_allocs.load(std::memory_order_seq_cst);
    const int64_t base_calls = g_alloc_calls.load(std::memory_order_seq_cst);
    std::atomic<int> align_fail{0};
    for (int batch_start = 0; batch_start < kTotalThreads; batch_start += kBatch) {
        std::thread batch[kBatch];
        for (int k = 0; k < kBatch; ++k) {
            int tid = batch_start + k + 1;
            batch[k] = std::thread([&, tid]() {
                if (!cxx_part_b_is_aligned(&g_tls_aligned, 64u)) {
                    align_fail.fetch_add(1, std::memory_order_relaxed);
                }
                g_tls_aligned.words[0] = static_cast<uint64_t>(tid);
                g_tls_scalar = tid;
                g_tls_obj.set(tid);
                if (g_tls_scalar != tid || g_tls_aligned.words[0] != static_cast<uint64_t>(tid)) {
                    align_fail.fetch_add(1, std::memory_order_relaxed);
                }
            });
        }
        for (int k = 0; k < kBatch; ++k) {
            batch[k].join();
        }
    }
    const int64_t after_live = g_live_allocs.load(std::memory_order_seq_cst);
    const int64_t after_calls = g_alloc_calls.load(std::memory_order_seq_cst);
    if (align_fail.load() != 0) return 50;
    if (g_dtor_mismatch.load() != 0) return 51;
    for (int i = 0; i < kTotalThreads; ++i) {
        if (g_worker_dtor_seen[i].load(std::memory_order_relaxed) != 1) return 52;
    }
    if (after_calls - base_calls < kTotalThreads * 2) return 53;
    if (after_live != base_live) return 54;

    im_print("cxx_rtti: OK\n");
    return 0;
}
