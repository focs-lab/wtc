// std::call_once keeps what it calls in a thread-local variable.
//
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
//
// CHECK: error: wtc: fuse: the consumer of queue @q cannot be fused: its consumer names the thread-local variable std::__once_callable

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <mutex>
Ring<int, 64> q;
std::once_flag of;
long s;
int n;
void eat() {
    for (int i = 0; i < 1000; ++i) {
        int v;
        while (!q.pop(v));
        std::call_once(of, [] { ++n; });
        s += v;
    }
}
int main() {
    std::thread a(eat);
    std::thread f([] {
        for (int i = 0; i < 1000; ++i)
            while (!q.push(i));
    });
    f.join();
    a.join();
    printf("%ld %d\n", s, n);
}
