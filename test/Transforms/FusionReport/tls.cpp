// One thread-local count for each thread; merged, one for both.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --mlir-print-op-on-diagnostic=false --lift-cir-to-wtc "--queue-ownership-analysis=fusion-report=true named-queues=Ring:push:pop" -o /dev/null 2>&1 | FileCheck %s
//
// CHECK-DAG: queue @q: running eat on the thread of main: nothing found in the way, 1 to look at
// CHECK-DAG: look at: the consumer's thread asks or says which thread it is
// CHECK-DAG: note: names the thread-local depth

#include "Inputs/ring.h"
Ring<int, 64> q;
thread_local int depth;
long sum;
void enter(int v) {
    ++depth;
    if (depth == 1)
        sum += v;
}
void eat() {
    for (int i = 0; i < 1000; ++i) {
        int v;
        while (!q.pop(v));
        enter(v);
    }
}
int main() {
    std::thread a(eat);
    depth = 5;
    for (int i = 0; i < 1000; ++i)
        while (!q.push(i));
    a.join();
}
