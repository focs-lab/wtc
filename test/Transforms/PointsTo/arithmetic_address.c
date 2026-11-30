/* An address the program computes with (PointsTo.h): an integer made from
   a pointer, and any arithmetic on it, still carries the address, so
   handing it to the outside names the object. A value the program selects
   by such an integer (a digit from a table) does not carry it into the
   outside: that is an assumption of the contract (docs/lifting.md, "No
   address is rebuilt from values selected by its bits").

   RUN: %clang -fclangir -emit-cir %s -o %t.cir
   RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
*/
#include <stdint.h>

struct S { int **f; } o;
void ext_int(uintptr_t);

int main(void) {
  uintptr_t v = (uintptr_t)&o;
  ext_int((v >> 4) ^ 0x5a);
  return 0;
}

// CHECK: points-to: the outside names {@o, outside}{{$}}
