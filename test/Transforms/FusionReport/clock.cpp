// The producer reads its input, and comes back to it late.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --mlir-print-op-on-diagnostic=false --lift-cir-to-wtc "--queue-ownership-analysis=fusion-report=true named-queues=Ring:push:pop" -o /dev/null 2>&1 | FileCheck %s
//
// CHECK-DAG: queue @q: running eat on the thread of main: nothing found in the way, 1 to look at
// CHECK-DAG: look at: the producer waits for something outside the queue

#include "Inputs/ring.h"
#include <unistd.h>
Ring<int, 64> q;
long sum;
void eat() {
    for (int i = 0; i < 100; ++i) {
        int v;
        while (!q.pop(v));
        for (int k = 0; k < 100000; ++k) sum += v ^ k;
    }
}
int main() {
    std::thread a(eat);
    char c;
    for (int i = 0; i < 100; ++i) {
        if (read(0, &c, 1) < 0)
            break;
        while (!q.push(c));
    }
    a.join();
}
