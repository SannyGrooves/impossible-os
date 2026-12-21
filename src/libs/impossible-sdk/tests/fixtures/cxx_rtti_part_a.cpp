/* First static part (cxx_rtti_part_a) calling into cxx_rtti_part_b for cross-part RTTI and unwinding (D09 T01 §6). */
#include "cxx_rtti.h"
#include <cstring>

CxxRttiDerivedA::~CxxRttiDerivedA() = default;
int CxxRttiDerivedA::kind() const { return 1; }

__attribute__((noinline)) static void cxx_part_a_frame2(CxxDtorTrace *trace, int code) {
    CxxFrameGuard g2(trace, 2);
    asm volatile("" : "+r"(trace), "+r"(code) :: "memory");
    cxx_part_b_frame3_throw(trace, code);
}

__attribute__((noinline)) void cxx_part_a_frame1(CxxDtorTrace *trace, int code) {
    CxxFrameGuard g1(trace, 1);
    asm volatile("" : "+r"(trace), "+r"(code) :: "memory");
    cxx_part_a_frame2(trace, code);
}

uintptr_t cxx_part_a_frame1_addr() {
    return reinterpret_cast<uintptr_t>(&cxx_part_a_frame1);
}

uintptr_t cxx_part_a_frame2_addr() {
    return reinterpret_cast<uintptr_t>(&cxx_part_a_frame2);
}

int cxx_part_a_run_throw_probe() {
    CxxDtorTrace trace = {{0}, 0};
    int caught_code = 0;
    int caught_origin = 0;
    try {
        cxx_part_a_frame1(&trace, 42);
        return 10;
    } catch (const CxxPartError &err) {
        caught_code = err.code;
        caught_origin = err.origin;
    }
    if (caught_code != 42 || caught_origin != 3) return 11;
    if (trace.count != 3) return 12;
    if (trace.ids[0] != 3 || trace.ids[1] != 2 || trace.ids[2] != 1) return 13;
    return 0;
}

int cxx_part_a_run_rtti_checks() {
    CxxRttiBase *from_b = cxx_part_b_make_derived_b();
    if (!from_b || from_b->kind() != 2) return 30;
    if (typeid(*from_b) != typeid(CxxRttiDerivedB)) return 31;
    if (typeid(*from_b) != cxx_part_b_typeid_of_b()) return 32;
    if (typeid(*from_b) == typeid(CxxRttiDerivedA)) return 33;
    if (!typeid(*from_b).name() || std::strlen(typeid(*from_b).name()) == 0) return 34;

    CxxRttiDerivedB *down_b = dynamic_cast<CxxRttiDerivedB *>(from_b);
    if (!down_b || down_b->mixin_tag() != 202) return 35;
    CxxRttiMixin *cross = dynamic_cast<CxxRttiMixin *>(from_b);
    if (!cross || cross->mixin_tag() != 202) return 36;
    CxxRttiDerivedA *wrong = dynamic_cast<CxxRttiDerivedA *>(from_b);
    if (wrong != nullptr) return 37;
    bool caught_bad_cast = false;
    try {
        CxxRttiDerivedA &bad_ref = dynamic_cast<CxxRttiDerivedA &>(*from_b);
        (void)bad_ref;
    } catch (const std::bad_cast &) {
        caught_bad_cast = true;
    }
    cxx_part_b_destroy(from_b);
    if (!caught_bad_cast) return 38;
    return 0;
}
