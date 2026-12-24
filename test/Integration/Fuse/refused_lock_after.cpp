// The consumer takes the producer's lock once its loop is done.
//
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
//
// CHECK: error: wtc: fuse: the consumer of queue @q cannot be fused: its producer holds a lock at the push, and its consumer may take one

#include "../../Transforms/FusionReport/Inputs/ring.h"
Ring<int, 64> q;
std::mutex m;
long total;
void eat() {
    long s = 0;
    for (int i = 0; i < 1000; ++i) {
        int v;
        while (!q.pop(v));
        s += v;
    }
    std::lock_guard<std::mutex> g(m);
    total = s;
}
int main() {
    std::thread a(eat);
    for (int i = 0; i < 1000; ++i) {
        std::lock_guard<std::mutex> g(m);
        while (!q.push(i));
    }
    a.join();
    printf("%ld\n", total);
}
