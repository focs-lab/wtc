// The consumer takes a lock whose holder waits for the producer. On the
// producer's thread it must not sit in the kernel for it.
//
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 19900

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <mutex>
Ring<int, 1024> q;
std::mutex m;
std::atomic<int> pushed{0}, holding{0};
long s;
int main() {
    std::thread consumer([] {
        for (int i = 0; i < 200; ++i) {
            int v;
            while (!q.pop(v));
            std::lock_guard<std::mutex> l(m);
            s += v;
        }
    });
    std::thread holder([] {
        for (int i = 1; i <= 200; ++i) {
            std::lock_guard<std::mutex> l(m);
            holding = i;
            while (pushed < i) std::this_thread::yield();
        }
    });
    for (int i = 0; i < 200; ++i) {
        while (holding <= i) std::this_thread::yield();
        while (!q.push(i));
        pushed = i + 1;
    }
    consumer.join();
    holder.join();
    printf("%ld\n", s);
}
