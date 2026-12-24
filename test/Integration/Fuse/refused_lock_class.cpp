// A mutex class of the program's own, with a guard of its own.
//
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
//
// CHECK: error: wtc: fuse: the consumer of queue @q cannot be fused: its consumer takes a lock that is not seen to be let go before it comes back to the queue

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <pthread.h>
struct Mutex {
    pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
    void Acquire() { pthread_mutex_lock(&m); }
    void Release() { pthread_mutex_unlock(&m); }
};
struct Hold {
    Mutex& m;
    explicit Hold(Mutex& x) : m(x) { m.Acquire(); }
    ~Hold() { m.Release(); }
};
Ring<int, 64> q;
Mutex mx;
long s, x;
void eat() {
    for (int i = 0; i < 1000; ++i) {
        int v;
        while (!q.pop(v));
        Hold h(mx);
        s += v;
    }
}
int main() {
    std::thread a(eat);
    for (int i = 0; i < 1000; ++i) {
        bool ok;
        {
            Hold h(mx);
            ++x;
            ok = q.push(i);
        }
        if (!ok)
            --i;
    }
    a.join();
    printf("%ld\n", s);
}
