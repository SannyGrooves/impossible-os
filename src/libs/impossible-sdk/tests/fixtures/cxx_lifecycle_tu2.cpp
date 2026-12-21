/* Second translation unit (linked after tu1): 50 static constructors (50..99) and 32 atexit handlers (D09 T01 §7). */
#include "cxx_lifecycle.h"

namespace {

template <int N>
struct Tu2StaticObj {
    Tu2StaticObj() { lc_record_ctor(N); }
};

#define TU2_OBJ(n) static Tu2StaticObj<n> g_tu2_obj_##n
#define TU2_10(b) TU2_OBJ(b##0); TU2_OBJ(b##1); TU2_OBJ(b##2); TU2_OBJ(b##3); TU2_OBJ(b##4); \
                  TU2_OBJ(b##5); TU2_OBJ(b##6); TU2_OBJ(b##7); TU2_OBJ(b##8); TU2_OBJ(b##9)

TU2_10(5);
TU2_10(6);
TU2_10(7);
TU2_10(8);
TU2_10(9);

static void tu2_cxa_handler(void *arg) {
    int id = static_cast<int>(reinterpret_cast<intptr_t>(arg));
    lc_record_atexit_id(id);
}

} // namespace

void lc_tu2_register_atexit_batch(void) {
    for (int i = 32; i < 64; ++i) {
        (void)__cxa_atexit(tu2_cxa_handler, reinterpret_cast<void *>(static_cast<intptr_t>(i)), nullptr);
    }
}
