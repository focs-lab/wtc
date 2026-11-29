/* A cycle of copies (PointsToSolver.h): p, q, r and t pass their pointers
   round, so each may hold what any of them was given. The cycle's copy
   edges are found when an edge's two ends hold the same set, and its nodes
   are merged into one.

   RUN: %clang -fclangir -emit-cir %s -o %t.cir
   RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
*/
int a, b, c;

int main(int argc, char **argv) {
  int *p = &a, *q = &b, *r = &c;
  for (int i = 0; i < argc; ++i) {
    int *t = p;
    p = q;
    q = r;
    r = t;
  }
  return p == q;
}

// CHECK-DAG: points-to: main.p -> {@a, @b, @c}{{$}}
// CHECK-DAG: points-to: main.q -> {@a, @b, @c}{{$}}
// CHECK-DAG: points-to: main.r -> {@a, @b, @c}{{$}}
// CHECK-DAG: points-to: main.t -> {@a, @b, @c}{{$}}
// CHECK: points-to: stats {{.*}} merged {{[1-9][0-9]*}} cycle-searches {{[1-9][0-9]*}} widened 0
