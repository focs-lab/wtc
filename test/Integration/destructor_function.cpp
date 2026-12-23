// A function marked __attribute__((destructor)) runs when the program
// exits, while a detached thread may still run: a second consumer here. It
// is named only in the module's list of destructors, which nothing read,
// so its pops were nobody's and the queue was one consumer's; elements came
// out twice. It is a thread of its own to the analysis now.
//
// RUN: %wtc_cc -O1 %s -o %t.exe 2>&1 | FileCheck %s --check-prefix=BUILD
// RUN: %t.exe | FileCheck %s
//
// BUILD: queue *@_ZL1q: spmc (producers: 1, consumers: many)
// BUILD: constructor tag rewritten to spmc
// CHECK: popped 1000000

#include "queue.hpp"
#include "thread.hpp"

#include <atomic>
#include <cstdio>

static wtc::queue<long> *q;
static std::atomic<long> popped;

static void consume() {
    for (;;)
        if (q->try_pop()) ++popped;
}

__attribute__((destructor)) static void drain() {
    while (popped.load() < 1000000)
        if (q->try_pop()) ++popped;
    std::printf("popped %ld\n", popped.load());
}

int main() {
    q = new wtc::queue<long>;
    for (long i = 0; i < 1000000; ++i) q->push(i);
    wtc::spawn(consume).detach();
    while (popped.load() < 1000) {}
}
