// A pointer to a queue that an object keeps: handed to its constructor,
// straight or by std::make_unique, which passes it on by reference, and
// read back by the thread the object starts. The constructor reaches no
// queue, so the walk does not enter it, and what its parameter is, is read
// from every call of it.
//
// RUN: %wtc_cc -DWTC_CHECK -std=c++17 -O1 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK-DAG: queue %straight: spsc (producers: 1, consumers: 1)
// CHECK-DAG: queue %made: spsc (producers: 1, consumers: 1)
// CHECK-DAG: queue %by_reference: spsc (producers: 1, consumers: 1)
// Two objects that keep one queue; and the arguments change places.
// CHECK-DAG: queue %two: mpsc (producers: many, consumers: 1)
// CHECK-DAG: queue %crossed: mpsc (producers: many, consumers: 1)
// A member given another queue after the constructor, and a pointer
// variable that changes between two calls: more than one queue, or none
// that can be told.
// CHECK-NOT: queue %reseated: spsc
// CHECK-NOT: queue %changing: spsc
// OUT: 11000

#include <atomic>
#include <cstdio>
#include <memory>
#include <thread>

#include "queue.hpp"

template <int N> struct Item { int v = 0; };
template <int N> using Q = wtc::queue<Item<N>>;
std::atomic<long> got{0};

template <int N> void put(Q<N>& q) { for (int i = 0; i < 1000; ++i) q.push(Item<N>{1}); }
template <int N> void take(Q<N>& q, int n) {
    Item<N> x;
    while (n)
        if (q.try_pop(x)) --n, got += x.v;
}

template <int N> struct Source {
    Q<N>* out;
    std::thread t;
    explicit Source(Q<N>* q) : out(q) {}
    ~Source() { t.join(); }
    void start() { t = std::thread([this] { put(*out); }); }
};
template <int N> struct Sink {
    Q<N>* const in;
    int n;
    std::thread t;
    Sink(Q<N>* q, int k) : in(q), n(k) {}
    ~Sink() { t.join(); }
    void run() { take(*in, n); }
    void start() { t = std::thread(&Sink::run, this); }
};
struct Holds {
    Q<2>& out;
    std::thread t;
    explicit Holds(Q<2>& q) : out(q) {}
    ~Holds() { t.join(); }
    void start() { t = std::thread([this] { put(out); }); }
};
struct Crossed {
    Q<4>*a, *b;
    std::thread t;
    Crossed(Q<4>* x, Q<4>* y) : a(y), b(x) {}
    ~Crossed() { t.join(); }
    void start() { t = std::thread([this] { put(*a); }); }
};

int main() {
    Q<0> straight;
    Q<1> made;
    Q<2> by_reference;
    Q<3> two;
    Q<4> spare, crossed;
    Q<5> other, reseated;
    Q<6> first, changing;
    {
        Source<0> a(&straight);
        Sink<0> b(&straight, 1000);
        a.start();
        b.start();
        auto c = std::make_unique<Source<1>>(&made);
        auto d = std::make_unique<Sink<1>>(&made, 1000);
        c->start();
        d->start();
        auto e = std::make_unique<Holds>(by_reference);
        e->start();
        take(by_reference, 1000);
        auto f = std::make_unique<Source<3>>(&two), g = std::make_unique<Source<3>>(&two);
        auto h = std::make_unique<Sink<3>>(&two, 2000);
        f->start();
        g->start();
        h->start();
        auto i = std::make_unique<Crossed>(&spare, &crossed), j = std::make_unique<Crossed>(&spare, &crossed);
        i->start();
        j->start();
        take(crossed, 2000);
        Source<5> k(&other), l(&reseated);
        k.out = &reseated;
        k.start();
        l.start();
        take(reseated, 2000);
        Q<6>* at = &first;
        auto m = std::make_unique<Source<6>>(at);
        at = &changing;
        auto n = std::make_unique<Source<6>>(at);
        m->start();
        n->start();
        take(first, 1000);
        take(changing, 1000);
    }
    std::printf("%ld\n", got.load());
}
