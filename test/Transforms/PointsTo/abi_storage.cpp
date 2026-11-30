// A virtual call on storage in which objects of two classes are built
// (PointsTo.h): a cell of an array of bytes stands for both, so its vptr's
// holding a vtable defined here says nothing of the object the call is
// made on, and the call is the outside's.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
#include <exception>
#include <new>
struct MyErr : std::exception { const char *what() const noexcept override; };
const char *MyErr::what() const noexcept { return "m"; }
void call_what(std::exception *e) { e->what(); }  // virtual
int main(int argc, char **) {
  alignas(8) unsigned char buf[16];
  std::exception *e;
  if (argc > 1) e = new (buf) std::exception();
  else e = new (buf) MyErr();
  call_what(e);   // with argc > 1, libstdc++'s what() is handed buf
  return 0;
}

// CHECK-DAG: points-to: main.buf -> {@_ZTV5MyErr+16, @_ZTVSt9exception+16, outside}{{$}}
// CHECK: points-to: the outside names {{.*}}main.buf{{[,}]}}
// CHECK: points-to: stats {{.*}} unknown-calls 1 
