// A callee is handed a pointer to a cell that holds the queue's address,
// and copies what the cell holds into a global another file reads:
// publish(void **c) { g = *c; }. Written in the module, the sets follow
// the load and the store. With DECLARED, publish is only declared here
// (Inputs/escape_publish_cell_b.cpp defines it): code the pass does not
// see is handed the cell, and so may read and hand on whatever the cell
// holds. A model that took the callee to keep nothing because it keeps
// no pointer it is handed would miss both. The queue is the outside's.
//
// RUN: %clangxx -std=c++17 -O2 -c %S/Inputs/escape_global_reader_b.cpp -o %t.b.o
// RUN: %clangxx -std=c++17 -O2 -c %S/Inputs/escape_publish_cell_b.cpp -o %t.p.o
// RUN: %wtc_cc --lift -O1 %s %t.b.o -o %t.exe 2>&1 | FileCheck %s --check-prefix=WHY
// RUN: %t.exe | FileCheck %s
// RUN: %wtc_cc --lift -O1 -DDECLARED %s %t.b.o %t.p.o -o %t.d.exe 2>&1 | FileCheck %s --check-prefix=DECLARED
// RUN: %t.d.exe | FileCheck %s
//
// CHECK: b sees 3
// CHECK: sum 3
// WHY: locked queue q_ in LQ<int> not lifted: (f) an object of LQ<int> may be reached by code the pass does not see: the global g, which a file linked with this one names, may hold it; the object: main.q
// DECLARED: locked queue q_ in LQ<int> not lifted: (f) an object of LQ<int> may be reached by code the pass does not see: main hands a value that may point to it to publish(void**), which has no body here
#include "Inputs/other_unit.h"
#include <cstdio>
#include <cstdlib>
void *g;  // Inputs/escape_global_reader_b.cpp reads what it points to
void their_read();
#ifdef DECLARED
void publish(void **c);
#else
__attribute__((noinline)) void publish(void **c) { g = *c; }
#endif
int main() {
    LQ<int> q;
    for (int i = 0; i < 3; ++i) q.push(i);
    void **cell = static_cast<void **>(std::malloc(sizeof(void *)));
    *cell = &q;
    publish(cell);
    their_read();
    int v, s = 0;
    for (int i = 0; i < 3; ++i) { q.pop(v); s += v; }
    std::free(cell);
    std::printf("sum %d\n", s);
}
