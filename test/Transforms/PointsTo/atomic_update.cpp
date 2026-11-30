// An atomic update of a pointer in memory (PointsTo.h): fetch_add moves the
// pointer the atomic holds from s.a to s.b, so a store through what it then
// holds may reach any field of s (a byte walk: the pointer is not one the
// module made from another type, so s keeps its fields apart).
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
#include <atomic>

int x;
struct S { int *a, *b; } s;
std::atomic<int **> top{&s.a};

int main() {
  top.fetch_add(1);
  int **slot = top.load();
  *slot = &x;
  return s.b == 0;
}

// CHECK-DAG: points-to: @s -> {@x}{{$}}
// CHECK-DAG: points-to: @s+8 -> {@x}{{$}}
