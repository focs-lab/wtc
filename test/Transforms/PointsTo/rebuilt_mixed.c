/* An address rebuilt from text and mixed with a known one (PointsTo.h):
   the integer made a pointer is a select between an address the sets
   follow and one parsed from a digit table, so it carries a location and
   still may be the parsed one. The store through it reaches both.

   RUN: %clang -fclangir -emit-cir %s -o %t.cir
   RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
*/
#include <stdint.h>

int x;
struct S { int *f; } o, other;
static const char digits[] = "0123456789abcdef";

int main(int argc, char **argv) {
  char buf[17];
  uintptr_t v = (uintptr_t)&o;
  for (int i = 15; i >= 0; --i) {
    buf[i] = digits[v & 15];
    v >>= 4;
  }
  uintptr_t u = 0;
  for (int i = 0; i < 16; ++i) {
    char c = buf[i];
    u = u * 16 + (uintptr_t)(c <= '9' ? c - '0' : c - 'a' + 10);
  }
  uintptr_t w = argc > 1 ? u : (uintptr_t)&other;
  struct S *p = (struct S *)w;
  p->f = &x;
  return o.f == 0;
}

// CHECK-DAG: points-to: @o (collapsed) -> {@x}{{$}}
// CHECK-DAG: points-to: @other (collapsed) -> {@x}{{$}}
// CHECK: points-to: stats {{.*}} int-to-ptr 1 exposed 2
