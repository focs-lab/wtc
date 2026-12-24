// A pop that counts what it has taken, and so goes round until there is
// something.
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
    bool take(int& x) {
        unsigned i = t.load();
        if (i == h.load()) return false;
        x = b[i % 64];
        t.store(i + 1);
        return true;
    }
    bool pop(int& x) {
        for (int got = 0; got < 1; got += take(x));
        return true;
    }
};
Q q;
long s;
void eat() {
    for (int i = 0; i < 1000; ++i) {
        int v;
        q.pop(v);
        s += v;
    }
}
int main() {
    std::thread a(eat);
    for (int i = 0; i < 1000; ++i)
        while (!q.push(i));
    a.join();
    printf("%ld\n", s);
}
