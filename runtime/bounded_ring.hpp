// wtc::rt::bounded_ring: a bounded linearisable FIFO queue whose capacity
// is exact, for the queues programs bound themselves (spdlog's
// mpmc_blocking_queue over circular_q): a push that finds the queue full
// fails, and a push that overruns removes the oldest element and appends
// its own in one step. The waiting forms (wait while full, wait while
// empty) are the shim's (shim/bounded.hpp, runtime/waiter.hpp); this file
// is the queue alone, and none of its operations sleeps.
//
// The contract, stated against the original, a ring under a mutex:
//
//   - The queue never holds more than `capacity` elements, and a push
//     fails (or, in the shim, waits) only when, at a point inside the
//     call, it holds exactly `capacity`. Not "capacity plus the operations
//     in flight", and not less: a push and a pop each take effect at one
//     atomic step on the queue's counters, the same step that decides
//     whether they may, so the sequence of those steps is a sequence of
//     operations on a sequential bounded queue and every answer is the
//     one that queue gives. (The argument is in docs/lifting.md, "The
//     bound".)
//   - FIFO over all producers, not only per producer: the element a pop
//     returns is the one whose push took the ticket the pop takes.
//   - A push that overruns, when the queue is full, removes the oldest
//     element and appends its own at one step, so two such pushes overrun
//     two elements, never three, whatever runs between them; at capacity
//     zero it drops its own element, as the original does.
//   - size() is exact: the counters at one instant.
//   - The count of overruns is approximate while an overrun is in flight:
//     it is incremented just after the step that overran, so a reader can
//     see the queue after an overrun and the count before it. It is exact
//     once the pushes have returned.
//
// Design. Two counters of tickets, head (pops taken) and tail (pushes
// taken), and a ring of R cells, R the least power of two at or above the
// capacity, and at least two. Ticket i is cell i mod R. Each cell carries a
// sequence number, as in Vyukov's bounded queue: i when it is free for the
// push of ticket i, i + 1 once that push has filled it, i + R once the pop
// of ticket i has emptied it, which is the next lap's push's ticket.
//
// What differs from Vyukov's queue is where fullness and emptiness are
// decided. There a push is refused when its cell is still occupied, which
// it also is while a pop that has taken that cell's ticket is still moving
// the element out: a pop preempted at that point makes the queue look full
// to every producer, although its element has left the queue. That is
// "capacity minus the pops in flight", and it is observable: a discarding
// push would discard where the original had room. Here a push compares
// tail with head, the pops taken, not finished, and is refused only when
// tail - head >= capacity; once it has its ticket it waits, if it must,
// for the pop of the previous lap to finish with the cell. Symmetrically a
// pop is refused only when head == tail, and once it has its ticket it
// waits for the push of that ticket to fill the cell. Those waits are on
// operations already in progress, never on one that has not started.
//
// Two layouts of the counters.
//
//   split   head and tail are separate words on separate lines. A push
//           reads tail, then head, and takes its ticket with a
//           compare-and-swap of tail (a store, with one producer); a pop
//           reads head, then tail, and takes its ticket with a compare-
//           and-swap of head (a store, with one consumer). The second read
//           is what makes a pop's refusal exact: at the moment it is made
//           head cannot have moved backwards, so tail - head was at least
//           what the reads give. A push refuses only once a third read
//           finds tail where the first did: with several producers, others
//           may push and consumers pop past the tail it read before it
//           reads head, and the difference of the two reads is then no
//           count at all. The consumers keep tail as they
//           last read it, a value tail has only grown from: an element by
//           that copy is an element, and only an apparent empty queue reads
//           tail itself. Used unless the queue overruns.
//   packed  head and tail are the two halves of one 64-bit word, and every
//           operation is one compare-and-swap of it. An overrun must take
//           the oldest element's ticket and its own at once; with two
//           words a push could take the slot an overrun freed before the
//           overrun had pushed, and the queue would be, for a moment, at
//           capacity + 1, which a discarding push or size() would see.
//           A batch needs it too: its size is the least of what it asks and
//           what the other counter allows, so it must be decided at the
//           step that claims it, not only bounded by it. With two words a
//           batched pop reads tail, takes k by it and moves head later; a
//           batched push in between still sees the old head, so each sees
//           the queue before the other, and the two sizes are no outcome
//           of the original's mutex (two elements queued, capacity four,
//           both asking for ten: the pop takes two and the push appends
//           two, where the original gives two and four, or four and two).
//           Used when the queue overruns or takes batches.
//
// The split layout's counters are 64-bit and do not wrap: a thread may be
// stopped between any two of its steps for as long as the others take to
// move a counter by 2^31 or 2^32, less than a minute, and must not take a
// count that old for a new one. A consumer that stored the tail it had read
// that long ago would tell the others that an empty queue holds elements;
// one that took its ticket then would find head at its old value again. The
// packed layout's are 32-bit and wrap. There each step is one
// compare-and-swap of both counters, decided from the very word it replaces,
// so a word that has come round is a state in which that step is right; its
// comparisons are of differences, below 2^31 because the capacity is at most
// 2^30. A cell's sequence number is its ticket's low 32 bits in both: only
// the operations of one cell's neighbouring laps meet in it.
//
// The sides. With one producer (or one consumer) its counter is written
// by a plain store; the compiler proves the side single before it says
// so, and with WTC_CHECK the queue checks it, as the other queues do. The
// packed layout takes every ticket with a compare-and-swap whatever the
// sides, since both sides write the one word (and an overrun makes every
// producer a consumer as well).
//
// With the counter taken first and the cell filled after, as above, a pop of
// the ticket a push has taken waits while the push constructs its element, even
// with one producer and one consumer; and a push waits while the pop of the
// previous lap moves its element out: every operation is blocking, on every
// topology. Built settled (the shim's settled tags), a single side changes the
// order of its steps, in the split layout, so that the other side never waits
// for it, as in the classic two-index ring ("Specifying concurrent program
// modules", TOPLAS 1983):
//
//   one producer   fills the cell of ticket t, then stores tail = t + 1.
//                  Every ticket below tail is filled, so no pop waits for
//                  a push: a pop is wait-free with one consumer and
//                  lock-free (its compare-and-swap fails only to another
//                  pop's) with many. The push takes effect at its store.
//   one consumer   moves the element of ticket h out and frees the cell,
//                  then stores head = h + 1, so head counts finished pops.
//                  A push admitted by tail - head < capacity <= R then
//                  finds the previous lap's pop finished with its cell,
//                  and no push waits for a pop: a push is wait-free with
//                  one producer and lock-free with many. The pop takes
//                  effect at its store; before it only the consumer can
//                  see the element, so an answer of full until then is an
//                  answer the original's mutex gives (the push ordered
//                  before the pop), and the bound stays exact.
//
// What still waits: with many producers and one consumer, a pop waits for
// the push that took its ticket to fill it; with one producer and many
// consumers, a push waits for the previous lap's pop of its cell, which
// may still be moving out. With many on both sides both waits remain.
// Either way the waits are on an operation already in progress.
//
// With one producer, settled, the copy or move that a push of an element
// runs must not push to the same ring: ticket t is not taken until the
// element is built, so the inner push would take it too, and one of the two
// elements would be lost. With WTC_CHECK such a push aborts. Every other
// form takes the ticket first, and an inner push takes the next one.
//
// It is not the default because it costs: the other side meets the cell
// only after it is published, where with the ticket first it overlaps
// the fill, and the spsc ring ran at 0.62 and the spmc one at 0.73 of the
// default's throughput (one machine of two). So it is what a program gets
// only where a path requires the other side not to wait.
//
// Elements. A push constructs its element in the cell from its argument
// (by move or copy) only after it has its ticket, so a failed push leaves
// its argument untouched; a pop hands the element to its taker and
// destroys it in the cell. The element's move and destructor must not
// throw: a ticket taken is a promise to fill or empty a cell, and an
// exception between would leave the next lap waiting for ever, so the
// program ends instead (the shim's queues do the same). The destructor
// destroys the elements still queued and must run after every operation
// has returned.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <thread>
#include <type_traits>
#include <utility>

