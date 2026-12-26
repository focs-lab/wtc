// The producer takes a recursive mutex through a pointer and pushes with it
// held; the consumer, on the same thread then, would get it too, and keep
// nobody out. A call through a pointer may be of any function that comes back
// with a lock, where the program takes the address of one: a member function
// (MEMBER), handed to std::invoke (INVOKED), or the C library's (FUNCTION). A
// pointer to one that takes none is as good as ever (HARMLESS).
//
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 -DMEMBER %s -o %t.exe 2>&1 | FileCheck %s
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 -DINVOKED %s -o %t.exe 2>&1 | FileCheck %s
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 -DFUNCTION %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 -DHARMLESS %s -o %t.exe 2>&1 | FileCheck %s --check-prefix=HARMLESS
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: error: wtc: fuse: the consumer of queue @q cannot be fused: its producer takes a lock that is not seen to be let go before the push, and its consumer may take one
// HARMLESS: fuse: the consumer runs on its producer's thread
// OUT: 4950

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <functional>
#include <mutex>
#include <pthread.h>
Ring<int, 256> q;
std::recursive_mutex m;
long s;
#if defined(FUNCTION)
int (*take)(pthread_mutex_t *) = pthread_mutex_lock;
int (*let)(pthread_mutex_t *) = pthread_mutex_unlock;
#define TAKE take(m.native_handle())
#define LET let(m.native_handle())
#elif defined(HARMLESS)
struct Count {
    int n = 0;
    void up() { ++n; }
} count;
void (Count::*take)() = &Count::up;
#define TAKE (count.*take)()
#define LET TAKE
#else
void (std::recursive_mutex::*take)() = &std::recursive_mutex::lock;
void (std::recursive_mutex::*let)() = &std::recursive_mutex::unlock;
#if defined(INVOKED)
#define TAKE std::invoke(take, m)
#define LET std::invoke(let, m)
#else
#define TAKE (m.*take)()
#define LET (m.*let)()
#endif
#endif
int main() {
    std::thread consumer([] {
        for (int n = 0; n < 100; ++n) {
            int v;
            while (!q.pop(v));
            std::lock_guard<std::recursive_mutex> l(m);
            s += v;
        }
    });
    for (int i = 0; i < 100; ++i) {
        TAKE;
        while (!q.push(i));
        LET;
    }
    consumer.join();
    printf("%ld\n", s);
}
