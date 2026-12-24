// A lock written by hand, which the producer may hold at the push: it expects
// the same each time it tries, so it waits.
//
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 499500

#include "../../Transforms/FusionReport/Inputs/ring.h"
Ring<int, 1024> q;  // never full: its producer pushes with the lock held
std::atomic<bool> taken{false};
long s;
void lock() {
    bool free = false;
    while (!taken.compare_exchange_weak(free, true)) free = false;
}
void eat() {
    for (int i = 0; i < 1000; ++i) {
        int v;
        while (!q.pop(v));
        lock();
        s += v;
        taken = false;
    }
}
int main() {
    std::thread a(eat);
    for (int i = 0; i < 1000; ++i) {
        lock();
        while (!q.push(i));
        taken = false;
    }
    a.join();
    printf("%ld\n", s);
}
