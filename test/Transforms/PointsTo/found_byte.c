/* memchr (LibraryModels.h) returns a pointer to some byte of its
   argument, not its start: a pointer copied through it may land in any
   cell of the buffer.

   RUN: %clang -fclangir -emit-cir %s -o %t.cir
   RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
*/
#include <string.h>
int x;
struct Q { int *f0, *f1, *f2, *f3; };
_Alignas(8) unsigned char buf[32];
void ext(int *);
int main(void) {
  buf[16] = 0xff;
  unsigned char *p = memchr(buf, 0xff, sizeof buf);   /* buf + 16 */
  int *v = &x;
  memcpy(p, &v, sizeof v);
  ext(((struct Q *)(void *)buf)->f2);
  return 0;
}

// CHECK-DAG: points-to: @buf+16 -> {@x}{{$}}
// CHECK: points-to: the outside names {@x, outside}{{$}}
