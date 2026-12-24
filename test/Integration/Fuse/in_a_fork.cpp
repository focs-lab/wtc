// In the child of a fork the consumer is not there: what is pushed stays.
//
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: end

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <sys/wait.h>
#include <unistd.h>
Ring<int, 64> q;
int made;
std::atomic<bool> on{true};
void eat() {
    for (bool last = false; !last;) {
        last = !on.load();
        int v;
        while (q.pop(v))
            if (v)
                write(1, "child's record handled\n", 23);
    }
}
int main() {
    std::thread a(eat);
    for (int i = 0; i < 3; ++i)
        while (!q.push(0));
    usleep(3000);
    pid_t p = fork();
    if (!p) {
        q.push(1);
        _exit(0);
    }
    int st;
    waitpid(p, &st, 0);
    on = false;
    a.join();
    printf("end\n");
}
