// (f) through a repeated empty base: Holder has two subobjects of the empty
// class A, B's at offset 0 and C's at offset 1, inside the location that
// begins at 0. The one reached through C hands its `this`, the object that
// holds the queue, to code the pass does not see (ext has no body here).
// An empty class's member functions take any object, so the queue reaches
// ext. Before, the filter looked for A at the location's offset, 0, found
// only B's subobject there in the recorded conversions, and the queue
// lifted.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-lift-locked-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s
// CHECK: locked queue q_ in LQ<int> not lifted: (f)
#include <condition_variable>
#include <mutex>
#include <queue>

template <class T> class LQ {
    std::queue<T> q_;
    std::mutex m_;
    std::condition_variable cv_;

public:
    void push(T v) {
        { std::lock_guard<std::mutex> l(m_); q_.push(std::move(v)); }
        cv_.notify_one();
    }
    void pop(T& out) {
        std::unique_lock<std::mutex> l(m_);
        cv_.wait(l, [&] { return !q_.empty(); });
        out = std::move(q_.front());
        q_.pop();
    }
};

extern "C" void ext(const void *);
struct Hand {
    __attribute__((noinline)) void hand() const { ext(this); }
};
struct A : Hand {};
struct B : A {};
struct C : A {};
struct Holder : B, C {
    LQ<int> q;
};
int main() {
    Holder h;
    static_cast<const C &>(h).hand();
    h.q.push(1);
    int v;
    h.q.pop(v);
    return v;
}
