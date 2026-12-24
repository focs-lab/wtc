// (e) A pop that assigns the element to an object of another type runs a
// conversion of the program's, where the runtime moves the element into an
// object of its own type. It used to lift, and the build then failed on a
// call whose operand had the wrong type.
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --wtc-lift-locked-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s
// RUN: %wtc_cc --lift -O1 %s -o %t.exe
// RUN: %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: locked queue q_ in Q not lifted: (e) Q::pop_as assigns the element to an object of another type
// OUT: 1 x

#include <cstdio>
#include <mutex>
#include <optional>
#include <queue>
#include <string>

class Q {
    std::queue<std::string> q_;
    std::mutex m_;

public:
    void push(std::string v) { std::lock_guard<std::mutex> l(m_); q_.push(std::move(v)); }
    template <class U>
    bool pop_as(U& out) {
        std::lock_guard<std::mutex> l(m_);
        if (q_.empty()) return false;
        out = std::move(q_.front());
        q_.pop();
        return true;
    }
};

int main() {
    Q q;
    q.push("x");
    std::optional<std::string> x;
    const bool got = q.pop_as(x);
    std::printf("%d %s\n", got, x ? x->c_str() : "");
}
