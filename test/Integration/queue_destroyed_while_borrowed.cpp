// The queue is deleted while the element it handed out is still used. That
// is legal, since the shared_ptr owns the element, but a borrowed element
// lives in the queue's own ring and goes with it. Only another pop ended a
// borrow; destroying the queue, or freeing the memory it is in, does too.
// The queue keeps its topology, and hands out elements that are owned.
//
// RUN: %wtc_cc -O1 %s -o %t.exe 2>&1 | FileCheck %s --check-prefix=BUILD
// RUN: %t.exe | FileCheck %s
//
// BUILD: not borrowed: the queue may be destroyed while the element is borrowed
// BUILD: constructor tag rewritten to spsc{{$}}
// CHECK: value 42

#include "queue.hpp"
#include "thread.hpp"

#include <cstdio>

struct item { long v[32]; };

static void produce(void *q) {
    item i{};
    i.v[5] = 42;
    static_cast<wtc::queue<item> *>(q)->push(i);
}

static long last(wtc::queue<item> *q) {
    auto p = q->try_pop();
    delete q;
    return p->v[5];
}

int main() {
    auto *q = new wtc::queue<item>;
    auto t = wtc::spawn(produce, q);
    t.join();
    std::printf("value %ld\n", last(q));
}
