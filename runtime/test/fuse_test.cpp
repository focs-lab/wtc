// The consumer that becomes a coroutine (fuse.hpp), without the compiler:
// what it plants is written here by hand. Every element handled, in order,
// and nearly all before the push returns; none left lying when no push
// follows, whichever thread has let go last; a consumer that asks before it
// takes, one that waits for eight, pushes that failed, several elements in a
// push; what it does when it finds nothing; its end; whose thread it says it
// is on, errno, exceptions and rounding on both sides.
#include "fuse.hpp"

#include <cerrno>
#include <cfenv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <thread>

namespace {

#define CHECK(x) \
    if (!(x)) { std::printf("%s:%d: %s\n", __FILE__, __LINE__, #x); std::exit(1); }

template <unsigned N> class Ring {
    long b_[N];
    std::atomic<unsigned> h_{0}, t_{0};

public:
    bool push(long x) {
        const unsigned h = h_.load(std::memory_order_relaxed);
        if (h - t_.load(std::memory_order_acquire) == N) return false;
        b_[h % N] = x;
        h_.store(h + 1, std::memory_order_release);
        return true;
    }
    bool pop(long& x) {
        const unsigned t = t_.load(std::memory_order_relaxed);
        if (t == h_.load(std::memory_order_acquire)) return false;
        x = b_[t % N];
        t_.store(t + 1, std::memory_order_release);
        return true;
    }
    unsigned size() const { return h_.load(std::memory_order_acquire) - t_.load(std::memory_order_relaxed); }
    bool empty() const { return t_.load(std::memory_order_relaxed) == h_.load(std::memory_order_acquire); }
};

// The thread that runs this. pthread_self() is a constant to the compiler,
// which keeps its answer across a switch.
std::uintptr_t onThread() {
    std::uintptr_t t;
    __asm__ volatile("movq %%fs:0, %0" : "=r"(t));
    return t;
}

template <unsigned N> struct Run {
    wtc::rt::Fuse fuse;
    Ring<N> q;
    std::atomic<long> got{0}, flushed{0};
    std::atomic<bool> stop{false};
    std::atomic<int> here{0};  // elements handled on the producer's thread
    std::uintptr_t producer = onThread();
    bool asks = false, ordered = true, honest = true;
    unsigned atLeast = 1;  // takes nothing while there are fewer
    int work = 0;          // pauses for each element
    int idleWork = 0;      // and when it finds none
    std::thread thread;

    void take(long x) {
        if (x != got.load(std::memory_order_relaxed) + 1) ordered = false;
        for (int k = 0; k < work; ++k) __builtin_ia32_pause();
        here += onThread() == producer;
        honest &= pthread_equal(fuse.self(), thread_id.load()) != 0;
        got.store(x, std::memory_order_release);
    }
    std::atomic<pthread_t> thread_id{};
    bool pop(long& x) {
        fuse.point(true, &q);
        const bool ok = q.pop(x);
        fuse.found(true, &q, ok);
        return ok;
    }
    static void consume(void* p) {
        Run& r = *static_cast<Run*>(p);
        r.thread_id = pthread_self();
        long x;
        while (!r.pop(x)) {}
        r.take(x);
        for (;;) {
            if (r.asks) {
                r.fuse.point(false, &r.q);
                const unsigned size = r.q.size();
                r.fuse.found(false, &r.q, r.atLeast > 1 ? 2 : size != 0);
                if (size < r.atLeast) {
                    r.flushed.store(r.got.load(std::memory_order_relaxed), std::memory_order_release);
                    if (r.stop.load(std::memory_order_acquire)) return;
                    continue;
                }
                for (unsigned i = 1; i < r.atLeast; ++i) {
                    CHECK(r.pop(x));
                    r.take(x);
                }
            }
            if (!r.pop(x)) {
                for (int k = 0; k < r.idleWork; ++k) __builtin_ia32_pause();
                r.flushed.store(r.got.load(std::memory_order_relaxed), std::memory_order_release);
                if (r.stop.load(std::memory_order_acquire)) return;
                continue;
            }
            if (x < 0) return;
            r.take(x);
        }
    }
    void start() {
        thread = std::thread([this] { fuse.live(&Run::consume, this); });
    }
    bool push(long x) {
        const bool ok = q.push(x);
        fuse.pushed();
        return ok;
    }
    void end() {
        stop = true;
        thread.join();
    }
};

// Then a consumer that has much to do is on its own thread.
#ifdef WTC_FUSE_ELASTIC
constexpr bool kElastic = true;
#else
constexpr bool kElastic = false;
#endif

// Whether the clock says anything here: not under a sanitizer, nor where the
// threads have not a processor each.
bool timed() {
#ifdef WTC_FUSE_TSAN
    return false;
#else
    return !std::getenv("WTC_TEST_SLOW") && std::thread::hardware_concurrency() >= 8;
#endif
}

// With no push to help: its own thread must see to it.
bool soon(const std::atomic<long>& what, long is) {
    const auto t = std::chrono::steady_clock::now();
    while (what.load(std::memory_order_acquire) != is) {
        if (std::chrono::steady_clock::now() - t > std::chrono::seconds(20)) return false;
        sched_yield();
    }
    return true;
}

// A producer that never pauses and a consumer slower than it: once its own
// thread had the consumer, it would keep it.
void busy(long n) {
    auto* r = new Run<1024>;
    r->work = 200;
    r->start();
    for (long i = 1; i <= n; ++i)
        while (!r->push(i)) {}
    CHECK(soon(r->got, n));
    CHECK(kElastic || r->here > n / 2);
    r->end();
    CHECK(r->ordered);
    delete r;
}

void stream(bool asks, long n) {
    auto* r = new Run<1024>;
    r->asks = asks;
    r->start();
    CHECK(r->push(1) && soon(r->got, 1));
    for (long i = 2; i <= n; ++i) {
        while (!r->push(i)) {}
        for (int k = 0; k < 100; ++k) __builtin_ia32_pause();
    }
    CHECK(soon(r->got, n) && soon(r->flushed, n));
    // Its own thread looks in now and then, and hands it back.
    CHECK(kElastic || r->here > n / 2);
    r->end();
    CHECK(r->ordered && r->honest && r->got == n);
    delete r;
}

void byElement() {
    auto* r = new Run<8>;
    r->start();
    for (long i = 1; i <= 10; ++i)
        while (!r->push(i)) {}
    while (!r->push(-1)) {}
    r->thread.join();  // it ended: its thread did
    CHECK(r->got == 10);
    // Nobody takes any more: pushes fill the queue, as they would.
    int fit = 0;
    while (r->push(1) && fit < 100) ++fit;
    CHECK(fit == 8);
    delete r;
}

// Pushed before the consumer is there, more than fit; then a consumer that
// only asks, and so never learns that a push failed.
void early(bool asks) {
    auto* r = new Run<4>;
    r->asks = asks;
    for (long i = 1; i <= 4; ++i) CHECK(r->push(i));
    for (int i = 0; i < 3; ++i) CHECK(!r->push(5));
    r->start();
    CHECK(soon(r->got, 4));
    for (long i = 5; i <= 300; ++i) CHECK(r->push(i) && soon(r->got, i));
    r->end();
    CHECK(r->ordered);
    delete r;
}

void byEight() {
    auto* r = new Run<64>;
    r->asks = true;
    r->atLeast = 8;
    r->start();
    CHECK(r->push(1) && soon(r->got, 1));
    for (long i = 2; i <= 801; ++i) CHECK(r->push(i) && soon(r->got, (i - 1) / 8 * 8 + 1));
    r->end();
    CHECK(r->ordered);
    delete r;
}

// Three elements to a push, counted as one.
void several() {
    auto* r = new Run<64>;
    r->start();
    for (long i = 0; i < 100; ++i) {
        for (long k = 1; k <= 3; ++k) CHECK(r->q.push(3 * i + k));
        r->fuse.pushed();
        CHECK(soon(r->got, 3 * i + 3));
    }
    r->end();
    CHECK(r->ordered);
    delete r;
}

// front() asked twice for each element, and pop() that says nothing; three
// elements to a push, and pushes that never pause: nothing may stay behind.
struct Fronts {
    wtc::rt::Fuse fuse;
    Ring<1024> q;
    std::atomic<long> got{0};
    std::atomic<bool> stop{false};
    static void consume(void* p) {
        Fronts& f = *static_cast<Fronts*>(p);
        for (;;) {
            const bool last = f.stop.load(std::memory_order_acquire);
            for (int k = 0; k < 2; ++k) {
                f.fuse.point(true, &f.q);
                f.fuse.found(true, &f.q, f.q.size() != 0);
            }
            if (f.q.size() == 0) {
                if (last) return;
                continue;
            }
            long x = 0;
            f.fuse.point(true, &f.q);
            f.q.pop(x);
            f.fuse.found(true, &f.q, 2);
            f.got.store(x, std::memory_order_release);
        }
    }
};

void fronts() {
    auto* f = new Fronts;
    std::thread t([f] { f->fuse.live(&Fronts::consume, f); });
    unsigned most = 0;
    for (long i = 0; i < 100000; ++i) {
        for (long k = 1; k <= 3; ++k)
            while (!f->q.push(3 * i + k)) f->fuse.pushed();
        f->fuse.pushed();
        if (i > 50000 && f->q.size() > most) most = f->q.size();
    }
    CHECK(soon(f->got, 300000));
    CHECK(kElastic || most < 1000);
    f->stop = true;
    t.join();
    delete f;
}

// Pushes that failed by the thousand are answered once, not once each.
void dropped() {
    auto* r = new Run<4>;
    for (long i = 1; i <= 4; ++i) CHECK(r->push(i));
    for (int i = 0; i < 1000000; ++i) CHECK(!r->push(5));
    const auto t = std::chrono::steady_clock::now();
    r->work = 0;
    r->idleWork = 1000;
    r->start();
    CHECK(soon(r->got, 4));
    CHECK(r->push(5) && soon(r->got, 5));
    CHECK(std::chrono::steady_clock::now() - t < std::chrono::seconds(5));
    r->end();
    delete r;
}

// A pop that throws when there is nothing, so says nothing, and an element
// that is looked at and left until the producer has said more.
struct Mute {
    wtc::rt::Fuse fuse;
    Ring<1024> q;
    std::atomic<long> got{0}, allowed{0};
    std::atomic<bool> stop{false};
    bool throws = false;
    bool lies = false;  // it is taken for a pop that gave something
    static void consume(void* p) {
        Mute& m = *static_cast<Mute*>(p);
        while (!m.stop.load(std::memory_order_acquire)) {
            m.fuse.point(true, &m.q);
            if (m.q.size() == 0) {
                if (!m.throws) m.fuse.found(true, &m.q, 0);
                continue;
            }
            m.fuse.found(true, &m.q, m.lies ? 1 : 3);
            if (m.got.load(std::memory_order_relaxed) >= m.allowed.load(std::memory_order_acquire)) continue;
            long x = 0;
            m.fuse.point(true, &m.q);
            m.q.pop(x);
            m.fuse.found(true, &m.q, 1);
            m.got.store(x, std::memory_order_release);
        }
    }
};

void mute(bool throws, bool lies = false) {
    auto* m = new Mute;
    m->throws = throws;
    m->lies = lies;
    std::thread t([m] { m->fuse.live(&Mute::consume, m); });
    for (long i = 1; i <= 2000; ++i) {
        while (!m->q.push(i)) {}
        m->fuse.pushed();
        if (i % 10 == 0) m->allowed.store(i, std::memory_order_release);
    }
    CHECK(soon(m->got, 2000));
    m->stop = true;
    t.join();
    delete m;
}

// The compiler keeps errno's address, and which thread this is, across a
// switch.
__attribute__((noinline)) int errorNow() {
    __asm__ volatile("");
    return errno;
}
__attribute__((noinline)) void setError(int e) {
    __asm__ volatile("");
    errno = e;
}
__attribute__((noinline)) std::thread::id threadNow() {
    __asm__ volatile("");
    return std::this_thread::get_id();
}

// A consumer that waits, yielding, for a word its producer says after the
// push, and one that sleeps when there is nothing: on its own thread, not
// its producer's.
struct Rests {
    wtc::rt::Fuse fuse;
    Ring<1024> q;
    std::atomic<long> bell{0}, got{0};
    std::atomic<bool> stop{false};
    std::atomic<long> elsewhere{0};
    std::thread::id producer;
    bool sleeps = false;
    static void consume(void* p) {
        Rests& r = *static_cast<Rests*>(p);
        while (!r.stop.load(std::memory_order_acquire)) {
            long x = 0;
            r.fuse.point(true, &r.q);
            const bool have = r.q.pop(x);
            r.fuse.found(true, &r.q, have);
            if (have) {
                while (!r.sleeps && r.bell.load(std::memory_order_acquire) < x && !r.stop) r.fuse.rest(false) || sched_yield();
                r.got.store(x, std::memory_order_release);
            } else if (r.sleeps) {
                r.fuse.rest(true);
                if (threadNow() == r.producer) ++r.elsewhere;
                usleep(200);
            }
        }
    }
};

void rests(bool sleeps) {
    auto* r = new Rests;
    r->sleeps = sleeps;
    r->producer = std::this_thread::get_id();
    std::thread t([r] { r->fuse.live(&Rests::consume, r); });
    for (long i = 1; i <= 2000; ++i) {
        while (!r->q.push(i)) sched_yield();
        r->fuse.pushed();
        r->bell.store(i, std::memory_order_release);
        for (int k = 0; sleeps && k < 200; ++k) __builtin_ia32_pause();
    }
    CHECK(soon(r->got, 2000));
    CHECK(kElastic || r->elsewhere == 0);
    r->stop = true;
    t.join();
    delete r;
}

// A consumer that yields in its work and is asked for an answer each time,
// one that waits there for a third thread, and one with work of its own for
// when there is nothing, whose producer never stops pushing.
struct Works {
    wtc::rt::Fuse fuse;
    Ring<1024> q;
    std::atomic<long> got{0}, idle{0}, job{0}, ready{0};
    std::atomic<bool> stop{false};
    int yields = 0;
    bool asks = false;
    static void consume(void* p) {
        Works& w = *static_cast<Works*>(p);
        while (!w.stop.load(std::memory_order_acquire)) {
            long x = 0;
            w.fuse.point(true, &w.q);
            const bool have = w.q.pop(x);
            w.fuse.found(true, &w.q, have);
            if (!have) {
                w.idle.fetch_add(1, std::memory_order_relaxed);
                continue;
            }
            for (int i = 0; i < w.yields; ++i) w.fuse.rest(false) || sched_yield();
            if (w.asks) {
                w.job.store(x, std::memory_order_release);
                while (w.ready.load(std::memory_order_acquire) < x && !w.stop) w.fuse.rest(false) || sched_yield();
            }
            w.got.store(x, std::memory_order_release);
        }
    }
};

void works() {
    const bool quick = timed();
    const auto now = [] { return std::chrono::steady_clock::now(); };
    {
        // Question and answer.
        auto* w = new Works;
        w->yields = 2;
        std::thread t([w] { w->fuse.live(&Works::consume, w); });
        const auto from = now();
        for (long i = 1; i <= 2000; ++i) {
            CHECK(w->q.push(i));
            w->fuse.pushed();
            CHECK(soon(w->got, i));
        }
        if (quick) CHECK(now() - from < std::chrono::milliseconds(500));
        w->stop = true;
        t.join();
        delete w;
    }
    {
        // A third thread's answer: all is taken in the end.
        auto* w = new Works;
        w->asks = true;
        std::thread t([w] { w->fuse.live(&Works::consume, w); });
        std::thread third([w] {
            while (!w->stop) w->ready.store(w->job.load(std::memory_order_acquire), std::memory_order_release), sched_yield();
        });
        for (long i = 1; i <= 1000; ++i) {
            while (!w->q.push(i)) sched_yield();
            w->fuse.pushed();
        }
        CHECK(soon(w->got, 1000));
        w->stop = true;
        t.join();
        third.join();
        delete w;
    }
    {
        // Pushes all the time, one each 50 us, and 100000 rounds of nothing.
        auto* w = new Works;
        std::thread t([w] { w->fuse.live(&Works::consume, w); });
        const auto from = now();
        for (long i = 1; w->idle.load() < 100000 && now() - from < std::chrono::seconds(3); ++i) {
            while (!w->q.push(i)) sched_yield();
            w->fuse.pushed();
            for (const auto until = now() + std::chrono::microseconds(50); now() < until;) {}
        }
        if (quick) CHECK(w->idle.load() >= 100000);
        w->stop = true;
        t.join();
        delete w;
    }
}

// A consumer that waits in its work for what its producer says after the
// push: it is asked to its own thread, and in the end stays there.
struct Stuck {
    wtc::rt::Fuse fuse;
    Ring<1024> q;
    std::atomic<long> bell{0}, got{0};
    std::atomic<bool> stop{false};
    static void wait(Stuck& s, long x) {
        while (s.bell.load(std::memory_order_acquire) < x && !s.stop.load(std::memory_order_acquire)) s.fuse.round();
    }
    static void consume(void* p) {
        Stuck& s = *static_cast<Stuck*>(p);
        while (!s.stop.load(std::memory_order_acquire)) {
            long x = 0;
            s.fuse.point(true, &s.q);
            const bool have = s.q.pop(x);
            s.fuse.found(true, &s.q, have);
            if (!have) continue;
            wait(s, x);
            s.got.store(x, std::memory_order_release);
        }
    }
};

void stuck() {
    auto* s = new Stuck;
    std::thread t([s] { s->fuse.live(&Stuck::consume, s); });
    const auto from = std::chrono::steady_clock::now();
    for (long i = 1; i <= 20000; ++i) {
        while (!s->q.push(i)) sched_yield();
        s->fuse.pushed();
        s->bell.store(i, std::memory_order_release);
    }
    CHECK(soon(s->got, 20000));
    // Taken away for each, it would be a minute.
    if (timed()) CHECK(std::chrono::steady_clock::now() - from < std::chrono::seconds(5));
    s->stop = true;
    t.join();
    delete s;
}

// A million elements before the consumer begins: its own thread takes them in
// one go, not a handful a millisecond.
void backlog() {
    auto* r = new Run<1u << 20>;
    for (long i = 1; i <= 1000000; ++i) CHECK(r->push(i));
    const auto t = std::chrono::steady_clock::now();
    r->start();
    CHECK(soon(r->got, 1000000));
    if (timed()) CHECK(std::chrono::steady_clock::now() - t < std::chrono::seconds(2));
    r->end();
    delete r;
}

// One push at a time, at every distance from the moment its own thread lets
// go: whoever lets go last must have seen it.
void single(long n) {
    auto* r = new Run<64>;
    r->start();
    const auto t = std::chrono::steady_clock::now();
    for (long i = 1; i <= n; ++i) {
        for (long k = i % 512; k; --k) __builtin_ia32_pause();
        CHECK(r->push(i));
        CHECK(soon(r->got, i));
    }
    // Left lying, an element waits for its own thread, 50 us at best.
    const std::chrono::duration<double, std::micro> took = std::chrono::steady_clock::now() - t;
    if (timed()) CHECK(took.count() / static_cast<double>(n) < 40);
    r->end();
    CHECK(r->ordered);
    delete r;
}


// What a thread has of its own, on both sides of a switch.
struct Apart {
    wtc::rt::Fuse fuse;
    Ring<4> q;
    std::atomic<long> done{0};
    std::atomic<int> wrong{0};

    static void consume(void* p) {
        Apart& a = *static_cast<Apart*>(p);
        volatile double one = 1, three = 3;
        const double up = one / three;
        for (int i = 0; i < 1000; ++i) {
            try {
                try {
                    throw std::runtime_error("consumer");
                } catch (...) {
                    long x;
                    setError(11);
                    for (bool ok = false; !ok; a.fuse.found(true, &a.q, ok)) {
                        a.fuse.point(true, &a.q);
                        ok = a.q.pop(x);
                    }
                    a.wrong += errorNow() != 11;
                    throw;
                }
            } catch (const std::exception& e) {
                a.wrong += e.what() != std::string("consumer");
            }
            a.wrong += one / three != up;
            setError(7);
            a.done.store(i + 1, std::memory_order_release);
        }
    }
};

void apart() {
    auto* a = new Apart;
    std::fesetround(FE_UPWARD);
    std::thread t([a] { a->fuse.live(&Apart::consume, a); });
    std::fesetround(FE_DOWNWARD);
    for (int i = 0; i < 1000; ++i) {
        try {
            try {
                throw std::logic_error("producer");
            } catch (...) {
                errno = 0;
                CHECK(a->q.push(i));
                a->fuse.pushed();
                CHECK(errno == 0);
                throw;
            }
        } catch (const std::exception& e) {
            CHECK(e.what() == std::string("producer"));
        }
        CHECK(std::fegetround() == FE_DOWNWARD);
        CHECK(soon(a->done, i + 1));
    }
    t.join();
    std::fesetround(FE_TONEAREST);
    CHECK(a->wrong == 0);
    delete a;
}

}  // namespace

int main(int argc, char** argv) {
    const long n = argc > 1 ? std::atol(argv[1]) : 200000;
    stream(false, n);
    stream(true, n);
    busy(n / 4);
    byElement();
    early(false);
    early(true);
    byEight();
    several();
    fronts();
    dropped();
    mute(false);
    mute(true);
    mute(false, true);
    rests(false);
    rests(true);
    works();
    stuck();
    backlog();
    single(n);
    apart();
    std::puts("fuse ok");
}
