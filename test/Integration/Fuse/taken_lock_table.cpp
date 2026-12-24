// A lock that knows its owner, taken through a table of functions, and one held
// where the consumer comes to the queue: it goes to its own thread, or back to
// its producer's, once that is let go.
//
// RUN: %wtc_cc --fuse @q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 1000 errors 0 499500

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <mutex>
#include <pthread.h>
Ring<int, 64> q;
std::atomic<int> bell{0};
std::recursive_mutex r;
pthread_mutex_t m;
int errors, done;
long s;
struct Table {
    int (*lock)(pthread_mutex_t*);
    int (*unlock)(pthread_mutex_t*);
};
const Table table{pthread_mutex_lock, pthread_mutex_unlock};
struct Bell {
    int heard = 0;
    void look() { heard = bell.load(); }
};
void eat() {
    Bell b;
    for (int n = 0; n < 1000;) {
        std::unique_lock<std::recursive_mutex> l(r);
        if (n % 2 == 0) l.unlock();
        int v;
        if (!q.pop(v)) continue;
        if (l) l.unlock();
        errors += table.lock(&m) != 0;
        s += v;
        errors += table.unlock(&m) != 0;
        while (b.heard <= n) b.look();
        ++n;
        ++done;
    }
}
int main() {
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_ERRORCHECK);
    pthread_mutex_init(&m, &a);
    std::thread t(eat);
    for (int i = 0; i < 1000; ++i) {
        while (!q.push(i));
        ++bell;
    }
    t.join();
    printf("%d errors %d %ld\n", done, errors, s);
}
