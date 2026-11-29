/* An address copied as bytes (PointsToSolver.h): a pointer copied byte by
   byte into a struct of chars, and the chars copied back whole, is still the
   address it was; so is one copied whole into the chars and back. The bytes
   of a copy are followed at the start and every fourth byte, which is where
   an address copied back must bring its bytes from.

   RUN: %clang -fclangir -emit-cir %s -o %t.cir
   RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
*/
struct Chars {
  char c0, c1, c2, c3, c4, c5, c6, c7;
};

int a, b;

int main(void) {
  int *p = &a;
  struct Chars s;
  const char *from = (const char *)&p;
  char *to = (char *)&s;
  for (int i = 0; i < 8; ++i)
    to[i] = from[i];
  int *q;
  *(struct Chars *)&q = s;

  int *r = &b;
  struct Chars t = *(struct Chars *)&r;
  int *u;
  *(struct Chars *)&u = t;
  return q == u;
}

// CHECK-DAG: points-to: main.q -> {@a}{{$}}
// CHECK-DAG: points-to: main.t -> {@b}{{$}}
// CHECK-DAG: points-to: main.t+4 -> {@b}{{$}}
// CHECK-DAG: points-to: main.u -> {@b}{{$}}
