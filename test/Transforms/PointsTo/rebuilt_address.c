/* An address rebuilt from text (PointsTo.h): the module formats a pointer
   digit by digit through a table, parses the digits back and stores
   through the result. The integer carries no address the sets know of, so
   the pointer may be any object whose address was converted to an
   integer, and the store reaches the object.

   RUN: %clang -fclangir -emit-cir %s -o %t.cir
   RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
*/
#include <stdint.h>

int x;
struct S { int *f; } o;
static const char digits[] = "0123456789abcdef";

int main(void) {
  char buf[17];
  uintptr_t v = (uintptr_t)&o;
  for (int i = 15; i >= 0; --i) {
    buf[i] = digits[v & 15];
    v >>= 4;
  }
  buf[16] = 0;
  uintptr_t u = 0;
  for (int i = 0; i < 16; ++i) {
    char c = buf[i];
    u = u * 16 + (uintptr_t)(c <= '9' ? c - '0' : c - 'a' + 10);
  }
  struct S *p = (struct S *)u;
  p->f = &x;
  return o.f == 0;
}

// CHECK: points-to: @o (collapsed) -> {@x}{{$}}