#include "element.hpp"

#ifdef WTC_CHECK
#include <pthread.h>

#include "own_push.hpp"
#endif

// With WTC_TEST_PUSH_STEPS, a push of the split layout calls
// wtc_test_push_step between reading tail and reading head, where
// runtime/test/bounded_test.cpp holds it while other threads move both
// counters. Nothing otherwise.
#ifdef WTC_TEST_PUSH_STEPS
extern "C" void wtc_test_push_step();
#define WTC_TEST_PUSH_STEP() wtc_test_push_step()
#else
#define WTC_TEST_PUSH_STEP() ((void)0)
#endif

// With WTC_TEST_POP_STEPS, a pop of the split layout calls
// wtc_test_pop_step between reading tail and storing it for the other
// consumers, and the ring has test_pass, with which the same test counts
// 2^31 operations without making them. Nothing otherwise.
#ifdef WTC_TEST_POP_STEPS
extern "C" void wtc_test_pop_step();
#define WTC_TEST_POP_STEP() wtc_test_pop_step()
#else
#define WTC_TEST_POP_STEP() ((void)0)
#endif

// With WTC_TEST_BATCH_STEPS, a batch calls wtc_test_batch_step between
// deciding its size and claiming its tickets (side 0: a push, 1: a pop),
// where runtime/test/c_queue_test.cpp holds it to cross it with a batch of
// the other side. Nothing otherwise.
#ifdef WTC_TEST_BATCH_STEPS
extern "C" void wtc_test_batch_step(int side);
#define WTC_TEST_BATCH_STEP(side) wtc_test_batch_step(side)
#else
#define WTC_TEST_BATCH_STEP(side) ((void)0)
#endif

