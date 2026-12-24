// One statement pushes to two queues.
//
// RUN: not %wtc_cc --fuse mainq --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
//
// CHECK: error: wtc: fuse: the consumer of queue @mainq cannot be fused: an operation serves another queue too

#include "../../Transforms/FusionReport/Inputs/ring.h"
Ring<int, 64> mainq, other;
long s, s2;
void send(Ring<int, 64>& r, int v) {
    while (!r.push(v));
}
void eat() {
    for (int i = 0; i < 200000; ++i) {
        int v;
        while (!mainq.pop(v));
        s += v;
    }
}
void eat2() {
    for (int i = 0; i < 200000; ++i) {
        int v;
        while (!other.pop(v));
        s2 += v;
    }
}
void feed2() {
    for (int i = 0; i < 200000; ++i) send(other, i);
}
int main() {
    std::thread a(eat), b(eat2), f(feed2);
    for (int i = 0; i < 200000; ++i) send(mainq, i);
    f.join();
    b.join();
    a.join();
    printf("%ld %ld\n", s, s2);
}
