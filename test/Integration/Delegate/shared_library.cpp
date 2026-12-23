// The delegation runtime is compiled by wtc-cc beside the program, and must
// be position independent where the program is: without -fPIC a shared
// library that delegates a section did not link. The runtime's object is
// one file however the temporary directory is named, a space included.
// The mutex is a std::mutex: a pthread one in a library is refused, since
// a file the pass does not see could make it recursive.
//
// RUN: rm -rf "%t dir" && mkdir "%t dir"
// RUN: env TMPDIR="%t dir" %wtc_cc -O1 -fno-exceptions -fPIC -shared --delegate counter::lock %s -o %t.so 2>&1 | FileCheck %s --check-prefix=BUILD
// RUN: %clangxx -std=c++17 -DMAIN %s %t.so -o %t.exe -pthread
// RUN: env WTC_DELEGATE_MODE=always %t.exe | FileCheck %s
//
// BUILD: remark: wtc: delegated section counter::add #1 on counter::lock delegated
// CHECK: total 400000

#include <cstdio>
#include <mutex>
#include <thread>

struct counter {
    std::mutex lock;
    long total = 0;
    void add(long n);
};
counter &shared();

#ifndef MAIN
void counter::add(long n) {
    std::lock_guard<std::mutex> held(lock);
    total += n;
}
counter &shared() {
    static counter c;
    return c;
}
#else
static void work() {
    for (int i = 0; i < 100000; ++i) shared().add(1);
}
int main() {
    std::thread t[4];
    for (auto &x : t) x = std::thread(work);
    for (auto &x : t) x.join();
    std::printf("total %ld\n", shared().total);
}
#endif
