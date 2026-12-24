// A wait whose question is a lambda, handed on to a function of the
// program's: what it asks is reached through a local.
//
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
//
// CHECK: error: wtc: fuse: the consumer of queue @q cannot be fused: its consumer waits in a loop for what another thread says

#include "../../Transforms/FusionReport/Inputs/ring.h"
Ring<int, 64> q;
std::atomic<int> bell{0};
long s;
template <class F> void until(F f) {
    while (!f());
}
void eat() {
    const std::atomic<int>& b = bell;
    for (int i = 0; i < 1000; ++i) {
        int v;
        while (!q.pop(v));
        until([&] { return b.load() != i; });
        s += v;
    }
}
int main() {
    std::thread a(eat);
    for (int i = 0; i < 1000; ++i) {
        while (!q.push(i));
        ++bell;
    }
    a.join();
    printf("%ld\n", s);
}
