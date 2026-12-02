// wtc::rt::recycle_ring: a fixed pool of blocks that a queue's objects go
// round, from its producer to its consumer through the queue and back to
// the producer through this ring, so that neither calls the allocator.
//
// What it is for. A push preceded by an allocation is not lock-free, nor
// is a pop followed by a free: malloc and free may take locks. Where the
// compiler proves that the producer's allocation and the consumer's
// deallocation are the only fate of the objects a bounded queue carries,
// it replaces the one with take and the other with give. The hand-off then
// makes no allocator call at all, and its progress is that of the queue
// and of this ring's two operations, each a bounded number of steps.
//
// The fact the compiler must prove before replacing an allocation with
// take and a deallocation with give:
//
//   The queue has exactly one producer and one consumer. Every object the
//   producer pushes comes from the one allocation that take replaces, made
//   on the producer's thread, of at most the ring's block size; every
//   object the consumer pops reaches the one deallocation that give
//   replaces, on the consumer's thread, and nothing keeps a pointer to it
//   after that. So exactly one thread calls take and exactly one calls
//   give, and every block given back is one taken from this ring. The
//   ring is built with count = the queue's capacity plus the most objects
//   the producer and the consumer hold at once outside the queue (taken
//   and not yet pushed, popped and not yet given back), so that a take
//   always finds a block. The ring is destroyed after both have made their
//   last call, and no block is used after that.
//
// What breaks if that fact is false:
//
//   A take that finds no block, because more objects are out than the
//   count allows, aborts with a message: there is no allocator to fall
//   back to, by design, since a fallback would hide the allocation the
//   proof was meant to remove. A give that finds all count blocks already
//   in the ring aborts too: only a block given back twice, or one that is
//   not the ring's, can make it so. That is all a build without WTC_CHECK
//   catches of either. A block given back twice while another is still
//   out goes in a second time, and two takes later the same memory is two
//   live objects; a block that is not the ring's is handed out as one. An
//   object given back while something still points to it is reused under
//   that pointer: the producer's next object and the stale reader share
//   memory, and each sees the other's writes. A second giver or taker
//   races on the ring's indices: a block is handed out twice, or never,
//   and the same memory becomes two live objects. A block of the ring
//   used after the ring is destroyed is a use after free. With WTC_CHECK
//   defined, every block given back twice, every block that is not the
//   ring's and a second giver or taker abort; a pointer kept past a give,
//   and a block used after the ring is gone, are not detected at all.
//   TSan reports a second giver or taker only on interleavings where the
//   race happens to occur.
//
// Memory. The constructor makes every block at once, in one slab of
// count blocks, each rounded up to a cache line so that the block the
// producer fills and the one the consumer reads never share a line, and
// aligned to one, which is more than malloc and the global operator new
// promise. The slab and the ring's slots are the only allocations, both in
// the constructor; the destructor frees both. take and give allocate
// nothing and free nothing (runtime/test/first_use_test.cpp, modes recycle
// and recycle_bounded, counts every allocator call they make: none). The
// constructor also writes every page of the slab and of the slots, so that
// the first lap takes no page fault on either thread. So all of it is in
// use from the moment the queue is built, count blocks of a stride each
// (8 MiB for 8192 blocks of 1 KiB), however few objects the queue ever
// holds.
//
// Order, and what it costs. Blocks come back first in, first out, so a
// queue that holds few objects still goes round all count blocks, one
// after another, where malloc would hand the same block back each time.
// Each block is touched once a lap, and a lap stays in the cache only if
// count blocks fit there. Handing out the block given back last would keep
// one block in the cache, but then the producer and the consumer would
// both work at one end, the top of a stack: a compare-and-swap there that
// fails whenever the other side moved it first, and a pop that must guard
// against ABA. The ring gives each side an index of its own, which is what
// keeps take and give to a fixed number of steps.
//
// Semantics. A block taken is memory a freed object occupied, or fresh
// from the slab; for recycle_kind::calloc_ it is zeroed first, so that the
// guarantee calloc makes still holds. Nothing else about the memory is
// promised, as nothing is about fresh memory from malloc or operator new.
// Constructors and destructors are the program's and still run: only the
// raw allocation and deallocation are replaced.
//
// Ordering. give stores the block in its slot and publishes it with a
// release store of the count given; take reads that count with an acquire
// load before it reads the slot. So everything the consumer did with the
// object before giving it back happens before everything the producer
// does with it after taking it: the reuse is ordered as a free followed by
// a malloc that returned the same address would be. take publishes the
// count taken the same way, so the consumer reuses a slot only after the
// producer has read it out. The blocks the constructor puts in the ring
// are published by whatever makes the ring known to the two threads (the
// queue that holds it is built before they start).
//
// Progress. take and give are each wait-free: a fixed number of steps
// (one acquire load at most beyond its own side's fields), plus the
// zeroing of size bytes for calloc_'s take. Neither waits for the other
// thread: the pool's bound is what guarantees a block is there.
//
// Measured: not for speed. Recycling is here for the progress it gives the
// hand-off, not as a speed-up; what is checked is that it calls no
// allocator.

