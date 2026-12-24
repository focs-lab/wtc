// A push of several elements, that waits for room.
//
// RUN: %wtc_cc --fuse q --check-queue Q:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 499500

#include "../../Transforms/FusionReport/Inputs/ring.h"
struct Q {
    std::atomic<unsigned> h{0}, t{0};
    int b[64];
    void push(const int* p, int n) {
        for (int k = 0; k < n; ++k) {
            unsigned i = h.load();
            while (i - t.load() == 64);
            b[i % 64] = p[k];
            h.store(i + 1);
        }
    }
    bool pop(int& x) {
        unsigned i = t.load();
        if (i == h.load())
            return false;
        x = b[i % 64];
        t.store(i + 1);
        return true;
    }
};
Q q;
long sum;
void eat() {
    for (int i = 0; i < 1000; ++i) {
        int v;
        while (!q.pop(v));
        sum += v;
    }
}
int main() {
    std::thread a(eat);
    int c[100];
    for (int i = 0; i < 1000; i += 100) {
        for (int k = 0; k < 100; ++k) c[k] = i + k;
        q.push(c, 100);
    }
    a.join();
    printf("%ld\n", sum);
}
