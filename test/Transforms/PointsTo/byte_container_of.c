/* container_of and offsetof through char * (PointsTo.h): the byte pointer
   is made from a pointer to a member, so the struct that holds it
   collapses, and the field read back through the recovered pointer is
   there. Sound, the struct being one location.

   RUN: %clang -fclangir -emit-cir %s -o %t.cir
   RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
*/
#include <stddef.h>

int x, y;
struct handle { int fd; };
struct conn { int *data; struct handle h; int *more; };
struct conn g, k;

int *recover(struct handle *h) {
  struct conn *c = (struct conn *)((char *)h - offsetof(struct conn, h));
  return c->data;
}

int main(void) {
  g.data = &x;
  int *r = recover(&g.h);
  int **m = (int **)((char *)&k + offsetof(struct conn, more));
  *m = &y;
  return r == k.more;
}

// CHECK-DAG: points-to: @g (collapsed) -> {@x}{{$}}
// CHECK-DAG: points-to: main.r -> {@x}{{$}}
// CHECK-DAG: points-to: @k (collapsed) -> {@y}{{$}}
