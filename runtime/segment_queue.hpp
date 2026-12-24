// wtc::rt::segment_queue: an unbounded linearisable FIFO queue for any
// number of producers and consumers, or for any number of producers and one
// consumer, over a list of array segments whose cells are taken with one
// fetch-and-add.
//
// The general-purpose queue the shim falls back to wherever the analysis
// cannot prove a side single, and the queue for many producers and one
// consumer. What the compiler must prove for the single-consumer form:
//
//   Over the object's whole lifetime exactly one thread calls try_pop, any
//   number call push, and the destructor runs after all of them have made
//   their last call (ordered by a join or equivalent).
//
// The multi-consumer form needs nothing but the last clause.
//
// Semantics, the dialect's contract (decisions/0003): every push
// happens-before the pop that returns its element; the queue is
// linearisable and FIFO per producer; a producer's batch comes out in its
// order; no capacity. try_pop never blocks on an empty queue, and answers
// empty only when every push that finished before it began has been popped.
// A multi-consumer pop that takes a cell a push has reserved waits for that
// push to fill it, so the pop is not lock-free: its progress is that of a
// lock whose holder is between two stores. The single consumer does not
// wait: at a reserved cell it takes a later full one if there is one, and
// the reserved cell's element when it is filled (pop_one).
//
// Design: the fetch-and-add array queue ("FAAArrayQueue", in "A wait-free
// queue with wait-free memory reclamation", PPoPP 2017 poster, and its
// public implementation). The queue is a list of segments of kSegment
// cells. A push takes the next cell index of the tail segment with a
// fetch-and-add, constructs its element in the cell and marks the cell full;
// a pop takes the next index of the head segment the same way and moves the
// element out. A push whose index falls past the segment's end links a new
// segment holding its element, or moves to the one another push linked; a
// pop past the end moves the head on and retires the segment through hazard
// pointers (hazard.hpp). A segment has 1024 cells, fewer where the elements
// are large (cells_per_segment). There is one allocation per segment, none per
// element, and the producers and the consumers each meet on one counter,
// never on a lock.
//
// A pop that reaches a cell no push has reserved yet (its index is at or
// past the segment's push counter) marks it skipped, and the push that later
// takes that index finds it skipped and takes the next one: this keeps a pop
// from waiting on an empty queue. A pop that reaches a cell a push has
// reserved waits for it, so that a skip never lands inside a batch that has
// already taken its cells; a pop that skipped a cell before a batch took it
// splits the batch, as described below. With one consumer nothing is ever skipped: at a
// cell no push has taken the consumer answers empty and comes back to the
// same cell; at one a push has taken and not filled it looks past it.
//
// A batch takes its cells with one fetch-and-add and fills them in order.
// If a pop skipped one of them in the race described above, the cells after
// it are given up and the rest of the batch is pushed again, so that no
// element of the batch overtakes an earlier one.
//
// The single-consumer form's push is that push, lock-free: its index can
// fall past its segment's end again and again while other pushes fill
// whole segments between its steps. Built with kOneCounter (the shim's
// jiffy tag), its push takes its index from one counter for the
// whole queue instead, as "Jiffy: a fast, memory efficient, wait-free
// multi-producers single-consumer queue" (arXiv 2010.14189) does: with the
// segment's own counter, a push whose index fell past the segment's end
// moved on and took another, and other pushes could fill a whole segment
// between its two steps, so the moves had no bound in its own steps
// (lock-free only). With one counter the index is final; the push then
// finds the segment that holds it (push_one): forward from the tail,
// linking segments that are not there yet, or back from it through the
// segments' prev links when the tail has moved past it meanwhile. Index i
// is cell i - base of the segment whose base is the multiple of kSegment
// below it. Its steps: one fetch-and-add; each time it protects the tail,
// at most kProtectTries + 1 reads of it, and then, rather than a
// protection that can be made to retry for ever, one store that holds
// this queue's segments and one more read (push_one); the segments between
// the tail and its index, which only the pushes in flight put there (the
// queue never holds a gap a finished push left); and the segments linked
// after its fetch-and-add if it was preempted before it read the tail
// again: wait-free, bounded by the pushes in flight when it is not
// preempted, and in any case by the segments linked while it was. The
// push of a segment's second cell links the next segment, so that most
// pushes that cross into one find it already there. It is a form of its
// own, not the default, because it costs: with several producers the
// consumer meets cells taken and not yet filled more often and stays in
// its out-of-order path (0.54-0.72 of the default's throughput at two to
// eight producers, one machine of two), so it is what a program gets only
// where a path requires the push to be wait-free.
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
#include <vector>

#include "element.hpp"
#include "hazard.hpp"
#include "stream_gate.hpp"

#ifdef WTC_CHECK
#include <pthread.h>
#endif

