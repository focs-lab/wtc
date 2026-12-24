// Loops in a pop that end by what they do themselves, one with the
// consumer's code in it, and a jump from one branch of an if to the other.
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
    static unsigned after(unsigned i, unsigned n) {
        i += n;
        while (i >= 128) i -= 128;
        return i;
    }
    unsigned ready() const { return after(h.load(), 128 - t.load()); }
    bool push(int x) {
        if (ready() == 64) return false;
        b[h.load() % 64] = x;
        h.store(after(h.load(), 1));
        return true;
    }
    template <class F> unsigned pop(F f) {
        unsigned n;
        if (t.load() != h.load()) {
        some:
            n = ready();
            for (int *p = b + t.load() % 64, *end = b + 64; p != end && p != b + t.load() % 64 + n; ++p) f(*p);
            const unsigned toEnd = 64 - t.load() % 64;
            if (n > toEnd) n = toEnd;
            t.store(after(t.load(), n));
            return n;
        } else if (h.load() != t.load()) {
            goto some;
        }
        return 0;
    }
};
Q q;
long s;
void eat() {
    for (unsigned n = 0; n < 1000;) n += q.pop([](int x) { s += x; });
}
int main() {
    std::thread a(eat);
    for (int i = 0; i < 1000; ++i)
        while (!q.push(i));
    a.join();
    printf("%ld\n", s);
}
