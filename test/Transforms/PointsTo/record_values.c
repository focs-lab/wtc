/* Record values (PointsTo.h): a struct passed and returned by value is the
   address of a temporary of its own, so its members stay apart through the
   calls, and a function that swaps them is seen to swap them.

   RUN: %clang -fclangir -emit-cir %s -o %t.cir
   RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
*/
struct P {
  int *first;
  int *second;
};

int a, b;

struct P make(int *x, int *y) {
  struct P p = {x, y};
  return p;
}

struct P swap(struct P p) {
  struct P q = {p.second, p.first};
  return q;
}

int main(void) {
  struct P r = make(&a, &b);
  struct P s = swap(r);
  return r.first == s.first;
}

// CHECK-DAG: points-to: main.r -> {@a}{{$}}
// CHECK-DAG: points-to: main.r+8 -> {@b}{{$}}
// CHECK-DAG: points-to: main.s -> {@b}{{$}}
// CHECK-DAG: points-to: main.s+8 -> {@a}{{$}}
