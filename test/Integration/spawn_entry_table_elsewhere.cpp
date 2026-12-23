// Threads started from a table of descriptors, one of whose entries is
// another file's function (Inputs/spawn_entry_table_elsewhere.cpp). The
// entry defined here runs twice, once started by name and once out of the
// table, so the queue has two producers. The spawn from the table was given
// up on as a whole, the second producer went unseen, and the queue became
// the ring for one.
//
// RUN: %clangxx -c %S/Inputs/spawn_entry_table_elsewhere.cpp -o %t.other.o
// RUN: %wtc_cc -O1 %s %t.other.o -o %t.exe 2>&1 | FileCheck %s
// RUN: %t.exe
//
// CHECK: remark: wtc: spawn target could not be resolved to a function in this module
// CHECK: remark: wtc: queue @_ZL1q: mpsc (producers: many, consumers: 1)

#include "queue.hpp"

#include <cstdlib>
#include <pthread.h>

constexpr int kEach = 100000;

static wtc::queue<int> q;

static void *produce(void *) {
    for (int i = 0; i < kEach; ++i) q.push(1);
    return nullptr;
}
extern "C" void *run_elsewhere(void *);

struct stage { void *(*start)(void *); };

int main() {
    stage *stages = static_cast<stage *>(std::malloc(2 * sizeof(stage)));
    stages[0].start = produce;
    stages[1].start = run_elsewhere;
    pthread_t first, rest[2];
    pthread_create(&first, nullptr, produce, nullptr);
    for (int i = 0; i < 2; ++i) pthread_create(&rest[i], nullptr, stages[i].start, nullptr);
    pthread_join(first, nullptr);
    for (pthread_t t : rest) pthread_join(t, nullptr);
    std::free(stages);
    long sum = 0;
    int v;
    while (q.try_pop(v)) sum += v;
    return sum == 2L * kEach ? 0 : 1;
}
