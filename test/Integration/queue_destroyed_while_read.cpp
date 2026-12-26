// The consumer says that it has the last element and reads it once more when
// the queue is gone: another thread has destroyed it meanwhile. The element is
// lent all the same, for its memory stays until the consumer's thread ends
// (runtime/readers.hpp), however the program is arranged. A thread that has
// nothing to do with it is joined before (UNRELATED, OWNER), the consumer after,
// by a static object or a function given to atexit (AT_EXIT), or never (LEAKED,
// NEVER, BY_NEW). The queue goes by exit(), called through a pointer
// (EXIT_BY_POINTER), in the C library (EXIT_IN_LIBRARY) or in another file
// (ELSEWHERE). The consumer's handle is not where it was put: a promise has it
// (PROMISE), std::ranges::swap was called through a std::function (SWAPPED), a
// function returned a place for it (SLOT), another was made over it
// (CONSTRUCT_AT), or its vector's allocator destroys nothing (ALLOCATOR). Or main
// is cancelled in join() (CANCELLED).
//
// RUN: %wtc_cc -std=c++20 -O1 -DUNRELATED %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe | FileCheck %s --check-prefix=RIGHT
// RUN: %wtc_cc -std=c++20 -O1 -DOWNER %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe | FileCheck %s --check-prefix=RIGHT
// RUN: %wtc_cc -std=c++20 -O1 -DAT_EXIT %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe | FileCheck %s --check-prefix=RIGHT
// RUN: %wtc_cc -std=c++20 -O1 -DLEAKED %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe | FileCheck %s --check-prefix=RIGHT
// RUN: %wtc_cc -std=c++20 -O1 -DNEVER %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe | FileCheck %s --check-prefix=RIGHT
// RUN: %wtc_cc -std=c++20 -O1 -DBY_NEW %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe | FileCheck %s --check-prefix=RIGHT
// RUN: %wtc_cc -std=c++20 -O1 -DEXIT_BY_POINTER %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe | FileCheck %s --check-prefix=RIGHT
// RUN: %wtc_cc -std=c++20 -O1 -DEXIT_IN_LIBRARY %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe | FileCheck %s --check-prefix=RIGHT
// RUN: %wtc_cc -std=c++20 -O1 -DPROMISE %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe | FileCheck %s --check-prefix=RIGHT
// RUN: %wtc_cc -std=c++20 -O1 -DSWAPPED %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe | FileCheck %s --check-prefix=RIGHT
// RUN: %wtc_cc -std=c++20 -O1 -DSLOT %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe | FileCheck %s --check-prefix=RIGHT
// RUN: %wtc_cc -std=c++20 -O1 -DCONSTRUCT_AT %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe | FileCheck %s --check-prefix=RIGHT
// RUN: %wtc_cc -std=c++20 -O1 -DALLOCATOR %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe | FileCheck %s --check-prefix=RIGHT
// RUN: %wtc_cc -std=c++20 -O1 -DCANCELLED %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe | FileCheck %s --check-prefix=RIGHT
// RUN: %clangxx -std=c++20 -O1 -c %S/Inputs/queue_destroyed_while_read.cpp -o %t.other.o
// RUN: %wtc_cc -std=c++20 -O1 -DELSEWHERE %s %t.other.o -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe | FileCheck %s --check-prefix=RIGHT
// With the contract checks, which must not take that for a mistake.
// RUN: %wtc_cc -std=c++20 -O1 -DUNRELATED -DWTC_CHECK %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe | FileCheck %s --check-prefix=RIGHT
// RUN: %if tsan %{ %wtc_cc --tsan -std=c++20 -O1 -g -DUNRELATED %s -o %t.exe 2>&1 | FileCheck %s %}
// RUN: %if tsan %{ env TSAN_OPTIONS=halt_on_error=1:symbolize=0 %t.exe 2>&1 | FileCheck %s --check-prefixes=TSAN,RIGHT %}
//
// CHECK: every pop only borrows its element
// CHECK: constructor tag rewritten to spsc_inline
// TSAN-NOT: ThreadSanitizer
// RIGHT: right

#include "queue.hpp"

#include <argp.h>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <future>
#include <malloc.h>
#include <memory>
#include <pthread.h>
#include <ranges>
#include <thread>
#include <unistd.h>
#include <vector>

struct item { long v, pad[15]; };
using queue = wtc::queue<item>;
std::atomic<bool> popped{false};
static std::atomic<bool> gone{false}, over{false};
static bool wrong;
static void wait_for(const std::atomic<bool> &word) {
    while (!word) std::this_thread::yield();
}

