// Two files that both use wtc::queue. The shim's functions are marked
// [[gnu::used]], so each unit defines llvm.compiler.used, which the linker
// appends; wtc-link took the second for a second definition and refused
// every such program. The queues are proved across the files: the producer
// of one is here and its consumer there.
//
// RUN: %wtc_cc -O1 %s %S/Inputs/two_files_with_queues_b.cpp -o %t.exe 2>&1 | FileCheck %s --check-prefix=BUILD
// RUN: %t.exe | FileCheck %s
//
// BUILD-NOT: multiple definition
// BUILD-DAG: remark: wtc: queue @there: spsc (producers: 1, consumers: 1)
// BUILD-DAG: remark: wtc: queue @back: spsc (producers: 1, consumers: 1)
// CHECK: sum 4999950000

#include "queue.hpp"
#include "thread.hpp"

#include <cstdio>

wtc::queue<long> there;
extern wtc::queue<long> back;
void echo();   // in the other file: there -> back

int main() {
    auto t = wtc::spawn(echo);
    for (long i = 0; i < 100000; ++i) there.push(i);
    long sum = 0;
    for (int got = 0; got < 100000;)
        if (auto p = back.try_pop()) { sum += *p; ++got; }
    t.join();
    std::printf("sum %ld\n", sum);
}
