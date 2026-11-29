/* A record read across an array's elements (PointsTo.h): the record loaded
   from element 0's second member, to be passed by value, spans element 1's
   first, which is the location of element 0's first, the elements being
   one.

   RUN: %clang -fclangir -emit-cir %s -o %t.cir
   RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
*/
int x;
struct P { int *x; long y; };
struct P2 { long y; int *x2; };

int *second(struct P2 v) { return v.x2; }

int main(void) {
  struct P arr[2] = {{0, 0}, {0, 0}};
  arr[1].x = &x;
  int *r = second(*(struct P2 *)&arr[0].y);
  return r == 0;
}

// CHECK: points-to: main.r -> {@x}{{$}}
