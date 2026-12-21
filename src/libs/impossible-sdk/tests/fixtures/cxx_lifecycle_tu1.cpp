/* First translation unit (linked before tu2): explicit priorities (101, 200), 50 static constructors (0..49), .CRT$XCU, and 32 atexit handlers (D09 T01 §7). */
#include "cxx_lifecycle.h"

namespace {

__attribute__((constructor(101))) static void tu1_prio_101(void) {
    lc_record_prio(101);
}

__attribute__((constructor(200))) static void tu1_prio_200_a(void) {
    lc_record_prio(2001);
}

__attribute__((constructor(200))) static void tu1_prio_200_b(void) {
    lc_record_prio(2002);
}

__attribute__((constructor(65535))) static void tu1_prio_65535(void) {
    lc_record_prio(65535);
}

template <int N>
struct Tu1StaticObj {
    Tu1StaticObj() { lc_record_ctor(N); }
};

#define TU1_OBJ(n) static Tu1StaticObj<n> g_tu1_obj_##n
#define TU1_10(b) TU1_OBJ(b##0); TU1_OBJ(b##1); TU1_OBJ(b##2); TU1_OBJ(b##3); TU1_OBJ(b##4); \
                  TU1_OBJ(b##5); TU1_OBJ(b##6); TU1_OBJ(b##7); TU1_OBJ(b##8); TU1_OBJ(b##9)

TU1_OBJ(0); TU1_OBJ(1); TU1_OBJ(2); TU1_OBJ(3); TU1_OBJ(4);
TU1_OBJ(5); TU1_OBJ(6); TU1_OBJ(7); TU1_OBJ(8); TU1_OBJ(9);
TU1_10(1);
TU1_10(2);
TU1_10(3);
TU1_10(4);

static void tu1_xcu_init(void) {
    lc_record_xcu();
}

__attribute__((used, section(".CRT$XCU")))
static void (*g_tu1_xcu_entry)(void) = tu1_xcu_init;

static void tu1_nested_handler(void) {
    lc_record_atexit_id(999);
}

static void tu1_cxa_handler(void *arg) {
    int id = static_cast<int>(reinterpret_cast<intptr_t>(arg));
    lc_record_atexit_id(id);
    if (id == 31) {
        (void)std::atexit(tu1_nested_handler);
    }
}

static void tu1_plain_0(void) { lc_record_atexit_id(0); }
static void tu1_plain_1(void) { lc_record_atexit_id(1); }

} // namespace

void lc_tu1_register_atexit_batch(void) {
    (void)std::atexit(tu1_plain_0);
    (void)std::atexit(tu1_plain_1);
    for (int i = 2; i < 32; ++i) {
        (void)__cxa_atexit(tu1_cxa_handler, reinterpret_cast<void *>(static_cast<intptr_t>(i)), nullptr);
    }
}
