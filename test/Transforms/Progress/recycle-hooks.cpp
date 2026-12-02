// The recycling hooks of a bounded queue of pointers answer for
// themselves (Transforms/Blocking.h), in the check and in the composition
// of a path's progress. A take and a give are accepted where a function is
// declared lock-free or wait-free, each wait-free in at most three steps,
// although their bodies, on an empty or a full pool, report a broken
// contract with fprintf and end the program. A fill, which builds the pool
// with the allocator, is refused.
//
// RUN: %clangxx -std=c++17 -I%shim -fclangir -emit-cir %s -o %t.cir
// RUN: not wtc-opt %t.cir --lift-cir-to-wtc --queue-ownership-analysis --wtc-specialize --wtc-check-progress -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --implicit-check-not="error: wtc: only_" --implicit-check-not="error: wtc: take_wait_free" \
// RUN:     --implicit-check-not=exhausted --implicit-check-not=overfull
//
// CHECK-DAG: remark: wtc: only_take() is declared lock-free: nothing it reaches blocks
// CHECK-DAG: remark: wtc: only_take(): wait-free, at most 3 steps
// CHECK-DAG: remark: wtc: only_give(void*) is declared lock-free: nothing it reaches blocks
// CHECK-DAG: remark: wtc: only_give(void*): wait-free, at most 3 steps
// CHECK-DAG: remark: wtc: take_wait_free() is declared wait-free: it is
// CHECK-DAG: remark: wtc: take_wait_free(): wait-free, at most 3 steps
// CHECK-DAG: error: wtc: fill_pool() is declared lock-free but can block
// CHECK-DAG: note: which builds a queue's recycling pool, which calls the allocator
// CHECK-DAG: remark: wtc: fill_pool(): blocking (deadlock-free); allocates (may)

#include "bounded.hpp"
#include "progress.hpp"

struct msg {
    long a, b;
};

wtc::bounded<msg *> q(wtc::topology::spsc_settled, 64, false, wtc::rt::wait_policy::spin);

WTC_LOCK_FREE void *only_take() { return q.recycle_take(sizeof(msg)); }
WTC_LOCK_FREE void only_give(void *p) { q.recycle_give(p); }
WTC_WAIT_FREE void *take_wait_free() { return q.recycle_take(sizeof(msg)); }
WTC_LOCK_FREE void fill_pool() { q.recycle_fill(sizeof(msg), 2, 2); }

int main() {
    fill_pool();
    only_give(only_take());
    only_give(take_wait_free());
}
