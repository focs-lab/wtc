// A byte pointer this function makes by a reinterpretation, through a
// conditional expression (cir.select), then moves in its own slot
// (t = t + 4): what its slot holds is what its stores put there, and the
// select's either value is followed, so the stride collapses S rather
// than walking it; a typed step from the pointer (T::p, 12 bytes on, which
// is s.p when c holds) then reaches s.p, and sink holds x. Before, an
// operation the check did not handle (the select) counted as a pointer
// that came in, the stride walked S, and s.p was taken to hold nothing.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
// CHECK: points-to: @sink -> {{.*}}@x
int x;
int *sink;
struct S { long a[2]; int *p; long b[4]; };
struct __attribute__((packed)) T { char pad[12]; int *p; };
S s;
__attribute__((noinline)) void f(bool c) {
    char *t = c ? reinterpret_cast<char *>(&s) : reinterpret_cast<char *>(&s.b);
    t = t + 4;                                   // s + 4 when c
    reinterpret_cast<T *>(t)->p = &x;            // s + 16: s.p
}
int main(int argc, char **) {
    f(argc > 0);
    sink = s.p;
    return 0;
}
