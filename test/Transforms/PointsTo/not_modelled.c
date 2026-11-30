/* No silent fallback (PointsTo.h): an operation the analysis does not
   model that takes an address is handed to the outside, and one that makes
   an address makes what the outside makes; each is counted and named.

   RUN: %clang -fclangir -emit-cir %s -o %t.cir
   RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
*/
int x;
long buf[8];
int main(void) {
  void *frame = __builtin_frame_address(0);
  buf[0] = (long)&x;
  __builtin_setjmp((void **)buf);
  return frame == 0;
}

// CHECK-DAG: points-to: @buf -> {@x, outside}{{$}}
// CHECK-DAG: points-to: main.frame -> {outside}{{$}}
// CHECK: points-to: the outside names {@buf, @x, outside}{{$}}
// CHECK-DAG: points-to: not modelled cir.eh.setjmp x1{{$}}
// CHECK-DAG: points-to: not modelled cir.frame_address x{{[0-9]+}}{{$}}
// CHECK: points-to: stats {{.*}} not-modelled {{[1-9][0-9]*}}
