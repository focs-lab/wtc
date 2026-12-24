// size() compared with nothing asks only whether the queue is empty, and
// lifts as empty() does: ==, !=, <, > and >= with 0 or 1 on either side,
// and the count taken for a bool. A count used for anything else, or cut
// to fewer bits before it is compared, refuses as before.
//
// RUN: %wtc_cc --lift -DWTC_CHECK -std=c++17 -O1 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK-DAG: locked queue q_ in Q<0> lifted (
// CHECK-DAG: locked queue q_ in Q<1> lifted (
// CHECK-DAG: locked queue q_ in Q<2> lifted (
// CHECK-DAG: locked queue q_ in Q<3> lifted (
// CHECK-DAG: locked queue q_ in Q<4> lifted (
// CHECK-DAG: locked queue q_ in Q<5> not lifted: (d) Q<5>::try_pop reads size()
// CHECK-DAG: locked queue q_ in Q<6> not lifted: (d) Q<6>::try_pop reads size()
// CHECK-DAG: locked queue q_ in Q<7> not lifted: (a) Q<7>::try_pop checks and takes the front in a form other than try-pop
// CHECK-DAG: locked queue q_ in W lifted (
// OUT: 3 3 3 3 3 2 3 0 500500

#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <queue>
#include <thread>

template <int K>
class Q {
    std::queue<int> q_;
    std::mutex m_;

public:
    void push(int v) {
        std::lock_guard<std::mutex> l(m_);
        q_.push(v);
    }
    bool try_pop(int& out);
};
#define TRY_POP(K, COND)                     \
    template <> bool Q<K>::try_pop(int& out) { \
        std::lock_guard<std::mutex> l(m_);   \
        if (COND) return false;              \
        out = q_.front();                    \
        q_.pop();                            \
        return true;                         \
    }
TRY_POP(0, q_.size() == 0)
TRY_POP(1, !(q_.size() > 0))
TRY_POP(2, q_.size() < 1)
TRY_POP(3, !q_.size())
TRY_POP(4, 0 == q_.size())
TRY_POP(5, q_.size() < 2)                          // keeps the last one
TRY_POP(6, static_cast<unsigned char>(q_.size()) == 0)  // 256 is none
TRY_POP(7, q_.size() != 0)                         // the wrong way round

class W {
    std::queue<int> q_;
    std::mutex m_;
    std::condition_variable c_;

public:
    void push(int v) {
        { std::lock_guard<std::mutex> l(m_); q_.push(v); }
        c_.notify_one();
    }
    void pop(int& out) {
        std::unique_lock<std::mutex> l(m_);
        c_.wait(l, [this] { return q_.size() > 0; });
        out = q_.front();
        q_.pop();
    }
};

template <int K> int go() {
    Q<K> q;
    int v = 0, n = 0;
    if (K != 7) for (int i = 0; i < 3; ++i) q.push(i);
    while (K != 7 && q.try_pop(v)) ++n;
    return n;
}

int main() {
    const int a = go<0>(), b = go<1>(), c = go<2>(), d = go<3>(), e = go<4>(), f = go<5>(), g = go<6>(), h = go<7>();
    W w;
    std::thread t([&] { for (int i = 1; i <= 1000; ++i) w.push(i); });
    long s = 0;
    for (int i = 0, v; i < 1000; ++i) { w.pop(v); s += v; }
    t.join();
    std::printf("%d %d %d %d %d %d %d %d %ld\n", a, b, c, d, e, f, g, h, s);
}
