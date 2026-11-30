/* A function with a body here that a linked file also defines, a weak or
   an inline one (PointsTo.h): the link may bind the module's call to that
   file's copy, which is the outside's, so what it is handed is named. With
   no file defining it, the call is the module's.

   RUN: %clang -fclangir -emit-cir %s -o %t.cir
   RUN: echo helper > %t.names
   RUN: wtc-opt %t.cir "--wtc-points-to=named-elsewhere=%t.names defined-elsewhere=%t.names" -o /dev/null | FileCheck %s
   RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s --check-prefix=ALONE
*/
int x;
__attribute__((weak)) void helper(int *p) { (void)p; }
int main(void) {
  helper(&x);    /* the other file's helper is handed &x */
  return 0;
}

// CHECK: points-to: the outside names {@x, outside}{{$}}
// ALONE: points-to: the outside names {outside}{{$}}
