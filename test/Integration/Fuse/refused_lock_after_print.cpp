// The consumer prints, which may wait too, before it takes the lock.
//
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
//
// CHECK: error: wtc: fuse: the consumer of queue @q cannot be fused: its producer holds a lock at the push, and its consumer may take one

#include "../../Transforms/FusionReport/Inputs/ring.h"
Ring<int, 2048> q;
std::mutex m;
long sum;
void handle(int v) {
    if (v == 1000000)
        puts("big");
    std::lock_guard<std::mutex> g(m);
    sum += v;
}
void eat() {
    for (int i = 0; i < 1000; ++i) {
        int v;
        while (!q.pop(v));
        handle(v);
    }
}
int main() {
    std::thread a(eat);
    for (int i = 0; i < 1000; ++i) {
        std::lock_guard<std::mutex> g(m);
        q.push(i);
    }
    a.join();
    printf("%ld\n", sum);
}
