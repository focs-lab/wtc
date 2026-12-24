// A function kept in a std::function runs on the threads that call a
// std::function of its signature, not on any: its queue is one the lambda
// captures. Each queue has a signature of its own here, since two of one
// signature are one to this rule.
//
// RUN: %wtc_cc -DWTC_CHECK -std=c++17 -O1 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe | FileCheck %s --check-prefix=OUT
// RUN: %wtc_cc -std=c++17 -O1 -DEITHER --check-queue Ring:push:pop %s -o %t.either.exe 2>&1 | FileCheck %s --check-prefix=EITHER
// RUN: %t.either.exe
//
// CHECK-DAG: queue %kept: spsc (producers: 1, consumers: 1)
// CHECK-DAG: queue %passed: spsc (producers: 1, consumers: 1)
// CHECK-DAG: queue %twice: mpsc (producers: many, consumers: 1)
// CHECK-DAG: queue %through_another: mpsc (producers: many, consumers: 1)
// CHECK-NOT: queue %changed: spsc
// OUT: 9000
//
// Which of two callbacks a call reaches is not known, so that a second
// thread may push is no proof that one does: a warning and not an error.
// Here main pushes only where the callback does not.
// EITHER-NOT: error
// EITHER: is declared spsc (by its type); cannot verify: a function that uses it is called through a pointer, by threads that may call another instead
// EITHER-NOT: error

#include <atomic>
#include <cstdio>
#include <functional>
#include <thread>

#if defined(EITHER)
class Ring {
    std::atomic<unsigned> head_{0}, tail_{0};
    int buf_[64];

public:
    bool push(int v) {
        const unsigned h = head_.load();
        if (h - tail_.load() == 64) return false;
        buf_[h % 64] = v;
        head_.store(h + 1);
        return true;
    }
    bool pop(int& v) {
        const unsigned t = tail_.load();
        if (t == head_.load()) return false;
        v = buf_[t % 64];
        tail_.store(t + 1);
        return true;
    }
};

int main(int argc, char**) {
    Ring ring;
    const bool by_itself = argc > 1;
    std::function<void(int)> on_event = [](int) {};
    if (!by_itself) on_event = [&](int v) { ring.push(v); };
    std::thread t([&] { for (int i = 0; i < 9; ++i) on_event(i); });
    if (by_itself) ring.push(1);
    t.join();
    int v, n = 0;
    while (ring.pop(v)) ++n;
    return n == (by_itself ? 1 : 9) ? 0 : 1;
}
#else
#include "queue.hpp"

template <int N> struct Item { int v = 0; };
template <int N> using Q = wtc::queue<Item<N>>;
template <int N> struct Tick {};
std::atomic<long> got{0};

template <int N> void take(Q<N>& q, int n) {
    Item<N> x;
    while (n)
        if (q.try_pop(x)) --n, got += x.v;
}
template <int N> struct Feed {
    std::function<void(Tick<N>)> on_tick;
    void run() { for (int i = 0; i < 1000; ++i) on_tick({}); }
};
template <int N> void each(const std::function<void(Tick<N>)>& f) { for (int i = 0; i < 1000; ++i) f({}); }

int main() {
    Q<0> kept;
    Feed<0> a;
    a.on_tick = [&](Tick<0>) { kept.push({1}); };
    std::thread ta([&] { a.run(); });
    take(kept, 1000);

    Q<1> passed;
    std::thread tb([&] { each<1>([&](Tick<1>) { passed.push({1}); }); });
    take(passed, 1000);

    Q<2> twice;
    Feed<2> c;
    c.on_tick = [&](Tick<2>) { twice.push({1}); };
    std::thread tc([&] { c.run(); }), td([&] { c.run(); });
    take(twice, 2000);

    Q<3> through_another;
    Feed<3> e;
    e.on_tick = [&](Tick<3>) { through_another.push({1}); };
    Feed<4> f;
    f.on_tick = [&](Tick<4>) { e.on_tick({}); };
    std::thread te([&] { e.run(); }), tf([&] { f.run(); });
    take(through_another, 2000);

    Q<5> spare, changed;
    Feed<5> g;
    g.on_tick = [at = &spare, to = &changed](Tick<5>) mutable { at = to; at->push({1}); };
    Feed<6> h;
    h.on_tick = [&](Tick<6>) { changed.push({1}); };
    std::thread tg([&] { g.run(); }), th([&] { h.run(); });
    take(changed, 2000);
    take(spare, 0);

    Feed<7> last;
    last.on_tick = [](Tick<7>) { ++got; };
    last.run();
    for (std::thread* t : {&ta, &tb, &tc, &td, &te, &tf, &tg, &th}) t->join();
    std::printf("%ld\n", got.load());
}
#endif
