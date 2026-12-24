// A lock object that is a member of another.
//
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
//
// CHECK: error: wtc: fuse: the consumer of queue @q cannot be fused: its consumer takes a lock that is not seen to be let go before it comes back to the queue

#include "../../Transforms/FusionReport/Inputs/ring.h"
struct Books {
    std::mutex m;
    long total = 0;
    struct Access {
        std::lock_guard<std::mutex> g;
        long& total;
        Access(Books& b) : g(b.m), total(b.total) {}
    };
};
Ring<int, 64> q;
Books b;
void eat() {
    for (int i = 0; i < 1000; ++i) {
        int v;
        while (!q.pop(v));
        Books::Access a(b);
        a.total += v;
    }
}
int main() {
    std::thread a(eat);
    for (int i = 0; i < 1000; ++i) {
        bool ok;
        {
            Books::Access x(b);
            x.total += 0;
            ok = q.push(i);
        }
        if (!ok)
            --i;
    }
    a.join();
    printf("%ld\n", b.total);
}
