// A queue proved to run the ring is pushed to and popped from through the
// shim's entry points for it, inlined where they are called; a queue that
// is not keeps the shim's push and try_pop. @s is spsc_inline, @c spsc (a
// std::string has a destructor to run), @g mpsc, which has no entry points.
//
// The two operations of `both` act on @d, which declares its tag, and on
// @u, which is general-purpose and which they reach through a pointer the
// analysis cannot follow: they carry neither queue's implementation.
//
// RUN: %wtc_cc -O2 --keep %t.dir %s -o %t.exe
// RUN: FileCheck %s --check-prefix=CIR < %t.dir/ring_entry_points.wtc.cir
// RUN: %t.exe | FileCheck %s
// The entry points nothing calls are not kept, and the called ones are
// inlined: none is left as a function.
// RUN: llvm-nm %t.exe | FileCheck %s --check-prefix=NM
// RUN: %wtc_cc -O2 -DWTC_CHECK %s -o %t.check.exe
// RUN: %t.check.exe | FileCheck %s
// RUN: %if tsan %{ %wtc_cc --tsan -O1 -g %s -o %t.tsan.exe %}
// RUN: %if tsan %{ env TSAN_OPTIONS=halt_on_error=1:symbolize=0 %t.tsan.exe 2>&1 | FileCheck %s --check-prefixes=TSAN,CHECK %}
//
// CIR-LABEL: cir.func{{.*}} @_Z4bothPN3wtc5queueI4itemEEl
// CIR: cir.call @_ZN3wtc5queueI4itemE4pushERKS1_
// CIR: cir.call @_ZN3wtc5queueI4itemE7try_popERS1_
// CIR-LABEL: cir.func{{.*}} @_Z7producev
// CIR: cir.call @_ZN3wtc5queueI6recordE9push_ringERKS1_
// CIR: cir.call @_ZN3wtc5queueI7messageE9push_ringEOS1_
// CIR-LABEL: cir.func{{.*}} @_Z7consumev
// CIR: cir.call @_ZN3wtc5queueI6recordE12try_pop_ringERNS2_5frameE
// CIR: cir.call @_ZN3wtc5queueI7messageE12try_pop_ringERS1_
// CIR-LABEL: cir.func{{.*}} @_Z4givev
// CIR: cir.call @_ZN3wtc5queueI5shareE4pushERKS1_
//
// NM-NOT: {{ _ZN3wtc5queueI.*(push|pop)_ring}}
//
// TSAN-NOT: ThreadSanitizer
// CHECK: sum 19999900000 chars 600000 shared 40000 both 1 2 tags 2 1 3

#include "queue.hpp"
#include "thread.hpp"

#include <cstdio>
#include <string>

struct item { long v; };
struct record { long v; long pad[7]; };
struct message { std::string text; };
struct share { long v; };

wtc::queue<record> s;
wtc::queue<message> c;
wtc::queue<share> g;
wtc::queue<item> d(wtc::topology::spsc);
wtc::queue<item> u;

constexpr long kCount = 200000;
long sum = 0, chars = 0;

[[gnu::noinline]] long both(wtc::queue<item>* q, long v) {
    item i{v};
    q->push(i);
    item out{-1};
    q->try_pop(out);
    return out.v;
}

void produce() {
    for (long i = 0; i < kCount; ++i) {
        record r{i, {}};
        s.push(r);
        message m{"abc"};
        c.push(std::move(m));
    }
}

void consume() {
    message m;
    for (long got = 0, text = 0; got < kCount || text < kCount;) {
        if (auto p = s.try_pop()) {
            sum += p->v;
            ++got;
        }
        if (c.try_pop(m)) {
            chars += static_cast<long>(m.text.size());
            ++text;
        }
    }
}

void give() {
    for (long i = 0; i < 20000; ++i) {
        share one{1};
        g.push(one);
    }
}

int main() {
    std::thread a = wtc::spawn(produce);
    std::thread b = wtc::spawn(consume);
    std::thread x = wtc::spawn(give);
    std::thread y = wtc::spawn(give);
    long shared = 0;
    for (long got = 0; got < 40000;)
        if (auto p = g.try_pop()) {
            shared += p->v;
            ++got;
        }
    a.join();
    b.join();
    x.join();
    y.join();

    char text[32];
    void* hidden = nullptr;
    std::snprintf(text, sizeof text, "%p", static_cast<void*>(&u));
    std::sscanf(text, "%p", &hidden);
    const long first = both(&d, 1), second = both(static_cast<wtc::queue<item>*>(hidden), 2);

    std::printf("sum %ld chars %ld shared %ld both %ld %ld tags %d %d %d\n", sum, chars, shared, first, second,
                static_cast<int>(s.tag()), static_cast<int>(c.tag()), static_cast<int>(g.tag()));
}
