// The queue reached through a global another file names and writes
// (forget_slot): the global holds its address, so code the pass does not
// see may reach it.
//
// RUN: %clangxx -std=c++17 -O2 -c %S/Inputs/escape_points_to_global_b.cpp -o %t.b.o
// RUN: %wtc_cc --lift -O1 %s %t.b.o -o %t.exe 2>&1 | FileCheck %s --check-prefix=WHY
// RUN: %t.exe | FileCheck %s --match-full-lines
//
// CHECK: sum 3
// WHY: locked queue q_ in LQ<int> not lifted: (f) an object of LQ<int> may be reached by code the pass does not see: a value its operations are handed is loaded from @g_slot, which code the pass does not see may write (the global g_slot, which a file linked with this one names, may hold it)

#include "Inputs/other_unit.h"
#include <cstddef>
#include <cstdio>
void *g_slot;
void forget_slot();
int main() {
    LQ<int> q;
    g_slot = &q;
    for (int i = 0; i < 3; ++i) static_cast<LQ<int> *>(g_slot)->push(i);
    forget_slot();
    int v, s = 0;
    for (int i = 0; i < 3; ++i) { q.pop(v); s += v; }
    std::printf("sum %d\n", s);
}
