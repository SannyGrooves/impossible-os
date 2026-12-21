#include <impossible/base.h>

#include <atomic>
#include <charconv>
#include <stdexcept>
#include <string>
#include <thread>

import impossible.sample;

namespace {

bool g_static_ctor_ran = false;
bool g_dtor_ran_before_catch = false;
thread_local int g_tls_value = 0;

struct StaticLifecycleGuard {
    StaticLifecycleGuard() {
        g_static_ctor_ran = true;
    }
    ~StaticLifecycleGuard() {
        (void)im_print("STATIC_DTOR_AFTER_MAIN\n");
    }
};

StaticLifecycleGuard g_static_guard;

struct LiveFrameGuard {
    ~LiveFrameGuard() {
        g_dtor_ran_before_catch = true;
        (void)im_print("DTOR_BEFORE_CATCH\n");
    }
};

[[gnu::noinline]] void inner_throw(int code) {
    throw std::runtime_error(std::to_string(code));
}

[[gnu::noinline]] void middle_frame(int code) {
    LiveFrameGuard guard;
    (void)guard;
    inner_throw(code);
}

std::string int_to_str(int v) {
    char buf[32];
    auto res = std::to_chars(buf, buf + sizeof(buf), v);
    if (res.ec != std::errc{}) return "?";
    return std::string(buf, res.ptr);
}

} // namespace

extern "C" int im_main(void) {
    if (!g_static_ctor_ran) return 1;
    (void)im_print("STATIC_CTOR_BEFORE_MAIN\n");

    int mod_val = sample_module_value(7);
    if (mod_val != 49) return 2;
    std::string mod_line = "MODULE:" + int_to_str(mod_val) + "\n";
    (void)im_print(mod_line.c_str());

    bool caught = false;
    try {
        middle_frame(mod_val);
    } catch (const std::runtime_error &e) {
        if (!g_dtor_ran_before_catch) return 3;
        if (std::string(e.what()) != "49") return 4;
        caught = true;
        (void)im_print("CATCH_AFTER_DTOR\n");
    }
    if (!caught) return 5;

    std::atomic<int> ready{0};
    std::atomic<int> go{0};
    int seen_t1 = 0;
    int seen_t2 = 0;
    std::thread t1([&]() {
        g_tls_value = 101;
        ready.fetch_add(1, std::memory_order_acq_rel);
        while (go.load(std::memory_order_acquire) == 0) std::this_thread::yield();
        seen_t1 = g_tls_value;
    });
    std::thread t2([&]() {
        g_tls_value = 202;
        ready.fetch_add(1, std::memory_order_acq_rel);
        while (go.load(std::memory_order_acquire) == 0) std::this_thread::yield();
        seen_t2 = g_tls_value;
    });
    while (ready.load(std::memory_order_acquire) < 2) std::this_thread::yield();
    go.store(1, std::memory_order_release);
    t1.join();
    t2.join();
    if (seen_t1 != 101 || seen_t2 != 202 || g_tls_value != 0) return 6;
    std::string tls_line = "TLS:t1=" + int_to_str(seen_t1) + ",t2=" + int_to_str(seen_t2) + "\n";
    (void)im_print(tls_line.c_str());

    (void)im_print("IM_MAIN_DONE\n");
    return 0;
}
