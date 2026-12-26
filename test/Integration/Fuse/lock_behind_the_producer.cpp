// The consumer takes a lock whose holder waits for the producer, with another
// in its hands that knows its owner. On the producer's thread it must not sit
// in the kernel for it, and it lets both go on the thread that took them.
//
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: bash -c 'for kind in 0 1 2 3 4 5 6 7 8 9; do timeout 60 %t.exe $kind || exit 1; done' | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT-COUNT-10: 19900 errors 0

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <cstdlib>
#include <functional>
#include <mutex>
#include <pthread.h>
#include <shared_mutex>
#include <threads.h>
Ring<int, 1024> q;
std::atomic<int> pushed{0}, holding{0};
std::mutex plain, inherits;
std::recursive_mutex recursive;
std::timed_mutex timed;
std::shared_mutex shared;
pthread_spinlock_t spin;
mtx_t c;
pthread_mutex_t checks, robust, outer;
long s;
std::atomic<int> errors{0};

struct Way {
    std::function<void()> lock, unlock;
};
void ok(int r) { errors += r != 0; }
const Way ways[] = {
    {[] { plain.lock(); }, [] { plain.unlock(); }},
    {[] { inherits.lock(); }, [] { inherits.unlock(); }},
    {[] { recursive.lock(); }, [] { recursive.unlock(); }},
    {[] { if (!timed.try_lock_for(std::chrono::milliseconds(1))) timed.lock(); }, [] { timed.unlock(); }},
    {[] { shared.lock(); }, [] { shared.unlock(); }},
    {[] { pthread_spin_lock(&spin); }, [] { pthread_spin_unlock(&spin); }},
    {[] { ok(mtx_lock(&c)); }, [] { ok(mtx_unlock(&c)); }},
    {[] { ok(pthread_mutex_lock(&checks)); }, [] { ok(pthread_mutex_unlock(&checks)); }},
    {[] { ok(pthread_mutex_lock(&robust)); }, [] { ok(pthread_mutex_unlock(&robust)); }},
    {[] { while (!plain.try_lock()) std::this_thread::yield(); }, [] { plain.unlock(); }},
};
void init(pthread_mutex_t *m, int type, int protocol, int lives) {
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, type);
    pthread_mutexattr_setprotocol(&a, protocol);
    pthread_mutexattr_setrobust(&a, lives);
    pthread_mutex_init(m, &a);
}
int main(int, char **argv) {
    init(inherits.native_handle(), PTHREAD_MUTEX_NORMAL, PTHREAD_PRIO_INHERIT, PTHREAD_MUTEX_STALLED);
    init(&checks, PTHREAD_MUTEX_ERRORCHECK, PTHREAD_PRIO_NONE, PTHREAD_MUTEX_STALLED);
    init(&outer, PTHREAD_MUTEX_ERRORCHECK, PTHREAD_PRIO_NONE, PTHREAD_MUTEX_STALLED);
    init(&robust, PTHREAD_MUTEX_NORMAL, PTHREAD_PRIO_NONE, PTHREAD_MUTEX_ROBUST);
    pthread_spin_init(&spin, PTHREAD_PROCESS_PRIVATE);
    mtx_init(&c, mtx_plain);
    const Way &way = ways[std::atoi(argv[1])];
    std::thread consumer([&] {
        for (int i = 0; i < 200; ++i) {
            int v;
            while (!q.pop(v));
            if (i % 2) ok(pthread_mutex_lock(&outer));
            way.lock();
            s += v;
            way.unlock();
            if (i % 2) ok(pthread_mutex_unlock(&outer));
        }
    });
    std::thread holder([&] {
        for (int i = 1; i <= 200; ++i) {
            way.lock();
            holding = i;
            while (pushed < i) std::this_thread::yield();
            way.unlock();
        }
    });
    for (int i = 0; i < 200; ++i) {
        while (holding <= i) std::this_thread::yield();
        while (!q.push(i));
        pushed = i + 1;
    }
    consumer.join();
    holder.join();
    printf("%ld errors %d\n", s, errors.load());
}
