// A push that writes its parameter before it pushes it, under another type
// or a member's name. Written as an int the store was seen and refused;
// written as an unsigned, which may alias it, it was not: the class lifted
// and the queue got the argument, 4 and not 1. What is pushed is the
// parameter only if the one write into its slot is the argument's.
//
// RUN: %wtc_cc --lift -std=c++17 -O1 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK-NOT: lifted (
// CHECK-DAG: in Q<Cast> not lifted: (a) Q<Cast>::push pushes something other than its parameter
// CHECK-DAG: in Q<Member> not lifted: (a) Q<Member>::push pushes something other than its parameter
// CHECK-DAG: in Q<Pointee> not lifted: (a) Q<Pointee>::push pushes something other than its parameter
// CHECK-NOT: lifted (
// OUT: 1 7 5

#include <cstdio>
#include <mutex>
#include <queue>

struct S { int a; };
struct Big { long a[5]; };

struct Cast { using type = int; using arg = int; };
struct Member { using type = S; using arg = S; };
struct Pointee { using type = Big; using arg = const Big*; };

template <class K>
class Q {
    using T = typename K::type;
    std::queue<T> q_;
    std::mutex m_;

public:
    void push(typename K::arg v);
    bool try_pop(T& out) {
        std::lock_guard<std::mutex> l(m_);
        if (q_.empty()) return false;
        out = q_.front();
        q_.pop();
        return true;
    }
};
template <> void Q<Cast>::push(int v) {
    *reinterpret_cast<unsigned*>(&v) = 1u;
    std::lock_guard<std::mutex> l(m_);
    q_.push(v);
}
template <> void Q<Member>::push(S v) {
    v.a = 7;
    std::lock_guard<std::mutex> l(m_);
    q_.push(v);
}
// The caller's object, which another thread may write while this one waits
// for the mutex: not memory of the callee's own.
template <> void Q<Pointee>::push(const Big* p) {
    Big v = *p;
    std::lock_guard<std::mutex> l(m_);
    q_.push(v);
}

int main() {
    Q<Cast> a;
    Q<Member> b;
    Q<Pointee> d;
    Big big{{1, 2, 3, 4, 5}};
    a.push(4);
    b.push(S{3});
    d.push(&big);
    int x = 0;
    S y{9};
    Big w{};
    a.try_pop(x);
    b.try_pop(y);
    d.try_pop(w);
    std::printf("%d %d %ld\n", x, y.a, w.a[4]);
}
