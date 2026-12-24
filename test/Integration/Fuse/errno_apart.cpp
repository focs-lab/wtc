// The consumer's errno is its own, also where only the library reads it.
//
// RUN: %wtc_cc --fuse q --check-queue Ring:push:pop -std=c++17 -O2 %s -o %t.exe 2>&1 | FileCheck %s
// RUN: timeout 60 %t.exe | FileCheck %s --check-prefix=OUT
//
// CHECK: fuse: the consumer runs on its producer's thread
// OUT: 0 wrong

#include "../../Transforms/FusionReport/Inputs/ring.h"
#include <cstring>
#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>
Ring<int, 64> q;
int wrong;
void eat() {
    char b[64];
    for (int i = 0; i < 1000; ++i) {
        int fd = open("/no/such/file", O_RDONLY);
        int v;
        while (!q.pop(v));
        if (fd < 0)
            snprintf(b, sizeof b, "%m");
        if (strcmp(b, "No such file or directory"))
            ++wrong;
    }
}
int main() {
    std::thread a(eat);
    for (int i = 0; i < 1000; ++i) {
        close(-1);
        while (!q.push(i));
    }
    a.join();
    printf("%d wrong\n", wrong);
}
