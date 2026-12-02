// container_of from an inner record whose first member is an array of
// bytes, through a pointer the module reinterprets (docs/lifting.md, "A
// byte pointer handed in walks its object"). The pointer to s.in lies at
// in.buf's first cell, storage of bytes, but it is not an element of buf:
// the stride collapses s, and the store through the recovered S is there.
// Were it kept in the storage, which ends with in, it would miss s.p0.
//
// RUN: %clangxx -std=c++20 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
// CHECK: points-to: @sink -> {{.*}}@z
struct Inner {
    char buf[16];
    void *q;
};
struct S {
    void *p0;
    Inner in;
};
static_assert(__builtin_offsetof(S, in) == 8, "layout");
S s;
int z;
void *sink;
__attribute__((noinline)) S *owner(Inner *in, long k) { return reinterpret_cast<S *>(reinterpret_cast<char *>(in) - k); }
int main(int argc, char **) {
    owner(&s.in, argc > 0 ? 8 : 8)->p0 = &z;
    sink = s.p0;
    return 0;
}
