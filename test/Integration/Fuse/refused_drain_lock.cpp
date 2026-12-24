// The consumer empties the queue with a lock held: it would go back to the
// producer with it.
//
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
//
// CHECK: error: wtc: fuse: the consumer of queue @q cannot be fused: its consumer comes to the queue with a lock held

#include "../../Transforms/FusionReport/Inputs/ring.h"
Ring<int, 64> q;
std::mutex m;
long total;
std::atomic<bool> done{false};
void eat() {
    for (;;) {
        bool d = done.load();
        {
            std::lock_guard<std::mutex> g(m);
            int v;
            while (q.pop(v)) total += v;
        }
        if (d)
            break;
        std::this_thread::yield();
    }
}
int main() {
    std::thread a(eat);
    for (int i = 0; i < 1000; ++i) {
        while (!q.push(i));
        if (i % 100 == 0) {
            std::lock_guard<std::mutex> g(m);
            if (total < 0)
                puts("no");
        }
    }
    done = true;
    a.join();
    printf("%ld\n", total);
}
