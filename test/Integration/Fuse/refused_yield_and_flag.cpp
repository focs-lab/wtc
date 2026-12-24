// A wait that yields after some tries, if a flag that nobody sets says so
// too, and one in a destructor, after the last look at the queue.
//
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
//
// CHECK: error: wtc: fuse: the consumer of queue @q cannot be fused: its consumer waits in a loop for what another thread says

#include "../../Transforms/FusionReport/Inputs/ring.h"
Ring<int, 64> q;
std::atomic<int> bell{0};
bool polite = false;
long s;
struct Last {
    ~Last() {
        int tries = 0;
        while (bell.load() != 1000)
            if (++tries > 100 && polite) std::this_thread::yield();
    }
};
void eat() {
    Last last;
    for (int i = 0; i < 1000; ++i) {
        int v;
        while (!q.pop(v));
        s += v;
    }
}
int main() {
    std::thread a(eat);
    for (int i = 0; i < 1000; ++i) {
        while (!q.push(i));
        ++bell;
    }
    a.join();
    printf("%ld\n", s);
}
