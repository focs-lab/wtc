// The queue reached through a rebuilt integer: its address formatted
// through a digit table and parsed back, then handed to a function only
// declared here. The integer made a pointer carries no address the sets
// follow; it is any object whose address the module made an integer.
//
// RUN: %clangxx -std=c++17 -O2 -c %S/Inputs/escape_points_to_rebuilt_b.cpp -o %t.b.o
// RUN: %wtc_cc --lift -O1 %s %t.b.o -o %t.exe 2>&1 | FileCheck %s --check-prefix=WHY
// RUN: %t.exe | FileCheck %s --match-full-lines
//
// CHECK: pending 3
// CHECK: sum 3
// WHY: locked queue q_ in LQ<int> not lifted: (f) an object of LQ<int> may be reached by code the pass does not see: main hands a value that may point to it to their_pending, which has no body here (cir.call in main, escape_points_to_rebuilt.cpp:{{[0-9]+}}); the object: main.q (collapsed), collapsed by a step of no known offset (an integer made a pointer, an incomplete record), at cir.cast in main, escape_points_to_rebuilt.cpp:{{[0-9]+}}

#include "Inputs/other_unit.h"
#include <cstddef>
#include <cstdio>
#include <cstdint>
extern "C" std::size_t their_pending(void *q);
static const char digits[] = "0123456789abcdef";
int main() {
    LQ<int> q;
    for (int i = 0; i < 3; ++i) q.push(i);
    char buf[17];
    std::uintptr_t v = reinterpret_cast<std::uintptr_t>(&q);
    for (int i = 15; i >= 0; --i) { buf[i] = digits[v & 15]; v >>= 4; }
    std::uintptr_t u = 0;
    for (int i = 0; i < 16; ++i) u = u * 16 + (buf[i] <= '9' ? buf[i] - '0' : buf[i] - 'a' + 10);
    std::printf("pending %zu\n", their_pending(reinterpret_cast<void *>(u)));
    int x, s = 0;
    for (int i = 0; i < 3; ++i) { q.pop(x); s += x; }
    std::printf("sum %d\n", s);
}
