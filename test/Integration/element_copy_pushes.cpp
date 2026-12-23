// The element's own copy constructor pushes to another queue: a push of an
// element runs it on the pushing thread, inside the shim's push, whose body
// the thread walk does not enter. The audit queue has two producers, main
// and the thread, and the analysis counted none; specialised to the
// single-producer ring it lost elements. An operation reached only from
// inside a queue operation now makes every queue of its type unknown.
//
// RUN: %wtc_cc -O1 %s -o %t.exe 2>&1 | FileCheck %s --check-prefix=BUILD
// RUN: %t.exe | FileCheck %s
//
// BUILD: runs inside a queue operation, on threads that are not counted
// BUILD: remark: wtc: queue @audit: unknown
// CHECK: audited 400000 of 400000

#include "queue.hpp"
#include "thread.hpp"

#include <cstdio>

wtc::queue<int> audit;

namespace {
struct item {
    int v;
    explicit item(int v) : v(v) {}
    item(const item &o) : v(o.v) { audit.push(1); }
    item(item &&) = default;
    item &operator=(item &&) = default;
};
}  // namespace

static wtc::queue<item> work;
constexpr int kItems = 200000;

static void produce() {
    item one(1);
    for (int i = 0; i < kItems; ++i) work.push(one);
}

int main() {
    auto t = wtc::spawn(produce);
    produce();
    t.join();
    int audited = 0;
    while (audit.try_pop()) ++audited;
    std::printf("audited %d of %d\n", audited, 2 * kItems);
}
