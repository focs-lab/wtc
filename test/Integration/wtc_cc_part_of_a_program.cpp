// What -S, -r and -shared make is linked, or loaded, with other files of the
// program, which may name this one's queue. Only -c said so to the
// analysis; with the others a file that has main was taken for the whole
// program, and the queue became the single-producer ring although the other
// file pushes too. All four are open-world now.
//
// RUN: %clangxx -std=c++17 -I%shim -O1 -c %S/Inputs/other_file_pushes.cpp -o %t.other.o
// RUN: %wtc_cc -O1 -S %s -o %t.s 2>&1 | FileCheck %s
// RUN: %clangxx %t.s %t.other.o -o %t.s.exe -pthread
// RUN: %t.s.exe
// RUN: %wtc_cc -O1 -r %s -o %t.r.o 2>&1 | FileCheck %s
// RUN: %clangxx %t.r.o %t.other.o -o %t.r.exe -pthread
// RUN: %t.r.exe
// RUN: %wtc_cc -O1 -fPIC -shared %s -o %t.so 2>&1 | FileCheck %s
//
// CHECK: any symbol of {{.*}} may be named there
// CHECK: remark: wtc: a queue escapes this translation unit
// CHECK: remark: wtc: queue @q: unknown
// CHECK-NOT: rewritten

#include "queue.hpp"
#include "thread.hpp"

wtc::queue<int> q;

void push_from_elsewhere(int n);   // in the other file
static void from_elsewhere() { push_from_elsewhere(1000); }
static void producer() { for (int i = 0; i < 1000; ++i) q.push(i); }

int main() {
    auto t = wtc::spawn(producer);
    auto u = wtc::spawn(from_elsewhere);
    int got = 0;
    while (got < 2000)
        if (q.try_pop()) ++got;
    t.join();
    u.join();
    return 0;
}
