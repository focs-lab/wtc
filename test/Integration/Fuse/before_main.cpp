// The consumer is started, and fed, before main begins and perhaps before the
// constructors of what is linked in later.
//
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 499500

#include "../../Transforms/FusionReport/Inputs/ring.h"
Ring<int, 64> q;
long s;
void eat() {
    for (int n = 0; n < 1000;) {
        int v;
        if (q.pop(v)) s += v, ++n;
    }
}
struct Early {
    std::thread a;
    Early() : a(eat) {
        for (int i = 0; i < 1000; ++i)
            while (!q.push(i));
    }
} early;
int main() {
    early.a.join();
    printf("%ld\n", s);
}
