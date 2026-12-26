// Pops written one after another each have room for an element in the frame,
// although no two elements live at once. Fourteen of 1000 bytes ran over the
// smallest stack a thread may have. Past 1 KiB a function's pops allocate.
//
// RUN: %wtc_cc -O0 %s -o %t.O0.exe 2>&1 | FileCheck %s
// RUN: %t.O0.exe
// RUN: %wtc_cc -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe
//
// CHECK: queue @q: every pop only borrows its element (14 pops)
// CHECK-COUNT-13: this pop allocates its element: the function's other pops leave 24 bytes of its frame, and it needs 1000
// CHECK-NOT: this pop allocates

#include "queue.hpp"

#include <climits>
#include <pthread.h>

struct sample { long v, pad[124]; };
static_assert(sizeof(sample) == 1000);

wtc::queue<sample> q;
static long sum = 0;

#define POP if (auto e = q.try_pop()) sum += e->v;
static void* consume(void*) {
    POP POP POP POP POP POP POP
    POP POP POP POP POP POP POP
    return nullptr;
}

int main() {
    for (long i = 1; i <= 14; ++i) q.push(sample{i, {}});
    pthread_attr_t small;
    pthread_attr_init(&small);
    if (pthread_attr_setstacksize(&small, PTHREAD_STACK_MIN)) return 2;
    pthread_t t;
    if (pthread_create(&t, &small, consume, nullptr)) return 3;
    pthread_join(t, nullptr);
    return sum == 105 ? 0 : 1;
}