#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

namespace wtc::rt {

// The allocator whose calls a recycled object's take and give replace. The
// compiler passes it as a constant, read from the allocation it replaces.
// The blocks are the ring's own either way; the kind says only whether a
// block is zeroed when taken.
enum class recycle_kind : int {
  malloc_ = 0,  // malloc; free
  calloc_ = 1,  // calloc of one element; free; zeroed when taken
  new_ = 2,     // the global operator new; operator delete
};

class recycle_ring {
 public:
  static constexpr std::size_t kLine = 64;
  // The smallest page of the supported systems: writing a byte every kPage
  // bytes touches every page, whatever the page size is.
  static constexpr std::size_t kPage = 4096;

  // count blocks of at least size bytes each, all in the ring. Allocates
  // the slab and the slots; throws std::bad_alloc where that fails.
  recycle_ring(std::size_t count, std::size_t size, recycle_kind kind)
      : count_(count),
        size_(size),
        stride_(round_up(size == 0 ? 1 : size)),
        cap_(pow2_at_least(count)),
        mask_(cap_ - 1),
        zero_(kind == recycle_kind::calloc_),
        kind_(kind) {
    if (count != 0 && stride_ > SIZE_MAX / count) throw std::bad_alloc();
    if (count != 0) {
      slab_ = static_cast<unsigned char*>(std::aligned_alloc(kLine, count * stride_));
      if (!slab_) throw std::bad_alloc();
    }
    slots_ = static_cast<void**>(std::malloc(cap_ * sizeof(void*)));
    if (!slots_) {
      std::free(slab_);
      throw std::bad_alloc();
    }
    // Every page of the slab and of the slots is written here, so that no
    // take or give, on either thread, is the first to touch one: a page's
    // first touch faults into the kernel, which may wait.
    for (std::size_t off = 0; off < count * stride_; off += kPage)
      static_cast<volatile unsigned char*>(slab_)[off] = 0;
    for (std::size_t i = 0; i < cap_; ++i) slots_[i] = i < count ? slab_ + i * stride_ : nullptr;
#ifdef WTC_CHECK
    try {
      in_pool_ = new std::atomic<unsigned char>[count == 0 ? 1 : count];
    } catch (...) {
      std::free(slots_);
      std::free(slab_);
      throw;
    }
    for (std::size_t i = 0; i < count; ++i) in_pool_[i].store(1, std::memory_order_relaxed);
#endif
    p_given_ = count;
    c_given_ = count;
    given_.store(count, std::memory_order_release);
  }

  recycle_ring(const recycle_ring&) = delete;
  recycle_ring& operator=(const recycle_ring&) = delete;

  // The blocks go back to the allocator with the slab, wherever they are.
  ~recycle_ring() {
#ifdef WTC_CHECK
    delete[] in_pool_;
#endif
    std::free(slots_);
    std::free(slab_);
  }

  std::size_t count() const { return count_; }
  std::size_t size() const { return size_; }
  recycle_kind kind() const { return kind_; }

  // The producer's next block: one the consumer gave back, or one the
  // constructor put in. Never null; aborts when the ring is empty, which
  // the bound rules out.
  void* take() {
#ifdef WTC_CHECK
    claim(taker_, "taker");
#endif
    const std::uint64_t t = p_taken_;
    if (t == p_given_) {
      p_given_ = given_.load(std::memory_order_acquire);
      if (t == p_given_) exhausted();
    }
    void* p = slots_[t & mask_];
#ifdef WTC_CHECK
    in_pool_[index(p)].store(0, std::memory_order_relaxed);
#endif
    p_taken_ = t + 1;
    taken_.store(t + 1, std::memory_order_release);
    if (zero_) std::memset(p, 0, size_);
    return p;
  }

  // The consumer's block, back to the producer. A null block is ignored,
  // as free and delete ignore it. Aborts when the ring already holds all
  // count blocks, which only a block given twice or a block not the ring's
  // can make it; with WTC_CHECK, also on any block given twice, and on any
  // block not the ring's.
  void give(void* p) {
    if (!p) return;
#ifdef WTC_CHECK
    claim(giver_, "giver");
    check_block(p);
    // Set before the block is published below, cleared by the take that
    // hands it out again: a block given back while its bit is still set
    // was never taken since it was last given.
    if (in_pool_[index(p)].exchange(1, std::memory_order_relaxed)) given_twice(p);
#endif
    const std::uint64_t g = c_given_;
    if (g - c_taken_ == count_) {
      c_taken_ = taken_.load(std::memory_order_acquire);
      if (g - c_taken_ == count_) overfull(p);
    }
    slots_[g & mask_] = p;
    c_given_ = g + 1;
    given_.store(g + 1, std::memory_order_release);
  }

