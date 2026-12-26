// A signal that is sent to one thread. The handler could find the consumer at
// work on its producer's thread, and wait for it.
//
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 -DHOW=0 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 -DHOW=1 %s -o %t.exe 2>&1 | FileCheck %s --check-prefix=ADDRESS
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 -DHOW=2 %s -o %t.exe 2>&1 | FileCheck %s --check-prefix=KEPT
//
// CHECK: error: wtc: fuse: the consumer of queue @q cannot be fused: the program calls pthread_sigqueue, which may be meant for one thread
// ADDRESS: cannot be fused: the program takes the address of pthread_kill, which
// KEPT: cannot be fused: the program keeps the address of pthread_kill, which

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <csignal>
#include <pthread.h>
Ring<int, 64> q;
#if HOW == 2
int (*const volatile kept[])(pthread_t, int) = {pthread_kill};
#endif
int main() {
#if HOW == 0
    pthread_sigqueue(pthread_self(), SIGUSR1, sigval{});
#elif HOW == 1
    int (*volatile send)(pthread_t, int) = pthread_kill;
    send(pthread_self(), SIGUSR1);
#else
    kept[0](pthread_self(), SIGUSR1);
#endif
    long s = 0;
    std::thread consumer([&] {
        for (int i = 0; i < 1000; ++i) {
            int v;
            while (!q.pop(v));
            s += v;
        }
    });
    for (int i = 0; i < 1000; ++i)
        while (!q.push(i));
    consumer.join();
    printf("%ld\n", s);
}
