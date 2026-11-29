// A bump pointer over storage of bytes (PointsTo.h): fetch_add moves the
// pointer as a byte pointer's stride does, to any cell of the arena, so the
// cell 16 bytes in may hold what is stored through it.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
#include <atomic>

int x;
struct Q { int *f0, *f1, *f2, *f3; };
alignas(8) unsigned char arena[32];
std::atomic<unsigned char *> top{arena};

int main() {
  top.fetch_add(16);
  int **slot = reinterpret_cast<int **>(top.load());
  *slot = &x;
  int *r = reinterpret_cast<Q *>(arena)->f2;
  return r == 0;
}

// CHECK-DAG: points-to: @arena+16 -> {@x}{{$}}
// CHECK-DAG: points-to: main.r -> {@x}{{$}}
// CHECK: points-to: stats {{.*}} collapsed 0
