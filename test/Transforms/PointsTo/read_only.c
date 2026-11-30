/* Read-only data (PointsTo.h): the outside reads a constant global it is
   handed, and so names what it holds, but writes nothing into it; a
   writable one it may write with what it makes.

   RUN: %clang -fclangir -emit-cir %s -o %t.cir
   RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
*/
int a, b;
int *const table[1] = {&a};
int *writable[1] = {&b};
void unknown_fn(const void *);
int main(void) {
  unknown_fn(table);
  unknown_fn(writable);
  return 0;
}

// CHECK-DAG: points-to: @table -> {@a}{{$}}
// CHECK-DAG: points-to: @writable -> {@b, outside}{{$}}
// CHECK: points-to: the outside names {@a, @b, @table, @writable, outside}{{$}}
