// A finding of the review of 30 Nov 2026: a class at a nonzero offset of a
// union's member. The union is one location, and the type filter asked
// only whether the class may begin at its first byte, so the member call
// dropped it and the class lifted while the other file read it.
//
// RUN: %clangxx -std=c++17 -O2 -c %S/Inputs/escape_peek_b.cpp -o %t.b.o
// RUN: %wtc_cc --lift -O1 %s %t.b.o -o %t.exe 2>&1 | FileCheck %s --check-prefix=WHY
// RUN: %t.exe | FileCheck %s
//
// CHECK: b sees 3
// CHECK: sum 3
// WHY: locked queue q_ in LQ<int> not lifted: (f) an object of LQ<int> may be reached by code the pass does not see: Keeper::leak hands a value that may point to it to their_peek
#include "Inputs/other_unit.h"
#include <cstdio>
extern "C" void their_peek(void *q);  // Inputs/escape_peek_b.cpp: reads the queue as written
struct Keeper {
    LQ<int> *qp;
    void leak() { their_peek(qp); }
};
union U {
    struct {
        long tag;
        Keeper k;
    } s;
    long raw;
};
int main() {
    LQ<int> q;
    for (int i = 0; i < 3; ++i) q.push(i);
    U u;
    u.s.tag = 1;
    u.s.k.qp = &q;
    u.s.k.leak();
    int v, s = 0;
    for (int i = 0; i < 3; ++i) { q.pop(v); s += v; }
    std::printf("sum %d\n", s);
}
