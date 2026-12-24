// An element whose move throws out of a pop ends the lifted program
// (docs/lifting.md, "Failure ends the program"). ClangIR loses some
// `noexcept`s, and the exception used to leave the pop with the element
// gone, or, from a bounded ring, with its cell never freed, on which the
// next push waited for ever (runtime/element.hpp).
//
// RUN: %wtc_cc --lift -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: not --crash %t.exe > %t.out 2> %t.err
// RUN: FileCheck %s --check-prefix=OUT < %t.out
// RUN: FileCheck %s --check-prefix=ERR < %t.err
//
// CHECK: locked queue q_ in Q lifted (
// OUT: 0 1 2
// OUT-NOT: caught
// ERR: terminate called

#include <cstdio>
#include <mutex>
#include <queue>
#include <stdexcept>

struct T {
    int v = 0;
    T() = default;
    T(int v) : v(v) {}
    T(T&& o) noexcept(false) : v(o.v) {}
    T& operator=(T&& o) {
        if (o.v == 3) throw std::runtime_error("assign");
        v = o.v;
        return *this;
    }
};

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

int main() {
    Q q;
    for (int i = 0; i < 5; ++i) q.push(T(i));
    for (int i = 0; i < 5; ++i) {
        T o;
        try {
            if (q.try_pop(o)) std::printf("%d ", o.v);
        } catch (std::exception&) {
            std::printf("caught ");
        }
        std::fflush(stdout);
    }
    std::printf("\n");
}