namespace wtc::rt {

// Points where a test may hold a thread or count steps. A queue calls its
// Hooks type's static members there; no_hooks, the default, does nothing,
// and a test passes its own type, so that its hooks live in another
// instantiation and cost the others nothing.
struct no_hooks {
    // In a push, after it has taken its cells and before it fills them.
    static void reserved() {}
    // In a multi-consumer pop: stage 0 after it has seen the queue
    // non-empty and before it takes a cell, stage 1 after it has taken the
    // cell and before it reads the cell's state.
    static void pop_stage(unsigned) {}
    // In the single consumer's pop, after it has found a full cell past
    // its head (among the holes or by walking on) and before it looks at
    // the holes again.
    static void between_looks() {}
    // In the single consumer's pop, at each cell it looks at past its head.
    static void look() {}
    // In the single consumer's pop, when it retires a segment.
    static void retire() {}
    // In the single-consumer form's push, at each segment it moves through
    // on its way to its index's: forward (1) or back (-1).
    static void segment_step(int) {}
    // In the one-counter form, when a segment's states and cells are
    // allocated (1) or freed (-1).
    static void body(int) {}
    // When a segment is made, with its address.
    static void segment(const void*) {}
};

// The cells of a segment: 1024, but no more than fill 64 KB, and no fewer
// than 16. Every queue has a segment from the start, and with 1024 cells
// whatever the element, a thousand queues of 1 KB elements held a gigabyte
// before the first push. Smaller segments cost an allocation more often and
// are found again in the cache and in malloc's lists: on one machine (EPYC
// 9115, shared, medians of five runs, two producers), against 1024 cells,
// one consumer took 1.2-1.4 times as many elements a second at 256 bytes to
// 1 KB and 1.8-4 times above; two consumers 0.9 times at 256 bytes, as many
// at 512, 1.2 times at 1 KB and 1.6-4 times above; and a consumer that began
// when all was pushed 0.92-0.98 times.
template <class Slot>
inline constexpr unsigned cells_per_segment =
    sizeof(Slot) <= 64 ? 1024 : sizeof(Slot) >= 4096 ? 16 : static_cast<unsigned>(65536 / sizeof(Slot));

template <class Slot, bool kManyConsumers = true, unsigned kSegment = cells_per_segment<Slot>, unsigned kLine = 64,
          class Hooks = no_hooks, bool kOneCounter = false>
class segment_queue {
    static_assert(!kOneCounter || !kManyConsumers, "the one-counter push is the single-consumer form's");
    // kSkipped: a multi-consumer pop passed the cell before any push took
    // it, or the push that took it gave it up, its element's move or an
    // allocation having thrown (give_up, abandon); a pop passes it. kTaken:
    // the single consumer took the element out of order (see pop_one), and
    // its in-order walk passes the cell when it gets there.
    enum : std::uint32_t { kEmpty = 0, kFull = 1, kSkipped = 2, kTaken = 3 };
    enum : unsigned { kHead = hazard::kPopSlot };
    // How long a pop waits, in pause instructions, for a push to reserve
    // the cell it took before it skips the cell.
    static constexpr unsigned kPatience = 64;
    // The same for the single consumer, while it is taking a stream, before
    // it reads the producers' count to answer empty (pop_one).
    static constexpr unsigned kOnePatience = 4;

    // Raw storage for one element, the size and alignment of the element,
    // so that the cells are an array of elements and a 64-byte element
    // occupies exactly one line.
    struct cell {
        alignas(Slot) unsigned char raw[sizeof(Slot)];
        Slot* slot() { return std::launder(reinterpret_cast<Slot*>(raw)); }
    };

    // Two lines, aligned to two: what a processor whose prefetcher takes
    // lines in pairs moves together. Where a segment of the multi-consumer
    // form starts in its pair decides which lines are together: from an even
    // line, deq's and enq's; from an odd one, enq's and next's, and deq's with
    // whatever malloc put before the segment. From an odd one, one producer
    // and one consumer ran at half the rate on one machine of two; and
    // malloc, asked for a line's alignment, returns either. The one-counter
    // form's segments, and their bodies, fill pairs of their own too (a few
    // percent at four producers). The single-consumer form's are left to
    // malloc: it has no such loss, and ran up to a fifth faster from an odd
    // line.
    static constexpr unsigned kPair = 2 * kLine;
    static constexpr unsigned kSegmentAlign = kManyConsumers || kOneCounter ? kPair : kLine;

    // In the one-counter form the states and cells are allocated apart from
    // the rest, so that a segment can be folded (fold): its body freed while
    // its links stay for the pushes that walk through it. The other forms
    // keep them inline: the indirection cost the default single-consumer
    // form a tenth of its throughput at four and eight producers.
    static constexpr bool kFolds = kOneCounter;

    // The cells' states live in their own array, sixteen to a line, apart
    // from the elements. With the state inside the cell a 64-byte element
    // straddled two lines and shared each with its neighbours' states, so
    // a pop that followed its push closely took four line transfers per
    // element; kept apart, it takes the element's line and a sixteenth of
    // the states' line.
    struct alignas(kFolds ? kPair : kLine) alignas(cell) body {
        alignas(kLine) std::atomic<std::uint32_t> state[kSegment];
        alignas(kLine) alignas(cell) cell cells[kSegment];
        body() {
            for (unsigned i = 0; i < kSegment; ++i) state[i].store(kEmpty, std::memory_order_relaxed);
        }
    };
    // The header keeps the layout it had before segments carried a hazard
    // node: three lines, deq's, enq's and next's, before the states. The
    // node (hazard::node_of), written once the segment is retired, sits in
    // deq's line after deq, and the single-consumer form's fields in
    // next's line; a header one line longer, with the node in front, cost
    // the general-purpose queue a third of its throughput at one producer
    // and one consumer.
    struct alignas(kSegmentAlign) alignas(cell) segment {
        alignas(kLine) std::atomic<std::uint64_t> deq{0};
        hazard::node hp;
        alignas(kLine) std::atomic<std::uint64_t> enq{0};
        alignas(kLine) std::atomic<segment*> next{nullptr};
        // The single-consumer form's: the index of cell 0, and the segment
        // before, both set before the segment is linked.
        std::uint64_t base = 0;
        segment* prev = nullptr;
        // The single consumer's: cells of this segment it took out of order.
        std::uint32_t taken_out = 0;
        std::conditional_t<kFolds, body*, body> b;
        segment() {
            Hooks::segment(this);
            if constexpr (kFolds) {
                b = new body;
                Hooks::body(1);
            }
        }
        ~segment() {
            if constexpr (kFolds) {
                if (b) Hooks::body(-1);
                delete b;
            }
        }
    };
    static body& B(segment* s) {
        if constexpr (kFolds) return *s->b;
        else return s->b;
    }
    // The body follows the header at once, or at its own alignment where an
    // element is aligned to more than a line, and the segment fills its last
    // pair of lines.
    static constexpr std::size_t kBodyAt = (3 * kLine + alignof(body) - 1) / alignof(body) * alignof(body);
    static_assert(sizeof(segment) == ((kFolds ? 3 * kLine : kBodyAt + sizeof(body)) + alignof(segment) - 1) /
                                         alignof(segment) * alignof(segment),
                  "a segment's header is three lines");

