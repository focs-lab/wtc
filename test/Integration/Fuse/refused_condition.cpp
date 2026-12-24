// A consumer that sleeps on a condition until it is told.
//
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
//
// CHECK: error: wtc: fuse: the consumer of queue @q cannot be fused: its consumer waits in std::condition_variable::wait

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <condition_variable>
Ring<int, 64> q;
std::mutex m;
std::condition_variable cv;
bool ready = false;
long s;
void eat() {
    for (int i = 0; i < 1000;) {
        int v;
        if (q.pop(v)) {
            s += v;
            ++i;
            continue;
        }
        std::unique_lock<std::mutex> l(m);
        cv.wait(l, [] { return ready; });
        ready = false;
    }
}
int main() {
    std::thread a(eat);
    for (int i = 0; i < 1000; ++i) {
        while (!q.push(i));
        {
            std::lock_guard<std::mutex> g(m);
            ready = true;
        }
        cv.notify_one();
    }
    a.join();
    printf("%ld\n", s);
}
