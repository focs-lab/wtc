// A byte pointer moved by a constant is at a known byte from where it was
// (docs/lifting.md, "A byte pointer moved by a constant stays at its
// byte"). ClangIR takes the address of a [[no_unique_address]] member that
// way: a cast of the object's address to bytes, a stride by the member's
// offset (21, inside store's storage), a cast back to the member's empty
// class. A pointer may be at any byte of its location, here b's first (bytes
// 0-7), so the member's address may be at bytes 21-28: it is at the
// locations that hold them, and the object keeps its fields apart. Before, the stride from a cast
// collapsed the object, and its two pointers became one set.
//
// RUN: %clangxx -std=c++20 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
struct Empty {
    void touch() {}
};
// The base takes offset 0, so the member cannot: it lies after store.
struct Buf : Empty {
    int *p;
    char store[13];
    [[no_unique_address]] Empty e;
    int *q;
};
int x, y;
int *gp, *gq;
int main() {
    Buf b;
    b.p = &x;
    b.q = &y;
    b.e.touch();
    b.touch();
    gp = b.p;
    gq = b.q;
    return 0;
}

// CHECK-NOT: (collapsed)
// CHECK-DAG: points-to: @gp -> {@x}
// CHECK-DAG: points-to: @gq -> {@y}
// CHECK-DAG: points-to: main.b -> {@x}
// CHECK-DAG: points-to: main.b+24 -> {@y}
// CHECK-DAG: points-to: Empty::touch().this -> {main.b, main.b+16, main.b+24}
