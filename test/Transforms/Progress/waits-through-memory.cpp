// Loops whose exits depend on what other threads write by way of memory: a
// ring's cached index, a field, a reference, a pointer to one of two
// variables, a lambda's capture, a copy, a global, a value that is
// constant but stored only when a flag is set, a bound, a step taken only
// then; and functions that spin by calling themselves. A check that
// follows only the loop's own variables finds nothing against any of them.
// Each is refused.
//
// RUN: %clangxx -std=c++20 -I%shim -fclangir -emit-cir %s -o %t.cir
// RUN: not wtc-opt %t.cir --lift-cir-to-wtc --queue-ownership-analysis --wtc-specialize --wtc-check-progress -o /dev/null 2>&1 | FileCheck %s
//
// CHECK-NOT: remark: wtc: {{.*}} is declared

#include "progress.hpp"

#include <atomic>

std::atomic<bool> flag{false};

// A ring's cached index, in a member: waits for the producer.
struct Ring {
    std::atomic<long> tail{0};
    long cached = 0, head = 0;
    int cells[64];
    int pop() {
        while (head == cached) cached = tail.load(std::memory_order_acquire);
        return cells[head++ & 63];
    }
    bool empty() const { return head == cached; }
    void refresh() { cached = tail.load(std::memory_order_acquire); }
};
Ring ring;
// CHECK-DAG: error: wtc: cached_index() is declared wait-free but can block
WTC_WAIT_FREE int cached_index() { return ring.pop(); }
// The same, the test and the refresh each in a function.
// CHECK-DAG: error: wtc: cached_index_in_calls() is declared lock-free but can block
WTC_LOCK_FREE int cached_index_in_calls() {
    while (ring.empty()) ring.refresh();
    return ring.cells[ring.head++ & 63];
}

// Spinning by recursion, alone and in a pair.
// CHECK-DAG: error: wtc: by_recursion() is declared wait-free but can block
// CHECK-DAG: note: which calls itself again, and what decides whether it does is what other threads write: it spins until another thread changes what it reads (an atomic or volatile load): it waits for another thread
WTC_WAIT_FREE void by_recursion() {
    if (!flag.load(std::memory_order_acquire)) by_recursion();
}
void pong(int n);
// CHECK-DAG: error: wtc: ping(int) is declared lock-free but can block
WTC_LOCK_FREE void ping(int n) {
    if (flag.load(std::memory_order_acquire)) return;
    pong(n + 1);
}
void pong(int n) { ping(n - 1); }

// The value read reaches the condition through a lambda's capture, a
// field, a reference, a call that is handed the variable, a copy.
// CHECK-DAG: error: wtc: through_capture() is declared wait-free but can block
WTC_WAIT_FREE void through_capture() {
    bool seen = false;
    auto poll = [&] { seen = flag.load(std::memory_order_acquire); };
    while (!seen) poll();
}
// CHECK-DAG: error: wtc: through_field() is declared wait-free but can block
WTC_WAIT_FREE void through_field() {
    struct {
        int tries;
        bool seen;
    } s{0, false};
    do {
        ++s.tries;
        s.seen = flag.load(std::memory_order_acquire);
    } while (!s.seen);
}
// CHECK-DAG: error: wtc: through_reference() is declared wait-free but can block
WTC_WAIT_FREE void through_reference() {
    bool seen = false;
    bool &r = seen;
    while (!seen) r = flag.load(std::memory_order_acquire);
}
struct State {
    long phase, epoch;
};
std::atomic<long> phase{0};
static State snapshot() { return State{phase.load(std::memory_order_acquire), 0}; }
// CHECK-DAG: error: wtc: through_copy() is declared lock-free but can block
WTC_LOCK_FREE void through_copy() {
    State s{0, 0};
    while (s.phase == 0) {
        State now = snapshot();
        s = now;
    }
}
// And through no value at all: what is stored is a constant, and whether
// it is stored is the flag's.
// CHECK-DAG: error: wtc: through_control() is declared wait-free but can block
WTC_WAIT_FREE void through_control() {
    bool done = false;
    while (!done) {
        if (flag.load(std::memory_order_acquire)) done = true;
    }
}

