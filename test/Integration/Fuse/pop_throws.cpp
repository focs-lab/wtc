// A pop that throws when there is nothing: an exception passes over whatever
// asks what it came to.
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
    int pop() {
        unsigned i = t.load();
        if (i == h.load()) throw 0;
        int x = b[i % 64];
        t.store(i + 1);
        return x;
    }
    bool empty() const { return h.load() == t.load(); }
};
Q q;
long s;
std::atomic<bool> on{true};
void eat() {
    for (;;) {
        const bool last = !on.load();
        if (last && q.empty()) return;
        try {
            s += q.pop();
        } catch (int) {
        }
    }
}
int main() {
    std::thread a(eat);
    for (int i = 0; i < 1000; ++i)
        while (!q.push(i));
    on = false;
    a.join();
    printf("%ld\n", s);
}
