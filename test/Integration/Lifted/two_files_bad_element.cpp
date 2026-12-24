// The same as one_bad_element.cpp for a program of two files, which used to
// stop the build, "no source file can instantiate", exit 2, where the
// program without --lift built. And two containers of one element that
// cannot be copied, which each say so to the runtime: once is enough.
//
// RUN: %wtc_cc --lift -std=c++17 -O1 %s %S/Inputs/two_files_helper.cpp -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe | FileCheck %s --check-prefix=OUT
// RUN: %wtc_cc --lift -std=c++17 -O1 %S/Inputs/two_files_helper.cpp %s -o %t.r.exe 2>&1 | FileCheck %s
// RUN: %t.r.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: wtc-cc: --lift: the runtime cannot be built for lifted<std::queue<Hidden, {{.*}}; its queue stays as written: {{.*}}private
// CHECK-NOT: nothing lifts
// CHECK-DAG: locked queue q_ in Q<std::queue<Parts{{.*}} lifted (
// CHECK-DAG: locked queue q_ in Q<std::__cxx11::list<Parts{{.*}} lifted (
// OUT: 5 6 7

#include <cstdio>
#include <list>
#include <memory>
#include <mutex>
#include <queue>
#include <vector>

int one_more(int);

template <class C>
class Q {
    using T = typename C::value_type;
    C q_;
    std::mutex m_;

public:
    void push(T v) {
        std::lock_guard<std::mutex> l(m_);
        if constexpr (std::is_same_v<C, std::list<T>>) q_.push_back(std::move(v));
        else q_.push(std::move(v));
    }
    bool try_pop(T& out) {
        std::lock_guard<std::mutex> l(m_);
        if (q_.empty()) return false;
        out = std::move(q_.front());
        if constexpr (std::is_same_v<C, std::list<T>>) q_.pop_front();
        else q_.pop();
        return true;
    }
};

struct Parts { std::vector<std::unique_ptr<int>> parts; };
class Hidden {
    friend class Q<std::queue<Hidden>>;
    Hidden& operator=(Hidden&& o) { v = o.v; return *this; }

public:
    int v = 0;
    Hidden() = default;
    Hidden(Hidden&& o) : v(o.v) {}
};

int main() {
    Q<std::queue<Parts>> a;
    Q<std::list<Parts>> b;
    Q<std::queue<Hidden>> c;
    Parts p, r;
    p.parts.push_back(std::make_unique<int>(one_more(4)));
    r.parts.push_back(std::make_unique<int>(one_more(5)));
    a.push(std::move(p));
    b.push(std::move(r));
    Hidden h, i;
    h.v = one_more(6);
    c.push(std::move(h));
    Parts x, y;
    a.try_pop(x);
    b.try_pop(y);
    c.try_pop(i);
    std::printf("%d %d %d\n", *x.parts[0], *y.parts[0], i.v);
}
