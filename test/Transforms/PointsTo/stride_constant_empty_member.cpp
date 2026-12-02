// A [[no_unique_address]] empty member in the middle of a location, then
// container_of back to the enclosing object (docs/lifting.md, "A byte
// pointer moved by a constant stays at its byte"). X's empty base takes
// offset 0, so e, which follows the int b, lies at 12, inside b's location
// (bytes 8-15). The step to e is no more than a pointer to an empty class,
// at b's location; a pointer may be at any byte of its location, so the
// step back by 12 lands partly before the object, and the stride is one by
// an amount not known: x collapses, and the store through the recovered
// pointer is there. A step back taken from the location's start alone
// (8 - 12, before the object) would add nothing and lose the store.
//
// RUN: %clangxx -std=c++20 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
// CHECK: points-to: @gc -> {{.*}}@z
struct Empty {};
struct X : Empty {
    long a;
    int b;
    [[no_unique_address]] Empty e;
    int *c;
};
static_assert(__builtin_offsetof(X, e) == 12, "e at 12");
int z;
int *gc;
__attribute__((noinline)) X *outer(Empty *e) { return reinterpret_cast<X *>(reinterpret_cast<char *>(e) - 12); }
int main() {
    X x{{}, 0, 0, {}, nullptr};
    outer(&x.e)->c = &z;
    gc = x.c;
    return 0;
}
