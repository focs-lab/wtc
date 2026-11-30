// Storage reused for another class ([basic.life], PointsTo.h): a Counted
// made by placement new in a State's storage is a Counted there, though
// no constructor runs (it is zeroed), so the filter passes it, and
// release() hands that storage, the State's member with it, to the
// outside. A Tagged, whose constructor runs, is reused the same way in a
// second State.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
#include <new>
int x;
void ext(void *);
struct Counted {
  int n;
  void release() { ext(this); }
};
struct Tagged {
  int n;
  Tagged() : n(1) {}
  void release() { ext(this); }
};
struct State {
  int *data;
};
int y;
int main() {
  State s, t;
  s.data = &x;
  t.data = &y;
  Counted *c = new (&s) Counted();
  c->release();
  Tagged *g = new (&t) Tagged();
  g->release();
  return 0;
}

// CHECK: points-to: the outside names {@x, @y, main.s, main.t, outside}{{$}}
