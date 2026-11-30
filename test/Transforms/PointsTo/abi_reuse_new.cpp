// Storage reused for another class (PointsTo.h, [basic.life]): operator
// new's storage, cast once, holds a std::exception and then a module
// class, so the call on the first runs the library's what(). The call is
// the outside's.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
#include <exception>
#include <new>
struct MyErr : std::exception { const char *what() const noexcept override; };
const char *MyErr::what() const noexcept { return "m"; }
void call_what(std::exception *e) { e->what(); }
int main(int argc, char **) {
  auto *slot = static_cast<std::exception *>(::operator new(sizeof(MyErr)));
  call_what(new (slot) std::exception());
  if (argc > 1) call_what(new (slot) MyErr());
  return 0;
}

// CHECK: points-to: the outside names {{.*}}heap@main#0{{[,}]}}
// CHECK: points-to: stats {{.*}} unknown-calls 1 
