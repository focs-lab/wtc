// The consumer comes to the queue, and yields, with a lock in its hands that
// its producer takes: it is on its own thread then.
//
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 499500

#include "../../Transforms/FusionReport/Inputs/ring.h"
Ring<int, 64> q;
std::mutex m;
long total;
std::atomic<bool> done{false};
bool more(int &v) {
    m.lock();
    if (q.pop(v)) return true;
    m.unlock();
    return false;
}
void eat() {
    for (;;) {
        const bool last = done.load();
        for (int v; more(v); m.unlock()) {
            total += v;
            std::this_thread::yield();
        }
        if (last) break;
    }
}
int main() {
    std::thread a(eat);
    for (int i = 0; i < 1000; ++i) {
        while (!q.push(i));
        std::lock_guard<std::mutex> g(m);
        if (total < 0) puts("no");
    }
    done = true;
    a.join();
    printf("%ld\n", total);
}
