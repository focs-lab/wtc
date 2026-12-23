// A file compiled with -c hands its queue out as a void *, returned from a
// function or kept in an atomic global (PUBLISHED). The escape was judged
// by the type that left, which names no queue, and the queue became the
// single consumer's while the other file popped on two threads. It is
// judged by what the value carries now.
//
// RUN: %wtc_cc -O1 -c %s -o %t.o 2>&1 | FileCheck %s --check-prefixes=BUILD,RETURNED
// RUN: %clangxx -std=c++17 -I%shim -O1 %S/Inputs/opaque_handle_main.cpp %t.o -o %t.exe -pthread
// RUN: %t.exe | FileCheck %s
// RUN: %wtc_cc -O1 -DPUBLISHED -c %s -o %t.pub.o 2>&1 | FileCheck %s --check-prefixes=BUILD,PUBLISHED
// RUN: %clangxx -std=c++17 -I%shim -O1 -DPUBLISHED %S/Inputs/opaque_handle_main.cpp %t.pub.o -o %t.pub.exe -pthread
// RUN: %t.pub.exe | FileCheck %s
//
// RETURNED: a queue escapes this translation unit (another file of the program may name start, which may be handed it or hand it back
// PUBLISHED: a queue escapes this translation unit (the global published, which another file of the program may name, may hold it
// BUILD-NOT: rewritten
// CHECK: got 200000

#include "queue.hpp"
#include "thread.hpp"

#include <atomic>

static void produce(void *q) { for (int i = 0; i < 200000; ++i) static_cast<wtc::queue<int> *>(q)->push(i); }

#ifdef PUBLISHED
std::atomic<void *> published;
extern "C" void start() {
    auto *q = new wtc::queue<int>;
    wtc::spawn(produce, q).detach();
    published.store(q);
}
#else
extern "C" void *start() {
    auto *q = new wtc::queue<int>;
    wtc::spawn(produce, q).detach();
    return q;
}
#endif
