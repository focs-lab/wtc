// What the producer said decides only whether something is done, and that ends
// the wait.
// Its producer would wait for it to come back: its own thread takes it away.
//
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 499500

#include "../../Transforms/FusionReport/Inputs/ring.h"
Ring<int, 64> q;
std::atomic<int> bell{0};
long s;
void eat() {
    for (int i = 0; i < 1000; ++i) {
        int v;
        while (!q.pop(v));
        int left = 1;
        while (left > 0) {
            if (bell.load() <= i) continue;
            --left;
        }
        s += v;
    }
}
int main() {
    std::thread a(eat);
    for (int i = 0; i < 1000; ++i) {
        while (!q.push(i));
        ++bell;
    }
    a.join();
    printf("%ld\n", s);
}
