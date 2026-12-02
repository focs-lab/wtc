/* Fields (PointsTo.h): a struct's members are locations of their own,
   created with the object at their byte offsets, so that what is stored
   into one is not what another holds. A struct copied whole is copied
   field by field at the same offsets; a byte pointer's arithmetic by an
   amount not known may reach any byte of the object, which collapses it to
   one location.

   RUN: %clang -fclangir -emit-cir %s -o %t.cir
   RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
*/
struct S {
  int *x;
  int *y;
};
struct S gs;
int a, b, c;
long eight = 8;

int main(void) {
  struct S s;
  s.x = &a;
  s.y = &b;
  struct S t = s;
  int **py = &t.y;
  *py = &c;
  gs = t;
  struct S u;
  u.x = &a;
  u.y = &b;
  char *raw = (char *)&u + eight;
  return raw != 0;
}

// CHECK-DAG: points-to: main.s -> {@a}{{$}}
// CHECK-DAG: points-to: main.s+8 -> {@b}{{$}}
// CHECK-DAG: points-to: main.t -> {@a}{{$}}
// CHECK-DAG: points-to: main.t+8 -> {@b, @c}{{$}}
// CHECK-DAG: points-to: @gs -> {@a}{{$}}
// CHECK-DAG: points-to: @gs+8 -> {@b, @c}{{$}}
// CHECK-DAG: points-to: main.py -> {main.t+8}{{$}}
// CHECK-DAG: points-to: main.u (collapsed) -> {@a, @b}{{$}}
// CHECK-DAG: points-to: main.raw -> {main.u (collapsed)}{{$}}
// CHECK: points-to: stats {{.*}} widened 0 anything 0 collapsed 1 out-of-bounds 0
