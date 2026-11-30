/* Storage a library function hands out as its own (PointsTo.h): getenv's
   string is the C library's, so the outside names it and what is stored
   into it.

   RUN: %clang -fclangir -emit-cir %s -o %t.cir
   RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
*/
#include <stdlib.h>

int x;

int main(void) {
  char *e = getenv("WTC_TEST");
  if (e) *(int **)(void *)e = &x;
  return 0;
}

// CHECK-DAG: points-to: heap@main#0 -> {@x, outside}{{$}}
// CHECK: points-to: the outside names {@x, heap@main#0, outside}{{$}}