namespace wtc::rt {

template <class T, unsigned kLine = 64>
class bounded_ring {
public:
    static constexpr std::size_t kMaxCapacity = std::size_t{1} << 30;

    // manyProducers / manyConsumers: whether more than one thread may push
    // / pop over the queue's life. overrun: whether push_overrun may be
    // called; batches: whether try_push_n and consume_n may. Either
    // chooses the packed layout.
    // settled: whether a single side publishes its counter only after its
    // cell's step ("The sides"); the split layout only.
    bounded_ring(std::size_t capacity, bool manyProducers, bool manyConsumers, bool overrun, bool batches = false,
                 bool settled = false)
        : cap_(static_cast<std::uint32_t>(capacity)),
          mask_(ringSize(capacity) - 1),
          packed_(overrun || batches),
          overrun_(overrun),
          mp_(manyProducers || overrun),
          mc_(manyConsumers || overrun),
          settled_(settled) {
        if (capacity > kMaxCapacity) {
            std::fprintf(stderr, "wtc: bounded queue of capacity %zu: at most %zu\n", capacity, kMaxCapacity);
            std::abort();
        }
        cells_ = static_cast<cell*>(::operator new(sizeof(cell) * (mask_ + 1), std::align_val_t{alignof(cell)}));
        for (std::uint32_t i = 0; i <= mask_; ++i) ::new (&cells_[i]) cell(i);
    }

    ~bounded_ring() {
        std::uint32_t h, t;  // the low halves are enough, and the packed ones wrap
        if (packed_) {
            const std::uint64_t s = state_.load(std::memory_order_relaxed);
            h = headOf(s);
            t = tailOf(s);
        } else {
            h = static_cast<std::uint32_t>(head_.load(std::memory_order_relaxed));
            t = static_cast<std::uint32_t>(tail_.load(std::memory_order_relaxed));
        }
        for (; h != t; ++h) cells_[h & mask_].elem()->~T();
        for (std::uint32_t i = 0; i <= mask_; ++i) cells_[i].~cell();
        ::operator delete(cells_, std::align_val_t{alignof(cell)});
    }

    bounded_ring(const bounded_ring&) = delete;
    bounded_ring& operator=(const bounded_ring&) = delete;

    std::size_t capacity() const { return cap_; }
    bool overruns() const { return packed_; }

    // Appends v (moved from when it is an rvalue) unless the queue is full;
    // false, and v untouched, when it is.
    template <class V>
    bool try_push(V&& v) noexcept {
#ifdef WTC_CHECK
        if (!mp_) claim(producer_, "producer");
#endif
        std::uint64_t t;
        if (packed_) {
            std::uint64_t s = state_.load(std::memory_order_seq_cst);
            for (;;) {
                const std::uint32_t at = tailOf(s);
                if (at - headOf(s) >= cap_) return false;
                t = at;
                if (state_.compare_exchange_weak(s, pack(headOf(s), at + 1), std::memory_order_seq_cst)) break;
            }
        } else {
            for (;;) {
                t = tail_.load(std::memory_order_seq_cst);
                WTC_TEST_PUSH_STEP();
                const std::uint64_t h = head_.load(std::memory_order_seq_cst);
                if (t - h >= cap_) {
                    // Exact only if tail still held t when head was read:
                    // other producers may have pushed, and consumers popped
                    // past t, in between, and then h is beyond t and t - h
                    // wraps. A tail read again after head that still equals
                    // t was t at that read, so t - h is the count at one
                    // instant, and at least the capacity.
                    if (tail_.load(std::memory_order_seq_cst) != t) continue;
                    return false;
                }
                if (!mp_) {
                    if (settled_) {
                        // Fill, then publish: no pop of this ticket waits.
#ifdef WTC_CHECK
                        const own_push_check own(filling_, this, "settled bounded ring");
#endif
                        fill(t, std::forward<V>(v));
                        tail_.store(t + 1, std::memory_order_seq_cst);
                        return true;
                    }
                    tail_.store(t + 1, std::memory_order_seq_cst);
                    break;
                }
                if (tail_.compare_exchange_weak(t, t + 1, std::memory_order_seq_cst)) break;
            }
        }
        fill(t, std::forward<V>(v));
        return true;
    }

