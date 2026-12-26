// wtc::rt::spsc_ring: an unbounded single-producer single-consumer queue.
//
// The fact the compiler must prove before substituting this for wtc::queue:
//
//   Over the object's whole lifetime, exactly one thread calls push and
//   exactly one thread calls try_pop, and the destructor runs after both
//   have made their last call (ordered by a join or equivalent). The two
//   may be the same thread.
//
// What breaks if that fact is false:
//
//   A second producer races on the producer's private state and on the same
//   slot: elements are lost or duplicated and a slot holding a shared_ptr is
//   torn across its two words, so its control block is freed twice or never.
//   A second consumer moves the same slot out twice. A destructor that runs
//   under a live try_pop frees the block it is reading. None of this is
//   detected at runtime unless WTC_CHECK is defined, and TSan reports it only
//   on interleavings where it happens to occur.
//
// And of the element: the copy or move that a push of it runs does not push
// to the same ring. It runs with the element's slot chosen and not yet
// passed, so the inner push would build in the same slot, and one of the
// two elements would be lost. With WTC_CHECK such a push aborts.
//
// Semantics preserved from the generic queue: FIFO; push never blocks and
// never fails; try_pop never blocks and returns false only when every
// element whose push happens before the call has been popped; no capacity.
// Not preserved, because the generic queue does not promise it: a push is no
// barrier. Its thread may read another object before the element is seen,
// where the generic push, on x86-64, holds that read back
// (decisions/0003, C5 in docs/correctness.md; mutex_order.hpp).
//
// Two ways to pop. try_pop moves the element out into the caller's object.
// try_pop_borrow leaves it where it is and returns its address: the
// element stays alive, in place, until the consumer's next try_pop or
// try_pop_borrow, or the destructor, and is destroyed then. That is what
// lets an element be held inline and handed over without a copy or an
// allocation; the price is the contract that the caller keeps no pointer
// into it past its next pop, which the compiler has to prove (with
// WTC_CHECK the slot is overwritten with 0xDB when it is released, so a
// pointer kept too long reads garbage rather than a plausible element).
// The lent slot is always in the consumer's current block, which the
// consumer has not announced as left, so the producer never reuses it.
//
// The consumer may read the element it was lent last while another thread
// destroys the ring: having popped it, it is done with the queue. A trivially
// destructible element stays then: its block is left to the consumer's
// thread, which frees it as it ends (readers.hpp).
//
// Design. Elements are numbered from zero. Blocks of kSlots slots are linked
// in a ring; slot i of a block holds element (block.end - kSlots + i). The
// producer owns its current block and the pointer out of it; the consumer
// owns its current block. Two counters cross between them, each on its own
// cache line and each written by one side only: push_pub_ is the number of
// elements published, pop_pub_ the number the consumer has finished with and
// left behind. Each side keeps a cached copy of the other's counter and reads
// the shared line only when the cached copy stops answering: the consumer
// when it looks empty, the producer once per block at turnover. Per element
// the cross-core traffic is the slot's own line plus, under load, a fraction
// of one line for push_pub_. The consumer performs no shared store per
// element at all. On x86 every atomic here is a plain move.
//
// The consumer keeps its distance. When it runs right behind the producer
// it reads each slot line while the producer is still filling it, and reads
// push_pub_ once per element, so a line that should cross the cores once
// crosses once per element in it, and the producer's publish has to win
// the counter line back every time: throughput falls by a factor of five
// to ten and which of the two regimes a run lands in is a matter of timing.
// So when the consumer catches up on a producer that streams and finds
// fewer than a batch of elements published, it waits, briefly and
// boundedly, for the batch to fill before reading any of them, and the
// batch grows while the producer keeps delivering it and shrinks when it
// does not: a stream is read a few lines at a time with the producer
// always ahead, and a paced producer the moment it publishes, with no wait
// at all. Whether the producer streams is measured at each catch-up
// (stream_gate.hpp, which also says why a probe is needed). try_pop still
// never blocks: it says empty the moment the queue is, and waits only when
// there is something to take. This is FastForward's temporal slip with
// B-Queue's bounded backtracking.
//
// A block is reused when the consumer has left it, which the consumer
// announces only after it has read the block's next pointer. That ordering
// is load-bearing: the producer inserts new blocks by writing next on its
// current block, and the consumer must never be positioned on that block
// when it does, or the insertion could reorder the ring under it. Blocks are
// never freed before the destructor; memory is monotone in the high-water
// mark of elements in flight, plus one block.
//
// Lineage: Lamport's ring (1983); FastForward, Giacomoni et al., PPoPP 2008,
// for the observation that the index lines are the bottleneck and for the
// slip; B-Queue, Wang et al., 2013, for reading in batches that back off
// when the producer stops; Vyukov for the cached-index discipline and the
// reuse rule; Rigtorp's SPSCQueue for the line layout; moodycamel's
// ReaderWriterQueue for unboundedness through a ring of blocks. The two
// queue-global counters are what make this simpler than moodycamel: nothing
// is reset on reuse.
//
// Measured numbers against the general-purpose queue: see runtime/README.md,
// which is filled in from benchmarks/results/ and not from this comment.

