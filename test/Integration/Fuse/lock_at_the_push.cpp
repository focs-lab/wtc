// The producer pushes with a lock in its hands, each time taken in another
// way: the consumer that takes the same one, or the one behind it that does,
// is not run on top of the push. The lock lets its own thread in again, so it
// would see what is half done, and say nothing.
//
// RUN: %wtc_cc --fuse @a,@b --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: bash -c 'for way in 0 1 2 3 4 5 6 7 8; do timeout 60 %t.exe $way || exit 1; done' | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumers run on their producers' threads
// OUT-COUNT-9: 200 half done 0

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <cstdlib>
#include <functional>
#include <pthread.h>
#include <shared_mutex>
Ring<int, 1024> a, b;
std::recursive_mutex m;
std::shared_mutex s;
long from = 1000000, to = 0;
int way, seen, half;

// Comes back with the lock where it has found something.
bool found(int i) {
    m.lock();
    if (i < 0) {
        m.unlock();
        return false;
    }
    return true;
}
struct Session {
    void begin() { m.lock(); }
    void end() { m.unlock(); }
};
void (Session::*step[])() = {&Session::begin, &Session::end};
void handler(void *) {}
void (*volatile handlers[])(void *) = {handler};
std::function<void()> enter = [] { m.lock(); }, leave = [] { m.unlock(); };
struct Access {
    std::lock_guard<std::recursive_mutex> g{m};
};
std::unique_lock<std::recursive_mutex> hold() { return std::unique_lock<std::recursive_mutex>(m); }
struct Lock {
    virtual ~Lock() {}
    virtual void lock() { m.lock(); }
    virtual void unlock() { m.unlock(); }
} lock;
Lock *volatile some = &lock;

void half_way(int i) {
    from -= i;
    while (!a.push(i));
    to += i;
}
void push(int i) {
    Session session;
    switch (way) {
    case 0: { std::lock_guard<std::recursive_mutex> g(m); half_way(i); break; }
    case 1: if (found(i)) half_way(i), m.unlock(); break;
    case 2: handlers[0](nullptr), (session.*step[0])(), half_way(i), (session.*step[1])(); break;
    case 3: enter(), half_way(i), leave(); break;
    case 4: { Access g; half_way(i); break; }
    case 5: { auto g = hold(); half_way(i); break; }
    case 6: some->lock(), half_way(i), some->unlock(); break;
    case 7: { std::shared_lock<std::shared_mutex> g(s); half_way(i); break; }
    case 8: { std::unique_lock<std::shared_mutex> g(s); half_way(i); break; }
    }
}
int compare(const void *x, const void *y) {
    std::unique_lock<std::shared_mutex> l(s);
    std::lock_guard<std::recursive_mutex> g(m);
    half += from + to != 1000000;
    return *static_cast<const int *>(x) - *static_cast<const int *>(y);
}
int main(int, char **argv) {
    way = std::atoi(argv[1]);
    std::thread second([] {
        for (int i = 0; i < 200; ++i) {
            int v;
            while (!a.pop(v));
            while (!b.push(v));
        }
    });
    std::thread third([] {
        for (int i = 0; i < 200; ++i) {
            int v[2] = {};
            while (!b.pop(v[0]));
            qsort(v, 2, sizeof(int), compare);  // in what a library calls back
            ++seen;
        }
    });
    for (int i = 0; i < 200; ++i) push(i);
    second.join();
    third.join();
    printf("%d half done %d\n", seen, half);
}
