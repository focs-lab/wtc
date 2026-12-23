// A queue's address is copied with memcpy into memory malloc returned,
// which the program then takes for a struct: the struct's field holds it,
// and no store to the field says so. A load of the field was resolved from
// the stores in sight, to another queue, and this one, with two producers,
// became the single-producer ring. Every field of the copied pointer's type
// may hold it now.
//
// RUN: %wtc_cc -std=c++20 -O1 %s -o %t.exe 2>&1 | FileCheck %s --check-prefix=BUILD
// RUN: %t.exe | FileCheck %s
//
// BUILD: queue access is unresolvable
// BUILD: remark: wtc: queue @q2: unknown
// BUILD-NOT: rewritten
// CHECK: got 300000

#include "queue.hpp"
#include "thread.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>

struct holder { wtc::queue<int> *q; };

wtc::queue<int> q1, q2;
holder a;
holder *b;

static void push_a() { for (int i = 0; i < 100000; ++i) a.q->push(i); }
static void push_b() { for (int i = 0; i < 100000; ++i) b->q->push(i); }

int main() {
    a.q = &q1;
    void *raw = std::malloc(sizeof(holder));
    wtc::queue<int> *p = &q2;
    std::memcpy(raw, &p, sizeof p);
    b = static_cast<holder *>(raw);
    auto t1 = wtc::spawn(push_a);
    auto t2 = wtc::spawn(push_b);
    for (int i = 0; i < 100000; ++i) q2.push(i);
    t1.join();
    t2.join();
    int got = 0;
    while (q1.try_pop()) ++got;
    while (q2.try_pop()) ++got;
    std::printf("got %d\n", got);
}
