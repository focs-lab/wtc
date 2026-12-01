// The option explain prints what the points-to analysis did for a class's
// query: its work, what collapsed objects, where the sets that hold
// "anything" are. It decides nothing: the class lifts as without it.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir "--wtc-lift-locked-queues=rewrite=false explain=true" -o /dev/null 2>&1 | FileCheck %s
//
// CHECK: points-to: explain steps {{[0-9]+}} (applied {{[0-9]+}}, propagated {{[0-9]+}}, scanned {{[0-9]+}}), nodes {{[0-9]+}}, locations {{[0-9]+}}, widened 0, holding anything {{[0-9]+}}, collapsed {{[0-9]+}}, stopped 0, budget spent 0
// CHECK: points-to: explain collapsed vtables 0
// CHECK: locked queue q_ in LQ<int> lifts

#include <condition_variable>
#include <mutex>
#include <queue>

template <class T> class LQ {
    std::queue<T> q_;
    std::mutex m_;
    std::condition_variable cv_;

public:
    void push(T v) {
        {
            std::lock_guard<std::mutex> l(m_);
            q_.push(v);
        }
        cv_.notify_one();
    }
    void pop(T &out) {
        std::unique_lock<std::mutex> l(m_);
        cv_.wait(l, [&] { return !q_.empty(); });
        out = q_.front();
        q_.pop();
    }
};

int main() {
    LQ<int> q;
    int v;
    q.push(1);
    q.pop(v);
    return v;
}
