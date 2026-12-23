// Functions that wait for another thread without a call that blocks, each
// refused: loops with a way round that no other thread's progress sent
// them. Most pass a check that takes any compare-and-swap for a retry, any
// counter for a bound, or any walk along links for one that ends; and none
// returns when the lock, the turn or the flag it wants is another thread's
// to give and that thread does nothing. lock-free-accepted.cpp has their neighbours
// that do not wait, and waits-through-memory.cpp those whose exits hide
// what they depend on.
//
// RUN: %clangxx -std=c++20 -I%shim -fclangir -emit-cir %s -o %t.cir
// RUN: not wtc-opt %t.cir --lift-cir-to-wtc --queue-ownership-analysis --wtc-specialize --wtc-check-progress -o /dev/null 2>&1 | FileCheck %s
//
// CHECK-NOT: remark: wtc: {{.*}} is declared

#include "progress.hpp"

#include <atomic>
#include <cstdint>

std::atomic<bool> flag{false};
std::atomic<long> word{0}, serving{0}, next_ticket{0};

// A spin lock that keeps the word's other bits: its expected value changes
// each time, and is not the value read.
// CHECK-DAG: error: wtc: lock_bit() is declared lock-free but can block
// CHECK-DAG: note: which retries a compare-and-swap whose expected value is not, unmodified, the value just read from the location: it goes on failing until another thread writes the value it wants
WTC_LOCK_FREE void lock_bit() {
    long v;
    do {
        v = word.load(std::memory_order_relaxed) & ~1L;
    } while (!word.compare_exchange_weak(v, v | 1, std::memory_order_acquire));
}
// A ticket's turn, awaited by compare-and-swap.
// CHECK-DAG: error: wtc: ticket() is declared lock-free but can block
WTC_LOCK_FREE void ticket() {
    const long mine = next_ticket.fetch_add(1, std::memory_order_relaxed);
    for (;;) {
        long e = mine;
        if (serving.compare_exchange_strong(e, mine, std::memory_order_acquire)) break;
    }
}
// Takes the word as it is, and looks afterwards: a successful
// compare-and-swap that goes round again.
// CHECK-DAG: error: wtc: lock_after_the_fact() is declared lock-free but can block
WTC_LOCK_FREE void lock_after_the_fact() {
    for (;;) {
        long v = word.load(std::memory_order_relaxed);
        if (word.compare_exchange_strong(v, v | 1, std::memory_order_acquire) && !(v & 1)) return;
    }
}
// A lock that counts its waiters: every try moves the word on, and none is
// a step towards the lock.
// CHECK-DAG: error: wtc: lock_counting_waiters() is declared lock-free but can block
WTC_LOCK_FREE void lock_counting_waiters() {
    for (;;) {
        long v = word.load(std::memory_order_relaxed);
        const bool held = v & 1;
        if (word.compare_exchange_strong(v, held ? v + 2 : v | 1, std::memory_order_acquire) && !held) return;
    }
}
// The retry is of a statistic; what it waits for is the flag.
// CHECK-DAG: error: wtc: count_while_waiting() is declared lock-free but can block
WTC_LOCK_FREE void count_while_waiting() {
    while (!flag.load(std::memory_order_acquire)) {
        long n = word.load(std::memory_order_relaxed);
        word.compare_exchange_strong(n, n + 1, std::memory_order_relaxed);
    }
}

// The attempt in a function of its own, which answers from inside a loop:
// the loop around it is a spin all the same.
static bool try_take() {
    long v = word.load(std::memory_order_relaxed);
    for (;;) {
        if (v & 1) return false;
        if (word.compare_exchange_weak(v, v | 1, std::memory_order_acquire)) return true;
    }
}
// CHECK-DAG: error: wtc: lock_by_attempts() is declared lock-free but can block
WTC_LOCK_FREE void lock_by_attempts() {
    while (!try_take()) {}
}

