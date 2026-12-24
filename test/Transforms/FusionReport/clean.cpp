// Nothing to say: the consumer adds up what it gets, and nobody else looks.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --mlir-print-op-on-diagnostic=false --lift-cir-to-wtc "--queue-ownership-analysis=fusion-report=true named-queues=Ring:push:pop" -o /dev/null 2>&1 | FileCheck %s
// RUN: %wtc_cc --report-fusion --check-queue Ring:push:pop -std=c++17 -O1 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK-DAG: queue @q: running main::$_0::operator() on the thread of main: nothing found in the way, 0 to look at
// OUT: 499500

#include "Inputs/ring.h"
Ring<int, 64> q;
int main() {
    long sum = 0;
    std::thread c([&] {
        for (int i = 0; i < 1000; ++i) {
            int v;
            while (!q.pop(v));
            sum += v;
        }
    });
    for (int i = 0; i < 1000; ++i)
        while (!q.push(i));
    c.join();
    printf("%ld\n", sum);
}
