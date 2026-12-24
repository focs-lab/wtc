// Two elements make one: merged, the second is not there yet.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --mlir-print-op-on-diagnostic=false --lift-cir-to-wtc "--queue-ownership-analysis=fusion-report=true named-queues=Ring:push:pop" -o /dev/null 2>&1 | FileCheck %s
//
// CHECK-DAG: queue @q: running eat on the thread of main: nothing found in the way, 1 to look at
// CHECK-DAG: look at: the consumer takes elements in 2 places

#include "Inputs/ring.h"
Ring<int, 64> q;
long sum;
void eat() {
    for (int i = 0; i < 500; ++i) {
        int a, b;
        while (!q.pop(a));
        while (!q.pop(b));
        sum += a * b;
    }
}
int main() {
    std::thread a(eat);
    for (int i = 0; i < 1000; ++i)
        while (!q.push(i));
    a.join();
}
