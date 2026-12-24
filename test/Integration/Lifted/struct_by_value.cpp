// A plain struct passed by value does not arrive as one parameter: the
// calling convention has it in one register, in several, or in memory of
// the callee's own, and the function puts it together in the parameter's
// slot. None of these classes lifted, "pushes something other than its
// parameter". The substitute puts it together the same way: in a queue
// without a bound, and in a ring whose push waits for room or declines
// (the critical section alone is replaced there, and the program's code
// after it still reads the parameter).
//
// RUN: %wtc_cc --lift -DWTC_CHECK -std=c++17 -O1 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK-NOT: not lifted
// CHECK-DAG: locked queue q_ in Q<One> lifted (
// CHECK-DAG: locked queue q_ in Q<Two> lifted (
// CHECK-DAG: locked queue q_ in Q<Mixed> lifted (
// CHECK-DAG: locked queue q_ in Q<Odd> lifted (
// CHECK-DAG: locked queue q_ in Q<Big> lifted (
// CHECK-DAG: locked queue q_ in Q<std::array<int, 3UL>> lifted (
// CHECK-DAG: queue q_ in B<Two> lifted (B<Two>::offer: push that discards when full, B<Two>::pop: blocking pop, B<Two>::push: push that waits while full)
// CHECK-DAG: queue q_ in B<Big> lifted (B<Big>::offer: push that discards when full, B<Big>::pop: blocking pop, B<Big>::push: push that waits while full)
// OUT: wrong 0
// OUT-NEXT: wrong 0 declined 6
// OUT-NEXT: wrong 0 declined 6

#include <array>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <queue>
#include <thread>

#include "../../Transforms/LiftLockedQueues/Inputs/circular_q.h"

struct One { int a; };
struct Two { long a; int b; };
struct Mixed { double a; long b; };
struct Odd { char a[3]; };
struct Big { long a[5]; };

// Every byte of the i-th value differs from its neighbours' and from the
// (i+1)-th's.
template <class T> T make(int i) {
    T t;
    std::memset(&t, 0, sizeof t);
    unsigned char b[sizeof t];
    for (size_t k = 0; k < sizeof t; ++k) b[k] = static_cast<unsigned char>(i * 7 + k);
    std::memcpy(&t, b, sizeof t);
    return t;
}
long wrong = 0;
void check(const One& t, int i) { wrong += t.a != make<One>(i).a; }
void check(const Two& t, int i) { wrong += t.a != make<Two>(i).a || t.b != make<Two>(i).b; }
void check(const Mixed& t, int i) { wrong += t.b != make<Mixed>(i).b; const Mixed w = make<Mixed>(i); wrong += std::memcmp(&t.a, &w.a, 8) != 0; }
template <class T> void check(const T& t, int i) { const T w = make<T>(i); wrong += std::memcmp(&t, &w, sizeof t) != 0; }

template <class T>
class Q {
    std::queue<T> q_;
    std::mutex m_;

public:
    __attribute__((noinline)) void push(int, T v, long) {
        std::lock_guard<std::mutex> l(m_);
        q_.push(std::move(v));
    }
    __attribute__((noinline)) bool try_pop(T& out) {
        std::lock_guard<std::mutex> l(m_);
        if (q_.empty()) return false;
        out = std::move(q_.front());
        q_.pop();
        return true;
    }
};

long declined = 0;
void count(const Two& t) { declined += t.b == make<Two>(9).b; }
void count(const Big& t) { declined += t.a[4] == make<Big>(9).a[4]; }

template <class T>
class B {
    std::mutex m_;
    std::condition_variable not_empty_, not_full_;
    Ring<T> q_;

public:
    explicit B(size_t n) : q_(n) {}
    __attribute__((noinline)) void push(T v) {
        {
            std::unique_lock<std::mutex> l(m_);
            not_full_.wait(l, [this] { return !q_.full(); });
            q_.push_back(std::move(v));
        }
        not_empty_.notify_one();
    }
    __attribute__((noinline)) void offer(T v) {
        bool pushed = false;
        {
            std::unique_lock<std::mutex> l(m_);
            if (!q_.full()) {
                q_.push_back(std::move(v));
                pushed = true;
            }
        }
        if (pushed) {
            not_empty_.notify_one();
        } else {
            count(v);
        }
    }
    __attribute__((noinline)) void pop(T& out) {
        {
            std::unique_lock<std::mutex> l(m_);
            not_empty_.wait(l, [this] { return !q_.empty(); });
            out = std::move(q_.front());
            q_.pop_front();
        }
        not_full_.notify_one();
    }
};

template <class T> void unbounded() {
    Q<T> q;
    for (int i = 0; i < 40; ++i) q.push(1, make<T>(i), 2);
    T t;
    for (int i = 0; i < 40; ++i)
        if (q.try_pop(t)) check(t, i);
        else ++wrong;
}
template <class T> void bounded() {
    wrong = declined = 0;
    B<T> q(4);
    T t;
    for (int i = 0; i < 4; ++i) q.offer(make<T>(i));
    for (int i = 0; i < 6; ++i) q.offer(make<T>(9));
    for (int i = 0; i < 4; ++i) { q.pop(t); check(t, i); }
    std::thread p([&] { for (int i = 0; i < 20000; ++i) q.push(make<T>(i)); });
    for (int i = 0; i < 20000; ++i) { q.pop(t); check(t, i); }
    p.join();
    std::printf("wrong %ld declined %ld\n", wrong, declined);
}

int main() {
    unbounded<One>();
    unbounded<Two>();
    unbounded<Mixed>();
    unbounded<Odd>();
    unbounded<Big>();
    unbounded<std::array<int, 3>>();
    std::printf("wrong %ld\n", wrong);
    bounded<Two>();
    bounded<Big>();
}