    // Appends v; when the queue is full, removes the oldest element first,
    // at the same step, and returns true. At capacity zero v itself is
    // dropped. Only on a queue built with overrun.
    template <class V>
    bool push_overrun(V&& v) noexcept {
        if (!overrun_) {
            std::fprintf(stderr,
                         "wtc: an overrunning push on bounded queue %p, which the compiler built without "
                         "one\n",
                         static_cast<void*>(this));
            std::abort();
        }
        if (cap_ == 0) {
            overruns_.fetch_add(1, std::memory_order_relaxed);
            return true;
        }
        std::uint64_t s = state_.load(std::memory_order_seq_cst);
        for (;;) {
            const std::uint32_t h = headOf(s), t = tailOf(s);
            const bool full = t - h >= cap_;
            if (state_.compare_exchange_weak(s, pack(full ? h + 1 : h, t + 1), std::memory_order_seq_cst)) {
                if (full) {
                    // The oldest first: at R == capacity it is the cell
                    // this push fills.
                    take(h, [](T&&) noexcept {});
                    overruns_.fetch_add(1, std::memory_order_relaxed);
                }
                fill(t, std::forward<V>(v));
                return full;
            }
        }
    }

    // Moves the oldest element to f(T&&) and returns true; false when the
    // queue is empty.
    template <class F>
    bool consume(F&& f) noexcept {
#ifdef WTC_CHECK
        if (!mc_) claim(consumer_, "consumer");
#endif
        std::uint64_t h;
        if (packed_) {
            std::uint64_t s = state_.load(std::memory_order_seq_cst);
            for (;;) {
                const std::uint32_t at = headOf(s);
                if (at == tailOf(s)) return false;
                h = at;
                if (state_.compare_exchange_weak(s, pack(at + 1, tailOf(s)), std::memory_order_seq_cst)) break;
            }
        } else {
            for (;;) {
                h = head_.load(std::memory_order_seq_cst);
                // A tail read earlier is a lower bound of tail, so an element
                // by it is an element; only an apparent lack of one reads
                // tail again, after head, as the refusal must. Acquire and
                // release: the tail this copy was read from then happens
                // before this pop's step, as the argument needs.
                if (tail_seen_.load(std::memory_order_acquire) <= h) {
                    const std::uint64_t t = tail_.load(std::memory_order_seq_cst);
                    WTC_TEST_POP_STEP();
                    tail_seen_.store(t, std::memory_order_release);
                    if (h == t) return false;
                }
                if (!mc_) {
                    if (settled_) {
                        // Take, then publish: head counts finished pops,
                        // and no push admitted by it waits for this cell.
                        take(h, f);
                        head_.store(h + 1, std::memory_order_seq_cst);
                        return true;
                    }
                    head_.store(h + 1, std::memory_order_seq_cst);
                    break;
                }
                if (head_.compare_exchange_weak(h, h + 1, std::memory_order_seq_cst)) break;
            }
        }
        take(h, f);
        return true;
    }

