// A pop of WTC's own that waits: it would on its producer's thread.
//
// RUN: not %wtc_cc --fuse q -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
//
// CHECK: error: wtc: fuse: the consumer of queue @q cannot be fused: of the operations of a wtc::queue only push and try_pop(T&) can be

#include "queue.hpp"
#include <cstdio>
#include <thread>
wtc::queue<int> q;
long s;
void eat() {
    int v;
    while (q.pop_wait(v)) s += v;
}
int main() {
    std::thread a(eat);
    for (int i = 0; i < 1000; ++i) q.push(i);
    q.close();
    a.join();
    printf("%ld\n", s);
}
