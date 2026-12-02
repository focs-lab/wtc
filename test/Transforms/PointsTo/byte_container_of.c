/* container_of and offsetof through char * (PointsTo.h): the byte pointer
   is made from a pointer to a member and moved by a constant, the member's
   offset. A pointer may be at any byte of its location or just past it, so
   recover()'s step back from h (bytes 8-16) reaches both g.data and g.h:
   the stride is one by an amount not known, and g collapses (sound, the
   struct being one location); the field read back through the recovered
   pointer is there. The step from k's start (bytes 0-8) by 16 reaches only
   k.more (bytes 16-24, 24 just past the end), so k keeps its fields apart.

   RUN: %clang -fclangir -emit-cir %s -o %t.cir
   RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
   RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s --check-prefix=APART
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

// APART-NOT: @k (collapsed)
// CHECK-DAG: points-to: @g (collapsed) -> {@x}{{$}}
// CHECK-DAG: points-to: main.r -> {@x}{{$}}
// CHECK-DAG: points-to: @k+16 -> {@y}{{$}}
// CHECK-DAG: points-to: main.m -> {@k+16}{{$}}
