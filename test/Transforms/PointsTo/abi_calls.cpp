/* Calls of the ABI's functions (PointsTo.h): Lib's vtable is only declared
   here. A virtual call that may reach Lib's keep goes to the module's
   function only if the vptrs it may read hold one vtable defined here and
   nothing else. m's vptr holds Lib's and Mine's: a derived object whose
   base's vtable was overwritten, or storage reused, which the sets cannot
   tell apart, so the call on it is the outside's too (it is still linked
   to Mine::keep). A declared vtable is read-only and no root.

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
// CHECK-DAG: points-to: main.m -> {@_ZTV3Lib+16, @_ZTV4Mine+16, outside}{{$}}
// CHECK-DAG: points-to: Mine::keep(int*).this -> {main.m, outside}{{$}}
// CHECK-DAG: points-to: main.plain -> {@_ZTV3Lib+16, outside}{{$}}
// CHECK: points-to: the outside names {{.*}} @b, abi, main.m, main.m+8, main.plain, main.plain+8, outside}{{$}}
// CHECK: points-to: stats {{.*}} unknown-calls 2 not-modelled 0
