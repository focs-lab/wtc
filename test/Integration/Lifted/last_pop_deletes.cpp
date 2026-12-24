// The thread that takes the last element frees the queue. Under the mutex
// the pop before it is over by then; the substitute's may still be moving
// its element out of a cell, and read the freed one. It waits now
// (runtime/hazard.hpp, inside). Element 0 moves slowly, so that the thread
// that takes element 1 gets there first.
//
// RUN: %wtc_cc --lift -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe | FileCheck %s --check-prefix=OUT
// RUN: %wtc_cc --lift -O2 -DWTC_CHECK %s -o %t.c.exe
// RUN: %t.c.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: locked queue q_ in Q lifted (
// OUT: wrong 0

#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <mutex>
#include <queue>
#include <thread>
#include <unistd.h>
#include <vector>

struct Element {
    int v = -1;
    int* copy = nullptr;
    Element() = default;
    explicit Element(int v) : v(v), copy(new int(v)) {}
    Element(Element&& o) noexcept : v(o.v), copy(o.copy) { o.copy = nullptr; }
    Element& operator=(Element&& o) noexcept {
        if (o.v == 0) usleep(200);
        delete copy;
        v = o.v;
        copy = o.copy;
        o.copy = nullptr;
        return *this;
    }
    ~Element() { delete copy; }
};

class Q {
    std::queue<Element> q_;
    std::mutex m_;

public:
    void push(Element e) { std::lock_guard<std::mutex> l(m_); q_.push(std::move(e)); }
    bool try_pop(Element& out) {
        std::lock_guard<std::mutex> l(m_);
        if (q_.empty()) return false;
        out = std::move(q_.front());
        q_.pop();
        return true;
    }
};

std::atomic<long> wrong{0};

void take(Q* q, std::atomic<bool>* freed) {
    Element e;
    q->try_pop(e);
    if (*e.copy != e.v) ++wrong;
    if (e.v == 0) return;
    delete q;
    *freed = true;
}

int main() {
    for (int round = 0; round < 100; ++round) {
        Q* q = new Q;
        q->push(Element(0));
        q->push(Element(1));
        std::atomic<bool> freed{false};
        std::thread a(take, q, &freed), b(take, q, &freed);
        while (!freed) {}
        // What was the queue's memory is the program's again.
        std::vector<unsigned char*> blocks;
        for (int i = 0; i < 400; ++i) {
            blocks.push_back(static_cast<unsigned char*>(std::malloc(1000)));
            std::memset(blocks.back(), 0x5a, 1000);
        }
        a.join();
        b.join();
        for (unsigned char* p : blocks) {
            for (int i = 0; i < 1000; ++i)
                if (p[i] != 0x5a) { ++wrong; break; }
            std::free(p);
        }
    }
    std::printf("wrong %ld\n", wrong.load());
}
