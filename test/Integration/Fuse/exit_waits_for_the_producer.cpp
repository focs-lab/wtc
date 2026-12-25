// The consumer ends the program, and what is destroyed then waits for the
// producer: on the producer's own thread that would be for ever.
//
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: not timeout 60 %t.exe 2>&1 | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 499500 ended

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <cstdlib>
Ring<int, 64> q;
std::atomic<bool> stop{false}, done{false};
long s;
struct Last {
    ~Last() {
        stop = true;
        while (!done) std::this_thread::yield();
        printf("%ld ended\n", s);
        fflush(stdout);
    }
} last;
int main() {
    std::thread consumer([] {
        for (int i = 0; i < 1000; ++i) {
            int v;
            while (!q.pop(v));
            s += v;
        }
        exit(3);
    });
    for (int i = 0; !stop; ++i)
        if (i < 1000)
            while (!q.push(i));
    done = true;
    for (;;) std::this_thread::yield();
}
