// A lock in a std::function.
//
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
//
// CHECK: error: wtc: fuse: the consumer of queue @q cannot be fused: its consumer takes a lock that is not seen to be let go before it comes back to the queue

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <functional>
Ring<int, 64> q;
std::mutex m;
long s, x;
std::function<void()> enter = [] { m.lock(); }, leave = [] { m.unlock(); };
void eat() {
    for (int i = 0; i < 1000; ++i) {
        int v;
        while (!q.pop(v));
        enter();
        s += v;
        leave();
    }
}
int main() {
    std::thread a(eat);
    for (int i = 0; i < 1000; ++i) {
        bool ok;
        {
            enter();
            ++x;
            ok = q.push(i);
            leave();
        }
        if (!ok)
            --i;
    }
    a.join();
    printf("%ld\n", s);
}
