// The consumer takes a lock whose holder waits for the producer, and the lock
// knows its owner, so it is to be let go by the thread that took it. It slept
// in the kernel on the producer's thread, for ever. Now it goes to its own
// thread first and takes the lock there. A lock that is waited for till a
// time comes, and one of readers, the pass does not follow and refuses
// (refused_lock_under_owned.cpp): from the third on what the library would
// call for them is called by name, for the calls the pass does not see. The
// last is a lock class of the program's own around a recursive one.
//
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 -DLOCK=0 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe 2>&1 | FileCheck %s --check-prefix=OUT
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 -DLOCK=1 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe 2>&1 | FileCheck %s --check-prefix=OUT
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 -DLOCK=2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe 2>&1 | FileCheck %s --check-prefix=OUT
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 -DLOCK=3 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe 2>&1 | FileCheck %s --check-prefix=OUT
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 -DLOCK=4 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe 2>&1 | FileCheck %s --check-prefix=OUT
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 -DLOCK=5 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe 2>&1 | FileCheck %s --check-prefix=OUT
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 -DLOCK=6 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe 2>&1 | FileCheck %s --check-prefix=OUT
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 -DLOCK=7 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe 2>&1 | FileCheck %s --check-prefix=OUT
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 -DLOCK=8 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe 2>&1 | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT-NOT: has not come back
// OUT: 19900

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <cerrno>
#include <cstdlib>
#include <ctime>
#include <mutex>
#include <shared_mutex>
Ring<int, 1024> q;
std::atomic<int> pushed{0}, holding{0};
long s;
#if LOCK == 0
std::recursive_mutex m;
#define TAKE std::lock_guard<std::recursive_mutex> l(m)
#elif LOCK == 1
std::shared_mutex m;
#define TAKE std::unique_lock<std::shared_mutex> l(m)
#elif LOCK == 8
struct Own {
    std::recursive_mutex m;
    void lock() { m.lock(); }
    void unlock() { m.unlock(); }
} m;
#define TAKE std::lock_guard<Own> l(m)
#else
// Declared as if by the system: the consumer of a program that calls code
// nobody knows is not asked to change threads.
#line 1 "/usr/include/pthread.h"
extern "C" {
int wtc_fuse_mutex_timedlock(pthread_mutex_t *, const timespec *);
int wtc_fuse_mutex_clocklock(pthread_mutex_t *, clockid_t, const timespec *);
int wtc_fuse_mutex_unlock(pthread_mutex_t *);
int wtc_fuse_rwlock_rdlock(pthread_rwlock_t *);
int wtc_fuse_rwlock_timedwrlock(pthread_rwlock_t *, const timespec *);
int wtc_fuse_rwlock_clockrdlock(pthread_rwlock_t *, clockid_t, const timespec *);
int wtc_fuse_rwlock_unlock(pthread_rwlock_t *);
}
#line 69 "lock_with_an_owner.cpp"
extern std::atomic<long> missed;
#if LOCK == 2 || LOCK == 5 || LOCK == 6
std::shared_mutex m;
pthread_rwlock_t *raw = static_cast<pthread_rwlock_t *>(m.native_handle());
#define LEAVE wtc_fuse_rwlock_unlock(raw)
#else
std::recursive_timed_mutex m;
pthread_mutex_t *raw = m.native_handle();
#define LEAVE wtc_fuse_mutex_unlock(raw)
#endif
struct by_name {
    int r;
    by_name() {
        timespec t;
        clock_gettime(LOCK == 4 || LOCK == 6 ? CLOCK_MONOTONIC : CLOCK_REALTIME, &t);
        t.tv_sec += 50;
#if LOCK == 2
        r = wtc_fuse_rwlock_rdlock(raw);
#elif LOCK == 3
        t.tv_nsec = -1;   // no time: said where it would have to wait
        r = wtc_fuse_mutex_timedlock(raw, &t);
        t.tv_nsec = 0;
        if (r == EINVAL) r = wtc_fuse_mutex_timedlock(raw, &t);
#elif LOCK == 4
        r = wtc_fuse_mutex_clocklock(raw, CLOCK_MONOTONIC, &t);
#elif LOCK == 5
        r = wtc_fuse_rwlock_timedwrlock(raw, &t);
#elif LOCK == 6
        r = wtc_fuse_rwlock_clockrdlock(raw, CLOCK_MONOTONIC, &t);
#elif LOCK == 7   // gives up in time, and says so: the holder waits for that once
        t.tv_sec -= 50;
        r = wtc_fuse_mutex_timedlock(raw, &t);
        if (r == ETIMEDOUT) ++missed;
#endif
        if (r && LOCK != 7) std::abort();
    }
    ~by_name() { if (!r && LEAVE) std::abort(); }
};
#define TAKE by_name l
#endif
std::atomic<long> missed{0};
int main() {
    std::thread consumer([] {
        for (int i = 0; i < 200; ++i) {
            int v;
            while (!q.pop(v));
            TAKE;
            s += v;
        }
    });
    std::thread holder([] {
        for (int i = 1; i <= 200; ++i) {
            std::lock_guard<decltype(m)> l(m);
            holding = i;
            while (pushed < i || (LOCK == 7 && !missed)) std::this_thread::yield();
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
