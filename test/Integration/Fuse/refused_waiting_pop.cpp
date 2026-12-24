// A pop that waits, on the producer's thread, for a push.
//
// RUN: not %wtc_cc --fuse q --check-queue Q:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
//
// CHECK: error: wtc: fuse: the consumer of queue @q cannot be fused: what its consumer does to the queue has a loop in it, and may wait there for an element

#include "../../Transforms/FusionReport/Inputs/ring.h"
struct Q {
    std::atomic<unsigned> h{0}, t{0};
    int b[4];
    bool push(int x) {
        unsigned i = h.load();
        if (i - t.load() == 4)
            return false;
        b[i % 4] = x;
        h.store(i + 1);
        return true;
    }
    int pop() {
        unsigned i = t.load();
        while (i == h.load());
        int x = b[i % 4];
        t.store(i + 1);
        return x;
    }
};
Q q;
long n;
void eat() {
    while (q.pop() >= 0) ++n;
}
int main() {
    int dropped = 0;
    for (int i = 0; i < 6; ++i)
        if (!q.push(i))
            ++dropped;
    std::thread a(eat);
    while (!q.push(-1));
    a.join();
    printf("%ld %d\n", n, dropped);
}
