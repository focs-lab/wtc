// What the first operation of a thread, and of the process, does beyond
// its algorithm. Progress is claimed of an operation's own steps; a first
// use that takes a lock, allocates or spins for a measurement makes the
// claim false once per thread or once per process, which a real-time or
// signal-handler path observes.
//
//   tick_rate  the first catch-up of the spsc ring's and of the
//              single-consumer queue's consumer in the process: no
//              static-initialisation guard and well under the 200 µs the
//              counter's rate takes to measure, which the queue's
//              constructor has done.
//   first_ops  the first push and pop of a fresh thread on each queue that
//              uses hazard pointers: no allocator call, no guard, no
//              thread-exit registration (the thread_local destructor that
//              reaches the dynamic linker's lock) and no mutex.
//   index_queue  pushes and pops on the bounded index queue, both
//              variants over both rings, from threads other than the one
//              that built it, many laps round its rings: none calls the
//              allocator, nor anything else counted.
//   recycle    a producer and a consumer, each a fresh thread, hand
//              objects through a bounded ring, the producer taking each
//              from the recycling pool and the consumer giving each back,
//              many laps of the pool, for each allocator kind: no take,
//              push, pop or give calls the allocator, nor anything else
//              counted. The pool is built before, with every block it
//              will ever hand out.
//   recycle_bounded  the same through the shim's wtc::bounded<T*>, as the
//              recycling rewrite calls it (recycle_fill after the queue is
//              built, recycle_take, try_push, try_pop, recycle_give), on
//              the tags a queue with one producer and one consumer may
//              get: the ring, the settled ring, and the lock-free ring of
//              indices.
//   untied     a thread whose key cannot be set (calloc failing, the key
//              past the first 32) uses a wcq queue and exits untied: its
//              operations fall back, counted, and it holds no thread slot
//              afterwards, so two threads at once on a queue for two find
//              theirs.
//   wcq_first  a queue over the wait-free ring is the process's first
//              user of hazard records: the first push and pop of fresh
//              threads are clean all the same, its constructor having set
//              the domain up.
//   retire     pops on each hazard-using queue across many segments, so
//              that pops retire segments and scan: the only allocator
//              calls a pop makes are the frees of segments.
//   keys40     forty pthread keys created before any queue: the hazard
//              key is past glibc's first 32, key_allocates() says so, and
//              a fresh thread's first push makes the one allocation
//              hazard.hpp states (glibc's block for the key's value) and
//              nothing else; its next push makes none.
//   enomem     as keys40, with that allocation failing: the push still
//              succeeds, the failure is counted (unhooked()), the next
//              push sets the key, and the thread's exit gives the record
//              back for the next thread.
//
// The counts come from interposing the C allocator and from wrapping, at
// link time, __cxa_guard_acquire, __cxa_thread_atexit and
// pthread_mutex_lock. Built without sanitizers only: their own
// interceptors would be counted too, and an interposed allocator would
// replace theirs.
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

#include "../../shim/bounded.hpp"
#include "bounded_ring.hpp"
#include "index_ring.hpp"
#include "recycle_ring.hpp"
#include "segment_queue.hpp"
#include "spmc_queue.hpp"
#include "spsc_ring.hpp"

