// The queue's address is an argument of the thread's function, which the
// library calls through a pointer; and it waits for a flag before it begins.
//
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 499500

#include "../../Transforms/FusionReport/Inputs/ring.h"
Ring<int, 64> q;
std::atomic<bool> go{false};
long s;
void eat(Ring<int, 64>* r) {
    while (!go.load());
    for (int n = 0; n < 1000;) {
        int v;
        if (r->pop(v)) s += v, ++n;
    }
}
int main() {
    std::thread a(eat, &q);
    for (int i = 0; i < 10; ++i)
        while (!q.push(i));
    go = true;
    for (int i = 10; i < 1000; ++i)
        while (!q.push(i));
    a.join();
    printf("%ld\n", s);
}
