// A module function copies the memory a pointer it is handed points to
// into a global another file reads: memcpy(&g, src, n), where src is not
// a local. main stores the queue's address into a heap cell and hands the
// cell to it. A model that follows only the pointer memcpy is handed, and
// not what it points to, misses that the global now holds the queue's
// address. The library's memcpy copies the cell's contents into g's
// (PointsTo.h, the library models): the queue is the outside's.
//
// RUN: %clangxx -std=c++17 -O2 -c %S/Inputs/escape_global_reader_b.cpp -o %t.b.o
// RUN: %wtc_cc --lift -O1 %s %t.b.o -o %t.exe 2>&1 | FileCheck %s --check-prefix=WHY
// RUN: %t.exe | FileCheck %s
//
// CHECK: b sees 3
// CHECK: sum 3
// WHY: locked queue q_ in LQ<int> not lifted: (f) an object of LQ<int> may be reached by code the pass does not see: the global g, which a file linked with this one names, may hold it; the object: main.q
#include "Inputs/other_unit.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
void *g;  // Inputs/escape_global_reader_b.cpp reads what it points to
void their_read();
__attribute__((noinline)) void copy_out(void *src, std::size_t n) { std::memcpy(&g, src, n); }
int main() {
    LQ<int> q;
    for (int i = 0; i < 3; ++i) q.push(i);
    void **cell = static_cast<void **>(std::malloc(sizeof(void *)));
    *cell = &q;
    copy_out(cell, sizeof(void *));
    their_read();
    int v, s = 0;
    for (int i = 0; i < 3; ++i) { q.pop(v); s += v; }
    std::free(cell);
    std::printf("sum %d\n", s);
}
