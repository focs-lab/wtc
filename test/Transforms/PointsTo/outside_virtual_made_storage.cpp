// The outside's storage and a class only the program's files have code for
// (docs/lifting.md, "The outside calls a virtual function only on an object
// of its class"): the outside has no code that makes a Hook, but the module
// builds one by placement new in storage the outside allocated (ext_alloc)
// and hands it back. A constructor of Hook runs there, so fire()'s object
// keeps the outside's storage. Before, fire() took none of it.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
#include <new>
extern "C" void *ext_alloc(unsigned long);
extern "C" void ext_register(void *);
int x;
int *g;
namespace {
struct Hook {
    virtual ~Hook() = default;
    virtual void fire() { g = &x; }
};
}
int main() {
    void *m = ext_alloc(sizeof(Hook));
    ext_register(new (m) Hook);
    return 0;
}

// CHECK: points-to: (anonymous namespace)::Hook::fire().this -> {{.*}}outside{{.*}}{{$}}
