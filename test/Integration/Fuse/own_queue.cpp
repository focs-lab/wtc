// A queue of WTC's own, one element after the other and all at once, with a
// flag that ends the consumer when it has found nothing.
//
// RUN: %wtc_cc --fuse q -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 1000 499500 100000 4999950000

#include "queue.hpp"
#include <atomic>
#include <cstdio>
#include <thread>
struct Order {
    long n;
    long pad[7];
};
wtc::queue<Order> q;
std::atomic<bool> on{true};
std::atomic<long> taken{0};
long s;
void eat() {
    for (;;) {
        const bool last = !on.load();
        Order o;
        while (q.try_pop(o)) s += o.n, taken.store(taken.load() + 1);
        if (last) return;
    }
}
int main() {
    std::thread a(eat);
    for (int i = 0; i < 1000; ++i) {
        q.push(Order{i, {}});
        while (taken.load() <= i);
    }
    const long first = s;
    taken = 0;
    for (int i = 0; i < 100000; ++i) q.push(Order{i, {}});
    on = false;
    a.join();
    printf("1000 %ld %ld %ld\n", first, taken.load(), s - first);
}
