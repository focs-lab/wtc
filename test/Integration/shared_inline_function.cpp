// Two files share inline functions that push and pop, and a class whose
// inline constructor builds a queue. The queues here are proved spsc, so
// this file's copies call the ring's entry points; the other file's queues
// are general-purpose. The linker keeps one copy of each function for both
// files, by the order it is given them, so either file's queues meet the
// copies of the other, and the ring's entry points must be right on a
// queue that does not run the ring. That includes a queue of this file's
// built by the other file's copy of the constructor.
//
// The other file is built by a plain compiler and by wtc-cc -c, linked
// first and last, and then linked by wtc-cc.
//
// RUN: %wtc_cc -O0 -c %s -o %t.O0.o 2>&1 | FileCheck %s --check-prefix=BUILD
// RUN: %wtc_cc -O2 -c %s -o %t.O2.o 2>&1 | FileCheck %s --check-prefix=BUILD
// RUN: %clangxx -std=c++17 -O0 -I%shim -c %S/Inputs/shared_inline_function_other.cpp -o %t.O0.plain.o
// RUN: %clangxx -std=c++17 -O2 -I%shim -c %S/Inputs/shared_inline_function_other.cpp -o %t.O2.plain.o
// RUN: %wtc_cc -O0 -c %S/Inputs/shared_inline_function_other.cpp -o %t.O0.wtc.o
// RUN: %wtc_cc -O2 -c %S/Inputs/shared_inline_function_other.cpp -o %t.O2.wtc.o
//
// RUN: %clangxx %t.O0.o %t.O0.plain.o -o %t.1.exe -pthread && %t.1.exe | FileCheck %s
// RUN: %clangxx %t.O0.plain.o %t.O0.o -o %t.2.exe -pthread && %t.2.exe | FileCheck %s
// RUN: %clangxx %t.O0.o %t.O0.wtc.o -o %t.3.exe -pthread && %t.3.exe | FileCheck %s
// RUN: %clangxx %t.O0.wtc.o %t.O0.o -o %t.4.exe -pthread && %t.4.exe | FileCheck %s
// RUN: %clangxx %t.O2.o %t.O2.plain.o -o %t.5.exe -pthread && %t.5.exe | FileCheck %s
// RUN: %clangxx %t.O2.plain.o %t.O2.o -o %t.6.exe -pthread && %t.6.exe | FileCheck %s
// RUN: %clangxx %t.O2.o %t.O2.wtc.o -o %t.7.exe -pthread && %t.7.exe | FileCheck %s
// RUN: %clangxx %t.O2.wtc.o %t.O2.o -o %t.8.exe -pthread && %t.8.exe | FileCheck %s
//
// RUN: %wtc_cc -O0 %s %t.O0.plain.o -o %t.9.exe && %t.9.exe | FileCheck %s
// RUN: %wtc_cc -O2 %s %t.O2.plain.o -o %t.10.exe && %t.10.exe | FileCheck %s
//
// RUN: %if tsan %{ %wtc_cc --tsan -O1 -g -c %s -o %t.tsan.o %}
// RUN: %if tsan %{ %tsan_cxx -std=c++17 -O1 -g -fsanitize=thread -I%shim -c %S/Inputs/shared_inline_function_other.cpp -o %t.tsan.plain.o %}
// RUN: %if tsan %{ %tsan_cxx -fsanitize=thread %t.tsan.o %t.tsan.plain.o -o %t.tsan1.exe -pthread %}
// RUN: %if tsan %{ env TSAN_OPTIONS=halt_on_error=1:symbolize=0 %t.tsan1.exe 2>&1 | FileCheck %s --check-prefixes=TSAN,CHECK %}
// RUN: %if tsan %{ %tsan_cxx -fsanitize=thread %t.tsan.plain.o %t.tsan.o -o %t.tsan2.exe -pthread %}
// RUN: %if tsan %{ env TSAN_OPTIONS=halt_on_error=1:symbolize=0 %t.tsan2.exe 2>&1 | FileCheck %s --check-prefixes=TSAN,CHECK %}
//
// The programs mean what they say only if this file's own queues are tagged.
// BUILD-COUNT-2: tag rewritten to spsc_inline
// TSAN-NOT: ThreadSanitizer
// CHECK: ours 1000 2000 1000 theirs 40000 10 1

#include "Inputs/shared_inline_function.h"
#include "thread.hpp"

#include <cstdio>

static wtc::queue<int> small;
static wtc::queue<int> big;
static app built;

static void produce() {
    for (int i = 0; i < 1000; ++i) {
        send(small, i);
        send_mixed(big, i);
        built.q.push(i);
    }
}

int main() {
    std::thread t = wtc::spawn(produce);
    t.join();
    const int a = drain_into(small), b = drain_into(big), c = drain(built.q);
    int out[3];
    theirs(out);
    std::printf("ours %d %d %d theirs %d %d %d\n", a, b, c, out[0], out[1], out[2]);
}
