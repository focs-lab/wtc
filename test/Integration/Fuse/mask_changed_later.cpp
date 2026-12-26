// The producer holds back a signal after its first pushes, by a call that
// nobody looks at. That is not a signal's handler: a consumer that waits is
// still taken to its own thread, and so is one that takes a recursive mutex,
// which another thread than took it would not let go of, and not say so.
//
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 4498500 half done 0

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <csignal>
#include <mutex>
Ring<int, 64> q;
std::atomic<int> pushed{0};
struct Word {
    int is = 0;
    void look() { is = pushed.load(); }
};
long s, from, to;
int half;
std::recursive_mutex m;
int main() {
    std::thread consumer([] {
        Word w;
        for (int i = 0; i < 3000; ++i) {
            int v;
            while (!q.pop(v));
            while (i % 1000 == 500 && w.is <= i) w.look();
            s += v;
            if (i < 2000) continue;
            std::lock_guard<std::recursive_mutex> l(m);
            half += from != to;
            ++from;
            while (i < 2999 && q.pop(v)) s += v, ++i;
            ++to;
        }
    });
    for (int i = 0; i < 3000; ++i) {
        if (i == 100) sighold(SIGUSR1);
        while (!q.push(i));
        ++pushed;
        if (i < 2000 || i % 4) continue;
        std::lock_guard<std::recursive_mutex> l(m);
        half += from != to;
        ++from, ++to;
    }
    consumer.join();
    printf("%ld half done %d\n", s, half);
}
