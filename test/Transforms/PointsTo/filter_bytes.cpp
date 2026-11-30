// The type filters (PointsTo.h): storage of bytes may hold an object of
// any class that fits, and a base class's member function is called on a
// derived object's base at its offset. Both pass the filter.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
#include <new>
int x, y;
void ext(void *);
struct Counted {
  int *p;
  void release() { ext(p); }
};
struct Other { long tag; };
struct Both : Other, Counted {};
int main() {
  alignas(8) unsigned char buf[16];
  Counted *c = new (buf) Counted{&x};
  c->release();
  Both b;
  b.p = &y;
  static_cast<Counted *>(&b)->release();
  return 0;
}

// CHECK-DAG: points-to: Counted::release().this -> {main.b+8, main.buf}{{$}}
// CHECK: points-to: the outside names {@x, @y, outside}{{$}}
