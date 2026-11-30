// A finding of the review of 30 Nov 2026: the module reads the queue as
// the std::queue it holds, through offsetof arithmetic on a byte pointer,
// in a function a virtual call reaches. The byte pointer collapses the
// holder late, after the object's set had kept its location of the queue,
// so comparing locations missed the read; it is compared by allocation.
//
// RUN: %wtc_cc --lift -O0 %s -o %t.exe 2>&1 | FileCheck %s --check-prefix=WHY
// RUN: %t.exe | FileCheck %s
//
// CHECK: module sees 3
// CHECK: sum 3
// WHY: locked queue q_ in LQ<int> not lifted: (a) Peek::at reads a value that may point to it as bytes, and reads LQ<int> as that type
#include "Inputs/other_unit.h"
#include <cstddef>
#include <cstdio>
struct Holder { long tag; LQ<int> q; };
struct Peek { virtual std::size_t at(Holder *h); };
std::size_t Peek::at(Holder *h) {
    void *v = h;
    char *c = static_cast<char *>(v);
    return reinterpret_cast<std::queue<int> *>(c + offsetof(Holder, q))->size();
}
int main() {
    Holder h;
    h.tag = 0;
    for (int i = 0; i < 3; ++i) h.q.push(i);
    Peek p; Peek *pp = &p;
    std::printf("module sees %zu\n", pp->at(&h));
    int x, s = 0;
    for (int i = 0; i < 3; ++i) { h.q.pop(x); s += x; }
    std::printf("sum %d\n", s);
}
