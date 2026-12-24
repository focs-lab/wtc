// The same with a std::shared_mutex.
//
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
//
// CHECK: error: wtc: fuse: the consumer of queue @q cannot be fused: its producer takes a lock that is not seen to be let go before the push, and its consumer may take one

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <shared_mutex>
Ring<int, 2048> q;
std::shared_mutex m;
long sum;
void eat() {
    for (int i = 0; i < 1000; ++i) {
        int v;
        while (!q.pop(v));
        std::unique_lock g(m);
        sum += v;
    }
}
int main() {
    std::thread a(eat);
    for (int i = 0; i < 1000; ++i) {
        std::shared_lock g(m);
        q.push(i);
    }
    a.join();
    printf("%ld\n", sum);
}
