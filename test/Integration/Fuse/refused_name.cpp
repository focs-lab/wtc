// A name no queue has.
//
// RUN: not %wtc_cc --fuse orders --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
//
// CHECK: error: wtc: fuse: no queue's name has orders in it
// CHECK: note: queue @q

#include "../../Transforms/FusionReport/Inputs/ring.h"
Ring<int, 64> q;
int main() {
    long sum = 0;
    std::thread c([&] {
        for (int i = 0; i < 1000; ++i) {
            int v;
            while (!q.pop(v));
            sum += v;
        }
    });
    for (int i = 0; i < 1000; ++i)
        while (!q.push(i));
    c.join();
    printf("%ld\n", sum);
}