    // A run of pushes at one step: appends the first k of the n elements
    // src(0), src(1), ... and returns k, the least of n and the room the
    // queue had at that step; 0, and src never called, when it was full.
    // The k elements are adjacent in the queue whatever other producers
    // do, as a batch appended under the original's mutex is: k is decided
    // from head and tail and the k tickets taken by one compare-and-swap
    // of the packed word, which fails if either counter moved since it was
    // read. src(j) is called once for each j < k, in order, after that
    // step. Only on a queue built with batches.
    template <class Src>
    std::size_t try_push_n(std::size_t n, Src&& src) noexcept {
#ifdef WTC_CHECK
        if (!mp_) claim(producer_, "producer");
#endif
        if (!packed_) noBatches();
        if (n == 0) return 0;
        std::uint32_t t, k;
        std::uint64_t s = state_.load(std::memory_order_seq_cst);
        for (;;) {
            t = tailOf(s);
            const std::uint32_t used = t - headOf(s);
            if (used >= cap_) return 0;
            k = static_cast<std::uint32_t>(n < cap_ - used ? n : cap_ - used);
            WTC_TEST_BATCH_STEP(0);
            if (state_.compare_exchange_weak(s, pack(headOf(s), t + k), std::memory_order_seq_cst)) break;
        }
        for (std::uint32_t j = 0; j < k; ++j) fill(t + j, src(j));
        return k;
    }

    // A run of pops at one step: moves the oldest k elements to f(T&&), in
    // order, and returns k, the least of n and the number the queue held
    // at that step; 0 when it was empty. The k elements are the adjacent
    // ones at the head, as a batch taken under the original's mutex is,
    // whatever other consumers do: k is decided from head and tail and the
    // k tickets taken by one compare-and-swap of the packed word, so two
    // consumers' batches are disjoint runs of tickets, each the run at the
    // head at its step. Each cell is read only after its push has filled
    // it (take). Only on a queue built with batches.
    template <class F>
    std::size_t consume_n(std::size_t n, F&& f) noexcept {
#ifdef WTC_CHECK
        if (!mc_) claim(consumer_, "consumer");
#endif
        if (!packed_) noBatches();
        if (n == 0) return 0;
        std::uint32_t h, k;
        std::uint64_t s = state_.load(std::memory_order_seq_cst);
        for (;;) {
            h = headOf(s);
            const std::uint32_t held = tailOf(s) - h;
            if (held == 0) return 0;
            k = static_cast<std::uint32_t>(n < held ? n : held);
            WTC_TEST_BATCH_STEP(1);
            if (state_.compare_exchange_weak(s, pack(h + k, tailOf(s)), std::memory_order_seq_cst)) break;
        }
        for (std::uint32_t j = 0; j < k; ++j) take(h + j, f);
        return k;
    }

    // The number of elements at one instant: pushes taken minus pops
    // taken. In the split layout, head read twice around tail: equal reads
    // mean head held that value when tail was read.
    std::size_t size() const noexcept {
        if (packed_) {
            const std::uint64_t s = state_.load(std::memory_order_seq_cst);
            return tailOf(s) - headOf(s);
        }
        for (;;) {
            const std::uint64_t h = head_.load(std::memory_order_seq_cst);
            const std::uint64_t t = tail_.load(std::memory_order_seq_cst);
            if (head_.load(std::memory_order_seq_cst) == h) return t - h;
        }
    }

    std::size_t overrun_counter() const noexcept { return overruns_.load(std::memory_order_relaxed); }
    void reset_overrun_counter() noexcept { overruns_.store(0, std::memory_order_relaxed); }

#ifdef WTC_TEST_POP_STEPS
    // The split layout, empty and with no operation at a cell: leaves it as
    // n pushes, each popped at once, would. n is a multiple of the cells.
    void test_pass(std::uint64_t n) {
        head_.fetch_add(n);
        tail_.fetch_add(n);
        for (std::uint32_t i = 0; i <= mask_; ++i)
            cells_[i].seq.store(static_cast<std::uint32_t>(cells_[i].seq.load() + n));
    }
#endif

private:
    struct cell {
        explicit cell(std::uint32_t i) : seq(i) {}
        std::atomic<std::uint32_t> seq;
        alignas(T) unsigned char raw[sizeof(T)];
        T* elem() { return std::launder(reinterpret_cast<T*>(raw)); }
    };

    // At least two cells: with one, "filled for ticket t" (t + 1) and "free
    // for ticket t + 1" (t + R) would be the same sequence number.
    static std::uint32_t ringSize(std::size_t capacity) {
        std::uint32_t r = 2;
        while (r < capacity && r < kMaxCapacity) r <<= 1;
        return r;
    }
    static std::uint32_t headOf(std::uint64_t s) { return static_cast<std::uint32_t>(s >> 32); }
    static std::uint32_t tailOf(std::uint64_t s) { return static_cast<std::uint32_t>(s); }
    static std::uint64_t pack(std::uint32_t h, std::uint32_t t) { return std::uint64_t{h} << 32 | t; }

