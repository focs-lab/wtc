// A finding of the review of 30 Nov 2026: a base whose tail padding the
// derived class reuses. CIR lays D out with the record "B.base", which the
// type filter took for another class than B, so the member call through a
// B * to the D dropped it, the queue's pointer never reached their_peek,
// and the class lifted while the other file read it as written.
//
// RUN: %clangxx -std=c++17 -O2 -c %S/Inputs/escape_peek_b.cpp -o %t.b.o
// RUN: %wtc_cc --lift -O1 %s %t.b.o -o %t.exe 2>&1 | FileCheck %s --check-prefix=WHY
// RUN: %t.exe | FileCheck %s
//
// CHECK: b sees 3
// CHECK: sum 3
// WHY: locked queue q_ in LQ<int> not lifted: (f) an object of LQ<int> may be reached by code the pass does not see: B::leak hands a value that may point to it to their_peek
#include "Inputs/other_unit.h"
#include <cstdio>
extern "C" void their_peek(void *q);  // Inputs/escape_peek_b.cpp: reads the queue as written
struct B {
    LQ<int> *qp;
    void leak() { their_peek(qp); }
protected:
    char c;  // not an aggregate: not POD for layout, tail padding reused
};
struct D : B {
    char d;
};
int main() {
    LQ<int> q;
    for (int i = 0; i < 3; ++i) q.push(i);
    D d;
    d.qp = &q;
    d.leak();
    int v, s = 0;
    for (int i = 0; i < 3; ++i) { q.pop(v); s += v; }
    std::printf("sum %d\n", s);
}