    static void pause() {
#if defined(__x86_64__) || defined(__i386__)
        __builtin_ia32_pause();
#endif
    }

 public:
    segment_queue() {
        hazard::prepare();
        segment* s = new segment;
        head_.store(s, std::memory_order_relaxed);
        tail_.store(s, std::memory_order_relaxed);
        if constexpr (!kManyConsumers) one_.holes.reserve(kHolesReserved);
    }

    ~segment_queue() {
        // The single consumer's segments left to retire hold no element.
        if constexpr (!kManyConsumers) {
            segment* h = head_.load(std::memory_order_relaxed);
            for (segment* s = one_.retire_from; s && s != h;) {
                segment* next = s->next.load(std::memory_order_relaxed);
                delete s;
                s = next;
            }
        }
        segment* s = head_.load(std::memory_order_relaxed);
        std::uint64_t from = s->deq.load(std::memory_order_relaxed);
        while (s) {
            bool folded = false;
            if constexpr (kFolds) folded = !s->b;  // every cell taken
            for (std::uint64_t i = folded ? kSegment : from; i < kSegment; ++i) {
                if (B(s).state[i].load(std::memory_order_relaxed) == kFull) B(s).cells[i].slot()->~Slot();
            }
            segment* next = s->next.load(std::memory_order_relaxed);
            if constexpr (kManyConsumers) hazard::dispose(s);  // a pop may still be moving an element out
            else delete s;
            s = next;
            from = 0;
        }
    }

    segment_queue(const segment_queue&) = delete;
    segment_queue& operator=(const segment_queue&) = delete;

    template <class S>
    void push(S&& s) {
        Slot one(std::forward<S>(s));
        push_run(&one, 1);
    }

    // Pushes n elements in their order, moving them out of first[0..n).
    void push_run(Slot* first, std::size_t n) {
#ifdef WTC_CHECK
        home_.check(this);
#endif
        if constexpr (kOneCounter) {
            push_one(first, n);
            return;
        }
        if (hazard::record* own = hazard::own(); __builtin_expect(own != nullptr, 1)) {
            push_run_in(*own, first, n);
            return;
        }
        const hazard::use rec;
        push_run_in(rec, first, n);
    }
    [[gnu::always_inline]] void push_run_in(hazard::record& hp, Slot* first, std::size_t n) {
        const hazard::push_slot_for<Slot> tail_slot(hp);
        std::size_t k = 0;
        while (k < n) {
            segment* t = hazard::protect(hp, tail_slot, tail_);
            std::uint64_t want = n - k;
            std::uint64_t i = t->enq.fetch_add(want, std::memory_order_relaxed);
            Hooks::reserved();
            std::uint64_t end = i + want;
            if (i < kSegment) {
                std::uint64_t stop = end < kSegment ? end : kSegment;
                std::uint64_t j = i;
                for (; j < stop; ++j, ++k) {
                    cell& c = B(t).cells[j];
                    try {
                        ::new (static_cast<void*>(c.raw)) Slot(std::move(first[k]));
                    } catch (...) {
                        // The element's move threw: give this cell and the
                        // rest this push reserved up, so that no pop waits
                        // for them, and let the exception out.
                        give_up(t, j, stop);
                        throw;
                    }
                    if constexpr (kManyConsumers) {
                        std::uint32_t e = kEmpty;
                        if (B(t).state[j].compare_exchange_strong(e, kFull, std::memory_order_release,
                                                                std::memory_order_relaxed))
                            continue;
                        // A pop skipped the cell before this push reserved it:
                        // give up the cells after it, take the element back,
                        // and push the rest again. In that order, since the
                        // assignment may throw: the exception then goes out
                        // with no cell left for a pop to wait for, and the
                        // element, which is in neither place whole, is
                        // dropped, as one whose move into its cell threw is.
                        give_up(t, j + 1, stop);
                        const struct dropped {
                            cell& c;
                            ~dropped() { c.slot()->~Slot(); }
                        } taken_back{c};
                        first[k] = std::move(*c.slot());
                        break;
                    } else {
                        B(t).state[j].store(kFull, std::memory_order_release);
                    }
                }
                if (k == n) break;
                if (end <= kSegment) continue;  // retry from a later cell
            }
            // Past the segment's end: the next segment, linked by whichever
            // push gets there first, carries what is left.
            segment* next = t->next.load(std::memory_order_acquire);
            for (unsigned spin = 0; !next && spin < 64; ++spin) {
                pause();
                next = t->next.load(std::memory_order_acquire);
            }
            if (!next) {
                segment* fresh = new segment;
                std::uint64_t m = 0;
                try {
                    for (; m < kSegment && k + m < n; ++m) {
                        ::new (static_cast<void*>(B(fresh).cells[m].raw)) Slot(std::move(first[k + m]));
                        B(fresh).state[m].store(kFull, std::memory_order_relaxed);
                    }
                } catch (...) {
                    // Nothing of fresh is linked yet: put back what it took.
                    take_back(fresh, first + k, m);
                    throw;
                }
                fresh->enq.store(m, std::memory_order_relaxed);
                segment* none = nullptr;
                if (t->next.compare_exchange_strong(none, fresh, std::memory_order_release,
                                                    std::memory_order_acquire)) {
                    // Sequentially consistent, here and below: see advance_head.
                    tail_.compare_exchange_strong(t, fresh, std::memory_order_seq_cst);
                    k += m;
                    continue;
                }
                take_back(fresh, first + k, m);
                next = none;
            }
            tail_.compare_exchange_strong(t, next, std::memory_order_seq_cst);
        }
        hazard::clear(hp, tail_slot);
    }

