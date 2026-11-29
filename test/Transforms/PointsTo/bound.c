/* The bound on a set's size (PointsToSolver.h): a set that grows past it
   is widened to "anything", which stands for every location, and so is
   every set it flows into; nothing is dropped. A set that never holds more
   than the bound keeps its locations.

   RUN: %clang -fclangir -emit-cir %s -o %t.cir
   RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s --check-prefix=EXACT
   RUN: wtc-opt %t.cir --wtc-points-to=max-set-size=2 -o /dev/null | FileCheck %s --check-prefix=WIDE
*/
int a, b, c;

int *pick(int k) {
  if (k == 0)
    return &a;
  if (k == 1)
    return &b;
  return &c;
}

int main(int argc, char **argv) {
  int *p = pick(argc);
  int *q = p;
  int **pp = &q;
  int *r = *pp;
  return r != 0;
}

// EXACT-DAG: points-to: main.p -> {@a, @b, @c}{{$}}
// EXACT-DAG: points-to: main.r -> {@a, @b, @c}{{$}}
// EXACT: points-to: stats {{.*}} widened 0
// WIDE-DAG: points-to: main.p -> {anything}{{$}}
// WIDE-DAG: points-to: main.q -> {anything}{{$}}
// WIDE-DAG: points-to: main.r -> {anything}{{$}}
// WIDE-DAG: points-to: main.pp -> {main.q}{{$}}
// WIDE: points-to: stats {{.*}} widened {{[1-9][0-9]*}}
