// A queue that lends is destroyed while another thread reads the element it
// popped last (readers.hpp): the block stays for that thread and is freed
// when it ends; where there is nobody to wait for it is freed at once; what is
// kept is bounded, and past that a new queue does not lend. The mode exit
// ends the program while a detached thread reads.
//
// Every other thread here says that it has popped by a flag and then waits to
// be told to go on, so each order is the one meant and none is a matter of
// time. AddressSanitizer sees a block freed too early or lost,
// ThreadSanitizer an order that is missing.

#include "../../shim/queue.hpp"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <pthread.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

namespace readers = wtc::rt::readers;

struct item {
  long v[16];
};
using queue = wtc::queue<item>;
constexpr auto kLends = wtc::topology::spsc_inline;

int failures = 0;
#define EXPECT(cond)                                                                    \
  do {                                                                                  \
    if (!(cond)) {                                                                      \
      std::fprintf(stderr, "%s:%d: EXPECT(%s) failed\n", __FILE__, __LINE__, #cond);    \
      ++failures;                                                                       \
    }                                                                                   \
  } while (0)

// What one queue without a turnover leaves: a block of the default size.
std::size_t one() {
  static const std::size_t n = [] {
    std::atomic<int> at{0};
    auto* q = new queue(kLends);
    q->push(item{});
    std::thread t([&] {
      auto e = q->try_pop();
      at = 1;
      while (at != 2) std::this_thread::yield();
    });
    while (at != 1) std::this_thread::yield();
    delete q;
    const std::size_t kept = readers::bytes();
    at = 2;
    t.join();
    return kept;
  }();
  return n;
}

item number(long n) {
  item i;
  for (long& v : i.v) v = n;
  return i;
}
bool is(const item& i, long n) {
  for (long v : i.v)
    if (v != n) return false;
  return true;
}
void until(const std::atomic<int>& word, int n) {
  while (word.load() != n) std::this_thread::yield();
}

// Pops what is in q, says so, and reads it once more when it may.
void read(queue* q, long n, std::atomic<int>& word) {
  auto e = q->try_pop();
  EXPECT(e && is(*e, n));
  word = 1;
  until(word, 2);
  EXPECT(is(*e, n));
}

enum class End { kReturns, kExits, kCancelled };

void freed_when_the_reader_ends(End end) {
  std::atomic<int> word{0};
  auto q = std::make_unique<queue>(kLends);
  q->push(number(7));
  std::thread t([&] {
    if (end == End::kCancelled) pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, nullptr);
    read(q.get(), 7, word);
    if (end == End::kExits) pthread_exit(nullptr);
    if (end == End::kCancelled) {
      pthread_setcancelstate(PTHREAD_CANCEL_ENABLE, nullptr);
      for (;;) sleep(1);
    }
  });
  until(word, 1);
  q.reset();
  EXPECT(readers::bytes() == one());
  if (end == End::kCancelled) pthread_cancel(t.native_handle());
  word = 2;
  t.join();
  EXPECT(readers::bytes() == 0);
}

void freed_at_once() {
  // The reader has ended.
  auto q = std::make_unique<queue>(kLends);
  q->push(number(1));
  std::thread([&] { EXPECT(is(*q->try_pop(), 1)); }).join();
  q.reset();
  EXPECT(readers::bytes() == 0);
  // It is the one that destroys.
  q = std::make_unique<queue>(kLends);
  q->push(number(2));
  EXPECT(is(*q->try_pop(), 2));
  q.reset();
  EXPECT(readers::bytes() == 0);
  // It has found the queue empty since, or has moved its last element out.
  for (const bool moves : {false, true}) {
    q = std::make_unique<queue>(kLends);
    q->push(number(3));
    if (moves) q->push(number(4));
    std::atomic<int> word{0};
    std::thread t([&] {
      EXPECT(is(*q->try_pop(), 3));
      item i;
      EXPECT(q->try_pop(i) == moves);
      word = 1;
      until(word, 2);
    });
    until(word, 1);
    q.reset();
    EXPECT(readers::bytes() == 0);
    word = 2;
    t.join();
  }
  // It has ended, and another thread has its place.
  q = std::make_unique<queue>(kLends);
  q->push(number(5));
  std::thread([&] { EXPECT(is(*q->try_pop(), 5)); }).join();
  std::vector<std::thread> others;
  std::atomic<int> word{0}, there{0};
  for (unsigned i = 0; i < readers::kReaders / 2; ++i)
    others.emplace_back([&] {
      queue own(kLends);
      own.push(number(6));
      EXPECT(is(*own.try_pop(), 6));
      ++there;
      until(word, 1);
    });
  until(there, readers::kReaders / 2);
  q.reset();
  EXPECT(readers::bytes() == 0);
  word = 1;
  for (auto& t : others) t.join();
}

// One thread reads the last element of queue after queue, each destroyed while
// it does. It never ends, so what is kept grows, up to the bound.
void bounded() {
  std::atomic<queue*> next{nullptr};
  std::atomic<int> word{0};
  constexpr int kQueues = 300;
  std::thread t([&] {
    for (int i = 0; i < kQueues; ++i) {
      queue* q;
      while (!(q = next.exchange(nullptr))) std::this_thread::yield();
      read(q, i, word);
      word = 3;
    }
    until(word, 4);
  });
  int lent = 0;
  for (int i = 0; i < kQueues; ++i) {
    auto* q = new queue(kLends);
    lent += q->tag() == kLends;
    EXPECT(q->tag() == kLends || q->tag() == wtc::topology::spsc);
    q->push(number(i));
    next = q;
    until(word, 1);
    delete q;
    word = 2;
    until(word, 3);
  }
  EXPECT(lent == static_cast<int>((readers::kMost + one() - 1) / one()));
  EXPECT(readers::bytes() == lent * one());
  word = 4;
  t.join();
  EXPECT(readers::bytes() == 0);
  EXPECT(queue(kLends).tag() == kLends);
}