    // Gives up cells [from, to) of t that this push reserved and did not
    // fill: a pop that finds one skipped passes it (pop_many, and pop_one
    // for the single consumer), where it would wait for a reserved cell.
    // A pop may have skipped one already, hence the compare-and-swap.
    static void give_up(segment* t, std::uint64_t from, std::uint64_t to) noexcept {
        for (std::uint64_t r = from; r < to; ++r) {
            std::uint32_t z = kEmpty;
            B(t).state[r].compare_exchange_strong(z, kSkipped, std::memory_order_release, std::memory_order_relaxed);
        }
    }

    // Moves the m elements a segment not yet linked holds back to dst and
    // frees it. noexcept: a move that throws here ends the program.
    static void take_back(segment* fresh, Slot* dst, std::uint64_t m) noexcept {
        for (std::uint64_t r = 0; r < m; ++r) {
            dst[r] = std::move(*B(fresh).cells[r].slot());
            B(fresh).cells[r].slot()->~Slot();
        }
        delete fresh;
    }

    // Pops the oldest element into f, which is called once, with the
    // element as an rvalue still in its cell, or not at all when the queue
    // was empty; the cell is released after f returns. A caller that wants
    // the element somewhere without a default-constructed object to assign
    // to, or wants to build something else from it, pops this way. f may
    // push to any queue but must not pop from one (hazard.hpp, kPopSlot).
    template <class F>
    bool consume(F&& f) {
        static_assert(std::is_nothrow_invocable_v<F, Slot&&>,
                      "the taker runs with the element still in its cell, which is released after "
                      "it returns; it must not throw");
#ifdef WTC_CHECK
        home_.check(this);
        if constexpr (!kManyConsumers) claim_consumer();
#endif
        if (hazard::record* own = hazard::own(); __builtin_expect(own != nullptr, 1)) return pop_with(*own, f);
        const hazard::use rec;
        return pop_with(rec, f);
    }
    template <class F>
    [[gnu::always_inline]] bool pop_with(hazard::record& hp, F& f) {
        bool got;
        if constexpr (kManyConsumers)
            got = pop_many(hp, f);
        else
            got = pop_one(hp, f);
        if constexpr (kManyConsumers) hazard::clear(hp, kHead);
        return got;
    }

    bool try_pop(Slot& out) {
        return consume([&](Slot&& s) noexcept { wtc::rt::move_out<Slot>(out, std::move(s)); });
    }

    // Not synchronised; hints for the single consumer's own thread: bounded
    // waits entered, and slip points at which the producers read as a
    // stream.
    std::uint64_t slips() const { return slips_; }
    std::uint64_t streams() const {
        if constexpr (kManyConsumers) return 0;
        else return one_.gate.streams();
    }

 private:
    // The single-consumer form's push (see the top). The tail is read
    // before the fetch-and-add: whoever moved it to a segment had an index
    // at or past that segment's base from a fetch-and-add before the move
    // (a push linking or moving to the segment for its index, or the
    // consumer retiring the segment before, which it does only once its
    // walk has seen an index there), so the tail's base is at or below this
    // push's index. A segment from the tail on to the index's own is not
    // freed while the push is at it: the index's cell is not filled yet, so
    // the consumer's head is at or before that segment.
    //
    // Each protection of the tail reads it at most kProtectTries + 1 times (a
    // first read and a reload after each of kProtectTries slot stores), where
    // protect() would read it for as long as other pushes keep moving it. If it
    // moved after each, the push takes its index first and then holds every
    // segment of this queue (hazard::protect_all with the queue's mark, one
    // store, and one more read of the tail) until it has found the segment of
    // its index: a segment retired before that was unlinked from the tail
    // before the push read it, and is behind both the tail and the push's own
    // segment, so the walks below never reach it. The mark keeps only this
    // queue's segments, and of those only the ones retired after the count it
    // carries (counters_.retires, read before the mark is published): other
    // queues' scans do not see it, and marks of pushes that overlap keep what
    // was retired since the oldest of them, not the queue's history. What the
    // consumer retires while one push holds its mark is below that push's
    // unfilled index, which the consumer cannot pass: at most the segments that
    // held cells below that index when the push took it, the queue's backlog
    // then, which a push preempted while it holds the mark keeps back for as
    // long as it is preempted. The push lets go of the tail before it
    // constructs its elements: the segment of its index is
    // kept by its own unfilled cell, so the program's code (an element's
    // constructor, which may stop or push) never runs with the mark or a
    // protection held.
    void push_one(Slot* first, std::size_t n) {
        if (hazard::record* own = hazard::own(); __builtin_expect(own != nullptr, 1)) {
            push_one_in(*own, first, n);
            return;
        }
        const hazard::use rec;
        push_one_in(rec, first, n);
    }
    void push_one_in(hazard::record& hp, Slot* first, std::size_t n) {
        const hazard::push_slot_for<Slot> tail_slot(hp);
        segment* t = hazard::try_protect(hp, tail_slot, tail_, kProtectTries);
        const std::uint64_t i = counters_.enq.fetch_add(n, std::memory_order_seq_cst);
        Hooks::reserved();
        bool all = false;
        if (!t) t = hold_all(hp, tail_slot, all);
        std::size_t k = 0;
        try {
            while (k < n) {
                const std::uint64_t j = i + k;
                segment* s = locate(hp, tail_slot, t, j, all);
                hazard::clear(hp, tail_slot);
                all = false;
                std::uint64_t c = j - s->base;
                // The second cell's push links the next segment, while its
                // own cell, still unfilled, keeps s from being freed.
                if (c == 1 && !s->next.load(std::memory_order_acquire)) link_after(s);
                for (; c < kSegment && k < n; ++c, ++k) {
                    ::new (static_cast<void*>(B(s).cells[c].raw)) Slot(std::move(first[k]));
                    B(s).state[c].store(kFull, std::memory_order_release);
                }
                // The rest of a batch is in later segments; s may be freed
                // once its cells are taken, so start again from the tail.
                if (k < n) t = read_tail(hp, tail_slot, all);
            }
        } catch (...) {
            // An element's move, or a segment's allocation, threw: the
            // indices this push took and did not fill are given up, so
            // that the consumer passes them rather than keeping its head
            // at the first for ever, and the exception goes out.
            abandon(hp, tail_slot, i + k, i + n);
            throw;
        }
    }

