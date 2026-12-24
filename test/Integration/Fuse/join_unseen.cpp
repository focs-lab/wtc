// A join through a pointer to it.
//
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 499500

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <vector>
#include <algorithm>
#include <functional>
Ring<int, 64> q;
long s;
void eat() {
    for (int i = 0; i < 1000; ++i) {
        int v;
        while (!q.pop(v));
        s += v;
    }
}
int main() {
    std::vector<std::thread> t;
    t.emplace_back(eat);
    for (int i = 0; i < 1000; ++i)
        while (!q.push(i));
    std::for_each(t.begin(), t.end(), std::mem_fn(&std::thread::join));
    printf("%ld\n", s);
}
