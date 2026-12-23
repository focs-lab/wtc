// A batched loop that runs no section takes no mutex. The mutex was taken
// before the loop, so a caller that already holds it and has nothing to add
// deadlocked on itself, where the program as written touches no mutex.
//
// RUN: %wtc_cc %s -o %t.exe 2>&1 | FileCheck %s --check-prefix=BUILD
// RUN: %t.exe | FileCheck %s
//
// BUILD: remark: wtc: critical sections in this loop batched
// CHECK: total 6

#include "mutex.hpp"
#include "progress.hpp"

#include <cstdio>
#include <unistd.h>

wtc::mutex m;
long total;

WTC_BATCH __attribute__((noinline)) void add_all(const int *p, int n) {
    for (int i = 0; i < n; ++i) {
        m.lock();
        total += p[i];
        m.unlock();
    }
}

int main(int argc, char **) {
    alarm(20);   // a deadlock fails the test rather than hang it
    const int a[3] = {1, 2, 3};
    add_all(a, 3);
    m.lock();
    add_all(nullptr, argc - 1);
    const long seen = total;
    m.unlock();
    std::printf("total %ld\n", seen);
}