// One reader after another, on a thread each. With WTC_CHECK a ring has one
// for good.
void one_after_another() {
#ifndef WTC_CHECK
  auto q = std::make_unique<queue>(kLends);
  q->push(number(1));
  q->push(number(2));
  std::thread([&] { EXPECT(is(*q->try_pop(), 1)); }).join();
  std::atomic<int> word{0};
  std::thread t([&] { read(q.get(), 2, word); });
  until(word, 1);
  q.reset();
  EXPECT(readers::bytes() == one());
  word = 2;
  t.join();
  EXPECT(readers::bytes() == 0);
#endif
}

// The element that a destructor pops as its thread ends: a thread_local's runs
// before the thread's keys are destroyed, a key's perhaps after.
std::atomic<int> late{0};
queue* left = nullptr;
struct Last {
  bool armed = false;
  ~Last() {
    if (armed) read(left, 9, late);
  }
};
pthread_key_t key;
std::size_t popped_as_it_ends(bool byKey) {
  late = 0;
  left = new queue(kLends);
  left->push(number(9));
  std::thread t([&] {
    static thread_local Last last;
    {
      queue own(kLends);  // so that the thread has its place
      own.push(number(1));
      EXPECT(is(*own.try_pop(), 1));
    }
    if (byKey) pthread_setspecific(key, &late);
    else last.armed = true;
  });
  until(late, 1);
  delete left;
  EXPECT(readers::bytes() == one());
  late = 2;
  t.join();
  return readers::bytes();
}

// More threads at once than have a place: what one without keeps stays kept.
std::size_t more_than_places() {
  constexpr int kThreads = readers::kReaders + 20;
  const std::size_t before = readers::bytes();
  std::vector<std::unique_ptr<queue>> qs;
  std::vector<std::thread> ts;
  std::atomic<int> popped{0}, go{0};
  for (int i = 0; i < kThreads; ++i) {
    qs.push_back(std::make_unique<queue>(kLends));
    qs.back()->push(number(i));
    ts.emplace_back([&, i, q = qs.back().get()] {
      auto e = q->try_pop();
      ++popped;
      until(go, 1);
      EXPECT(is(*e, i));
    });
  }
  until(popped, kThreads);
  qs.clear();
  EXPECT(readers::bytes() == before + kThreads * one());
  go = 1;
  for (auto& t : ts) t.join();
  return readers::bytes() - before;
}

// In a fork's child the reader is not there; its block may stay.
void in_a_child() {
#if !defined(__SANITIZE_THREAD__)
  std::atomic<int> word{0};
  auto q = std::make_unique<queue>(kLends);
  q->push(number(3));
  std::thread t([&] { read(q.get(), 3, word); });
  until(word, 1);
  const pid_t child = fork();
  if (child == 0) {
    q.reset();
    queue own(kLends);
    own.push(number(4));
    const bool right = is(*own.try_pop(), 4) && readers::bytes() <= one();
    _exit(right ? 0 : 1);
  }
  int status = 0;
  EXPECT(waitpid(child, &status, 0) == child && status == 0);
  word = 2;
  t.join();
  q.reset();
  EXPECT(readers::bytes() == 0);
#endif
}

// Nobody waits for anybody but for the flag: the reader ends about when the
// queue is destroyed.
void races() {
  for (int round = 0; round < 2000; ++round) {
    auto* q = new queue(kLends);
    std::atomic<int> word{0};
    std::thread t([&word, q, round] {
      for (int n = 0;;)
        if (auto e = q->try_pop(); e && ++n == 3) {
          word.store(1, std::memory_order_release);
          EXPECT(is(*e, round + 2));
          return;
        }
    });
    for (int i = 0; i < 3; ++i) q->push(number(round + i));
    while (!word.load(std::memory_order_acquire)) std::this_thread::yield();
    delete q;
    t.join();
    EXPECT(readers::bytes() == 0);
  }
}

// Destroyed by exit() while a thread nobody joins reads its element.
std::atomic<int> at_exit{0};
struct Checks {
  bool armed = false;
  ~Checks() {
    if (!armed) return;
    EXPECT(readers::bytes() > 0);
    at_exit = 2;
    until(at_exit, 3);
    if (failures) _exit(1);
  }
} checks;  // destroyed after the queue

}  // namespace

int main(int argc, char** argv) {
  if (argc > 1 && !std::strcmp(argv[1], "exit")) {
    static struct Queue {
      queue q{kLends};
    } s;
    checks.armed = true;
    s.q.push(number(5));
    std::thread([] {
      read(&s.q, 5, at_exit);
      at_exit = 3;
      for (;;) pause();
    }).detach();
    until(at_exit, 1);
    std::exit(0);
  }
  one();
  freed_when_the_reader_ends(End::kReturns);
  freed_when_the_reader_ends(End::kExits);
  freed_when_the_reader_ends(End::kCancelled);
  freed_at_once();
  bounded();
  one_after_another();
  in_a_child();
  races();
  EXPECT(popped_as_it_ends(false) == 0);
  // After this readers::hooked's key, so destroyed after it.
  EXPECT(pthread_key_create(&key, [](void*) { read(left, 9, late); }) == 0);
  EXPECT(popped_as_it_ends(true) == one());
  // These have no place that ends, so what they read stays; it is not lost.
  EXPECT(more_than_places() >= 20 * one());
  std::printf("readers_test: %d failures\n", failures);
  return failures ? 1 : 0;
}
