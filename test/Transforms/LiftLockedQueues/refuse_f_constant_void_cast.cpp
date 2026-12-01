// (f) through a constant reached by a cast through void *: a constant whose
// empty base's member function hands `this` to code the pass does not see,
// reached by a static_cast through void * (valid: a standard-layout object
// and its first base subobject are pointer-interconvertible,
// [basic.compound]). The constant holds the queue's address. An empty
// class's member functions take any object, a constant too, so the queue
// reaches ext. Before, a conversion made no object in a constant, nothing
// recorded the base, and the queue lifted.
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
LQ<int> gq;
struct Holder : Hand {
    LQ<int> *q;
};
constexpr Holder h{{}, &gq};
int main() {
    static_cast<const Hand *>(static_cast<const void *>(&h))->hand();
    gq.push(1);
    int v;
    gq.pop(v);
    return v;
}
