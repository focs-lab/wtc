// The consumer works when it finds the queue empty; merged, it never does.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --mlir-print-op-on-diagnostic=false --lift-cir-to-wtc "--queue-ownership-analysis=fusion-report=true named-queues=Ring:push:pop" -o /dev/null 2>&1 | FileCheck %s
//
// CHECK-DAG: queue @q: running eat on the thread of main: nothing found in the way, 2 to look at
// CHECK-DAG: look at: the consumer's loop goes on while on says so
// CHECK-DAG: look at: the consumer also works when it finds the queue empty
// CHECK-DAG: note: calls flush

#include "Inputs/ring.h"
Ring<int, 64> q;
long sum, flushed;
std::atomic<bool> on{true};
void flush() {
    flushed += sum;
    sum = 0;
}
void eat() {
    while (on.load()) {
        int v;
        if (q.pop(v))
            sum += v;
        else
            flush();
    }
}
int main() {
    std::thread a(eat);
    for (int i = 0; i < 1000; ++i)
        while (!q.push(i));
    on = false;
    a.join();
    printf("%ld\n", flushed);
}
