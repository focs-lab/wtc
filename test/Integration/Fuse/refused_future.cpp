// A consumer that waits for a future, which its producer fulfils after the push.
//
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
//
// CHECK: error: wtc: fuse: the consumer of queue @q cannot be fused: its consumer waits in std::__atomic_futex_unsigned_base::_M_futex_wait_until

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <future>
Ring<int, 64> q;
std::promise<int> word;
long s;
int main() {
    std::thread consumer([said = word.get_future()]() mutable {
        int v;
        while (!q.pop(v));
        s = v + said.get();
    });
    while (!q.push(1));
    word.set_value(2);
    consumer.join();
    printf("%ld\n", s);
}