    static void relax() {
#if defined(__x86_64__) || defined(__i386__)
        __builtin_ia32_pause();
#elif defined(__aarch64__)
        asm volatile("yield");
#endif
    }

    // The other operation at the cell is between two stores, or has lost its
    // processor there, and with more threads than processors it needs this
    // one: six producers and six consumers on four processors made 0.4 M
    // operations a second when they only spun, and make 24 M. A longer spin
    // than this falls back into it now and then (1024 did, at a few threads
    // more than processors), and with a processor for each thread the turn is
    // seldom given up.
    static void waitAt(unsigned spin) {
        if (spin < 64) relax();
        else std::this_thread::yield();
    }

    // The push of ticket t: waits for the previous lap's pop to have emptied
    // the cell, then fills it. Built settled, with one consumer, in the split
    // layout, the cell is always empty already (see "The sides").
    template <class V>
    void fill(std::uint64_t ticket, V&& v) noexcept {
        const std::uint32_t t = static_cast<std::uint32_t>(ticket);
        cell& c = cells_[t & mask_];
        for (unsigned spin = 0; c.seq.load(std::memory_order_acquire) != t; ++spin) waitAt(spin);
        wtc::rt::make_at<T>(static_cast<void*>(c.raw), std::forward<V>(v));
        c.seq.store(t + 1, std::memory_order_release);
    }

    // The pop of ticket h: waits for its push to have filled the cell, then
    // hands the element out and frees the cell for the next lap. Built settled,
    // with one producer, in the split layout, the cell is always filled
    // already.
    template <class F>
    void take(std::uint64_t ticket, F&& f) noexcept {
        const std::uint32_t h = static_cast<std::uint32_t>(ticket);
        cell& c = cells_[h & mask_];
        for (unsigned spin = 0; c.seq.load(std::memory_order_acquire) != h + 1; ++spin) waitAt(spin);
        T* e = c.elem();
        f(std::move(*e));
        e->~T();
        c.seq.store(h + mask_ + 1, std::memory_order_release);
    }

    [[noreturn]] void noBatches() const noexcept {
        std::fprintf(stderr, "wtc: a batch on bounded queue %p, which was built without batches\n",
                     static_cast<const void*>(this));
        std::abort();
    }

#ifdef WTC_CHECK
    void claim(std::atomic<std::uintptr_t>& side, const char* what) {
        thread_local const std::uintptr_t me = static_cast<std::uintptr_t>(pthread_self());
        std::uintptr_t seen = side.load(std::memory_order_relaxed);
        if (seen == me) return;
        if (seen == 0 && side.compare_exchange_strong(seen, me, std::memory_order_relaxed)) return;
        if (seen == me) return;
        std::fprintf(stderr,
                     "wtc: bounded queue contract violated: a second %s thread on queue %p (first %#lx, "
                     "now %#lx)\n",
                     what, static_cast<void*>(this), static_cast<unsigned long>(seen),
                     static_cast<unsigned long>(me));
        std::abort();
    }
    std::atomic<std::uintptr_t> producer_{0}, consumer_{0};
    bool filling_ = false;  // the one producer's (own_push.hpp)
#endif

    // Read-only after construction.
    const std::uint32_t cap_;
    const std::uint32_t mask_;
    const bool packed_, overrun_, mp_, mc_, settled_;
    cell* cells_ = nullptr;
    // Split layout: the consumers' line, with tail as a consumer last read
    // it, and the producers' line. The copy only lags, and is refreshed when
    // it makes the queue look empty, which keeps a pop from reading the
    // producers' line on every operation. The producers keep no such copy
    // of head: when the queue is full, as it is whenever the consumer is the
    // slower side, every push would refresh it, a store on the producers'
    // contended line, which measured slower than reading head.
    alignas(kLine) std::atomic<std::uint64_t> head_{0};
    std::atomic<std::uint64_t> tail_seen_{0};
    alignas(kLine) std::atomic<std::uint64_t> tail_{0};
    // Packed layout: head in the high half, tail in the low.
    alignas(kLine) std::atomic<std::uint64_t> state_{0};
    alignas(kLine) std::atomic<std::size_t> overruns_{0};
    char pad_[kLine];
};

}  // namespace wtc::rt
