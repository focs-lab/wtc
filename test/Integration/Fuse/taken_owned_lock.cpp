// A consumer at long work under locks that know their owner, and one that waits
// for its producer after them: it is taken away, but not while it holds one.
// Let go by another thread, the one says so and stays locked, and the other
// lets go of a reader that is not there.
//
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 100 errors 0

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <pthread.h>
#include <shared_mutex>
Ring<int, 64> q;
std::atomic<int> bell{0};
pthread_mutex_t m;
std::shared_mutex shared;
int errors, done;
struct Bell {
    int heard = 0;
    void look() { heard = bell.load(); }
};
void work() {
    volatile unsigned x = 0;
    for (int i = 0; i < 20000000; ++i) x = x + 1;
}
void eat() {
    Bell b;
    for (int i = 0; i < 100; ++i) {
        int v;
        while (!q.pop(v));
        errors += pthread_mutex_lock(&m) != 0;
        if (i < 4) work();
        errors += pthread_mutex_unlock(&m) != 0;
        {
            std::unique_lock<std::shared_mutex> l(shared);
            if (i < 4) work();
        }
        while (b.heard <= i) b.look();
        ++done;
    }
}
void feed() {
    for (int i = 0; i < 100; ++i) {
        while (!q.push(i));
        ++bell;
    }
}
int main() {
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_ERRORCHECK);
    pthread_mutex_init(&m, &a);
    std::thread t(eat);
    feed();
    t.join();
    errors += pthread_mutex_destroy(&m) != 0;  // it is not locked
    printf("%d errors %d\n", done, errors);
}
