// As tls.cpp, the thread started with a pointer to a member function, which
// the walk of calls does not follow. The report once missed the thread-local
// in it.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --mlir-print-op-on-diagnostic=false --lift-cir-to-wtc "--queue-ownership-analysis=fusion-report=true named-queues=Ring:push:pop" -o /dev/null 2>&1 | FileCheck %s
//
// CHECK-DAG: look at: the consumer's thread asks or says which thread it is
// CHECK-DAG: note: names the thread-local depth

#include "Inputs/ring.h"
thread_local int depth;
struct Engine {
    long sum = 0;
    void run(Ring<int, 64>& q) {
        for (int i = 0; i < 1000; ++i) {
            int v;
            while (!q.pop(v));
            sum += v + ++depth;
        }
    }
};
int main() {
    static Ring<int, 64> q;
    Engine e;
    std::thread t(&Engine::run, &e, std::ref(q));
    for (int i = 0; i < 1000; ++i)
        while (!q.push(i));
    t.join();
    std::printf("%ld\n", e.sum);
}
