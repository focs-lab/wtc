// (f) The points-to analysis's work budget (the option work-budget): a
// class that lifts with the default budget is refused when the budget is
// spent before the sets are complete, and the remark names the budget.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-lift-locked-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s --check-prefix=DEFAULT
// RUN: wtc-opt %t.cir "--wtc-lift-locked-queues=rewrite=false work-budget=10" -o /dev/null 2>&1 | FileCheck %s
//
// DEFAULT: locked queue q_ in LQ<int> lifts
// CHECK: locked queue q_ in LQ<int> not lifted: (f) an object of LQ<int> may be reached by code the pass does not see: the points-to analysis spent its work budget of 10 steps (the option work-budget) before its sets were complete, so code the pass does not see may name anything
// CHECK-NOT: lifts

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
