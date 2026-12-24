// One element type the runtime cannot be built with costs its own queue the
// lifting, not every other in the program. Of the two here, one can: a
// struct with a vector of unique_ptr says it can be copied and does not
// compile when it is, and the runtime's copying push is made only for a
// class that uses it. The other hides its assignment from all but the queue.
//
// RUN: %wtc_cc --lift -O1 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe | FileCheck %s --check-prefix=OUT
// RUN: %wtc_cc --lift -O1 -DCOPIED %s -o %t.c.exe 2>&1 | FileCheck %s --check-prefix=COPIED
// RUN: %t.c.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: wtc-cc: --lift: the runtime cannot be built for lifted<std::queue<Hidden, {{.*}}; its queue stays as written: {{.*}}private
// CHECK-NOT: nothing lifts
// CHECK-DAG: locked queue q_ in Q<Parts> lifted (
// CHECK-DAG: locked queue q_ in Q<int> lifted (
// CHECK-DAG: locked queue q_ in Q<Hidden> not lifted: wtc::lifted<std::queue<Hidden, {{.*}} is not instantiated
// COPIED-DAG: locked queue q_ in Q<int> lifted (
// COPIED-DAG: locked queue q_ in Copying lifted (
// OUT: 7 8 9 10

#include <cstdio>
#include <memory>
#include <mutex>
#include <queue>
#include <vector>

template <class T>
class Q {
    std::queue<T> q_;
    std::mutex m_;

public:
    void push(T v) { std::lock_guard<std::mutex> l(m_); q_.push(std::move(v)); }
    bool try_pop(T& out) {
        std::lock_guard<std::mutex> l(m_);
        if (q_.empty()) return false;
        out = std::move(q_.front());
        q_.pop();
        return true;
    }
};

// Of the same container as Q<int>, and it copies: the runtime is one for
// both, with the copying push.
class Copying {
    std::queue<int> q_;
    std::mutex m_;

public:
    void push(const int& v) { std::lock_guard<std::mutex> l(m_); q_.push(v); }
    bool try_pop(int& out) {
        std::lock_guard<std::mutex> l(m_);
        if (q_.empty()) return false;
        out = q_.front();
        q_.pop();
        return true;
    }
};

struct Parts { std::vector<std::unique_ptr<int>> parts; };
class Hidden {
    friend class Q<Hidden>;
    Hidden& operator=(Hidden&& o) { v = o.v; return *this; }

public:
    int v = 0;
    Hidden() = default;
    Hidden(Hidden&& o) : v(o.v) {}
};

int main() {
    Q<Parts> parts;
    Q<int> ints;
    Copying copying;
    Parts p;
    p.parts.push_back(std::make_unique<int>(7));
    parts.push(std::move(p));
    ints.push(8);
    copying.push(9);
    Parts got;
    int i = 0, c = 0;
    parts.try_pop(got);
    ints.try_pop(i);
    copying.try_pop(c);
    int h = 10;
#if !defined(COPIED)
    Q<Hidden> hidden;
    Hidden x, y;
    x.v = 10;
    hidden.push(std::move(x));
    hidden.try_pop(y);
    h = y.v;
#endif
    std::printf("%d %d %d %d\n", *got.parts[0], i, c, h);
}
