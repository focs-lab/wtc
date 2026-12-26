// While the consumer holds a lock that may know its owner it cannot change
// threads, so it is refused where it may wait then: for a second lock, in a
// function it calls (CALLED) or that a library calls for it (CALLBACK) as well,
// for input (READ), or in a loop for what another thread says, a lock written
// by hand say (LOOP). The lock may be held still where only a branch has let it
// go (AT_TIMES). It may know its owner unless it is a std::mutex, or a
// pthread_mutex_t where the program makes none of another kind: by an attribute
// (POSIX) or as it is written (STATIC, IN_A_CLASS). So may a class of the
// program's own (WRAPPED, DERIVED). With nothing of that kind inside they are
// taken (lock_with_an_owner.cpp).
//
// What waits for a lock and is not followed at all, <threads.h> and the calls of
// <pthread.h> for readers and writers, std::shared_lock, or one that ends at a
// time, is refused before; and so is any where the consumer cannot go to its
// own thread at all.
//
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 -DCALLED %s -o %t.exe 2>&1 | FileCheck %s
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 -DCALLBACK %s -o %t.exe 2>&1 | FileCheck %s
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 -DREAD %s -o %t.exe 2>&1 | FileCheck %s
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 -DLOOP %s -o %t.exe 2>&1 | FileCheck %s
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 -DPOSIX %s -o %t.exe 2>&1 | FileCheck %s
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 -DSTATIC %s -o %t.exe 2>&1 | FileCheck %s
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 -DIN_A_CLASS %s -o %t.exe 2>&1 | FileCheck %s
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 -DAT_TIMES %s -o %t.exe 2>&1 | FileCheck %s
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 -DWRAPPED %s -o %t.exe 2>&1 | FileCheck %s
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 -DDERIVED %s -o %t.exe 2>&1 | FileCheck %s
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 -DTHREADS_H %s -o %t.exe 2>&1 | FileCheck %s --check-prefix=THREADS
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 -DRWLOCK %s -o %t.exe 2>&1 | FileCheck %s --check-prefix=THREADS
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 -DSPIN %s -o %t.exe 2>&1 | FileCheck %s --check-prefix=THREADS
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 -DREADER %s -o %t.exe 2>&1 | FileCheck %s --check-prefix=THREADS
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 -DTIMED %s -o %t.exe 2>&1 | FileCheck %s --check-prefix=THREADS
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 -DUNKNOWN %s -o %t.exe 2>&1 | FileCheck %s --check-prefix=UNKNOWN
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 -DPLAIN %s -o %t.exe 2>&1 | FileCheck %s --check-prefix=PLAIN
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: error: wtc: fuse: the consumer of queue @q cannot be fused: its consumer may wait for its producer while it holds a lock that may know its owner
// THREADS: error: wtc: fuse: the consumer of queue @q cannot be fused: its consumer takes a lock that is not seen to be let go before it comes back to the queue
// UNKNOWN: error: wtc: fuse: the consumer of queue @q cannot be fused: its consumer may wait for a lock whose holder waits for the producer, and calls code that is not known
// PLAIN: fuse: the consumer runs on its producer's thread
// OUT: 4950

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <chrono>
#include <cstdlib>
#include <mutex>
#include <shared_mutex>
#include <threads.h>
#include <unistd.h>
Ring<int, 1024> q;
std::mutex second;
long s;
std::atomic<bool> busy{false};
#if defined(PLAIN)
std::mutex first;
#elif defined(POSIX)
pthread_mutex_t first;
#elif defined(STATIC)
pthread_mutex_t first = PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP;
#elif defined(IN_A_CLASS)
struct with_one {
    int used = 1;
    pthread_mutex_t m = PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP;
    with_one() {}
} has;
#define first has.m
#elif defined(WRAPPED)
struct {
    std::recursive_mutex m;
    void lock() { m.lock(); }
    void unlock() { m.unlock(); }
} first;
#elif defined(DERIVED)
struct : std::mutex {} first;
#elif defined(THREADS_H)
mtx_t first;
#elif defined(RWLOCK)
pthread_rwlock_t first = PTHREAD_RWLOCK_INITIALIZER;
#elif defined(SPIN)
pthread_spinlock_t first;
#elif defined(READER)
std::shared_mutex first;
#elif defined(TIMED)
std::recursive_timed_mutex first;
#elif defined(UNKNOWN)
extern "C" int asks_who_it_is();
#else
std::recursive_mutex first;
#endif
void add(int v) {
    std::lock_guard<std::mutex> l(second);
    s += v;
}
void eat(int v) {
#if defined(POSIX) || defined(STATIC) || defined(IN_A_CLASS)
    pthread_mutex_lock(&first);
    add(v);
    pthread_mutex_unlock(&first);
#elif defined(THREADS_H)
    mtx_lock(&first);
    s += v;
    mtx_unlock(&first);
#elif defined(RWLOCK)
    pthread_rwlock_wrlock(&first);
    s += v;
    pthread_rwlock_unlock(&first);
#elif defined(SPIN)
    pthread_spin_lock(&first);
    s += v;
    pthread_spin_unlock(&first);
#elif defined(READER)
    std::shared_lock<std::shared_mutex> l(first);
    s += v;
#elif defined(TIMED)
    std::unique_lock<std::recursive_timed_mutex> l(first, std::chrono::seconds(50));
    s += v;
#elif defined(UNKNOWN)
    add(v + asks_who_it_is());
#elif defined(CALLED)
    std::lock_guard<std::recursive_mutex> l(first);
    add(v);
#elif defined(CALLBACK)
    std::lock_guard<std::recursive_mutex> l(first);
    int two[2] = {v, 0};
    qsort(two, 2, sizeof(int), [](const void *a, const void *) {
        if (const int x = *static_cast<const int *>(a)) add(x);
        return 0;
    });
#elif defined(AT_TIMES)
    std::unique_lock<std::recursive_mutex> l(first);
    if (v % 2) l.unlock();
    add(v);
#elif defined(READ)
    std::lock_guard<std::recursive_mutex> l(first);
    char c;
    if (read(0, &c, 1) == 1) s += v;
#elif defined(LOOP)
    std::lock_guard<std::recursive_mutex> l(first);
    for (bool free = false; !busy.compare_exchange_weak(free, true); free = false) {}
    s += v;
    busy = false;
#else
    std::lock_guard<decltype(first)> l(first);
    std::lock_guard<std::mutex> k(second);
    s += v;
#endif
}
int main() {
#if defined(POSIX)
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&first, &a);
#elif defined(THREADS_H)
    mtx_init(&first, mtx_recursive);
#endif
    std::thread consumer([] {
        for (int i = 0; i < 100; ++i) {
            int v;
            while (!q.pop(v));
            eat(v);
        }
    });
    for (int i = 0; i < 100; ++i)
        while (!q.push(i));
    consumer.join();
    printf("%ld\n", s);
}