namespace {
thread_local bool t_on = false;
thread_local int t_guards = 0;
thread_local int t_allocs = 0;    // malloc, calloc, realloc and the aligned forms
thread_local int t_frees = 0;
thread_local int t_atexits = 0;
thread_local int t_locks = 0;
thread_local bool t_fail_calloc = false;
int failures = 0;

#define EXPECT(c)                                                            \
  do {                                                                       \
    if (!(c)) {                                                              \
      std::fprintf(stderr, "%s:%d: expected %s\n", __FILE__, __LINE__, #c); \
      ++failures;                                                            \
    }                                                                        \
  } while (0)
}  // namespace

// -Wl,--wrap=...: what this program's own code calls. A guarded static
// initialisation, a thread_local destructor's registration (the compiler
// emits the call at the variable's first use), and a mutex.
extern "C" int __real___cxa_guard_acquire(std::uint64_t*);
extern "C" int __wrap___cxa_guard_acquire(std::uint64_t* g) {
  if (t_on) ++t_guards;
  return __real___cxa_guard_acquire(g);
}
extern "C" int __real___cxa_thread_atexit(void (*)(void*), void*, void*);
extern "C" int __wrap___cxa_thread_atexit(void (*f)(void*), void* o, void* d) {
  if (t_on) ++t_atexits;
  return __real___cxa_thread_atexit(f, o, d);
}
extern "C" int __real_pthread_mutex_lock(pthread_mutex_t*);
extern "C" int __wrap_pthread_mutex_lock(pthread_mutex_t* m) {
  if (t_on) ++t_locks;
  return __real_pthread_mutex_lock(m);
}

// The C allocator, interposed: the C++ allocator and the C library's own
// internal calls (the calloc inside __cxa_thread_atexit_impl) reach these.
extern "C" void* __libc_malloc(std::size_t);
extern "C" void* __libc_calloc(std::size_t, std::size_t);
extern "C" void* __libc_realloc(void*, std::size_t);
extern "C" void* __libc_memalign(std::size_t, std::size_t);
extern "C" void __libc_free(void*);
extern "C" void* malloc(std::size_t n) {
  if (t_on) ++t_allocs;
  return __libc_malloc(n);
}
extern "C" void* calloc(std::size_t a, std::size_t b) {
  if (t_on) ++t_allocs;
  if (t_fail_calloc) return nullptr;
  return __libc_calloc(a, b);
}
extern "C" void* realloc(void* p, std::size_t n) {
  if (t_on) ++t_allocs;
  return __libc_realloc(p, n);
}
extern "C" void* aligned_alloc(std::size_t a, std::size_t n) {
  if (t_on) ++t_allocs;
  return __libc_memalign(a, n);
}
extern "C" void* memalign(std::size_t a, std::size_t n) {
  if (t_on) ++t_allocs;
  return __libc_memalign(a, n);
}
extern "C" int posix_memalign(void** out, std::size_t a, std::size_t n) {
  if (t_on) ++t_allocs;
  void* p = __libc_memalign(a, n);
  if (!p) return 12;  // ENOMEM
  *out = p;
  return 0;
}
extern "C" void free(void* p) {
  if (t_on && p) ++t_frees;
  __libc_free(p);
}

namespace {
using clk = std::chrono::steady_clock;

struct probe_result {
  int guards, allocs, frees, atexits, locks;
  double us;
  bool clean() const { return guards == 0 && allocs == 0 && frees == 0 && atexits == 0 && locks == 0; }
};

template <class F>
probe_result probe(const char* what, F&& f) {
  t_guards = t_allocs = t_frees = t_atexits = t_locks = 0;
  t_on = true;
  const auto t0 = clk::now();
  f();
  const auto t1 = clk::now();
  t_on = false;
  const probe_result r{t_guards, t_allocs, t_frees, t_atexits, t_locks,
                       std::chrono::duration<double, std::micro>(t1 - t0).count()};
  std::printf("%-48s guards %d allocs %d frees %d atexits %d locks %d %8.1f us\n", what, r.guards,
              r.allocs, r.frees, r.atexits, r.locks, r.us);
  return r;
}

// Half of the 200 µs a measurement of the rate takes, which is what this must
// catch, and far above what a catch-up held up on a shared host takes: 10 was
// not (11.7 on a CI runner, with no measurement in it).
constexpr double kFirstCatchUpUs = 100.0;

void tick_rate() {
  // The queues are built here, which measures the rate; their first
  // catch-ups are then each the first of their kind in the process.
  wtc::rt::spsc_ring<std::uint64_t> r;
  wtc::rt::segment_queue<std::uint64_t, false> m;
  r.push(std::uint64_t{7});
  for (std::uint64_t i = 0; i < 200; ++i) m.push(i);
  std::thread([&] {
    std::uint64_t v = 0;
    probe_result p = probe("spsc pop, first catch-up in the process", [&] { r.try_pop(v); });
    EXPECT(v == 7);
    EXPECT(p.guards == 0);
    EXPECT(p.us < kFirstCatchUpUs);
    // The single consumer's first slip point is its first cell.
    p = probe("mpsc pop, first slip point in the process", [&] { m.try_pop(v); });
    EXPECT(v == 0);
    EXPECT(p.guards == 0);
    EXPECT(p.us < kFirstCatchUpUs);
  }).join();
  EXPECT(wtc::rt::ticks_per_ms() != 0);
}
// Each probe in a thread of its own, so that each is that thread's first
// operation; the queues were built, and hold elements, before.
template <class F>
void fresh(const char* what, F&& f) {
  std::thread([&] { EXPECT(probe(what, f).clean()); }).join();
}

void first_ops() {
  wtc::rt::segment_queue<std::uint64_t, true> g;
  wtc::rt::segment_queue<std::uint64_t, false> m;
  wtc::rt::spmc_queue<std::uint64_t> s;
  for (std::uint64_t i = 0; i < 8; ++i) {
    g.push(i);
    m.push(i);
    s.push(i);
  }
  std::uint64_t v = 0;
  fresh("generic push, first in a fresh thread", [&] { g.push(std::uint64_t{100}); });
  fresh("generic pop, first in a fresh thread", [&] { EXPECT(g.try_pop(v)); });
  fresh("mpsc push, first in a fresh thread", [&] { m.push(std::uint64_t{100}); });
  // The single consumer: one thread for the whole run, as its contract says.
  std::thread([&] {
    EXPECT(probe("mpsc pop, first in its thread", [&] { EXPECT(m.try_pop(v)); }).clean());
    for (int i = 0; i < 8; ++i) m.try_pop(v);
  }).join();
  fresh("spmc pop, first in a fresh thread", [&] { EXPECT(s.try_pop(v)); });
  fresh("spmc pop, first in another fresh thread", [&] { EXPECT(s.try_pop(v)); });
}
// Every pop of n elements pushed into segments of four cells, one pop at
// a time under the probe's counters: none may call anything but free, and
// the frees, summed, are the segments the queue retired.
template <class Q>
void pops_free_only(const char* what, Q& q, int n) {
  int max_allocs = 0, frees = 0, other = 0;
  std::uint64_t v = 0;
  for (int i = 0; i < n; ++i) {
    t_guards = t_allocs = t_frees = t_atexits = t_locks = 0;
    t_on = true;
    const bool got = q.try_pop(v);
    t_on = false;
    EXPECT(got && v == static_cast<std::uint64_t>(i));
    if (t_allocs > max_allocs) max_allocs = t_allocs;
    frees += t_frees;
    other += t_guards + t_atexits + t_locks;
  }
  std::printf("%-48s max allocs per pop %d, frees %d, other %d\n", what, max_allocs, frees, other);
  EXPECT(max_allocs == 0);
  EXPECT(other == 0);
  EXPECT(frees > 0);  // the segments retired were freed, by these pops
}

void retire() {
  constexpr int n = 4 * 40;
  std::thread([&] {
    wtc::rt::spmc_queue<std::uint64_t, 4> s;
    wtc::rt::segment_queue<std::uint64_t, true, 4> g;
    wtc::rt::segment_queue<std::uint64_t, false, 4> m;
    for (int i = 0; i < n; ++i) {
      s.push(std::uint64_t(i));
      g.push(std::uint64_t(i));
      m.push(std::uint64_t(i));
    }
    pops_free_only("spmc pops over 40 segments", s, n);
    pops_free_only("generic pops over 40 segments", g, n);
    pops_free_only("mpsc pops over 40 segments", m, n);
  }).join();
}
template <template <class> class Ring>
void index_queue_over(const char* ring) {
  for (bool exact : {false, true}) {
    wtc::rt::index_queue<std::uint64_t, wtc::rt::no_ring_hooks, Ring> q(8, exact, 4);
    std::thread prod([&] {
      for (std::uint64_t i = 0; i < 20000; ++i) {
        probe_result r{};
        t_guards = t_allocs = t_frees = t_atexits = t_locks = 0;
        t_on = true;
        while (!q.try_push(i)) {
        }
        t_on = false;
        r = {t_guards, t_allocs, t_frees, t_atexits, t_locks, 0};
        if (!r.clean()) {
          EXPECT(r.clean());
          break;
        }
      }
    });
    std::thread cons([&] {
      std::uint64_t v = 0, next = 0;
      while (next < 20000) {
        t_guards = t_allocs = t_frees = t_atexits = t_locks = 0;
        t_on = true;
        const bool got = q.try_pop(v);
        t_on = false;
        const probe_result r{t_guards, t_allocs, t_frees, t_atexits, t_locks, 0};
        if (!r.clean()) {
          EXPECT(r.clean());
          break;
        }
        if (got) EXPECT(v == next++);
      }
    });
    prod.join();
    cons.join();
    std::printf("index queue over %s (%s): 20000 pushes and pops, none counted\n", ring, exact ? "exact" : "plain");
  }
}

// The wait-free ring where the build has its double-width
// compare-and-swap (CMake sets WTC_TEST_WCQ_FIRST_USE on x86-64, with
// -mcx16).
void index_queue() {
  index_queue_over<wtc::rt::scq_ring>("scq");
#if WTC_TEST_WCQ_FIRST_USE
  index_queue_over<wtc::rt::wcq_default>("wcq");
#endif
}

// Counts what f calls, on this thread; true when it called nothing counted.
template <class F>
bool uncounted(F&& f) {
  t_guards = t_allocs = t_frees = t_atexits = t_locks = 0;
  t_on = true;
  f();
  t_on = false;
  return probe_result{t_guards, t_allocs, t_frees, t_atexits, t_locks, 0}.clean();
}

// The hand-off the recycling rewrite makes: the producer's allocation is a
// take, the consumer's deallocation a give, and the queue between them is
// bounded with capacity C. The pool holds C + 2 blocks, the queue's and
// one in each thread's hand, built before either thread starts.
struct recycled {
  std::uint64_t seq;
  std::uint64_t words[7];
};

constexpr wtc::rt::recycle_kind kRecycleKinds[] = {wtc::rt::recycle_kind::malloc_, wtc::rt::recycle_kind::calloc_,
                                                   wtc::rt::recycle_kind::new_};

// n objects from a fresh producer thread to a fresh consumer thread.
// push(i) takes an object, fills it with i and pushes it; pop(seq) pops
// one, if there is one, reads its number into seq, writes over it and
// gives it back. Every call of either is counted, and none may count.
template <class Push, class Pop>
void handoff(const char* what, std::size_t pool, Push push, Pop pop) {
  constexpr std::uint64_t n = 20000;
  std::atomic<int> producer_dirty{0}, consumer_dirty{0};
  std::thread prod([&] {
    for (std::uint64_t i = 0; i < n; ++i)
      if (!uncounted([&] { push(i); })) producer_dirty.fetch_add(1, std::memory_order_relaxed);
  });
  std::thread cons([&] {
    std::uint64_t next = 0;
    while (next < n) {
      bool got = false;
      std::uint64_t seq = 0;
      if (!uncounted([&] { got = pop(seq); })) consumer_dirty.fetch_add(1, std::memory_order_relaxed);
      if (got) EXPECT(seq == next++);
    }
  });
  prod.join();
  cons.join();
  std::printf("%-40s %llu objects round a pool of %zu: %d producer and %d consumer calls counted\n", what,
              (unsigned long long)n, pool, producer_dirty.load(), consumer_dirty.load());
  EXPECT(producer_dirty.load() == 0);
  EXPECT(consumer_dirty.load() == 0);
}

// The pool alone, over the bounded ring.
void recycle() {
  for (wtc::rt::recycle_kind kind : kRecycleKinds) {
    wtc::rt::bounded_ring<recycled*> q(16, false, false, false);
    wtc::rt::recycle_ring pool(q.capacity() + 2, sizeof(recycled), kind);
    char what[64];
    std::snprintf(what, sizeof what, "recycle ring, kind %d", static_cast<int>(kind));
    handoff(
        what, pool.count(),
        [&](std::uint64_t i) {
          auto* o = static_cast<recycled*>(pool.take());
          o->seq = i;
          while (!q.try_push(o)) {
          }
        },
        [&](std::uint64_t& seq) {
          recycled* o = nullptr;
          if (!q.consume([&](recycled*&& e) noexcept { o = e; })) return false;
          seq = o->seq;
          o->words[0] = seq;  // the consumer's own use, before it gives it back
          pool.give(o);
          return true;
        });
  }
}

// Through the shim's bounded queue, as the rewrite calls it.
void recycle_bounded() {
  for (wtc::topology tag : {wtc::topology::spsc, wtc::topology::spsc_settled, wtc::topology::scq})
    for (wtc::rt::recycle_kind kind : kRecycleKinds) {
      wtc::bounded<recycled*> q(tag, 16, false, wtc::rt::wait_policy::spin);
      q.recycle_fill(sizeof(recycled), static_cast<int>(kind), 2);
      char what[64];
      std::snprintf(what, sizeof what, "wtc::bounded, tag %d, kind %d", static_cast<int>(tag), static_cast<int>(kind));
      handoff(
          what, q.capacity() + 2,
          [&](std::uint64_t i) {
            auto* o = static_cast<recycled*>(q.recycle_take(sizeof(recycled)));
            o->seq = i;
            while (!q.try_push(o)) {
            }
          },
          [&](std::uint64_t& seq) {
            recycled* o = nullptr;
            if (!q.try_pop(o)) return false;
            seq = o->seq;
            o->words[0] = seq;
            q.recycle_give(o);
            return true;
          });
    }
}

#if WTC_TEST_WCQ_FIRST_USE
using wcq_queue = wtc::rt::index_queue<std::uint64_t, wtc::rt::no_ring_hooks, wtc::rt::wcq_default>;

void wcq_first() {
  wcq_queue q(8, true, 4);
  std::uint64_t v = 0;
  fresh("wcq push, the process's first hazard user", [&] { EXPECT(q.try_push(std::uint64_t{1})); });
  fresh("wcq push, first in another fresh thread", [&] { EXPECT(q.try_push(std::uint64_t{2})); });
  fresh("wcq pop, first in a fresh thread", [&] { EXPECT(q.try_pop(v) && v == 1); });
}

// A thread whose key cannot be set (its record untied) uses a wcq queue
// and exits so: it takes no thread slot, so two threads alive at once
// afterwards on a queue built for two find theirs.
void untied() {
  pthread_key_t k;
  for (int i = 0; i < 40; ++i) EXPECT(pthread_key_create(&k, nullptr) == 0);
  wcq_queue q(16, true, 2);
  std::thread([&] {
    t_fail_calloc = true;
    EXPECT(q.try_push(std::uint64_t{7}));
    std::uint64_t v = 0;
    EXPECT(q.try_pop(v) && v == 7);
    t_fail_calloc = false;
  }).join();
  const std::uint64_t untied_ops = q.free_ring().fallbacks() + q.queued_ring().fallbacks();
  EXPECT(wtc::rt::hazard::unhooked() >= 1);
  EXPECT(untied_ops > 0);  // its operations fell back, counted
  std::atomic<int> ready{0};
  auto work = [&] {
    ready.fetch_add(1);
    while (ready.load() < 2) std::this_thread::yield();
    for (std::uint64_t i = 0; i < 1000; ++i) {
      EXPECT(q.try_push(i));
      std::uint64_t v;
      EXPECT(q.try_pop(v));
    }
    ready.fetch_add(1);
    while (ready.load() < 4) std::this_thread::yield();
  };
  std::thread a(work), b(work);
  a.join();
  b.join();
  const std::uint64_t after = q.free_ring().fallbacks() + q.queued_ring().fallbacks();
  std::printf("untied: the untied thread's operations fell back (%llu); two threads after it: %llu more\n",
              (unsigned long long)untied_ops, (unsigned long long)(after - untied_ops));
  EXPECT(after == untied_ops);
}
#endif

void make_keys() {
  pthread_key_t k;
  for (int i = 0; i < 40; ++i) EXPECT(pthread_key_create(&k, nullptr) == 0);
}

// The single-consumer queue, whose pushes past its second cell allocate
// nothing until a segment fills; the consumer is the main thread.
using mpsc_queue = wtc::rt::segment_queue<std::uint64_t, false>;

void keys40() {
  make_keys();
  mpsc_queue q;
  q.push(std::uint64_t{0});
  q.push(std::uint64_t{1});  // the push that links the next segment
  EXPECT(wtc::rt::hazard::key_allocates());
  for (int k = 0; k < 2; ++k)
    std::thread([&] {
      const probe_result a = probe("mpsc push, first in a fresh thread, key past 32", [&] { q.push(std::uint64_t{2}); });
      EXPECT(a.allocs == 1 && a.guards == 0 && a.atexits == 0 && a.locks == 0 && a.frees == 0);
      EXPECT(probe("mpsc push, second in that thread", [&] { q.push(std::uint64_t{3}); }).clean());
    }).join();
  EXPECT(wtc::rt::hazard::unhooked() == 0);
}

void enomem() {
  make_keys();
  mpsc_queue q;
  q.push(std::uint64_t{0});
  q.push(std::uint64_t{1});
  std::thread([&] {
    t_fail_calloc = true;
    q.push(std::uint64_t{2});
    t_fail_calloc = false;
    const std::uint64_t failed = wtc::rt::hazard::unhooked();
    EXPECT(failed == 1);
    q.push(std::uint64_t{3});  // sets the key this time
    EXPECT(wtc::rt::hazard::unhooked() == failed);
  }).join();
  const unsigned made = wtc::rt::hazard::records_made();
  std::thread([&] { q.push(std::uint64_t{4}); }).join();
  std::uint64_t v = 0, n = 0;
  while (q.try_pop(v)) EXPECT(v == n++);
  EXPECT(n == 5);
  std::printf("enomem: a failed key counted (%llu), the record given back at exit: records %u, then %u\n",
              (unsigned long long)wtc::rt::hazard::unhooked(), made, wtc::rt::hazard::records_made());
  EXPECT(wtc::rt::hazard::records_made() == made);
}
}  // namespace

int main(int argc, char** argv) {
  const char* mode = argc > 1 ? argv[1] : "tick_rate";
  if (!std::strcmp(mode, "tick_rate")) tick_rate();
  else if (!std::strcmp(mode, "first_ops")) first_ops();
  else if (!std::strcmp(mode, "retire")) retire();
  else if (!std::strcmp(mode, "index_queue")) index_queue();
  else if (!std::strcmp(mode, "recycle")) recycle();
  else if (!std::strcmp(mode, "recycle_bounded")) recycle_bounded();
#if WTC_TEST_WCQ_FIRST_USE
  else if (!std::strcmp(mode, "wcq_first")) wcq_first();
  else if (!std::strcmp(mode, "untied")) untied();
#endif
  else if (!std::strcmp(mode, "keys40")) keys40();
  else if (!std::strcmp(mode, "enomem")) enomem();
  else {
    std::fprintf(stderr, "first_use_test: unknown mode %s\n", mode);
    return 2;
  }
  if (failures) {
    std::fprintf(stderr, "first_use_test %s: %d failure(s)\n", mode, failures);
    return 1;
  }
  std::printf("first_use_test %s: ok\n", mode);
  return 0;
}
