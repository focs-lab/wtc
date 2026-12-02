/* Byte strides (PointsTo.h). A byte pointer the function makes from a
   pointer to another type reinterprets the object, and collapses it: the
   step 8 bytes into s is s.b, with no member step the sets see. A byte
   pointer handed in walks the object instead: advance() is handed a byte
   pointer and moves it, so what it returns may be any field of t, which
   stays apart; the store through it still reaches t.b. The steps are by
   an amount the analysis does not know (a variable's), as one by a
   constant steps to the field there.

   RUN: %clang -fclangir -emit-cir %s -o %t.cir
   RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
*/
int x, y;
struct S { int *a, *b; } s, t;
long word = sizeof(int *);

char *advance(char *p) { return p + word; }

int main(void) {
  char *p = (char *)&s + word;
  *(int **)(void *)p = &x;
  *(int **)(void *)advance((char *)&t) = &y;
  return s.b == t.b;
}

// CHECK-DAG: points-to: @s (collapsed) -> {@x}{{$}}
// CHECK-DAG: points-to: @t -> {@y}{{$}}
// CHECK-DAG: points-to: @t+8 -> {@y}{{$}}
// CHECK-DAG: points-to: advance.p -> {@t}{{$}}
