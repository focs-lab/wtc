// A wait that asks the clock and idles by a virtual call: neither ends it.
//
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
//
// CHECK: error: wtc: fuse: the consumer of queue @q cannot be fused: its consumer waits in a loop for what another thread says

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <chrono>
Ring<int, 64> q;
std::atomic<int> bell{0};
long s;
struct Idle {
    virtual ~Idle() = default;
    virtual void idle() = 0;
};
struct Busy final : Idle {
    void idle() override { __builtin_ia32_pause(); }
};
Idle* how = new Busy;
void eat() {
    const auto late = std::chrono::steady_clock::now() + std::chrono::minutes(1);
    for (int i = 0; i < 1000; ++i) {
        int v;
        while (!q.pop(v));
        while (bell.load() == i) {
            how->idle();
            if (std::chrono::steady_clock::now() > late) puts("late");
        }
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