#ifndef WTC_RUNTIME_SPSC_RING_HPP
#define WTC_RUNTIME_SPSC_RING_HPP

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <type_traits>
#include <utility>

#include "element.hpp"
#include "readers.hpp"

#ifdef WTC_CHECK
#include <pthread.h>

#include "own_push.hpp"
#endif

#include "stream_gate.hpp"

namespace wtc::rt {

// A block is kBlockBytes of slots by default, whatever the slot: 16384
// slots of 8 bytes, 2048 of 64, 512 of 256, 8192 shared pointers. The size
// is measured, not chosen, and the measurement is in benchmarks/results
// under the w6 leg, which was run with the block in slots (4096 of 64
// bytes, 256 KiB) before it was set in bytes:
//
//   - 64 slots is too small and consistently slow, around 8 million
//     elements a second against 50 to 60 for every larger block.
//   - From 256 slots upward the median is flat to within about 15%.
//   - The ring had a second, much slower regime, and size made it rarer
//     without abolishing it: at every block size from 256 up, a run in
//     twenty still landed there. That regime is the consumer settling in
//     immediately behind the producer, and the slip above is its remedy,
//     not the block size.
//
// 128 KiB keeps a block well clear of the 64 slots that are too few for
// any slot type, spends a quarter of what 4096 slots of 64 bytes did, and
// makes a block's turnover, the one moment the producer reads the
// consumer's line, rarer for the small elements that turn over most. Two
// blocks are allocated at rest.
//
// Padding the shared state to 128 bytes rather than 64 was tried, on the
// theory that this processor's prefetcher pairs adjacent lines. It made no
// difference beyond the noise, so kLine stays at the real line size.
//
// None of this matters for the shim's spsc queue, whose slots are shared
// pointers: there the allocator dominates and every block size measures the
// same, 3.2 to 3.4 million a second. It matters for elements held inline.
inline constexpr unsigned kBlockBytes = 128 * 1024;

template <class Slot>
constexpr unsigned default_slots() {
  constexpr unsigned n = kBlockBytes / sizeof(Slot);
  return n < 2 ? 2 : n;
}

template <class Slot, unsigned kSlots = default_slots<Slot>(), unsigned kLine = 64>
class spsc_ring {
  static_assert(kSlots >= 2, "a block needs at least two slots");
  static_assert((kLine & (kLine - 1)) == 0, "kLine must be a power of two");

  // The slip's bounds. The batch the consumer waits for grows up to
  // thirty-two lines' worth of elements and never past a quarter of a
  // block. A wait polls push_pub_ as rarely as it can, since every poll
  // takes the counter's line from the producer, whose next publish then
  // has to win it back: polled every pause, a producer that is the slower
  // of the two slows down further and the batch never fills. So the
  // consumer keeps an estimate of the producer's rate, in elements per
  // pause, and sleeps for about the time the rest of the batch should
  // take before each poll; a wait gives up once it has paused kSlipPauses
  // times or more (the last gap may run past the bound by up to
  // kSlipGapMax pauses).
  static constexpr unsigned kSlipMax = [] {
    unsigned n = 32 * kLine / static_cast<unsigned>(sizeof(Slot));
    if (n > kSlots / 4) n = kSlots / 4;
    return n < 2 ? 2u : n;
  }();
  static constexpr unsigned kSlipPauses = 64;
  static constexpr unsigned kSlipGapMax = 32;
  static constexpr unsigned kRateScale = 16;  // rate_ is elements per pause, times this

  struct cell {
    alignas(Slot) unsigned char raw[sizeof(Slot)];
  };

