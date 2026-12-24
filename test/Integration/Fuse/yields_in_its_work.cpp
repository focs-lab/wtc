// A consumer that yields in the midst of its work, and one element in its
// turn: its yields must not cost it a push each. Two and a half seconds
// once.
//
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 12502500 quick

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <chrono>
Ring<int, 64> q;
Ring<long, 64> replies;
long s;
void eat() {
    for (int i = 0; i < 5000;) {
        int v;
        if (!q.pop(v)) continue;
        ++i;
        std::this_thread::yield();
        while (!replies.push(v + 1)) std::this_thread::yield();
    }
}
int main() {
    std::thread a(eat);
    const auto t = std::chrono::steady_clock::now();
    for (int i = 0; i < 5000; ++i) {
        while (!q.push(i));
        long v;
        while (!replies.pop(v));
        s += v;
    }
    const bool quick = std::chrono::steady_clock::now() - t < std::chrono::milliseconds(1500);
    a.join();
    printf("%ld %s\n", s, quick ? "quick" : "slow");
}