// A counter set back when it nears its bound.
// CHECK-DAG: error: wtc: counter_set_back() is declared wait-free but can block
WTC_WAIT_FREE void counter_set_back() {
    int spins = 0;
    while (spins < 64 && !flag.load(std::memory_order_acquire))
        if (++spins == 64) spins = 0;
}
// Counters that leave their type before they reach the bound, and start
// again below it: a byte against a setting, and against a constant; the
// largest unsigned number; a stride past the end; a number tested through
// a cast that cuts it; and a plain for, with the flag in its body.
extern int spin_limit;
extern unsigned most;
// CHECK-DAG: error: wtc: byte_against_int() is declared wait-free but can block
WTC_WAIT_FREE bool byte_against_int() {
    uint8_t spins = 0;
    while (!flag.load(std::memory_order_acquire)) {
        if (spins >= spin_limit) return false;
        ++spins;
    }
    return true;
}
// CHECK-DAG: error: wtc: byte_against_constant() is declared wait-free but can block
WTC_WAIT_FREE void byte_against_constant() {
    for (uint8_t i = 0; i < 1000 && !flag.load(std::memory_order_acquire); ++i) {}
}
// CHECK-DAG: error: wtc: byte_never_equal() is declared wait-free but can block
WTC_WAIT_FREE void byte_never_equal() {
    for (uint8_t i = 0; i != 300 && !flag.load(std::memory_order_acquire); ++i) {}
}
// CHECK-DAG: error: wtc: up_to_the_largest() is declared wait-free but can block
WTC_WAIT_FREE void up_to_the_largest() {
    for (unsigned i = 0; i <= most && !flag.load(std::memory_order_acquire); ++i) {}
}
// CHECK-DAG: error: wtc: down_past_zero() is declared wait-free but can block
WTC_WAIT_FREE void down_past_zero() {
    for (unsigned i = 9; i >= 0 && !flag.load(std::memory_order_acquire); --i) {}
}
// CHECK-DAG: error: wtc: stride_past_the_end() is declared wait-free but can block
WTC_WAIT_FREE void stride_past_the_end() {
    for (uint8_t i = 0; i < 250 && !flag.load(std::memory_order_acquire); i += 16) {}
}
// CHECK-DAG: error: wtc: tested_cut() is declared wait-free but can block
WTC_WAIT_FREE void tested_cut() {
    for (int i = 0; static_cast<uint8_t>(i) < spin_limit && !flag.load(std::memory_order_acquire); ++i) {}
}
// CHECK-DAG: error: wtc: plain_for_to_the_largest() is declared wait-free but can block
WTC_WAIT_FREE void plain_for_to_the_largest() {
    for (unsigned i = 0; i <= most; ++i)
        if (flag.load(std::memory_order_acquire)) return;
}
// A sequence lock's reader: a second read that differs is progress, an odd
// count is a writer in the middle.
std::atomic<unsigned> sequence{1};
std::atomic<long> guarded{0};
// CHECK-DAG: error: wtc: seqlock_read() is declared lock-free but can block
WTC_LOCK_FREE long seqlock_read() {
    unsigned before;
    long v;
    do {
        before = sequence.load(std::memory_order_acquire);
        v = guarded.load(std::memory_order_acquire);
    } while ((before & 1) || before != sequence.load(std::memory_order_relaxed));
    return v;
}
// A barrier waits for the generation to change: the same two reads, the
// other way round.
// CHECK-DAG: error: wtc: barrier_wait() is declared lock-free but can block
WTC_LOCK_FREE void barrier_wait() {
    const unsigned mine = sequence.load(std::memory_order_acquire);
    while (sequence.load(std::memory_order_acquire) == mine) {}
}
// An MCS lock's queue: waits for its predecessor, then, letting go, for a
// successor that has not linked itself yet.
struct Waiter {
    std::atomic<Waiter *> next{nullptr};
    std::atomic<bool> held{true};
};
std::atomic<Waiter *> last{nullptr};
// CHECK-DAG: error: wtc: mcs_unlock(Waiter*) is declared lock-free but can block
WTC_LOCK_FREE void mcs_unlock(Waiter *me) {
    Waiter *self = me;
    if (!me->next.load(std::memory_order_acquire) && last.compare_exchange_strong(self, nullptr)) return;
    Waiter *next;
    while (!(next = me->next.load(std::memory_order_acquire))) {}
    next->held.store(false, std::memory_order_release);
}
// Turns a cursor round a circle of nodes until one is ready: each turn is
// a step along a chain, which has no end.
struct Seat {
    Seat *next;
    std::atomic<bool> ready{false};
};
std::atomic<Seat *> cursor{nullptr};
// CHECK-DAG: error: wtc: round_the_table() is declared lock-free but can block
WTC_LOCK_FREE Seat *round_the_table() {
    for (;;) {
        Seat *s = cursor.load(std::memory_order_acquire);
        if (s->ready.load(std::memory_order_acquire)) return s;
        cursor.compare_exchange_strong(s, s->next, std::memory_order_acq_rel);
    }
}

