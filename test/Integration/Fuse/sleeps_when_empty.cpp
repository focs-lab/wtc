// It sleeps when there is nothing: on its own thread, and the producer goes
// on meanwhile. A millisecond for each push would be ten seconds.
//
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 49995000 quick

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <chrono>
#include <unistd.h>
Ring<int, 16384> q;
std::atomic<bool> on{true};
long s;
void eat() {
    for (;;) {
        const bool last = !on.load();
        int v;
        while (q.pop(v)) s += v;
        if (last) return;
        usleep(1000);
    }
}
int main() {
    std::thread a(eat);
    const auto t = std::chrono::steady_clock::now();
    for (int i = 0; i < 10000; ++i)
        while (!q.push(i));
    const bool quick = std::chrono::steady_clock::now() - t < std::chrono::seconds(3);
    on = false;
    a.join();
    printf("%ld %s\n", s, quick ? "quick" : "slow");
}
