// The consumer empties the queue first and works then, and the producer waits
// for the work.
//
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 499500

#include "../../Transforms/FusionReport/Inputs/ring.h"
Ring<int, 64> q;
std::atomic<int> processed{0};
std::atomic<bool> done{false};
long sum;
void eat() {
    while (!done.load()) {
        int b[64], n = 0, v;
        while (n < 64 && q.pop(v)) b[n++] = v;
        for (int i = 0; i < n; ++i) sum += b[i];
        processed += n;
    }
}
int main() {
    std::thread a(eat);
    for (int i = 0; i < 1000; ++i)
        while (!q.push(i));
    while (processed.load() != 1000);
    printf("%ld\n", sum);
    done = true;
    a.join();
}
