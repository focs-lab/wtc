// A thread that is started and forgotten may still read the element it
// popped last when another has deleted the queue, so nothing is lent. With
// the handle joined somewhere it is lent as before.
//
// RUN: %wtc_cc -std=c++17 -O1 -DFORGOTTEN %s -o %t.forgotten 2>&1 | FileCheck %s --check-prefix=KEPT
// RUN: %t.forgotten
// RUN: %wtc_cc -std=c++17 -O1 -DUNREAD %s -o %t.unread 2>&1 | FileCheck %s --check-prefix=KEPT
// RUN: %t.unread
// RUN: %wtc_cc -std=c++17 -O1 -DBY_NEW %s -o %t.new 2>&1 | FileCheck %s --check-prefix=KEPT
// RUN: %t.new
// RUN: %wtc_cc -std=c++17 -O1 -DJOINED %s -o %t.joined 2>&1 | FileCheck %s --check-prefix=LENT
// RUN: %t.joined
// RUN: %wtc_cc -std=c++17 -O1 -DIN_ARRAY %s -o %t.array 2>&1 | FileCheck %s --check-prefix=LENT
// RUN: %t.array
//
// KEPT: the queue may be destroyed by another thread while the element is borrowed
// LENT-NOT: the queue may be destroyed by another thread
// LENT: constructor tag rewritten to spsc_inline

#include "queue.hpp"
#include <atomic>
#include <pthread.h>
#include <thread>
#include <unistd.h>

struct T {
    long v;
    long pad[15];
};
static wtc::queue<T>* q;
static std::atomic<bool> popped{false};
static std::atomic<int> wrong{0};

static void* consume(void*) {
    for (;;)
        if (auto e = q->try_pop()) {
            popped = true;
            usleep(20000);
            if (e->v != 7 || e->pad[14] != 7) ++wrong;
            return nullptr;
        }
}
static void produce() {
    T x{};
    x.v = x.pad[14] = 7;
    q->push(x);
}
static void join_nobody(pthread_t t) { pthread_join(t, nullptr); }

int main() {
    q = new wtc::queue<T>;
#if defined(FORGOTTEN) || defined(UNREAD) || defined(JOINED)
    pthread_t c;
    pthread_create(&c, nullptr, consume, nullptr);
#elif defined(IN_ARRAY)
    pthread_t c[2];
    pthread_create(&c[1], nullptr, consume, nullptr);
#else
    std::thread* c = new std::thread(consume, nullptr);
    (void)c;
#endif
    std::thread p(produce);
#if defined(JOINED)
    pthread_join(c, nullptr);
#elif defined(IN_ARRAY)
    pthread_join(c[1], nullptr);
#endif
    p.join();
    while (!popped) usleep(100);
    delete q;
    usleep(60000);
#ifdef UNREAD
    // Another thread's handle is joined; that of the consumer is not read.
    pthread_t other;
    pthread_create(&other, nullptr, [](void*) -> void* { return nullptr; }, nullptr);
    join_nobody(other);
#else
    (void)join_nobody;
#endif
    return wrong;
}
