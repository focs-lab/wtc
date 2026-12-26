// A thread-local behind a virtual call that returns through memory.
//
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
//
// CHECK: error: wtc: fuse: the consumer of queue @q cannot be fused: its consumer names the thread-local variable depth

#include "../../Transforms/FusionReport/Inputs/ring.h"
thread_local int depth;
long sum;
struct Level { long v[4]; };
struct Book { virtual Level best(int v) = 0; };
struct Deep : Book {
    Level best(int v) override { return {{++depth == v + 1 ? v : 0, 0, 0, 0}}; }
};
Deep deep;
Book *book = &deep;
Ring<int, 64> q;
void eat() {
    for (int i = 0; i < 1000; ++i) {
        int v;
        while (!q.pop(v));
        sum += book->best(v).v[0];
    }
}
int main() {
    std::thread a(eat);
    depth = 5;
    for (int i = 0; i < 1000; ++i)
        while (!q.push(i));
    a.join();
}
