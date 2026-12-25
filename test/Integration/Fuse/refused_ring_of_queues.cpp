// Request and reply: each queue may be fused, both may not.
//
// RUN: not %wtc_cc --fuse @a,@b --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %wtc_cc --fuse @a --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.a.exe
// RUN: timeout 60 %t.a.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: cannot be fused: the queues to fuse go round in a ring
// OUT: 1999000

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <mutex>
Ring<int, 64> a, b;
long s;
int main() {
    std::thread asks([] {
        for (int i = 0; i < 2000; ++i) {
            int v;
            while (!a.push(i)) std::this_thread::yield();
            while (!b.pop(v));
            s += v;
        }
    });
    std::thread answers([] {
        for (int i = 0; i < 2000; ++i) {
            int v;
            while (!a.pop(v));
            while (!b.push(v)) std::this_thread::yield();
        }
    });
    asks.join();
    answers.join();
    printf("%ld\n", s);
}
