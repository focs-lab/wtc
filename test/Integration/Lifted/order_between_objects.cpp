// Two operations under one mutex are ordered, whatever they answer, and so
// is what their threads do around them. A program may rest on that between
// a queue and another queue, or a queue and a flag (docs/lifting.md, "The
// order the mutex gave"); the lifted one must keep it. Until 26 Dec 2026 it
// did not: a consumer that said it slept and looked once more, beside a
// producer that pushed and looked whether it slept, slept with an element in
// the queue.
//
// Two threads act at once, round after round; each looks whether it sees
// what the other did. One of them must. The stores of `ballast`, to lines
// the other thread wrote last, keep a thread's own stores from being seen
// for longer than its loads take, if nothing makes the loads wait.
//
// RUN: rm -rf %t.dir
// RUN: %wtc_cc --lift --keep %t.dir -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe | FileCheck %s --check-prefix=OUT
// RUN: cat %t.dir/*.wtc.cir | FileCheck %s --check-prefix=PUSH
// RUN: cat %t.dir/*.wtc.cir | FileCheck %s --check-prefix=POP
//
// CHECK-DAG: locked queue q_ in Q<0> lifted
// CHECK-DAG: locked queue q_ in Q<1> lifted
// CHECK-DAG: specialised: constructor tag rewritten to spsc
//
// The barriers are around the lifted class's calls of wtc::queue, so every
// tag has them: after a push, before a pop looks.
// PUSH: cir.func {{.*}}@_ZN3wtc6lifted{{.*}}push
// PUSH: cir.call @_ZN3wtc5queueIlE4pushE
// PUSH-NOT: cir.func
// PUSH: cir.call @_ZN3wtc2rt10order_pushD
// POP: cir.func {{.*}}@_ZN3wtc6lifted{{[^(]*}}7try_popEPS{{[^(]*}}(
// POP: cir.call @_ZN3wtc2rt10order_lookC
// POP-NOT: cir.func
// POP: cir.call @_ZN3wtc15pop_then_assign
//
// OUT: two queues: 0
// OUT: a queue and a flag: 0
// OUT: both succeed: 0

#include <atomic>
#include <cstdio>
#include <mutex>
#include <queue>
#include <thread>

template <int K>
class Q {
    std::queue<long> q_;
    std::mutex m_;

public:
    void push(long v) {
        std::lock_guard<std::mutex> l(m_);
        q_.push(v);
    }
    bool try_pop(long& o) {
        std::lock_guard<std::mutex> l(m_);
        if (q_.empty()) return false;
        o = q_.front();
        q_.pop();
        return true;
    }
};

struct alignas(128) word { std::atomic<long> v{0}; };
Q<0> a;
Q<1> b;
word x, y, here[2], saw[2], ballast[12];
constexpr auto relaxed = std::memory_order_relaxed;
constexpr long rounds = 100000;

// Both threads leave together, up to `late` steps apart.
void start(int me, long r, int late) {
    here[me].v.store(r);
    for (long spin = 0; here[!me].v.load() < r; ++spin)
        if (spin > 2000) std::this_thread::yield();
    for (volatile int i = 0; i < late; i = i + 1) {}
    for (word& w : ballast) w.v.store(r, relaxed);
}
// Whether neither saw the other.
bool neither(int me, long r, bool sees) {
    saw[me].v.store(sees ? r : -r);
    long other;
    for (long spin = 0; (other = saw[!me].v.load()) != r && other != -r; ++spin)
        if (spin > 2000) std::this_thread::yield();
    return !sees && other < 0;
}

void second() {
    long v, r = 1;
    for (; r <= rounds; ++r) {
        start(1, r, r % 11 * 16);
        b.push(r);
        const bool sees = a.try_pop(v);
        neither(1, r, sees);
        while (!sees && !a.try_pop(v)) {}
    }
    for (; r <= 2 * rounds; ++r) {
        start(1, r, r % 11 * 16);
        y.v.store(r, relaxed);
        const bool sees = a.try_pop(v);
        neither(1, r, sees);
        while (!sees && !a.try_pop(v)) {}
    }
    for (; r <= 3 * rounds; ++r) {
        start(1, r, r % 11 * 16);
        y.v.store(r, relaxed);
        a.try_pop(v);
        neither(1, r, x.v.load(relaxed) == r);
    }
}

int main() {
    std::thread t(second);
    long v, r = 1, n = 0;
    for (; r <= rounds; ++r) {
        start(0, r, r % 13 * 16);
        a.push(r);
        const bool sees = b.try_pop(v);
        n += neither(0, r, sees);
        while (!sees && !b.try_pop(v)) {}
    }
    std::printf("two queues: %ld\n", n);
    for (n = 0; r <= 2 * rounds; ++r) {
        start(0, r, r % 13 * 16);
        a.push(r);
        n += neither(0, r, y.v.load(relaxed) == r);
    }
    std::printf("a queue and a flag: %ld\n", n);
    a.push(0);  // from here every pop finds an element
    for (n = 0; r <= 3 * rounds; ++r) {
        start(0, r, r % 13 * 16);
        x.v.store(r, relaxed);
        a.push(r);
        n += neither(0, r, y.v.load(relaxed) == r);
    }
    std::printf("both succeed: %ld\n", n);
    t.join();
}