    // Marks indices [from, to), taken by this push and not filled, given
    // up. noexcept: an allocation that fails here, to link a segment for
    // one of them, ends the program.
    void abandon(hazard::record& hp, unsigned tail_slot, std::uint64_t from, std::uint64_t to) noexcept {
        bool all = false;
        segment* t = read_tail(hp, tail_slot, all);
        for (std::uint64_t j = from; j < to; ++j) {
            segment* s = locate(hp, tail_slot, t, j, all);
            B(s).state[j - s->base].store(kSkipped, std::memory_order_release);
        }
        hazard::clear(hp, tail_slot);
    }

    // How many times a push reads the tail to protect it before it holds
    // every segment instead (push_one). A test sets it to 0, so that every
    // push holds them all.
#ifndef WTC_TEST_PROTECT_TRIES
#define WTC_TEST_PROTECT_TRIES 4
#endif
    static constexpr unsigned kProtectTries = WTC_TEST_PROTECT_TRIES;

    // The tail, protected: by the push slot if one of kProtectTries reloads
    // finds it unchanged, otherwise by holding every segment of this queue.
    // Only after the push has taken its index.
    segment* read_tail(hazard::record& hp, unsigned tail_slot, bool& all) {
        if (all) return tail_.load(std::memory_order_seq_cst);
        if (segment* t = hazard::try_protect(hp, tail_slot, tail_, kProtectTries)) return t;
        return hold_all(hp, tail_slot, all);
    }
    segment* hold_all(hazard::record& hp, unsigned tail_slot, bool& all) {
        hazard::protect_all(hp, tail_slot, this, counters_.retires.load(std::memory_order_seq_cst));
        all = true;
        return tail_.load(std::memory_order_seq_cst);
    }

    // The segment that holds index j, found from the protected tail t; t is
    // left protected, at wherever the tail was last read.
    segment* locate(hazard::record& hp, unsigned tail_slot, segment*& t, std::uint64_t j, bool& all) {
        for (;;) {
            if (j >= t->base + kSegment) {
                segment* next = t->next.load(std::memory_order_acquire);
                if (!next) next = link_after(t);
                Hooks::segment_step(1);
                segment* expected = t;
                tail_.compare_exchange_strong(expected, next, std::memory_order_seq_cst);
                t = read_tail(hp, tail_slot, all);
                continue;
            }
            // Behind the tail: back through prev, every segment from here
            // to j's alive (see push_one).
            segment* s = t;
            while (j < s->base) {
                s = s->prev;
                Hooks::segment_step(-1);
            }
            return s;
        }
    }

    // Links a segment after t, whose base is t's next, unless another push
    // has; returns the one linked.
    segment* link_after(segment* t) {
        segment* fresh = new segment;
        fresh->base = t->base + kSegment;
        fresh->prev = t;
        segment* none = nullptr;
        if (t->next.compare_exchange_strong(none, fresh, std::memory_order_release, std::memory_order_acquire))
            return fresh;
        delete fresh;
        return none;
    }

    // Moves the head past a drained segment and retires it. The tail is
    // moved past it first, so that no push can find it through tail_ once
    // it is retired. Both exchanges are sequentially consistent, as the
    // readers' publish-and-reload is: a reader whose reload still saw the
    // segment is then ordered before them, and the scan that frees the
    // segment, later in this thread, finds the reader's slot.
    // The exchange that moved the tail may instead have been a push's, and
    // this one then fails and only reads that it has: so every exchange of
    // tail_ is sequentially consistent, a push's too. With a release there,
    // nothing before C++20 orders a push whose reload still saw the
    // segment before this thread's scan, and the scan may miss its slot
    // (runtime/test/model, segment_one_retire).
    // The multi-consumer form's; the single consumer retires through
    // retire_one.
    void advance_head(hazard::record& hp, segment* h, segment* next) {
        segment* t = h;
        tail_.compare_exchange_strong(t, next, std::memory_order_seq_cst);
        if (!head_.compare_exchange_strong(h, next, std::memory_order_seq_cst)) return;
        hazard::retire(hp, h);
    }

