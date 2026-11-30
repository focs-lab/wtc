// The type filters and a base whose tail padding the derived class reuses
// (PointsTo.h): CIR lays D out with the record "B.base", which is B, so a
// member call through a B * to a D passes the filter.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
int x;
void ext(int *);
struct B {
    int *p;
    void leak() { ext(p); }

protected:
    char c;  // not an aggregate: its tail padding is reused
};
struct D : B {
    char d;
};
int main() {
    D d;
    d.p = &x;
    d.leak();
    return 0;
}

// CHECK-DAG: points-to: B::leak().this -> {main.d}{{$}}
// CHECK: points-to: the outside names {@x, outside}{{$}}
