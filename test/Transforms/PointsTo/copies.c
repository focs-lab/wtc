/* Copies, loads and stores (PointsTo.h): what a location holds is what was
   stored into it, wherever the address it was stored through came from,
   and a copy holds what its source may hold at any time (the sets do not
   follow the order of the statements).

   RUN: %clang -fclangir -emit-cir %s -o %t.cir
   RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
*/
int a, b;
int *gp = &a;

int main(void) {
  int x, y;
  int *p = &x;
  int *q = p;
  int **pp = &p;
  *pp = &y;
  gp = q;
  return 0;
}

// CHECK-DAG: points-to: @gp -> {@a, main.x, main.y}{{$}}
// CHECK-DAG: points-to: main.p -> {main.x, main.y}{{$}}
// CHECK-DAG: points-to: main.q -> {main.x, main.y}{{$}}
// CHECK-DAG: points-to: main.pp -> {main.p}{{$}}
// CHECK: points-to: stats {{.*}} widened 0 anything 0 collapsed 0 out-of-bounds 0
