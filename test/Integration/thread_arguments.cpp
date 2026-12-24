// A queue local to the function that starts the threads, and how it gets to
// them: std::ref, a pointer, a lambda's captures, a vector of threads. What
// a std::thread hands its callable is what its constructor was handed, and
// the queue is that function's own, with its threads counted. Each queue has
// an element type of its own, so that one that is not known says nothing of
// the others.
//
// None of these was known before: "the queue object could not be
// identified", where the same queue as a static of the function was proved
// one producer and one consumer.
//
// RUN: %wtc_cc -DWTC_CHECK -std=c++17 -O1 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK-DAG: queue %by_ref: spsc (producers: 1, consumers: 1)
// CHECK-DAG: queue %by_pointer: spsc (producers: 1, consumers: 1)
// CHECK-DAG: queue %captured: spsc (producers: 1, consumers: 1)
// CHECK-DAG: queue %in_a_vector: spsc (producers: 1, consumers: 1)
// CHECK-DAG: queue %e.in: spsc (producers: 1, consumers: 1)
// CHECK-DAG: queue %forth: spsc (producers: 1, consumers: 1)
// CHECK-DAG: queue %back: spsc (producers: 1, consumers: 1)
//
// One a std::unique_ptr owns, by whichever way it is reached.
// CHECK-DAG: queue the heap object made at {{.*}}: spsc (producers: 1, consumers: 1)
//
// More threads than one, in each of the ways it can be written.
// CHECK-DAG: queue %twice: mpsc (producers: many, consumers: 1)
// CHECK-DAG: queue %in_a_loop: mpsc (producers: many, consumers: 1)
// CHECK-DAG: queue %one_lambda: mpsc (producers: many, consumers: 1)
// CHECK-DAG: queue %helped: mpsc (producers: many, consumers: 1)
// CHECK-DAG: queue %deeper: mpsc (producers: many, consumers: 1)
//
// Where the pointer handed over is not one value, no count is given.
// CHECK-NOT: queue %changed: spsc
// CHECK-NOT: queue %reseated: spsc
// OUT: 23000

#include <atomic>
#include <cstdio>
#include <functional>
#include <memory>
#include <thread>
#include <vector>

#include "queue.hpp"

template <int N> struct Item { int v = 0; };
template <int N> using Q = wtc::queue<Item<N>>;
std::atomic<long> got{0};

template <int N> void put(Q<N>& q) { for (int i = 0; i < 1000; ++i) q.push(Item<N>{1}); }
template <int N> void put_to(Q<N>* q) { put(*q); }
template <int N> void take(Q<N>& q, int n) {
    Item<N> x;
    while (n)
        if (q.try_pop(x)) --n, got += x.v;
}
template <int N> void turn(Q<N>& in, Q<N + 1>& out) { put(out); take(in, 1000); }
template <int N> void turn_back(Q<N>& in, Q<N + 1>& out) { put(in); take(out, 1000); }
template <int N> void start(std::vector<std::thread>& v, Q<N>& q) { v.emplace_back(put<N>, std::ref(q)); }

struct Engine {
    Q<4> in;
    void run() { put(in); }
    void go() { std::thread a(&Engine::run, this); take(in, 1000); a.join(); }
};

int main() {
    Q<0> by_ref;
    Q<1> by_pointer;
    Q<2> captured;
    Q<3> in_a_vector;
    Q<5> forth;
    Q<6> back;
    Engine e;
    e.go();
    std::vector<std::thread> v;
    std::thread a(put<0>, std::ref(by_ref)), b(take<0>, std::ref(by_ref), 1000);
    std::thread c(put_to<1>, &by_pointer), d([&] { take(by_pointer, 1000); });
    std::thread f([&captured] { put(captured); }), g([&] { take(captured, 1000); });
    v.emplace_back(put<3>, std::ref(in_a_vector));
    v.emplace_back([&] { take(in_a_vector, 1000); });
    std::thread h(turn<5>, std::ref(forth), std::ref(back)), i(turn_back<5>, std::ref(forth), std::ref(back));

    Q<7> twice;
    std::thread j(put<7>, std::ref(twice)), k(put<7>, std::ref(twice)), l(take<7>, std::ref(twice), 2000);
    Q<8> in_a_loop;
    for (int n = 0; n < 3; ++n) v.emplace_back(put<8>, std::ref(in_a_loop));
    std::thread m([&] { take(in_a_loop, 3000); });
    Q<9> one_lambda;
    auto both = [&] { put(one_lambda); };
    std::thread n(both), o(both), p([&] { take(one_lambda, 2000); });
    Q<10> helped;
    start(v, helped);
    start(v, helped);
    std::thread q(take<10>, std::ref(helped), 2000);
    Q<11> deeper;
    std::thread r([&] { std::thread x([&] { put(deeper); }); put(deeper); x.join(); });
    std::thread s([&] { take(deeper, 2000); });

    Q<12> changed, spare;
    std::thread t([from = &spare, to = &changed]() mutable { from = to; put(*from); });
    std::thread u([&] { put(changed); });
    std::thread w([&] { take(changed, 2000); });
    Q<13> reseated, other;
    Q<13>* at = &other;
    at = &reseated;
    std::thread x(put_to<13>, at), y(put<13>, std::ref(reseated)), z(take<13>, std::ref(reseated), 2000);

    auto owned = std::make_unique<Q<14>>();
    std::thread aa(put<14>, std::ref(*owned)), ab([&] { take(*owned, 1000); });

    for (std::thread* one : {&aa, &ab, &a, &b, &c, &d, &f, &g, &h, &i, &j, &k, &l, &m, &n, &o, &p, &q, &r, &s, &t, &u, &w, &x, &y, &z})
        one->join();
    for (std::thread& one : v) one.join();
    std::printf("%ld\n", got.load());
}
