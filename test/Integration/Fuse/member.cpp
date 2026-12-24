// A consumer started through a pointer to a member function, that asks
// whether the queue is empty before it takes anything, and is stopped by a
// flag set once the producer has seen it empty.
//
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 4999950000

#include "../../Transforms/FusionReport/Inputs/ring.h"
struct Engine {
    long sum = 0;
    std::atomic<bool> done{false};
    void run(Ring<int, 64>& q) {
        while (!done.load(std::memory_order_acquire))
            while (!q.empty()) {
                int v;
                if (q.pop(v))
                    sum += v;
            }
    }
};
int main() {
    static Ring<int, 64> q;
    Engine e;
    std::thread t(&Engine::run, &e, std::ref(q));
    for (int i = 0; i < 100000; ++i)
        while (!q.push(i));
    while (!q.empty());
    e.done.store(true, std::memory_order_release);
    t.join();
    std::printf("%ld\n", e.sum);
}
