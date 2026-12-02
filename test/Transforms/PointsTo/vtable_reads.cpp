// A vtable is read only by the C++ ABI's reads (docs/lifting.md, "A vtable
// is read only by the C++ ABI"): a load, a range read or a copy of bytes
// through a pointer that may point into a vtable group defined here reads
// nothing from it, unless it is a virtual call's slot, a pointer to a
// virtual member function's slot, typeid's type_info, dynamic_cast's
// offset-to-top or a virtual base's offset. Here the program reads P's
// vptr as data and copies and loads through it: buf and raw get nothing.
// The ABI's reads still read: the virtual call reaches P::f, the pointer
// to a virtual member function reaches P::g (and P::f: it reads its slot
// at an offset it computes, which may be any), typeid gives P's name,
// dynamic_cast to void * and the conversion to a virtual base give the
// objects. Before, buf and raw held P's functions.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s --check-prefix=NONE
#include <cstring>
#include <typeinfo>
int x, y;
int *gf, *gg;
struct P {
    virtual ~P() = default;
    virtual void f(int *p) { gf = p; }
    virtual void g(int *p) { gg = p; }
};
struct V {
    virtual ~V() = default;
    long v = 1;
};
struct M : virtual V {
    long m = 2;
};
P p;
M m;
void *buf[2];
void *raw;
const char *name;
void *top;
V *base;
__attribute__((noinline)) void call(P *o, int *q) { o->f(q); }
__attribute__((noinline)) void callMember(P *o, void (P::*mf)(int *), int *q) { (o->*mf)(q); }
__attribute__((noinline)) const char *nameOf(P *o) { return typeid(*o).name(); }
__attribute__((noinline)) void *topOf(V *o) { return dynamic_cast<void *>(o); }
__attribute__((noinline)) V *baseOf(M *o) { return o; }
int main() {
    void *vt = *reinterpret_cast<void **>(&p);
    std::memcpy(buf, vt, sizeof buf);
    raw = *static_cast<void **>(vt);
    call(&p, &x);
    callMember(&p, &P::g, &y);
    name = nameOf(&p);
    top = topOf(&m);
    base = baseOf(&m);
    return 0;
}

// CHECK-DAG: points-to: @gf -> {{.*}}@x{{.*}}{{$}}
// CHECK-DAG: points-to: @gg -> {@y}{{$}}
// CHECK-DAG: points-to: @name -> {{.*}}@_ZTS1P{{.*}}{{$}}
// CHECK-DAG: points-to: @top -> {{.*}}@m{{.*}}{{$}}
// CHECK-DAG: points-to: @base -> {{.*}}@m{{.*}}{{$}}
// NONE-NOT: points-to: @buf ->
// NONE-NOT: points-to: @raw ->
