// The element of a pop that only borrows is in the consumer's own frame, so
// nothing that becomes of the queue afterwards reaches it. The queue is
// deleted by another thread, which the consumer tells that it has popped;
// by a temporary of the statement that pops, whose destructor runs while the
// element is still in use; by the element of another queue, the last owner
// of this one, which a pop writes over; and it is popped again. While the
// element was lent in the ring, the first and the third had to be refused,
// the second read freed memory, and the last was refused although nothing is
// wrong with it.
//
// RUN: %wtc_cc -O1 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe
// RUN: %wtc_cc -O2 -DWTC_CHECK %s -o %t.check.exe 2>&1 | FileCheck %s
// RUN: %t.check.exe
// RUN: %if tsan %{ %wtc_cc --tsan -O1 -g %s -o %t.tsan.exe 2>&1 | FileCheck %s %}
// RUN: %if tsan %{ env TSAN_OPTIONS=halt_on_error=1:symbolize=0 %t.tsan.exe %}
//
// CHECK-COUNT-4: constructor tag rewritten to spsc_inline

#include "queue.hpp"
#include "thread.hpp"

#include <atomic>
#include <cstdio>
#include <malloc.h>
#include <memory>

template <int kCase>
struct item { long v, pad[15]; };
template <int kCase>
using items = wtc::queue<item<kCase>>;

static int wrong = 0;
template <int kCase>
static void push_seven(items<kCase>& q) {
    item<kCase> i{};
    i.v = i.pad[14] = 7;
    q.push(i);
}
static void expect_seven(int which, long first, long last) {
    if (first == 7 && last == 7) return;
    std::printf("case %d: %ld %ld\n", which, first, last);
    ++wrong;
}

static items<1>* shared;
static std::atomic<bool> popped{false}, deleted{false};
static void consume() {
    auto e = shared->try_pop();
    popped = true;
    while (!deleted) std::this_thread::yield();
    expect_seven(1, e->v, e->pad[14]);
}
static void by_another_thread() {
    shared = new items<1>;
    push_seven(*shared);
    std::thread t = wtc::spawn(consume);
    while (!popped) std::this_thread::yield();
    delete shared;
    deleted = true;
    t.join();
}

struct channel { items<2> in; };
static channel* leased;
struct lease {
    ~lease() { delete leased; }
    channel* operator->() { return leased; }
};
static void by_a_temporary() {
    leased = new channel;
    push_seven(leased->in);
    auto e = lease()->in.try_pop();
    expect_seven(2, e->v, e->pad[14]);
}

struct session {
    items<3>* in;
    ~session() { delete in; }
};
static wtc::queue<std::shared_ptr<session>> sessions;
static void by_another_queue() {
    auto* in = new items<3>;
    push_seven(*in);
    auto now = std::make_shared<session>();
    now->in = in;
    sessions.push(nullptr);
    auto e = in->try_pop();
    sessions.try_pop(now);
    expect_seven(3, e->v, e->pad[14]);
}

static items<4> twice;
static void popped_again() {
    for (long i = 0; i < 2; ++i) twice.push({7 - i, {}});
    auto a = twice.try_pop();
    auto b = twice.try_pop();
    expect_seven(4, a->v, b->v + 1);
}

int main() {
    mallopt(M_PERTURB, 165);  // freed memory does not keep its bytes
    by_another_thread();
    by_a_temporary();
    by_another_queue();
    popped_again();
    return wrong;
}
