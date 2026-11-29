// A vtable's slots (PointsTo.h): a virtual call loads the slot at its
// index, so a call of f reaches f's overrider and not g's. A pointer to a
// virtual member function reads its slot by a byte offset of the vtable,
// which may be any slot: such a call reaches every one.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
int a, b;

struct B {
    virtual int *f();
    virtual int *g();
};
int *B::f() { return &a; }
int *B::g() { return &b; }

int *callF(B *o) { return o->f(); }

int *callMember(B *o, int *(B::*m)()) { return (o->*m)(); }

int main() {
    B o;
    int *p = callF(&o);
    int *q = callMember(&o, &B::g);
    return p == q;
}

// CHECK-DAG: points-to: main.p -> {@a}{{$}}
// CHECK-DAG: points-to: main.q -> {@a, @b}{{$}}
