// A byte pointer kept in a local slot whose address is taken (char **pp
// = &t) may be written through that address with anything, a pointer
// made by a reinterpretation among them: the slot is not followed, and a
// stride of what it holds collapses its object, as one the function made
// does. Here the stride over s therefore reaches s.b through the typed
// step, and sink holds y. The stride is by an amount not known (a
// variable's): one by a constant steps to the byte there.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
// CHECK-DAG: points-to: @sink -> {{.*}}@y
// CHECK-DAG: points-to: @s (collapsed) ->
int y;
int *sink;
struct S { long a; long pad; int *b; };
S s;
long zero;
struct __attribute__((packed)) T { char pad[16]; int *p; };
__attribute__((noinline)) void put(char **pp) { *pp = reinterpret_cast<char *>(&s); }
__attribute__((noinline)) void f(char *in) {
    char *t = in;
    put(&t);
    t = t + zero;
    reinterpret_cast<T *>(t)->p = &y;
}
int main() {
    char buf[8];
    f(buf);
    sink = s.b;
    return 0;
}