    template <class F>
    [[gnu::always_inline]] bool pop_many(hazard::record& hp, F& f) {
        for (;;) {
            segment* h = hazard::protect(hp, kHead, head_);
            if (h->deq.load(std::memory_order_relaxed) >= h->enq.load(std::memory_order_acquire) &&
                !h->next.load(std::memory_order_acquire))
                return false;
            Hooks::pop_stage(0);
            // Acquire and release, for hazard::inside: what a pop stored
            // before it, the pops after it see.
            std::uint64_t i = h->deq.fetch_add(1, std::memory_order_acq_rel);
            if (i >= kSegment) {
                segment* next = h->next.load(std::memory_order_acquire);
                if (!next) return false;
                advance_head(hp, h, next);
                continue;
            }
            Hooks::pop_stage(1);
            cell& c = B(h).cells[i];
            std::atomic<std::uint32_t>& state = B(h).state[i];
            std::uint32_t st = state.load(std::memory_order_acquire);
            if (st == kEmpty) {
                // Not reserved yet: give the pushes a moment to reach it
                // before skipping it. Consumers that outnumber the producers
                // otherwise skip every cell they reach early, and each skip
                // is a retry for the push that comes to it.
                for (unsigned spin = 0;
                     spin < kPatience && i >= h->enq.load(std::memory_order_acquire); ++spin)
                    pause();
                if (i < h->enq.load(std::memory_order_acquire)) {
                    // Reserved: its push is between taking the cell and
                    // filling it, or about to give it up.
                    for (unsigned spin = 0; (st = state.load(std::memory_order_acquire)) == kEmpty;
                         ++spin) {
                        if (spin < 1024) pause();
                        else std::this_thread::yield();
                    }
                } else if (state.compare_exchange_strong(st, kSkipped, std::memory_order_acquire,
                                                         std::memory_order_acquire)) {
                    continue;
                }
            }
            if (st == kSkipped) continue;
            f(std::move(*c.slot()));
            c.slot()->~Slot();
            return true;
        }
    }

    // The single consumer keeps its distance from producers that stream,
    // as the spsc ring's does: at the first cell of every pair of lines of
    // states (kSlipMax states) it waits a bounded while for the last cell
    // of its batch to be filled, so that the states' line is read once the
    // pushes are done with it rather than once per push. The batch doubles
    // while the pushes stay two batches ahead and halves when a wait runs
    // out. Whether the producers stream is measured over the cells the
    // consumer passes between these points (stream_gate.hpp): a paced
    // producer is read the moment it publishes, with no wait, except for a
    // probe once in a while. Multi-consumer pops do not slip: a cell they
    // wait for could be the one another consumer is about to take.
    static constexpr unsigned kSlipMax = 2 * kLine / sizeof(std::uint32_t);
    static constexpr unsigned kSlipPauses = 64;
    static constexpr unsigned kSlipGapMax = 4;
    unsigned batch_ = 1;
    std::uint64_t slips_ = 0;

    void slip_one(segment* h, std::uint64_t i) {
        if (i % kSlipMax != 0) return;
        if (!one_.gate.should_wait(kSlipMax)) {
            batch_ = 1;
            return;
        }
        if (one_.gate.probing() && batch_ < 2) batch_ = 2;
        std::uint64_t last = i + batch_ - 1;
        if (last >= kSegment) {
            one_.gate.waited(false);
            return;
        }
        if (B(h).state[last].load(std::memory_order_acquire) == kFull) {
            std::uint64_t ahead = i + 2 * batch_ - 1;
            if (batch_ < kSlipMax && ahead < kSegment &&
                B(h).state[ahead].load(std::memory_order_acquire) == kFull)
                batch_ *= 2;
            one_.gate.waited(true);
            return;
        }
        ++slips_;
        unsigned gap = 1;
        for (unsigned waited = 0; waited < kSlipPauses; gap = gap < kSlipGapMax ? 2 * gap : gap) {
            for (unsigned k = 0; k < gap; ++k) pause();
            waited += gap;
            if (B(h).state[last].load(std::memory_order_acquire) == kFull) {
                one_.gate.waited(true);
                return;
            }
        }
        if (batch_ > 1) batch_ /= 2;
        one_.gate.waited(false);
    }

