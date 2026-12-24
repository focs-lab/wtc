// Queues that std::unique_ptrs own: a member made by the class's
// constructor, and several made by one std::make_unique, which is one
// function with one allocation in it. Each call of it has a copy of its
// own, so the queues are told apart, and each has its own tag.
//
// RUN: %wtc_cc -DWTC_CHECK -std=c++17 -O1 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK-DAG: queue the heap object made at owned_queues.cpp:[[@LINE+34]]:{{[0-9]+}}: spsc (producers: 1, consumers: 1)
// CHECK-DAG: queue the heap object made at owned_queues.cpp:[[@LINE+68]]:{{[0-9]+}}: spsc (producers: 1, consumers: 1)
// CHECK-DAG: queue the heap object made at owned_queues.cpp:[[@LINE+68]]:{{[0-9]+}}: mpsc (producers: many, consumers: 1)
// CHECK-DAG: constructor tag rewritten to spsc
// CHECK-DAG: constructor tag rewritten to mpsc
//
// A member and a global set after they are made: whatever pointers of their
// type the program moves about, there is one queue for them to own. Of a
// type that is given two, which one a pointer has is not known.
// CHECK-DAG: queue the heap object made at owned_queues.cpp:[[@LINE+36]]:{{[0-9]+}}: spsc (producers: 1, consumers: 1)
// CHECK-DAG: queue the heap object made at owned_queues.cpp:[[@LINE+42]]:{{[0-9]+}}: mpsc (producers: many, consumers: 1)
// CHECK-DAG: queue access is unresolvable
// OUT: 9000

#include <atomic>
#include <cstdio>
#include <functional>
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

class Engine {
    std::unique_ptr<Q<0>> in_ = std::make_unique<Q<0>>();

public:
    void run() { put(*in_); }
    void go() { std::thread a(&Engine::run, this); take(*in_, 1000); a.join(); }
};
class Later {
    std::unique_ptr<Q<2>> in_;

public:
    void run() { put(*in_); }
    void go() { in_ = std::make_unique<Q<2>>(); std::thread a(&Later::run, this); take(*in_, 1000); a.join(); }
};

std::unique_ptr<Q<3>> assigned;
std::unique_ptr<Q<4>> either;

int main() {
    assigned = std::make_unique<Q<3>>();
    std::thread g([] { put(*assigned); }), h([] { put(*assigned); });
    take(*assigned, 2000);
    either = std::make_unique<Q<4>>();
    auto other = std::make_unique<Q<4>>();
    Q<4>* raw = other.get();
    std::swap(either, other);
    std::thread i([] { put(*either); }), j(put<4>, std::ref(*raw));
    take(*raw, 2000);
    g.join();
    h.join();
    i.join();
    j.join();
    Engine e;
    e.go();
    Later l;
    l.go();
    auto one = std::make_unique<Q<1>>();
    auto two = std::make_unique<Q<1>>();
    std::thread a(put<1>, std::ref(*one)), b(put<1>, std::ref(*two)), c(put<1>, std::ref(*two));
    std::thread d([&] { take(*one, 1000); }), f([&] { take(*two, 2000); });
    for (std::thread* t : {&a, &b, &c, &d, &f}) t->join();
    std::printf("%ld\n", got.load());
}
