// The queue's address reaches another file from inside a function whose
// name is the standard library's -- std::make_unique calls the program's
// constructor -- or from the initialiser of a static (STATIC). Calls made
// there were not looked at, whoever they called, and the queue was
// specialised to the single-producer ring while the other file pushed too.
// What exempts a call is now the function called, not the one it is in.
//
// RUN: %clangxx -std=c++17 -I%shim -O1 -c %S/Inputs/escape_in_library_template_other.cpp -o %t.other.o
// RUN: %wtc_cc -O1 %s %t.other.o -o %t.exe 2>&1 | FileCheck %s --check-prefixes=BUILD,UNIQUE
// RUN: %t.exe | FileCheck %s
// RUN: %wtc_cc -O1 -DSTATIC %s %t.other.o -o %t.static.exe 2>&1 | FileCheck %s --check-prefixes=BUILD,STATIC
// RUN: %t.static.exe | FileCheck %s
//
// UNIQUE: a queue escapes this translation unit ({{.*}} hands a value that may point to it to client::client(wtc::queue<int>*), which has no body here
// STATIC: a queue escapes this translation unit ({{.*}} hands a value that may point to it to push_elsewhere(wtc::queue<int>*), which has no body here
// BUILD: remark: wtc: queue @_ZL1q: unknown
// BUILD-NOT: rewritten
// CHECK: got 200000

#include "Inputs/escape_in_library_template.h"

#include <cstdio>
#include <memory>

static wtc::queue<int> q;
#ifdef STATIC
static std::thread *other = push_elsewhere(&q);
#endif

int main() {
#ifndef STATIC
    auto c = std::make_unique<client>(&q);
    std::thread *other = &c->pusher;
#endif
    for (int i = 0; i < 100000; ++i) q.push(i);
    other->join();
    int got = 0;
    while (q.try_pop()) ++got;
    std::printf("got %d\n", got);
}
