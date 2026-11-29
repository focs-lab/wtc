/* The rules that collapse an object to one location (PointsTo.h): an
   integer made a pointer may be any byte of what it was made from, and so
   may a byte pointer moved outside an array of bytes. Each collapses the
   object it may point into, and only that one.

   RUN: %clang -fclangir -emit-cir %s -o %t.cir
   RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
*/
#include <stdint.h>

struct S {
  int *x;
  int *y;
};

int a, b;

int main(void) {
  struct S s = {&a, &b};
  uintptr_t bits = (uintptr_t)&s;
  struct S *back = (struct S *)bits;
  struct S apart = {&a, &b};
  return back->y == apart.y;
}

// CHECK-DAG: points-to: main.s (collapsed) -> {@a, @b}{{$}}
// CHECK-DAG: points-to: main.apart -> {@a}{{$}}
// CHECK-DAG: points-to: main.apart+8 -> {@b}{{$}}
// CHECK-DAG: points-to: main.back -> {main.s (collapsed)}{{$}}
// CHECK: points-to: stats {{.*}} collapsed 1 out-of-bounds 0
