/* Second static part (cxx_rtti_part_b) for cross-part RTTI, unwinding, and opaque alignment checks (D09 T01 §6). */
#include "cxx_rtti.h"

CxxRttiBase::~CxxRttiBase() = default;
CxxRttiMixin::~CxxRttiMixin() = default;

CxxRttiDerivedB::~CxxRttiDerivedB() = default;
int CxxRttiDerivedB::kind() const { return 2; }
int CxxRttiDerivedB::mixin_tag() const { return 202; }

CxxRttiBase *cxx_part_b_make_derived_b() {
    return new CxxRttiDerivedB();
}

void cxx_part_b_destroy(CxxRttiBase *obj) {
    delete obj;
}

const std::type_info &cxx_part_b_typeid_of_b() {
    return typeid(CxxRttiDerivedB);
}

__attribute__((noinline)) void cxx_part_b_frame3_throw(CxxDtorTrace *trace, int code) {
    CxxFrameGuard g3(trace, 3);
    asm volatile("" : "+r"(trace), "+r"(code) :: "memory");
    throw CxxPartError(code, 3);
}

uintptr_t cxx_part_b_frame3_addr() {
    return reinterpret_cast<uintptr_t>(&cxx_part_b_frame3_throw);
}

__attribute__((noinline)) bool cxx_part_b_is_aligned(const void *p, size_t align) {
    uintptr_t addr = reinterpret_cast<uintptr_t>(p);
    asm volatile("" : "+r"(addr) :: "memory");
    return align != 0u && (addr & (align - 1u)) == 0u;
}
