/* The outside's roots (PointsTo.h): a global only declared here is named
   by the outside, and so is what it holds; one defined here, that no linked
   file names, is not. A function with no body here, off the audited list,
   is handed what its arguments point to. What the outside names may hold
   what the outside makes, and a load from it gives that too.

   RUN: %clang -fclangir -emit-cir %s -o %t.cir
   RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
*/
extern int *ext;
int *mine;
int x, y, z;
void unknown_fn(int *);
int main(void) {
  ext = &x;
  mine = &y;
  unknown_fn(&z);
  int *back = ext;
  return back == 0;
}

// CHECK-DAG: points-to: @ext -> {@x, outside}{{$}}
// CHECK-DAG: points-to: @mine -> {@y}{{$}}
// CHECK-DAG: points-to: @x -> {outside}{{$}}
// CHECK-DAG: points-to: @z -> {outside}{{$}}
// CHECK-DAG: points-to: main.back -> {@x, outside}{{$}}
// CHECK-NOT: points-to: @y ->
// CHECK: points-to: the outside names {@ext, @x, @z, outside}{{$}}
// CHECK: points-to: stats {{.*}} anything 0 {{.*}} unknown-calls 1 not-modelled 0 outside-anything 0