    // The single consumer takes the cells in index order while they are
    // full. At a cell that is not, it may not simply answer empty: a push
    // may have taken that cell and not yet filled it while a later push has
    // finished, and the queue is then not empty, whatever order the
    // unfinished push is given. So it walks on, among the cells pushes have
    // taken, to the first full one, noting every cell it passes as a hole
    // (taken by a push, not yet filled); if it finds none, every push that
    // has finished has been popped and empty is the right answer. If it
    // finds one, it looks at the holes again, from the earliest, until the
    // look finds no earlier full one (a hole may have been filled since it
    // was passed, by a push that finished before the found cell's push
    // began), takes the earliest full cell, and marks it taken; the
    // in-order walk steps over taken cells later. While there are holes,
    // the next pop looks at them first and walks on from where the last
    // walk stopped, so no cell is walked over twice. This is the dequeue of
    // "Jiffy: a fast, memory efficient, wait-free multi-producers
    // single-consumer queue" (arXiv 2010.14189), with the holes kept in a
    // list. It never waits. A pop looks at each of the h holes up to h
    // times while the look keeps finding earlier ones, so O(h^2); the walk
    // ahead passes only cells it adds to the holes and the full one it
    // stops at, and when the earliest hole is taken the head moves at once
    // to the next hole, or to where the walk stopped (move_head), rather
    // than stepping over the cells taken meanwhile; a pop retires at most
    // one segment (retire_one). So a pop is bounded by the holes, O(h^2)
    // looks plus the O(h) erase, whatever went through the queue before,
    // and by the scan that retire may start (hazard::scan): the records'
    // slots times the segments waiting to be freed, at most kScanAt and
    // those slots name, and while pushes hold this queue's mark those
    // retired since the oldest mark's count (push_one): at most the queue's
    // backlog when that mark's push took its index.
    // h counts cells, filled or not, that the consumer has passed and not
    // yet taken: at most the cells reserved by pushes in flight, one per
    // single push and up to its length for a batch, so a poll behind a
    // batch still being filled costs O(batch). Past kHolesReserved holes
    // the list allocates; a pop whose allocation fails throws bad_alloc,
    // takes nothing, and leaves the queue as it was for the next. A push
    // that never fills its cell keeps the earliest hole where it is for
    // ever, and the segments after it on the list; their bodies are freed
    // as their cells are all taken (fold). Only this thread retires
    // segments, so the segments it reads ahead need no hazard pointer.
    template <class F>
    bool pop_one(hazard::record& hp, F& f) {
        retire_one(hp);
        for (;;) {
            segment* h = head_.load(std::memory_order_relaxed);
            std::uint64_t i = h->deq.load(std::memory_order_relaxed);
            if (i >= kSegment) {
                segment* next = h->next.load(std::memory_order_acquire);
                if (!next) return false;
                // Retired by the next pops, one each (retire_one).
                if (!one_.retire_from) one_.retire_from = h;
                head_.store(next, std::memory_order_relaxed);
                continue;
            }
            // The head is never at a cell taken out of order: it is the
            // earliest hole while there are holes, and where the walk
            // stopped once there are none (move_head).
            std::uint32_t st = B(h).state[i].load(std::memory_order_acquire);
            if (one_.holes.empty()) {
                if (st == kFull) {
                    slip_one(h, i);
                    take(h, i, f);
                    h->deq.store(i + 1, std::memory_order_relaxed);
                    one_.streaming = true;
                    return true;
                }
                if (st == kSkipped) {  // given up by its push: passed
                    h->deq.store(i + 1, std::memory_order_relaxed);
                    continue;
                }
                // While a stream is being taken, the next cell is most
                // likely about to be filled: give it a few pauses on this
                // cell's line before reading the count, the producers'
                // line, which every push writes. An idle poll does not wait.
                if (one_.streaming) {
                    for (unsigned spin = 0; spin < kOnePatience && st == kEmpty; ++spin) {
                        pause();
                        st = B(h).state[i].load(std::memory_order_acquire);
                    }
                    if (st != kEmpty) continue;
                }
                one_.walk = {h, i};
            }
            one_.streaming = pop_ahead(f);
            return one_.streaming;
        }
    }

    struct position {
        segment* seg = nullptr;
        std::uint64_t index = 0;
    };

    // Whether a cell is done with: filled, or given up by its push.
    bool full(position p) {
        Hooks::look();
        return B(p.seg).state[p.index].load(std::memory_order_acquire) != kEmpty;
    }

    // Pops the earliest full cell at or past the head, as pop_one says, or
    // answers empty. A cell its push gave up counts as full here and is
    // passed as if taken, without an element, and the look goes on: each
    // such cell is passed once.
    template <class F>
    bool pop_ahead(F& f) {
        for (;;) {
            std::size_t k = 0;
            while (k < one_.holes.size() && !full(one_.holes[k])) ++k;
            if (k == one_.holes.size()) {
                if (!walk_on()) return false;
                k = one_.holes.size() - 1;  // the full cell the walk stopped at
            }
            Hooks::between_looks();
            for (;;) {
                std::size_t m = 0;
                while (m < k && !full(one_.holes[m])) ++m;
                if (m == k) break;
                k = m;
            }
            position c = one_.holes[k];
            one_.holes.erase(one_.holes.begin() + static_cast<std::ptrdiff_t>(k));
            const bool given_up = B(c.seg).state[c.index].load(std::memory_order_acquire) == kSkipped;
            if (!given_up) {
                take(c.seg, c.index, f);
                B(c.seg).state[c.index].store(kTaken, std::memory_order_relaxed);
            }
            ++c.seg->taken_out;
            if (k == 0) move_head();
            fold(c.seg);
            if (!given_up) return true;
        }
    }

    // Folding ("Jiffy", as above; the one-counter form only, which is the
    // form a program gets where it requires the push to be wait-free, the
    // other single-consumer form keeping every segment's body behind a
    // stalled push): a segment between the head's and the
    // walk's, all of whose cells this consumer has taken out of order,
    // holds nothing anyone will read again, but stays on the list behind a
    // push that never fills its cell, with every segment after it, until
    // that push fills. Its body, nearly all of its memory, is freed now;
    // its links stay, since a push may still walk through it (push_one),
    // and the segment itself is retired when the head passes it. So a
    // producer stopped for ever keeps the bodies of its own segment, the
    // head's, and the walk's, plus one small record per segment pushed
    // past it, rather than every segment's cells.
    void fold(segment* s) {
        if constexpr (kFolds) {
            if (s->taken_out != kSegment) return;
            if (s == head_.load(std::memory_order_relaxed) || s == one_.walk.seg) return;
            Hooks::body(-1);
            delete s->b;
            s->b = nullptr;
        } else {
            (void)s;
        }
    }

