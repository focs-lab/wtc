// Pushes that fail by the thousand while the consumer sleeps, which does its
// idle work once for them, not once for each.
//
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 499500

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <unistd.h>
Ring<int, 64> q;
long s;
std::atomic<bool> on{true};
void eat() {
    usleep(20000);
    for (bool last = false; !last;) {
        last = !on.load();
        int v;
        if (q.pop(v))
            s += v, last = false;
        else
            usleep(100);
    }
}
int main() {
    std::thread a(eat);
    for (int i = 0; i < 1000; ++i)
        while (!q.push(i));
    on = false;
    a.join();
    printf("%ld\n", s);
}
