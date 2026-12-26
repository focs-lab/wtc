// The consumer waits by a recursion of two functions, which takes stack all the
// while. As written that is short. Fused it goes on until the consumer is asked
// for, and on one processor, on its own thread, until its producer gets that.
//
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
// RUN: timeout 60 %t.exe one | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 44850

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <sched.h>
Ring<int, 64> q;
std::atomic<int> let{0};
__attribute__((noinline)) bool a(int v);
__attribute__((noinline)) bool b(int v) { return let > v ? true : a(v); }
bool a(int v) { return let > v ? true : b(v); }
int main(int argc, char **) {
    if (argc > 1) {
        cpu_set_t one;
        CPU_ZERO(&one);
        CPU_SET(sched_getcpu(), &one);
        sched_setaffinity(0, sizeof one, &one);
    }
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
