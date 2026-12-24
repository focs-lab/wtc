// A third thread reads what both write. Two threads started with functions of
// one type run one function of the library's, and were once taken for one.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --mlir-print-op-on-diagnostic=false --lift-cir-to-wtc "--queue-ownership-analysis=fusion-report=true named-queues=Ring:push:pop" -o /dev/null 2>&1 | FileCheck %s
//
// CHECK-DAG: queue @q: running eat on the thread of main: nothing found in the way, 1 to look at
// CHECK-DAG: look at: a third thread's code uses 1 field
// CHECK-DAG: note: y, written here, used by look on the thread of look

#include "Inputs/ring.h"
Ring<int, 64> q;
std::atomic<int> x, y;
int r;
void eat() {
    for (int i = 0; i < 1000; ++i) {
        int v;
        while (!q.pop(v));
        y.store(v, std::memory_order_relaxed);
    }
}
void look() {
    for (int i = 0; i < 1000; ++i)
        if (y.load(std::memory_order_relaxed) > x.load(std::memory_order_relaxed))
            ++r;
}
int main() {
    std::thread a(eat), b(look);
    for (int i = 0; i < 1000; ++i) {
        while (!q.push(i));
        x.store(i, std::memory_order_relaxed);
    }
    a.join();
    b.join();
}
