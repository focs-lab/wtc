// An element that is looked at and left until the producer has said more: the
// queue is never empty, and nothing is taken.
//
// RUN: %wtc_cc --fuse q --check-queue Q:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 499500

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
    int* front() { return h.load() == t.load() ? nullptr : &b[t.load() % 64]; }
    void pop() { t.store(t.load() + 1); }
};
Q q;
std::atomic<int> allowed{-1};
long s;
void eat() {
    for (int n = 0; n < 1000;) {
        int* p = q.front();
        if (!p || *p > allowed.load()) continue;
        s += *p;
        q.pop();
        ++n;
    }
}
int main() {
    std::thread a(eat);
    for (int i = 0; i < 1000; ++i) {
        while (!q.push(i));
        if (i % 10 == 9) allowed = i;
    }
    a.join();
    printf("%ld\n", s);
}
