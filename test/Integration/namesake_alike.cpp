// Two files with a type of one name and the same fields each, in an unnamed
// namespace and in a static function, whose constructors differ. Linked they
// were one type, and the second file's pushes and pops ran the first's.
//
// RUN: %wtc_cc -O0 %S/Inputs/namesake_alike.cpp %s -o %t.O0.exe
// RUN: %t.O0.exe
// RUN: %wtc_cc -O2 %S/Inputs/namesake_alike.cpp %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe
//
// CHECK-COUNT-4: specialised: constructor tag rewritten to spsc

#include "queue.hpp"

#include <utility>

// A move, or a copy, multiplies.
namespace {
struct job {
    long v = 0;
    job() = default;
    job(long v) : v(v) {}
    job(job&& o) : v(o.v * 10) {}
    job& operator=(job&&) = default;
};
wtc::queue<job> q;
}

static long local() {
    struct note {
        long v = 0;
        note() = default;
        note(long v) : v(v) {}
        note(const note& o) : v(o.v * 10) {}
        note& operator=(const note&) = default;
    };
    static wtc::queue<note> n;
    const note one{1};
    n.push(one);
    note out;
    n.try_pop(out);
    return out.v;
}

long first_file();

int main() {
    if (first_file() != 2) return 1;
    q.push(job{1});  // moved in and out, how often is the queue's affair
    auto e = q.try_pop();
    if (e->v < 100) return 2;
    return local() == 10 ? 0 : 3;
}
