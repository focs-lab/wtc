// What the consumer does when it finds the queue empty is still done.
//
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 499500

#include "../../Transforms/FusionReport/Inputs/ring.h"
Ring<int, 64> q;
long sum, flushed;
std::atomic<bool> on{true};
void flush() {
    flushed += sum;
    sum = 0;
}
void eat() {
    for (;;) {
        const bool last = !on.load(); // before it looks: nothing is pushed after
        int v;
        if (q.pop(v)) {
            sum += v;
            continue;
        }
        flush();
        if (last)
            break;
    }
}
int main() {
    std::thread a(eat);
    for (int i = 0; i < 1000; ++i)
        while (!q.push(i));
    on = false;
    a.join();
    printf("%ld\n", flushed);
}
