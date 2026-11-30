// The type filters in a module wtc-link joined: two files each define a
// class B of an anonymous namespace, of other layouts, so the link keeps
// this file's apart as "(anonymous namespace)::B.u1". The layout record of
// its base subobject, "(anonymous namespace)::B.base", is renamed with it
// only when the other file has one too ("B.base.u1", BASE_TOO). Either way
// the record is B, and the member call through a B * to the D passes.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %S/Inputs/filter_link_renamed_a.cpp -o %t.a.cir
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.b.cir
// RUN: wtc-link %t.a.cir %t.b.cir -o %t.cir
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
// RUN: grep -c '"(anonymous namespace)::B.u1"' %t.cir
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir -DBASE_TOO %S/Inputs/filter_link_renamed_a.cpp -o %t.a2.cir
// RUN: wtc-link %t.a2.cir %t.b.cir -o %t2.cir
// RUN: wtc-opt %t2.cir --wtc-points-to -o /dev/null | FileCheck %s
// RUN: grep -c '"(anonymous namespace)::B.base.u1"' %t2.cir
int x;
void ext(int *);
namespace {
struct B {
    int *p;
    void leak() { ext(p); }

protected:
    char c;  // not an aggregate: its tail padding is reused
};
struct D : B {
    char d;
};
}  // namespace
void use() {
    D d;
    d.p = &x;
    d.leak();
}

// CHECK-DAG: points-to: (anonymous namespace)::B::leak().this -> {use().d}{{$}}
// CHECK: points-to: the outside names {@x, outside}{{$}}
