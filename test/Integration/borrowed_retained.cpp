// A consumer that keeps a copy of what it pops is not a borrower, so the
// compiler leaves its queue plain spsc and the program is correct. A program
// that sets spsc_inline itself gets the same: only a proved pop puts its
// element into the consumer's frame, whatever the tag, and a compiler that
// proves nothing puts none there.
//
// RUN: %wtc_cc %s -o %t.exe 2>&1 | FileCheck %s --check-prefix=PASSES
// RUN: %t.exe | FileCheck %s
// RUN: %if tsan %{ %wtc_cc --tsan -O1 -g %s -o %t.tsan.exe 2>&1 | FileCheck %s --check-prefix=PASSES %}
// RUN: %if tsan %{ env TSAN_OPTIONS=halt_on_error=1:symbolize=0 %t.tsan.exe 2>&1 | FileCheck %s --check-prefixes=TSAN,CHECK %}
// RUN: %wtc_cc -DDECLARE_INLINE %s -o %t.declared.exe
// RUN: %t.declared.exe | FileCheck %s --check-prefix=DECLARED
// RUN: %clangxx -std=c++17 -I%shim -DWTC_CHECK -DDECLARE_INLINE %s -o %t.plain.exe -pthread
// RUN: %t.plain.exe | FileCheck %s --check-prefix=DECLARED
//
// PASSES: queue @q: not borrowed: the popped shared_ptr is passed to std::shared_ptr<record>::operator=
// PASSES: tag rewritten to spsc{{$}}
// TSAN-NOT: ThreadSanitizer
// CHECK: tag spsc last 999
// DECLARED: tag other last 999

#include "queue.hpp"
#include "thread.hpp"

#include <cstdio>
#include <memory>

struct record {
    long seq;
};

#if defined(DECLARE_INLINE)
wtc::queue<record> q(wtc::topology::spsc_inline);
#else
wtc::queue<record> q;
#endif
std::shared_ptr<record> last;

void produce() {
    for (long i = 0; i < 1000; ++i) q.push(record{i});
}

void consume() {
    for (int got = 0; got < 1000;) {
        auto p = q.try_pop();
        if (!p) continue;
        last = p;
        ++got;
    }
}

int main() {
    std::thread a = wtc::spawn(produce);
    std::thread b = wtc::spawn(consume);
    a.join();
    b.join();
    std::printf("tag %s last %ld\n", q.tag() == wtc::topology::spsc ? "spsc" : "other", last->seq);
    return 0;
}
