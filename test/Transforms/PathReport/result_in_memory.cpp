// A const member function that returns through memory only reads its object,
// the second argument there.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --mlir-print-op-on-diagnostic=false --wtc-path-report=root=Engine::tick -o /dev/null 2>&1 | FileCheck %s
//
// CHECK: path: Engine::name_ read here: other threads' code only reads it

#include <string>
#include <thread>

struct Engine {
    std::string name_ = "a name of some length, not kept in place";
    unsigned long tick() { return name_.substr(1).size(); }
    unsigned long look() { return name_.substr(2).size(); }
};
Engine engine;

int main() {
    std::thread a([] { engine.tick(); });
    std::thread b([] { engine.look(); });
    a.join();
    b.join();
}
