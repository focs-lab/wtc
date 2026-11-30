/* realloc (LibraryModels.h) returns its argument's storage, or fresh
   storage that holds what the argument's held: realloc(NULL, n) is
   malloc(n), and what is stored into it reaches the outside.

   RUN: %clang -fclangir -emit-cir %s -o %t.cir
   RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
*/
#include <stdlib.h>
int x;
void ext(int *);
int main(void) {
  int **arr = NULL;
  arr = realloc(arr, 4 * sizeof *arr);
  arr[0] = &x;
  ext(arr[0]);   /* x reaches the outside */
  return 0;
}

// CHECK-DAG: points-to: main.arr -> {heap@main#0}{{$}}
// CHECK: points-to: the outside names {@x, outside}{{$}}
