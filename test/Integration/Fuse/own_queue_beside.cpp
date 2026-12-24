// The consumer works long, and is taken to its own thread for it, and hands
// on to a queue of WTC's own that two others pop from: the queue's code keeps
// things of its thread's, and is not left in the midst.
//
// RUN: %wtc_cc --fuse q -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 599700000

#include "queue.hpp"
#include <cstdio>
#include <thread>
#include <atomic>
wtc::queue<int> q, out;
std::atomic<long> s{0}, n{0};
void work(int k) { volatile unsigned x = 0; for (int i = 0; i < k; ++i) x = x + 1; }
void eat() {
    for (int i = 0; i < 2000;) {
        int v;
        if (!q.try_pop(v)) continue;
        ++i;
        for (int k = 0; k < 300; ++k) out.push(v);
        if (i % 500 == 0) work(20000000);
    }
}
void sink() { int v; while (n < 600000) if (out.try_pop(v)) s += v, ++n; }
int main() {
    std::thread a(eat), b(sink), c(sink);
    for (int i = 0; i < 2000; ++i) q.push(i);
    a.join(); b.join(); c.join();
    printf("%ld\n", s.load());
}
