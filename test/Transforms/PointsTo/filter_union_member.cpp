// The type filters and a union (PointsTo.h): the union is one location,
// standing for every byte of it, so a class at a nonzero offset of one of
// its members passes the filter.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
int x;
void ext(int *);
struct Keeper {
    int *p;
    void leak() { ext(p); }
};
union U {
    struct {
        long tag;
        Keeper k;
    } s;
    long raw;
};
int main() {
    U u;
    u.s.tag = 1;
    u.s.k.p = &x;
    u.s.k.leak();
    return 0;
}

// CHECK-DAG: points-to: Keeper::leak().this -> {main.u}{{$}}
// CHECK: points-to: the outside names {@x, outside}{{$}}
