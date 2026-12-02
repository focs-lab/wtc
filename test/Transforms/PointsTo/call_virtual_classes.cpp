// A virtual call reaches only a member function of the call's static class
// or of a class derived from it (docs/lifting.md, "A call reaches only a
// function of its type"): a virtual call on an object of an unrelated
// class is undefined. Here the receiver of a call through Sink * may, by
// the sets, also be an object of Other, whose vtable has Other::take in
// the same slot; the call reaches Sink's and Loud's put, and the
// overrider in a class with a virtual base (through its thunk), but not
// Other::take. Before, it reached Other::take too.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
int x, y;
int *gs, *gl, *gv, *go;
struct Sink {
    virtual void put(int *p) const;
};
struct Loud : Sink {
    void put(int *p) const override;
};
struct Shared : virtual Sink {
    long n = 0;
    void put(int *p) const override;
};
struct Other {
    virtual void take(int *p) const;
};
void Sink::put(int *p) const { gs = p; }
void Loud::put(int *p) const { gl = p; }
void Shared::put(int *p) const { gv = p; }
void Other::take(int *p) const { go = p; }
Sink sink;
Loud loud;
Shared shared;
Other other;
void *any[4] = {&sink, &loud, static_cast<Sink *>(&shared), &other};
__attribute__((noinline)) void put(int i, int *p) { static_cast<Sink *>(any[i])->put(p); }
int main(int argc, char **) {
    put(argc & 3, &x);
    other.take(&y);
    return 0;
}

// CHECK-DAG: points-to: @gs -> {@x}{{$}}
// CHECK-DAG: points-to: @gl -> {@x}{{$}}
// CHECK-DAG: points-to: @gv -> {@x}{{$}}
// CHECK-DAG: points-to: @go -> {@y}{{$}}
