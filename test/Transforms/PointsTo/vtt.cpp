/* VTTs (PointsTo.h): a VTT keeps its slots apart, the complete object's
   constructor hands the base's the slot its address point names, and the
   base's constructor reads its vptrs from there: the construction vtable,
   not the complete object's. (The object collapses: a virtual base is
   reached by an offset read from the vtable.)

   RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
   RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
*/
struct V { virtual ~V() {} };
struct L : virtual V { int *l; };
struct D : L { int *d; };
int x;
int main() {
  D obj;
  obj.l = &x;
  return obj.l == 0;
}

// CHECK-DAG: points-to: @_ZTT1D -> {@_ZTV1D+32}{{$}}
// CHECK-DAG: points-to: @_ZTT1D+8 -> {@_ZTC1D0_1L+32}{{$}}
// CHECK-DAG: points-to: L::L().vtt -> {@_ZTT1D+8}{{$}}
// CHECK-DAG: points-to: D::~D().vtt -> {@_ZTT1D}{{$}}
// CHECK: points-to: stats {{.*}} out-of-bounds 0 unknown-calls 0 not-modelled 0
