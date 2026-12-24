// The consumer goes on on another thread than it began on.
//
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
//
// CHECK: error: wtc: fuse: the consumer of queue @q cannot be fused: its consumer names the thread-local variable depth

#include "../../Transforms/FusionReport/Inputs/ring.h"
Ring<int, 64> q;
thread_local int depth;
long sum;
void enter(int v) {
    ++depth;
    if (depth == 1)
        sum += v;
}
void eat() {
    for (int i = 0; i < 1000; ++i) {
        int v;
        while (!q.pop(v));
        enter(v);
    }
}
int main() {
    std::thread a(eat);
    depth = 5;
    for (int i = 0; i < 1000; ++i)
        while (!q.push(i));
    a.join();
}
