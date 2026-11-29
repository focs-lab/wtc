/* A copy from an array element (PointsTo.h): a pointer to arr[1] is the
   location of arr[0], the elements being one, so the copy may start at
   either element, and from arr[1] it runs on over the member after the
   array.

   RUN: %clang -fclangir -emit-cir %s -o %t.cir
   RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
*/
int x;
struct P { int *p; long q; };
struct S { struct P arr[2]; int *z; };
struct Q { int *f0, *f1, *f2; };

int main(void) {
  struct S s = {0};
  s.z = &x;
  struct Q d = *(struct Q *)&s.arr[1];
  return d.f2 == 0;
}

// CHECK: points-to: main.d+16 -> {@x}{{$}}
