// The consumer reads an element of a queue of its own while it goes back to the
// first for the next one. It took it on the producer's thread, which then
// destroys that queue: as written that is another thread, and the element
// is the consumer's. In a program with a fused consumer nothing is lent, for who
// popped and who destroys cannot be told by the thread.
//
// RUN: %wtc_cc --fuse @q -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// CHECK: not borrowed: the program has a fused consumer
// CHECK-NOT: spsc_inline
// OUT: 14 3

#include "queue.hpp"
#include <atomic>
#include <chrono>
#include <cstdio>
#include <malloc.h>
#include <thread>
struct item { long v, pad[15]; };
using queue = wtc::queue<item>;
queue q;
static queue *side;
static std::atomic<bool> popped{false};
static long read_, sum;
int main() {
    mallopt(M_PERTURB, 165);   // freed memory does not keep its bytes
    side = new queue;
    std::thread consumer([] {
        item o;
        while (!q.try_pop(o)) {}
        sum = o.v;
        item i{};
        i.v = i.pad[14] = 7;
        side->push(i);
        auto e = side->try_pop();
        popped = true;
        while (!q.try_pop(o)) {}
        sum += o.v;
        read_ = e->v + e->pad[14];
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(20));   // it has looked, and is entered by the push
    item i{};
    i.v = 1;
    q.push(i);
    while (!popped) {}
    delete side;
    i.v = 2;
    q.push(i);
    consumer.join();
    std::printf("%ld %ld\n", read_, sum);
}
