/* Functions the outside can name (PointsTo.h): one whose address is handed
   to code the pass does not see is called by it with what it makes, and
   what it returns is named; a call through a pointer the outside made is a
   call of the outside.

   RUN: %clang -fclangir -emit-cir %s -o %t.cir
   RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
*/
typedef int *(*fn)(int *);
void register_cb(fn);
fn lookup(void);
static int x, y;
static int *give(int *p) { return &x; }
int main(void) {
  register_cb(give);
  fn f = lookup();
  f(&y);
  return 0;
}

// CHECK-DAG: points-to: give.p -> {outside}{{$}}
// CHECK-DAG: points-to: main.f -> {outside}{{$}}
// CHECK: points-to: the outside names {&give, @x, @y, outside}{{$}}
// CHECK: points-to: stats {{.*}} unknown-calls 3 not-modelled 0
