// A pop that calls itself through another function.
//
// RUN: not %wtc_cc --fuse q --check-queue Q:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
//
// CHECK: error: wtc: fuse: the consumer of queue @q cannot be fused: what its consumer does to the queue has a loop in it

#include "../../Transforms/FusionReport/Inputs/ring.h"
struct Q {
    std::atomic<unsigned> h{0}, t{0};
    int b[64];
    bool push(int x) {
        unsigned i = h.load();
        if (i - t.load() == 64) return false;
        b[i % 64] = x;
        h.store(i + 1);
        return true;
    }
    __attribute__((noinline)) bool slow(int& x) {
        __builtin_ia32_pause();
        return pop(x);
    }
    __attribute__((noinline)) bool pop(int& x) {
        unsigned i = t.load();
        if (i == h.load()) return slow(x);
        x = b[i % 64];
        t.store(i + 1);
        return true;
    }
};
Q q;
long s;
void eat() {
    for (int n = 0; n < 1000; ++n) {
        int v;
        if (q.pop(v)) s += v;
    }
}
int main() {
    std::thread a(eat);
    for (int i = 0; i < 1000; ++i)
        while (!q.push(i));
    a.join();
    printf("%ld\n", s);
}
