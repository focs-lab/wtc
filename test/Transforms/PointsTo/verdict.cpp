// The verdict option (PointsTo.h): whether the outside names an object
// that holds a class. Box's object is handed to the outside, Keep's is not.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir "--wtc-points-to=verdict=Box,Keep" -o /dev/null | FileCheck %s
void ext(void *);
struct Box { int n; };
struct Keep { int n; };
struct Holder { Box box; };
int main() {
  Holder h;
  Keep k;
  ext(&h);
  return k.n;
}

// CHECK-DAG: points-to: verdict Box: 1 objects, 1 named by the outside: main.h{{$}}
// CHECK-DAG: points-to: verdict Keep: 1 objects, 0 named by the outside{{$}}
