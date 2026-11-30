/* Exceptions (PointsTo.h): what is thrown may be caught by another file's
   code, so the outside names the exception and what it holds; what a
   handler catches is what the outside makes.

   RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
   RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
*/
int x;
struct E { int *p; };
int main() {
  try {
    throw E{&x};
  } catch (E &e) {
    int *q = e.p;
    return q != 0;
  }
  return 0;
}

// CHECK-DAG: points-to: heap@main#0 -> {@x, outside}{{$}}
// CHECK-DAG: points-to: main.e -> {outside}{{$}}
// CHECK-DAG: points-to: main.q -> {outside}{{$}}
// CHECK: points-to: the outside names {@x, heap@main#0, outside}{{$}}
// CHECK: points-to: stats {{.*}} unknown-calls 0 not-modelled 0