  struct alignas(kLine) alignas(cell) block : readers::node {
    // Written by the producer only: once at construction and once per
    // insertion. Read by the consumer at turnover, after it has seen a
    // published count beyond this block.
    std::atomic<block*> next;
    // First element number not held by this block. Producer-private. Zero
    // means the block has never been filled, which reads as drained below.
    std::uint64_t end;
    // On its own line boundary, so a slot of one line's size occupies
    // exactly one line and no line is shared by two consecutive slots.
    // Without this, 64-byte elements straddled two lines each, both sides
    // touched every line, and throughput fell by forty times, measured.
    alignas(kLine) alignas(cell) cell slots[kSlots];

    block() : next(nullptr), end(0) {
      bytes = sizeof(block);
      free = [](readers::node* n) { delete static_cast<block*>(n); };
    }
  };

  struct producer_state {
    block* blk;
    std::uint64_t count;      // elements pushed so far
    unsigned off;             // next free slot in blk
    std::uint64_t cached_pop; // last value read from pop_pub_
  };
  struct consumer_state {
    block* blk;
    std::uint64_t count;       // elements popped so far
    unsigned off;              // next slot to read in blk
    std::uint64_t cached_push; // last value read from push_pub_
    Slot* lent;                // the element try_pop_borrow handed out, if any
    readers::reader* reader;   // the thread it was handed to
    std::uint64_t reader_count;
    unsigned batch;            // elements the slip waits for, 1..kSlipMax
    unsigned rate;             // the producer's elements per pause, times kRateScale
    std::uint64_t slips;       // bounded waits entered, a hint for tests
    std::uint64_t at_catch;    // push_pub_ as read at the last catch-up
    stream_gate gate;          // whether the producer streams
  };

  alignas(kLine) producer_state p_;
  alignas(kLine) std::atomic<std::uint64_t> push_pub_;
  alignas(kLine) consumer_state c_;
  alignas(kLine) std::atomic<std::uint64_t> pop_pub_;
#ifdef WTC_CHECK
  alignas(kLine) std::atomic<std::uintptr_t> owner_p_;
  std::atomic<std::uintptr_t> owner_c_;
  bool filling_ = false;  // the producer's (own_push.hpp)
#endif
  char tail_pad_[kLine];

#ifdef WTC_CHECK
  static std::uintptr_t self() {
    thread_local const std::uintptr_t id =
        static_cast<std::uintptr_t>(pthread_self());
    return id;
  }
  void claim(std::atomic<std::uintptr_t>& owner, const char* role) {
    const std::uintptr_t me = self();
    std::uintptr_t seen = owner.load(std::memory_order_relaxed);
    if (seen == me) return;
    if (seen == 0 &&
        owner.compare_exchange_strong(seen, me, std::memory_order_relaxed))
      return;
    if (seen == me) return;
    std::fprintf(stderr,
                 "wtc: %s contract violated: a second %s thread on queue %p "
                 "(first %#lx, now %#lx)\n",
                 "SPSC", role, static_cast<void*>(this),
                 static_cast<unsigned long>(seen),
                 static_cast<unsigned long>(me));
    std::abort();
  }
#endif

  static block* make_block() { return new block(); }

  static Slot* at(block* b, unsigned i) {
    return std::launder(reinterpret_cast<Slot*>(b->slots[i].raw));
  }

  static void relax() {
#if defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#elif defined(__aarch64__)
    asm volatile("yield");
#endif
  }

