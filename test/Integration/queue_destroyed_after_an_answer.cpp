// The consumer pops the last element, says so, and goes on reading it; the
// thread that waited for the word deletes the queue. The element is the
// consumer's own as the program is written; lent, it was gone. An element is
// lent only if the queue is destroyed on the thread that pops, or after a
// join and before no other: (JOINED) deletes it then, in a function called
// after the join. A join that follows says that another thread was still
// running (OTHER joins the wrong one first; CLOSE leaves the right one to a
// destructor its caller runs), and a thread let go says it always
// (DETACHED; AT_EXIT, where the queue is static and goes when main has
// returned). The consumer may be main, and the owner a started thread
// (MAIN_READS).
//
// RUN: %wtc_cc -O1 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe
// RUN: %wtc_cc -O1 -DDETACHED %s -o %t.detached.exe 2>&1 | FileCheck %s
// RUN: %t.detached.exe
// RUN: %wtc_cc -O1 -DOTHER %s -o %t.other.exe 2>&1 | FileCheck %s
// RUN: %t.other.exe
// RUN: %wtc_cc -O1 -DCLOSE %s -o %t.close.exe 2>&1 | FileCheck %s
// RUN: %t.close.exe
// RUN: %wtc_cc -O1 -DMAIN_READS %s -o %t.main.exe 2>&1 | FileCheck %s
// RUN: %t.main.exe
// RUN: %wtc_cc -O1 -DAT_EXIT %s -o %t.exit.exe 2>&1 | FileCheck %s --check-prefix=AT-EXIT
// RUN: %t.exit.exe
// RUN: %wtc_cc -O1 -DJOINED %s -o %t.joined.exe 2>&1 | FileCheck %s --check-prefix=JOINED
// RUN: %t.joined.exe
//
// CHECK: not borrowed: the queue may be destroyed by another thread while the element is borrowed
// CHECK: constructor tag rewritten to spsc{{$}}
// AT-EXIT: not borrowed: the queue may be destroyed at the program's end while the element is borrowed
// AT-EXIT: constructor tag rewritten to spsc{{$}}
// JOINED: constructor tag rewritten to spsc_inline

#include "queue.hpp"
#include "thread.hpp"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <malloc.h>
#include <thread>

struct item { long v, pad[15]; };
static std::atomic<bool> popped{false}, read_again{false};
static std::atomic<int> wrong{0};

static wtc::queue<item> *q;

static void consume() {
    for (;;)
        if (auto e = q->try_pop()) {
            popped = true;
#if !defined(JOINED)
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
#endif
            if (e->v != 7 || e->pad[14] != 7) ++wrong;
            read_again = true;
            return;
        }
}

[[maybe_unused]] static void idle() {}
[[maybe_unused]] static void drop() { delete q; }
[[maybe_unused]] static void push_seven() {
    item i{};
    i.v = i.pad[14] = 7;
    q->push(i);
}
static void wait_for(const std::atomic<bool> &word) {
    while (!word) std::this_thread::yield();
}

#if defined(CLOSE)
struct client {
    std::thread producer, consumer;
    void open() {
        q = new wtc::queue<item>;
        producer = std::thread(push_seven);
        consumer = std::thread(consume);
    }
    void close() {
        producer.join();
        wait_for(popped);
        delete q;
    }
    ~client() { consumer.join(); }
};
#elif defined(MAIN_READS)
static std::atomic<bool> made{false};
static void own() {
    q = new wtc::queue<item>;
    made = true;
    push_seven();
    wait_for(popped);
    delete q;
}
#elif defined(AT_EXIT)
// Destroyed after the queue, which is built after it.
struct last {
    ~last() {
        wait_for(read_again);
        if (wrong) std::_Exit(1);
    }
};
static last checks;
static wtc::queue<item> at_exit;
static void consume_static() {
    for (;;)
        if (auto e = at_exit.try_pop()) {
            popped = true;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            if (e->v != 7 || e->pad[14] != 7) ++wrong;
            read_again = true;
            return;
        }
}
#endif

int main() {
    mallopt(M_PERTURB, 165);   // freed memory does not keep its bytes
#if defined(CLOSE)
    {
        client c;
        c.open();
        c.close();
    }
#elif defined(MAIN_READS)
    auto owner = wtc::spawn(own);
    wait_for(made);
    consume();
    owner.join();
#elif defined(AT_EXIT)
    auto consumer = wtc::spawn(consume_static);
    consumer.detach();
    item i{};
    i.v = i.pad[14] = 7;
    at_exit.push(i);
    wait_for(popped);
#else
    q = new wtc::queue<item>;
    auto consumer = wtc::spawn(consume);
    push_seven();
#if defined(JOINED)
    consumer.join();
    drop();
#else
#if defined(OTHER)
    auto other = wtc::spawn(idle);
    other.join();
#endif
    wait_for(popped);
    delete q;
#if defined(DETACHED)
    consumer.detach();
    wait_for(read_again);
#else
    consumer.join();
#endif
#endif
#endif
    return wrong;
}
