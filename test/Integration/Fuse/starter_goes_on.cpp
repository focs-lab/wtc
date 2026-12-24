// The producer runs before the consumer is started, and faster: who starts it
// must come back.
//
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 199990000

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <chrono>
Ring<int, 64> q;
Ring<long, 64> out;
long s;
volatile int w;
const int N = 20000;
void src() {
    for (int i = 0; i < N; ++i)
        while (!q.push(i));
}
void mid() {
    for (int i = 0; i < N; ++i) {
        int v;
        while (!q.pop(v));
        for (int k = 0; k < 1000; ++k) w = k;
        while (!out.push(v));
    }
}
void snk() {
    for (int i = 0; i < N; ++i) {
        long v;
        while (!out.pop(v));
        s += v;
    }
}
int main() {
    std::thread a(src);
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
    std::thread b(mid), c(snk);
    a.join();
    b.join();
    c.join();
    printf("%ld\n", s);
}
