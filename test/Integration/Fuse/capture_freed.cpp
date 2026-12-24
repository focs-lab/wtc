// What the thread's function holds is let go when the consumer has ended, with
// no join yet.
//
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 499500

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <memory>
Ring<int, 64> q;
long s;
int main() {
    auto p = std::make_shared<int>(1);
    std::thread a([p] {
        for (int i = 0; i < 1000; ++i) {
            int v;
            while (!q.pop(v));
            s += v * *p;
        }
    });
    for (int i = 0; i < 1000; ++i)
        while (!q.push(i));
    while (p.use_count() > 1) std::this_thread::yield();
    a.join();
    printf("%ld\n", s);
}
