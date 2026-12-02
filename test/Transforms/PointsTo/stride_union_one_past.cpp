// A pointer one past a union of bytes inside an object (&s.u + 1, valid),
// made a byte pointer and moved back to the object's start; and a byte
// pointer into the union, made from a pointer to it (docs/lifting.md, "A
// byte pointer handed in walks its object"). Both are made by a
// reinterpretation, so the stride collapses s whether or not the pointer
// lies in storage of bytes, and the stores through the results are there.
// Were a stride inside storage of bytes kept in its cells, the recovered S
// would miss s.p0.
//
// RUN: %clangxx -std=c++20 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
// CHECK-DAG: points-to: @sink -> {{.*}}@z
// CHECK-DAG: points-to: @inner -> {{.*}}@w
union U {
    char raw[16];
    unsigned char b[8];
};
struct S {
    void *p0;
    U u;
    void *p;
};
static_assert(__builtin_offsetof(S, u) == 8 && __builtin_offsetof(S, p) == 24, "layout");
S s;
int z, w;
void *sink, *inner;
__attribute__((noinline)) S *owner(U *end) { return reinterpret_cast<S *>(reinterpret_cast<char *>(end) - 24); }
int main() {
    owner(&s.u + 1)->p0 = &z;
    sink = s.p0;
    *reinterpret_cast<void **>(s.u.raw + 8) = &w;
    inner = *reinterpret_cast<void **>(reinterpret_cast<char *>(&s.u) + 8);
    return 0;
}
