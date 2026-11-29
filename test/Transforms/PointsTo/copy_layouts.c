/* A copy between layouts (PointsToSolver.h): an array's elements are one
   location, so element 1's pointer, at byte 16 of the source, lands at byte
   16 of a destination of another layout, as element 0's lands at byte 0.

   RUN: %clang -fclangir -emit-cir %s -o %t.cir
   RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
*/
int x;
struct P { int *x; long y; };
struct Q { int *f0, *f1, *f2, *f3; };

int main(void) {
  struct P arr[2] = {{0, 0}, {0, 0}};
  arr[1].x = &x;
  struct Q q = *(struct Q *)(void *)arr;
  return q.f2 == 0;
}

// CHECK-DAG: points-to: main.q -> {@x}{{$}}
// CHECK-DAG: points-to: main.q+16 -> {@x}{{$}}
// CHECK-NOT: points-to: main.q+8 ->
// CHECK: points-to: stats
