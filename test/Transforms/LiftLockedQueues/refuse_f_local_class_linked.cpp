// (f) with a class local to an inline function and a file linked with the
// module (docs/lifting.md, "The outside calls a virtual function only on an
// object of its class"): L has vague linkage, so the linked file, which
// names L::g, has code for L, may make its own L and call g() on it; g()
// stores the queue's address into the object, which that file reads. With
// a file linked, what the outside makes still reaches g()'s object and the
// queue is refused. Before, L was taken for a class only this module has
// code for by its name, and the queue lifted.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: echo _ZZ4makevEN1L1gEv > %t.names
// RUN: wtc-opt %t.cir "--wtc-lift-locked-queues=rewrite=false named-elsewhere=%t.names" -o /dev/null 2>&1 | FileCheck %s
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

LQ<int> gq;
struct Base { virtual ~Base() = default; virtual void g() = 0; const void *seen = nullptr; };
inline Base *make() {
    struct L : Base { void g() override { seen = &gq; } };
    static L l;
    return &l;
}
int main() {
    make()->g();
    gq.push(1);
    int v;
    gq.pop(v);
    return v;
}
