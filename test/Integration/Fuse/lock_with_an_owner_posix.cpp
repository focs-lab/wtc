// lock_with_an_owner.cpp with the kinds of a pthread_mutex_t that know their
// owner: one that checks for errors, one that tells of an owner that died,
// and one that lends its holder a priority. What the calls return is what
// they return on a thread; one whose owner died is taken all the same.
//
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe 2>&1 | FileCheck %s --check-prefixes=OUT,NONE
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 -DROBUST %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe 2>&1 | FileCheck %s --check-prefixes=OUT,ONE
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 -DINHERIT %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe 2>&1 | FileCheck %s --check-prefixes=OUT,NONE
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT-NOT: has not come back
// OUT: 19900 errors 0
// NONE-SAME: died 0
// ONE-SAME: died 1

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <cerrno>
#include <cstdlib>
#include <pthread.h>
Ring<int, 1024> q;
pthread_mutex_t m;
std::atomic<int> pushed{0}, holding{0};
long s;
int errors, died;
int main() {
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
#if defined(ROBUST)
    pthread_mutexattr_setrobust(&a, PTHREAD_MUTEX_ROBUST);
#elif defined(INHERIT)
    pthread_mutexattr_setprotocol(&a, PTHREAD_PRIO_INHERIT);
#else
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_ERRORCHECK);
#endif
    pthread_mutex_init(&m, &a);
    std::thread consumer([] {
        for (int i = 0; i < 200; ++i) {
            int v;
            while (!q.pop(v));
            const int r = pthread_mutex_lock(&m);
            if (r == EOWNERDEAD) ++died, errors += pthread_mutex_consistent(&m) != 0;
            else errors += r != 0;
            s += v;
            errors += pthread_mutex_unlock(&m) != 0;
        }
    });
    std::thread holder([] {
        for (int i = 1; i <= 200; ++i) {
#if defined(ROBUST)
            if (i == 200) {  // dies with it
                if (pthread_mutex_lock(&m)) std::abort();
                holding = i;
                while (pushed < i) std::this_thread::yield();
                return;
            }
#endif
            if (pthread_mutex_lock(&m)) std::abort();
            holding = i;
            while (pushed < i) std::this_thread::yield();
            if (pthread_mutex_unlock(&m)) std::abort();
        }
    });
    for (int i = 0; i < 200; ++i) {
        while (holding <= i) std::this_thread::yield();
        while (!q.push(i));
        pushed = i + 1;
    }
    consumer.join();
    holder.join();
    errors += pthread_mutex_destroy(&m) != 0;  // it is not locked
    printf("%ld errors %d died %d\n", s, errors, died);
}