  // Whether p is one of this ring's blocks.
  bool owns(const void* p) const {
    const auto a = reinterpret_cast<std::uintptr_t>(p), base = reinterpret_cast<std::uintptr_t>(slab_);
    return slab_ && a >= base && a - base < count_ * stride_ && (a - base) % stride_ == 0;
  }

 private:
  static std::size_t round_up(std::size_t n) {
    if (n > SIZE_MAX - (kLine - 1)) throw std::bad_alloc();
    return (n + kLine - 1) / kLine * kLine;
  }
  static std::size_t pow2_at_least(std::size_t n) {
    std::size_t p = 1;
    while (p < n) {
      if (p > SIZE_MAX / 2) throw std::bad_alloc();
      p *= 2;
    }
    return p;
  }

  [[noreturn]] void exhausted() const {
    std::fprintf(stderr,
                 "wtc: recycle pool exhausted: all %zu blocks of ring %p are out; the bound on "
                 "objects outside the queue does not hold\n",
                 count_, static_cast<const void*>(this));
    std::abort();
  }
  [[noreturn]] void overfull(const void* p) const {
    std::fprintf(stderr,
                 "wtc: recycle contract violated: block %p given back to a full ring %p "
                 "(given twice, or not the ring's)\n",
                 p, static_cast<const void*>(this));
    std::abort();
  }

#ifdef WTC_CHECK
  // A thread's identity: the address of a thread-local, which no two live
  // threads share. pthread_t is an integer on Linux and a pointer on macOS.
  static std::uintptr_t self() {
    thread_local char tag;
    return reinterpret_cast<std::uintptr_t>(&tag);
  }
  void claim(std::atomic<std::uintptr_t>& owner, const char* role) {
    const std::uintptr_t me = self();
    std::uintptr_t seen = owner.load(std::memory_order_relaxed);
    if (seen == me) return;
    if (seen == 0 && owner.compare_exchange_strong(seen, me, std::memory_order_relaxed)) return;
    if (seen == me) return;
    std::fprintf(stderr,
                 "wtc: recycle contract violated: a second %s thread on ring %p "
                 "(first %#lx, now %#lx)\n",
                 role, static_cast<void*>(this), static_cast<unsigned long>(seen),
                 static_cast<unsigned long>(me));
    std::abort();
  }
  void check_block(const void* p) const {
    if (owns(p)) return;
    std::fprintf(stderr, "wtc: recycle contract violated: block %p given back is not one of ring %p's\n", p,
                 static_cast<const void*>(this));
    std::abort();
  }
  std::size_t index(const void* p) const {
    return (reinterpret_cast<std::uintptr_t>(p) - reinterpret_cast<std::uintptr_t>(slab_)) / stride_;
  }
  [[noreturn]] void given_twice(const void* p) const {
    std::fprintf(stderr,
                 "wtc: recycle contract violated: block %p given back twice to ring %p "
                 "(it is in the ring already)\n",
                 p, static_cast<const void*>(this));
    std::abort();
  }
#endif

  // Read by both sides, written only by the constructor.
  alignas(kLine) const std::size_t count_;
  const std::size_t size_;
  const std::size_t stride_;
  const std::uint64_t cap_;
  const std::uint64_t mask_;
  const bool zero_;
  const recycle_kind kind_;
  unsigned char* slab_ = nullptr;
  void** slots_ = nullptr;
  // The taker's: its own count and its copy of the giver's.
  alignas(kLine) std::uint64_t p_taken_ = 0;
  std::uint64_t p_given_ = 0;
  // The giver's: its own count and its copy of the taker's.
  alignas(kLine) std::uint64_t c_given_ = 0;
  std::uint64_t c_taken_ = 0;
  // Each written by one side only, on a line of its own.
  alignas(kLine) std::atomic<std::uint64_t> given_{0};
  alignas(kLine) std::atomic<std::uint64_t> taken_{0};
#ifdef WTC_CHECK
  alignas(kLine) std::atomic<std::uintptr_t> taker_{0};
  std::atomic<std::uintptr_t> giver_{0};
  // One per block: whether it is in the ring. Both sides write it, but a
  // block passes from one to the other only through the queue's release
  // and acquire or this ring's, which order the writes.
  std::atomic<unsigned char>* in_pool_ = nullptr;
#endif
};

}  // namespace wtc::rt
