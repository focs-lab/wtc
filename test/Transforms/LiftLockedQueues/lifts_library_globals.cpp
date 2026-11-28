// (f) A global the system's headers declare for the C library or
// libstdc++, and that no file linked with this one defines or names, is
// one more global of the module: what the program stores in it the
// program reads back, and the escape analysis follows both. Analysed
// field-insensitively, a struct that holds both a FILE * and a pointer to
// the queue puts them in one class (STDOUT), and std::call_once stores the
// address of a closure that reaches the queue in libstdc++'s
// __once_callable (ONCE, as std::promise's state does with itself): until
// 28 Nov 2026 each such global was a root, which the queue's class then
// reached, and neither lifted. They lift. The same globals stay roots
// where the code the pass does not see is the program's: one a linked
// file defines (as its own stdout, which the C library's then yields to)
// or names, and any other global only declared here (USER, a global
// another unit of the program defines).
//
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -DSTDOUT -o %t.stdout.cir
// RUN: wtc-opt %t.stdout.cir --wtc-lift-locked-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s --check-prefix=LIFTS
// RUN: echo stdout > %t.stdout.sym
// RUN: wtc-opt %t.stdout.cir --wtc-lift-locked-queues="rewrite=false defined-elsewhere=%t.stdout.sym" -o /dev/null 2>&1 | FileCheck %s --check-prefix=STDOUT-DEFINED
// RUN: wtc-opt %t.stdout.cir --wtc-lift-locked-queues="rewrite=false named-elsewhere=%t.stdout.sym" -o /dev/null 2>&1 | FileCheck %s --check-prefix=STDOUT-NAMED
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -DONCE -o %t.once.cir
// RUN: wtc-opt %t.once.cir --wtc-lift-locked-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s --check-prefix=LIFTS
// RUN: echo _ZSt15__once_callable > %t.once.sym
// RUN: wtc-opt %t.once.cir --wtc-lift-locked-queues="rewrite=false named-elsewhere=%t.once.sym" -o /dev/null 2>&1 | FileCheck %s --check-prefix=ONCE-NAMED
// RUN: %clangxx -std=c++17 -fclangir -emit-cir %s -DUSER -o %t.user.cir
// RUN: wtc-opt %t.user.cir --wtc-lift-locked-queues=rewrite=false -o /dev/null 2>&1 | FileCheck %s --check-prefix=USER
//
// LIFTS: locked queue q_ in LQ<int> lifts
// LIFTS-NOT: not lifted
// STDOUT-DEFINED: locked queue q_ in LQ<int> not lifted: (f) an object of LQ<int> may be reached by code the pass does not see: the global stdout, which is only declared here, may hold it
// STDOUT-NAMED: locked queue q_ in LQ<int> not lifted: (f) an object of LQ<int> may be reached by code the pass does not see: the global stdout, which a file linked with this one names, may hold it
// ONCE-NAMED: locked queue q_ in LQ<int> not lifted: (f) an object of LQ<int> may be reached by code the pass does not see: the global _ZSt15__once_callable, which a file linked with this one names, may hold it
// USER: locked queue q_ in LQ<int> not lifted: (f) an object of LQ<int> may be reached by code the pass does not see: the global shared, which is only declared here, may hold it

#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <queue>

template <class T> class LQ {
    std::queue<T> q_;
    std::mutex m_;
    std::condition_variable cv_;

public:
    void push(T v) {
        { std::lock_guard<std::mutex> l(m_); q_.push(std::move(v)); }
        cv_.notify_one();
    }
    void pop(T& out) {
        std::unique_lock<std::mutex> l(m_);
        cv_.wait(l, [&] { return !q_.empty(); });
        out = std::move(q_.front());
        q_.pop();
    }
};

#if defined(STDOUT)
// The stream and the queue, one class with each other.
struct Sink {
    std::FILE* out;
    LQ<int>* q;
};
#elif defined(ONCE)
static std::once_flag started;
#elif defined(USER)
struct Sink {
    LQ<int>* q;
};
extern Sink shared;
#endif

int main() {
    LQ<int> q;
#if defined(STDOUT)
    Sink s{stdout, &q};
    s.q->push(1);
#elif defined(ONCE)
    std::call_once(started, [&q] { q.push(1); });
#elif defined(USER)
    shared.q = &q;
    shared.q->push(1);
#endif
    int v;
    q.pop(v);
#if defined(STDOUT)
    std::fprintf(s.out, "%d\n", v);
#endif
    return v;
}
