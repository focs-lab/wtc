// A WTC_BATCH loop keeps its run of elements in the function's frame. An
// element that asks for more alignment than the stack has did not get it.
//
// RUN: %wtc_cc -O0 %s -o %t.exe 2>&1 | FileCheck %s --check-prefix=REMARK
// RUN: timeout 60 %t.exe | FileCheck %s
//
// REMARK: pushes in this loop batched
// CHECK: sum 39800, misaligned 0

#include "progress.hpp"
#include "queue.hpp"
#include "thread.hpp"

#include <cstdint>
#include <cstdio>

struct alignas(256) wide {
    long v = 0;
    bool off = false;  // whether it, or what it is a copy of, lay askew
    wide() = default;
    wide(const wide& o) : v(o.v) { off = o.off || reinterpret_cast<std::uintptr_t>(this) % 256 != 0; }
    wide& operator=(const wide&) = default;
};

static wtc::queue<wide> q;

// Two producers, since one alone writes its run into the queue itself.
WTC_BATCH static void produce() {
    wide e;
    for (e.v = 0; e.v < 200; ++e.v) q.push(e);
}

int main() {
    std::thread a = wtc::spawn(produce), b = wtc::spawn(produce);
    a.join();
    b.join();
    long sum = 0;
    int misaligned = 0;
    wide e;
    while (q.try_pop(e)) sum += e.v, misaligned += e.off;
    std::printf("sum %ld, misaligned %d\n", sum, misaligned);
    return 0;
}
