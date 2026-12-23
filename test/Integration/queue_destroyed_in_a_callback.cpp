// The queue is deleted by a function a library runs -- qsort's comparison,
// std::call_once's (ONCE), a signal's handler (SIGNAL) -- while the element
// it handed out is still used; or by one another file calls by its name
// (EXPORTED), by the program's own stream buffer (STREAM), or by the
// destructor of what was thrown, at the end of the catch (THROWN). A function with no body here was taken to
// run nothing of the program's, so the element was lent, and gone. It may
// run any function whose address is taken; one the library models know to
// call nothing does not stand in the way (KEPT).
//
// RUN: %wtc_cc -O1 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe
// RUN: %wtc_cc -O1 -DONCE %s -o %t.once.exe 2>&1 | FileCheck %s
// RUN: %t.once.exe
// RUN: %wtc_cc -O1 -DSIGNAL %s -o %t.signal.exe 2>&1 | FileCheck %s
// RUN: %t.signal.exe
// RUN: %clangxx -std=c++17 -O1 -c %S/Inputs/queue_destroyed_in_a_callback.cpp -o %t.other.o
// RUN: %wtc_cc -O1 -DEXPORTED %s %t.other.o -o %t.exported.exe 2>&1 | FileCheck %s
// RUN: %t.exported.exe
// RUN: %wtc_cc -O1 -DSTREAM %s -o %t.stream.exe 2>&1 | FileCheck %s
// RUN: %t.stream.exe
// RUN: %wtc_cc -O1 -DTHROWN %s -o %t.thrown.exe 2>&1 | FileCheck %s
// RUN: %t.thrown.exe
// RUN: %wtc_cc -O1 -DKEPT %s -o %t.kept.exe 2>&1 | FileCheck %s --check-prefix=KEPT
// RUN: %t.kept.exe
//
// CHECK: not borrowed: {{a call to .* may pop the same queue|the end of a catch may destroy the queue}} while the element is borrowed
// CHECK: constructor tag rewritten to spsc{{$}}
// KEPT: constructor tag rewritten to spsc_inline

#include "queue.hpp"

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <malloc.h>
#include <mutex>
#include <ostream>
#include <streambuf>

struct item { int v, pad[5]; };
static wtc::queue<item> *q;

static void drop() {
    delete q;
    q = nullptr;
}
static int compare(const void *, const void *) { drop(); return 0; }
static void on_signal(int) { drop(); }
#if defined(EXPORTED)
void tick();
void reset() { drop(); }
#elif defined(STREAM)
struct buffer : std::streambuf {
    int overflow(int c) override { drop(); return c; }
};
#elif defined(THROWN)
struct stop {
    ~stop() { drop(); }
};
#endif

int main() {
#if !defined(KEPT)
    mallopt(M_PERTURB, 165);   // freed memory does not keep its bytes
#endif
    int pair[2] = {1, 2};
    std::once_flag once;
    q = new wtc::queue<item>;
    q->push(item{7, {}});
    auto e = q->try_pop();
#if defined(ONCE)
    std::call_once(once, drop);
#elif defined(SIGNAL)
    std::signal(SIGUSR1, on_signal);
    std::raise(SIGUSR1);
#elif defined(EXPORTED)
    tick();
#elif defined(STREAM)
    buffer b;
    std::ostream os(&b);
    os << 'x';
#elif defined(THROWN)
    try { throw stop(); } catch (const stop &) {}
#elif defined(KEPT)
    std::printf("%d\n", pair[0]);
    if (e->v == 0) std::abort();
#else
    std::qsort(pair, 2, sizeof(int), compare);
#endif
    (void)once, (void)compare, (void)on_signal;
    return e->v == 7 ? 0 : 1;
}
