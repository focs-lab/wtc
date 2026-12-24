// The consumer waits for room in a queue of replies that its producer empties
// only when it has pushed everything.
//
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
//
// CHECK: error: wtc: fuse: the consumer of queue @q cannot be fused: its consumer waits in a loop for what another thread says

#include "../../Transforms/FusionReport/Inputs/ring.h"
Ring<int, 1024> q;
Ring<long, 64> replies;
long s;
void eat() {
    for (int i = 0; i < 1000; ++i) {
        int v;
        while (!q.pop(v));
        while (!replies.push(v));
    }
}
int main() {
    std::thread a(eat);
    for (int i = 0; i < 1000; ++i)
        while (!q.push(i));
    for (int i = 0; i < 1000; ++i) {
        long v;
        while (!replies.pop(v));
        s += v;
    }
    a.join();
    printf("%ld\n", s);
}
