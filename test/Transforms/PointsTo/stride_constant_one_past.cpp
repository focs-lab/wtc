// A typed pointer one past the end of an array inside the object (s.arr +
// 4, valid), made a byte pointer and moved back to the object's start
// (container_of by the array's end; docs/lifting.md, "A byte pointer moved
// by a constant stays at its byte"). The typed step keeps the pointer at
// arr's location, whose bytes are 8-23, so a pointer may be at any byte of
// its location or just past it: the positions 8-24 moved by -24 reach the
// object's first byte, and the store through the result is there. Were only
// the object's last location allowed a position just past it, the range
// would be wholly before the object and add nothing, losing the store.
//
// RUN: %clangxx -std=c++20 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
// CHECK: points-to: @sink -> {{.*}}@z
struct S {
    void *p0;
    int arr[4];
    void *p;
};
static_assert(__builtin_offsetof(S, arr) == 8 && sizeof(S) == 32, "layout");
S s;
int z;
void *sink;
__attribute__((noinline)) S *owner(int *end) { return reinterpret_cast<S *>(reinterpret_cast<char *>(end) - 24); }
int main() {
    owner(s.arr + 4)->p0 = &z;
    sink = s.p0;
    return 0;
}
