// A lifted wait takes its mutex no longer, and still keeps the order the
// mutex gave its section against the sections that take it: of a thread that
// waits, its predicate true at once, and one that passes through the mutex,
// one sees what the other did before (docs/lifting.md, "The order the mutex
// gave"). `ballast` is as in Lifted/order_between_objects.cpp.
//
// RUN: %wtc_cc --lift -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: locked wait cv in Gate lifted
// OUT: a wait and a section: 0

#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <thread>

struct Gate {
    std::mutex m;
    std::condition_variable cv;
    std::atomic<bool> open{false};
    void wait() {
        std::unique_lock<std::mutex> lk(m);
        cv.wait(lk, [this] { return open.load(); });
    }
    void release() {
        open = true;
        std::lock_guard<std::mutex> lk(m);
        cv.notify_all();
    }
    void pass() { std::lock_guard<std::mutex> lk(m); }
};

struct alignas(128) word { std::atomic<long> v{0}; };
word x, y, here[2], saw[2], ballast[12];
constexpr auto relaxed = std::memory_order_relaxed;
constexpr long rounds = 200000;

void start(int me, long r, int late) {
    here[me].v.store(r);
    for (long spin = 0; here[!me].v.load() < r; ++spin)
        if (spin > 2000) std::this_thread::yield();
    for (volatile int i = 0; i < late; i = i + 1) {}
    for (word& w : ballast) w.v.store(r, relaxed);
}
bool neither(int me, long r, bool sees) {
    saw[me].v.store(sees ? r : -r);
    long other;
    for (long spin = 0; (other = saw[!me].v.load()) != r && other != -r; ++spin)
        if (spin > 2000) std::this_thread::yield();
    return !sees && other < 0;
}

void second(Gate& gate) {
    for (long r = 1; r <= rounds; ++r) {
        start(1, r, r % 11 * 16);
        y.v.store(r, relaxed);
        gate.pass();
        neither(1, r, x.v.load(relaxed) == r);
    }
}

int main() {
    Gate gate;
    gate.release();
    std::thread t([&] { second(gate); });
    long n = 0;
    for (long r = 1; r <= rounds; ++r) {
        start(0, r, r % 13 * 16);
        x.v.store(r, relaxed);
        gate.wait();
        n += neither(0, r, y.v.load(relaxed) == r);
    }
    t.join();
    std::printf("a wait and a section: %ld\n", n);
}