// A bound read again from the flag.
// CHECK-DAG: error: wtc: moving_bound() is declared wait-free but can block
WTC_WAIT_FREE void moving_bound() {
    int limit = 1;
    for (int i = 0; i < limit; ++i) limit = flag.load(std::memory_order_acquire) ? 0 : i + 2;
}

// A flag stored through a pointer that may be to either of two variables.
// CHECK-DAG: error: wtc: through_either(bool) is declared lock-free but can block
WTC_LOCK_FREE void through_either(bool c) {
    bool a = false, b = false;
    bool *p = &a;
    if (c) p = &b;
    while (!a) *p = flag.load(std::memory_order_acquire);
}

// A counter a call sets back through a captured reference.
// CHECK-DAG: error: wtc: counter_set_back_elsewhere() is declared wait-free but can block
WTC_WAIT_FREE void counter_set_back_elsewhere() {
    int spins = 0;
    auto rest = [&] { spins = 0; };
    while (spins < 64) {
        ++spins;
        if (!flag.load(std::memory_order_acquire)) rest();
    }
}

// Code from before the atomics: a plain variable, and a barrier in the loop
// that says it changes under it, by itself or in a function.
int plain_flag;
static inline void cpu_relax() { asm volatile("rep; nop" ::: "memory"); }
// CHECK-DAG: error: wtc: behind_a_barrier() is declared lock-free but can block
// CHECK-DAG: note: which spins until another thread changes what it reads (memory of others', plainly, with a barrier in the loop that says it changes): it waits for another thread
WTC_LOCK_FREE void behind_a_barrier() {
    while (!plain_flag) asm volatile("" ::: "memory");
}
// CHECK-DAG: error: wtc: behind_cpu_relax() is declared lock-free but can block
WTC_LOCK_FREE void behind_cpu_relax() {
    while (!plain_flag) cpu_relax();
}
// Waits by a value handed to itself, and by one kept in a global between
// two calls.
// CHECK-DAG: error: wtc: by_argument(bool) is declared lock-free but can block
WTC_LOCK_FREE void by_argument(bool seen) {
    if (!seen) by_argument(flag.load(std::memory_order_acquire));
}
bool kept;
// CHECK-DAG: error: wtc: by_global() is declared lock-free but can block
WTC_LOCK_FREE void by_global() {
    kept = flag.load(std::memory_order_acquire);
    if (kept) return;
    by_global();
}

// A queue lock whose node is a local variable, published by an exchange:
// the plain field is another thread's to write, after a fence.
struct Place {
    Place *next = nullptr;
    bool mine = false;
};
std::atomic<Place *> queue_end{nullptr};
// CHECK-DAG: error: wtc: published_local() is declared lock-free but can block
WTC_LOCK_FREE void published_local() {
    Place me;
    Place *before = queue_end.exchange(&me, std::memory_order_acq_rel);
    if (!before) return;
    before->next = &me;
    while (!me.mine) std::atomic_thread_fence(std::memory_order_acquire);
}

// A search of a list that may be a ring (waits-refused.cpp), by recursion.
struct Slot {
    std::atomic<bool> free{false};
    Slot *next = nullptr;
};
// CHECK-DAG: error: wtc: find_by_recursion(Slot*) is declared lock-free but can block
WTC_LOCK_FREE Slot *find_by_recursion(Slot *s) {
    if (!s || s->free.load(std::memory_order_acquire)) return s;
    return find_by_recursion(s->next);
}

// Two counters that set each other back, which one being the flag's to say
// (as long as it keeps changing: not a wait, and not wait-free either).
// CHECK-DAG: error: wtc: two_counters() is declared wait-free but can block
WTC_WAIT_FREE void two_counters() {
    int i = 0, j = 0;
    while (i < 8 && j < 8) {
        if (flag.load(std::memory_order_acquire)) ++i, j = 0;
        else ++j, i = 0;
    }
}

// Walks a list, but not past a node that is not done.
struct Job {
    std::atomic<bool> done{false};
    Job *next = nullptr;
};
// CHECK-DAG: error: wtc: all_done(Job*) is declared lock-free but can block
WTC_LOCK_FREE void all_done(Job *j) {
    while (j)
        if (j->done.load(std::memory_order_acquire)) j = j->next;
}

int main() {}
