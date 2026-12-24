// A lock that a function returns.
//
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
//
// CHECK: error: wtc: fuse: the consumer of queue @q cannot be fused: its consumer takes a lock that is not seen to be let go before it comes back to the queue

#include "../../Transforms/FusionReport/Inputs/ring.h"
Ring<int, 64> q;
std::mutex m;
long s, x;
std::unique_lock<std::mutex> hold() {
    return std::unique_lock<std::mutex>(m);
}
void eat() {
    for (int i = 0; i < 1000; ++i) {
        int v;
        while (!q.pop(v));
        auto g = hold();
        s += v;
    }
}
int main() {
    std::thread a(eat);
    for (int i = 0; i < 1000; ++i) {
        bool ok;
        {
            auto g = hold();
            ++x;
            ok = q.push(i);
        }
        if (!ok)
            --i;
    }
    a.join();
    printf("%ld\n", s);
}
