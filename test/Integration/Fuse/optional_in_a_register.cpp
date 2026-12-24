// An optional small enough to come back in a register.
//
// RUN: %wtc_cc --fuse q --check-queue Q:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 499500

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <optional>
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
    std::optional<int> pop() {
        unsigned i = t.load();
        if (i == h.load()) return std::nullopt;
        int x = b[i % 64];
        t.store(i + 1);
        return x;
    }
};
Q q;
long s;
void eat() {
    for (int n = 0; n < 1000;)
        if (auto v = q.pop()) s += *v, ++n;
}
int main() {
    std::thread a(eat);
    for (int i = 0; i < 1000; ++i)
        while (!q.push(i));
    a.join();
    printf("%ld\n", s);
}
