// Ten elements to a push, at a pace, and none that was taken in may be left
// behind.
//
// RUN: %wtc_cc --fuse q --check-queue Q:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 0 left behind

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <unistd.h>
struct Q {
    std::atomic<unsigned> h{0}, t{0};
    int b[1024];
    int push(const int* p, int n) {
        int k = 0;
        for (; k < n; ++k) {
            unsigned i = h.load();
            if (i - t.load() == 1024)
                break;
            b[i % 1024] = p[k];
            h.store(i + 1);
        }
        return k;
    }
    bool pop(int& x) {
        unsigned i = t.load();
        if (i == h.load())
            return false;
        x = b[i % 1024];
        t.store(i + 1);
        return true;
    }
};
Q q;
long n;
std::atomic<bool> on{true};
void eat() {
    for (bool last = false; !last;) {
        last = !on.load();
        int v;
        while (q.pop(v)) ++n;
    }
}
int main() {
    std::thread a(eat);
    int c[10] = {};
    long lost = 0;
    for (int i = 0; i < 3000; ++i) {
        lost += 10 - q.push(c, 10);
        usleep(20);
    }
    on = false;
    a.join();
    printf("%ld left behind\n", 30000 - lost - n);
}
