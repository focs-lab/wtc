/* posix_memalign (LibraryModels.h) stores the block it allocates through
   its first argument, and returns a number.

   RUN: %clang -fclangir -emit-cir %s -o %t.cir
   RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
*/
#include <stdlib.h>
int x;
void ext(int *);
int main(void) {
  void *p;
  if (posix_memalign(&p, 64, 64)) return 1;
  int **slot = p;
  *slot = &x;
  ext(*slot);    /* x reaches the outside */
  return 0;
}

// CHECK-DAG: points-to: main.p -> {heap@main#0}{{$}}
// CHECK: points-to: the outside names {@x, outside}{{$}}
