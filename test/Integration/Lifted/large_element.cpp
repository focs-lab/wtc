// An element too large for a second one on the stack: a pop takes it out of
// the queue before it assigns it (element_pops.cpp), and for such a one the
// room is allocated (shim/lifted.hpp, pop_then_assign).
//
// RUN: %wtc_cc --lift -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: locked queue q_ in Q lifted (
// OUT: frame 7

#include <cstdio>
#include <functional>
#include <memory>
#include <mutex>
#include <queue>

struct Frame {
    std::function<int()> name;
    char pixels[5 << 20];
};

class Q {
    std::queue<Frame> q_;
    std::mutex m_;

public:
    void push(const Frame& f) { std::lock_guard<std::mutex> l(m_); q_.push(f); }
    bool try_pop(Frame& out) {
        std::lock_guard<std::mutex> l(m_);
        if (q_.empty()) return false;
        out = std::move(q_.front());
        q_.pop();
        return true;
    }
};

static Q q;

[[gnu::noinline]] void take() {
    Frame out;  // five of the eight megabytes a thread has
    if (q.try_pop(out)) std::printf("frame %d\n", out.name() * out.pixels[1]);
}

int main() {
    {
        auto f = std::make_unique<Frame>();
        f->name = [] { return 7; };
        f->pixels[1] = 1;
        q.push(*f);
    }
    take();
}
