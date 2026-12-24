// The consumer is started by main, fed by another thread and joined by main,
// so three threads run it in turn. A second thread is started and joined as
// ever.
//
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 4999950000 7

#include "../../Transforms/FusionReport/Inputs/ring.h"
Ring<long, 64> q;
std::atomic<bool> done{false};
int main() {
    long sum = 0;
    int other = 0;
    std::thread eat([&] {
        long v;
        for (;;) {
            const bool last = done.load(std::memory_order_acquire);
            if (q.pop(v))
                sum += v;
            else if (last)
                break;
        }
    });
    std::thread feed([&] {
        for (long i = 0; i < 100000; ++i)
            while (!q.push(i));
        done.store(true, std::memory_order_release);
    });
    std::thread third([&] { other = 7; });
    third.join();
    feed.join();
    eat.join();
    printf("%ld %d\n", sum, other);
}
