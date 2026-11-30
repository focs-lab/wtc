/* A dynamic cast (PointsTo.h), by the Itanium ABI: a pointer to the B
   subobject of a C, cast to C, is the C, whose members stay apart; the
   cast is no call of code the pass does not see.

   RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
   RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
*/
struct A { virtual ~A() {} int *a; };
struct B { virtual ~B() {} int *b; };
struct C : A, B { int *c; };
int x;
int main() {
  C obj;
  obj.c = &x;
  B *pb = &obj;
  C *pc = dynamic_cast<C *>(pb);
  int *r = pc->c;
  return r == 0;
}

// CHECK-DAG: points-to: main.pb -> {main.obj+16}{{$}}
// CHECK-DAG: points-to: main.pc -> {main.obj}{{$}}
// CHECK-DAG: points-to: main.r -> {@x}{{$}}
// CHECK: points-to: the outside names {outside}{{$}}
// CHECK: points-to: stats {{.*}} out-of-bounds 0 unknown-calls 0 not-modelled 0
