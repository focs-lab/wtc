// What the producer said is written through a pointer kept in an object.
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
struct Look {
    int* to;
    void operator()() { *to = bell.load(); }
};
void eat() {
    int heard = 0;
    Look look{&heard};
    for (int i = 0; i < 1000; ++i) {
        int v;
        while (!q.pop(v));
        while (heard <= i) look();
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
