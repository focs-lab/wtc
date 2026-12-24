// A hundred looks at one element before it is taken, and a producer that waits
// for the work to be done.
//
// RUN: %wtc_cc --fuse q --check-queue Q:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 4950

#include "../../Transforms/FusionReport/Inputs/ring.h"
struct Msg {
    int a[100];
};
struct Q {
    std::atomic<unsigned> h{0}, t{0};
    Msg b[4];
    bool push(const Msg& x) {
        unsigned i = h.load();
        if (i - t.load() == 4)
            return false;
        b[i % 4] = x;
        h.store(i + 1);
        return true;
    }
    Msg* front() {
        unsigned i = t.load();
        return i == h.load() ? nullptr : &b[i % 4];
    }
    void pop() { t.store(t.load() + 1); }
};
Q q;
long sum;
std::atomic<int> acked{0};
void eat() {
    for (int i = 0; i < 100; ++i) {
        while (!q.front());
        for (int k = 0; k < 100; ++k) sum += q.front()->a[k];
        q.pop();
        acked.store(i + 1);
    }
}
int main() {
    std::thread a(eat);
    static Msg m;
    for (int i = 0; i < 100; ++i) {
        m.a[99] = i;
        while (!q.push(m));
        while (acked.load() != i + 1);
    }
    a.join();
    printf("%ld\n", sum);
}
