// Storage of bytes (PointsTo.h): an object the program builds in an array of
// bytes keeps its members apart, as it would anywhere else. A pointer moved
// along the bytes may reach any of them; when the array begins where its
// enclosing struct does, any field of the struct, since a byte pointer to
// its start may have been formed from the struct.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
#include <new>

int a, b, c;

struct Pair {
    int *x;
    int *y;
};

struct Holder {
    int *head;
    alignas(8) unsigned char buf[16];
};

struct Tagged {
    char tag[8];
    int *p;
};

int main() {
    // Built in a holder's buffer: the members stay at the buffer's cells.
    Holder h;
    h.head = &c;
    Pair *in = new (h.buf) Pair{&a, &b};
    int *y = in->y;
    // A byte pointer moved along the buffer: anywhere in it, never the
    // holder's other member.
    unsigned char *walk = h.buf + 3;
    // A byte pointer to a struct's first byte, moved: any of its fields.
    Tagged t;
    t.p = &a;
    char *s = reinterpret_cast<char *>(&t) + 8;
    int **pp = reinterpret_cast<int **>(s);
    return y == *pp && walk != nullptr;
}

// CHECK-DAG: points-to: main.h -> {@c}{{$}}
// CHECK-DAG: points-to: main.h+8 -> {@a}{{$}}
// CHECK-DAG: points-to: main.h+16 -> {@b}{{$}}
// CHECK-DAG: points-to: main.y -> {@b}{{$}}
// CHECK-DAG: points-to: main.walk -> {main.h+16, main.h+8}{{$}}
// CHECK-DAG: points-to: main.pp -> {main.t, main.t+8}{{$}}
// CHECK: points-to: stats {{.*}} collapsed 0 out-of-bounds 0
