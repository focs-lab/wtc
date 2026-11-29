/* Heap objects (PointsTo.h): an allocation is typed by the one pointer type
   its result is cast to, so its members stay apart; storage cast to two
   types has no layout and is one location.

   RUN: %clang -fclangir -emit-cir %s -o %t.cir
   RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
*/
#include <stdlib.h>

struct S {
  int *x;
  int *y;
};
struct T {
  int *u;
  int *v;
};

int a, b;

int main(void) {
  struct S *s = malloc(sizeof *s);
  s->x = &a;
  s->y = &b;
  void *m = malloc(16);
  struct S *s2 = m;
  struct T *t2 = m;
  s2->x = &a;
  t2->v = &b;
  return s->x == t2->u;
}

// CHECK-DAG: points-to: heap@main#0 -> {@a}{{$}}
// CHECK-DAG: points-to: heap@main#0+8 -> {@b}{{$}}
// CHECK-DAG: points-to: heap@main#1 -> {@a, @b}{{$}}
