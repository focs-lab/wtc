// Two consumers.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: not wtc-opt %t.cir --mlir-print-op-on-diagnostic=false --lift-cir-to-wtc "--queue-ownership-analysis=fusion-report=true named-queues=Ring:push:pop" -o /dev/null 2>&1 | FileCheck %s
//
// CHECK-DAG: queue @q: running eat on the thread of main: 1 thing is in the way
// CHECK-DAG: in the way: several threads pop

#include "Inputs/ring.h"
Ring<int, 64> q;
std::atomic<long> sum;
void eat() {
    for (int i = 0; i < 500; ++i) {
        int v;
        while (!q.pop(v));
        sum += v;
    }
}
int main() {
    std::thread a(eat), b(eat);
    for (int i = 0; i < 1000; ++i)
        while (!q.push(i));
    a.join();
    b.join();
}
