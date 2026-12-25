// The pop waits for an element, and ends the program where it has waited too
// long. That it says so before exit() does not make it any less of a wait.
//
// RUN: not %wtc_cc --fuse q --check-queue Queue:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
//
// CHECK: cannot be fused: what its consumer does to the queue has a loop in it, and may wait there for an element

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>
#include <unistd.h>
inline void check(bool holds, const std::string &what) {
    if (!holds) {
        std::cerr << "check: " << what << std::endl;
        exit(1);
    }
}
std::atomic<bool> stop{false};
struct Queue {
    int slot[64];
    std::atomic<unsigned> head{0}, tail{0};
    bool push(int v) {
        if (head.load() - tail.load() == 64) return false;
        slot[head.load() % 64] = v;
        head.store(head.load() + 1);
        return true;
    }
    bool pop(int &v) {
        while (!stop.load()) {
            if (tail.load() == head.load()) continue;
            v = slot[tail.load() % 64];
            tail.store(tail.load() + 1);
            return true;
        }
        std::cerr << "stopped" << std::endl;
        exit(1);
    }
} q;
long s;
int main() {
    std::thread consumer([] {
        for (int i = 0; i < 1000; ++i) {
            int v;
            if (q.pop(v)) s += v;
        }
    });
    for (int i = 0; i < 1000; ++i)
        while (!q.push(i));
    consumer.join();
    printf("%ld\n", s);
}
