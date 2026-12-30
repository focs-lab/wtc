// Tests of the recycling pool (runtime/recycle_ring.hpp).
//
//   recycle_ring_test unit         one thread: the constructor puts count
//                                  distinct blocks of the ring's own in,
//                                  each on lines of its own; blocks given
//                                  back are taken in order, lap after lap
//                                  of slots more than count; calloc's
//                                  blocks come back zeroed; a null block
//                                  is ignored
//   recycle_ring_test stress [N]   a producer takes each object from the
//                                  ring, fills it and pushes the pointer
//                                  through a bounded ring of capacity C to
//                                  a consumer, which checks it, writes
//                                  over it as a program that uses its
//                                  object would, and gives it back; the
//                                  pool holds exactly C + 2 blocks, the
//                                  queue's capacity and one in each hand,
//                                  so a bound one short would abort; for
//                                  each allocator kind
//   recycle_ring_test exhaust      one take more than count: must abort
//   recycle_ring_test twice        a block given back twice, into a ring
//                                  of three blocks in four slots, so that
//                                  it overfills the blocks before the
//                                  slots: must abort
//   recycle_ring_test twiceheld    a block given back twice while another
//                                  is still taken, so that the ring is not
//                                  full: must abort under WTC_CHECK
//   recycle_ring_test foreign      a block that is not the ring's given
//                                  back: must abort under WTC_CHECK
//   recycle_ring_test twogivers    two consumers giving back to one ring:
//                                  must abort under WTC_CHECK, and race
//                                  under ThreadSanitizer
//   recycle_ring_test faults       one thread goes once round 8192 blocks
//                                  of 1 KiB, then of 4 KiB, taking, writing
//                                  and giving back each, as a queue that
//                                  never holds more than one object would:
//                                  the first lap takes no page fault, since
//                                  the constructor wrote every page (not
//                                  run under a sanitizer, whose shadow
//                                  memory faults on its own)
//
// Run it under ThreadSanitizer as well. The stress mode is the one that
// matters there: the consumer's writes to an object and the producer's
// writes after reusing it touch the same memory, and only the ring's
// release and acquire order them.
//
// That take and give make no allocator call is tested in
// first_use_test.cpp (mode recycle), which counts every call.

#include "bounded_ring.hpp"
#include "recycle_ring.hpp"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <sys/resource.h>
#include <thread>
#include <vector>