static void consume(queue *q) {
    for (;;)
        if (auto e = q->try_pop()) {
            popped = true;
            wait_for(gone);
            wrong = e->v != 7 || e->pad[14] != 7;
            over = true;
#if defined(CANCELLED)
            std::puts(wrong ? "wrong" : "right");
            std::fflush(stdout);
            std::_Exit(0);
#endif
            return;
        }
}
static void produce(queue *q) {
    item i{};
    i.v = i.pad[14] = 7;
    q->push(i);
    wait_for(popped);
}
[[maybe_unused]] static void idle() {}
static void say() {
    gone = true;
    wait_for(over);
    std::puts(wrong ? "wrong" : "right");
    std::fflush(stdout);
}

#if defined(EXIT_BY_POINTER) || defined(EXIT_IN_LIBRARY) || defined(ELSEWHERE)
struct last {
    ~last() { say(); }
};
static last word;   // goes after the queue
static queue q;
#if defined(EXIT_BY_POINTER)
static void (*on_fatal)(int) = ::exit;
#endif
int main() {
    mallopt(M_PERTURB, 165);   // freed memory does not keep its bytes
    auto *c = new std::thread(consume, &q);
    produce(&q);
#if defined(EXIT_BY_POINTER)
    on_fatal(0);
#elif defined(EXIT_IN_LIBRARY)
    char name[] = "x", help[] = "--help", *args[] = {name, help, nullptr};
    argp a{};
    argp_parse(&a, 2, args, 0, nullptr, nullptr);
#else
    pause();   // the other file ends the program
#endif
    c->join();
}
#elif defined(CANCELLED)
struct tells {
    ~tells() { gone = true; }
};
int main() {
    mallopt(M_PERTURB, 165);
    tells t;
    queue q;
    std::thread *cancels = new std::thread([m = pthread_self()] {
        wait_for(popped);
        usleep(50000);
        pthread_cancel(m);
    });
    (void)cancels;
    auto *c = new std::thread(consume, &q);
    produce(&q);
    c->join();
    return 1;
}
#else
#if defined(SLOT)
static std::thread &pick(std::vector<std::thread> &pool, std::thread &own) {
    for (auto &t : pool)
        if (!t.joinable()) return t;
    return own;
}
#elif defined(ALLOCATOR)
template <class T> struct arena {
    using value_type = T;
    arena() = default;
    template <class U> arena(const arena<U> &) {}
    T *allocate(size_t n) { return static_cast<T *>(::operator new(n * sizeof(T))); }
    void deallocate(T *, size_t) {}
    template <class U> void destroy(U *) {}
    bool operator==(const arena &) const { return true; }
};
#elif defined(AT_EXIT)
static std::thread *kept;
#elif defined(UNRELATED) || defined(OWNER)
struct owner {
    std::thread t;
    ~owner() { t.join(); }
};
static owner of;
#endif
int main() {
    mallopt(M_PERTURB, 165);
    auto *q = new queue;
#if defined(UNRELATED) || defined(OWNER)
    of.t = std::thread(consume, q);
#elif defined(AT_EXIT)
    kept = new std::thread(consume, q);
    std::atexit([] { kept->join(); });
#elif defined(LEAKED)
    static auto *pool = new std::vector<std::thread>;
    pool->emplace_back(consume, q);
#elif defined(NEVER)
    std::thread c(consume, q);
#elif defined(BY_NEW)
    auto *c = new std::thread(consume, q);
    (void)c;
#elif defined(PROMISE)
    std::promise<std::jthread> has;
    {
        std::jthread c(consume, q);
        has.set_value(std::move(c));
    }
#elif defined(SWAPPED)
    std::thread c;
    {
        std::thread d(consume, q);
        std::function<void(std::thread &, std::thread &)> swap = std::ranges::swap;
        swap(c, d);
    }
#elif defined(SLOT)
    std::thread c;
    std::vector<std::thread> pool;
    pick(pool, c) = std::thread(consume, q);
    for (auto &t : pool) t.join();
#elif defined(CONSTRUCT_AT)
    std::thread c(consume, q);
    std::construct_at(&c, idle);
#elif defined(ALLOCATOR)
    {
        std::vector<std::jthread, arena<std::jthread>> v;
        v.reserve(1);
        v.emplace_back(consume, q);
    }
#endif
    {
        std::thread p(produce, q);
        p.join();
    }
#if defined(UNRELATED)
    std::thread other(idle);
    other.join();
#elif defined(CONSTRUCT_AT)
    c.join();
#endif
    delete q;
    say();
#if defined(SWAPPED) || defined(SLOT)
    c.join();
#elif defined(NEVER)
    quick_exit(0);
#endif
}
#endif
