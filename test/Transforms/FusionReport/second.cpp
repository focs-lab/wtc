// The consumer empties two queues. Called at the pushes to one of them, it
// leaves what is in the other until the next.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --mlir-print-op-on-diagnostic=false --lift-cir-to-wtc "--queue-ownership-analysis=fusion-report=true named-queues=Ring:push:pop" -o /dev/null 2>&1 | FileCheck %s
//
// CHECK-DAG: queue @q: running eat on the thread of main: 1 thing is in the way
// CHECK-DAG: in the way: the consumer's thread also empties queue @orders, which would wait for the next push here
// CHECK-DAG: queue @orders: running eat on the thread of order: 1 thing is in the way
// CHECK-DAG: in the way: the consumer's thread also empties queue @q, which would wait for the next push here

#include "Inputs/ring.h"
Ring<int, 64> q, orders;
long sum;
std::atomic<bool> on{true};
void eat() {
    while (on.load()) {
        int v;
        if (q.pop(v)) sum += v;
        if (orders.pop(v)) sum -= v;
    }
}
void order() {
    for (int i = 0; i < 10; ++i)
        while (!orders.push(i));
}
int main() {
    std::thread a(eat), b(order);
    for (int i = 0; i < 1000; ++i)
        while (!q.push(i));
    b.join();
    on = false;
    a.join();
}
