// The queue inside an object handed to a virtual call of a class whose
// vtable is defined in another file: the call runs that file's code.
//
// RUN: %clangxx -std=c++17 -O2 -c %S/Inputs/escape_points_to_virtual_b.cpp -o %t.b.o
// RUN: %wtc_cc --lift -O1 %s %t.b.o -o %t.exe 2>&1 | FileCheck %s --check-prefix=WHY
// RUN: %t.exe | FileCheck %s --match-full-lines
//
// CHECK: pending 3
// CHECK: sum 3
// WHY: locked queue q_ in LQ<int> not lifted: (f) an object of LQ<int> may be reached by code the pass does not see: via hands a value that may point to it to Sink::take(void*), which has no body here (cir.call in via, escape_points_to_virtual.cpp:{{[0-9]+}}); the object: main.h

#include "Inputs/other_unit.h"
#include <cstddef>
#include <cstdio>
struct Sink {
    virtual std::size_t take(void *h);
};
struct Holder {
    LQ<int> q;
};
static std::size_t via(Sink *s, Holder *h) { return s->take(&h->q); }
int main() {
    Holder h;
    Sink sink;
    for (int i = 0; i < 3; ++i) h.q.push(i);
    std::printf("pending %zu\n", via(&sink, &h));
    int v, s = 0;
    for (int i = 0; i < 3; ++i) { h.q.pop(v); s += v; }
    std::printf("sum %d\n", s);
}
