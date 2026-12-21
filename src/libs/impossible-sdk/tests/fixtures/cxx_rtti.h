#pragma once
/* Shared two-static-part RTTI, exception, unwind, and TLS fixture declarations (D09 T01 §6). */
#include <cstddef>
#include <cstdint>
#include <typeinfo>

struct CxxRttiBase {
    virtual ~CxxRttiBase();
    virtual int kind() const = 0;
};

struct CxxRttiMixin {
    virtual ~CxxRttiMixin();
    virtual int mixin_tag() const = 0;
};

struct CxxRttiDerivedA : CxxRttiBase {
    ~CxxRttiDerivedA() override;
    int kind() const override;
};

struct CxxRttiDerivedB : CxxRttiBase, CxxRttiMixin {
    ~CxxRttiDerivedB() override;
    int kind() const override;
    int mixin_tag() const override;
};

struct CxxPartError {
    int code;
    int origin;
    explicit CxxPartError(int c, int o) : code(c), origin(o) {}
};

struct CxxDtorTrace {
    int ids[8];
    int count;
    void record(int id) {
        if (count < 8) ids[count++] = id;
    }
};

struct CxxFrameGuard {
    CxxDtorTrace *trace;
    int id;
    CxxFrameGuard(CxxDtorTrace *t, int i) : trace(t), id(i) {}
    ~CxxFrameGuard() { trace->record(id); }
};

/* Implemented in cxx_rtti_part.cpp (static library cxx_rtti_part_b). */
CxxRttiBase *cxx_part_b_make_derived_b();
void cxx_part_b_destroy(CxxRttiBase *obj);
const std::type_info &cxx_part_b_typeid_of_b();
__attribute__((noinline)) void cxx_part_b_frame3_throw(CxxDtorTrace *trace, int code);
uintptr_t cxx_part_b_frame3_addr();
__attribute__((noinline)) bool cxx_part_b_is_aligned(const void *p, size_t align);

/* Implemented in cxx_rtti_part_a.cpp (static library cxx_rtti_part_a). */
__attribute__((noinline)) void cxx_part_a_frame1(CxxDtorTrace *trace, int code);
uintptr_t cxx_part_a_frame1_addr();
uintptr_t cxx_part_a_frame2_addr();
int cxx_part_a_run_throw_probe();
int cxx_part_a_run_rtti_checks();
