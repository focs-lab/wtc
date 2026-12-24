// A function reached through a pointer or a std::function runs where the
// module calls it, when the points-to sets know every such call: KEPT, a
// class that keeps a std::function and calls it on one thread; TABLE, plain
// pointers in an array. Two threads that call it are two (TWICE), and so is a
// call from a thread's loop beside one from main (BOTH). Where a call
// may be out of sight it stays callable from any thread: handed to the C
// library, which calls it when a thread ends (LIBRARY) or the program does
// (EXIT), or called by the shim, whose bodies the walk does not enter
// (SHIM). For a callback that captures another (NESTED) the sets do not
// tell what a std::function's buffer holds from the type information its
// manager may put there; the signature says what calls it.
//
// RUN: %wtc_cc -O1 -DKEPT %s -o %t.kept.exe 2>&1 | FileCheck %s --check-prefix=ONE
// RUN: %t.kept.exe
// RUN: %wtc_cc -O1 -DTABLE %s -o %t.table.exe 2>&1 | FileCheck %s --check-prefix=ONE
// RUN: %t.table.exe
// RUN: %wtc_cc -O1 -DNESTED %s -o %t.nested.exe 2>&1 | FileCheck %s --check-prefix=ONE
// RUN: %t.nested.exe
// RUN: %wtc_cc -O1 -DTWICE %s -o %t.twice.exe 2>&1 | FileCheck %s --check-prefix=MANY
// RUN: %t.twice.exe
// RUN: %wtc_cc -O1 -DBOTH %s -o %t.both.exe 2>&1 | FileCheck %s --check-prefix=MANY
// RUN: %t.both.exe
// RUN: %wtc_cc -O1 -DLIBRARY %s -o %t.library.exe 2>&1 | FileCheck %s --check-prefix=MANY
// RUN: %t.library.exe
// RUN: %wtc_cc -O1 -DEXIT %s -o %t.exit.exe 2>&1 | FileCheck %s --check-prefix=MANY
// RUN: %t.exit.exe
// RUN: %wtc_cc -O1 -DSHIM %s -o %t.shim.exe 2>&1 | FileCheck %s --check-prefix=MANY
// RUN: %t.shim.exe
//
// ONE-NOT: may run on any thread
// ONE: (producers: 1, consumers: 1)
// ONE: rewritten to spsc
// MANY-NOT: rewritten to spsc
// MANY: (producers: many, consumers: 1)
// MANY-NOT: rewritten to spsc

#include "queue.hpp"

#include <cstdlib>
#include <functional>
#include <pthread.h>
#include <thread>

constexpr int kEach = 20000;
static wtc::queue<int> q;
static void put(int v) { q.push(v); }

static int drain(int pushed) {
    long sum = 0;
    int v;
    while (q.try_pop(v)) sum += v;
    return sum == pushed ? 0 : 1;
}

struct engine {
    std::function<void(int)> on_event;
    void run() { for (int i = 0; i < kEach; ++i) on_event(1); }
};

#if defined(KEPT)
int main() {
    engine e;
    e.on_event = [](int v) { q.push(v); };
    std::thread t([&e] { e.run(); });
    t.join();
    return drain(kEach);
}
#elif defined(TABLE)
static void drop(int) {}
static void (*const table[])(int) = {put, drop};
int main() {
    std::thread t([] { for (int i = 0; i < 2 * kEach; ++i) table[i % 2](1); });
    t.join();
    return drain(kEach);
}
#elif defined(NESTED)
int main() {
    engine inner, outer;
    inner.on_event = [](int v) { q.push(v); };
    outer.on_event = [&inner](int v) { inner.on_event(v); };
    std::thread t([&outer] { outer.run(); });
    t.join();
    return drain(kEach);
}
#elif defined(TWICE)
int main() {
    engine e;
    e.on_event = put;
    std::thread a([&e] { e.run(); }), b([&e] { e.run(); });
    a.join();
    b.join();
    return drain(2 * kEach);
}
#elif defined(BOTH)
int main() {
    engine e;
    e.on_event = put;
    std::thread a([&e] { e.run(); });
    e.run();
    a.join();
    return drain(2 * kEach);
}
#elif defined(LIBRARY)
static void last(void *) { for (int i = 0; i < kEach; ++i) q.push(1); }
int main() {
    pthread_key_t key;
    pthread_key_create(&key, last);
    static int some;
    std::thread a([key] { pthread_setspecific(key, &some); }), b([key] { pthread_setspecific(key, &some); });
    a.join();
    b.join();
    return drain(2 * kEach);
}
#elif defined(EXIT)
static void last() { q.push(1); }
int main() {
    std::atexit(last);
    std::thread t([] { for (int i = 0; i < kEach; ++i) q.push(1); });
    t.join();
    return drain(kEach);
}
#elif defined(SHIM)
// The copy of an element runs inside the push.
struct noisy {
    void (*hook)(int) = nullptr;
    noisy() = default;
    explicit noisy(void (*h)(int)) : hook(h) {}
    noisy(const noisy &o) : hook(o.hook) { if (hook) hook(1); }
    noisy &operator=(const noisy &) = default;
};
static wtc::queue<noisy> outer;
int main() {
    std::thread a([] { noisy n(put); for (int i = 0; i < kEach; ++i) outer.push(n); });
    std::thread b([] { noisy n(put); for (int i = 0; i < kEach; ++i) outer.push(n); });
    a.join();
    b.join();
    noisy out;
    while (outer.try_pop(out)) {}
    int v;
    while (q.try_pop(v)) {}
    return 0;
}
#endif
