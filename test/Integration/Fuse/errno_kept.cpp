// errno on whichever thread the consumer runs: its address is asked again after
// every switch.
//
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 1000

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <cerrno>
#include <cstdlib>
Ring<int, 64> q;
int range;
const char* volatile big = "99999999999999999999999999";
long sink;
void eat() {
    errno = 0;
    for (int i = 0; i < 1000; ++i) {
        int v;
        while (!q.pop(v));
        errno = 0;
        sink += strtol(big, nullptr, 10);
        if (errno == ERANGE)
            ++range;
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
    printf("%d\n", range);
}
