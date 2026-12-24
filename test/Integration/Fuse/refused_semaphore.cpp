// A bounded buffer of semaphores: its pop waits with no loop.
//
// RUN: not %wtc_cc --fuse q --check-queue Q:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
//
// CHECK: error: wtc: fuse: the consumer of queue @q cannot be fused: its consumer waits in sem_wait, for its producer perhaps

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <semaphore.h>
struct Q {
    sem_t items, room;
    int b[64];
    unsigned h = 0, t = 0;
    Q() {
        sem_init(&items, 0, 0);
        sem_init(&room, 0, 64);
    }
    void push(int x) {
        sem_wait(&room);
        b[h++ % 64] = x;
        sem_post(&items);
    }
    int pop() {
        sem_wait(&items);
        int x = b[t++ % 64];
        sem_post(&room);
        return x;
    }
};
Q q;
long s;
void eat() {
    for (int i = 0; i < 1000; ++i) s += q.pop();
}
int main() {
    std::thread a(eat);
    for (int i = 0; i < 1000; ++i) q.push(i);
    a.join();
    printf("%ld\n", s);
}
