// Algorithms that are lock-free or wait-free, each written as it is found
// in practice, and each accepted: what the check refuses must be a wait.
// Every way round their loops is one another thread's progress sent them
// (a compare-and-swap that failed on the value just read, a location that
// changed between two reads, a tail helped on by one link), or counts or
// walks something of the thread's own (LoopPaths.h). waits-refused.cpp has
// their neighbours that wait.
//
// RUN: %clangxx -std=c++20 -I%shim -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --lift-cir-to-wtc --queue-ownership-analysis --wtc-specialize --wtc-check-progress -o /dev/null 2>&1 | FileCheck %s
//
// CHECK-NOT: error:

#include "progress.hpp"

#include <atomic>
#include <cstdint>

struct Node {
    Node *next = nullptr;
    long value = 0;
};
struct Link {
    std::atomic<Link *> next{nullptr};
    std::atomic<long> state{0};
    long value = 0;
};

// Treiber's stack. The push's expected value is the new node's own link,
// which a failed compare-and-swap refreshes.
std::atomic<Node *> top{nullptr};
// CHECK-DAG: remark: wtc: treiber_push(Node*) is declared lock-free: nothing it reaches blocks
WTC_LOCK_FREE void treiber_push(Node *n) {
    n->next = top.load(std::memory_order_relaxed);
    while (!top.compare_exchange_weak(n->next, n, std::memory_order_release, std::memory_order_relaxed)) {}
}
// Empty is an answer, given from inside the loop.
// CHECK-DAG: remark: wtc: treiber_pop() is declared lock-free: nothing it reaches blocks
WTC_LOCK_FREE Node *treiber_pop() {
    for (;;) {
        Node *old = top.load(std::memory_order_acquire);
        if (!old) return nullptr;
        if (top.compare_exchange_weak(old, old->next, std::memory_order_acquire)) return old;
    }
}
// CHECK-DAG: remark: wtc: take_all(long&) is declared wait-free: it is
WTC_WAIT_FREE void take_all(long &sum) {
    for (Node *n = top.exchange(nullptr, std::memory_order_acquire); n; n = n->next) sum += n->value;
}

// Michael and Scott's queue: a thread that finds the tail behind helps it
// on, and goes round again whether its help was needed or not.
std::atomic<Link *> head{nullptr}, tail{nullptr};
// CHECK-DAG: remark: wtc: ms_enqueue(Link*) is declared lock-free: nothing it reaches blocks
WTC_LOCK_FREE void ms_enqueue(Link *node) {
    for (;;) {
        Link *t = tail.load(std::memory_order_acquire);
        Link *next = t->next.load(std::memory_order_acquire);
        if (t != tail.load(std::memory_order_acquire)) continue;
        if (next == nullptr) {
            if (t->next.compare_exchange_weak(next, node, std::memory_order_release)) {
                tail.compare_exchange_strong(t, node, std::memory_order_release);
                return;
            }
        } else {
            tail.compare_exchange_strong(t, next, std::memory_order_release);
        }
    }
}
// CHECK-DAG: remark: wtc: ms_dequeue(long&) is declared lock-free: nothing it reaches blocks
WTC_LOCK_FREE bool ms_dequeue(long &out) {
    while (true) {
        Link *h = head.load(std::memory_order_acquire);
        Link *t = tail.load(std::memory_order_acquire);
        Link *next = h->next.load(std::memory_order_acquire);
        if (h == head.load(std::memory_order_acquire)) {
            if (h == t) {
                if (next == nullptr) return false;
                tail.compare_exchange_strong(t, next, std::memory_order_release);
            } else {
                out = next->value;
                if (head.compare_exchange_strong(h, next, std::memory_order_acq_rel)) return true;
            }
        }
    }
}

