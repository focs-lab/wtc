// The thread that reads the element destroys the queue itself. No runtime can
// tell that the element is in use then, so it is not lent: the queue goes two
// calls down (BELOW), with a local whose destructor deletes it (LOCAL), with an
// object that holds it, deleted as its base (BASE), with the last shared_ptr to
// something (HANDLE), with an element of another queue (ELEMENT), or on another
// stack the thread goes over to (CONTEXT). A shared_ptr's end was passed over
// before, whatever it ran.
//
// RUN: %wtc_cc -std=c++17 -O1 -DBELOW %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe
// RUN: %wtc_cc -std=c++17 -O1 -DLOCAL %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe
// RUN: %wtc_cc -std=c++17 -O1 -DBASE %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe
// RUN: %wtc_cc -std=c++17 -O1 -DHANDLE %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe
// RUN: %wtc_cc -std=c++17 -O1 -DELEMENT %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe
// RUN: %wtc_cc -std=c++17 -O1 -DCONTEXT %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe
//
// CHECK: @g: not borrowed: {{a call to .* may pop the same queue|the queue may be destroyed}} while the element is borrowed

#include "queue.hpp"

#include <malloc.h>
#include <memory>
#include <ucontext.h>

struct item { long v, pad[15]; };
using queue = wtc::queue<item>;
queue *g;
static void drop() { delete g; }

#if defined(BELOW)
[[gnu::noinline]] static void below() { drop(); }
#elif defined(LOCAL)
struct holder {
    ~holder() { drop(); }
};
#elif defined(BASE)
struct base {
    virtual ~base() = default;
};
struct derived : base {
    ~derived() override { drop(); }
};
#elif defined(HANDLE)
struct last {
    ~last() { drop(); }
};
#elif defined(ELEMENT)
static int ends;
struct last {
    last() = default;
    last(const last &) {}
    ~last() {
        if (++ends == 3) drop();   // the pushed one, the one in the queue, the one popped
    }
};
static wtc::queue<last> others;
#elif defined(CONTEXT)
static ucontext_t here, there;
static char stack[65536];
static void other() {
    drop();
    swapcontext(&there, &here);
}
#endif

[[gnu::noinline]] static long take(void *with) {
    auto e = g->try_pop();
#if defined(BELOW)
    below();
#elif defined(LOCAL)
    { holder h; }
#elif defined(BASE)
    delete static_cast<base *>(with);
#elif defined(HANDLE)
    delete static_cast<std::shared_ptr<last> *>(with);
#elif defined(ELEMENT)
    { auto l = others.try_pop(); }
#elif defined(CONTEXT)
    swapcontext(&here, &there);
#endif
    (void)with;
    return e->v + e->pad[14];
}

int main() {
    mallopt(M_PERTURB, 165);   // freed memory does not keep its bytes
    g = new queue;
    item i{};
    i.v = i.pad[14] = 7;
    g->push(i);
    void *with = nullptr;
#if defined(BASE)
    with = static_cast<base *>(new derived);
#elif defined(HANDLE)
    with = new std::shared_ptr<last>(new last);
#elif defined(ELEMENT)
    others.push(last());
#elif defined(CONTEXT)
    getcontext(&there);
    there.uc_stack.ss_sp = stack;
    there.uc_stack.ss_size = sizeof stack;
    there.uc_link = &here;
    makecontext(&there, other, 0);
#endif
    return take(with) == 14 ? 0 : 1;
}
