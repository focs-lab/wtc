// The order a queue's mutex gave the rest of the program, for a queue that
// takes the place of one written under a mutex (shim/lifted.hpp,
// shim/c_queue.cpp).
//
// Two operations under one mutex are ordered: one comes first, and all its
// thread did before it is seen by all the other's thread does after it.
// That holds whatever the two answer, an operation that finds the queue
// empty among them, so a correct program may rest on it:
//
//   a.push(1);  b.try_pop() finds nothing    b.push(1);  a.try_pop() finds nothing
//   q.push(1);  asleep.load() is 0           asleep.store(1);  q.try_pop() finds nothing
//   x.store(1); q.try_pop(); y.load() is 0   y.store(1); q.push(1); x.load() is 0
//
// Under mutexes no line comes out as written on both sides, and the
// accesses of x, y and asleep may be relaxed. The runtime's queues promise a
// push before the pop that returns its element and no more
// (decisions/0003, C5): a release store of a count may still sit in the
// store buffer when its thread reads the next object, on x86 as well.
//
// What restores it is a sequentially consistent fence before and after each
// operation. All of them are in one total order, in which each operation
// has the stretch between its two; one whose stretch ends before another's
// begins is seen by it, so each queue is linearisable in that order, every
// queue at once, and what a thread did before its operation is seen after
// any later one. docs/lifting.md, "The order the mutex gave", has the
// argument.
//
// On x86-64 one of the two is enough. Its stores become visible in the
// order they are made and its loads are made in order; only a load can
// overtake an earlier store. So an operation needs one barrier between the
// stores before what it reads to decide and that read, and one between the
// store by which it is seen and the loads after it:
//
//   a push that nothing refuses decides by no read: the barrier after it
//   (order_push);
//   a pop, and a push that may be refused, decide by a read: the barrier
//   before it (order_look). Nothing is owed after it. What a bounded
//   queue's operation is seen by is a locked instruction, itself a barrier,
//   as is the claim of an element where several threads pop; and with one
//   consumer no other thread's answer depends on what the pop of an
//   unbounded queue writes.
//
// Under the C++ model alone, or on a processor where a store may be seen by
// one thread before another, both are needed, and are there (full_fence_elsewhere).
#pragma once

#include <atomic>

namespace wtc::rt {

// A full barrier. On x86-64 a locked instruction on the stack, which is one
// and is several times as fast as mfence, which clang makes of the fence
// below.
[[gnu::always_inline]] inline void full_fence() noexcept {
#ifndef WTC_TEST_NO_MUTEX_ORDER  // runtime/test/mutex_order_test.cpp: that the test can fail
#if defined(__x86_64__)
    __asm__ __volatile__("lock; orl $0, (%%rsp)" : : : "memory", "cc");
#else
    std::atomic_thread_fence(std::memory_order_seq_cst);
#endif
#endif
}

// The fence x86-64 does not need.
[[gnu::always_inline]] inline void full_fence_elsewhere() noexcept {
#if !defined(__x86_64__)
    full_fence();
#endif
}

// Around a push of an unbounded queue. `fenced`: the push itself ends with a
// sequentially consistent fence, as one that may have a sleeper to wake does
// (waiter::notify).
struct order_push {
    const bool fenced;
    [[gnu::always_inline]] explicit order_push(bool fenced = false) noexcept : fenced(fenced) { full_fence_elsewhere(); }
    [[gnu::always_inline]] ~order_push() {
        if (!fenced) full_fence();
    }
    order_push(const order_push&) = delete;
    order_push& operator=(const order_push&) = delete;
};

// Around an operation that answers by what it finds.
struct order_look {
    [[gnu::always_inline]] order_look() noexcept { full_fence(); }
    [[gnu::always_inline]] ~order_look() { full_fence_elsewhere(); }
    order_look(const order_look&) = delete;
    order_look& operator=(const order_look&) = delete;
};

}  // namespace wtc::rt
