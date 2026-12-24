// The consumer forks, and the child returns from the thread's function: its
// one thread ends, and with it the child. The producer's code is not its.
//
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: job 0
// OUT-NEXT: job 1
// OUT-NEXT: job 2
// OUT-NEXT: done
// OUT-NOT: {{.}}

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <sys/wait.h>
#include <unistd.h>
Ring<int, 64> q;
void work() {
    for (;;) {
        int v;
        while (!q.pop(v));
        if (v < 0) return;
        const pid_t child = fork();
        if (child == 0) {
            printf("job %d\n", v);
            return;
        }
        waitpid(child, nullptr, 0);
    }
}
int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    std::thread t(work);
    for (int i = 0; i < 3; ++i)
        while (!q.push(i));
    while (!q.push(-1));
    t.join();
    puts("done");
}
