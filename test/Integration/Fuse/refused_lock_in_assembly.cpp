// A lock that waits within one asm statement, where nothing can be asked.
//
// RUN: not %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
//
// CHECK: error: wtc: fuse: the consumer of queue @q cannot be fused: its consumer has assembly that may wait in itself

#include "../../Transforms/FusionReport/Inputs/ring.h"
Ring<int, 1024> q;
volatile int taken;
long s;
void lock() {
    __asm__ volatile("1: movl $1, %%eax; xchgl %%eax, %0; testl %%eax, %%eax; jz 3f\n"
                     "2: pause; cmpl $0, %0; jne 2b; jmp 1b\n3:" : "+m"(taken) : : "eax", "memory", "cc");
}
void unlock() { __asm__ volatile("movl $0, %0" : "=m"(taken) : : "memory"); }
int main() {
    std::thread consumer([] {
        for (int i = 0; i < 1000; ++i) {
            int v;
            while (!q.pop(v));
            lock(), s += v, unlock();
        }
    });
    for (int i = 0; i < 1000; ++i) lock(), q.push(i), unlock();
    consumer.join();
    printf("%ld\n", s);
}
