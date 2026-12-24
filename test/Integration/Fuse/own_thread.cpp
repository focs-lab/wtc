// The consumer goes on being on its own thread, whichever runs it: by its id,
// by its name, by what it sets of it.
//
// RUN: %wtc_cc --fuse orders --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 1000 times on its thread, producer and consumer

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <pthread.h>
#include <thread>
Ring<int, 64> orders;
int main() {
    pthread_setname_np(pthread_self(), "producer");
    long own = 0;
    char theirs[16] = "";
    std::atomic<std::thread::id> id{};
    std::thread t([&] {
        for (int i = 0; i < 1000; ++i) {
            int v;
            while (!orders.pop(v));
            const std::thread::id me = std::this_thread::get_id();
            if (i == 0)
                id = me;
            own += me == id.load();
            pthread_setname_np(pthread_self(), "consumer");
        }
        pthread_getname_np(pthread_self(), theirs, sizeof theirs);
    });
    for (int i = 0; i < 1000; ++i)
        while (!orders.push(i));
    const std::thread::id its = t.get_id();
    t.join();
    own *= id.load() == its;
    char mine[16];
    pthread_getname_np(pthread_self(), mine, sizeof mine);
    printf("%ld times on its thread, %s and %s\n", own, mine, theirs);
}
