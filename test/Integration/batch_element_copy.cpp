// A WTC_BATCH loop whose element's copy constructor waits for the consumer,
// or throws. Batched, the first held back the element the consumer has to
// see before the copy returns, and hung; the second left the loop with the
// run unpublished, and lost the elements pushed before the throw.
//
// RUN: %wtc_cc %s -o %t.exe 2>&1 | FileCheck %s --check-prefix=REMARK
// RUN: timeout 60 %t.exe | FileCheck %s
//
// REMARK-NOT: pushes in this loop batched
// CHECK: waited, popped 10
// CHECK: threw, popped 5

#include "progress.hpp"
#include "queue.hpp"
#include "thread.hpp"

#include <atomic>
#include <cstdio>

static std::atomic<int> popped{0};

struct waits {
    int v = 0;
    waits() = default;
    waits(const waits& o) : v(o.v) { while (popped.load() < v) std::this_thread::yield(); }
    waits& operator=(const waits&) = default;
};
struct throws {
    int v = 0;
    throws() = default;
    throws(const throws& o) : v(o.v) { if (v == 5) throw v; }
    throws& operator=(const throws&) = default;
};

static wtc::queue<waits> q;
static wtc::queue<throws> r;

WTC_BATCH static void produce() {
    waits e;
    for (e.v = 0; e.v < 10; ++e.v) q.push(e);
}
WTC_BATCH static void produce_some() {
    throws e;
    for (e.v = 0; e.v < 10; ++e.v) r.push(e);
}
static void consume() {
    waits e;
    while (popped.load() < 10)
        if (q.try_pop(e)) ++popped;
}

int main() {
    std::thread t = wtc::spawn(consume);
    produce();
    t.join();
    std::printf("waited, popped %d\n", popped.load());
    try { produce_some(); } catch (int) {}
    int n = 0;
    throws e;
    while (r.try_pop(e)) ++n;
    std::printf("threw, popped %d\n", n);
    return 0;
}
