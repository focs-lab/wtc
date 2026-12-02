// A union whose members are only an array of bytes and empty classes is
// storage of bytes (docs/lifting.md, "The layout rules"): its cells are
// kept apart as a byte array's are. std::aligned_storage's type is such a
// union; std::make_shared constructs its object in one inside the control
// block, as Block does here. The object placed there with placement new
// keeps its vptr and its two pointer fields each in its own cell, so what
// is read back from each field is what was stored into it. Before, the
// union was one location: both reads held both pointers, and the vtable.
// A union with any other member (Mixed, with a pointer) stays one location.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
#include <new>
#include <type_traits>
struct Base {
    virtual ~Base() {}
    virtual void run() {}
};
struct Obj : Base {
    int *a;
    int *b;
    Obj(int *x, int *y) : a(x), b(y) {}
};
struct Block {
    long uses;
    long weak;
    std::aligned_storage<sizeof(Obj), alignof(Obj)>::type storage;
};
struct Pair {
    int *a;
    int *b;
};
union Mixed {
    unsigned char data[sizeof(Pair)];
    int *p;
};
int x, y, u, v;
int *ga, *gb, *gu, *gv;
Mixed mixed;
int main() {
    Block *blk = new Block;
    Obj *o = ::new (static_cast<void *>(&blk->storage)) Obj(&x, &y);
    ga = o->a;
    gb = o->b;
    Pair *q = ::new (static_cast<void *>(&mixed.data)) Pair{&u, &v};
    gu = q->a;
    gv = q->b;
    return 0;
}

// CHECK-DAG: points-to: @ga -> {@x}{{$}}
// CHECK-DAG: points-to: @gb -> {@y}{{$}}
// CHECK-DAG: points-to: @gu -> {@u, @v}{{$}}
// CHECK-DAG: points-to: @gv -> {@u, @v}{{$}}
