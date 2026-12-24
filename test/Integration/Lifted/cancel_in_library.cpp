// A shared library that cancels a thread. nm lists what a shared object
// uses with its version, pthread_cancel@GLIBC_2.34, and the pass looks for
// the plain name: the queue lifted, and the join of the cancelled consumer
// waited for ever.
//
// RUN: %clangxx -std=c++17 -shared -fPIC -DLIBRARY %s -o %t.so
// RUN: %wtc_cc --lift -std=c++17 -O1 %s %t.so -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: locked queue q_ in Q not lifted: (d) the program may cancel a thread (pthread_cancel)
// OUT: cancelled

#include <pthread.h>

void stop(pthread_t t);

#if defined(LIBRARY)
void stop(pthread_t t) { pthread_cancel(t); }
#else
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <queue>

class Q {
    std::queue<int> q_;
    std::mutex m_;
    std::condition_variable cv_;

public:
    void push(int v) {
        { std::lock_guard<std::mutex> l(m_); q_.push(v); }
        cv_.notify_one();
    }
    void pop(int& out) {
        std::unique_lock<std::mutex> l(m_);
        while (q_.empty()) cv_.wait(l);
        out = q_.front();
        q_.pop();
    }
};

static Q q;

static void* consumer(void*) {
    int v;
    for (;;) q.pop(v);
}

int main() {
    pthread_t t;
    pthread_create(&t, nullptr, consumer, nullptr);
    q.push(1);
    stop(t);
    void* r;
    pthread_join(t, &r);
    std::puts(r == PTHREAD_CANCELED ? "cancelled" : "returned");
}
#endif
