// A part of the queue its own function hands out, asked in a function of the
// program's.
//
// RUN: not %wtc_cc --fuse q --check-queue Q:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
//
// CHECK: error: wtc: fuse: the consumer of queue @q cannot be fused: its consumer waits in a loop for what another thread says

#include "../../Transforms/FusionReport/Inputs/ring.h"
struct Core {
    std::atomic<unsigned> h{0}, t{0};
};
struct Q {
    Core c;
    int b[64];
    bool push(int x) {
        unsigned i = c.h.load();
        if (i - c.t.load() == 64) return false;
        b[i % 64] = x;
        c.h.store(i + 1);
        return true;
    }
    bool pop(int& x) {
        unsigned i = c.t.load();
        if (i == c.h.load()) return false;
        x = b[i % 64];
        c.t.store(i + 1);
        return true;
    }
    Core& core() { return c; }
};
Q q;
long s;
bool nothing(const Core& c) { return c.h.load() == c.t.load(); }
void eat() {
    Core& c = q.core();
    for (int i = 0; i < 1000; ++i) {
        while (nothing(c));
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
