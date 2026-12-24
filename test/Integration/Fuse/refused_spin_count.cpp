// A wait that counts its spins, but is not ended by the count.
//
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
//
// CHECK: error: wtc: fuse: the consumer of queue @q cannot be fused: its consumer waits in a loop for what another thread says

#include "../../Transforms/FusionReport/Inputs/ring.h"
Ring<int, 64> q;
std::atomic<int> bell{0};
long s;
void eat() {
    for (int n = 0; n < 1000;) {
        int tries = 0;
        while (bell.load() == n)
            if (++tries > 100) __builtin_ia32_pause();
        int v;
        while (q.pop(v)) s += v, ++n;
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
