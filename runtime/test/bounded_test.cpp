// Tests of the bounded queue (runtime/bounded_ring.hpp) through the shim's
// wtc::bounded (shim/bounded.hpp), on every topology and wait policy.
//
//   bounded_test model [N]     random operations, one thread, against a
//                              sequential bounded queue: every answer and
//                              every size
//   bounded_test exact         a pop held between taking its ticket and
//                              moving its element out: pushes still see
//                              the room its ticket made, and a size that
//                              counts the element as gone
//   (Every mode runs on each topology, on the settled rings and on the
//   rings of indices that the scq and wcq tags choose; wcq is the wait-free
//   ring where the build has a one-instruction CAS2, scq's lock-free ring
//   otherwise.)
//   bounded_test sides         who waits for whom, on each tag, with a
//                              push held inside its element's move
//                              constructor and with a pop held inside its
//                              move-assignment: on the ring every pop
//                              waits for the push of its ticket and every
//                              push for the previous lap's pop; on a
//                              settled ring, with one producer no pop waits
//                              for a push, with one consumer no push waits
//                              for a pop, and the bound stays exact (a pop
//                              takes effect at its end with one consumer),
//                              while the many side's wait is still there
//   bounded_test stress [N]    producers that wait while the queue is full,
//                              consumers that wait while it is empty, at
//                              capacities 1 to 3, with random pauses
//   bounded_test pingfull [N]  one producer kept against a full queue of
//                              one, a consumer taking one element at a time
//                              after a random delay: the lost wake-up of
//                              the "not full" side
//   bounded_test close         close() with producers asleep on a full
//                              queue and consumers asleep on an empty one
//   bounded_test discard [N]   try_push from many producers: what was
//                              refused is what never arrives
//   bounded_test overrun [N]   push_overrun from many producers against a
//                              consumer: pushes = pops + overruns + left
//   bounded_test twoproducers  two producers on a queue built for one, which
//                              the contract check must catch
//   bounded_push_steps split   (built with WTC_TEST_PUSH_STEPS) a push held
//                              between reading tail and reading head while
//                              another producer pushes three and a consumer
//                              pops them: the queue is empty throughout, and
//                              the push must not be refused as full
//   bounded_push_steps stale   (built with WTC_TEST_POP_STEPS) a pop held
//                              after reading tail, before it stores it for
//                              the other consumers, while they and the
//                              producers move the counters by 2^31, and one
//                              held on an element it saw while they move
//                              them by 2^32: neither the held pop nor a
//                              later one may take a ticket no push has
//
// Every element must arrive at most once (exactly once where nothing is
// dropped), in increasing order per producer for each consumer, and no
// size read may exceed the capacity. A lost wake-up leaves a thread asleep
// with the condition it waits for already true; the modes that can see one
// wait with a deadline and, past it, say "lost wake-up" and exit. Where
// many elements are waited for, the deadline is for the next one to move
// (stalled), so that a slow machine is not taken for a lost wake-up. With
// WTC_TEST_DROP_WAKEUPS the waiters never wake a sleeper on a publish, and
// pingfull must report the lost wake-up: the test that proves it can fail.

#include "../../shim/bounded.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#if defined(__SANITIZE_THREAD__)
#define WTC_TEST_SLOW 1
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define WTC_TEST_SLOW 1
#endif
#endif

