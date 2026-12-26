// The consumer waits by a recursion of two functions. As written that takes no
// stack, for each call is the last thing its function does, and fused it takes
// none either: it goes on for milliseconds.
//
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 44850

#include "../../Transforms/FusionReport/Inputs/ring.h"
Ring<int, 64> q;
std::atomic<int> let{0};
__attribute__((noinline)) bool a(int v);
__attribute__((noinline)) bool b(int v) { return let > v ? true : a(v); }
bool a(int v) { return let > v ? true : b(v); }
int main() {
    long s = 0;
    std::thread consumer([&] {
        for (int i = 0; i < 300; ++i) {
            int v;
            while (!q.pop(v));
            if (a(v)) s += v;
        }
    });
    for (int i = 0; i < 300; ++i) {
        while (!q.push(i));
        ++let;
    }
    consumer.join();
    printf("%ld\n", s);
}
