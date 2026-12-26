// The room a borrowed pop moves its element into. It is as aligned as the
// element asks and the element's own move builds it there (moved); a goto
// that leaves the shared_ptr's scope and comes back finds the same room,
// whose element is over (again); a function that setjmp may return to twice
// gets none, since a longjmp may undo what was written to a local variable,
// and not what was written to the heap (jumped); nor does an element too big
// for a frame, or two pops that build the same shared_ptr (either). The tag
// may be the program's own, and what it keeps is then its own too (kept).
//
// RUN: %wtc_cc -O0 %s -o %t.O0.exe 2>&1 | FileCheck %s
// RUN: %t.O0.exe
// RUN: %wtc_cc -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe
//
// CHECK-DAG: queue @moved: every pop only borrows
// CHECK-DAG: queue @again: every pop only borrows
// CHECK-DAG: queue @big: every pop only borrows
// CHECK-DAG: queue @jumped: not borrowed: a longjmp may come back to the function that holds the element
// CHECK-DAG: queue @either: not borrowed: the popped shared_ptr is used by wtc.queue_pop
// CHECK-DAG: every pop borrows, but this element type cannot be held inline; plain spsc

#include "queue.hpp"

#include <csetjmp>
#include <cstdint>
#include <cstdio>

static int wrong = 0;
static void expect(const char* what, long got, long want) {
    if (got == want) return;
    std::printf("%s: %ld, not %ld\n", what, got, want);
    ++wrong;
}

static long misaligned = 0, moves = 0;
struct alignas(256) wide {
    long v;
    explicit wide(long v) : v(v) {}
    wide(wide&& o) noexcept : v(o.v) {
        o.v = -1;
        ++moves;
        if (reinterpret_cast<std::uintptr_t>(this) % 256) ++misaligned;
    }
    wide& operator=(wide&&) = default;
};
struct small { long v; };
struct large { long v, pad[128]; };

wtc::queue<wide> moved;
wtc::queue<small> again, jumped, either;
wtc::queue<large> big;
wtc::queue<small> kept(wtc::topology::spsc_inline);

static long repeat() {
    long sum = 0;
top: {
    auto e = again.try_pop();
    if (e) {
        sum = sum * 10 + e->v;
        goto top;
    }
}
    return sum;
}

static std::jmp_buf back;
[[gnu::noinline]] static void jump() { std::longjmp(back, 1); }
static long write_and_jump() {
    auto e = jumped.try_pop();
    if (!e) return -1;
    const long n = e->v;
    if (setjmp(back) == 0) {
        e->v = n + 1;
        jump();
    }
    return e->v;
}

static long one_of(bool first) {
    auto e = first ? either.try_pop() : either.try_pop();
    return e->v;
}

int main() {
    moved.push(wide(7));
    const long before = moves;
    {
        auto e = moved.try_pop();
        expect("moved", e->v, 7);
    }
    expect("moves in the pop", moves - before, 1);
    expect("misaligned", misaligned, 0);

    for (long i = 1; i <= 3; ++i) again.push(small{i});
    expect("again", repeat(), 123);

    jumped.push(small{6});
    expect("jumped", write_and_jump(), 7);

    either.push(small{7});
    expect("either", one_of(moves > 100), 7);

    big.push(large{7, {}});
    {
        auto e = big.try_pop();
        expect("big", e->v, 7);
    }
    expect("big's tag", static_cast<int>(big.tag()), static_cast<int>(wtc::topology::spsc));

    kept.push(small{1});
    kept.push(small{2});
    std::shared_ptr<small> a = kept.try_pop(), b;
    b = a;
    a = kept.try_pop();
    expect("kept", b->v * 10 + a->v, 12);
    return wrong;
}