  // Called with at least one element published and none cached: the
  // consumer has just caught up. If fewer than a batch are there, wait a
  // bounded while for the rest, so that the lines they occupy are read
  // after the producer is done with them and the counter line once per
  // batch. The batch doubles while the producer delivers two of them at a
  // time and halves when a wait runs out, so it tracks the producer's rate:
  // up to kSlipMax for a stream, and one, with no wait, while the producer
  // does not stream (but for a probe, a wait for two, once in a while).
  void slip() {
    const std::uint64_t arrived = c_.cached_push - c_.at_catch;
    c_.at_catch = c_.cached_push;
    if (!c_.gate.should_wait(arrived)) {
      c_.batch = 1;
      return;
    }
    if (c_.gate.probing() && c_.batch < 2) c_.batch = 2;
    std::uint64_t delta = c_.cached_push - c_.count;
    if (delta >= c_.batch) {
      if (delta >= 2 * c_.batch && c_.batch < kSlipMax) {
        c_.batch *= 2;
        if (c_.batch > kSlipMax) c_.batch = kSlipMax;
      }
      c_.gate.waited(true);
      return;
    }
    ++c_.slips;
    for (unsigned waited = 0; waited < kSlipPauses;) {
      // About the time the rest of the batch should take at the rate seen
      // so far, at least one pause and at most kSlipGapMax.
      unsigned need = static_cast<unsigned>(c_.batch - delta);
      unsigned gap = (need * kRateScale + c_.rate - 1) / c_.rate;
      if (gap < 1) gap = 1;
      if (gap > kSlipGapMax) gap = kSlipGapMax;
      for (unsigned i = 0; i < gap; ++i) relax();
      waited += gap;
      std::uint64_t before = delta;
      c_.cached_push = push_pub_.load(std::memory_order_acquire);
      delta = c_.cached_push - c_.count;
      // The rate, smoothed: three parts the old estimate, one part what
      // this poll saw. Never below one element per kRateScale pauses.
      unsigned seen = static_cast<unsigned>((delta - before) * kRateScale / gap);
      c_.rate = (3 * c_.rate + seen) / 4;
      if (c_.rate < 1) c_.rate = 1;
      if (delta >= c_.batch) {
        c_.gate.waited(true);
        return;
      }
    }
    if (c_.batch > 1) c_.batch /= 2;
    c_.gate.waited(false);
  }

  // Whether an element can stay when the ring goes, for nobody can tell when
  // it ends.
  static constexpr bool kStays = std::is_trivially_destructible_v<Slot>;

  // Ends the life of the element the last try_pop_borrow lent out.
  void release_lent() {
    if (!c_.lent) return;
    c_.lent->~Slot();
#ifdef WTC_CHECK
    std::memset(static_cast<void*>(c_.lent), 0xDB, sizeof(Slot));
#endif
    c_.lent = nullptr;
  }

  // The next element, or null if the queue was empty; advances past it.
  Slot* advance() {
    if (c_.count == c_.cached_push) {
      c_.cached_push = push_pub_.load(std::memory_order_acquire);
      if (c_.count == c_.cached_push) return nullptr;
      slip();
    }
    if (c_.off == kSlots) {
      // Element c_.count lives in the next block. Leave this one, then tell
      // the producer it may reuse everything below c_.count. The store must
      // follow the load of next: after it, the producer may write this
      // block's next pointer again.
      c_.blk = c_.blk->next.load(std::memory_order_acquire);
      c_.off = 0;
      pop_pub_.store(c_.count, std::memory_order_release);
    }
    Slot* e = at(c_.blk, c_.off);
    ++c_.off;
    ++c_.count;
    return e;
  }

public:
  spsc_ring() : push_pub_(0), pop_pub_(0)
#ifdef WTC_CHECK
                , owner_p_(0), owner_c_(0)
#endif
  {
    block* a = make_block();
    block* b = make_block();
    a->next.store(b, std::memory_order_relaxed);
    b->next.store(a, std::memory_order_relaxed);
    // The producer starts inside a without passing through turn_over, which
    // is where end is normally assigned. Without this line a keeps end == 0,
    // reads as drained one lap later, and is reused under the consumer.
    a->end = kSlots;
    p_ = producer_state{a, 0, 0, 0};
    c_ = consumer_state{a, 0, 0, 0, nullptr, nullptr, 0, 1, kRateScale, 0, 0, stream_gate{}};
  }

  spsc_ring(const spsc_ring&) = delete;
  spsc_ring& operator=(const spsc_ring&) = delete;

  // By contract, no other thread is inside push or try_pop now, nor will be;
  // one may be reading what it was lent last, and that block stays. The elements
  // still queued are the ones from the consumer's position up to the
  // producer's, along the path the consumer would take; then walking from
  // the consumer's block around the ring visits every block exactly once.
  ~spsc_ring() {
    if constexpr (!kStays) {
      release_lent();
      block* b = c_.blk;
      unsigned off = c_.off;
      for (std::uint64_t n = c_.count; n < p_.count; ++n) {
        if (off == kSlots) {
          b = b->next.load(std::memory_order_relaxed);
          off = 0;
        }
        at(b, off++)->~Slot();
      }
    }
    block* start = c_.blk;
    for (block* b = start->next.load(std::memory_order_relaxed); b != start;) {
      block* n = b->next.load(std::memory_order_relaxed);
      delete b;
      b = n;
    }
    if (!(kStays && c_.lent && readers::keep(c_.reader, c_.reader_count, start))) delete start;
  }

