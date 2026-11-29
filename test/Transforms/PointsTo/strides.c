/* Strides (PointsTo.h): an array's elements are one location, so that a
   pointer moved along the array stays at that location, and an element
   read through it is any element written.

   RUN: %clang -fclangir -emit-cir %s -o %t.cir
   RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
*/
int a, b;
int *arr[4];

int main(void) {
  arr[0] = &a;
  arr[3] = &b;
  int **p = arr + 1;
  int *x = *p;
  return x != 0;
}

// CHECK-DAG: points-to: @arr -> {@a, @b}{{$}}
// CHECK-DAG: points-to: main.p -> {@arr}{{$}}
// CHECK-DAG: points-to: main.x -> {@a, @b}{{$}}
// CHECK: points-to: stats {{.*}} widened 0 anything 0 collapsed 0 out-of-bounds 0
