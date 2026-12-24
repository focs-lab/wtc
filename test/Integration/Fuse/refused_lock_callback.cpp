// A lock in what the library calls back.
//
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
//
// CHECK: error: wtc: fuse: the consumer of queue @q cannot be fused: its producer holds a lock at the push, and its consumer may take one

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <cstdlib>
Ring<int, 64> q;
std::mutex m;
long s, x;
int cmp(const void* a, const void* b) {
    std::lock_guard<std::mutex> g(m);
    ++s;
    return *(const int*)a - *(const int*)b;
}
void eat() {
    for (int i = 0; i < 1000; ++i) {
        int v;
        while (!q.pop(v));
        int t[2] = {v, 0};
        qsort(t, 2, sizeof(int), cmp);
    }
}
int main() {
    std::thread a(eat);
    for (int i = 0; i < 1000; ++i) {
        bool ok;
        {
            std::lock_guard<std::mutex> g(m);
            ++x;
            ok = q.push(i);
        }
        if (!ok)
            --i;
    }
    a.join();
    printf("%ld\n", s);
}
