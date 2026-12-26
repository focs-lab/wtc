// A thread that is to be cancelled.
//
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
//
// CHECK: error: wtc: fuse: the consumer of queue @q cannot be fused: the program calls pthread_cancel, which may be meant for one thread, the consumer's or its producer's

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <pthread.h>
#include <unistd.h>
Ring<int, 64> q;
long s;
void eat() {
    for (;;) {
        int v;
        if (q.pop(v))
            s += v;
        else
            usleep(100);
    }
}
int main() {
    std::thread a(eat);
    for (int i = 0; i < 1000; ++i)
        while (!q.push(i));
    usleep(20000);
    pthread_cancel(a.native_handle());
    a.join();
    printf("%ld\n", s);
}
