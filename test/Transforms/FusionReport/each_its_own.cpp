// Several rings made in one place, each with a consumer of its own. Counted as
// one queue they have several consumers, which says nothing of any one.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --mlir-print-op-on-diagnostic=false --lift-cir-to-wtc "--queue-ownership-analysis=fusion-report=true named-queues=Ring:push:pop" -o /dev/null 2>&1 | FileCheck %s
//
// CHECK-NOT: in the way: several
// CHECK: look at: several queues are made here and counted as one, and several threads pop; for each queue it must be one
// CHECK-NOT: in the way: several

#include "Inputs/ring.h"
#include <memory>
#include <vector>
std::atomic<long> sum;
int main(int argc, char**) {
    std::vector<std::unique_ptr<Ring<int, 64>>> rings;
    for (int i = 0; i < argc + 1; ++i) rings.push_back(std::make_unique<Ring<int, 64>>());
    std::vector<std::thread> workers;
    for (int w = 0; w < argc + 1; ++w)
        workers.emplace_back([&, w] {
            for (int i = 0; i < 100; ++i) {
                int v;
                while (!rings[w]->pop(v));
                sum += v;
            }
        });
    for (int i = 0; i < 100; ++i)
        for (auto& r : rings)
            while (!r->push(i));
    for (auto& t : workers) t.join();
}
