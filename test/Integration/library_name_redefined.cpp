// A function of a C library's name that another file of the program defines
// (Inputs/library_name_redefined.cpp) is the program's: this one keeps what
// it is handed and pushes to it. The analysis knew fputs for a function that
// hands an address to nobody, and the queue became the ring for one
// producer. With a file that defines no such function (LIBRARY), it is the
// library's. Compiled with -c, before anybody knows the other files, a
// POSIX function the program declares itself may be its own too (OBJECT),
// and one a system header declares is not (HEADER).
//
// RUN: %clangxx -std=c++17 -I%shim -O1 -c %S/Inputs/library_name_redefined.cpp -o %t.other.o
// RUN: %clangxx -std=c++17 -I%shim -O1 -DLIBRARY -c %S/Inputs/library_name_redefined.cpp -o %t.library.o
// RUN: %wtc_cc -O1 %s %t.other.o -o %t.exe 2>&1 | FileCheck %s --check-prefix=PROGRAMS
// RUN: %t.exe
// RUN: %wtc_cc -O1 -DLIBRARY %s %t.library.o -o %t.library.exe 2>&1 | FileCheck %s --check-prefix=LIBRARYS
// RUN: %t.library.exe
// RUN: %clangxx -std=c++17 -I%shim -O1 -DOBJECT -c %S/Inputs/library_name_redefined.cpp -o %t.lseek.o
// RUN: %wtc_cc -O1 -DOBJECT -c %s -o %t.object.o 2>&1 | FileCheck %s --check-prefix=PROGRAMS
// RUN: %clangxx %t.object.o %t.lseek.o -pthread -o %t.object.exe
// RUN: %t.object.exe
// RUN: %wtc_cc -O1 -DHEADER -c %s -o %t.header.o 2>&1 | FileCheck %s --check-prefix=LIBRARYS
//
// PROGRAMS: remark: wtc: queue @_ZL1q: unknown
// PROGRAMS-NOT: rewritten
// LIBRARYS: remark: wtc: queue @_ZL1q: spsc (producers: 1, consumers: 1)

#include "queue.hpp"

#include <cstdio>

constexpr int kEach = 100000;

static wtc::queue<int> q;
void finish();   // joins the other file's thread

#if defined(OBJECT)
extern "C" int lseek(void *);
#elif defined(HEADER)
#include <unistd.h>
#endif

int main() {
#if defined(OBJECT)
    lseek(&q);
#elif defined(HEADER)
    unlink(reinterpret_cast<const char *>(&q));
#elif defined(LIBRARY)
    std::fputs("", stderr);
#else
    std::fputs(reinterpret_cast<const char *>(&q), nullptr);
#endif
    for (int i = 0; i < kEach; ++i) q.push(1);
    finish();
    long sum = 0;
    int v;
    while (q.try_pop(v)) sum += v;
#if defined(LIBRARY)
    return sum == kEach ? 0 : 1;
#else
    return sum == 2L * kEach ? 0 : 1;
#endif
}
