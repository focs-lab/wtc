// An element whose destructor pops from another of the program's queues:
// an actor drains its mailbox when its last reference goes, which is when
// the next actor is assigned over it, in a pop of the run queue. The
// runtime ran the assignment with the popped cell still held, and one
// thread has one hazard slot for pops: the inner pop let go of the outer
// one's cell, which was freed under it (shim/lifted.hpp, pop_then_assign).
// It showed in one run of three, hence four.
//
// RUN: %wtc_cc --lift -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe | FileCheck %s --check-prefix=OUT
// RUN: %t.exe | FileCheck %s --check-prefix=OUT
// RUN: %t.exe | FileCheck %s --check-prefix=OUT
// RUN: %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK-DAG: locked queue q_ in Q<int> lifted (
// CHECK-DAG: locked queue q_ in Q<std::shared_ptr<Actor>> lifted (
// OUT: dead 200000 drained 600000 bad 0

#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <memory>
#include <mutex>
#include <queue>
#include <thread>
#include <unistd.h>
#include <vector>

template <class T>
class Q {
    std::queue<T> q_;
    std::mutex m_;
    std::condition_variable cv_;

public:
    void push(T v) {
        { std::lock_guard<std::mutex> l(m_); q_.push(std::move(v)); }
        cv_.notify_one();
    }
    bool try_pop(T& out) {
        std::lock_guard<std::mutex> l(m_);
        if (q_.empty()) return false;
        out = std::move(q_.front());
        q_.pop();
        return true;
    }
    void pop(T& out) {
        std::unique_lock<std::mutex> l(m_);
        while (q_.empty()) cv_.wait(l);
        out = std::move(q_.front());
        q_.pop();
    }
};

std::atomic<long> drained{0}, dead{0}, bad{0};

struct Actor {
    unsigned magic = 0xfeedface;
    int id;
    Q<int> inbox;
    explicit Actor(int i) : id(i) { inbox.push(1); inbox.push(2); }
    ~Actor() {
        int m = 0;
        while (inbox.try_pop(m)) drained += m;
        if (id % 5000 == 0) usleep(50000);  // others go on, and segments are freed
        if (magic != 0xfeedface) ++bad;
        magic = 0;
        ++dead;
    }
};

constexpr int kProducers = 2, kConsumers = 4, kActors = 100000;
Q<std::shared_ptr<Actor>> ready;

int main() {
    std::vector<std::thread> producers, consumers;
    for (int p = 0; p < kProducers; ++p)
        producers.emplace_back([p] { for (int i = 0; i < kActors; ++i) ready.push(std::make_shared<Actor>(i + p)); });
    for (int c = 0; c < kConsumers; ++c)
        consumers.emplace_back([] {
            std::shared_ptr<Actor> a;
            for (;;) {
                ready.pop(a);
                if (!a) break;
            }
        });
    for (auto& t : producers) t.join();
    for (int c = 0; c < kConsumers; ++c) ready.push(nullptr);
    for (auto& t : consumers) t.join();
    std::printf("dead %ld drained %ld bad %ld\n", dead.load(), drained.load(), bad.load());
}
