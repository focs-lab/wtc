// Two pops an element of work: the first waits on the coroutine for the push
// that brings the second.
//
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 166416500

#include "../../Transforms/FusionReport/Inputs/ring.h"
Ring<int, 64> q;
long sum;
void eat() {
    for (int i = 0; i < 500; ++i) {
        int a, b;
        while (!q.pop(a));
        while (!q.pop(b));
        sum += a * b;
    }
}
int main() {
    std::thread a(eat);
    for (int i = 0; i < 1000; ++i)
        while (!q.push(i));
    a.join();
    printf("%ld\n", sum);
}
