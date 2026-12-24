// A lock behind a virtual call.
//
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
//
// CHECK: error: wtc: fuse: the consumer of queue @q cannot be fused: its consumer takes a lock that is not seen to be let go before it comes back to the queue

#include "../../Transforms/FusionReport/Inputs/ring.h"
struct ILock {
    virtual ~ILock() {}
    virtual void lock() = 0;
    virtual void unlock() = 0;
};
struct Mx : ILock {
    std::mutex m;
    void lock() override { m.lock(); }
    void unlock() override { m.unlock(); }
};
Ring<int, 64> q;
Mx mx;
ILock* lk = &mx;
long s, x;
void eat() {
    for (int i = 0; i < 1000; ++i) {
        int v;
        while (!q.pop(v));
        lk->lock();
        s += v;
        lk->unlock();
    }
}
int main() {
    std::thread a(eat);
    for (int i = 0; i < 1000; ++i) {
        lk->lock();
        ++x;
        bool ok = q.push(i);
        lk->unlock();
        if (!ok)
            --i;
    }
    a.join();
    printf("%ld\n", s);
}
