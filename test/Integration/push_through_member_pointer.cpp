// A push called through a pointer to member, kept by std::mem_fn or handed
// to std::thread, is a call the lift does not see: the queue has two
// producers and the analysis counted one. Taking the address of a queue
// operation now makes every queue of its type unknown, and a topology the
// program declares for one can no longer be verified (DECLARED).
//
// RUN: %wtc_cc -O1 %s -o %t.exe 2>&1 | FileCheck %s --check-prefix=BUILD
// RUN: %t.exe | FileCheck %s
// RUN: %wtc_cc -O1 -DTHREAD %s -o %t.thread.exe 2>&1 | FileCheck %s --check-prefix=BUILD
// RUN: %t.thread.exe | FileCheck %s
// RUN: %wtc_cc -O1 -DDECLARED %s -o %t.declared.exe 2>&1 | FileCheck %s --check-prefix=DECLARED
//
// BUILD: is taken, and calls through it are not counted; every queue of its type is now unknown
// BUILD: remark: wtc: queue @q: unknown
// BUILD-NOT: rewritten
// DECLARED-NOT: verified
// CHECK: sum 200000

#include "queue.hpp"
#include "thread.hpp"

#include <cstdio>
#include <functional>
#include <thread>

#ifdef DECLARED
wtc::queue<int> q{wtc::topology::spsc};
#else
wtc::queue<int> q;
#endif

using push_fn = void (wtc::queue<int>::*)(const int &);
constexpr push_fn kPush = &wtc::queue<int>::push;

static void produce() { for (int i = 0; i < 100000; ++i) q.push(1); }

#ifdef THREAD
static int one = 1;
static void elsewhere() { for (int i = 0; i < 100000; i += 1000) { std::thread t(kPush, &q, std::cref(one)); t.join(); } }
constexpr int kElsewhere = 100;
#else
static void elsewhere() { auto push = std::mem_fn(kPush); for (int i = 0; i < 100000; ++i) push(q, 1); }
constexpr int kElsewhere = 100000;
#endif

int main() {
    auto a = wtc::spawn(produce);
    auto b = wtc::spawn(elsewhere);
    int sum = 0;
    while (sum < 100000 + kElsewhere)
        if (q.try_pop()) ++sum;
    a.join();
    b.join();
    std::printf("sum %d\n", sum + 100000 - kElsewhere);
}
