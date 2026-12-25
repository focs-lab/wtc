// The pop holds an element back till its time has come, by the processor's own
// clock. Nothing in that loop hears from another thread, but it waits, and each
// push would pay for it.
//
// RUN: not %wtc_cc --fuse q --check-queue Late:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
//
// CHECK: cannot be fused: what its consumer does to the queue has a loop in it, and may wait there for an element

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <x86intrin.h>
struct Late {
    Ring<unsigned long, 64> ring;
    bool push(unsigned long v) { return ring.push(v); }
    bool pop(unsigned long &v) {
        if (!ring.pop(v)) return false;
        while (__rdtsc() < v + 5000) _mm_pause();
        return true;
    }
} q;
long n;
int main() {
    std::thread consumer([] {
        while (n < 1000) {
            unsigned long v;
            if (q.pop(v)) ++n;
        }
    });
    for (int i = 0; i < 1000; ++i)
        while (!q.push(__rdtsc()));
    consumer.join();
    printf("%ld\n", n);
}