namespace {

using clk = std::chrono::steady_clock;
using wtc::topology;
using wtc::rt::wait_policy;

#ifdef WTC_TEST_SLOW
constexpr auto kDeadline = std::chrono::seconds(60);
#else
constexpr auto kDeadline = std::chrono::seconds(20);
#endif

std::atomic<int> g_failures{0};
#define EXPECT(c)                                                            \
  do {                                                                       \
    if (!(c)) {                                                              \
      std::fprintf(stderr, "%s:%d: expected %s\n", __FILE__, __LINE__, #c); \
      ++g_failures;                                                          \
    }                                                                        \
  } while (0)

const char* name(topology t) {
  switch (t) {
  case topology::spsc: return "spsc";
  case topology::spsc_inline: return "spsc_inline";
  case topology::mpsc: return "mpsc";
  case topology::spmc: return "spmc";
  case topology::scq: return "scq";
  case topology::wcq: return "wcq";
  case topology::spsc_settled: return "spsc_settled";
  case topology::mpsc_settled: return "mpsc_settled";
  case topology::spmc_settled: return "spmc_settled";
  default: return "generic";
  }
}
const char* name(wait_policy p) {
  switch (p) {
  case wait_policy::spin: return "spin";
  case wait_policy::park: return "park";
  default: return "spin_then_park";
  }
}

// The rings of indices (scq, wcq) take any number on both sides, and no
// operation of theirs waits for another thread.
bool indexed(topology t) { return t == topology::scq || t == topology::wcq; }
// The settled rings: a single side publishes after its cell's step.
bool settled(topology t) {
  return t == topology::spsc_settled || t == topology::mpsc_settled || t == topology::spmc_settled;
}
bool manyP(topology t) {
  return t == topology::mpsc || t == topology::generic || t == topology::mpsc_settled || indexed(t);
}
bool manyC(topology t) {
  return t == topology::spmc || t == topology::generic || t == topology::spmc_settled || indexed(t);
}

constexpr topology kTags[] = {topology::spsc,         topology::mpsc,         topology::spmc,
                              topology::generic,      topology::spsc_settled, topology::mpsc_settled,
                              topology::spmc_settled, topology::scq,          topology::wcq};
constexpr wait_policy kPolicies[] = {wait_policy::spin, wait_policy::park, wait_policy::spin_then_park};

// An element: the producer and its sequence number, and a payload that is
// not trivially movable, so that a move that went wrong shows.
struct item {
  std::uint32_t producer = 0;
  std::uint64_t seq = 0;
  std::string pad;
  item() = default;
  item(std::uint32_t p, std::uint64_t s) : producer(p), seq(s), pad(24, char('a' + s % 26)) {}
  item(item&&) noexcept = default;
  item& operator=(item&&) noexcept = default;
  bool intact() const { return pad.size() == 24 && pad[0] == char('a' + seq % 26); }
};

void lost_wakeup(const char* what) {
  std::fprintf(stderr, "lost wake-up: %s\n", what);
  std::fflush(stderr);
  std::_Exit(3);
}

// Whether nothing has moved for kDeadline: called again and again with a
// count that grows while the threads run.
class stalled {
public:
  bool operator()(std::uint64_t moved) {
    const auto now = clk::now();
    if (moved != last_) {
      last_ = moved;
      until_ = now + kDeadline;
    }
    return now > until_;
  }

private:
  std::uint64_t last_ = 0;
  clk::time_point until_ = clk::now() + kDeadline;
};

// ---------------------------------------------------------------------------
// model: one thread, random operations, against std::deque with the
// original ring's rules.

void model(long n) {
  std::mt19937_64 rng(42);
  for (bool overrun : {false, true})
    for (topology tag : kTags)
      for (std::size_t cap = 0; cap <= 6; ++cap) {
        wtc::bounded<item> q(tag, cap, overrun, wait_policy::spin);
        std::deque<std::uint64_t> m;
        std::size_t overruns = 0;
        std::uint64_t next = 0;
        for (long i = 0; i < n; ++i) {
          const unsigned op = rng() % (overrun ? 5 : 4);
          if (op == 0) {
            const bool ok = q.try_push(item(0, next));
            EXPECT(ok == (m.size() < cap));
            if (ok) m.push_back(next);
            ++next;
          } else if (op == 1 && m.size() < cap) {
            EXPECT(q.push_wait(item(0, next)));
            m.push_back(next++);
          } else if (op == 4) {
            const bool dropped = q.push_overrun(item(0, next));
            const bool full = m.size() >= cap;
            EXPECT(dropped == full);
            if (cap == 0) {
              ++overruns;
            } else {
              if (full) {
                m.pop_front();
                ++overruns;
              }
              m.push_back(next);
            }
            ++next;
          } else {
            item out;
            const bool ok = q.try_pop(out);
            EXPECT(ok == !m.empty());
            if (ok) {
              EXPECT(out.seq == m.front());
              EXPECT(out.intact());
              m.pop_front();
            }
          }
          EXPECT(q.size() == m.size());
          EXPECT(q.overrun_counter() == overruns);
        }
      }
  std::printf("model: %s\n", g_failures ? "FAILED" : "ok");
}

// ---------------------------------------------------------------------------
// exact: an element whose move-assignment holds the consumer between its
// ticket and the cell.

struct gate {
  std::atomic<bool> at{false}, go{false};
  void stop_here() {
    at.store(true);
    while (!go.load()) std::this_thread::yield();
  }
  void wait_arrival() const {
    while (!at.load()) std::this_thread::yield();
  }
  void release() { go.store(true); }
};

gate g_hold;
std::atomic<int> g_hold_id{-1};

struct held {
  int id = 0;
  held() = default;
  explicit held(int i) : id(i) {}
  held(held&& o) noexcept : id(o.id) {}
  held& operator=(held&& o) noexcept {
    if (o.id == g_hold_id.load()) g_hold.stop_here();
    id = o.id;
    return *this;
  }
};

void exact() {
  for (bool overrun : {false, true}) {
    // Two consumers: the general topology. Capacity 2, so the ring is two
    // cells and the push of ticket 2 needs the cell the held pop still
    // reads.
    wtc::bounded<held> q(topology::generic, 2, overrun, wait_policy::spin);
    g_hold.at = false;
    g_hold.go = false;
    g_hold_id = 1;
    EXPECT(q.try_push(held(1)));
    EXPECT(q.try_push(held(2)));
    EXPECT(!q.try_push(held(3)));  // full
    std::thread c1([&] {
      held out;
      EXPECT(q.try_pop(out) && out.id == 1);
    });
    g_hold.wait_arrival();  // c1 has ticket 0 and is moving element 1 out
    // The held pop has taken effect: one element left, room for one.
    EXPECT(q.size() == 1);
    held out;
    EXPECT(q.try_pop(out) && out.id == 2);
    EXPECT(q.size() == 0);
    // Room for two, although the cell of ticket 0 is still being read: a
    // queue that decided fullness by its cells would refuse the first of
    // these. The first push takes ticket 2, whose cell is the held one, and
    // waits in it; the second takes ticket 3 and returns at once.
    std::atomic<bool> first_done{false};
    std::atomic<bool> first_ok{false};
    std::thread p1([&] {
      first_ok = q.try_push(held(3));
      first_done = true;
    });
    while (q.size() != 1) std::this_thread::yield();  // p1 has its ticket
    EXPECT(q.try_push(held(4)));
    EXPECT(q.size() == 2);
    EXPECT(!q.try_push(held(5)));  // and now it is full
    EXPECT(!first_done.load());    // p1 waits for the cell, not for room
    g_hold.release();
    c1.join();
    p1.join();
    EXPECT(first_ok.load());
    EXPECT(q.try_pop(out) && out.id == 3);
    EXPECT(q.try_pop(out) && out.id == 4);
    EXPECT(!q.try_pop(out));
    g_hold_id = -1;
  }
  std::printf("exact: %s\n", g_failures ? "FAILED" : "ok");
}

// ---------------------------------------------------------------------------
// sides: an element whose move constructor (the push's fill) or move-
// assignment (the pop's taker) holds the thread until released.

gate g_side_hold;
std::atomic<int> g_ctor_id{-1}, g_assign_id{-1};

struct side_held {
  int id = 0;
  side_held() = default;
  explicit side_held(int i) : id(i) {}
  side_held(side_held&& o) noexcept : id(o.id) {
    if (o.id == g_ctor_id.load()) g_side_hold.stop_here();
  }
  side_held& operator=(side_held&& o) noexcept {
    if (o.id == g_assign_id.load()) g_side_hold.stop_here();
    id = o.id;
    return *this;
  }
};

void reset_side_hold() {
  g_side_hold.at = false;
  g_side_hold.go = false;
  g_ctor_id = -1;
  g_assign_id = -1;
}

// One thread per side, as the single-side topologies require (WTC_CHECK
// aborts on a second producer or consumer): each side is an actor that
// runs the calls posted to it, in order.
struct actor {
  std::mutex m;
  std::condition_variable cv;
  std::deque<std::function<void()>> work;
  bool stop = false;
  std::thread t{[this] { run(); }};
  void run() {
    for (;;) {
      std::function<void()> f;
      {
        std::unique_lock<std::mutex> l(m);
        cv.wait(l, [&] { return stop || !work.empty(); });
        if (work.empty()) return;
        f = std::move(work.front());
        work.pop_front();
      }
      f();
    }
  }
  // Posts f; the flag says when it has returned.
  std::shared_ptr<std::atomic<bool>> post(std::function<void()> f) {
    auto done = std::make_shared<std::atomic<bool>>(false);
    {
      std::lock_guard<std::mutex> l(m);
      work.push_back([f = std::move(f), done] {
        f();
        done->store(true);
      });
    }
    cv.notify_one();
    return done;
  }
  void call(std::function<void()> f) {
    auto done = post(std::move(f));
    while (!done->load()) std::this_thread::yield();
  }
  ~actor() {
    {
      std::lock_guard<std::mutex> l(m);
      stop = true;
    }
    cv.notify_one();
    t.join();
  }
};

// Whether a call posted to a side has returned while the held thread is
// still held: true if it returned within a generous while, false if it is
// still inside then, waiting for the held thread.
bool returns_while_held(actor& side, std::function<void()> f) {
  auto done = side.post(std::move(f));
  const auto until = clk::now() + std::chrono::milliseconds(200);
  while (!done->load() && clk::now() < until) std::this_thread::yield();
  return done->load();
}

void sides() {
  for (topology tag : kTags) {
    // A push held while it constructs its element; a pop meanwhile. On a
    // settled ring with one producer the ticket is not published yet and
    // the pop answers empty at once; otherwise the push has taken the
    // ticket and the pop of it waits for the fill.
    {
      reset_side_hold();
      wtc::bounded<side_held> q(tag, 4, false, wait_policy::spin);
      actor prod, cons;
      g_ctor_id = 1;
      prod.post([&] { EXPECT(q.try_push(side_held(1))); });
      g_side_hold.wait_arrival();
      std::atomic<int> got{-1};
      const bool at_once = returns_while_held(cons, [&q, &got] {
        side_held out;
        got = q.try_pop(out) ? out.id : 0;
      });
      EXPECT(at_once == ((settled(tag) && !manyP(tag)) || indexed(tag)));
      if (at_once) EXPECT(got.load() == 0);  // empty: the held push has not taken effect
      g_side_hold.release();
      prod.call([] {});
      cons.call([&] {
        if (!at_once) EXPECT(got.load() == 1);  // it waited for the held push's element
        side_held out;
        if (at_once) EXPECT(q.try_pop(out) && out.id == 1);
        EXPECT(!q.try_pop(out));
      });
      std::printf("sides %s: pop during a push's fill %s\n", name(tag), at_once ? "answers at once" : "waits");
    }
    // A full queue at capacity R = 4, a pop held while it moves its
    // element out, and a push meanwhile. On a settled ring with one
    // consumer the pop has not taken effect: the push answers full at
    // once, the size counts the element, and once the pop returns there is
    // room. Otherwise the pop took effect at its ticket: the push is
    // admitted, takes the ticket whose cell the pop still reads, and waits
    // for it.
    {
      reset_side_hold();
      wtc::bounded<side_held> q(tag, 4, false, wait_policy::spin);
      actor prod, cons;
      prod.call([&] {
        for (int i = 1; i <= 4; ++i) EXPECT(q.try_push(side_held(i)));
      });
      g_assign_id = 1;
      cons.post([&] {
        side_held out;
        EXPECT(q.try_pop(out) && out.id == 1);
      });
      g_side_hold.wait_arrival();
      const bool one_settled_consumer = settled(tag) && !manyC(tag);
      if (one_settled_consumer) EXPECT(q.size() == 4);
      else EXPECT(q.size() == 3);
      // The rings of indices: the held pop has taken effect and given the
      // count back, a spare cell takes the push at once.
      std::atomic<int> ok{-1};
      if (indexed(tag)) {
        EXPECT(returns_while_held(prod, [&q, &ok] { ok = q.try_push(side_held(5)) ? 1 : 0; }));
        EXPECT(ok.load() == 1);
        EXPECT(q.size() == 4);
        g_side_hold.release();
        cons.call([] {});
        cons.call([&] {
          for (int i = 2; i <= 5; ++i) {
            side_held out;
            EXPECT(q.try_pop(out) && out.id == i);
          }
        });
        std::printf("sides %s: push while a pop moves out, at capacity, answers at once and is taken\n",
                    name(tag));
        continue;
      }
      const bool at_once = returns_while_held(prod, [&q, &ok] { ok = q.try_push(side_held(5)) ? 1 : 0; });
      EXPECT(at_once == one_settled_consumer);
      if (at_once) EXPECT(ok.load() == 0);  // full: the held pop has not taken effect
      g_side_hold.release();
      cons.call([] {});
      prod.call([&] {
        if (at_once) {
          EXPECT(q.size() == 3);
          EXPECT(q.try_push(side_held(5)));  // the room the finished pop made
        } else {
          EXPECT(ok.load() == 1);
        }
      });
      cons.call([&] {
        for (int i = 2; i <= 5; ++i) {
          side_held out;
          EXPECT(q.try_pop(out) && out.id == i);
        }
      });
      std::printf("sides %s: push while a pop moves out, at capacity R, %s\n", name(tag),
                  at_once ? "answers at once" : "waits");
    }
  }
  reset_side_hold();
  std::printf("sides: %s\n", g_failures ? "FAILED" : "ok");
}

// ---------------------------------------------------------------------------
// stress: waiting on both sides.

struct seen_check {
  // Per consumer, the last sequence number seen from each producer.
  std::vector<std::vector<std::int64_t>> last;
  std::vector<std::atomic<std::uint8_t>> got;
  seen_check(unsigned consumers, unsigned producers, std::size_t total)
      : last(consumers, std::vector<std::int64_t>(producers, -1)), got(total) {}
  void see(unsigned c, const item& e, std::uint64_t per) {
    EXPECT(e.intact());
    EXPECT(static_cast<std::int64_t>(e.seq) > last[c][e.producer]);
    last[c][e.producer] = static_cast<std::int64_t>(e.seq);
    const std::uint8_t before = got[e.producer * per + e.seq].fetch_add(1);
    EXPECT(before == 0);
  }
};

void wait_all(std::vector<std::thread>& ts, std::atomic<unsigned>& done, unsigned n, const char* what) {
  stalled still;
  while (done.load() < n) {
    if (still(done.load())) lost_wakeup(what);
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  for (auto& t : ts) t.join();
  ts.clear();
}

void stress(long n) {
  for (topology tag : kTags)
    for (wait_policy pol : kPolicies)
      for (std::size_t cap : {1, 2, 3}) {
        const unsigned P = manyP(tag) ? 3 : 1, C = manyC(tag) ? 3 : 1;
        const std::uint64_t per = static_cast<std::uint64_t>(n);
        wtc::bounded<item> q(tag, cap, false, pol);
        seen_check chk(C, P, P * per);
        std::atomic<unsigned> done{0};
        std::atomic<std::uint64_t> taken{0};
        std::vector<std::thread> ts;
        for (unsigned p = 0; p < P; ++p)
          ts.emplace_back([&, p] {
            std::mt19937 rng(p + 1);
            for (std::uint64_t i = 0; i < per; ++i) {
              EXPECT(q.push_wait(item(p, i)));
              if (rng() % 64 == 0) std::this_thread::sleep_for(std::chrono::microseconds(rng() % 50));
            }
            ++done;
          });
        for (unsigned c = 0; c < C; ++c)
          ts.emplace_back([&, c] {
            std::mt19937 rng(100 + c);
            item e;
            while (q.pop_wait(e)) {
              chk.see(c, e, per);
              EXPECT(q.size() <= cap);
              ++taken;
              if (rng() % 64 == 0) std::this_thread::sleep_for(std::chrono::microseconds(rng() % 50));
            }
            ++done;
          });
        // Every element taken, then close to let the consumers go.
        stalled still;
        while (taken.load() < P * per) {
          if (still(taken.load())) lost_wakeup("stress: an element waits with a consumer asleep, or a "
                                               "producer sleeps with room");
          std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        q.close();
        wait_all(ts, done, P + C, "stress: a consumer sleeps through close()");
        for (std::size_t i = 0; i < P * per; ++i) EXPECT(chk.got[i].load() == 1);
        if (g_failures) {
          std::printf("stress %s %s cap %zu: FAILED\n", name(tag), name(pol), cap);
          return;
        }
      }
  std::printf("stress: ok\n");
}

// ---------------------------------------------------------------------------
// pingfull: the producer's side of the lost wake-up. Capacity 1; the
// producer pushes as fast as it can and so is almost always against a full
// queue, asleep or about to be; the consumer takes one element, then
// pauses a random time, which lands its pop in every phase of the
// producer going to sleep.

void pingfull(long n) {
  for (topology tag : kTags)
    for (wait_policy pol : {wait_policy::park, wait_policy::spin_then_park}) {
      wtc::bounded<item> q(tag, 1, false, pol);
      std::atomic<std::uint64_t> pushed{0};
      std::thread prod([&] {
        for (long i = 0; i < n; ++i) {
          q.push_wait(item(0, static_cast<std::uint64_t>(i)));
          pushed.store(static_cast<std::uint64_t>(i) + 1);
        }
      });
      std::mt19937 rng(7);
      item e;
      for (long i = 0; i < n; ++i) {
        const auto until = clk::now() + kDeadline;
        while (!q.try_pop(e)) {
          if (clk::now() > until) lost_wakeup("pingfull: the queue is empty and its producer asleep");
          std::this_thread::yield();
        }
        EXPECT(e.seq == static_cast<std::uint64_t>(i));
        // The producer must get past the room this pop made: the element
        // after it arrives, or the producer is done.
        const auto until2 = clk::now() + kDeadline;
        while (pushed.load() < static_cast<std::uint64_t>(i) + 2 && pushed.load() < static_cast<std::uint64_t>(n)) {
          if (clk::now() > until2)
            lost_wakeup("pingfull: a pop made room and the producer slept on (lost wake-up: a publish "
                        "woke nobody)");
          std::this_thread::yield();
        }
        const unsigned d = rng() % 200;
        if (d < 100) {
          for (unsigned k = 0; k < d * 10; ++k) std::atomic_signal_fence(std::memory_order_seq_cst);
        } else {
          std::this_thread::sleep_for(std::chrono::microseconds(d - 100));
        }
      }
      prod.join();
    }
  std::printf("pingfull: %s\n", g_failures ? "FAILED" : "ok");
}

// ---------------------------------------------------------------------------
// close: sleepers on both sides.

void close_test() {
  for (topology tag : {topology::generic, topology::mpsc, topology::spmc})
    for (wait_policy pol : kPolicies) {
      // Producers asleep on a full queue. The test's own thread pushes
      // and pops too, so only where there may be several producers.
      if (manyP(tag)) {
        wtc::bounded<item> q(tag, 1, false, pol);
        EXPECT(q.try_push(item(0, 0)));
        const unsigned P = 4;
        std::atomic<unsigned> done{0}, refused{0};
        std::vector<std::thread> ts;
        for (unsigned p = 0; p < P; ++p)
          ts.emplace_back([&, p] {
            item v(p, 1);
            if (!q.push_wait(std::move(v))) {
              ++refused;
              EXPECT(v.intact());  // a refused push leaves its argument alone
            }
            ++done;
          });
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        EXPECT(done.load() == 0);
        q.close();
        wait_all(ts, done, P, "close: a producer sleeps through close()");
        EXPECT(refused.load() == P);
        item e;
        EXPECT(q.try_pop(e) && e.seq == 0);  // what was there stays
        EXPECT(q.try_push(item(0, 2)));      // and try_push is unchanged
      }
      // Consumers asleep on an empty queue.
      {
        wtc::bounded<item> q(tag, 4, false, pol);
        const unsigned C = manyC(tag) ? 4 : 1;
        std::atomic<unsigned> done{0}, got{0};
        std::vector<std::thread> ts;
        for (unsigned c = 0; c < C; ++c)
          ts.emplace_back([&] {
            item e;
            while (q.pop_wait(e)) ++got;
            ++done;
          });
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        EXPECT(q.push_wait(item(0, 0)));
        EXPECT(q.push_wait(item(0, 1)));
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        q.close();
        wait_all(ts, done, C, "close: a consumer sleeps through close()");
        EXPECT(got.load() == 2);
      }
    }
  // The timed pop gives up with the queue empty, and returns an element
  // pushed while it waits.
  {
    wtc::bounded<item> q(topology::spsc, 2, false, wait_policy::spin_then_park);
    item e;
    const auto t0 = clk::now();
    EXPECT(!q.pop_wait_for(e, std::chrono::milliseconds(20)));
    EXPECT(clk::now() - t0 >= std::chrono::milliseconds(20));
    std::thread p([&] {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
      q.push_wait(item(0, 5));
    });
    EXPECT(q.pop_wait_for(e, std::chrono::seconds(10)) && e.seq == 5);
    p.join();
  }
  std::printf("close: %s\n", g_failures ? "FAILED" : "ok");
}

// ---------------------------------------------------------------------------
// discard and overrun under contention.

void discard(long n) {
  for (topology tag : {topology::mpsc, topology::generic}) {
    const unsigned P = 4, C = manyC(tag) ? 2 : 1;
    const std::uint64_t per = static_cast<std::uint64_t>(n);
    wtc::bounded<item> q(tag, 8, false, wait_policy::spin_then_park);
    seen_check chk(C, P, P * per);
    std::atomic<std::uint64_t> accepted{0}, refused{0}, taken{0};
    std::atomic<unsigned> done{0};
    std::vector<std::thread> ts;
    for (unsigned p = 0; p < P; ++p)
      ts.emplace_back([&, p] {
        for (std::uint64_t i = 0; i < per; ++i) (q.try_push(item(p, i)) ? accepted : refused)++;
        ++done;
      });
    for (unsigned c = 0; c < C; ++c)
      ts.emplace_back([&, c] {
        item e;
        while (q.pop_wait(e)) {
          chk.see(c, e, per);
          EXPECT(q.size() <= 8);
          ++taken;
        }
        ++done;
      });
    while (done.load() < P) std::this_thread::yield();
    stalled still;
    while (taken.load() < accepted.load()) {
      if (still(taken.load())) lost_wakeup("discard: an accepted element waits with its consumer asleep");
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    q.close();
    wait_all(ts, done, P + C, "discard: a consumer sleeps through close()");
    EXPECT(accepted.load() + refused.load() == P * per);
    EXPECT(taken.load() == accepted.load());
  }
  std::printf("discard: %s\n", g_failures ? "FAILED" : "ok");
}

void overrun(long n) {
  for (std::size_t cap : {1, 3, 8}) {
    const unsigned P = 4;
    const std::uint64_t per = static_cast<std::uint64_t>(n);
    // The tag says many consumers: every overrunning producer is one.
    wtc::bounded<item> q(topology::generic, cap, true, wait_policy::spin_then_park);
    seen_check chk(1, P, P * per);
    std::atomic<std::uint64_t> taken{0};
    std::atomic<unsigned> done{0};
    std::vector<std::thread> ts;
    for (unsigned p = 0; p < P; ++p)
      ts.emplace_back([&, p] {
        for (std::uint64_t i = 0; i < per; ++i) {
          q.push_overrun(item(p, i));
          EXPECT(q.size() <= cap);
        }
        ++done;
      });
    std::thread cons([&] {
      item e;
      while (q.pop_wait(e)) {
        chk.see(0, e, per);
        EXPECT(q.size() <= cap);
        ++taken;
      }
    });
    for (auto& t : ts) t.join();
    q.close();
    cons.join();
    // Every push either arrived or was overrun, once.
    std::uint64_t arrived = 0;
    for (std::size_t i = 0; i < P * per; ++i) arrived += chk.got[i].load();
    EXPECT(arrived == taken.load());
    EXPECT(taken.load() + q.overrun_counter() == P * per);
    EXPECT(q.size() == 0);
  }
  std::printf("overrun: %s\n", g_failures ? "FAILED" : "ok");
}

// twoproducers: a queue built for one producer, pushed by two. Only the
// contract check (WTC_CHECK) catches it, and must.
void two_producers() {
  wtc::bounded<item> q(topology::spsc, 1024, false, wait_policy::spin);
  std::thread a([&] {
    for (int i = 0; i < 100; ++i) q.try_push(item(0, 0));
  });
  std::thread b([&] {
    for (int i = 0; i < 100; ++i) q.try_push(item(1, 0));
  });
  a.join();
  b.join();
}

#ifdef WTC_TEST_PUSH_STEPS
// split: the split layout (no overrun) with several producers. A push
// reads tail, is held here, and then reads head; meanwhile another
// producer pushes three elements and the consumer pops them, so head
// passes the tail the held push read. The queue never holds more than
// three of its four, and the held push must append its element.
thread_local bool t_hold = false;
std::atomic<bool> g_held{false}, g_release{false};

void split_push_steps() {
  for (topology tag : {topology::mpsc, topology::generic}) {
    g_held = false;
    g_release = false;
    wtc::bounded<item> q(tag, 4, false, wait_policy::spin);
    bool pushed = false;
    std::thread held([&] {
      t_hold = true;
      pushed = q.try_push(item(0, 42));
    });
    while (!g_held.load()) std::this_thread::yield();
    std::thread other([&] {
      for (int i = 0; i < 3; ++i) q.try_push(item(1, i));
    });
    other.join();
    item out;
    for (int i = 0; i < 3; ++i) EXPECT(q.try_pop(out));
    EXPECT(q.size() == 0);  // empty while the held push runs
    g_release = true;
    held.join();
    if (!pushed)
      std::fprintf(stderr, "split (%s): a push held while head passed the tail it read was refused as full "
                           "on an empty queue\n", name(tag));
    EXPECT(pushed);
    EXPECT(q.try_pop(out) && out.seq == 42);  // the held push's element arrives
  }
  std::printf("split: %s\n", g_failures ? "FAILED" : "ok");
}
#endif

#ifdef WTC_TEST_POP_STEPS
thread_local bool t_hold_pop = false;
std::atomic<bool> g_pop_held{false}, g_pop_release{false};

// Runs one pop on a thread of its own and says what it answered; a pop
// that took a ticket no push has waits for ever, and ends the test.
template <class Q>
bool pop_returns(Q& q, const char* what) {
  std::atomic<int> answer{-1};
  std::thread t([&] { answer = q.consume([](int&&) noexcept {}); });
  for (int k = 0; k < 500 && answer.load() < 0; ++k) std::this_thread::sleep_for(std::chrono::milliseconds(10));
  if (answer.load() < 0) {
    std::fprintf(stderr, "stale (%s): a pop of the empty queue waits for a push no one has begun; size %zu\n", what,
                 q.size());
    std::fflush(stderr);
    std::_Exit(1);
  }
  t.join();
  return answer.load() == 1;
}

void stale_tail() {
  for (const bool element : {false, true}) {
    const char* what = element ? "2^32" : "2^31";
    wtc::rt::bounded_ring<int> q(4, true, true, false);
    g_pop_held = false;
    g_pop_release = false;
    // Two thousand and one tickets on, so that no counter is near zero.
    for (int i = 0; i < 2001; ++i) EXPECT(q.try_push(i) && q.consume([](int&&) noexcept {}));
    if (element) EXPECT(q.try_push(7));
    std::atomic<int> got{-1};
    std::thread held([&] {
      t_hold_pop = true;
      got = q.consume([](int&&) noexcept {});
    });
    while (!g_pop_held.load()) std::this_thread::yield();
    // The held pop has read tail. In the first round the queue was empty,
    // and it is about to store that tail; in the second it will go on to
    // take the ticket at the head it read, which has come round if the
    // counters moved by a multiple of 2^32: one pop, three pairs and the
    // rest.
    if (element) {
      EXPECT(q.consume([](int&&) noexcept {}));
      for (int i = 0; i < 3; ++i) EXPECT(q.try_push(i) && q.consume([](int&&) noexcept {}));
      q.test_pass((std::uint64_t{1} << 32) - 4);
    } else {
      q.test_pass(std::uint64_t{1} << 31);
      EXPECT(q.try_push(1) && q.consume([](int&&) noexcept {}));
    }
    g_pop_release = true;
    for (int k = 0; k < 500 && got.load() < 0; ++k) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    if (got.load() < 0) {
      std::fprintf(stderr, "stale (%s): the held pop took a ticket no push has; size %zu\n", what, q.size());
      std::fflush(stderr);
      std::_Exit(1);
    }
    held.join();
    EXPECT(got.load() == 0);  // the queue is empty
    EXPECT(!pop_returns(q, what));
    EXPECT(q.size() == 0);
    EXPECT(q.try_push(9));
    EXPECT(pop_returns(q, what));
  }
  std::printf("stale: %s\n", g_failures ? "FAILED" : "ok");
}
#endif

}  // namespace

#ifdef WTC_TEST_PUSH_STEPS
extern "C" void wtc_test_push_step() {
  if (!t_hold) return;
  t_hold = false;
  g_held = true;
  while (!g_release.load()) std::this_thread::yield();
}
#endif

#ifdef WTC_TEST_POP_STEPS
extern "C" void wtc_test_pop_step() {
  if (!t_hold_pop) return;
  t_hold_pop = false;
  g_pop_held = true;
  while (!g_pop_release.load()) std::this_thread::yield();
}
#endif

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: bounded_test model|exact|sides|stress|pingfull|close|discard|overrun [N]\n");
    return 2;
  }
  const std::string mode = argv[1];
  const long n = argc > 2 ? std::atol(argv[2]) : 0;
  if (mode == "model") model(n ? n : 20000);
  else if (mode == "exact") exact();
  else if (mode == "sides") sides();
  else if (mode == "stress") stress(n ? n : 20000);
  else if (mode == "pingfull") pingfull(n ? n : 2000);
  else if (mode == "close") close_test();
  else if (mode == "discard") discard(n ? n : 100000);
  else if (mode == "overrun") overrun(n ? n : 100000);
  else if (mode == "twoproducers") two_producers();
#ifdef WTC_TEST_PUSH_STEPS
  else if (mode == "split") split_push_steps();
#endif
#ifdef WTC_TEST_POP_STEPS
  else if (mode == "stale") stale_tail();
#endif
  else {
    std::fprintf(stderr, "unknown mode %s\n", mode.c_str());
    return 2;
  }
  return g_failures ? 1 : 0;
}