// A compare-and-swap that succeeds as long as nothing changes: waits for a
// change.
// CHECK-DAG: error: wtc: until_changed() is declared lock-free but can block
WTC_LOCK_FREE void until_changed() {
    long v = word.load(std::memory_order_relaxed);
    while (word.compare_exchange_strong(v, v, std::memory_order_acquire)) {}
}
// Walks a list round and round.
struct Job {
    std::atomic<bool> done{false};
    Job *next = nullptr;
};
// CHECK-DAG: error: wtc: first_done(Job*) is declared lock-free but can block
WTC_LOCK_FREE Job *first_done(Job *first) {
    Job *j = first;
    while (j) {
        if (j->done.load(std::memory_order_acquire)) return j;
        j = j->next ? j->next : first;
    }
    return nullptr;
}

// A search of a ring of slots, whose last link is the first: the test for
// null finds nothing, and the search waits for a slot to be freed. The
// check cannot tell the ring from a list that ends. What it looks for may
// be tested by a condition, a compare-and-swap, a switch, or a loop over
// what the slot holds.
struct Slot {
    std::atomic<bool> free{false};
    std::atomic<int> state{0};
    std::atomic<bool> parts[4];
    Slot *next = nullptr;
    std::atomic<Slot *> link{nullptr};
    long ready = 0;
};
Slot *slots;
std::atomic<Slot *> turn{nullptr};
// CHECK-DAG: error: wtc: find_free() is declared wait-free but can block
// CHECK-DAG: note: which goes along a chain of links for what other threads write there: a test for null does not say that the chain is no circle, and round one it waits for them; count the steps against the number of elements
WTC_WAIT_FREE Slot *find_free() {
    for (Slot *s = slots; s; s = s->next)
        if (s->free.load(std::memory_order_acquire)) return s;
    return nullptr;
}
// CHECK-DAG: error: wtc: take_free() is declared lock-free but can block
WTC_LOCK_FREE Slot *take_free() {
    for (Slot *s = slots; s; s = s->next) {
        bool expected = true;
        if (s->free.compare_exchange_strong(expected, false, std::memory_order_acquire)) return s;
    }
    return nullptr;
}
// CHECK-DAG: error: wtc: find_by_state() is declared lock-free but can block
WTC_LOCK_FREE Slot *find_by_state() {
    for (Slot *s = slots; s; s = s->next) switch (s->state.load(std::memory_order_acquire)) {
        case 1: return s;
        default: break;
        }
    return nullptr;
}
// CHECK-DAG: error: wtc: find_by_part() is declared lock-free but can block
WTC_LOCK_FREE Slot *find_by_part() {
    for (Slot *s = slots; s; s = s->next)
        for (int i = 0; i < 4; ++i)
            if (s->parts[i].load(std::memory_order_acquire)) return s;
    return nullptr;
}
// What it looks for need not be atomic: a plain field that is written once
// the slot is in the ring, and unlinked for it. Nor be a field: a mark on
// the link.
struct Reused {
    std::atomic<Reused *> link{nullptr};
    long filled = 0;
};
std::atomic<Reused *> reused{nullptr};
void refill(Reused *r) { r->filled = 1; }
// CHECK-DAG: error: wtc: find_filled() is declared lock-free but can block
WTC_LOCK_FREE Reused *find_filled() {
    for (Reused *r = reused.load(std::memory_order_acquire); r; r = r->link.load(std::memory_order_acquire))
        if (r->filled) return r;
    return nullptr;
}
static Reused *bare(Reused *r) {
    return reinterpret_cast<Reused *>(reinterpret_cast<uintptr_t>(r) & ~uintptr_t{1});
}
// CHECK-DAG: error: wtc: find_unmarked() is declared lock-free but can block
WTC_LOCK_FREE Reused *find_unmarked() {
    for (Reused *r = reused.load(std::memory_order_acquire); r;) {
        Reused *next = r->link.load(std::memory_order_acquire);
        if (!(reinterpret_cast<uintptr_t>(next) & 1)) return r;
        r = bare(next);
    }
    return nullptr;
}
// The same with a shared cursor, moved on by compare-and-swap as a queue's
// tail is, but for what the slot holds.
// CHECK-DAG: error: wtc: round_robin() is declared lock-free but can block
WTC_LOCK_FREE Slot *round_robin() {
    for (;;) {
        Slot *s = turn.load(std::memory_order_acquire);
        if (s->ready) return s;
        Slot *n = s->link.load(std::memory_order_acquire);
        if (!n) return nullptr;
        turn.compare_exchange_strong(s, n, std::memory_order_acq_rel);
    }
}

int spin_limit = 1000;
unsigned most = ~0u;

int main() {}