// A ring for one producer and one consumer, each with the other's index
// cached: full and empty are answers.
struct Ring {
    std::atomic<uint64_t> tail{0}, head{0};
    uint64_t cached_head = 0, cached_tail = 0;
    int cells[64];
    bool try_push(int v) {
        const uint64_t t = tail.load(std::memory_order_relaxed);
        if (t - cached_head == 64) {
            cached_head = head.load(std::memory_order_acquire);
            if (t - cached_head == 64) return false;
        }
        cells[t % 64] = v;
        tail.store(t + 1, std::memory_order_release);
        return true;
    }
    bool try_pop(int &v) {
        const uint64_t h = head.load(std::memory_order_relaxed);
        if (h == cached_tail && h == (cached_tail = tail.load(std::memory_order_acquire))) return false;
        v = cells[h % 64];
        head.store(h + 1, std::memory_order_release);
        return true;
    }
};
Ring ring;
// CHECK-DAG: remark: wtc: ring_push(int) is declared wait-free within 16 steps: it is
WTC_WAIT_FREE_WITHIN(16) bool ring_push(int v) { return ring.try_push(v); }
// CHECK-DAG: remark: wtc: ring_pop(int&) is declared wait-free within 16 steps: it is
WTC_WAIT_FREE_WITHIN(16) bool ring_pop(int &v) { return ring.try_pop(v); }
// A batch: at most n of them, and it stops at a full ring.
// CHECK-DAG: remark: wtc: ring_push_some(int const*, int) is declared wait-free: it is
WTC_WAIT_FREE int ring_push_some(const int *v, int n) {
    int done = 0;
    while (done < n && ring.try_push(v[done])) ++done;
    return done;
}

// A maximum, by compare-and-swap; leaves when there is nothing to do.
std::atomic<long> maximum{0};
// CHECK-DAG: remark: wtc: fetch_max(long) is declared lock-free: nothing it reaches blocks
WTC_LOCK_FREE long fetch_max(long x) {
    long seen = maximum.load(std::memory_order_relaxed);
    while (seen < x && !maximum.compare_exchange_weak(seen, x, std::memory_order_relaxed)) {}
    return seen;
}
// A sum in floating point: the loop is the program's, or the library's.
std::atomic<double> total{0};
// CHECK-DAG: remark: wtc: add_double(double) is declared lock-free: nothing it reaches blocks
WTC_LOCK_FREE void add_double(double d) {
    double old = total.load(std::memory_order_relaxed);
    while (!total.compare_exchange_weak(old, old + d, std::memory_order_relaxed)) {}
}
// CHECK-DAG: remark: wtc: fetch_add_double(double) is declared lock-free: nothing it reaches blocks
WTC_LOCK_FREE void fetch_add_double(double d) { total.fetch_add(d, std::memory_order_relaxed); }

// A reference taken only while there is one: std::weak_ptr's lock.
std::atomic<long> references{1};
// CHECK-DAG: remark: wtc: acquire_unless_zero() is declared lock-free: nothing it reaches blocks
WTC_LOCK_FREE bool acquire_unless_zero() {
    long n = references.load(std::memory_order_relaxed);
    do {
        if (n == 0) return false;
    } while (!references.compare_exchange_weak(n, n + 1, std::memory_order_acquire));
    return true;
}
// A free bit of a word; the program's own name for the compare-and-swap.
std::atomic<uint64_t> bitmap{0};
static bool swap_word(std::atomic<uint64_t> &w, uint64_t &seen, uint64_t want) {
    return w.compare_exchange_weak(seen, want, std::memory_order_acquire, std::memory_order_relaxed);
}
// CHECK-DAG: remark: wtc: claim_bit() is declared lock-free: nothing it reaches blocks
WTC_LOCK_FREE int claim_bit() {
    uint64_t seen = bitmap.load(std::memory_order_relaxed);
    while (seen != ~uint64_t{0}) {
        const int bit = __builtin_ctzll(~seen);
        if (swap_word(bitmap, seen, seen | uint64_t{1} << bit)) return bit;
    }
    return -1;
}
// Harris's list marks a node through its link; the mark taken off a pointer
// is still the pointer read.
std::atomic<uintptr_t> marked{0};
// CHECK-DAG: remark: wtc: mark_link() is declared lock-free: nothing it reaches blocks
WTC_LOCK_FREE bool mark_link() {
    for (;;) {
        uintptr_t link = marked.load(std::memory_order_acquire);
        if (link & 1) return false;
        if (marked.compare_exchange_strong(link, link | 1, std::memory_order_acq_rel)) return true;
    }
}

