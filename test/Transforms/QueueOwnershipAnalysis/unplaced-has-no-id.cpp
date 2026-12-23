// The push in put() acts on @a, and through a pointer the analysis cannot
// follow on @b too. It must not carry @a's number: the passes after read
// one number as the one queue the operation acts on, and took @a's
// implementation, the ring its declaration asks for, for the operation's.
// The progress check then called put() wait-free, which on @b it is not.
// The push in only() acts on @a alone, and keeps the number.
//
// RUN: %clangxx -std=c++17 -I%shim -fclangir -emit-cir %s -o %t.cir
// RUN: wtc-opt %t.cir --lift-cir-to-wtc --queue-ownership-analysis --wtc-specialize 2>/dev/null | FileCheck %s
// Both are refused, since a push may allocate; the levels are in the remarks.
// RUN: not wtc-opt %t.cir --lift-cir-to-wtc --queue-ownership-analysis --wtc-specialize --wtc-check-progress -o /dev/null 2>&1 | FileCheck %s --check-prefix=PROGRESS
//
// CHECK-LABEL: cir.func{{.*}} @_Z3putPN3wtc5queueI4itemEEl
// CHECK-NOT: queue_id
// CHECK: "wtc.queue_push"({{.*}}) <{{{.*}}impl = #wtc.impl<generic>
// CHECK-NOT: queue_id
// CHECK-LABEL: cir.func{{.*}} @_Z4onlyl
// CHECK: "wtc.queue_push"({{.*}}) <{{{.*}}impl = #wtc.impl<spsc>, queue_id = 0
//
// PROGRESS: put(wtc::queue<item>*, long): lock-free
// PROGRESS: only(long): wait-free

#include "queue.hpp"
#include "progress.hpp"

#include <cstdio>

struct item { long v; };

wtc::queue<item> a(wtc::topology::spsc);
wtc::queue<item> b;

WTC_LOCK_FREE void put(wtc::queue<item>* q, long v) {
    item i{v};
    q->push(i);
}
WTC_LOCK_FREE void only(long v) {
    item i{v};
    a.push(i);
}

int main() {
    char text[32];
    void* hidden = nullptr;
    std::snprintf(text, sizeof text, "%p", static_cast<void*>(&b));
    std::sscanf(text, "%p", &hidden);
    put(&a, 1);
    only(2);
    put(static_cast<wtc::queue<item>*>(hidden), 3);
}
