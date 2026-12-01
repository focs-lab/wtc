// (f) A node merged away while the solver passes its delta on: late()
// makes b's cursor point into b itself or to h, which holds the queue's
// address, and the byte stride in step() collapses b while the solver is
// passing on the cycle contents(b.cur) -> tmp -> contents(b.cur). The
// cycle's representative is merged away mid-way, and its successor sink,
// handed to inspect (no body here), must still get h: the class is
// refused. When the merged node took the delta for passed on and the
// successor never got it, the class lifted.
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

extern "C" void inspect(void *);
struct Buf { long pad; char *cur; };
struct H { LQ<int> *q; };
Buf b;
H h;
int other;
char *sink;
__attribute__((noinline)) void late(bool c) {
    char *p = reinterpret_cast<char *>(&h);
    if (c) p = reinterpret_cast<char *>(&b.pad);
    b.cur = p;
}
__attribute__((noinline)) void step(bool c, long *lp) {
    char *tmp = b.cur;
    if (c) tmp = reinterpret_cast<char *>(lp);
    b.cur = tmp--;
}
__attribute__((noinline)) void use() {
    sink = b.cur;
    inspect(sink);
}
int main(int argc, char **) {
    LQ<int> q;
    h.q = &q;
    b.cur = reinterpret_cast<char *>(&other);
    step(argc > 2, nullptr);
    late(argc > 1);
    use();
    q.push(1);
    int v;
    q.pop(v);
    return v;
}
