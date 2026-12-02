// A call through a function pointer reaches only the functions of the
// pointer's parameter types (docs/lifting.md, "A call reaches only a
// function of its type"): calling a function through a pointer to another
// function type is undefined ([expr.call]). Two functions kept in one
// table of `void *` are called through pointers of their own types, so
// each reaches one of them. A pointer to a member function, whose callee
// passes the object as `void *`, still reaches the member function. Before,
// each call reached both functions.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
int x, y, z;
long l;
int *gx, *gz;
long *gl;
void takesInt(int *p) { gx = p; }
void takesLong(long *p) { gl = p; }
void *slots[2] = {reinterpret_cast<void *>(&takesInt), reinterpret_cast<void *>(&takesLong)};
__attribute__((noinline)) void callInt(int i, int *p) { reinterpret_cast<void (*)(int *)>(slots[i])(p); }
__attribute__((noinline)) void callLong(int i, long *p) { reinterpret_cast<void (*)(long *)>(slots[i])(p); }
struct S {
    __attribute__((noinline)) void set(int *p) { gz = p; }
};
void (S::*member)(int *) = &S::set;
int main(int argc, char **) {
    callInt(argc & 1, &x);
    callLong(argc & 1, &l);
    S s;
    (s.*member)(&z);
    return 0;
}

// CHECK-DAG: points-to: takesInt(int*).p -> {@x}{{$}}
// CHECK-DAG: points-to: takesLong(long*).p -> {@l}{{$}}
// CHECK-DAG: points-to: S::set(int*).p -> {@z}{{$}}
