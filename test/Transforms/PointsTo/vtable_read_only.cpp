// Nothing is written into the C++ ABI's data only declared here, nor into
// a constant defined here, a vtable or a string literal (Solver::readOnly;
// docs/lifting.md, "The C++ ABI's data holds no object of the program's",
// "The program is free of undefined behaviour"). A store through a pointer that
// may point into C's vtable adds nothing to it: pc->m(&w) reaches C::m
// alone, not the function stored. One through a pointer that may point
// into std::exception's vtable, declared here, adds nothing to it either:
// what readSlot reads there is the library's; nor one through a pointer
// that may point to a string literal. Before, the stores put evil into C's
// vtable, and &v into what the library's tables and the literal hold.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
#include <exception>
int w, v;
int *gm, *gevil;
void *gq, *gl, *cell;
const char *const lit = "a literal, eight bytes or more";
struct C {
    virtual void m(int *p) { gm = p; }
};
void evil(C *, int *p) { gevil = p; }
__attribute__((noinline)) void scribble(C *c, bool into) {
    void **p = into ? *reinterpret_cast<void **const *>(c) : &cell;
    *p = reinterpret_cast<void *>(&evil);
}
__attribute__((noinline)) void scribbleLibrary(std::exception *e, bool into) {
    void **p = into ? *reinterpret_cast<void **const *>(e) : &cell;
    *p = &v;
}
__attribute__((noinline)) void readSlot(std::exception *e) { gq = **reinterpret_cast<void **const *>(e); }
__attribute__((noinline)) void scribbleLiteral(bool into) {
    void **p = into ? reinterpret_cast<void **>(const_cast<char *>(lit)) : &cell;
    *p = &w;
    gl = *reinterpret_cast<void *const *>(lit);
}
int main(int argc, char **) {
    C c;
    C *pc = &c;
    scribble(pc, argc > 5);
    pc->m(&w);
    std::exception e;
    scribbleLibrary(&e, argc > 5);
    readSlot(&e);
    scribbleLiteral(argc > 5);
    return 0;
}

// CHECK-DAG: points-to: @gm -> {@w}{{$}}
// CHECK-DAG: points-to: @gq -> {abi}{{$}}
// CHECK-DAG: points-to: @cell -> {&_Z4evilP1CPi, @v, @w}{{$}}
// CHECK-NOT: points-to: @gevil ->
// CHECK-NOT: points-to: @gl ->
