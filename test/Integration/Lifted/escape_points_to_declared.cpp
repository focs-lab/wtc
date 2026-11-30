// The queue's address handed to a function only declared here.
//
// RUN: %clangxx -std=c++17 -O2 -c %S/Inputs/escape_points_to_declared_b.cpp -o %t.b.o
// RUN: %wtc_cc --lift -O1 %s %t.b.o -o %t.exe 2>&1 | FileCheck %s --check-prefix=WHY
// RUN: %t.exe | FileCheck %s --match-full-lines
//
// CHECK: pending 3
// CHECK: sum 3
// WHY: locked queue q_ in LQ<int> not lifted: (f) an object of LQ<int> may be reached by code the pass does not see: main hands a value that may point to it to keep_pending(void*), which has no body here (cir.call in main, escape_points_to_declared.cpp:{{[0-9]+}}); the object: main.q

#include "Inputs/other_unit.h"
#include <cstddef>
#include <cstdio>
std::size_t keep_pending(void *q);
int main() {
    LQ<int> q;
    for (int i = 0; i < 3; ++i) q.push(i);
    std::printf("pending %zu\n", keep_pending(&q));
    int v, s = 0;
    for (int i = 0; i < 3; ++i) { q.pop(v); s += v; }
    std::printf("sum %d\n", s);
}
