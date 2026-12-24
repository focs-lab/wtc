// The consumer asks for "empty" of a base class of the queue's.
//
// RUN: %wtc_cc --fuse q --check-queue Q:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 499500

#include "../../Transforms/FusionReport/Inputs/ring.h"
struct Base {
    std::atomic<unsigned> h{0}, t{0};
    bool empty() const { return t.load() == h.load(); }
};
struct Q : Base {
    int b[64];
    bool push(int x) {
        unsigned i = h.load();
        if (i - t.load() == 64)
            return false;
        b[i % 64] = x;
        h.store(i + 1);
        return true;
    }
    bool pop(int& x) {
        unsigned i = t.load();
        if (i == h.load())
            return false;
        x = b[i % 64];
        t.store(i + 1);
        return true;
    }
};
Q q;
long sum;
void eat() {
    for (int i = 0; i < 1000; ++i) {
        while (q.empty());
        int v;
        if (q.pop(v))
            sum += v;
    }
}
int main() {
    std::thread a(eat);
    for (int i = 0; i < 1000; ++i)
        while (!q.push(i));
    a.join();
    printf("%ld\n", sum);
}
