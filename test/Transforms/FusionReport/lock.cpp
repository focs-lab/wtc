// The producer holds at the push the lock the consumer takes: merged, it hangs.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --mlir-print-op-on-diagnostic=false --lift-cir-to-wtc "--queue-ownership-analysis=fusion-report=true named-queues=Ring:push:pop" -o /dev/null 2>&1 | FileCheck %s
//
// CHECK-DAG: queue @q: running eat on the thread of main: nothing found in the way, 2 to look at
// CHECK-DAG: look at: the consumer may wait for another thread

#include "Inputs/ring.h"
Ring<int, 64> q;
std::mutex m;
long sum;
void eat() {
    for (int i = 0; i < 1000; ++i) {
        int v;
        while (!q.pop(v));
        std::lock_guard<std::mutex> g(m);
        sum += v;
    }
}
int main() {
    std::thread a(eat);
    for (int i = 0; i < 1000; ++i) {
        std::lock_guard<std::mutex> g(m);
        q.push(i);
    }
    a.join();
}
