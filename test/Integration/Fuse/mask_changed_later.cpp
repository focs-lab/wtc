// The producer holds back a signal after its first pushes. That is not a
// signal's handler: a consumer that waits is still taken to its own thread.
//
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 4498500

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <csignal>
Ring<int, 64> q;
std::atomic<int> pushed{0};
struct Word {
    int is = 0;
    void look() { is = pushed.load(); }
};
long s;
int main() {
    std::thread consumer([] {
        Word w;
        for (int i = 0; i < 3000; ++i) {
            int v;
            while (!q.pop(v));
            while (i % 1000 == 500 && w.is <= i) w.look();
            s += v;
        }
    });
    sigset_t x;
    sigemptyset(&x);
    sigaddset(&x, SIGUSR1);
    for (int i = 0; i < 3000; ++i) {
        if (i == 100) pthread_sigmask(SIG_BLOCK, &x, nullptr);
        while (!q.push(i));
        ++pushed;
    }
    consumer.join();
    printf("%ld\n", s);
}
