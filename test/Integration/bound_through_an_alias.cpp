// A loop that starts one producer per iteration, whose bound is written
// after the queue is built where no use of the bound's own symbol shows it:
// through an alias (the default), and by assembly that names it (ASSEMBLY).
// Read at the queue's construction the bound says one, and the ring for one
// producer was chosen for four. Unwritten (NONE), the choice is made there,
// also when assembly names another symbol the bound's name is a part of
// (WORD).
//
// RUN: %wtc_cc -O1 %s -o %t.exe 2>&1 | FileCheck %s --check-prefixes=REFUSED,ALIAS
// RUN: %t.exe
// RUN: %wtc_cc -O1 -DASSEMBLY %s -o %t.asm.exe 2>&1 | FileCheck %s --check-prefixes=REFUSED,ASM
// RUN: %t.asm.exe
// RUN: %wtc_cc -O1 -DNONE %s -o %t.none.exe 2>&1 | FileCheck %s --check-prefix=CHOSEN
// RUN: %t.none.exe
// RUN: %wtc_cc -O1 -DNONE -DWORD %s -o %t.word.exe 2>&1 | FileCheck %s --check-prefix=CHOSEN
//
// ALIAS: the loop's bound has its address taken
// ASM: assembly may write the loop's bound
// REFUSED-NOT: specialised at run time
// CHOSEN: specialised at run time

#include "queue.hpp"
#include "thread.hpp"

#include <thread>
#include <vector>

constexpr int kEach = 100000;

extern "C" {
int producers = 1;
#if !defined(ASSEMBLY) && !defined(NONE)
extern int producers_alias __attribute__((alias("producers")));
#endif
}

static void produce(void *q) {
    for (int i = 0; i < kEach; ++i) static_cast<wtc::queue<int> *>(q)->push(1);
}

int main() {
    wtc::queue<int> q;
#if defined(ASSEMBLY)
    __asm__ volatile("movl $4, producers(%%rip)" : : : "memory");
#elif defined(WORD)
    __asm__ volatile("# no_producers");
#elif !defined(NONE)
    producers_alias = 4;
#endif
    std::vector<std::thread> threads;
    for (int i = 0; i < producers; ++i) threads.push_back(wtc::spawn(produce, &q));
    for (auto &t : threads) t.join();
    long sum = 0;
    int v;
    while (q.try_pop(v)) sum += v;
    return sum == long(producers) * kEach ? 0 : 1;
}
