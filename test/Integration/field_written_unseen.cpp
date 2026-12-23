// A pointer to a queue in a field, written where no store to the field shows
// it: by a thread, through the void * it is started with (the default);
// through the pointer malloc returned (RAW); through a buffer the object was
// made in (BUFFER); by std::swap on the raw storage (SWAP); through what
// memset hands back (HANDED). The pop, or the
// second push, goes through the field, and was credited to the queue the
// stores in sight name; the other became the ring for one producer with two.
// The list of a field's stores is taken for complete only when the points-to
// sets know of no other value there.
//
// RUN: %wtc_cc -O1 %s -o %t.exe 2>&1 | FileCheck %s --check-prefix=BUILD
// RUN: %t.exe
// RUN: %wtc_cc -O1 -DRAW %s -o %t.raw.exe 2>&1 | FileCheck %s --check-prefix=BUILD
// RUN: %t.raw.exe
// RUN: %wtc_cc -O1 -DBUFFER %s -o %t.buffer.exe 2>&1 | FileCheck %s --check-prefix=BUILD
// RUN: %t.buffer.exe
// RUN: %wtc_cc -O1 -DSWAP %s -o %t.swap.exe 2>&1 | FileCheck %s --check-prefix=BUILD
// RUN: %t.swap.exe
// RUN: %wtc_cc -O1 -DHANDED %s -o %t.handed.exe 2>&1 | FileCheck %s --check-prefix=BUILD
// RUN: %t.handed.exe
// RUN: %wtc_cc -O1 -DSEEN %s -o %t.seen.exe 2>&1 | FileCheck %s --check-prefix=SEEN
// RUN: %t.seen.exe
//
// BUILD: queue access is unresolvable
// BUILD: remark: wtc: queue @_ZL6second: unknown
// BUILD-NOT: rewritten
// SEEN-NOT: unresolvable
// SEEN: remark: wtc: queue @_ZL6second: mpsc

#include "queue.hpp"
#include "thread.hpp"

#include <cstdlib>
#include <cstring>
#include <new>
#include <utility>

using ints = wtc::queue<int>;
constexpr int kEach = 100000;

static ints first, second;

struct link {
    ints *q;
    long weight;
};
static link *shared;

static void point_at_second(void *l) { *static_cast<ints **>(l) = &second; }
static void produce(void *) {
    for (int i = 0; i < kEach; ++i) shared->q->push(1);
}

int main() {
#if defined(RAW) || defined(SWAP)
    void *raw = std::malloc(sizeof(link));
    shared = static_cast<link *>(raw);
#elif defined(BUFFER)
    alignas(link) static char raw[sizeof(link)];
    shared = new (raw) link;
#else
    shared = new link;
#endif
    shared->q = &first;
    shared->weight = 1;
#if defined(RAW)
    *static_cast<ints **>(raw) = &second;
#elif defined(BUFFER)
    *reinterpret_cast<ints **>(raw) = &second;
#elif defined(SWAP)
    ints *other = &second;
    std::swap(*static_cast<ints **>(raw), other);
#elif defined(HANDED)
    *static_cast<ints **>(std::memset(shared, 0, sizeof *shared)) = &second;
#elif defined(SEEN)
    shared->q = &second;
#else
    wtc::spawn(point_at_second, shared).join();
#endif
    auto t = wtc::spawn(produce, nullptr);
    for (int i = 0; i < kEach; ++i) second.push(1);
    t.join();
    long sum = 0;
    int v;
    while (second.try_pop(v)) sum += v;
    return sum == 2L * kEach ? 0 : 1;
}
