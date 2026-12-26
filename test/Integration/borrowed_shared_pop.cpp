// A pop that serves two queues, in a helper both stages call, borrows as any
// other: what is proved is about the pop. It allocated. With --no-specialize,
// the build others are measured against, each pop does.
//
// RUN: %wtc_cc -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe 0
// RUN: %wtc_cc --no-specialize -O2 %s -o %t.asis.exe
// RUN: %t.asis.exe 2000
//
// CHECK-DAG: queue @a: every pop only borrows
// CHECK-DAG: queue @b: every pop only borrows

#include "queue.hpp"
#include "thread.hpp"

#include <atomic>
#include <cstdlib>
#include <new>

static thread_local bool popping = false;
static std::atomic<long> allocations{0};
void* operator new(std::size_t n) {
    allocations += popping;
    if (void* p = std::malloc(n)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

wtc::queue<long> a, b;
static long sum = 0;

[[gnu::noinline]] static long take(wtc::queue<long>& q) {
    popping = true;
    auto e = q.try_pop();
    popping = false;
    return e ? *e : 0;
}
static void produce() { for (long i = 1; i <= 1000; ++i) a.push(i); }
static void relay() {
    for (int n = 0; n < 1000;)
        if (long v = take(a)) ++n, b.push(v);
}

int main(int, char** argv) {
    std::thread p = wtc::spawn(produce), r = wtc::spawn(relay);
    for (int n = 0; n < 1000;)
        if (long v = take(b)) ++n, sum += v;
    p.join();
    r.join();
    return sum == 500500 && allocations == std::atol(argv[1]) ? 0 : 1;
}
