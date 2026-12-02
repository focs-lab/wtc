// A virtual call reads its callee only from a vtable that an object of a
// class derived from the call's static class may hold (docs/lifting.md, "A
// call reaches only a function of its type"): at an address point of a
// vtable group defined here, within that vtable. Here the receiver of a
// call through Sink * may, by the sets, also be Forged, whose first word
// points to a table of functions that is no vtable; the call does not read
// it, so evil is not reached. A secondary vtable (R in LR), and a
// construction vtable reached through a VTT (Mid's constructor while a
// Bottom is built), are still read. Before, the call reached evil too.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s --check-prefix=EVIL
int x, y, z;
int *gs, *gevil, *gr, *gm;
struct Sink {
    virtual void put(int *p) const;
};
void Sink::put(int *p) const { gs = p; }
void evil(const Sink *, int *p) { gevil = p; }
void *fakeTable[1] = {reinterpret_cast<void *>(&evil)};
struct Forged {
    void **table;
};
Sink sink;
Forged forged{fakeTable};
void *any[2] = {&sink, &forged};
__attribute__((noinline)) void put(int i, int *p) { static_cast<Sink *>(any[i])->put(p); }

struct L {
    virtual void l(int *p) const;
};
struct R {
    virtual void r(int *p) const;
};
struct LR : L, R {
    void r(int *p) const override;
};
void L::l(int *) const {}
void R::r(int *) const {}
void LR::r(int *p) const { gr = p; }
__attribute__((noinline)) void callR(const R *o, int *p) { o->r(p); }

struct VB {
    virtual void v(int *p) const;
};
void VB::v(int *) const {}
__attribute__((noinline)) void callV(const VB *o, int *p) { o->v(p); }
struct Mid : virtual VB {
    Mid() { callV(this, &z); }
    void v(int *p) const override;
};
void Mid::v(int *p) const { gm = p; }
struct Bottom : Mid {
    long n = 0;
};

int main(int argc, char **) {
    put(argc & 1, &x);
    LR lr;
    callR(&lr, &y);
    Bottom b;
    return 0;
}

// CHECK-DAG: points-to: @gs -> {@x}{{$}}
// CHECK-DAG: points-to: @gr -> {@y}{{$}}
// CHECK-DAG: points-to: @gm -> {@z}{{$}}
// EVIL-NOT: points-to: @gevil ->
