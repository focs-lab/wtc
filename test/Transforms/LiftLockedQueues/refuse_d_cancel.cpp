// (d) std::condition_variable::wait is a cancellation point where the
// library's threads are POSIX's, and the substitute's wait is none: a
// program that cancels a thread asleep in a pop waited for it for ever. A
// class with no wait lifts all the same.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-lift-locked-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s
//
// CHECK-DAG: locked queue q_ in Waits not lifted: (d) the program may cancel a thread (pthread_cancel), and the substitute's waits are no cancellation points
// CHECK-DAG: locked queue q_ in Tries lifts

#include <condition_variable>
#include <mutex>
#include <pthread.h>
#include <queue>

class Waits {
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

class Tries {
    std::queue<int> q_;
    std::mutex m_;

public:
    void push(int v) { std::lock_guard<std::mutex> l(m_); q_.push(v); }
    bool try_pop(int& out) {
        std::lock_guard<std::mutex> l(m_);
        if (q_.empty()) return false;
        out = q_.front();
        q_.pop();
        return true;
    }
};

Waits waits;
Tries tries;

void* consumer(void*) {
    int v;
    for (;;) waits.pop(v);
}

int main() {
    pthread_t t;
    pthread_create(&t, nullptr, consumer, nullptr);
    waits.push(1);
    tries.push(1);
    int v = 0;
    tries.try_pop(v);
    pthread_cancel(t);
    pthread_join(t, nullptr);
    return v - 1;
}
