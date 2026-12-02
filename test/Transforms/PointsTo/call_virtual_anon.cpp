// A vtable group's class in a module wtc-link joined (docs/lifting.md, "A
// call reaches only a function of its type"): this file and the other each
// have a class (anonymous namespace)::Impl, of different bases, so the
// link keeps one of them apart by a ".u1" suffix and the two vtables'
// demangled names are one. The group's class is the record of the object
// its constructors and destructors store it into, so the virtual call in
// call1 reaches this file's Impl::f, which hands the box to code the pass
// does not see, in either order of the files. Before, the group's class was
// found by its name, so in one order it was the other file's Impl, the
// call was cut, and the box was not named by the outside.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.a.cir
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %S/Inputs/call_virtual_anon_b.cpp -o %t.b.cir
// RUN: wtc-link %t.a.cir %t.b.cir -o %t.ab.cir
// RUN: wtc-opt %t.ab.cir "--wtc-points-to=verdict=Box" -o /dev/null | FileCheck %s
// RUN: wtc-link %t.b.cir %t.a.cir -o %t.ba.cir
// RUN: wtc-opt %t.ba.cir "--wtc-points-to=verdict=Box" -o /dev/null | FileCheck %s
struct Box { int n; };
extern "C" void ext(const void *);
struct B1 {
    virtual ~B1() = default;
    virtual void f(Box *b) {}
};
namespace {
struct Impl : B1 {
    long one = 1;
    void f(Box *b) override { ext(b); }
};
}
__attribute__((noinline)) void call1(B1 *b, Box *x) { b->f(x); }
void run1(Box *x) {
    Impl i;
    call1(&i, x);
}

// CHECK: verdict Box: {{[0-9]+}} objects, 1 named by the outside: main.box
