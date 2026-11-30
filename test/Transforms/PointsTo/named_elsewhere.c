/* Symbols a linked file names (PointsTo.h): with named-elsewhere listing
   them, a global it names is named by the outside, and a function it
   names may be called by it with what it makes. Without the list neither
   is.

   RUN: %clang -fclangir -emit-cir %s -o %t.cir
   RUN: printf 'kept\nhandler\n' > %t.names
   RUN: wtc-opt %t.cir --wtc-points-to=named-elsewhere=%t.names -o /dev/null | FileCheck %s
   RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s --check-prefix=ALONE
*/
int *kept;
int *hidden;
int handler(int *p) {
  hidden = p;
  return 0;
}
int x, y;
int main(void) {
  kept = &x;
  hidden = &y;
  return 0;
}

// CHECK-DAG: points-to: @kept -> {@x, outside}{{$}}
// CHECK-DAG: points-to: @hidden -> {@y, outside}{{$}}
// CHECK-DAG: points-to: handler.p -> {outside}{{$}}
// CHECK: points-to: the outside names {@kept, @x, outside}{{$}}

// ALONE-DAG: points-to: @kept -> {@x}{{$}}
// ALONE-DAG: points-to: @hidden -> {@y}{{$}}
// ALONE: points-to: the outside names {outside}{{$}}
