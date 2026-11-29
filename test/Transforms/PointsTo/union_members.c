/* A union's bytes are one location (PointsTo.h): its members overlap, each
   laid out in its own way, and C lets the program read one as the other.
   An element of the array member written is the struct member read.

   RUN: %clang -fclangir -emit-cir %s -o %t.cir
   RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
*/
int x;
union U {
  struct { int *a, *b; } s;
  int *arr[2];
};
union U u;

int main(int argc, char **argv) {
  u.arr[argc] = &x; /* argc == 1: u.s.b */
  int *r = u.s.b;
  return r == 0;
}

// CHECK-DAG: points-to: @u -> {@x}{{$}}
// CHECK-DAG: points-to: main.r -> {@x}{{$}}
