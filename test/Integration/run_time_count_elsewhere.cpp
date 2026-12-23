// The number of producers is a global another file writes between the
// queue's construction and the loop that starts them. The tag was chosen
// when the queue was built, from the value read there (one: the
// single-producer ring), since no store to it was in sight in this file. A
// bound another file may name now chooses nothing, and the static verdict
// stands.
//
// RUN: %clangxx -std=c++17 -O1 -c %S/Inputs/run_time_count_other.cpp -o %t.other.o
// RUN: %wtc_cc -O1 %s %t.other.o -o %t.exe 2>&1 | FileCheck %s --check-prefix=BUILD
// RUN: %t.exe | FileCheck %s
//
// BUILD: runs as many times as producers says, which another translation unit may write
// BUILD-NOT: specialised at run time
// CHECK: got 400000

#include "queue.hpp"
#include "thread.hpp"

#include <cstdio>
#include <thread>

int producers = 1;
void configure();   // in the other file: producers = 4

static void produce(void *q) { for (int i = 0; i < 100000; ++i) static_cast<wtc::queue<int> *>(q)->push(i); }

int main() {
    wtc::queue<int> q;
    configure();
    std::thread ts[8];
    for (int i = 0; i < producers; ++i) ts[i] = wtc::spawn(produce, &q);
    for (auto &t : ts)
        if (t.joinable()) t.join();
    int got = 0;
    while (q.try_pop()) ++got;
    std::printf("got %d\n", got);
}
