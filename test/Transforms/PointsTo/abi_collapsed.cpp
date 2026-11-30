// A virtual call on a collapsed object (PointsTo.h): its one location
// stands for the vptrs of both members, the library's class and the
// module's, so the call on the library's is the outside's.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
#include <exception>
#include <cstdint>
struct MyErr : std::exception { const char *what() const noexcept override; };
const char *MyErr::what() const noexcept { return "m"; }
struct Pair { MyErr b; std::exception a; };  // a last: no cleanup destroys it
void call_what(std::exception *e) { e->what(); }  // virtual
int main() {
  Pair *p = new Pair;                  // never destroyed: no destructor call
  Pair *q = (Pair *)(uintptr_t)p;      // collapses the heap object
  call_what(&q->a);
  return 0;
}

// CHECK: points-to: the outside names {{.*}}heap@main#0 (collapsed){{[,}]}}
// CHECK: points-to: stats {{.*}} unknown-calls 1 
