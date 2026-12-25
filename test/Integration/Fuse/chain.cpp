// Three queues in a row, a class of one's own, a wtc::queue and the first
// again, and all four stages on the first's thread. One stage waits for a word
// the first says after its push, and goes to its own thread with that, while
// those behind it go on.
//
// RUN: %wtc_cc --fuse @a --fuse @b,@c --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
// RUN: not %wtc_cc --fuse @a,@a --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.twice.exe 2>&1 | FileCheck %s --check-prefix=TWICE
//
// CHECK: fuse: the consumers run on their producers' threads
// TWICE: error: wtc: fuse: a queue is named twice, by @a
// OUT: 499500 1000 0

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include "queue.hpp"
Ring<int, 64> a, c;
wtc::queue<int> b;
std::atomic<int> bell{0};
std::thread::id ids[3];
long s;
int n, wrong;
struct Bell {
    int heard = 0;
    void look() { heard = bell.load(); }
};
void first() {
    Bell w;
    ids[0] = std::this_thread::get_id();
    for (int i = 0; i < 1000; ++i) {
        int v;
        while (!a.pop(v));
        if (i % 100 == 0)
            while (w.heard <= i) w.look();
        b.push(v);
        wrong += ids[0] != std::this_thread::get_id();
    }
}
void second() {
    ids[1] = std::this_thread::get_id();
    for (int i = 0; i < 1000;) {
        int v;
        if (!b.try_pop(v)) continue;
        ++i;
        while (!c.push(v)) std::this_thread::yield();
        wrong += ids[1] != std::this_thread::get_id();
    }
}
void third() {
    ids[2] = std::this_thread::get_id();
    while (n < 1000) {
        int v;
        if (c.pop(v)) s += v, ++n;
        wrong += ids[2] != std::this_thread::get_id();
    }
}
int main() {
    std::thread x(first), y(second), z(third);
    for (int i = 0; i < 1000; ++i) {
        while (!a.push(i));
        ++bell;
    }
    x.join();
    y.join();
    z.join();
    printf("%ld %d %d\n", s, n, wrong);
}
