// A constructor and a destructor defined out of line, emitted as aliases (C1
// of C2, D1 of D2): what they do is done by the thread that calls them.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --mlir-print-op-on-diagnostic=false --wtc-path-report=root=tick -o /dev/null 2>&1 | FileCheck %s
//
// CHECK-DAG: path: the global made written here: other threads' code writes it
// CHECK-DAG: note: written by Mark::Mark, reached from other
// CHECK-DAG: path: the global gone written here: other threads' code writes it
// CHECK-DAG: note: written by Mark::~Mark, reached from other

#include <thread>

long made, gone;
struct Mark {
    Mark();
    ~Mark();
};
Mark::Mark() { ++made; }
Mark::~Mark() { ++gone; }

void tick() { ++made, ++gone; }
void other() { Mark m; }

int main() {
    std::thread a(other);
    std::thread b([] { tick(); });
    a.join();
    b.join();
}