    // After the earliest hole was taken: every cell from the head up to the
    // next hole, or up to where the walk stopped if there is none, has been
    // taken (each cell the walk passed is a hole until it is taken), so the
    // head moves there at once rather than stepping over them one pop at a
    // time later, which after a long-stalled push cost one call time linear
    // in the cells taken meanwhile. The segments it moves past are retired
    // by the next pops, one each.
    void move_head() {
        const position to = one_.holes.empty() ? one_.walk : one_.holes.front();
        segment* h = head_.load(std::memory_order_relaxed);
        if (to.seg != h) {
            if (!one_.retire_from) one_.retire_from = h;
            head_.store(to.seg, std::memory_order_relaxed);
        }
        to.seg->deq.store(to.index, std::memory_order_relaxed);
    }

    // Retires the oldest segment the head has moved past, if any: at most
    // one per pop, so a pop's cost does not depend on how far the head
    // moved. As advance_head does, the tail is moved past the segment
    // first, so that no push finds it through tail_ once it is retired.
    void retire_one(hazard::record& hp) {
        segment* s = one_.retire_from;
        if (!s) return;
        segment* next = s->next.load(std::memory_order_acquire);
        one_.retire_from = next == head_.load(std::memory_order_relaxed) ? nullptr : next;
        segment* t = s;
        tail_.compare_exchange_strong(t, next, std::memory_order_seq_cst);
        Hooks::retire();
        if constexpr (kOneCounter) {
            // Counted after the unlink: a push that reads the count before
            // it marks (hold_all) cannot reach a segment counted below it.
            const std::uint64_t n = counters_.retires.load(std::memory_order_relaxed) + 1;
            counters_.retires.store(n, std::memory_order_seq_cst);
            hazard::retire(hp, s, this, n);
        } else {
            hazard::retire(hp, s);
        }
    }

    // Walks on from where the last walk stopped, among the cells pushes
    // have taken, adding each to the holes, up to and including the first
    // full one; false if there is none. A push past a segment's end takes
    // an index there too, so a segment whose count is past its end is
    // followed into the next one.
    bool walk_on() {
        segment* s = one_.walk.seg;
        std::uint64_t j = one_.walk.index;
        for (;;) {
            // The cells of s pushes have taken: from the queue's counter
            // with one counter, from the segment's otherwise.
            std::uint64_t taken;
            if constexpr (kOneCounter) {
                const std::uint64_t all = counters_.enq.load(std::memory_order_seq_cst);
                taken = all > s->base ? all - s->base : 0;
            } else {
                taken = s->enq.load(std::memory_order_acquire);
            }
            std::uint64_t end = taken < kSegment ? taken : kSegment;
            for (; j < end; ++j) {
                // The list is about to allocate, which may throw out of the
                // pop: the cells passed so far are on it, so the next walk
                // starts after them. Walked again they would be on it twice.
                if (one_.holes.size() == one_.holes.capacity()) one_.walk = {s, j};
                one_.holes.push_back({s, j});
                if (full({s, j})) {
                    one_.walk = {s, j + 1};
                    return true;
                }
            }
            one_.walk = {s, j};
            if (taken <= kSegment) return false;
            segment* next = s->next.load(std::memory_order_acquire);
            if (!next) return false;
            segment* left = s;
            s = next;
            j = 0;
            one_.walk = {s, 0};
            fold(left);  // the walk has left it: folded if every cell was taken
        }
    }

    template <class F>
    static void take(segment* s, std::uint64_t i, F& f) {
        cell& c = B(s).cells[i];
        f(std::move(*c.slot()));
        c.slot()->~Slot();
    }

    // The single consumer's own state: the holes, in index order (the last
    // may be the full cell a walk stopped at), where the next walk starts,
    // and whether the last pop took an element. Room for this many holes
    // is made when the queue is built; more allocate. The multi-consumer
    // form carries none of it.
    static constexpr std::size_t kHolesReserved = 64;
    struct one_state {
        std::vector<position> holes;
        position walk;
        // The oldest segment the head has moved past and not yet retired;
        // the ones after it up to the head follow through next.
        segment* retire_from = nullptr;
        bool streaming = false;
        stream_gate gate;  // built with the queue, so its rate is measured then
    };
    struct no_state {};
    [[no_unique_address]] std::conditional_t<kManyConsumers, no_state, one_state> one_;

#ifdef WTC_CHECK
    void claim_consumer() {
        thread_local const std::uintptr_t me = static_cast<std::uintptr_t>(pthread_self());
        std::uintptr_t seen = consumer_.load(std::memory_order_relaxed);
        if (seen == me) return;
        if (seen == 0 && consumer_.compare_exchange_strong(seen, me, std::memory_order_relaxed)) return;
        if (seen == me) return;
        std::fprintf(stderr,
                     "wtc: MPSC contract violated: a second consumer thread on queue %p "
                     "(first %#lx, now %#lx)\n",
                     static_cast<void*>(this), static_cast<unsigned long>(seen),
                     static_cast<unsigned long>(me));
        std::abort();
    }
    alignas(kLine) std::atomic<std::uintptr_t> consumer_{0};
    const hazard::home home_;
#endif

    alignas(kLine) std::atomic<segment*> head_;
    alignas(kLine) std::atomic<segment*> tail_;
    // The one-counter form's: indices handed out to pushes, and the
    // segments the consumer has retired, which a push's mark is read
    // against (hold_all). Absent from the other forms.
    struct counters {
        alignas(kLine) std::atomic<std::uint64_t> enq{0};
        alignas(kLine) std::atomic<std::uint64_t> retires{0};
    };
    [[no_unique_address]] std::conditional_t<kOneCounter, counters, no_state> counters_;
    char pad_[kLine];
};

}  // namespace wtc::rt
