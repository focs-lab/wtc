// The type filters (PointsTo.h): one function, shared by every caller,
// casts a Base down to Counted and calls release(), which gives its object
// to the outside; it is reached with a State's Base too, the sets being
// context-insensitive. Without the filter release()'s object would hold
// the State, and the State's member would reach the outside (the chain
// that refused the CTPL model: shared_ptr's release bodies, one for every
// caller). release() is called only on an object of Counted, so the State
// stays the module's.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
int x;
void ext(void *);
struct Base {
  int kind;
};
struct Counted : Base {
  int n;
  void release() { ext(this); }
};
struct State : Base {
  int *data;
};
void drop(Base *b) {
  if (b->kind == 1) static_cast<Counted *>(b)->release();
}
int main() {
  Counted c;
  c.kind = 1;
  State s;
  s.kind = 2;
  s.data = &x;
  drop(&c);
  drop(&s);
  return 0;
}

// CHECK-DAG: points-to: Counted::release().this -> {main.c}{{$}}
// CHECK: points-to: the outside names {main.c, main.c+4, outside}{{$}}
