// A finding of the re-check of 30 Nov 2026: two files each define a class
// B of an anonymous namespace, of other layouts. wtc-link keeps the other
// file's apart as "(anonymous namespace)::B.u1", but the layout record of
// its base subobject stays "(anonymous namespace)::B.base", and the type
// filter took the two for other classes: the member call through a B * to
// the D dropped it, the queue's pointer never reached their_peek, and the
// class lifted while the other file read it as written. With BASE_TOO this
// file has a "B.base" too, and the other file's is "B.base.u1".
//
// RUN: %clangxx -std=c++17 -O2 -c %S/Inputs/escape_peek_b.cpp -o %t.c.o
// RUN: %wtc_cc --lift -O0 %s %S/Inputs/escape_filter_link_renamed_b.cpp %t.c.o -o %t.exe 2>&1 | FileCheck %s --check-prefix=WHY
// RUN: %t.exe | FileCheck %s
// RUN: %wtc_cc --lift -O0 -DBASE_TOO %s %S/Inputs/escape_filter_link_renamed_b.cpp %t.c.o -o %t2.exe 2>&1 | FileCheck %s --check-prefix=WHY
// RUN: %t2.exe | FileCheck %s
//
// CHECK: b sees 3
// CHECK: sum 3
// WHY: locked queue q_ in LQ<int> not lifted: (f) an object of LQ<int> may be reached by code the pass does not see: (anonymous namespace)::B::leak hands a value that may point to it to their_peek
#include "Inputs/other_unit.h"
#include <cstdio>
namespace {
#ifdef BASE_TOO
struct B {
    int x;
protected:
    char c;  // not an aggregate: E reuses the tail padding, "B.base"
};
struct E : B {
    char e;
};
#else
struct B {
    int x, y;
};
#endif
}  // namespace
void use(LQ<int> *q);  // Inputs/escape_filter_link_renamed_b.cpp
int main() {
    LQ<int> q;
    for (int i = 0; i < 3; ++i) q.push(i);
#ifdef BASE_TOO
    E b;
    (void)b;
#else
    B b{1, 2};
    (void)b;
#endif
    use(&q);
    int v, s = 0;
    for (int i = 0; i < 3; ++i) { q.pop(v); s += v; }
    std::printf("sum %d\n", s);
}