// A sequence lock's writer, of which there is one: it waits for nobody.
std::atomic<unsigned> sequence{0};
std::atomic<long> guarded[2];
// CHECK-DAG: remark: wtc: seqlock_write(long, long) is declared wait-free within 32 steps: it is
WTC_WAIT_FREE_WITHIN(32) void seqlock_write(long a, long b) {
    const unsigned s = sequence.load(std::memory_order_relaxed);
    sequence.store(s + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    guarded[0].store(a, std::memory_order_relaxed);
    guarded[1].store(b, std::memory_order_relaxed);
    sequence.store(s + 2, std::memory_order_release);
}

// A hazard pointer's publication: again only if the source changed.
std::atomic<Node *> hazards[8];
// CHECK-DAG: remark: wtc: protect(std::atomic<Node*> const&, int) is declared lock-free: nothing it reaches blocks
WTC_LOCK_FREE Node *protect(const std::atomic<Node *> &source, int slot) {
    Node *p = source.load(std::memory_order_relaxed);
    for (;;) {
        hazards[slot].store(p, std::memory_order_seq_cst);
        Node *again = source.load(std::memory_order_seq_cst);
        if (again == p) return p;
        p = again;
    }
}
// CHECK-DAG: remark: wtc: protect_top(int) is declared lock-free: nothing it reaches blocks
WTC_LOCK_FREE Node *protect_top(int slot) {
    Node *p;
    do {
        p = top.load(std::memory_order_acquire);
        hazards[slot].store(p, std::memory_order_seq_cst);
    } while (p != top.load(std::memory_order_seq_cst));
    return p;
}

// Bounded spins: a while, a for, a countdown, and a test-and-set tried a
// fixed number of times.
std::atomic<bool> ready{false};
// CHECK-DAG: remark: wtc: spin_a_while() is declared wait-free within 256 steps: it is
WTC_WAIT_FREE_WITHIN(256) bool spin_a_while() {
    int i = 0;
    while (i < 64 && !ready.load(std::memory_order_acquire)) {
        __builtin_ia32_pause();
        ++i;
    }
    return i < 64;
}
// CHECK-DAG: remark: wtc: spin_for() is declared wait-free within 400 steps: it is
WTC_WAIT_FREE_WITHIN(400) bool spin_for() {
    for (int i = 0; i < 100 && !ready.load(std::memory_order_acquire); ++i) {}
    return ready.load(std::memory_order_acquire);
}
// CHECK-DAG: remark: wtc: spin_down(unsigned int) is declared wait-free: it is
WTC_WAIT_FREE bool spin_down(unsigned n) {
    while (n-- > 0)
        if (ready.load(std::memory_order_acquire)) return true;
    return false;
}
std::atomic<bool> word{false};
// CHECK-DAG: remark: wtc: try_lock_a_few_times() is declared wait-free: it is
WTC_WAIT_FREE bool try_lock_a_few_times() {
    for (int tries = 0;;) {
        bool expected = false;
        if (word.compare_exchange_strong(expected, true, std::memory_order_acquire)) return true;
        if (++tries == 8) return false;
    }
}

// A counter that reaches its bound within its type: a byte counted to a
// constant it can hold, or to another byte, and a signed number, whose
// overflow is undefined.
extern unsigned char byte_limit;
extern int int_limit;
// CHECK-DAG: remark: wtc: spin_bytes() is declared wait-free: it is
WTC_WAIT_FREE bool spin_bytes() {
    for (uint8_t i = 0; i < 200 && !ready.load(std::memory_order_acquire); ++i) {}
    for (uint8_t i = 0; i < byte_limit && !ready.load(std::memory_order_acquire); ++i) {}
    for (int i = 0; i <= int_limit && !ready.load(std::memory_order_acquire); i += 4) {}
    return ready.load(std::memory_order_acquire);
}

// The search for a free record of a hazard domain, by the number of records
// there are.
struct Record {
    std::atomic<bool> used{false};
    Record *next = nullptr;
};
Record *records;
int record_count = 0;
// CHECK-DAG: remark: wtc: find_record() is declared wait-free: it is
WTC_WAIT_FREE Record *find_record() {
    Record *r = records;
    for (int i = 0; r && i < record_count; ++i) {
        bool expected = false;
        if (r->used.compare_exchange_strong(expected, true, std::memory_order_acquire)) return r;
        r = r->next;
    }
    return nullptr;
}
// A walk of a list to its end, which others add to: it looks for nothing on
// the way, and the check says what it assumes.
// CHECK-DAG: remark: wtc: count_links() is declared lock-free: nothing it reaches blocks
// CHECK-DAG: note: the weakest step: goes round again only when another thread changed what it read, or to go one link further along a chain: lock-free if the chain has an end, which is assumed of one tested for null
WTC_LOCK_FREE long count_links() {
    long n = 0;
    for (Link *l = head.load(std::memory_order_acquire); l; l = l->next.load(std::memory_order_acquire))
        n += l->state.load(std::memory_order_relaxed);
    return n;
}

// A key in a bucket's chain, and in an ordered list: what a node was made
// with, which nobody writes, so that the search waits for nobody.
struct Entry {
    const int key;
    std::atomic<Entry *> next{nullptr};
    explicit Entry(int k) : key(k) {}
};
std::atomic<Entry *> buckets[4];
// CHECK-DAG: remark: wtc: find_key(int) is declared lock-free: nothing it reaches blocks
WTC_LOCK_FREE Entry *find_key(int k) {
    for (Entry *e = buckets[k & 3].load(std::memory_order_acquire); e; e = e->next.load(std::memory_order_acquire))
        if (e->key == k) return e;
    return nullptr;
}
// CHECK-DAG: remark: wtc: find_ordered(int) is declared lock-free: nothing it reaches blocks
WTC_LOCK_FREE bool find_ordered(int k) {
    Entry *e = buckets[0].load(std::memory_order_acquire);
    while (e && e->key < k) e = e->next.load(std::memory_order_acquire);
    return e && e->key == k;
}
// The last link of a list: the null is the next one.
// CHECK-DAG: remark: wtc: last_entry() is declared lock-free: nothing it reaches blocks
WTC_LOCK_FREE Entry *last_entry() {
    Entry *e = buckets[0].load(std::memory_order_acquire);
    if (!e) return nullptr;
    while (Entry *next = e->next.load(std::memory_order_acquire)) e = next;
    return e;
}

// A walk of a tree by recursion that counts as it goes: the recursion is
// the tree's depth, not another thread's.
struct Tree {
    Tree *left = nullptr, *right = nullptr;
};
std::atomic<long> visited{0};
// CHECK-DAG: remark: wtc: visit(Tree const*) is declared wait-free: it is
WTC_WAIT_FREE void visit(const Tree *t) {
    if (!t) return;
    visited.fetch_add(1, std::memory_order_relaxed);
    visit(t->left);
    visit(t->right);
}

// A sum over a member's length: the loop reads atomics, and nothing it
// reads atomically decides how long it is.
struct Counters {
    int n = 8;
    std::atomic<long> each[8];
    long sum() const {
        long s = 0;
        int i = 0;
        while (i < n) s += each[i++].load(std::memory_order_relaxed);
        return s;
    }
};
Counters counters;
// CHECK-DAG: remark: wtc: sum_counters() is declared wait-free: it is
WTC_WAIT_FREE long sum_counters() { return counters.sum(); }

unsigned char byte_limit = 100;
int int_limit = 100;

int main() {
    Node n;
    Link dummy, l;
    head = tail = &dummy;
    long s = 0;
    int v = 0;
    Tree t;
    treiber_push(&n);
    protect(top, 0);
    protect_top(1);
    treiber_pop();
    take_all(s);
    ms_enqueue(&l);
    count_links();
    Entry entry(4);
    buckets[0].store(&entry);
    find_key(4);
    find_ordered(4);
    last_entry();
    spin_bytes();
    ms_dequeue(s);
    ring_push(1);
    ring_pop(v);
    ring_push_some(&v, 1);
    fetch_max(3);
    add_double(1);
    fetch_add_double(1);
    acquire_unless_zero();
    claim_bit();
    mark_link();
    seqlock_write(1, 2);
    spin_a_while();
    spin_for();
    spin_down(3);
    try_lock_a_few_times();
    find_record();
    visit(&t);
    return sum_counters() == 0 ? 0 : 1;
}
