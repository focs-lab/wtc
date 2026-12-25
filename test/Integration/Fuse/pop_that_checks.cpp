// As the queue of a well-known book on low-latency programs has it: taking is
// two calls, and one of them builds a message for an assertion each time. The
// loop in there is over the digits of a number, and what is printed is printed
// before the program ends: neither is a wait.
//
// The consumer asks for an element, then how many there are, and when there
// is none it has work of its own. That is done within the push too, and not
// only when the next one comes.
//
// RUN: %wtc_cc --fuse q --check-queue Queue:push:next,taken -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 799980000 sent, most at once

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>
inline void check(bool holds, const std::string &what) {
    if (!holds) {
        std::cerr << "check: " << what << std::endl;
        exit(1);
    }
}
struct Queue {
    int slot[64];
    std::atomic<unsigned> head{0}, tail{0}, many{0};
    void push(int v) {
        while (many.load() == 64);
        slot[head.load() % 64] = v;
        head.store(head.load() + 1);
        ++many;
    }
    const int *next() const { return size() ? &slot[tail.load() % 64] : nullptr; }
    void taken() {
        check(many.load() != 0, "nothing to take, thread " + std::to_string(pthread_self()));
        tail.store(tail.load() + 1);
        --many;
    }
    unsigned size() const { return many.load(); }
} q;
int main() {
    std::atomic<long> sent{0};
    std::thread consumer([&] {
        long s = 0;
        for (int n = 0; n < 40000;) {
            for (const int *v = q.next(); q.size() && v; v = q.next()) {
                s += *v;
                ++n;
                q.taken();
            }
            sent = s;
        }
    });
    long s = 0;
    int atOnce = 0;
    for (int i = 0; i < 40000; ++i) {
        q.push(i);
        s += i;
        atOnce += sent.load() == s;
    }
    consumer.join();
    printf("%ld sent, %s at once\n", sent.load(), atOnce > 1000 ? "most" : "few");
}