namespace {

using wtc::rt::recycle_kind;
using wtc::rt::recycle_ring;

int failures = 0;

void expect(bool ok, const char* what) {
  if (ok) return;
  std::fprintf(stderr, "FAIL: %s\n", what);
  ++failures;
}

struct object {
  std::uint64_t seq;
  std::uint64_t words[7];
};

constexpr recycle_kind kKinds[] = {recycle_kind::malloc_, recycle_kind::calloc_, recycle_kind::new_};

void unit() {
  for (recycle_kind kind : kKinds) {
    // Five blocks in eight slots: the counts wrap the slots at a different
    // point from the blocks.
    constexpr std::size_t kCount = 5;
    recycle_ring r(kCount, sizeof(object), kind);
    expect(r.count() == kCount && r.size() == sizeof(object) && r.kind() == kind, "the ring reports its shape");
    std::vector<void*> blocks;
    std::set<void*> distinct;
    for (std::size_t i = 0; i < kCount; ++i) {
      void* p = r.take();
      expect(p != nullptr, "the ring's blocks are there from the start");
      expect(r.owns(p), "a block taken is the ring's");
      expect(reinterpret_cast<std::uintptr_t>(p) % recycle_ring::kLine == 0, "a block starts a line");
      blocks.push_back(p);
      distinct.insert(p);
    }
    expect(distinct.size() == kCount, "the constructor's blocks are distinct");
    for (std::size_t i = 1; i < kCount; ++i)
      expect(static_cast<char*>(blocks[i]) - static_cast<char*>(blocks[i - 1]) >= static_cast<long>(recycle_ring::kLine),
             "no two blocks share a line");

    // FIFO over many laps, with the order changed each lap.
    bool fifo = true;
    for (int lap = 0; lap < 100; ++lap) {
      std::vector<void*> order(blocks.rbegin(), blocks.rend());
      if (lap % 2) order.assign(blocks.begin(), blocks.end());
      for (void* p : order) r.give(p);
      for (std::size_t i = 0; i < kCount; ++i)
        if ((blocks[i] = r.take()) != order[i]) fifo = false;
    }
    expect(fifo, "the ring hands blocks back in the order they were given");

    r.give(nullptr);  // ignored, as free(nullptr) is
    if (kind == recycle_kind::calloc_) {
      // Dirty a block, give it back, and take it again: calloc's promise.
      auto* o = static_cast<object*>(blocks[0]);
      std::memset(o, 0xAB, sizeof *o);
      for (void* p : blocks) r.give(p);
      auto* again = static_cast<object*>(r.take());
      expect(again == o, "the dirty block is the one taken back");
      bool zero = again->seq == 0;
      for (std::uint64_t w : again->words) zero = zero && w == 0;
      expect(zero, "a calloc block taken from the ring is zeroed");
    }
  }
  // A size of zero, as malloc(0) may be asked, still gets a block of its own.
  recycle_ring z(2, 0, recycle_kind::malloc_);
  void* a = z.take();
  void* b = z.take();
  expect(a && b && a != b, "blocks of size zero are distinct");
}

void stress(std::uint64_t n, recycle_kind kind) {
  constexpr std::size_t kQueue = 64;
  wtc::rt::bounded_ring<object*> forward(kQueue, false, false, false);
  // The queue's capacity, one object in the producer's hand (taken, not
  // yet pushed) and one in the consumer's (popped, not yet given back).
  recycle_ring pool(forward.capacity() + 2, sizeof(object), kind);
  std::atomic<bool> bad{false};

  std::thread consumer([&] {
    for (std::uint64_t expected = 0; expected < n;) {
      object* o = nullptr;
      if (!forward.consume([&](object*&& e) noexcept { o = e; })) continue;
      bool ok = o->seq == expected;
      for (unsigned i = 0; i < 7; ++i) ok = ok && o->words[i] == expected * 7 + i;
      if (!ok) bad.store(true, std::memory_order_relaxed);
      // The consumer's own use of the object: it writes over it before
      // giving it back, and the producer's next writes must come after.
      o->seq = ~std::uint64_t(0);
      for (std::uint64_t& w : o->words) w = 0xDEADBEEF;
      pool.give(o);
      ++expected;
    }
  });
  for (std::uint64_t i = 0; i < n; ++i) {
    auto* o = static_cast<object*>(pool.take());
    if (kind == recycle_kind::calloc_ && (o->seq != 0 || o->words[0] != 0)) bad.store(true, std::memory_order_relaxed);
    o->seq = i;
    for (unsigned k = 0; k < 7; ++k) o->words[k] = i * 7 + k;
    while (!forward.try_push(o)) {
    }
  }
  consumer.join();
  expect(!bad.load(), "every object arrives whole and in order");
}

void exhaust() {
  recycle_ring r(3, sizeof(object), recycle_kind::malloc_);
  for (int i = 0; i < 4; ++i) r.take();
}

void twice() {
  recycle_ring r(3, sizeof(object), recycle_kind::malloc_);
  void* a = r.take();
  r.give(a);
  r.give(a);
}

void twiceheld() {
  recycle_ring r(3, sizeof(object), recycle_kind::malloc_);
  void* a = r.take();
  r.take();
  r.give(a);
  r.give(a);
}

void foreign() {
  recycle_ring r(2, sizeof(object), recycle_kind::malloc_);
  r.take();
  r.give(std::malloc(sizeof(object)));
}

// Two consumers give back blocks the producer took, half each.
void twogivers(std::uint64_t n) {
  recycle_ring r(n, sizeof(object), recycle_kind::malloc_);
  std::vector<void*> blocks;
  for (std::uint64_t i = 0; i < n; ++i) blocks.push_back(r.take());
  auto give = [&](std::size_t from) {
    for (std::size_t i = from; i < blocks.size(); i += 2) r.give(blocks[i]);
  };
  std::thread a(give, 0), b(give, 1);
  a.join();
  b.join();
}

long minor_faults() {
  rusage u{};
  getrusage(RUSAGE_SELF, &u);
  return u.ru_minflt;
}

// Without the constructor's writes the first lap faults once a page: 2048
// times for the 1 KiB blocks, 8192 for the 4 KiB ones.
void faults() {
  for (std::size_t size : {std::size_t(1024), std::size_t(4096)}) {
    recycle_ring r(8192, size, recycle_kind::malloc_);
    const long before = minor_faults();
    for (int i = 0; i < 8192; ++i) {
      auto* p = static_cast<unsigned char*>(r.take());
      p[0] = 1;
      p[size - 1] = 1;
      r.give(p);
    }
    const long taken = minor_faults() - before;
    if (taken > 8) std::fprintf(stderr, "%ld page faults in the first lap of %zu-byte blocks\n", taken, size);
    expect(taken <= 8, "the first lap takes no page fault");
  }
}

std::uint64_t count_arg(int argc, char** argv, std::uint64_t dflt) {
  return argc > 2 ? std::strtoull(argv[2], nullptr, 10) : dflt;
}

}  // namespace

int main(int argc, char** argv) {
  const char* mode = argc > 1 ? argv[1] : "unit";
  if (!std::strcmp(mode, "unit")) {
    unit();
  } else if (!std::strcmp(mode, "stress")) {
    const std::uint64_t n = count_arg(argc, argv, 2'000'000);
    for (recycle_kind kind : kKinds) stress(n, kind);
  } else if (!std::strcmp(mode, "exhaust")) {
    exhaust();
  } else if (!std::strcmp(mode, "twice")) {
    twice();
  } else if (!std::strcmp(mode, "twiceheld")) {
    twiceheld();
  } else if (!std::strcmp(mode, "foreign")) {
    foreign();
  } else if (!std::strcmp(mode, "twogivers")) {
    twogivers(count_arg(argc, argv, 200'000));
  } else if (!std::strcmp(mode, "faults")) {
    faults();
  } else {
    std::fprintf(stderr, "usage: recycle_ring_test unit | stress [N] | exhaust | twice | twiceheld | foreign | twogivers [N] | faults\n");
    return 2;
  }
  if (failures) return 1;
  std::printf("recycle_ring_test %s: ok\n", mode);
  return 0;
}
