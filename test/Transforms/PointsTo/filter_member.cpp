// The type filters (PointsTo.h): a member of A is reached only on an
// object of A. The pointer may hold an A's and a B's Base (one function
// for both), and reading A's member through it reads only the A's. A
// conversion from void *, by contrast, may be a placement new-expression,
// and makes its operand a possible A (filter_reuse.cpp).
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
int x, y;
struct Base { int kind; };
struct A : Base { int *a; };
struct B : Base { int *b; };
int *get(Base *p) { return static_cast<A *>(p)->a; }
int main() {
  A a;
  a.a = &x;
  B b;
  b.b = &y;
  int *r = get(&a);
  int *q = get(&b);
  return r == q;
}

// CHECK-DAG: points-to: main.r -> {@x}{{$}}
// CHECK-DAG: points-to: main.q -> {@x}{{$}}
