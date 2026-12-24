// What a verdict rests on: the threads found, by the program's own names,
// and what was taken for granted. replay() pushes too; that nothing calls it
// is what leaves the queue one producer.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --mlir-print-op-on-diagnostic=false --lift-cir-to-wtc "--queue-ownership-analysis=facts-report=true named-queues=Ring:push:pop" -o /dev/null 2>&1 | FileCheck %s
// RUN: wtc-opt %t.cir --mlir-print-op-on-diagnostic=false --lift-cir-to-wtc "--queue-ownership-analysis=named-queues=Ring:push:pop" -o /dev/null 2>&1 | FileCheck %s --check-prefix=QUIET
//
// CHECK: remark: wtc: facts: queue @q: spsc rests on these threads
// CHECK: facts.cpp:[[@LINE+20]]:{{[0-9]+}}: note: found: pushes on one thread, that runs main
// CHECK: facts.cpp:[[@LINE+20]]:{{[0-9]+}}: note: found: pops on one thread, that runs eat, started here
// CHECK: facts.cpp:[[@LINE+17]]:{{[0-9]+}}: note: taken, not checked: replay, which uses a queue of this type here, never runs: nothing that runs names it
// CHECK: remark: wtc: facts: taken for every queue above, not checked
// CHECK: note: this unit is the whole program but for libraries
// CHECK: note: a library calls no function of the program but one it was handed the address of
// CHECK: note: a queue is destroyed after its last use
// QUIET-NOT: wtc: facts

#include "../FusionReport/Inputs/ring.h"
Ring<int, 64> q;
long sum;
void eat() {
    for (int i = 0; i < 1000; ++i) {
        int v;
        while (!q.pop(v)) {}
        sum += v;
    }
}
void replay() { q.push(0); }
int main() {
    std::thread t(eat);
    for (int i = 0; i < 1000; ++i)
        while (!q.push(i)) {}
    t.join();
}
