// A wait for the queue's own counter by a policy that yields: it hands back
// there.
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
    bool pop(int& x) {
        unsigned i = t.load();
        if (i == h.load()) return false;
        x = b[i % 64];
        t.store(i + 1);
        return true;
    }
    const std::atomic<unsigned>* cursor() const { return &h; }
};
struct Yielding {
    int tries = 0;
    void idle() {
        if (++tries > 50) std::this_thread::yield();
    }
};
template <class Wait> struct Barrier {
    const std::atomic<unsigned>* cursor;
    unsigned waitFor(unsigned n) {
        Wait w;
        while (cursor->load() < n) w.idle();
        return cursor->load();
    }
};
Q q;
long s;
void eat() {
    Barrier<Yielding> b{q.cursor()};
    for (unsigned next = 1; next <= 1000;) {
        const unsigned to = b.waitFor(next);
        int v;
        while (next <= to && q.pop(v)) s += v, ++next;
    }
}
int main() {
    std::thread a(eat);
    for (int i = 0; i < 1000; ++i)
        while (!q.push(i));
    a.join();
    printf("%ld\n", s);
}
