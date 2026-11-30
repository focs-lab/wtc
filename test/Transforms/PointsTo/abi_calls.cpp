/* Calls of the ABI's functions (PointsTo.h): Lib's vtable is only declared
   here. m's vptr holds Lib's and Mine's, and the only complete object
   constructed in m is a Mine (Lib's constructor is handed m's base
   subobject): Lib's vtable was overwritten, and the call on m goes to
   Mine::keep. plain is a complete Lib: the call on it is the outside's,
   which is handed the object and the argument. A declared vtable is
   read-only and no root.

   RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
   RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
*/
struct Lib {
  virtual void keep(int *);
  int *x;
};
struct Mine : Lib {
  void keep(int *p) override;
};
void Mine::keep(int *p) {}
int a, b;
void viaMine(Lib *p) { p->keep(&a); }
void viaPlain(Lib *p) { p->keep(&b); }
int main() {
  Mine m;
  viaMine(&m);
  Lib plain;
  viaPlain(&plain);
  return 0;
}

// CHECK-DAG: points-to: @_ZTV3Lib+16 -> {abi}{{$}}
// CHECK-DAG: points-to: main.m -> {@_ZTV3Lib+16, @_ZTV4Mine+16}{{$}}
// CHECK-DAG: points-to: Mine::keep(int*).this -> {main.m}{{$}}
// CHECK-DAG: points-to: Mine::keep(int*).p -> {@a}{{$}}
// CHECK-DAG: points-to: main.plain -> {@_ZTV3Lib+16, outside}{{$}}
// CHECK: points-to: the outside names {@_ZTV3Lib, @_ZTV3Lib+16, @_ZTV3Lib+8, @b, abi, main.plain, main.plain+8, outside}{{$}}
// CHECK: points-to: stats {{.*}} unknown-calls 1 not-modelled 0
