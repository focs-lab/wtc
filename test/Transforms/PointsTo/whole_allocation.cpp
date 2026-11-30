// A pointer into an allocation reaches all of it (PointsTo.h): the outside
// is handed the L base of a D, not its first, and calls D::on back through
// the thunk, which converts to D (a static_cast down, [expr.static.cast])
// and hands D's own member to the outside. So the whole D is named.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
int obj;
struct A { virtual void a(); int *pa; };
struct L { virtual void on() = 0; };
struct D : A, L { int *data; void on() override; };
void A::a() {}
void ext(int *);
void D::on() { ext(data); }   // hands data, which holds &obj, to the outside
void reg(L *);                 // the library keeps it and calls on() later
int main() {
  D *d = new D;
  d->data = &obj;
  reg(d);
  return 0;
}

// CHECK: points-to: the outside names {{.*}}@obj{{[,}]}}
