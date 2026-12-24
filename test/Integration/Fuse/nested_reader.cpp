// A class nested in the queue, that reads it for the consumer.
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
    struct Reader {
        Q& q;
        bool ready() const { return q.h.load() != q.t.load(); }
    };
};
Q q;
long s;
void eat() {
    Q::Reader r{q};
    for (int i = 0; i < 1000; ++i) {
        while (!r.ready());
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
