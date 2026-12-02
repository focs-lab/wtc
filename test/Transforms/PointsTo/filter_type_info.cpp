// The type filters and a type_info defined here (docs/lifting.md, the type
// filters): typeid(*o) reads the type_info from o's vtable, and
// std::type_info::name() is called on it. The type_info is an object of a
// class derived from std::type_info (one of the C++ ABI's), of which
// ClangIR gives no record, so the filter on name()'s `this` passes it, and
// the name is P's. Before, the filter took the type_info's layout for one
// that holds no std::type_info, and name() returned nothing.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-points-to -o /dev/null | FileCheck %s
#include <typeinfo>
struct P {
    virtual ~P() = default;
};
P p;
const char *name;
__attribute__((noinline)) const char *nameOf(P *o) { return typeid(*o).name(); }
int main() {
    name = nameOf(&p);
    return 0;
}

// CHECK: points-to: @name -> {{.*}}@_ZTS1P{{.*}}{{$}}
