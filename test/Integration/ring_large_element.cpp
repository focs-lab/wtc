// An element larger than a thread's stack, kept in globals and in the
// queue. The program never has one on the stack, and the ring's entry
// points, inlined into it, must not put one there: they hand a queue that
// runs something else a copy of the element, which takes its room in the
// caller's frame even when it is not made, so only a small one is copied.
//
// RUN: %wtc_cc -O2 -DSIZE=9000000 -DSTACK=8388608 --keep %t.dir %s -o %t.exe
// RUN: grep 'cir.call @_ZN3wtc5queueI5frameE.*push_ring' %t.dir/ring_large_element.wtc.cir
// RUN: %t.exe | FileCheck %s
// RUN: %wtc_cc -O0 -DSIZE=1000000 -DSTACK=524288 %s -o %t.O0.exe
// RUN: %t.O0.exe | FileCheck %s
//
// CHECK: sum 45

#include "queue.hpp"

#include <cstdio>
#include <pthread.h>

struct frame { long id; char pixels[SIZE]; };

static wtc::queue<frame> q;
static frame in, out;
static long sum;

static void* produce(void*) {
    for (int i = 0; i < 10; ++i) {
        in.id = i;
        q.push(in);
    }
    return nullptr;
}
static void* consume(void*) {
    for (int n = 0; n < 10;)
        if (q.try_pop(out)) {
            sum += out.id;
            ++n;
        }
    return nullptr;
}

int main() {
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, STACK);
    pthread_t p, c;
    if (pthread_create(&p, &a, produce, nullptr) || pthread_create(&c, &a, consume, nullptr)) return 1;
    pthread_join(p, nullptr);
    pthread_join(c, nullptr);
    std::printf("sum %ld\n", sum);
}
