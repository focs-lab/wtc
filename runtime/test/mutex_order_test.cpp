// The order a lifted queue keeps with the rest of the program
// (runtime/mutex_order.hpp, docs/lifting.md "The order the mutex gave").
//
// Each case is two threads, each doing one thing and then looking at what
// the other did, on objects that were each under a mutex of its own or are
// relaxed atomics beside one. Under the mutexes one of the two always sees
// the other. A round in which neither does is counted, on every tag the
// compiler may give a lifted queue; there must be none.
//
//   mutex_order_test [rounds]          every case; exit 1 on such a round
//   mutex_order_test [rounds] expect   for the build without the barriers
//     (WTC_TEST_NO_MUTEX_ORDER): exit 0 only if every case marked `seen`
//     was caught on some tag, which shows that this test can fail. Of the
//     others, two pushes, two pops and the C queue are ordered on x86-64 by
//     a locked instruction the runtime has anyway.
#include "../shim/c_queue.h"
#include "../shim/lifted.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <queue>
#include <string>
#include <thread>

namespace {

using wtc::topology;
using container = std::queue<long>;

void pause() {
#if defined(__x86_64__)
    __builtin_ia32_pause();
#endif
}

struct alignas(128) word {
    std::atomic<int> v{0};
};

// A lifted unbounded queue. `waits`: its class has a pop that waits, so
// that a push looks for a sleeper.
struct unbounded {
    using L = wtc::lifted<container>;
    alignas(container) unsigned char at_[sizeof(container)];
    container* at() { return reinterpret_cast<container*>(at_); }
    unbounded(topology tag, bool waits) { L::construct(at(), tag, waits); }
    ~unbounded() { L::destroy(at()); }
    bool push(long v) { return L::push(at(), std::move(v)), true; }
    bool pop() {
        long v;
        return L::try_pop(at(), v);
    }
    bool pop_wait() {
        long v;
        return L::pop_wait(at(), v);
    }
};

struct bounded {
    using L = wtc::lifted_bounded<container>;
    alignas(container) unsigned char at_[sizeof(container)];
    container* at() { return reinterpret_cast<container*>(at_); }
    bounded(topology tag, std::size_t capacity, bool overrun) { L::construct(at(), tag, capacity, overrun); }
    ~bounded() { L::destroy(at()); }
    bool push(long v) { return L::try_push(at(), std::move(v)); }
    bool pop() {
        long v;
        return L::try_pop(at(), v);
    }
    std::size_t size() { return L::size(at()); }
};

struct c_queue {
    alignas(8) unsigned char at[64];
    c_queue(topology tag, long capacity) { wtc_c_queue_init(at, static_cast<int>(tag), capacity, 1, 0); }
    ~c_queue() { wtc_c_queue_destroy(at); }
    void push() { wtc_c_queue_push_wait(at, this); }
    void pop() {
        void* v;
        wtc_c_queue_pop_wait(at, &v);
    }
};

// Both threads leave together, as nearly as they can.
class meeting {
    alignas(128) std::atomic<unsigned> in_{0};
    alignas(128) std::atomic<unsigned> round_{0};

public:
    void meet() {
        const unsigned r = round_.load(std::memory_order_acquire);
        if (in_.fetch_add(1, std::memory_order_acq_rel) == 1) {
            in_.store(0, std::memory_order_relaxed);
            round_.store(r + 1, std::memory_order_release);
            return;
        }
        for (unsigned spin = 0; round_.load(std::memory_order_acquire) == r; ++spin)
            if (spin > 2000) std::this_thread::yield();
    }
};

// Stores to lines the other thread wrote last, made just before the case's
// own: they keep its stores waiting in the store buffer behind them, for as
// long as the lines take to come, and its loads do not wait. Without this
// the window is a few cycles wide and the bounded queues' cases are caught
// once in some millions of rounds. The threads start up to `late` pauses
// apart, which differs from round to round, since the two operations take
// unlike times to come to the step that matters.
class ballast {
    word lines_[12];

public:
    [[gnu::always_inline]] void put(int v, unsigned late) {
        for (unsigned i = 0; i < late; ++i) pause();
        for (word& w : lines_) w.v.store(v, std::memory_order_relaxed);
    }
};

long rounds = 200000;
bool expect_caught = false;
int failures = 0;
std::map<std::string, long> caught;  // by case, over the tags

// first and second return whether they saw the other. Each side then clears
// what its own answer left, on its own thread, which may be the only one
// allowed to push or to pop.
template <class First, class Second, class Clear, class ClearSecond>
void run(const char* name, const char* tag, bool seen, First&& first, Second&& second, Clear&& clear,
         ClearSecond&& clear_second) {
    meeting m;
    ballast heavy;
    bool a = false, b = false;
    long neither = 0;
    std::thread other([&] {
        for (long r = 0; r < rounds; ++r) {
            m.meet();
            heavy.put(1, r % 11);
            b = second();
            m.meet();
            clear_second(b);
        }
    });
    for (long r = 0; r < rounds; ++r) {
        m.meet();
        heavy.put(2, r % 13);
        a = first();
        m.meet();
        neither += !a && !b;
        clear(a);
    }
    other.join();
    if (seen) caught[name] += neither;
    if (neither == 0) return;
    failures += !expect_caught;
    std::printf("%s %s, %s: neither saw the other in %ld rounds of %ld\n", expect_caught ? "caught" : "FAIL", name, tag,
                neither, rounds);
}

struct tag_case {
    topology tag;
    const char* name;
    bool many_pushes, many_pops;
};
constexpr tag_case kUnbounded[] = {
    {topology::spsc, "spsc", false, false},      {topology::spsc_inline, "spsc_inline", false, false},
    {topology::mpsc, "mpsc", true, false},       {topology::spmc, "spmc", false, true},
    {topology::generic, "generic", true, true},  {topology::jiffy, "jiffy", true, false},
};
constexpr tag_case kBounded[] = {
    {topology::spsc, "spsc", false, false},
    {topology::mpsc, "mpsc", true, false},
    {topology::spmc, "spmc", false, true},
    {topology::generic, "generic", true, true},
    {topology::spsc_settled, "spsc_settled", false, false},
    {topology::mpsc_settled, "mpsc_settled", true, false},
    {topology::spmc_settled, "spmc_settled", false, true},
    {topology::scq, "scq", true, true},
    {topology::wcq, "wcq", true, true},
};

constexpr auto relaxed = std::memory_order_relaxed;

void unbounded_cases(const tag_case& t, bool waits) {
    char tag[32];
    std::snprintf(tag, sizeof tag, "%s%s", t.name, waits ? ", waits" : "");
    {
        unbounded a(t.tag, waits), b(t.tag, waits);
        run("a push, then the other queue found empty", tag, true,
            [&] { return a.push(1), b.pop(); },
            [&] { return b.push(1), a.pop(); },
            [&](bool popped) {
                if (!popped) b.pop();
            },
            [&](bool popped) {
                if (!popped) a.pop();
            });
    }
    word x, y;
    auto clear = [&] { x.v.store(0, relaxed), y.v.store(0, relaxed); };
    {
        unbounded q(t.tag, waits);
        run("a push beside a flag, then the queue found empty", tag, true,
            [&] { return q.push(1), y.v.load(relaxed) != 0; },
            [&] { return y.v.store(1, relaxed), q.pop(); },
            [&](bool) { clear(); },
            [&](bool popped) {
                if (!popped) q.pop();
            });
    }
    {
        // The pop has an element whatever the push does.
        unbounded q(t.tag, waits);
        q.push(0);
        run("a push and a pop that both succeed", tag, true,
            [&] { return x.v.store(1, relaxed), q.push(1), y.v.load(relaxed) != 0; },
            [&] { return y.v.store(1, relaxed), waits ? q.pop_wait() : q.pop(), x.v.load(relaxed) != 0; },
            [&](bool) { clear(); }, [](bool) {});
    }
    if (t.many_pushes) {
        unbounded q(t.tag, waits);
        run("two pushes", tag, false,
            [&] { return x.v.store(1, relaxed), q.push(1), y.v.load(relaxed) != 0; },
            [&] { return y.v.store(1, relaxed), q.push(1), x.v.load(relaxed) != 0; },
            [&](bool) {
                q.pop(), q.pop();
                clear();
            },
            [](bool) {});
    }
    if (t.many_pops) {
        unbounded q(t.tag, waits);
        q.push(0), q.push(0);
        run("two pops", tag, false,
            [&] { return x.v.store(1, relaxed), q.pop(), y.v.load(relaxed) != 0; },
            [&] { return y.v.store(1, relaxed), q.pop(), x.v.load(relaxed) != 0; },
            [&](bool) {
                q.push(0), q.push(0);
                clear();
            },
            [](bool) {});
    }
}

void bounded_cases(const tag_case& t, bool overrun) {
    char tag[32];
    std::snprintf(tag, sizeof tag, "bounded %s%s", t.name, overrun ? ", overruns" : "");
    word x, y;
    auto clear = [&] { x.v.store(0, relaxed), y.v.store(0, relaxed); };
    {
        bounded q(t.tag, 2, overrun);
        run("a push beside a flag, then the queue found empty", tag, true,
            [&] { return q.push(1), y.v.load(relaxed) != 0; },
            [&] { return y.v.store(1, relaxed), q.pop(); },
            [&](bool) { clear(); },
            [&](bool popped) {
                if (!popped) q.pop();
            });
    }
    {
        bounded q(t.tag, 1, overrun);
        q.push(0);
        run("a pop beside a flag, then the queue found full", tag, true,
            [&] { return y.v.store(1, relaxed), q.push(1); },
            [&] { return q.pop(), y.v.load(relaxed) != 0; },
            [&](bool pushed) {
                if (!pushed) q.push(0);
                clear();
            },
            [](bool) {});
    }
    {
        // Caught without the barriers, but in few rounds: not asked for.
        bounded q(t.tag, 2, overrun);
        run("a push beside a flag, then the size", tag, false,
            [&] { return q.push(1), y.v.load(relaxed) != 0; },
            [&] { return y.v.store(1, relaxed), q.size() != 0; },
            [&](bool) { clear(); },
            [&](bool) { q.pop(); });
    }
}

void c_cases() {
    word x, y;
    c_queue q(topology::spsc, 4);
    q.push();
    run("a push and a pop that both succeed", "C queue", false,
        [&] { return x.v.store(1, relaxed), q.push(), y.v.load(relaxed) != 0; },
        [&] { return y.v.store(1, relaxed), q.pop(), x.v.load(relaxed) != 0; },
        [&](bool) { x.v.store(0, relaxed), y.v.store(0, relaxed); }, [](bool) {});
}

// A lifted wait whose predicate is true at once, and a section that still
// takes the mutex.
void wait_case() {
    using W = wtc::lifted_wait<int>;
    alignas(std::condition_variable) unsigned char raw[sizeof(std::condition_variable)];
    auto* cv = reinterpret_cast<std::condition_variable*>(raw);
    std::mutex m;
    W::construct(cv, 1, 1, false);
    word x, y, ready;
    ready.v = 1;
    run("a wait and a section of its mutex", "lifted wait", true,
        [&] {
            x.v.store(1, relaxed);
            {
                alignas(std::unique_lock<std::mutex>) unsigned char at[sizeof(std::unique_lock<std::mutex>)];
                auto* lock = reinterpret_cast<std::unique_lock<std::mutex>*>(at);
                W::defer(lock, &m);
                W::state st;
                W::begin(cv, &st);
                while (!ready.v.load()) W::step(cv, &st);
                W::end(cv, &st);
                lock->~unique_lock();
            }
            return y.v.load(relaxed) != 0;
        },
        [&] {
            y.v.store(1, relaxed);
            { std::lock_guard<std::mutex> lock(m); }
            return x.v.load(relaxed) != 0;
        },
        [&](bool) { x.v.store(0, relaxed), y.v.store(0, relaxed); }, [](bool) {});
    W::destroy(cv);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1) rounds = std::atol(argv[1]);
    expect_caught = argc > 2 && !std::strcmp(argv[2], "expect");
    for (const tag_case& t : kUnbounded)
        for (bool waits : {false, true}) unbounded_cases(t, waits);
    for (const tag_case& t : kBounded) bounded_cases(t, false);
    bounded_cases(kBounded[3], true);
    c_cases();
    wait_case();
    if (expect_caught)
        for (const auto& [name, times] : caught)
            if (times == 0) {
                std::printf("FAIL %s: not caught\n", name.c_str());
                ++failures;
            }
    if (failures) return 1;
    std::printf("order ok\n");
    return 0;
}
