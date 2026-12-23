// Elements aligned to 8, 64, 128, 256 and 4096 bytes on every topology of
// wtc::queue and on wtc::bounded: that they compile, and that every element
// is built at an address its type allows, through several segments. The
// segmented queues refused to compile an element aligned to more than a
// cache line.
//
// And that a segment of the multi-consumer form and of the one-counter form
// starts on an even line and fills whole pairs of lines (segment_queue.hpp,
// kPair), whatever malloc would have given it.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "../../shim/bounded.hpp"
#include "../../shim/queue.hpp"

namespace {
int failures = 0;
long misplaced = 0;

template <std::size_t A>
struct alignas(A) big {
  long v;
  explicit big(long x = -1) : v(x) { at(); }
  big(const big& o) : v(o.v) { at(); }
  big& operator=(const big& o) {
    v = o.v;
    return *this;
  }
  // Out of line, so that the compiler does not answer from the type.
  [[gnu::noinline]] void at() const {
    const void* volatile p = this;
    if (reinterpret_cast<std::uintptr_t>(p) % A) ++misplaced;
  }
};

// Pushes 0 to n-1, then pops until pop(i) does not find i next.
template <class Pop, class Push>
void through(const char* what, std::size_t align, long n, Pop&& pop, Push&& push) {
  misplaced = 0;
  long next = 0;
  for (long i = 0; i < n; ++i) push(i);
  while (pop(next)) ++next;
  if (next != n || misplaced) {
    std::fprintf(stderr, "%s, aligned to %zu: %ld of %ld arrived, %ld misplaced\n", what, align, next, n, misplaced);
    ++failures;
  }
}

template <std::size_t A>
void all() {
  using T = big<A>;
  using wtc::topology;
  // Past the first segment, and past a block of the ring.
  const long n = 3000;
  for (topology t : {topology::generic, topology::mpsc, topology::jiffy, topology::spsc, topology::spmc}) {
    wtc::queue<T> q(t);
    auto pop = [&](long want) {
      T e;
      return q.try_pop(e) && e.v == want;
    };
    through("queue", A, n, pop, [&](long i) { q.push(T(i)); });
    typename wtc::queue<T>::batch b;
    q.batch_begin(b);
    for (long i = 0; i < 100; ++i) q.push_deferred(b, T(i));
    q.batch_end(b);
    through("queue, a batch", A, 100, pop, [](long) {});
  }
  for (topology t : {topology::generic, topology::spsc, topology::scq}) {
    wtc::bounded<T> q(t, 64, false, wtc::wait_policy::spin);
    auto pop = [&](long want) {
      T e;
      return q.try_pop(e) && e.v == want;
    };
    through("bounded", A, 64, pop, [&](long i) { q.try_push(T(i)); });
  }
}

long segments = 0, odd = 0;
struct count_segments : wtc::rt::no_hooks {
  static void segment(const void* s) {
    ++segments;
    if (reinterpret_cast<std::uintptr_t>(s) % 128) ++odd;
  }
};

template <class T, bool kMany, bool kOne>
void paired(const char* what) {
  segments = odd = 0;
  // Blocks of one, two and three lines between the segments, so that malloc
  // has both kinds of address to give.
  std::vector<void*> between;
  {
    wtc::rt::segment_queue<T, kMany, 1024, 64, count_segments, kOne> q;
    for (int i = 0; i < 64 * 1024; ++i) {
      if (i % 512 == 0) between.push_back(std::aligned_alloc(64, 64 * (1 + i / 512 % 3)));
      q.push(T{});
    }
  }
  for (void* p : between) std::free(p);
  if (segments < 64 || odd) {
    std::fprintf(stderr, "%s: %ld of %ld segments start on an odd line\n", what, odd, segments);
    ++failures;
  }
}
}  // namespace

int main() {
  all<8>();
  all<64>();
  all<128>();
  all<256>();
  all<4096>();
  paired<long, true, false>("generic, 8 bytes");
  paired<big<64>, true, false>("generic, 64 bytes");
  paired<long, false, true>("jiffy, 8 bytes");
  paired<big<64>, false, true>("jiffy, 64 bytes");
  if (failures) return 1;
  std::printf("aligned_test: ok\n");
  return 0;
}
