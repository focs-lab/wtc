/* Calls (PointsTo.h): a call links its arguments to the callee's
   parameters and the callee's return to its result, one set per function
   for all its calls; a call through a pointer reaches each function the
   pointer may hold. An allocator's result is a heap object of its call
   site; a function with no body here that is not on the audited list
   returns what the outside makes.

   RUN: %clang -fclangir -emit-cir %s -o %t.cir
   RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
*/
#include <stdlib.h>

int a, b;
int *id(int *x) { return x; }
int *(*fp)(int *) = id;
extern int *elsewhere(void);

int main(void) {
  int *p = id(&a);
  int *q = fp(&b);
  int *h = malloc(sizeof(int));
  int *e = elsewhere();
  return p == q && h != e;
}

// CHECK-DAG: points-to: @fp -> {&id}{{$}}
// CHECK-DAG: points-to: id.x -> {@a, @b}{{$}}
// CHECK-DAG: points-to: main.p -> {@a, @b}{{$}}
// CHECK-DAG: points-to: main.q -> {@a, @b}{{$}}
// CHECK-DAG: points-to: main.h -> {heap@main#0}{{$}}
// CHECK-DAG: points-to: main.e -> {outside}{{$}}
// CHECK: points-to: stats {{.*}} widened 0 anything 0 {{.*}} unknown-calls 1 
