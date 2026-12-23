// The queue is kept as a void * and deleted through it, or freed after its
// destructor ran, while the element it handed out is still used. The type
// the destructor's operand is cast from names no queue, and the pop was
// taken to lend an element of a queue that lives on. A destructor's own
// type decides now, and memory of no type in sight may be the queue's.
// A queue built in the scope that holds its element, and destroyed nowhere,
// is lent (KEPT).
//
// RUN: %wtc_cc -O1 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe
// RUN: %wtc_cc -O1 -DFREED %s -o %t.freed.exe 2>&1 | FileCheck %s
// RUN: %t.freed.exe
// RUN: %wtc_cc -O1 -DKEPT %s -o %t.kept.exe 2>&1 | FileCheck %s --check-prefix=KEPT
// RUN: %t.kept.exe
//
// CHECK: not borrowed: {{the queue may be destroyed|a call to .* may pop the same queue}} while the element is borrowed
// CHECK: constructor tag rewritten to spsc{{$}}
// KEPT: constructor tag rewritten to spsc_inline

#include "queue.hpp"

#include <cstdlib>
#include <malloc.h>
#include <new>

struct item { int v, pad[5]; };
using items = wtc::queue<item>;

#if defined(FREED)
static void drop(void *p) { std::free(p); }
#endif

int main() {
    mallopt(M_PERTURB, 165);   // freed memory does not keep its bytes
#if defined(KEPT)
    items *q = new items;
    q->push(item{7, {}});
    auto e = q->try_pop();
#elif defined(FREED)
    items *q = new (std::aligned_alloc(alignof(items), sizeof(items))) items;
    q->push(item{7, {}});
    auto e = q->try_pop();
    drop(q);
#else
    void *handle = new items;
    static_cast<items *>(handle)->push(item{7, {}});
    auto e = static_cast<items *>(handle)->try_pop();
    delete static_cast<items *>(handle);
#endif
    return e->v == 7 ? 0 : 1;
}
