// Pins what the front end does today (docs/lifting.md, "The front end
// hands a base's constructor its subobject through cir.base_class_addr"):
// a complete L built by placement new in the storage of a D's L base
// subobject. The base subobject's address reaches L's constructor through
// casts, not as a cir.base_class_addr, so the construction is a complete
// L's, a class whose vtable another file defines, and the call of run is
// the outside's.
//
// RUN: %clangxx -std=c++17 -O2 -c %S/Inputs/escape_abi_reuse_base_b.cpp -o %t.b.o
// RUN: %wtc_cc --lift -O1 %s %t.b.o -o %t.exe 2>&1 | FileCheck %s --check-prefix=WHY
// RUN: %t.exe | FileCheck %s
//
// CHECK: b sees 3
// CHECK: sum 3
// WHY: locked queue q_ in LQ<int> not lifted: (f) an object of LQ<int> may be reached by code the pass does not see: D::run, whose address may reach code the pass does not see (main hands a value that may point to it to L::run(void*), which has no body here
#include "Inputs/escape_abi_reuse_base.h"
#include <cstdio>
#include <new>
struct D : L {
    void run(void *q) override { static_cast<LQ<int> *>(q)->push(100); }
};
int main(int argc, char **) {
    LQ<int> q;
    for (int i = 0; i < 3; ++i) q.push(i);
    alignas(D) unsigned char buf[sizeof(D)];
    D *d = new (buf) D();
    L *p = d;
    if (argc < 2) p = new (static_cast<L *>(d)) L();  // reuses the base subobject's storage
    p->run(&q);  // no argument: L::run, the other file's code, reads q
    int v, s = 0;
    for (int i = 0; i < 3 + (argc > 1); ++i) { q.pop(v); s += v; }
    std::printf("sum %d\n", s);
}
