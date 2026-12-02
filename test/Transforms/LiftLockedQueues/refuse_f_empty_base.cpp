// (f) through an empty base: a member function of an empty CRTP base hands
// the derived object, which holds the queue, to code the pass does not see
// (ext has no body here). ClangIR's record of Holder leaves the empty base
// out of its members; an empty class's member functions take any object,
// so the call's `this` is Holder's object and the queue reaches ext.
// Before, the filter looked for the base among Holder's members, found the
// queue's at offset 0, and the queue lifted.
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
template <class D> struct Publish {
    __attribute__((noinline)) void publish() const { ext(static_cast<const D *>(this)); }
};
struct Holder : Publish<Holder> {
    LQ<int> q;
};
int main() {
    Holder h;
    h.publish();
    h.q.push(1);
    int v;
    h.q.pop(v);
    return v;
}
