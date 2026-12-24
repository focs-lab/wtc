// A thread begins with its creator's rounding mode.
//
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 0x1.5555555555556p-2

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <cfenv>
Ring<int, 64> q;
volatile double one = 1, three = 3;
double r;
void eat() {
    int v;
    while (!q.pop(v));
    r = one / three;
}
int main() {
    fesetround(FE_UPWARD);
    std::thread a(eat);
    while (!q.push(1));
    a.join();
    fesetround(FE_TONEAREST);
    printf("%a\n", r);
}