  // Whether another thread may still read what it was lent, now that the ring
  // is to be destroyed.
  bool read_elsewhere() const { return kStays && c_.lent && readers::elsewhere(c_.reader, c_.reader_count); }

  // One copy or one move into the slot, never both: the argument goes
  // straight in by forwarding.
  template <class S>
  void push(S&& s) {
    push_deferred(std::forward<S>(s));
    publish();
  }

  // push without publishing: the element is in its slot, but the consumer
  // cannot see it, or anything pushed after it, until publish. A run of
  // these followed by one publish costs one release store for the run
  // instead of one per element; the elements become visible together and
  // in order, which is what pushing them one by one with the consumer
  // looking away would have shown.
  template <class S>
  void push_deferred(S&& s) {
#ifdef WTC_CHECK
    claim(owner_p_, "producer");
#endif
    if (p_.off == kSlots) turn_over();
#ifdef WTC_CHECK
    const own_push_check own(filling_, this, "SPSC");
#endif
    ::new (static_cast<void*>(p_.blk->slots[p_.off].raw)) Slot(std::forward<S>(s));
    ++p_.off;
    ++p_.count;
  }

  // Publishes every element pushed so far and, if turn_over inserted a
  // block on the way, the next pointer that leads to it: the consumer reads
  // that pointer only after it has acquired a count beyond the block.
  void publish() { push_pub_.store(p_.count, std::memory_order_release); }

  // Pops the oldest element into f, called once with the element as an
  // rvalue still in its slot, or not at all when the queue was empty; the
  // slot is released after f returns.
  template <class F>
  bool consume(F&& f) {
    static_assert(std::is_nothrow_invocable_v<F, Slot&&>,
                  "the taker runs with the element still in its slot, which is released after it "
                  "returns; it must not throw");
#ifdef WTC_CHECK
    claim(owner_c_, "consumer");
#endif
    release_lent();
    Slot* e = advance();
    if (!e) return false;
    f(std::move(*e));
    e->~Slot();
    return true;
  }

  bool try_pop(Slot& out) {
    return consume([&](Slot&& s) noexcept { wtc::rt::move_out<Slot>(out, std::move(s)); });
  }

  // The next element in place, or null if the queue was empty. It stays
  // valid until this consumer's next pop of either kind, or the destructor
  // on its own thread; or, if it is not trivially destructible, on any.
  // The previously lent element is destroyed first, so it must not be
  // referenced any more when this is called.
  Slot* try_pop_borrow() {
#ifdef WTC_CHECK
    claim(owner_c_, "consumer");
#endif
    release_lent();
    c_.lent = advance();
    if (kStays && c_.lent) {
      c_.reader = readers::mine();
      c_.reader_count = readers::count(c_.reader);
    }
    return c_.lent;
  }

  // Not synchronised; hints for the owning threads only.
  std::uint64_t pushed() const { return p_.count; }
  std::uint64_t popped() const { return c_.count; }
  std::uint64_t slips() const { return c_.slips; }
  std::uint64_t streams() const { return c_.gate.streams(); }

private:
  void turn_over() {
    block* cand = p_.blk->next.load(std::memory_order_relaxed);
    // The candidate is drained when the consumer has announced that it left
    // every element the block holds. A never-filled block has end == 0.
    bool drained = cand->end <= p_.cached_pop;
    if (!drained) {
      // The one producer read of a consumer-written line, once per block.
      p_.cached_pop = pop_pub_.load(std::memory_order_acquire);
      drained = cand->end <= p_.cached_pop;
    }
    if (drained) {
      cand->end = p_.count + kSlots;
    } else {
      block* nb = make_block();
      nb->end = p_.count + kSlots;
      nb->next.store(cand, std::memory_order_relaxed);
      // The consumer reads this only after it has acquired a push_pub_
      // value beyond the current block, which the next push releases.
      p_.blk->next.store(nb, std::memory_order_release);
      cand = nb;
    }
    p_.blk = cand;
    p_.off = 0;
  }
};

} // namespace wtc::rt

#endif // WTC_RUNTIME_SPSC_RING_HPP
