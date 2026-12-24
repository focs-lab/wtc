// The producer empties a queue whose pushes do not look: slower, it loses more.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --mlir-print-op-on-diagnostic=false --lift-cir-to-wtc "--queue-ownership-analysis=fusion-report=true named-queues=Ring:push:pop" -o /dev/null 2>&1 | FileCheck %s
//
// CHECK-DAG: queue @out: running eat on the thread of mid: 1 thing is in the way
// CHECK-DAG: in the way: the producer's thread also empties queue @in, whose pushes do not look

#include "Inputs/ring.h"
Ring<int, 64> in, out;
long sum;
void slow(int v) {
    for (int i = 0; i < v; ++i) sum += i;
}
void eat() {
    for (int i = 0; i < 1000; ++i) {
        int v;
        while (!out.pop(v));
        slow(v);
    }
}
void mid() {
    for (int i = 0; i < 1000; ++i) {
        int v;
        while (!in.pop(v));
        while (!out.push(v));
    }
}
int main() {
    std::thread a(eat), b(mid);
    for (int i = 0; i < 1000; ++i) in.push(i);
    a.join();
    b.join();
}
