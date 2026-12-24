// The consumer stops at an element of its choice, and the producer goes on.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --mlir-print-op-on-diagnostic=false --lift-cir-to-wtc "--queue-ownership-analysis=fusion-report=true named-queues=Ring:push:pop" -o /dev/null 2>&1 | FileCheck %s
//
// CHECK-DAG: queue @q: running eat on the thread of main: nothing found in the way, 1 to look at
// CHECK-DAG: look at: the consumer may stop for good while the producer goes on

#include "Inputs/ring.h"
Ring<int, 64> q;
long sum, sent;
void eat() {
    for (;;) {
        int v;
        if (!q.pop(v))
            continue;
        if (v == 13)
            return;
        sum += v;
    }
}
int main() {
    std::thread a(eat);
    for (int i = 0; i < 50; ++i) {
        q.push(i);
        ++sent;
    }
    a.join();
}
