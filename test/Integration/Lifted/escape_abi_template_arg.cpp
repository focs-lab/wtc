// A finding of the review of 30 Nov 2026: a class whose name has a
// template argument that is not an int (L<1u>), whose vtable another file
// defines. Its name in the vtable's demangled symbol (L<1u>) and in CIR's
// record (L<1U>) differ, so matching classes by name took a complete L<1u>
// built here for a class whose vtable is defined here, and the call of
// L<1u>::run, the other file's code, for the module's. Classes are now
// matched through the vtables their constructors store.
//
// RUN: %clangxx -std=c++17 -O2 -c %S/Inputs/escape_abi_template_arg_b.cpp -o %t.b.o
// RUN: %wtc_cc --lift -O0 %s %t.b.o -o %t.exe 2>&1 | FileCheck %s --check-prefix=WHY
// RUN: %t.exe | FileCheck %s
//
// CHECK: b sees 3
// CHECK: sum 3
// WHY: locked queue q_ in LQ<int> not lifted: (f) an object of LQ<int> may be reached by code the pass does not see: D::run, whose address may reach code the pass does not see (main hands a value that may point to it to a virtual call that may reach a class whose vtable is only declared here
#include "Inputs/escape_abi_template_arg.h"
#include <cstdio>
#include <new>
struct D : L<1u> {
    void run(void *q) override { static_cast<LQ<int> *>(q)->push(100); }
};
int main(int argc, char **) {
    LQ<int> q;
    for (int i = 0; i < 3; ++i) q.push(i);
    alignas(D) unsigned char buf[sizeof(D)];
    L<1u> *p;
    if (argc > 1) p = new (buf) D();
    else p = new (buf) L<1u>();
    p->run(&q);  // no argument: L<1u>::run, the other file's code, reads q
    int v, s = 0;
    for (int i = 0; i < 3; ++i) { q.pop(v); s += v; }
    std::printf("sum %d\n", s);
}
