// Two files that both use the shim's queue, linked as CIR modules
// (wtc-link). Functions marked [[gnu::used]], as the shim's own are, are
// named in a list each file has (llvm.compiler.used, of appending linkage);
// the link joins the lists, in either order of the files, and does not take
// the second for a second definition. The program is seen whole: each queue
// has one producer and one consumer.
//
// RUN: %wtc_cc -O0 -I%S/Inputs %s %S/Inputs/queue_in_two_files_b.cpp -o %t.0.exe 2>&1 | FileCheck %s --check-prefix=REMARK
// RUN: %t.0.exe | FileCheck %s
// RUN: %wtc_cc -O2 -I%S/Inputs %S/Inputs/queue_in_two_files_b.cpp %s -o %t.2.exe 2>&1 | FileCheck %s --check-prefix=REMARK
// RUN: %t.2.exe | FileCheck %s
// RUN: %if tsan %{ %wtc_cc --tsan -O1 -g -I%S/Inputs %s %S/Inputs/queue_in_two_files_b.cpp -o %t.tsan.exe %}
// RUN: %if tsan %{ env TSAN_OPTIONS=halt_on_error=1:symbolize=0 %t.tsan.exe 2>&1 | FileCheck %s %}
//
// REMARK-DAG: remark: wtc: queue @numbers: spsc (producers: 1, consumers: 1)
// REMARK-DAG: remark: wtc: queue @answers: spsc (producers: 1, consumers: 1)
// CHECK: sum 499500 used 3

#include "queue_in_two_files.h"
#include <cstdio>
#include <thread>

wtc::queue<int> numbers;
[[gnu::used]] static int mark() { return 1; }

int main() {
    std::thread other(forward);
    for (int i = 0; i < 1000; ++i) numbers.push(i);
    long sum = 0;
    for (int i = 0; i < 1000;)
        if (auto a = answers.try_pop()) {
            sum += *a;
            ++i;
        }
    other.join();
    std::printf("sum %ld used %d\n", sum, mark() + mark_b());
}
