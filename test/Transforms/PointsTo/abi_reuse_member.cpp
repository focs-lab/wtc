// Storage reused for another class (PointsTo.h, [basic.life]): a member
// typed as a library class is reused by placement new for a module class,
// so one place holds both vptrs, and the call on it before the reuse runs
// the library's what(). The call is the outside's.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
#include <exception>
#include <new>
struct MyErr : std::exception { const char *what() const noexcept override; };
const char *MyErr::what() const noexcept { return "m"; }
static_assert(sizeof(MyErr) == sizeof(std::exception), "same size");
struct G { std::exception slot[1]; };
void call_what(std::exception *e) { e->what(); }
int main(int argc, char **) {
  G *g = new G;                     // a new-expression: one object, never destroyed
  call_what(&g->slot[0]);           // std::exception::what (the library's)
  if (argc > 1) call_what(new (&g->slot[0]) MyErr());
  return 0;
}

// CHECK: points-to: the outside names {{.*}}heap@main#0{{[,}]}}
// CHECK: points-to: stats {{.*}} unknown-calls 1 
