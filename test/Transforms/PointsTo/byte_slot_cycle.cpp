// A byte pointer kept in a local slot and moved there (`*--tmp`, as
// std::reverse_iterator's operator* does) is what the slot's other stores
// put there: here a member, which came in, so the stride walks the
// object and its fields stay apart. Before, following the slot back to
// itself ran out of depth, the pointer was taken for one this function
// made by a reinterpretation, and the stride collapsed the object.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
int x, y;
struct S {
    int *a;
    int *b;
};
struct Rev {
    const char *cur;
    char operator*() const {
        const char *tmp = cur;
        return *--tmp;
    }
};
int main() {
    S s;
    s.a = &x;
    s.b = &y;
    Rev r{reinterpret_cast<const char *>(&s.b)};
    return *r;
}

// CHECK-DAG: points-to: main.s -> {@x}{{$}}
// CHECK-DAG: points-to: main.s+8 -> {@y}{{$}}
// CHECK-NOT: (collapsed)
