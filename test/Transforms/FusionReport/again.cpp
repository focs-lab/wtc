// The consumer pushes to its own queue.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: not wtc-opt %t.cir --mlir-print-op-on-diagnostic=false --lift-cir-to-wtc "--queue-ownership-analysis=fusion-report=true named-queues=Ring:push:pop" -o /dev/null 2>&1 | FileCheck %s
//
// CHECK-DAG: queue @q: running eat on its producers' threads: 1 thing is in the way
// CHECK-DAG: in the way: several threads push
// CHECK-DAG: note: push on the thread of eat

#include "Inputs/ring.h"
Ring<int, 64> q;
long sum;
void eat() {
    for (int i = 0; i < 1000; ++i) {
        int v;
        while (!q.pop(v));
        if (v > 0)
            q.push(v - 1);
        sum += v;
    }
}
int main() {
    std::thread a(eat);
    q.push(999);
    a.join();
}
