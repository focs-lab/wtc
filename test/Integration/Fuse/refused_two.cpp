// Two consumers.
//
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
//
// CHECK: in the way: several threads pop
// CHECK: error: wtc: fuse: the consumer of queue @q cannot be fused: the report above says what is in the way

#include "../../Transforms/FusionReport/Inputs/ring.h"
Ring<int, 64> q;
std::atomic<long> sum;
void eat() {
    for (int i = 0; i < 500; ++i) {
        int v;
        while (!q.pop(v));
        sum += v;
    }
}
int main() {
    std::thread a(eat), b(eat);
    for (int i = 0; i < 1000; ++i)
        while (!q.push(i));
    a.join();
    b.join();
}
